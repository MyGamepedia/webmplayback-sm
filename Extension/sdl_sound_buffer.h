#ifndef _INCLUDE_WEBMPLAYER_SDL_SOUND_BUFFER_H_
#define _INCLUDE_WEBMPLAYER_SDL_SOUND_BUFFER_H_

#include "sdl_runtime.h"

#include <tier0/platform.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

// The subset of the DirectSound declarations used by WebmMaterial. Keeping the
// same contract lets both platforms share its streaming and A/V clock code.
typedef int HRESULT;

#define S_OK				0
#define E_FAIL				( -1 )
#define SUCCEEDED( hr )		( ( hr ) >= 0 )
#define FAILED( hr )		( ( hr ) < 0 )

#define DSBSIZE_MAX			0x0FFFFFFF
#define DSBPLAY_LOOPING		0x00000001

//-----------------------------------------------------------------------------
// Purpose: 16-bit PCM ring buffer with the behavior of a looping
//			IDirectSoundBuffer, played through SDL or a private PulseAudio stream.
//-----------------------------------------------------------------------------
class SDLSoundBuffer final
{
public:
	static SDLSoundBuffer *Create( int nChannels, int nSampleRate, DWORD nBufferBytes, std::string &error );
	void Release();

	HRESULT Lock( DWORD nOffset, DWORD nBytes, void **ppFirst, DWORD *pnFirstBytes,
		void **ppSecond, DWORD *pnSecondBytes, DWORD nFlags );
	HRESULT Unlock( void *pFirst, DWORD nFirstBytes, void *pSecond, DWORD nSecondBytes );

	HRESULT Play( DWORD nReserved, DWORD nPriority, DWORD nFlags );
	HRESULT Stop();
	HRESULT SetCurrentPosition( DWORD nPosition );
	HRESULT GetCurrentPosition( DWORD *pnPlayCursor, DWORD *pnWriteCursor );

private:
	SDLSoundBuffer() = default;
	~SDLSoundBuffer();

	static void SDLCALL AudioCallback( void *pUserData, Uint8 *pStream, int nBytes );
	void FillStream( Uint8 *pStream, DWORD nBytes );

private:
	std::vector<unsigned char> m_Ring;
	class PulseOutput *m_pPulse = nullptr;
	SDL_AudioDeviceID m_nDevice = 0;
	bool m_bSubSystemStarted = false;
	bool m_bPlaying = false;
	DWORD m_nFrameBytes = 0;
	DWORD m_nBytesPerSecond = 0;

	// Stream positions count bytes since the last SetCurrentPosition() call.
	DWORD m_nStartOffset = 0;
	uint64_t m_nSubmittedBytes = 0;
	uint64_t m_nAudibleStart = 0;
	uint64_t m_nReportedBytes = 0;
	DWORD m_nLastChunkBytes = 0;
	DWORD m_nAudibleBytes = 0;
	std::chrono::steady_clock::time_point m_LastCallbackTime{};
};

#endif
