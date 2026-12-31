#include "sdl_runtime.h"

#include <dlfcn.h>

namespace
{
const char *const SDL_LIBRARY_NAME = "libSDL2-2.0.so.0";

void *g_pSDLModule = nullptr;
SDLFunctions_t g_SDLFunctions{};

//-----------------------------------------------------------------------------
// Purpose: Resolve one SDL function and describe the missing name on failure.
//-----------------------------------------------------------------------------
template <typename T>
bool Resolve( T &pfnTarget, const char *pszName, std::string &error )
{
	pfnTarget = reinterpret_cast<T>( dlsym( g_pSDLModule, pszName ) );
	if ( pfnTarget )
		return true;

	error = std::string( SDL_LIBRARY_NAME ) + " does not export " + pszName;
	return false;
}
}

//-----------------------------------------------------------------------------
// Purpose: Reference the SDL2 module already loaded by the engine.
// Input  : &error - receives the reason on failure
// Output : true when every required function is available
//-----------------------------------------------------------------------------
bool SDLRuntime::Load( std::string &error )
{
	if ( g_pSDLModule )
		return true;

	// The library has a SONAME, so this also finds a copy opened by full path.
	g_pSDLModule = dlopen( SDL_LIBRARY_NAME, RTLD_NOW | RTLD_NOLOAD );
	if ( !g_pSDLModule )
	{
		error = std::string( SDL_LIBRARY_NAME ) + " is not loaded by the game";
		return false;
	}

	if ( !Resolve( g_SDLFunctions.InitSubSystem, "SDL_InitSubSystem", error ) ||
		!Resolve( g_SDLFunctions.QuitSubSystem, "SDL_QuitSubSystem", error ) ||
		!Resolve( g_SDLFunctions.GetError, "SDL_GetError", error ) ||
		!Resolve( g_SDLFunctions.OpenAudioDevice, "SDL_OpenAudioDevice", error ) ||
		!Resolve( g_SDLFunctions.CloseAudioDevice, "SDL_CloseAudioDevice", error ) ||
		!Resolve( g_SDLFunctions.PauseAudioDevice, "SDL_PauseAudioDevice", error ) ||
		!Resolve( g_SDLFunctions.LockAudioDevice, "SDL_LockAudioDevice", error ) ||
		!Resolve( g_SDLFunctions.UnlockAudioDevice, "SDL_UnlockAudioDevice", error ) ||
		!Resolve( g_SDLFunctions.PumpEvents, "SDL_PumpEvents", error ) ||
		!Resolve( g_SDLFunctions.HasEvent, "SDL_HasEvent", error ) ||
		!Resolve( g_SDLFunctions.FlushEvent, "SDL_FlushEvent", error ) ||
		!Resolve( g_SDLFunctions.GetKeyboardState, "SDL_GetKeyboardState", error ) )
	{
		Unload();
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Drop the module reference taken by Load().
//-----------------------------------------------------------------------------
void SDLRuntime::Unload()
{
	g_SDLFunctions = SDLFunctions_t{};
	if ( g_pSDLModule )
	{
		dlclose( g_pSDLModule );
		g_pSDLModule = nullptr;
	}
}

const SDLFunctions_t &SDLRuntime::Functions()
{
	return g_SDLFunctions;
}

//-----------------------------------------------------------------------------
// Purpose: Collect window events while a blocking video owns the main thread.
//			They stay in the SDL queue for the engine to handle afterwards.
// Output : false when the user asked to close the game
//-----------------------------------------------------------------------------
bool SDLRuntime::PumpWindowEvents()
{
	g_SDLFunctions.PumpEvents();

	// Mouse movement can fill the bounded queue during a long video, after which
	// SDL would discard key releases and quit requests.
	g_SDLFunctions.FlushEvent( SDL_MOUSEMOTION );
	return g_SDLFunctions.HasEvent( SDL_QUIT ) != SDL_TRUE;
}

//-----------------------------------------------------------------------------
// Purpose: Read the key state as of the last processed window event.
//-----------------------------------------------------------------------------
bool SDLRuntime::IsKeyDown( SDL_Scancode nScancode )
{
	int nKeyCount = 0;
	const Uint8 *pKeyboardState = g_SDLFunctions.GetKeyboardState( &nKeyCount );
	return pKeyboardState && nScancode < nKeyCount && pKeyboardState[nScancode] != 0;
}
