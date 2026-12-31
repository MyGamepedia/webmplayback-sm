#if defined _webmplayer_included
	#endinput
#endif
#define _webmplayer_included

/**
 * Starts playback of a loose WebM file from the game's GAME path. Playback is
 * non-blocking unless bBlocking is true. Starting another non-blocking video
 * replaces the current one.
 *
 * Supported video/audio: VP8 or VP9 with optional Opus or Vorbis audio.
 * The current renderer requires 8-bit YUV420 video.
 *
 * @param path       Path relative to the game folder, for example media/video.webm.
 * @param fillX      Destination width as a fraction of the current viewport.
 * @param fillY      Destination height as a fraction of the current viewport.
 * @param originX    Destination X origin as a fraction of the viewport width.
 * @param originY    Destination Y origin as a fraction of the viewport height.
 * @param playSound  Whether the optional audio track should be played.
 * @param speed      Playback speed. Must be finite and greater than zero.
 * @param bBlocking  Block the calling/main thread and present frames until exit.
 * @param bCanBeSkipped  Allow Esc, Space, or Return/Enter to abort playback.
 * @return           True when playback was successfully started.
 * @error            Invalid arguments, inaccessible file, or decoder initialization failure.
 */
native bool PlayWebmVideo( const char[] path,
		float fillX = 1.0,
		float fillY = 1.0,
		float originX = 0.0,
		float originY = 0.0,
		bool playSound = true,
		float speed = 1.0,
		bool bBlocking = false,
		bool bCanBeSkipped = false );

/** Pauses the active WebM. Returns false if none is active or it is already paused. */
native bool PauseCurrentWebmVideo();

/** Resumes the active WebM. Returns false if none is active or it is not paused. */
native bool UnpauseCurrentWebmVideo();

/** Called synchronously after a WebM has successfully started. */
forward void OnWebmVideoStart( const char[] path );

/**
 * Called exactly once after a started WebM finishes or is interrupted. It is
 * intentionally not emitted while the extension itself is unloading.
 *
 * @param path          Path passed to PlayWebmVideo.
 * @param bInterrupted  False for natural EOF; true for skip, replacement,
 *                      window quit, or runtime error.
 */
forward void OnWebmVideoEnd( const char[] path, bool bInterrupted );

public Extension __ext_webmplayer =
{
	name = "WebM Player",
	file = "webmplayer.ext",
#if defined AUTOLOAD_EXTENSIONS
	autoload = 1,
#else
	autoload = 0,
#endif
#if defined REQUIRE_EXTENSIONS
	required = 1,
#else
	required = 0,
#endif
};

#if !defined REQUIRE_EXTENSIONS
//-----------------------------------------------------------------------------
// Purpose: Allow plugins to load when the optional extension is absent.
//-----------------------------------------------------------------------------
public void __ext_webmplayer_SetNTVOptional()
{
	MarkNativeAsOptional( "PlayWebmVideo" );
	MarkNativeAsOptional( "PauseCurrentWebmVideo" );
	MarkNativeAsOptional( "UnpauseCurrentWebmVideo" );
}
#endif
