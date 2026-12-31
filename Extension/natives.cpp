#include "extension.h"

namespace
{
//-----------------------------------------------------------------------------
// Purpose: Translate SourcePawn cells into playback options and report errors.
//-----------------------------------------------------------------------------
cell_t Native_PlayWebmVideo( IPluginContext *pContext, const cell_t *pParams )
{
	char *pszPath = nullptr;
	const int nativeError = pContext->LocalToString( pParams[1], &pszPath );
	if ( nativeError != SP_ERROR_NONE )
		return pContext->ThrowNativeErrorEx( nativeError, "Could not read the WebM path" );

	WebmPlaybackOptions options;
	options.fillX = sp_ctof( pParams[2] );
	options.fillY = sp_ctof( pParams[3] );
	options.originX = sp_ctof( pParams[4] );
	options.originY = sp_ctof( pParams[5] );
	options.playSound = pParams[6] != 0;
	options.speed = sp_ctof( pParams[7] );
	// Older callers omit the two trailing flags.
	options.blocking = pParams[0] >= 8 ? pParams[8] != 0 : false;
	options.canBeSkipped = pParams[0] >= 9 ? pParams[9] != 0 : false;

	std::string error;
	if ( !g_WebmPlayer.Play( pszPath, options, error ) )
		return pContext->ThrowNativeError( "Could not play WebM: %s", error.c_str() );
	return 1;
}

//-----------------------------------------------------------------------------
// Purpose: Return the pause result as a SourcePawn cell.
//-----------------------------------------------------------------------------
cell_t Native_PauseCurrentWebmVideo( IPluginContext *, const cell_t * )
{
	return g_WebmPlayer.Pause() ? 1 : 0;
}

//-----------------------------------------------------------------------------
// Purpose: Return the resume result as a SourcePawn cell.
//-----------------------------------------------------------------------------
cell_t Native_UnpauseCurrentWebmVideo( IPluginContext *, const cell_t * )
{
	return g_WebmPlayer.Unpause() ? 1 : 0;
}
}

const sp_nativeinfo_t g_WebmPlayerNatives[] = {
	{ "PlayWebmVideo", Native_PlayWebmVideo },
	{ "PauseCurrentWebmVideo", Native_PauseCurrentWebmVideo },
	{ "UnpauseCurrentWebmVideo", Native_UnpauseCurrentWebmVideo },
	{ nullptr, nullptr },
};
