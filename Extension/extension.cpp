#include "extension.h"
#include "vpx_runtime.h"

#include <icvar.h>

ICvar *icvar = nullptr;

#include <compat_wrappers.h>

#if defined( _WIN32 )
#include <Windows.h>
#else
#include "sdl_runtime.h"

#include <dirent.h>
#include <dlfcn.h>
#include <link.h>
#include <sched.h>
#include <strings.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>

IMaterialSystem *materials = nullptr;

WebmPlayerExtension g_WebmPlayer;
SMEXT_LINK( &g_WebmPlayer );

SH_DECL_HOOK0_void( IMaterialSystem, SwapBuffers, SH_NOATTRIB, 0 );

namespace
{
//-----------------------------------------------------------------------------
// Purpose: Route the engine command to the active extension.
//-----------------------------------------------------------------------------
void PlayWebmVideoCommand( const CCommand &command )
{
	g_WebmPlayer.HandlePlayCommand( command );
}

ConCommand g_PlayWebmVideoCommand( "playwebmvideo", PlayWebmVideoCommand,
	"playwebmvideo <game-relative.webm> [fill_x=1] [fill_y=1] [origin_x=0] "
	"[origin_y=0] [sound=1] [speed=1] [blocking=0] [can_be_skipped=0]",
	FCVAR_NONE );

ConVar g_WebmPlayerDebug(
	"webmplayer_debug", "0", FCVAR_NONE, "Print one WebM timing/buffering summary when a playback ends" );

//-----------------------------------------------------------------------------
// Purpose: Accept a finite decimal argument only if the entire token was parsed.
//-----------------------------------------------------------------------------
bool ParseFloat( const char *pszText, float &value )
{
	if ( !pszText || !*pszText )
		return false;
	errno = 0;
	char *pEnd = nullptr;
	value = std::strtof( pszText, &pEnd );
	return errno != ERANGE && pEnd && *pEnd == '\0' && std::isfinite( value );
}

//-----------------------------------------------------------------------------
// Purpose: Accept numeric and textual switches from the console.
//-----------------------------------------------------------------------------
bool ParseBoolean( const char *pszText, bool &value )
{
	if ( !pszText )
		return false;
	if ( std::strcmp( pszText, "1" ) == 0 || _stricmp( pszText, "true" ) == 0 )
	{
		value = true;
		return true;
	}
	if ( std::strcmp( pszText, "0" ) == 0 || _stricmp( pszText, "false" ) == 0 )
	{
		value = false;
		return true;
	}
	return false;
}

//-----------------------------------------------------------------------------
// Purpose: Check the file suffix independently of its case.
//-----------------------------------------------------------------------------
bool HasWebmExtension( const std::string &filePath )
{
	return filePath.size() >= 5 && _stricmp( filePath.c_str() + filePath.size() - 5, ".webm" ) == 0;
}

#if !defined( _WIN32 )
//-----------------------------------------------------------------------------
// Purpose: Find the loaded material system regardless of the path it was opened
//          by. It has no SONAME that dlopen() could match.
//-----------------------------------------------------------------------------
int FindMaterialSystemModule( dl_phdr_info *pInfo, size_t, void *pData )
{
	const char *pSlash = std::strrchr( pInfo->dlpi_name, '/' );
	const char *pszName = pSlash ? pSlash + 1 : pInfo->dlpi_name;
	if ( std::strcmp( pszName, "materialsystem.so" ) != 0 )
		return 0;

	*static_cast<void **>( pData ) = dlopen( pInfo->dlpi_name, RTLD_NOW | RTLD_NOLOAD );
	return 1;
}

//-----------------------------------------------------------------------------
// Purpose: Restore the real spelling of a loose file. The game's file system
//          ignores case, but it returns the relative part in lower case and
//          fopen() cannot find such a name.
//-----------------------------------------------------------------------------
bool RestorePathCase( const std::string &relative, std::string &physical )
{
	if ( physical.size() < relative.size() )
		return access( physical.c_str(), R_OK ) == 0;

	// Prefer the requested spelling when names differ only by case.
	const size_t relativeStart = physical.size() - relative.size();
	if ( strcasecmp( physical.c_str() + relativeStart, relative.c_str() ) == 0 )
		physical.replace( relativeStart, relative.size(), relative );

	size_t componentStart = 0;
	while ( access( physical.c_str(), R_OK ) != 0 )
	{
		// Correct the first component that does not exist, then check again.
		size_t componentEnd = std::string::npos;
		for ( ;; )
		{
			componentStart = physical.find_first_not_of( '/', componentStart );
			if ( componentStart == std::string::npos )
				return false;
			componentEnd = ( std::min )( physical.find( '/', componentStart ), physical.size() );
			if ( access( physical.substr( 0, componentEnd ).c_str(), F_OK ) != 0 )
				break;
			componentStart = componentEnd;
		}

		const std::string parent = physical.substr( 0, componentStart );
		const std::string wanted = physical.substr( componentStart, componentEnd - componentStart );
		DIR *pDirectory = opendir( parent.empty() ? "." : parent.c_str() );
		if ( !pDirectory )
			return false;
		bool found = false;
		while ( const dirent *pEntry = readdir( pDirectory ) )
		{
			if ( strcasecmp( pEntry->d_name, wanted.c_str() ) == 0 )
			{
				physical.replace( componentStart, wanted.size(), pEntry->d_name );
				found = true;
				break;
			}
		}
		closedir( pDirectory );
		if ( !found )
			return false;
		componentStart += wanted.size();
	}
	return true;
}
#endif
}

//-----------------------------------------------------------------------------
// Purpose: Acquire client interfaces before registering the playback command.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::SDK_OnMetamodLoad( ISmmAPI *ismm, char *error, size_t maxlen, bool )
{
	if ( sizeof( void * ) != 4 )
	{
		std::snprintf( error, maxlen, "webmplayer targets 32-bit Black Mesa only" );
		return false;
	}

	GET_V_IFACE_CURRENT( GetEngineFactory, engine, IVEngineServer, INTERFACEVERSION_VENGINESERVER );
	if ( engine->IsDedicatedServer() )
	{
		std::snprintf( error, maxlen, "webmplayer cannot be loaded on a dedicated server" );
		return false;
	}

	GET_V_IFACE_CURRENT( GetEngineFactory, icvar, ICvar, CVAR_INTERFACE_VERSION );
	GET_V_IFACE_CURRENT( GetFileSystemFactory, m_pFileSystem, IFileSystem, FILESYSTEM_INTERFACE_VERSION );
	if ( !ResolveMaterialSystem( error, maxlen ) )
		return false;

	g_pCVar = icvar;
	CONVAR_REGISTER( this );
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Query the material system already loaded by the game.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::ResolveMaterialSystem( char *error, size_t nMaxLength )
{
#if defined( _WIN32 )
	HMODULE hModule = GetModuleHandleA( "materialsystem.dll" );
	if ( !hModule )
	{
		std::snprintf( error, nMaxLength, "materialsystem.dll is not loaded" );
		return false;
	}

	CreateInterfaceFn pfnFactory =
		reinterpret_cast<CreateInterfaceFn>( GetProcAddress( hModule, CREATEINTERFACE_PROCNAME ) );
	if ( !pfnFactory )
	{
		std::snprintf( error, nMaxLength, "materialsystem.dll has no CreateInterface export" );
		return false;
	}
#else
	// A dedicated server loads materialsystem_srv.so instead and is rejected here
	// even if the engine has not set its dedicated flag yet.
	void *hModule = nullptr;
	dl_iterate_phdr( FindMaterialSystemModule, &hModule );
	if ( !hModule )
	{
		std::snprintf( error, nMaxLength, "materialsystem.so is not loaded" );
		return false;
	}

	CreateInterfaceFn pfnFactory = reinterpret_cast<CreateInterfaceFn>( dlsym( hModule, CREATEINTERFACE_PROCNAME ) );
	dlclose( hModule );
	if ( !pfnFactory )
	{
		std::snprintf( error, nMaxLength, "materialsystem.so has no CreateInterface export" );
		return false;
	}
#endif

	materials = static_cast<IMaterialSystem *>( pfnFactory( MATERIAL_SYSTEM_INTERFACE_VERSION, nullptr ) );
	if ( !materials )
	{
		std::snprintf( error, nMaxLength, "The material system does not expose %s", MATERIAL_SYSTEM_INTERFACE_VERSION );
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Bind codec entry points and publish the SourcePawn playback API.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::SDK_OnLoad( char *error, size_t nMaxLength, bool )
{
	std::string vpxError;
	if ( !VpxRuntime::Load( vpxError ) )
	{
		smutils->Format( error, nMaxLength, "%s", vpxError.c_str() );
		Shutdown();
		return false;
	}
#if !defined( _WIN32 )
	std::string sdlError;
	if ( !SDLRuntime::Load( sdlError ) )
	{
		smutils->Format( error, nMaxLength, "%s", sdlError.c_str() );
		Shutdown();
		return false;
	}
#endif

	// Register natives only after both lifecycle forwards are available.
	m_pOnStart = forwards->CreateForward( "OnWebmVideoStart", ET_Ignore, 1, nullptr, Param_String );
	m_pOnEnd = forwards->CreateForward( "OnWebmVideoEnd", ET_Ignore, 2, nullptr, Param_String, Param_Cell );
	if ( !m_pOnStart || !m_pOnEnd )
	{
		smutils->Format( error, nMaxLength, "Could not create WebM playback forwards" );
		Shutdown();
		return false;
	}

	sharesys->AddNatives( myself, g_WebmPlayerNatives );
	sharesys->RegisterLibrary( myself, "webmplayer" );
	g_pSM->LogMessage( myself,
		"Loaded for 32-bit Black Mesa (VMaterialSystem081, "
		"temporary IMaterialSystem::SwapBuffers hook, libvpx %s)",
		VpxRuntime::Version() );
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Request one pre-swap callback for non-blocking presentation.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::InstallMaterialSwapBuffersHook( std::string &error )
{
	if ( m_nMaterialSwapBuffersHookId != 0 )
		return true;
	if ( !materials )
	{
		error = "The MaterialSystem interface is unavailable";
		return false;
	}

	m_nMaterialSwapBuffersHookId = SH_ADD_HOOK( IMaterialSystem, SwapBuffers, materials,
		SH_MEMBER( this, &WebmPlayerExtension::HookMaterialSystemSwapBuffers ), false );
	if ( m_nMaterialSwapBuffersHookId == 0 )
	{
		error = "Could not install the IMaterialSystem::SwapBuffers hook";
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Detach the render callback before its target disappears.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::RemoveMaterialSwapBuffersHook()
{
	if ( m_nMaterialSwapBuffersHookId == 0 )
		return;
	const int hookId = m_nMaterialSwapBuffersHookId;
	m_nMaterialSwapBuffersHookId = 0;
	SH_REMOVE_HOOK_ID( hookId );
}

//-----------------------------------------------------------------------------
// Purpose: Remove the hook while Metamod can still service the request.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::SDK_OnMetamodUnload( char *, size_t )
{
	RemoveMaterialSwapBuffersHook();
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Release playback resources before SourceMod unloads the module.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::SDK_OnUnload()
{
	Shutdown();
}

//-----------------------------------------------------------------------------
// Purpose: Register the command under the extension's Metamod identity.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::RegisterConCommandBase( ConCommandBase *pCommand )
{
	return g_SMAPI->RegisterConCommandBase( g_PLAPI, pCommand );
}

//-----------------------------------------------------------------------------
// Purpose: Resolve a game-relative name to a loose file readable by libwebm.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::ResolvePhysicalPath(
	const char *pszPath, std::string &normalized, std::string &physical, std::string &error ) const
{
	if ( !pszPath || !*pszPath )
	{
		error = "The WebM path is empty";
		return false;
	}

	normalized = pszPath;
	std::replace( normalized.begin(), normalized.end(), '\\', '/' );
	if ( normalized.front() == '/' || normalized.find( ':' ) != std::string::npos )
	{
		error = "The WebM path must be relative to the game folder";
		return false;
	}

	size_t componentStart = 0;
	while ( componentStart <= normalized.size() )
	{
		const size_t slash = normalized.find( '/', componentStart );
		const size_t length = ( slash == std::string::npos ? normalized.size() : slash ) - componentStart;
		if ( normalized.compare( componentStart, length, ".." ) == 0 )
		{
			error = "Parent-directory components are not allowed in a WebM path";
			return false;
		}
		if ( slash == std::string::npos )
			break;
		componentStart = slash + 1;
	}
	if ( !HasWebmExtension( normalized ) )
	{
		error = "Only .webm files are accepted";
		return false;
	}
	if ( !m_pFileSystem->FileExists( normalized.c_str(), "GAME" ) )
	{
		error = "The WebM file does not exist in the GAME search path";
		return false;
	}

	// The stdio reader needs an actual file, so exclude packed search results.
	char fullPath[MAX_PATH];
	if ( !m_pFileSystem->RelativePathToFullPath(
			 normalized.c_str(), "GAME", fullPath, sizeof( fullPath ), FILTER_CULLPACK ) )
	{
		error = "The WebM must be a loose file; playback directly from VPK is not supported";
		return false;
	}
	physical = fullPath;
#if !defined( _WIN32 )
	if ( !RestorePathCase( normalized, physical ) )
	{
		error = "The WebM file could not be found or read on disk";
		return false;
	}
#endif
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Prepare a replacement before interrupting the current movie.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::Play( const char *pszPath, const WebmPlaybackOptions &options, std::string &error )
{
	if ( m_bBlockingLoopActive || m_bPlayTransitionActive )
	{
		error = "A WebM playback transition or blocking loop is already active";
		return false;
	}

	if ( !std::isfinite( options.fillX ) || options.fillX < 0.0f || options.fillX > 1.0f ||
		!std::isfinite( options.fillY ) || options.fillY < 0.0f || options.fillY > 1.0f ||
		!std::isfinite( options.originX ) || options.originX < 0.0f || options.originX > 1.0f ||
		!std::isfinite( options.originY ) || options.originY < 0.0f || options.originY > 1.0f )
	{
		error = "fill_x, fill_y, origin_x and origin_y must be between 0.0 and 1.0";
		return false;
	}
	if ( !std::isfinite( options.speed ) || options.speed <= 0.0f )
	{
		error = "Playback speed must be a finite number greater than 0.0";
		return false;
	}

	std::string normalized;
	std::string physical;
	if ( !ResolvePhysicalPath( pszPath, normalized, physical, error ) )
		return false;

	const bool hadPlayback = m_pPlayback != nullptr;
	bool changedThreadingForCandidate = false;
	if ( !m_bMaterialThreadingChanged )
	{
		m_bPreviousMaterialThreading = materials->AllowThreading( false, 0 );
		m_bMaterialThreadingChanged = true;
		changedThreadingForCandidate = true;
	}

	// Keep the old player alive until both initialization and hook installation succeed.
	WebmMaterial *pCandidate = new WebmMaterial();
	std::string warning;
	if ( !pCandidate->Initialize( normalized.c_str(), physical.c_str(), options, error, warning ) ||
		!pCandidate->Start() )
	{
		if ( error.empty() )
			error = "The WebM player could not start";
		delete pCandidate;
		if ( !hadPlayback && changedThreadingForCandidate )
			RestoreMaterialThreading();
		return false;
	}

	if ( !options.blocking && !InstallMaterialSwapBuffersHook( error ) )
	{
		delete pCandidate;
		if ( !hadPlayback && changedThreadingForCandidate )
			RestoreMaterialThreading();
		return false;
	}

	// End and start forwards run synchronously and may try to start another movie.
	m_bPlayTransitionActive = true;
	if ( m_pPlayback )
		FinishCurrentPlayback( WebmStopReason::Replaced, false, true, !options.blocking );

	m_pPlayback = pCandidate;
	m_bCurrentPlaybackStartForwardFired = true;
	ResetSkipKeyState();
	if ( !warning.empty() )
		g_pSM->LogMessage( myself, "%s: %s", normalized.c_str(), warning.c_str() );

	if ( options.blocking )
	{
		m_bBlockingLoopActive = true;
		FireStart( normalized.c_str() );
		m_bPlayTransitionActive = false;
		RunBlockingPlayback();
		return true;
	}

	FireStart( normalized.c_str() );
	m_bPlayTransitionActive = false;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Suspend an active non-blocking movie.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::Pause()
{
	if ( m_bBlockingLoopActive || !m_pPlayback || m_pPlayback->IsPaused() )
		return false;
	m_pPlayback->SetPaused( true );
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Resume a suspended movie without restarting its timeline.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::Unpause()
{
	if ( m_bBlockingLoopActive || !m_pPlayback || !m_pPlayback->IsPaused() )
		return false;
	m_pPlayback->SetPaused( false );
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Advance and draw the movie immediately before the engine presents.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::HookMaterialSystemSwapBuffers()
{
	if ( !m_pPlayback || m_bBlockingLoopActive )
		return;

	if ( m_pPlayback->CanBeSkipped() && PollSkipPressed() )
	{
		FinishCurrentPlayback( WebmStopReason::UserSkip );
		return;
	}

	const bool running = m_pPlayback->Update();
	if ( running )
	{
		m_pPlayback->Draw();
		return;
	}

	FinishCurrentPlayback( m_pPlayback->IsFinished() ? WebmStopReason::NaturalEnd : WebmStopReason::RuntimeError );
}

//-----------------------------------------------------------------------------
// Purpose: Keep the window responsive and propagate quit requests.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::PumpBlockingWindowMessages()
{
#if defined( _WIN32 )
	MSG message;
	while ( ::PeekMessage( &message, nullptr, 0, 0, PM_REMOVE ) )
	{
		if ( message.message == WM_QUIT )
		{
			::PostQuitMessage( static_cast<int>( message.wParam ) );
			return false;
		}
		::TranslateMessage( &message );
		::DispatchMessage( &message );
	}
	return true;
#else
	return SDLRuntime::PumpWindowEvents();
#endif
}

//-----------------------------------------------------------------------------
// Purpose: Yield between presentations when the driver returns immediately.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::WaitForNextFrame( unsigned int milliseconds )
{
#if defined( _WIN32 )
	if ( milliseconds != 0 )
	{
		::MsgWaitForMultipleObjectsEx( 0, nullptr, milliseconds, QS_ALLINPUT, MWMO_INPUTAVAILABLE );
	}
	else
	{
		::SwitchToThread();
	}
#else
	if ( milliseconds != 0 )
		usleep( milliseconds * 1000 );
	else
		sched_yield();
#endif
}

//-----------------------------------------------------------------------------
// Purpose: Clear key history for a newly started movie.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::ResetSkipKeyState()
{
	m_bEscWasDown = false;
	m_bSpaceWasDown = false;
	m_bReturnWasDown = false;
}

//-----------------------------------------------------------------------------
// Purpose: Detect a new skip key press across successive polls.
//-----------------------------------------------------------------------------
bool WebmPlayerExtension::PollSkipPressed()
{
#if defined( _WIN32 )
	const bool escDown = ( ::GetAsyncKeyState( VK_ESCAPE ) & 0x8000 ) != 0;
	const bool spaceDown = ( ::GetAsyncKeyState( VK_SPACE ) & 0x8000 ) != 0;
	const bool returnDown = ( ::GetAsyncKeyState( VK_RETURN ) & 0x8000 ) != 0;
#else
	const bool escDown = SDLRuntime::IsKeyDown( SDL_SCANCODE_ESCAPE );
	const bool spaceDown = SDLRuntime::IsKeyDown( SDL_SCANCODE_SPACE );

	// VK_RETURN covers both Enter keys, while SDL reports them separately.
	const bool returnDown =
		SDLRuntime::IsKeyDown( SDL_SCANCODE_RETURN ) || SDLRuntime::IsKeyDown( SDL_SCANCODE_KP_ENTER );
#endif
	const bool pressed =
		( escDown && !m_bEscWasDown ) || ( spaceDown && !m_bSpaceWasDown ) || ( returnDown && !m_bReturnWasDown );
	m_bEscWasDown = escDown;
	m_bSpaceWasDown = spaceDown;
	m_bReturnWasDown = returnDown;
	return pressed;
}

//-----------------------------------------------------------------------------
// Purpose: Own event processing and frame presentation until playback ends.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::RunBlockingPlayback()
{
	WebmStopReason reason = WebmStopReason::WindowQuit;

	while ( m_pPlayback )
	{
		if ( !PumpBlockingWindowMessages() )
		{
			reason = WebmStopReason::WindowQuit;
			break;
		}
		if ( m_pPlayback->CanBeSkipped() && PollSkipPressed() )
		{
			reason = WebmStopReason::UserSkip;
			break;
		}

		const bool running = m_pPlayback->Update();
		if ( !running )
		{
			reason = m_pPlayback->IsFinished() ? WebmStopReason::NaturalEnd : WebmStopReason::RuntimeError;
			break;
		}

		m_pPlayback->Draw();
		const std::chrono::steady_clock::time_point swapStarted = std::chrono::steady_clock::now();
		materials->SwapBuffers();
		if ( m_pPlayback )
		{
			const double swapMilliseconds =
				std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - swapStarted ).count();
			m_pPlayback->RecordSwapDuration( swapMilliseconds );
			// Throttle only drivers that returned without waiting for a refresh.
			if ( swapMilliseconds < 1.0 )
				WaitForNextFrame( m_pPlayback->SuggestedWaitMilliseconds() );
		}
	}

	m_bBlockingLoopActive = false;
	FinishCurrentPlayback( reason );
}

//-----------------------------------------------------------------------------
// Purpose: Return the renderer to its pre-playback threading mode.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::RestoreMaterialThreading()
{
	if ( m_bMaterialThreadingChanged && materials )
	{
		materials->AllowThreading( m_bPreviousMaterialThreading, 0 );
		m_bMaterialThreadingChanged = false;
	}
}

//-----------------------------------------------------------------------------
// Purpose: Retire the player and notify scripts after its resources are released.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::FinishCurrentPlayback(
	WebmStopReason reason, bool bRestoreMaterialThreading, bool bFireForward, bool bKeepRenderHook )
{
	if ( !m_pPlayback )
		return;

	const std::string finishedPath = m_pPlayback->DisplayPath();
	const bool startForwardFired = m_bCurrentPlaybackStartForwardFired;
	m_bCurrentPlaybackStartForwardFired = false;

	if ( !bKeepRenderHook )
		RemoveMaterialSwapBuffersHook();

	// Clear the active pointer before an end forward can reenter the extension.
	WebmMaterial *pFinished = m_pPlayback;
	m_pPlayback = nullptr;
	if ( g_WebmPlayerDebug.GetBool() )
		pFinished->LogDiagnostics();
	delete pFinished;

	if ( bRestoreMaterialThreading )
		RestoreMaterialThreading();

	if ( reason == WebmStopReason::RuntimeError )
	{
		g_pSM->LogError( myself, "Playback of %s stopped after a decoder/render error", finishedPath.c_str() );
	}

	if ( bFireForward && startForwardFired && reason != WebmStopReason::ExtensionShutdown )
		FireEnd( finishedPath.c_str(), reason != WebmStopReason::NaturalEnd );
}

//-----------------------------------------------------------------------------
// Purpose: Notify scripts that a prepared movie has started.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::FireStart( const char *pszPath )
{
	if ( !m_pOnStart )
		return;
	m_pOnStart->PushString( pszPath );
	m_pOnStart->Execute( nullptr );
}

//-----------------------------------------------------------------------------
// Purpose: Report the finished path and interruption flag to scripts.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::FireEnd( const char *pszPath, bool bInterrupted )
{
	if ( !m_pOnEnd )
		return;
	m_pOnEnd->PushString( pszPath );
	m_pOnEnd->PushCell( bInterrupted ? 1 : 0 );
	m_pOnEnd->Execute( nullptr );
}

//-----------------------------------------------------------------------------
// Purpose: Stop silently before releasing forwards and runtime libraries.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::Shutdown()
{
	m_bPlayTransitionActive = false;
	m_bBlockingLoopActive = false;
	FinishCurrentPlayback( WebmStopReason::ExtensionShutdown, true, false );
	RemoveMaterialSwapBuffersHook();
	if ( m_pOnStart )
	{
		forwards->ReleaseForward( m_pOnStart );
		m_pOnStart = nullptr;
	}
	if ( m_pOnEnd )
	{
		forwards->ReleaseForward( m_pOnEnd );
		m_pOnEnd = nullptr;
	}
	// All decoder instances must be gone before unloading their entry points.
	VpxRuntime::Unload();
#if !defined( _WIN32 )
	SDLRuntime::Unload();
#endif
	materials = nullptr;
	m_pFileSystem = nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Parse optional rectangle and playback settings in console order.
//-----------------------------------------------------------------------------
void WebmPlayerExtension::HandlePlayCommand( const CCommand &command )
{
	if ( command.ArgC() < 2 || command.ArgC() > 10 )
	{
		Msg( "Usage: playwebmvideo <game-relative.webm> [fill_x=1] [fill_y=1] "
			 "[origin_x=0] [origin_y=0] [sound=1] [speed=1] "
			 "[blocking=0] [can_be_skipped=0]\n" );
		return;
	}

	WebmPlaybackOptions options;
	float *pFloatArguments[] = { &options.fillX, &options.fillY, &options.originX, &options.originY };
	for ( int iArgument = 0; iArgument < 4 && iArgument + 2 < command.ArgC(); ++iArgument )
	{
		if ( !ParseFloat( command.Arg( iArgument + 2 ), *pFloatArguments[iArgument] ) )
		{
			Msg( "playwebmvideo: argument %d is not a valid float\n", iArgument + 2 );
			return;
		}
	}
	if ( command.ArgC() >= 7 && !ParseBoolean( command.Arg( 6 ), options.playSound ) )
	{
		Msg( "playwebmvideo: sound must be 0/1 or false/true\n" );
		return;
	}
	if ( command.ArgC() >= 8 && !ParseFloat( command.Arg( 7 ), options.speed ) )
	{
		Msg( "playwebmvideo: speed is not a valid float\n" );
		return;
	}
	if ( command.ArgC() >= 9 && !ParseBoolean( command.Arg( 8 ), options.blocking ) )
	{
		Msg( "playwebmvideo: blocking must be 0/1 or false/true\n" );
		return;
	}
	if ( command.ArgC() >= 10 && !ParseBoolean( command.Arg( 9 ), options.canBeSkipped ) )
	{
		Msg( "playwebmvideo: can_be_skipped must be 0/1 or false/true\n" );
		return;
	}

	std::string error;
	if ( !Play( command.Arg( 1 ), options, error ) )
		Msg( "playwebmvideo: %s\n", error.c_str() );
}
