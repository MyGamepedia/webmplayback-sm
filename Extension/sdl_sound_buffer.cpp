#include "sdl_sound_buffer.h"
#include "pulse_output.h"

#include <algorithm>
#include <cstring>

namespace
{
// One device period. It bounds both the output latency and the clock error.
const Uint16 AUDIO_PERIOD_FRAMES = 1024;

// A working device asks for data every period, even while the main thread is busy.
const double DEVICE_STALL_SECONDS = 2.0;
}

//-----------------------------------------------------------------------------
// Purpose: Open a paused output device for signed 16-bit PCM.
// Input  : nBufferBytes - ring size, a multiple of the sample frame size
//			&error - receives the SDL error on failure
// Output : new buffer, or null
//-----------------------------------------------------------------------------
SDLSoundBuffer *SDLSoundBuffer::Create( int nChannels, int nSampleRate, DWORD nBufferBytes, std::string &error )
{
	error.clear();
	if ( !SDLRuntime::Load( error ) )
		return nullptr;

	const SDLFunctions_t &sdl = SDLRuntime::Functions();

	// SDL counts subsystem users, so this does not disturb the engine's own audio.
	if ( sdl.InitSubSystem( SDL_INIT_AUDIO ) != 0 )
	{
		error = sdl.GetError();
		return nullptr;
	}

	SDLSoundBuffer *pBuffer = new SDLSoundBuffer();
	pBuffer->m_bSubSystemStarted = true;
	pBuffer->m_nFrameBytes = static_cast<DWORD>( nChannels ) * sizeof( short );
	pBuffer->m_nBytesPerSecond = pBuffer->m_nFrameBytes * nSampleRate;
	pBuffer->m_Ring.assign( nBufferBytes, 0 );

	SDL_AudioSpec desired{};
	SDL_AudioSpec obtained{};
	desired.freq = nSampleRate;
	desired.format = AUDIO_S16SYS;
	desired.channels = static_cast<Uint8>( nChannels );
	desired.samples = AUDIO_PERIOD_FRAMES;
	desired.callback = AudioCallback;
	desired.userdata = pBuffer;

	// Without allowed changes SDL converts to the hardware format itself.
	pBuffer->m_nDevice = sdl.OpenAudioDevice( nullptr, 0, &desired, &obtained, 0 );
	if ( pBuffer->m_nDevice == 0 )
	{
		// The game's SDL driver can allow only one output. Keep the engine's
		// device untouched and let the session audio server mix both streams.
		error = sdl.GetError();
		std::string pulseError;
		pBuffer->m_pPulse = new PulseOutput();
		if ( !pBuffer->m_pPulse->Open( nChannels, nSampleRate, pulseError ) )
		{
			error += "; PulseAudio: " + pulseError;
			pBuffer->Release();
			return nullptr;
		}
	}
	return pBuffer;
}

//-----------------------------------------------------------------------------
// Purpose: Destroy the buffer through its DirectSound-compatible interface.
//-----------------------------------------------------------------------------
void SDLSoundBuffer::Release()
{
	delete this;
}

//-----------------------------------------------------------------------------
// Purpose: Close the device before releasing the callback's backing storage.
//-----------------------------------------------------------------------------
SDLSoundBuffer::~SDLSoundBuffer()
{
	const SDLFunctions_t &sdl = SDLRuntime::Functions();

	delete m_pPulse;
	// Closing the device joins its thread, so no callback can outlive the ring.
	if ( m_nDevice != 0 )
		sdl.CloseAudioDevice( m_nDevice );
	if ( m_bSubSystemStarted )
		sdl.QuitSubSystem( SDL_INIT_AUDIO );
}

//-----------------------------------------------------------------------------
// Purpose: Route SDL's audio request to the buffer that owns the stream.
//-----------------------------------------------------------------------------
void SDLCALL SDLSoundBuffer::AudioCallback( void *pUserData, Uint8 *pStream, int nBytes )
{
	static_cast<SDLSoundBuffer *>( pUserData )->FillStream( pStream, static_cast<DWORD>( nBytes ) );
}

//-----------------------------------------------------------------------------
// Purpose: Hand the next ring section to SDL. Runs on the audio thread while
//			SDL holds the device lock.
//-----------------------------------------------------------------------------
void SDLSoundBuffer::FillStream( Uint8 *pStream, DWORD nBytes )
{
	// A new request means the previously submitted chunk has started to play.
	m_nAudibleStart = m_nSubmittedBytes - m_nLastChunkBytes;
	m_nAudibleBytes = m_nLastChunkBytes;
	m_LastCallbackTime = std::chrono::steady_clock::now();

	const DWORD nRingBytes = static_cast<DWORD>( m_Ring.size() );
	DWORD nOffset = static_cast<DWORD>( ( m_nStartOffset + m_nSubmittedBytes ) % nRingBytes );
	DWORD nRemaining = nBytes;
	while ( nRemaining > 0 )
	{
		const DWORD nCopyBytes = std::min( nRemaining, nRingBytes - nOffset );
		std::memcpy( pStream, &m_Ring[nOffset], nCopyBytes );

		// Every byte is played once. An underrun is silent instead of repeating it.
		std::memset( &m_Ring[nOffset], 0, nCopyBytes );
		pStream += nCopyBytes;
		nRemaining -= nCopyBytes;
		nOffset = ( nOffset + nCopyBytes ) % nRingBytes;
	}

	m_nSubmittedBytes += nBytes;
	m_nLastChunkBytes = nBytes;
}

//-----------------------------------------------------------------------------
// Purpose: Expose a wrapping ring range. The audio thread waits until Unlock().
//-----------------------------------------------------------------------------
HRESULT SDLSoundBuffer::Lock( DWORD nOffset, DWORD nBytes, void **ppFirst, DWORD *pnFirstBytes,
	void **ppSecond, DWORD *pnSecondBytes, DWORD )
{
	const DWORD nRingBytes = static_cast<DWORD>( m_Ring.size() );
	if ( nOffset >= nRingBytes || nBytes == 0 || nBytes > nRingBytes )
		return E_FAIL;

	if ( m_nDevice )
		SDLRuntime::Functions().LockAudioDevice( m_nDevice );
	*pnFirstBytes = std::min( nBytes, nRingBytes - nOffset );
	*ppFirst = &m_Ring[nOffset];
	*pnSecondBytes = nBytes - *pnFirstBytes;
	*ppSecond = *pnSecondBytes != 0 ? &m_Ring[0] : nullptr;
	return S_OK;
}

//-----------------------------------------------------------------------------
// Purpose: Allow the callback to consume newly written ring data.
//-----------------------------------------------------------------------------
HRESULT SDLSoundBuffer::Unlock( void *, DWORD, void *, DWORD )
{
	if ( m_nDevice )
		SDLRuntime::Functions().UnlockAudioDevice( m_nDevice );
	return S_OK;
}

//-----------------------------------------------------------------------------
// Purpose: Resume output and start monitoring device progress.
//-----------------------------------------------------------------------------
HRESULT SDLSoundBuffer::Play( DWORD, DWORD, DWORD )
{
	const SDLFunctions_t &sdl = SDLRuntime::Functions();

	// Give the device a full stall interval to deliver its first callback.
	if ( m_nDevice )
		sdl.LockAudioDevice( m_nDevice );
	m_LastCallbackTime = std::chrono::steady_clock::now();
	m_nAudibleStart = m_nReportedBytes;
	m_nAudibleBytes = 0;
	m_bPlaying = true;
	if ( m_nDevice )
		sdl.UnlockAudioDevice( m_nDevice );

	if ( m_pPulse )
	{
		// Queue the first PCM while corked, before starting the server clock.
		if ( !m_nSubmittedBytes && !m_pPulse->Poll( m_Ring, m_nStartOffset, m_nSubmittedBytes, m_nReportedBytes ) )
			return E_FAIL;
		return m_pPulse->SetPaused( false ) ? S_OK : E_FAIL;
	}
	sdl.PauseAudioDevice( m_nDevice, 0 );
	return S_OK;
}

//-----------------------------------------------------------------------------
// Purpose: Pause the active output without losing its cursor.
//-----------------------------------------------------------------------------
HRESULT SDLSoundBuffer::Stop()
{
	m_bPlaying = false;
	if ( m_pPulse )
		return m_pPulse->SetPaused( true ) ? S_OK : E_FAIL;
	SDLRuntime::Functions().PauseAudioDevice( m_nDevice, 1 );
	return S_OK;
}

//-----------------------------------------------------------------------------
// Purpose: Reset playback counters to a specified ring offset.
//-----------------------------------------------------------------------------
HRESULT SDLSoundBuffer::SetCurrentPosition( DWORD nPosition )
{
	if ( nPosition >= m_Ring.size() || nPosition % m_nFrameBytes != 0 )
		return E_FAIL;
	if ( m_pPulse && m_nSubmittedBytes )
		m_pPulse->Reset();

	const SDLFunctions_t &sdl = SDLRuntime::Functions();
	if ( m_nDevice )
		sdl.LockAudioDevice( m_nDevice );
	m_nStartOffset = nPosition;
	m_nSubmittedBytes = 0;
	m_nAudibleStart = 0;
	m_nReportedBytes = 0;
	m_nLastChunkBytes = 0;
	m_nAudibleBytes = 0;
	if ( m_nDevice )
		sdl.UnlockAudioDevice( m_nDevice );
	return S_OK;
}

//-----------------------------------------------------------------------------
// Purpose: Estimate the audible position inside the chunk owned by the device.
// Output : E_FAIL when the device stopped requesting data
//-----------------------------------------------------------------------------
HRESULT SDLSoundBuffer::GetCurrentPosition( DWORD *pnPlayCursor, DWORD *pnWriteCursor )
{
	const SDLFunctions_t &sdl = SDLRuntime::Functions();
	if ( m_nDevice )
		sdl.LockAudioDevice( m_nDevice );

	if ( m_pPulse && m_bPlaying )
	{
		const uint64_t nPrevious = m_nReportedBytes;
		if ( !m_pPulse->Poll( m_Ring, m_nStartOffset, m_nSubmittedBytes, m_nReportedBytes ) )
			return E_FAIL;
		if ( m_nReportedBytes != nPrevious )
			m_LastCallbackTime = std::chrono::steady_clock::now();
	}

	const double flElapsedSeconds = std::chrono::duration<double>(
		std::chrono::steady_clock::now() - m_LastCallbackTime ).count();
	const bool bStalled = m_bPlaying && flElapsedSeconds > DEVICE_STALL_SECONDS;

	// A stopped buffer keeps its cursor. Otherwise it must never move backwards,
	// because the caller would read that as an almost complete ring lap.
	if ( m_bPlaying && !m_pPulse )
	{
		const double flElapsedBytes = flElapsedSeconds * m_nBytesPerSecond;
		DWORD nAudibleBytes = flElapsedBytes < m_nAudibleBytes ?
			static_cast<DWORD>( flElapsedBytes ) : m_nAudibleBytes;
		nAudibleBytes -= nAudibleBytes % m_nFrameBytes;
		m_nReportedBytes = std::max( m_nReportedBytes, m_nAudibleStart + nAudibleBytes );
	}

	const DWORD nRingBytes = static_cast<DWORD>( m_Ring.size() );
	*pnPlayCursor = static_cast<DWORD>( ( m_nStartOffset + m_nReportedBytes ) % nRingBytes );
	*pnWriteCursor = static_cast<DWORD>( ( m_nStartOffset + m_nSubmittedBytes ) % nRingBytes );
	if ( m_nDevice )
		sdl.UnlockAudioDevice( m_nDevice );
	return bStalled ? E_FAIL : S_OK;
}
