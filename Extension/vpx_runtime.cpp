#include "vpx_runtime.h"

#if defined( _WIN32 )
#include <Windows.h>
#endif

#include <cstdio>
#include <cstring>

namespace
{
#if defined( _WIN32 )
HMODULE g_hModule = nullptr;
int g_moduleAnchor = 0;
#endif

using Vp8DxFn = vpx_codec_iface_t *( * )();
using Vp9DxFn = vpx_codec_iface_t *( * )();
using DecoderInitFn = vpx_codec_err_t ( * )(
	vpx_codec_ctx_t *, vpx_codec_iface_t *, const vpx_codec_dec_cfg_t *, vpx_codec_flags_t, int );
using DecodeFn = vpx_codec_err_t ( * )( vpx_codec_ctx_t *, const uint8_t *, unsigned int, void *, long );
using GetFrameFn = vpx_image_t *( * )( vpx_codec_ctx_t *, vpx_codec_iter_t * );
using DestroyFn = vpx_codec_err_t ( * )( vpx_codec_ctx_t * );
using VersionFn = const char *( * )();

Vp8DxFn g_vp8Dx = nullptr;
Vp9DxFn g_vp9Dx = nullptr;
DecoderInitFn g_decoderInit = nullptr;
DecodeFn g_decode = nullptr;
GetFrameFn g_getFrame = nullptr;
DestroyFn g_destroy = nullptr;
VersionFn g_version = nullptr;

#if defined( _WIN32 )
//-----------------------------------------------------------------------------
// Purpose: Resolve a required libvpx export and identify missing symbols.
//-----------------------------------------------------------------------------
template <typename T> bool Resolve( T &pfnTarget, const char *pszName, std::string &error )
{
	pfnTarget = reinterpret_cast<T>( GetProcAddress( g_hModule, pszName ) );
	if ( pfnTarget )
		return true;

	char message[256];
	std::snprintf( message, sizeof( message ), "vpx.dll does not export %s", pszName );
	error = message;
	return false;
}

//-----------------------------------------------------------------------------
// Purpose: Locate the codec DLL beside the extension module.
//-----------------------------------------------------------------------------
std::string RuntimePath( const char *pszFileName )
{
	HMODULE hSelf = nullptr;
	if ( !GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			 reinterpret_cast<LPCSTR>( &g_moduleAnchor ), &hSelf ) )
	{
		return pszFileName;
	}

	char path[MAX_PATH];
	const DWORD length = GetModuleFileNameA( hSelf, path, sizeof( path ) );
	if ( !length || length >= sizeof( path ) )
		return pszFileName;

	char *pSlash = std::strrchr( path, '\\' );
	if ( !pSlash )
		pSlash = std::strrchr( path, '/' );
	if ( !pSlash )
		return pszFileName;

	pSlash[1] = '\0';
	return std::string( path ) + pszFileName;
}
#endif
}

//-----------------------------------------------------------------------------
// Purpose: Bind the complete libvpx interface before opening a decoder.
//-----------------------------------------------------------------------------
bool VpxRuntime::Load( std::string &error )
{
#if defined( _WIN32 )
	if ( g_hModule )
		return true;

	const std::string primary = RuntimePath( "vpx.dll" );
	g_hModule = LoadLibraryA( primary.c_str() );
	if ( !g_hModule )
	{
		const std::string alternate = RuntimePath( "libvpx.dll" );
		g_hModule = LoadLibraryA( alternate.c_str() );
	}
	if ( !g_hModule )
	{
		char message[512];
		std::snprintf( message, sizeof( message ), "Could not load %s (Windows error %lu)", primary.c_str(),
			static_cast<unsigned long>( GetLastError() ) );
		error = message;
		return false;
	}

	// Treat the export table as a unit so no partial binding survives failure.
	if ( !Resolve( g_vp8Dx, "vpx_codec_vp8_dx", error ) || !Resolve( g_vp9Dx, "vpx_codec_vp9_dx", error ) ||
		!Resolve( g_decoderInit, "vpx_codec_dec_init_ver", error ) || !Resolve( g_decode, "vpx_codec_decode", error ) ||
		!Resolve( g_getFrame, "vpx_codec_get_frame", error ) || !Resolve( g_destroy, "vpx_codec_destroy", error ) ||
		!Resolve( g_version, "vpx_codec_version_str", error ) )
	{
		Unload();
		return false;
	}
#else
	// The Linux extension links libvpx statically and hides its symbols, so the
	// result does not depend on a distribution's 32-bit libvpx package.
	g_vp8Dx = vpx_codec_vp8_dx;
	g_vp9Dx = vpx_codec_vp9_dx;
	g_decoderInit = vpx_codec_dec_init_ver;
	g_decode = vpx_codec_decode;
	g_getFrame = vpx_codec_get_frame;
	g_destroy = vpx_codec_destroy;
	g_version = vpx_codec_version_str;
#endif

	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Clear cached function pointers before unloading the library.
//-----------------------------------------------------------------------------
void VpxRuntime::Unload()
{
	g_vp8Dx = nullptr;
	g_vp9Dx = nullptr;
	g_decoderInit = nullptr;
	g_decode = nullptr;
	g_getFrame = nullptr;
	g_destroy = nullptr;
	g_version = nullptr;
#if defined( _WIN32 )
	if ( g_hModule )
	{
		FreeLibrary( g_hModule );
		g_hModule = nullptr;
	}
#endif
}

//-----------------------------------------------------------------------------
// Purpose: Check whether the decoder initializer is bound.
//-----------------------------------------------------------------------------
bool VpxRuntime::IsLoaded()
{
	return g_decoderInit != nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Expose the linked or loaded codec version for diagnostics.
//-----------------------------------------------------------------------------
const char *VpxRuntime::Version()
{
	return g_version ? g_version() : "unavailable";
}

//-----------------------------------------------------------------------------
// Purpose: Retrieve the VP8 decoder interface when available.
//-----------------------------------------------------------------------------
vpx_codec_iface_t *VpxRuntime::Vp8Decoder()
{
	return g_vp8Dx ? g_vp8Dx() : nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Retrieve the VP9 decoder interface when available.
//-----------------------------------------------------------------------------
vpx_codec_iface_t *VpxRuntime::Vp9Decoder()
{
	return g_vp9Dx ? g_vp9Dx() : nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Pass the header ABI version to the decoder initializer.
//-----------------------------------------------------------------------------
vpx_codec_err_t VpxRuntime::DecoderInit( vpx_codec_ctx_t *pContext, vpx_codec_iface_t *pInterface,
	const vpx_codec_dec_cfg_t *pConfig, vpx_codec_flags_t flags )
{
	if ( !g_decoderInit )
		return VPX_CODEC_ERROR;
	return g_decoderInit( pContext, pInterface, pConfig, flags, VPX_DECODER_ABI_VERSION );
}

//-----------------------------------------------------------------------------
// Purpose: Forward a compressed packet or flush request to libvpx.
//-----------------------------------------------------------------------------
vpx_codec_err_t VpxRuntime::Decode(
	vpx_codec_ctx_t *pContext, const uint8_t *pData, unsigned int dataSize, void *pUserPrivate, long deadline )
{
	return g_decode ? g_decode( pContext, pData, dataSize, pUserPrivate, deadline ) : VPX_CODEC_ERROR;
}

//-----------------------------------------------------------------------------
// Purpose: Advance the iterator over decoded images.
//-----------------------------------------------------------------------------
vpx_image_t *VpxRuntime::GetFrame( vpx_codec_ctx_t *pContext, vpx_codec_iter_t *pIterator )
{
	return g_getFrame ? g_getFrame( pContext, pIterator ) : nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Release internal codec allocations through the bound runtime.
//-----------------------------------------------------------------------------
vpx_codec_err_t VpxRuntime::Destroy( vpx_codec_ctx_t *pContext )
{
	return g_destroy ? g_destroy( pContext ) : VPX_CODEC_ERROR;
}
