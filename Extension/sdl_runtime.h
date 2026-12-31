#ifndef _INCLUDE_WEBMPLAYER_SDL_RUNTIME_H_
#define _INCLUDE_WEBMPLAYER_SDL_RUNTIME_H_

#include <SDL2/SDL.h>

#include <string>

//-----------------------------------------------------------------------------
// Purpose: Entry points of the SDL2 library used by the native Linux engine.
//-----------------------------------------------------------------------------
struct SDLFunctions_t
{
	decltype( &::SDL_InitSubSystem ) InitSubSystem;
	decltype( &::SDL_QuitSubSystem ) QuitSubSystem;
	decltype( &::SDL_GetError ) GetError;
	decltype( &::SDL_OpenAudioDevice ) OpenAudioDevice;
	decltype( &::SDL_CloseAudioDevice ) CloseAudioDevice;
	decltype( &::SDL_PauseAudioDevice ) PauseAudioDevice;
	decltype( &::SDL_LockAudioDevice ) LockAudioDevice;
	decltype( &::SDL_UnlockAudioDevice ) UnlockAudioDevice;
	decltype( &::SDL_PumpEvents ) PumpEvents;
	decltype( &::SDL_HasEvent ) HasEvent;
	decltype( &::SDL_FlushEvent ) FlushEvent;
	decltype( &::SDL_GetKeyboardState ) GetKeyboardState;
};

//-----------------------------------------------------------------------------
// Purpose: Borrows the engine's SDL2 instance. A second copy would have neither
//			the game window nor its keyboard state, so none is ever loaded.
//-----------------------------------------------------------------------------
class SDLRuntime final
{
public:
	static bool Load( std::string &error );
	static void Unload();
	static const SDLFunctions_t &Functions();

	static bool PumpWindowEvents();
	static bool IsKeyDown( SDL_Scancode nScancode );
};

#endif
