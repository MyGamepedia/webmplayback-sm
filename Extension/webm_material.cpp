#include "webm_material.h"

#include <materialsystem/imaterial.h>
#include <materialsystem/imaterialsystem.h>
#include <tier0/dbg.h>
#include <tier1/KeyValues.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#if !defined( _WIN32 )
#include <unistd.h>
#endif

#include <tier0/memdbgon.h>

namespace
{
constexpr double kSoundBufferSeconds = 3.0;
constexpr double kAudioTargetSeconds = 1.0;
constexpr double kVideoReadAheadSeconds = 0.30;
constexpr size_t kDecodedVideoFrameTarget = 6;
constexpr int kMaxDemuxOperationsPerFrame = 4096;
constexpr double kPresentationToleranceSeconds = 0.001;

class MaximumTimer
{
public:
	//-----------------------------------------------------------------------------
	// Purpose: Track a peak duration across repeated calls.
	//-----------------------------------------------------------------------------
	explicit MaximumTimer( double &maximum ) : m_flMaximum( maximum ) {}

	//-----------------------------------------------------------------------------
	// Purpose: Include early exits in the maximum elapsed time.
	//-----------------------------------------------------------------------------
	~MaximumTimer()
	{
		const double milliseconds =
			std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - m_StartTime ).count();
		m_flMaximum = ( std::max )( m_flMaximum, milliseconds );
	}

private:
	double &m_flMaximum;
	std::chrono::steady_clock::time_point m_StartTime = std::chrono::steady_clock::now();
};

//-----------------------------------------------------------------------------
// Purpose: Round a video dimension up for procedural texture allocation.
//-----------------------------------------------------------------------------
int NextPowerOfTwo( int value )
{
	int result = 1;
	while ( result < value && result <= ( ( std::numeric_limits<int>::max )() / 2 ) )
		result <<= 1;
	return result;
}

#if defined( _WIN32 )
//-----------------------------------------------------------------------------
// Purpose: Choose a window for the DirectSound cooperative level.
//-----------------------------------------------------------------------------
HWND FindGameWindow()
{
	HWND window = FindWindowA( "Valve001", nullptr );
	if ( !window )
		window = GetActiveWindow();
	if ( !window )
		window = GetForegroundWindow();
	return window;
}
#endif

}

//-----------------------------------------------------------------------------
// Purpose: Bind one texture plane to its visible dimensions.
//-----------------------------------------------------------------------------
YuvTextureRegenerator::YuvTextureRegenerator( int plane, int imageWidth, int imageHeight )
	: m_nPlane( plane ), m_nImageWidth( imageWidth ), m_nImageHeight( imageHeight )
{
}

//-----------------------------------------------------------------------------
// Purpose: Borrow the staged image for the next texture download.
//-----------------------------------------------------------------------------
void YuvTextureRegenerator::SetImage( VPXDecoder::Image *pImage )
{
	m_pImage = pImage;
}

//-----------------------------------------------------------------------------
// Purpose: Pad the texture with neutral values and copy visible rows by stride.
//-----------------------------------------------------------------------------
void YuvTextureRegenerator::RegenerateTextureBits( ITexture *, IVTFTexture *pVtfTexture, Rect_t * )
{
	unsigned char *pDestination = pVtfTexture->ImageData();
	const int rowBytes = pVtfTexture->RowSizeInBytes( 0 );
	const unsigned char neutral = m_nPlane == 0 ? 16 : 128;
	for ( int y = 0; y < pVtfTexture->Height(); ++y )
		std::memset( pDestination + y * rowBytes, neutral, rowBytes );

	if ( !m_pImage || m_pImage->chromaShiftW != 1 || m_pImage->chromaShiftH != 1 || !m_pImage->planes[m_nPlane] )
	{
		m_pImage = nullptr;
		return;
	}

	unsigned char *pSource = m_pImage->planes[m_nPlane];
	const int sourceStride = m_pImage->linesize[m_nPlane];
	for ( int y = 0; y < m_nImageHeight; ++y )
	{
		std::memcpy( pDestination + y * rowBytes, pSource, m_nImageWidth );
		pSource += sourceStride;
	}
	m_pImage = nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Construct an idle player with no device resources.
//-----------------------------------------------------------------------------
WebmMaterial::WebmMaterial() = default;

//-----------------------------------------------------------------------------
// Purpose: Release resources even when initialization stopped partway through.
//-----------------------------------------------------------------------------
WebmMaterial::~WebmMaterial()
{
	Shutdown();
}

//-----------------------------------------------------------------------------
// Purpose: Select supported tracks and prepare the decoder and render targets.
//-----------------------------------------------------------------------------
bool WebmMaterial::Initialize( const char *pszDisplayPath, const char *pszPhysicalPath,
	const WebmPlaybackOptions &options, std::string &error, std::string &warning )
{
	m_DisplayPath = pszDisplayPath;
	m_PhysicalPath = pszPhysicalPath;
	m_Options = options;

	m_pReader = new WebmMkvReader( m_PhysicalPath.c_str() );
	if ( !m_pReader->IsOpen() )
	{
		error = "Could not open the resolved WebM file";
		return false;
	}

	m_pDemuxer = new WebMDemuxer( m_pReader );
	if ( !m_pDemuxer->isOpen() )
	{
		error = "libwebm could not parse the file or found no supported tracks";
		return false;
	}
	if ( m_pDemuxer->getVideoCodec() == WebMDemuxer::NO_VIDEO )
	{
		error = "The file has no VP8 or VP9 video track";
		return false;
	}

	m_nVideoWidth = m_pDemuxer->getWidth();
	m_nVideoHeight = m_pDemuxer->getHeight();
	if ( m_nVideoWidth <= 0 || m_nVideoHeight <= 0 || m_nVideoWidth > 16384 || m_nVideoHeight > 16384 )
	{
		error = "The WebM video dimensions are invalid or too large";
		return false;
	}

#if defined( _WIN32 )
	SYSTEM_INFO systemInfo{};
	GetSystemInfo( &systemInfo );
	const unsigned int processorCount = static_cast<unsigned int>( systemInfo.dwNumberOfProcessors );
#else
	const long onlineProcessors = sysconf( _SC_NPROCESSORS_ONLN );
	const unsigned int processorCount = onlineProcessors > 0 ? static_cast<unsigned int>( onlineProcessors ) : 1;
#endif
	const unsigned int threads = processorCount > 10 ? 8 : ( processorCount > 2 ? processorCount - 2 : 1 );
	m_pVideoDecoder = new VPXDecoder( *m_pDemuxer, threads );
	if ( !m_pVideoDecoder->isOpen() )
	{
		error = "libvpx could not initialize a decoder for this video track";
		return false;
	}

	if ( m_Options.playSound && m_pDemuxer->getAudioCodec() != WebMDemuxer::NO_AUDIO )
	{
		m_pAudioDecoder = new OpusVorbisDecoder( *m_pDemuxer );
		if ( !m_pAudioDecoder->isOpen() )
		{
			delete m_pAudioDecoder;
			m_pAudioDecoder = nullptr;
			warning = "The Opus/Vorbis track could not be initialized; continuing without sound";
		}
		else
		{
			m_Pcm.resize( static_cast<size_t>( m_pAudioDecoder->getBufferSamples() ) *
				static_cast<size_t>( m_pDemuxer->getChannels() ) );
			CreateSound( warning );
		}
	}

	return CreateVideoMaterial( error );
}

//-----------------------------------------------------------------------------
// Purpose: Connect three procedural YUV planes to the game's Bik shader.
//-----------------------------------------------------------------------------
bool WebmMaterial::CreateVideoMaterial( std::string &error )
{
	static unsigned int serial = 0;
	// A replacement may be created while the previous material is still registered.
	const unsigned int id = ++serial;

	m_nTextureWidth = NextPowerOfTwo( m_nVideoWidth );
	m_nTextureHeight = NextPowerOfTwo( m_nVideoHeight );
	if ( m_nTextureWidth < m_nVideoWidth || m_nTextureHeight < m_nVideoHeight )
	{
		error = "Could not choose power-of-two video texture dimensions";
		return false;
	}

	char yName[64];
	char cbName[64];
	char crName[64];
	char materialName[64];
	std::snprintf( yName, sizeof( yName ), "webmplayer_%u_y", id );
	std::snprintf( cbName, sizeof( cbName ), "webmplayer_%u_cb", id );
	std::snprintf( crName, sizeof( crName ), "webmplayer_%u_cr", id );
	std::snprintf( materialName, sizeof( materialName ), "webmplayer_%u", id );

	const int textureFlags = TEXTUREFLAGS_CLAMPS | TEXTUREFLAGS_CLAMPT | TEXTUREFLAGS_PROCEDURAL | TEXTUREFLAGS_NOMIP |
		TEXTUREFLAGS_NOLOD | TEXTUREFLAGS_SINGLECOPY;
	m_YTexture.InitProceduralTexture(
		yName, "VideoCacheTextures", m_nTextureWidth, m_nTextureHeight, IMAGE_FORMAT_I8, textureFlags );
	m_CbTexture.InitProceduralTexture( cbName, "VideoCacheTextures", ( m_nTextureWidth + 1 ) / 2,
		( m_nTextureHeight + 1 ) / 2, IMAGE_FORMAT_I8, textureFlags );
	m_CrTexture.InitProceduralTexture( crName, "VideoCacheTextures", ( m_nTextureWidth + 1 ) / 2,
		( m_nTextureHeight + 1 ) / 2, IMAGE_FORMAT_I8, textureFlags );
	if ( !m_YTexture.IsValid() || !m_CbTexture.IsValid() || !m_CrTexture.IsValid() )
	{
		error = "VMaterialSystem081 could not create the procedural YUV textures";
		return false;
	}

	m_pYRegenerator = new YuvTextureRegenerator( 0, m_nVideoWidth, m_nVideoHeight );
	m_pCbRegenerator = new YuvTextureRegenerator( 1, ( m_nVideoWidth + 1 ) / 2, ( m_nVideoHeight + 1 ) / 2 );
	m_pCrRegenerator = new YuvTextureRegenerator( 2, ( m_nVideoWidth + 1 ) / 2, ( m_nVideoHeight + 1 ) / 2 );
	m_YTexture->SetTextureRegenerator( m_pYRegenerator );
	m_CbTexture->SetTextureRegenerator( m_pCbRegenerator );
	m_CrTexture->SetTextureRegenerator( m_pCrRegenerator );

	KeyValues *pParameters = new KeyValues( "Bik" );
	pParameters->SetString( "$ytexture", yName );
	pParameters->SetString( "$cbtexture", cbName );
	pParameters->SetString( "$crtexture", crName );
	pParameters->SetInt( "$nofog", 1 );
	pParameters->SetInt( "$translucent", 1 );
	pParameters->SetInt( "$nolod", 1 );
	pParameters->SetInt( "$nomip", 1 );
	pParameters->SetInt( "$vertexcolor", 1 );
	pParameters->SetInt( "$vertexalpha", 1 );
	m_Material.Init( materialName, pParameters );
	if ( !m_Material.IsValid() || IsErrorMaterial( m_Material ) )
	{
		error = "The Black Mesa Bik shader could not create the YUV material";
		return false;
	}
	m_Material->Refresh();
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Size the PCM ring in complete sample frames and open the output device.
//-----------------------------------------------------------------------------
bool WebmMaterial::CreateSound( std::string &warning )
{
	if ( !m_pAudioDecoder )
		return false;

	const int channels = m_pDemuxer->getChannels();
	const double sampleRateValue = m_pDemuxer->getSampleRate();
	if ( ( channels != 1 && channels != 2 ) || sampleRateValue < 1.0 ||
		sampleRateValue > static_cast<double>( ( std::numeric_limits<DWORD>::max )() ) )
	{
		warning = "Audio is not mono/stereo PCM-compatible; continuing without sound";
		delete m_pAudioDecoder;
		m_pAudioDecoder = nullptr;
		m_Pcm.clear();
		return false;
	}

	const DWORD sampleRate = static_cast<DWORD>( std::lround( sampleRateValue ) );
#if defined( _WIN32 )
	HWND window = FindGameWindow();
	if ( !window || FAILED( DirectSoundCreate( nullptr, &m_pSoundDevice, nullptr ) ) ||
		FAILED( m_pSoundDevice->SetCooperativeLevel( window, DSSCL_PRIORITY ) ) )
	{
		warning = "DirectSound could not be initialized; continuing without sound";
		DestroySound();
		delete m_pAudioDecoder;
		m_pAudioDecoder = nullptr;
		m_Pcm.clear();
		return false;
	}
#endif

	// Round buffer sizes to whole interleaved frames on both platforms.
	const DWORD blockAlign = static_cast<DWORD>( channels ) * sizeof( short );
	const unsigned long long averageBytes = static_cast<unsigned long long>( sampleRate ) * blockAlign;
	const unsigned long long ringBytes =
		static_cast<unsigned long long>( std::ceil( static_cast<double>( averageBytes ) * kSoundBufferSeconds ) );
	if ( averageBytes == 0 || averageBytes > ( std::numeric_limits<DWORD>::max )() || ringBytes > DSBSIZE_MAX )
	{
		warning = "The audio format is too large for a DirectSound stream buffer";
		DestroySound();
		delete m_pAudioDecoder;
		m_pAudioDecoder = nullptr;
		m_Pcm.clear();
		return false;
	}
	m_nBytesPerSampleFrame = static_cast<int>( blockAlign );
	m_nSoundAverageBytesPerSecond = static_cast<DWORD>( averageBytes );

	m_nSoundBufferBytes = static_cast<DWORD>( ringBytes );
	m_nSoundBufferBytes -= m_nSoundBufferBytes % blockAlign;
	DWORD targetBytes = static_cast<DWORD>( std::lround( static_cast<double>( averageBytes ) * kAudioTargetSeconds ) );
	targetBytes -= targetBytes % blockAlign;
	m_nSoundTargetBufferedBytes =
		( std::max<DWORD> )( blockAlign, ( std::min<DWORD> )( targetBytes, m_nSoundBufferBytes * 3 / 4 ) );

#if defined( _WIN32 )
	WAVEFORMATEX format{};
	format.wFormatTag = WAVE_FORMAT_PCM;
	format.nChannels = static_cast<WORD>( channels );
	format.nSamplesPerSec = sampleRate;
	format.wBitsPerSample = 16;
	format.nBlockAlign = static_cast<WORD>( blockAlign );
	format.nAvgBytesPerSec = static_cast<DWORD>( averageBytes );

	DSBUFFERDESC description{};
	description.dwSize = sizeof( description );
	description.dwFlags = DSBCAPS_CTRLVOLUME | DSBCAPS_LOCSOFTWARE | DSBCAPS_GLOBALFOCUS;
	description.dwBufferBytes = m_nSoundBufferBytes;
	description.lpwfxFormat = &format;
	if ( FAILED( m_pSoundDevice->CreateSoundBuffer( &description, &m_pSoundBuffer, nullptr ) ) )
	{
		warning = "DirectSound could not create the stream buffer; continuing without sound";
		DestroySound();
		delete m_pAudioDecoder;
		m_pAudioDecoder = nullptr;
		m_Pcm.clear();
		return false;
	}
#else
	std::string soundError;
	m_pSoundBuffer =
		SDLSoundBuffer::Create( channels, static_cast<int>( sampleRate ), m_nSoundBufferBytes, soundError );
	if ( !m_pSoundBuffer )
	{
		warning = "Linux audio could not be initialized (" + soundError + "); continuing without sound";
		DestroySound();
		delete m_pAudioDecoder;
		m_pAudioDecoder = nullptr;
		m_Pcm.clear();
		return false;
	}
	if ( !soundError.empty() )
		warning = "SDL output unavailable (" + soundError + "); using PulseAudio";
#endif

	m_AudioResampler.Reset( channels, m_Options.speed );
	m_bAudioTailSilenced = false;
	m_bAudioClockComplete = false;
	m_nTotalAudioBytesPlayed = 0;
	if ( !ClearSoundBuffer() )
	{
		warning = "DirectSound could not initialize the stream buffer; continuing without sound";
		DestroySound();
		delete m_pAudioDecoder;
		m_pAudioDecoder = nullptr;
		m_Pcm.clear();
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Silence both spans of a potentially wrapping ring range.
//-----------------------------------------------------------------------------
bool WebmMaterial::ClearSoundRange( DWORD offset, DWORD bytes )
{
	if ( bytes == 0 )
		return true;
	if ( !m_pSoundBuffer || m_nSoundBufferBytes == 0 || offset >= m_nSoundBufferBytes || bytes > m_nSoundBufferBytes )
		return false;

	void *pFirstSpan = nullptr;
	void *pSecondSpan = nullptr;
	DWORD firstBytes = 0;
	DWORD secondBytes = 0;
	if ( FAILED( m_pSoundBuffer->Lock( offset, bytes, &pFirstSpan, &firstBytes, &pSecondSpan, &secondBytes, 0 ) ) )
		return false;
	if ( pFirstSpan )
		std::memset( pFirstSpan, 0, firstBytes );
	if ( pSecondSpan )
		std::memset( pSecondSpan, 0, secondBytes );
	return SUCCEEDED( m_pSoundBuffer->Unlock( pFirstSpan, firstBytes, pSecondSpan, secondBytes ) );
}

//-----------------------------------------------------------------------------
// Purpose: Initialize the entire looping buffer to silence.
//-----------------------------------------------------------------------------
bool WebmMaterial::ClearSoundBuffer()
{
	if ( !m_pSoundBuffer || m_nSoundBufferBytes == 0 )
		return false;
	return ClearSoundRange( 0, m_nSoundBufferBytes );
}

//-----------------------------------------------------------------------------
// Purpose: Stop playback before releasing the audio buffer and device.
//-----------------------------------------------------------------------------
void WebmMaterial::DestroySound()
{
	if ( m_pSoundBuffer )
	{
		m_pSoundBuffer->Stop();
		m_pSoundBuffer->Release();
		m_pSoundBuffer = nullptr;
	}
#if defined( _WIN32 )
	if ( m_pSoundDevice )
	{
		m_pSoundDevice->Release();
		m_pSoundDevice = nullptr;
	}
#endif
	m_bSoundStarted = false;
	m_bSoundPlayCursorValid = false;
	m_bAudioTailSilenced = false;
	m_nSoundBufferBytes = 0;
	m_nSoundWriteOffset = 0;
	m_nSoundBufferedBytes = 0;
	m_nSoundTargetBufferedBytes = 0;
	m_nSoundAverageBytesPerSecond = 0;
	m_nPreviousPlayCursor = 0;
	m_nBytesPerSampleFrame = 0;
	m_nTotalAudioBytesPlayed = 0;
	m_bAudioClockComplete = true;
	m_nPendingPcmOffsetSamples = 0;
	m_AudioResampler.Clear();
	m_ResampledPcm.clear();
	m_PendingPcm.clear();
}

//-----------------------------------------------------------------------------
// Purpose: Enter the priming phase once per playback session.
//-----------------------------------------------------------------------------
bool WebmMaterial::Start()
{
	if ( m_bStarted )
		return !m_bStopped;
	if ( !m_Material.IsValid() || !m_pVideoDecoder || !m_pDemuxer )
		return false;

	m_bStarted = true;
	m_bStopped = false;
	m_bEnded = false;
	m_State = PlaybackState::Priming;
	m_ResumeState = PlaybackState::Idle;
	m_flPlaybackTime = 0.0;
	m_bAudioClockComplete = m_pSoundBuffer == nullptr;
	m_nTotalAudioBytesPlayed = 0;
	m_bDecoderFlushed = false;
	m_PrimeStartedAt = std::chrono::steady_clock::now();
	m_PreviousTick = m_PrimeStartedAt;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Check whether the audio or video queue needs another packet.
//-----------------------------------------------------------------------------
bool WebmMaterial::NeedsMoreDemux( double targetTime ) const
{
	double lastVideoTimestamp = -1.0;
	if ( !m_DecodedVideoFrames.empty() )
		lastVideoTimestamp = ( std::max )( lastVideoTimestamp, m_DecodedVideoFrames.back().timestamp );
	if ( !m_DecoderTimestamps.empty() )
		lastVideoTimestamp = ( std::max )( lastVideoTimestamp, m_DecoderTimestamps.back() );
	if ( !m_VideoFrames.empty() )
		lastVideoTimestamp = ( std::max )( lastVideoTimestamp, m_VideoFrames.back()->time );

	const bool videoNeedsDecodedSupply =
		m_DecodedVideoFrames.size() < kDecodedVideoFrameTarget && m_VideoFrames.empty();
	const bool videoNeedsData = lastVideoTimestamp < targetTime || videoNeedsDecodedSupply;
	const bool audioNeedsData =
		m_pSoundBuffer && !m_bAudioClockComplete && QueuedAudioBytes() < m_nSoundTargetBufferedBytes;
	return videoNeedsData || audioNeedsData;
}

//-----------------------------------------------------------------------------
// Purpose: Count complete output frames waiting for ring space.
//-----------------------------------------------------------------------------
size_t WebmMaterial::PendingAudioFrames() const
{
	if ( m_nBytesPerSampleFrame <= 0 || m_nPendingPcmOffsetSamples >= m_PendingPcm.size() )
		return 0;
	const size_t channels = static_cast<size_t>( m_nBytesPerSampleFrame ) / sizeof( short );
	return channels == 0 ? 0 : ( m_PendingPcm.size() - m_nPendingPcmOffsetSamples ) / channels;
}

//-----------------------------------------------------------------------------
// Purpose: Combine the ring fill level with pending software output.
//-----------------------------------------------------------------------------
unsigned long long WebmMaterial::QueuedAudioBytes() const
{
	return static_cast<unsigned long long>( m_nSoundBufferedBytes ) +
		static_cast<unsigned long long>( PendingAudioFrames() ) * m_nBytesPerSampleFrame;
}

//-----------------------------------------------------------------------------
// Purpose: Check whether all queued audio has been consumed.
//-----------------------------------------------------------------------------
bool WebmMaterial::IsAudioDrained() const
{
	return !m_pSoundBuffer ||
		( m_nSoundBufferedBytes == 0 && PendingAudioFrames() == 0 && !m_AudioResampler.HasPendingInput( true ) );
}

//-----------------------------------------------------------------------------
// Purpose: Check for EOF across the demuxer and resampling pipeline.
//-----------------------------------------------------------------------------
bool WebmMaterial::IsAudioInputExhausted() const
{
	return m_pDemuxer && m_pDemuxer->isEOS() && PendingAudioFrames() == 0 && !m_AudioResampler.HasPendingInput( true );
}

//-----------------------------------------------------------------------------
// Purpose: Allow a short final buffer to start below the normal fill target.
//-----------------------------------------------------------------------------
bool WebmMaterial::IsAudioReadyToStart() const
{
	if ( !m_pSoundBuffer || m_bAudioClockComplete )
		return true;
	return m_nSoundBufferedBytes >= m_nSoundTargetBufferedBytes ||
		( IsAudioInputExhausted() && m_nSoundBufferedBytes > 0 );
}

//-----------------------------------------------------------------------------
// Purpose: Reset the device cursor for a new run after an underrun.
//-----------------------------------------------------------------------------
bool WebmMaterial::RebaseSoundBuffer()
{
	if ( !m_pSoundBuffer )
		return true;

	m_pSoundBuffer->Stop();
	m_bSoundStarted = false;
	m_bSoundPlayCursorValid = false;
	m_nSoundWriteOffset = 0;
	m_nSoundBufferedBytes = 0;
	m_nPreviousPlayCursor = 0;
	m_bAudioTailSilenced = false;
	if ( FAILED( m_pSoundBuffer->SetCurrentPosition( 0 ) ) )
		return false;
	return ClearSoundBuffer();
}

//-----------------------------------------------------------------------------
// Purpose: Continue from the last audio position using elapsed wall time.
//-----------------------------------------------------------------------------
void WebmMaterial::SwitchToFallbackClock()
{
	if ( m_pSoundBuffer )
		m_pSoundBuffer->Stop();
	m_bSoundStarted = false;
	m_bSoundPlayCursorValid = false;
	m_bAudioClockComplete = true;
	m_PreviousTick = std::chrono::steady_clock::now();
}

//-----------------------------------------------------------------------------
// Purpose: Advance media time only by valid PCM consumed since the last poll.
//-----------------------------------------------------------------------------
bool WebmMaterial::UpdateSoundPlaybackPosition()
{
	if ( !m_bSoundStarted || !m_pSoundBuffer || m_nSoundBufferBytes == 0 || m_nSoundAverageBytesPerSecond == 0 )
		return true;

	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	DWORD playCursor = 0;
	DWORD writeCursor = 0;
	if ( FAILED( m_pSoundBuffer->GetCurrentPosition( &playCursor, &writeCursor ) ) )
	{
#if defined( _WIN32 )
		return false;
#else
		// The device disappeared, for example with a restarted sound server. A frozen
		// audio clock would hang the video, so finish it silently on the system clock.
		Warning(
			"[webmplayer] %s: audio device stopped responding; continuing without sound\n", m_DisplayPath.c_str() );
		DestroySound();
		m_PreviousTick = now;
		return true;
#endif
	}
	if ( !m_bSoundPlayCursorValid )
	{
		m_nPreviousPlayCursor = playCursor;
		m_bSoundPlayCursorValid = true;
		m_LastSoundCursorPoll = now;
		return true;
	}

	const double elapsedSeconds = std::chrono::duration<double>( now - m_LastSoundCursorPoll ).count();
	m_LastSoundCursorPoll = now;
	const DWORD cursorDelta = playCursor >= m_nPreviousPlayCursor
		? playCursor - m_nPreviousPlayCursor
		: m_nSoundBufferBytes - m_nPreviousPlayCursor + playCursor;
	m_nPreviousPlayCursor = playCursor;
	// A modulo cursor alone cannot distinguish a short advance from a complete lap.
	const bool cursorMayHaveLapped =
		elapsedSeconds > 0.0 && elapsedSeconds * m_nSoundAverageBytesPerSecond >= m_nSoundBufferBytes;
	if ( cursorDelta == 0 && !cursorMayHaveLapped )
		return true;

	const DWORD bufferedBeforePoll = m_nSoundBufferedBytes;
	const DWORD validConsumed =
		cursorMayHaveLapped ? bufferedBeforePoll : ( std::min )( cursorDelta, bufferedBeforePoll );
	m_nTotalAudioBytesPlayed += validConsumed;
	m_nSoundBufferedBytes -= validConsumed;
	m_flPlaybackTime =
		static_cast<double>( m_nTotalAudioBytesPlayed ) / m_nSoundAverageBytesPerSecond * m_Options.speed;

	if ( bufferedBeforePoll != 0 && !cursorMayHaveLapped && cursorDelta < bufferedBeforePoll )
	{
		return true;
	}

	const bool naturalDrain = IsAudioInputExhausted();
	if ( !RebaseSoundBuffer() )
		return false;
	if ( naturalDrain )
	{
		SwitchToFallbackClock();
	}
	else
	{
		++m_nAudioUnderruns;
		m_State = PlaybackState::Rebuffering;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Copy interleaved PCM into one or two ring spans.
//-----------------------------------------------------------------------------
bool WebmMaterial::WriteAudio( const short *pSamples, int sampleFrames )
{
	if ( !m_pSoundBuffer || !pSamples || sampleFrames <= 0 || m_nBytesPerSampleFrame <= 0 )
		return false;
	if ( m_bAudioTailSilenced )
		return false;

	const unsigned long long byteCount = static_cast<unsigned long long>( sampleFrames ) * m_nBytesPerSampleFrame;
	if ( byteCount == 0 || byteCount > ( std::numeric_limits<DWORD>::max )() )
		return false;
	const DWORD bytes = static_cast<DWORD>( byteCount );
	if ( bytes > m_nSoundBufferBytes - m_nSoundBufferedBytes )
		return false;

	void *pFirstSpan = nullptr;
	void *pSecondSpan = nullptr;
	DWORD firstBytes = 0;
	DWORD secondBytes = 0;
	if ( FAILED( m_pSoundBuffer->Lock(
			 m_nSoundWriteOffset, bytes, &pFirstSpan, &firstBytes, &pSecondSpan, &secondBytes, 0 ) ) )
	{
		return false;
	}

	const unsigned char *pSource = reinterpret_cast<const unsigned char *>( pSamples );
	if ( pFirstSpan && firstBytes )
		std::memcpy( pFirstSpan, pSource, firstBytes );
	if ( pSecondSpan && secondBytes )
		std::memcpy( pSecondSpan, pSource + firstBytes, secondBytes );
	m_pSoundBuffer->Unlock( pFirstSpan, firstBytes, pSecondSpan, secondBytes );

	m_nSoundWriteOffset = ( m_nSoundWriteOffset + bytes ) % m_nSoundBufferBytes;
	m_nSoundBufferedBytes += bytes;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Resample enough input to approach the audio fill target.
//-----------------------------------------------------------------------------
bool WebmMaterial::GeneratePendingAudio( bool endOfInput )
{
	if ( !m_pSoundBuffer || m_nBytesPerSampleFrame <= 0 )
		return true;

	const unsigned long long queuedBytes = QueuedAudioBytes();
	if ( queuedBytes >= m_nSoundTargetBufferedBytes )
		return true;
	const unsigned long long missingBytes = m_nSoundTargetBufferedBytes - queuedBytes;
	const size_t maxFrames =
		static_cast<size_t>( ( missingBytes + m_nBytesPerSampleFrame - 1 ) / m_nBytesPerSampleFrame );
	if ( !m_AudioResampler.Produce( maxFrames, endOfInput, m_ResampledPcm ) )
		return false;
	if ( m_ResampledPcm.empty() )
		return true;

	if ( m_nPendingPcmOffsetSamples != 0 )
	{
		m_PendingPcm.erase( m_PendingPcm.begin(), m_PendingPcm.begin() + m_nPendingPcmOffsetSamples );
		m_nPendingPcmOffsetSamples = 0;
	}
	if ( m_ResampledPcm.size() > m_PendingPcm.max_size() - m_PendingPcm.size() )
		return false;
	try
	{
		m_PendingPcm.insert( m_PendingPcm.end(), m_ResampledPcm.begin(), m_ResampledPcm.end() );
	}
	catch ( ... )
	{
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Move as many complete frames as will fit into the device ring.
//-----------------------------------------------------------------------------
bool WebmMaterial::DrainPendingAudio()
{
	if ( !m_pSoundBuffer || m_nBytesPerSampleFrame <= 0 )
		return true;
	const size_t pendingFrames = PendingAudioFrames();
	if ( pendingFrames == 0 )
	{
		m_PendingPcm.clear();
		m_nPendingPcmOffsetSamples = 0;
		return true;
	}

	const DWORD freeBytes = m_nSoundBufferBytes - m_nSoundBufferedBytes;
	const size_t writableFrames =
		( std::min<size_t> )( pendingFrames, freeBytes / static_cast<DWORD>( m_nBytesPerSampleFrame ) );
	if ( writableFrames == 0 )
		return true;
	const int channels = m_nBytesPerSampleFrame / static_cast<int>( sizeof( short ) );
	if ( !WriteAudio( m_PendingPcm.data() + m_nPendingPcmOffsetSamples, static_cast<int>( writableFrames ) ) )
	{
		return false;
	}

	m_nPendingPcmOffsetSamples += writableFrames * static_cast<size_t>( channels );
	if ( m_nPendingPcmOffsetSamples == m_PendingPcm.size() )
	{
		m_PendingPcm.clear();
		m_nPendingPcmOffsetSamples = 0;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Prevent old ring contents from playing past the final sample.
//-----------------------------------------------------------------------------
bool WebmMaterial::SilenceAudioTailIfReady()
{
	if ( !m_pSoundBuffer || m_bAudioTailSilenced )
		return true;
	if ( !m_pDemuxer )
		return false;

	// Only silence the remaining ring after all resampled output has been written.
	const bool inputExhausted =
		m_pDemuxer->isEOS() && PendingAudioFrames() == 0 && !m_AudioResampler.HasPendingInput( true );
	if ( !inputExhausted )
		return true;
	if ( m_nSoundBufferedBytes > m_nSoundBufferBytes )
		return false;

	const DWORD freeBytes = m_nSoundBufferBytes - m_nSoundBufferedBytes;
	if ( freeBytes != 0 && !ClearSoundRange( m_nSoundWriteOffset, freeBytes ) )
		return false;

	m_bAudioTailSilenced = true;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Start the primed device and establish its initial cursor.
//-----------------------------------------------------------------------------
bool WebmMaterial::StartSoundIfReady()
{
	if ( !m_pSoundBuffer || m_bAudioClockComplete || m_bSoundStarted )
		return true;
	if ( !IsAudioReadyToStart() || m_nSoundBufferedBytes == 0 )
		return false;

	if ( FAILED( m_pSoundBuffer->SetCurrentPosition( 0 ) ) )
		return false;
	if ( FAILED( m_pSoundBuffer->Play( 0, 0, DSBPLAY_LOOPING ) ) )
		return false;

	DWORD playCursor = 0;
	DWORD writeCursor = 0;
	if ( FAILED( m_pSoundBuffer->GetCurrentPosition( &playCursor, &writeCursor ) ) )
	{
		m_pSoundBuffer->Stop();
		return false;
	}

	m_bSoundStarted = true;
	m_nPreviousPlayCursor = playCursor;
	m_bSoundPlayCursorValid = true;
	m_LastSoundCursorPoll = std::chrono::steady_clock::now();
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Feed both decoders within a bounded amount of work per update.
//-----------------------------------------------------------------------------
bool WebmMaterial::PumpDemux( double targetTime )
{
	if ( m_pSoundBuffer && !m_bAudioClockComplete &&
		( !DrainPendingAudio() || !GeneratePendingAudio( m_pDemuxer->isEOS() ) || !DrainPendingAudio() ) )
	{
		return false;
	}

	int operations = 0;
	while ( !m_pDemuxer->isEOS() && NeedsMoreDemux( targetTime ) && operations++ < kMaxDemuxOperationsPerFrame )
	{
		WebMFrame *pVideoFrame = new WebMFrame();
		WebMFrame *pAudioFrame = m_pSoundBuffer && !m_bAudioClockComplete ? &m_AudioFrame : nullptr;
		if ( !m_pDemuxer->readFrame( pVideoFrame, pAudioFrame ) )
		{
			delete pVideoFrame;
			if ( !m_pDemuxer->isEOS() )
				return false;
			break;
		}

		if ( pVideoFrame->isValid() )
			m_VideoFrames.push_back( pVideoFrame );
		else
			delete pVideoFrame;

		if ( pAudioFrame && pAudioFrame->isValid() )
		{
			int sampleFrames = 0;
			if ( !m_pAudioDecoder->getPCMS16( *pAudioFrame, m_Pcm.data(), sampleFrames ) ||
				( sampleFrames > 0 && !m_AudioResampler.Push( m_Pcm.data(), sampleFrames ) ) ||
				!GeneratePendingAudio( false ) || !DrainPendingAudio() )
			{
				return false;
			}
		}
	}

	if ( m_pSoundBuffer && !m_bAudioClockComplete &&
		( !GeneratePendingAudio( m_pDemuxer->isEOS() ) || !DrainPendingAudio() || !SilenceAudioTailIfReady() ) )
	{
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Take ownership of visible YUV rows before libvpx reuses them.
//-----------------------------------------------------------------------------
bool WebmMaterial::CopyDecodedImage( const VPXDecoder::Image &image, double timestamp, DecodedVideoFrame &frame )
{
	if ( image.w != m_nVideoWidth || image.h != m_nVideoHeight || image.chromaShiftW != 1 || image.chromaShiftH != 1 )
	{
		return false;
	}

	const int widths[3] = { m_nVideoWidth, ( m_nVideoWidth + 1 ) / 2, ( m_nVideoWidth + 1 ) / 2 };
	const int heights[3] = { m_nVideoHeight, ( m_nVideoHeight + 1 ) / 2, ( m_nVideoHeight + 1 ) / 2 };
	frame.timestamp = timestamp;
	try
	{
		for ( int plane = 0; plane < 3; ++plane )
			frame.planes[plane].resize( static_cast<size_t>( widths[plane] ) * heights[plane] );
	}
	catch ( ... )
	{
		return false;
	}

	for ( int plane = 0; plane < 3; ++plane )
	{
		const long long stride = image.linesize[plane];
		const long long strideMagnitude = stride < 0 ? -stride : stride;
		if ( !image.planes[plane] || strideMagnitude < widths[plane] )
			return false;

		const unsigned char *pSource = image.planes[plane];
		unsigned char *pDestination = frame.planes[plane].data();
		for ( int row = 0; row < heights[plane]; ++row )
		{
			std::memcpy( pDestination + static_cast<size_t>( row ) * widths[plane], pSource, widths[plane] );
			pSource += image.linesize[plane];
		}
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Pair each available image with its queued presentation timestamp.
//-----------------------------------------------------------------------------
bool WebmMaterial::CollectDecodedImages()
{
	for ( ;; )
	{
		const VPXDecoder::IMAGE_ERROR result = m_pVideoDecoder->getImage( m_DecodedImage );
		if ( result == VPXDecoder::NO_FRAME )
			return true;
		if ( result == VPXDecoder::UNSUPPORTED_FRAME || m_DecoderTimestamps.empty() )
			return false;

		DecodedVideoFrame decoded;
		// Copy each borrowed image before submitting another compressed packet.
		const double timestamp = m_DecoderTimestamps.front();
		m_DecoderTimestamps.pop_front();
		if ( !CopyDecodedImage( m_DecodedImage, timestamp, decoded ) )
			return false;
		m_DecodedVideoFrames.push_back( std::move( decoded ) );
	}
}

//-----------------------------------------------------------------------------
// Purpose: Decode ahead and flush delayed frames once at end of stream.
//-----------------------------------------------------------------------------
bool WebmMaterial::DecodeVideoLookahead()
{
	while ( m_DecodedVideoFrames.size() < kDecodedVideoFrameTarget )
	{
		if ( !m_VideoFrames.empty() )
		{
			WebMFrame *pPacket = m_VideoFrames.front();
			m_VideoFrames.pop_front();
			// Threaded VP9 can return an older image on this decode call.
			m_DecoderTimestamps.push_back( pPacket->time );
			const bool bDecoded = m_pVideoDecoder->decode( *pPacket );
			delete pPacket;
			if ( !bDecoded || !CollectDecodedImages() )
				return false;
			continue;
		}

		if ( m_pDemuxer->isEOS() && !m_bDecoderFlushed )
		{
			m_bDecoderFlushed = true;
			if ( !m_pVideoDecoder->flush() || !CollectDecodedImages() )
				return false;
			if ( !m_DecoderTimestamps.empty() )
			{
				m_nVideoFramesDropped += m_DecoderTimestamps.size();
				m_DecoderTimestamps.clear();
			}
		}
		break;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Move owned plane data into stable storage for texture regeneration.
//-----------------------------------------------------------------------------
bool WebmMaterial::UploadDecodedFrame( DecodedVideoFrame &&frame )
{
	MaximumTimer timer( m_flMaxTextureUploadMilliseconds );
	const int widths[3] = { m_nVideoWidth, ( m_nVideoWidth + 1 ) / 2, ( m_nVideoWidth + 1 ) / 2 };
	const int heights[3] = { m_nVideoHeight, ( m_nVideoHeight + 1 ) / 2, ( m_nVideoHeight + 1 ) / 2 };

	std::memset( &m_StagedImage, 0, sizeof( m_StagedImage ) );
	m_StagedImage.w = m_nVideoWidth;
	m_StagedImage.h = m_nVideoHeight;
	m_StagedImage.chromaShiftW = 1;
	m_StagedImage.chromaShiftH = 1;
	for ( int plane = 0; plane < 3; ++plane )
	{
		const size_t expected = static_cast<size_t>( widths[plane] ) * heights[plane];
		if ( frame.planes[plane].size() != expected )
			return false;
		// The regenerator borrows these bytes until the next upload.
		m_StagedPlanes[plane] = std::move( frame.planes[plane] );
		m_StagedImage.planes[plane] = m_StagedPlanes[plane].data();
		m_StagedImage.linesize[plane] = widths[plane];
	}

	m_pYRegenerator->SetImage( &m_StagedImage );
	m_pCbRegenerator->SetImage( &m_StagedImage );
	m_pCrRegenerator->SetImage( &m_StagedImage );
	m_YTexture->Download();
	m_CbTexture->Download();
	m_CrTexture->Download();
	m_bImageReady = true;
	m_flLastPresentedVideoTimestamp = frame.timestamp;
	++m_nVideoFramesPresented;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Stage the first available image before starting the media clock.
//-----------------------------------------------------------------------------
bool WebmMaterial::PresentFirstVideoFrame()
{
	if ( m_bImageReady || m_DecodedVideoFrames.empty() )
		return true;
	DecodedVideoFrame frame = std::move( m_DecodedVideoFrames.front() );
	m_DecodedVideoFrames.pop_front();
	return UploadDecodedFrame( std::move( frame ) );
}

//-----------------------------------------------------------------------------
// Purpose: Skip superseded images and upload the newest frame due for display.
//-----------------------------------------------------------------------------
bool WebmMaterial::PresentDueVideoFrames()
{
	DecodedVideoFrame selected;
	uint64_t dueFrames = 0;
	for ( ;; )
	{
		while ( !m_DecodedVideoFrames.empty() &&
			m_DecodedVideoFrames.front().timestamp <= m_flPlaybackTime + kPresentationToleranceSeconds )
		{
			selected = std::move( m_DecodedVideoFrames.front() );
			m_DecodedVideoFrames.pop_front();
			++dueFrames;
		}

		// If every decoded frame was already late, keep decoding dependencies while
		// the media clock is fixed. Only the newest due image is uploaded below.
		if ( !m_DecodedVideoFrames.empty() || m_VideoFrames.empty() )
			break;
		if ( !DecodeVideoLookahead() )
			return false;
	}

	if ( dueFrames == 0 )
		return true;
	if ( dueFrames > 1 )
		m_nVideoFramesDropped += dueFrames - 1;
	return UploadDecodedFrame( std::move( selected ) );
}

//-----------------------------------------------------------------------------
// Purpose: Check for outstanding packets, delayed frames or decoded images.
//-----------------------------------------------------------------------------
bool WebmMaterial::HasPendingVideo() const
{
	return !m_VideoFrames.empty() || !m_DecodedVideoFrames.empty() || !m_DecoderTimestamps.empty() ||
		( m_pDemuxer && m_pDemuxer->isEOS() && !m_bDecoderFlushed );
}

//-----------------------------------------------------------------------------
// Purpose: Start the playback clock after the initial presentation pass.
//-----------------------------------------------------------------------------
bool WebmMaterial::BeginPlaying()
{
	if ( m_pSoundBuffer && !m_bAudioClockComplete )
	{
		if ( IsAudioInputExhausted() && m_nSoundBufferedBytes == 0 )
			SwitchToFallbackClock();
		else if ( !StartSoundIfReady() )
			return false;
	}
	if ( !m_pSoundBuffer || m_bAudioClockComplete )
		m_PreviousTick = std::chrono::steady_clock::now();
	m_State = PlaybackState::Playing;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Stop updates following a playback error.
//-----------------------------------------------------------------------------
void WebmMaterial::MarkFailed()
{
	if ( m_pSoundBuffer )
		m_pSoundBuffer->Stop();
	m_bSoundStarted = false;
	m_bSoundPlayCursorValid = false;
	m_bStopped = true;
	m_bEnded = false;
	m_State = PlaybackState::Failed;
}

//-----------------------------------------------------------------------------
// Purpose: Record natural completion separately from playback failure.
//-----------------------------------------------------------------------------
void WebmMaterial::MarkFinished()
{
	if ( m_pSoundBuffer )
		m_pSoundBuffer->Stop();
	m_bSoundStarted = false;
	m_bSoundPlayCursorValid = false;
	m_bStopped = true;
	m_bEnded = true;
	m_State = PlaybackState::Finished;
}

//-----------------------------------------------------------------------------
// Purpose: Advance priming, playback and underrun recovery against the media clock.
//-----------------------------------------------------------------------------
bool WebmMaterial::UpdateInternal()
{
	if ( !Start() || m_bStopped )
		return false;
	if ( m_State == PlaybackState::Paused )
		return true;

	if ( m_State == PlaybackState::Ready && !BeginPlaying() )
	{
		MarkFailed();
		return false;
	}

	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	if ( m_State == PlaybackState::Playing && m_pSoundBuffer && !m_bAudioClockComplete &&
		!UpdateSoundPlaybackPosition() )
	{
		MarkFailed();
		return false;
	}
	if ( m_State == PlaybackState::Playing && ( !m_pSoundBuffer || m_bAudioClockComplete ) )
	{
		const double realSeconds = std::chrono::duration<double>( now - m_PreviousTick ).count();
		m_PreviousTick = now;
		if ( realSeconds > 0.0 && std::isfinite( realSeconds ) )
			m_flPlaybackTime += realSeconds * m_Options.speed;
	}

	const double targetTime = m_flPlaybackTime + kVideoReadAheadSeconds;
	if ( !PumpDemux( targetTime ) || !DecodeVideoLookahead() )
	{
		MarkFailed();
		return false;
	}

	if ( m_pSoundBuffer && !m_bAudioClockComplete && IsAudioInputExhausted() && m_nSoundBufferedBytes == 0 )
		SwitchToFallbackClock();

	if ( m_State == PlaybackState::Priming )
	{
		if ( !PresentFirstVideoFrame() )
		{
			MarkFailed();
			return false;
		}
		const bool videoPrimed =
			m_bImageReady && ( m_DecodedVideoFrames.size() + 1 >= kDecodedVideoFrameTarget || m_bDecoderFlushed );
		if ( videoPrimed && IsAudioReadyToStart() )
		{
			m_flPrimeDurationMilliseconds =
				std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - m_PrimeStartedAt )
					.count();
			m_State = PlaybackState::Ready;
			return true;
		}
	}
	else if ( m_State == PlaybackState::Rebuffering )
	{
		// Catch video up to the frozen audio master before restarting the device.
		if ( !PresentDueVideoFrames() )
		{
			MarkFailed();
			return false;
		}
		if ( IsAudioReadyToStart() )
		{
			if ( m_pSoundBuffer && !m_bAudioClockComplete && !StartSoundIfReady() )
			{
				MarkFailed();
				return false;
			}
			if ( !m_pSoundBuffer || m_bAudioClockComplete )
				m_PreviousTick = std::chrono::steady_clock::now();
			m_State = PlaybackState::Playing;
		}
	}

	// Demuxing, resampling, VP9 decode, and texture upload can themselves take a
	// noticeable amount of time on a cold Qt startup. Refresh the audio master
	// immediately before choosing a video frame, not only at Update() entry.
	if ( m_State == PlaybackState::Playing && m_pSoundBuffer && !m_bAudioClockComplete && m_bSoundStarted &&
		!UpdateSoundPlaybackPosition() )
	{
		MarkFailed();
		return false;
	}

	if ( m_State == PlaybackState::Playing && !PresentDueVideoFrames() )
	{
		MarkFailed();
		return false;
	}

	const double duration = m_pDemuxer->getLength();
	if ( m_pDemuxer->isEOS() && !HasPendingVideo() && IsAudioDrained() &&
		( duration <= 0.0 || m_flPlaybackTime + kPresentationToleranceSeconds >= duration ) )
	{
		MarkFinished();
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Measure the complete cost of a playback update.
//-----------------------------------------------------------------------------
bool WebmMaterial::Update()
{
	MaximumTimer timer( m_flMaxUpdateMilliseconds );
	return UpdateInternal();
}

//-----------------------------------------------------------------------------
// Purpose: Map the normalized destination rectangle into the current viewport.
//-----------------------------------------------------------------------------
void WebmMaterial::Draw()
{
	MaximumTimer timer( m_flMaxDrawMilliseconds );
	if ( !m_bImageReady || !m_Material.IsValid() || !materials )
		return;

	CMatRenderContextPtr context( materials );
	if ( !context )
		return;

	int viewportX = 0;
	int viewportY = 0;
	int viewportWidth = 0;
	int viewportHeight = 0;
	context->GetViewport( viewportX, viewportY, viewportWidth, viewportHeight );
	const int x = viewportX + static_cast<int>( std::lround( viewportWidth * m_Options.originX ) );
	const int y = viewportY + static_cast<int>( std::lround( viewportHeight * m_Options.originY ) );
	const int width = static_cast<int>( std::lround( viewportWidth * m_Options.fillX ) );
	const int height = static_cast<int>( std::lround( viewportHeight * m_Options.fillY ) );
	if ( width <= 0 || height <= 0 )
		return;

	context->DrawScreenSpaceRectangle( m_Material, x, y, width, height, 0.0f, 0.0f,
		static_cast<float>( m_nVideoWidth - 1 ), static_cast<float>( m_nVideoHeight - 1 ), m_nTextureWidth,
		m_nTextureHeight );
}

//-----------------------------------------------------------------------------
// Purpose: Suspend the device and preserve the playback state for resumption.
//-----------------------------------------------------------------------------
void WebmMaterial::SetPaused( bool paused )
{
	if ( !m_bStarted || m_bStopped || IsPaused() == paused )
		return;

	if ( paused )
	{
		if ( m_State == PlaybackState::Playing && m_pSoundBuffer && !m_bAudioClockComplete && m_bSoundStarted &&
			!UpdateSoundPlaybackPosition() )
		{
			MarkFailed();
			return;
		}
		m_ResumeState = m_State;
		if ( m_pSoundBuffer && m_bSoundStarted )
			m_pSoundBuffer->Stop();
		m_State = PlaybackState::Paused;
		return;
	}

	m_State = m_ResumeState;
	if ( m_State == PlaybackState::Playing && m_pSoundBuffer && !m_bAudioClockComplete && m_bSoundStarted )
	{
		DWORD playCursor = 0;
		DWORD writeCursor = 0;
		if ( FAILED( m_pSoundBuffer->GetCurrentPosition( &playCursor, &writeCursor ) ) ||
			FAILED( m_pSoundBuffer->Play( 0, 0, DSBPLAY_LOOPING ) ) )
		{
			MarkFailed();
			return;
		}
		m_nPreviousPlayCursor = playCursor;
		m_bSoundPlayCursorValid = true;
		m_LastSoundCursorPoll = std::chrono::steady_clock::now();
	}
	if ( m_State == PlaybackState::Playing && ( !m_pSoundBuffer || m_bAudioClockComplete ) )
		m_PreviousTick = std::chrono::steady_clock::now();
}

//-----------------------------------------------------------------------------
// Purpose: Bound the blocking loop delay by the next frame deadline.
//-----------------------------------------------------------------------------
unsigned int WebmMaterial::SuggestedWaitMilliseconds() const
{
	if ( m_State == PlaybackState::Priming || m_State == PlaybackState::Rebuffering )
		return 0;
	if ( m_State == PlaybackState::Paused )
		return 5;
	if ( m_State != PlaybackState::Playing || m_DecodedVideoFrames.empty() )
		return 1;

	const double mediaSeconds = m_DecodedVideoFrames.front().timestamp - m_flPlaybackTime;
	if ( mediaSeconds <= kPresentationToleranceSeconds || m_Options.speed <= 0.0f )
		return 1;
	const double realMilliseconds = mediaSeconds * 1000.0 / m_Options.speed;
	return static_cast<unsigned int>( ( std::max )( 1.0, ( std::min )( 5.0, std::floor( realMilliseconds ) ) ) );
}

//-----------------------------------------------------------------------------
// Purpose: Track the slowest blocking presentation.
//-----------------------------------------------------------------------------
void WebmMaterial::RecordSwapDuration( double milliseconds )
{
	if ( milliseconds > 0.0 && std::isfinite( milliseconds ) )
		m_flMaxSwapMilliseconds = ( std::max )( m_flMaxSwapMilliseconds, milliseconds );
}

//-----------------------------------------------------------------------------
// Purpose: Report timing, queue depth and synchronization at the end of playback.
//-----------------------------------------------------------------------------
void WebmMaterial::LogDiagnostics() const
{
	const char *pszStateName = "unknown";
	switch ( m_State )
	{
	case PlaybackState::Idle:
		pszStateName = "idle";
		break;
	case PlaybackState::Priming:
		pszStateName = "priming";
		break;
	case PlaybackState::Ready:
		pszStateName = "ready";
		break;
	case PlaybackState::Playing:
		pszStateName = "playing";
		break;
	case PlaybackState::Rebuffering:
		pszStateName = "rebuffering";
		break;
	case PlaybackState::Paused:
		pszStateName = "paused";
		break;
	case PlaybackState::Finished:
		pszStateName = "finished";
		break;
	case PlaybackState::Failed:
		pszStateName = "failed";
		break;
	}

	const double bufferedMilliseconds = m_nSoundAverageBytesPerSecond == 0
		? 0.0
		: static_cast<double>( m_nSoundBufferedBytes ) * 1000.0 / m_nSoundAverageBytesPerSecond;
	const double avDeltaMilliseconds = ( m_flLastPresentedVideoTimestamp - m_flPlaybackTime ) * 1000.0;
	Msg( "[webmplayer] %s: state=%s prime=%.2fms max_update=%.2fms "
		 "max_draw=%.2fms max_upload=%.2fms max_swap=%.2fms underruns=%llu "
		 "presented=%llu dropped=%llu audio_buffer=%.2fms master=%.3fs "
		 "video_pts=%.3fs av_delta=%.2fms\n",
		m_DisplayPath.c_str(), pszStateName, m_flPrimeDurationMilliseconds, m_flMaxUpdateMilliseconds,
		m_flMaxDrawMilliseconds, m_flMaxTextureUploadMilliseconds, m_flMaxSwapMilliseconds,
		static_cast<unsigned long long>( m_nAudioUnderruns ),
		static_cast<unsigned long long>( m_nVideoFramesPresented ),
		static_cast<unsigned long long>( m_nVideoFramesDropped ), bufferedMilliseconds, m_flPlaybackTime,
		m_flLastPresentedVideoTimestamp, avDeltaMilliseconds );
}

//-----------------------------------------------------------------------------
// Purpose: Release queued packets and discard their timestamp associations.
//-----------------------------------------------------------------------------
void WebmMaterial::ClearQueuedFrames()
{
	while ( !m_VideoFrames.empty() )
	{
		delete m_VideoFrames.front();
		m_VideoFrames.pop_front();
	}
	m_DecoderTimestamps.clear();
	m_DecodedVideoFrames.clear();
}

//-----------------------------------------------------------------------------
// Purpose: Detach regenerators before releasing textures and decoder storage.
//-----------------------------------------------------------------------------
void WebmMaterial::Shutdown()
{
	m_bStopped = true;
	m_State = PlaybackState::Failed;
	DestroySound();
	ClearQueuedFrames();

	// The textures may outlive this player. Disconnect their callbacks first.
	if ( m_YTexture.IsValid() )
		m_YTexture->SetTextureRegenerator( nullptr );
	if ( m_CbTexture.IsValid() )
		m_CbTexture->SetTextureRegenerator( nullptr );
	if ( m_CrTexture.IsValid() )
		m_CrTexture->SetTextureRegenerator( nullptr );

	IMaterial *pOldMaterial = m_Material;
	m_Material.Shutdown();
	if ( pOldMaterial )
		pOldMaterial->DeleteIfUnreferenced();

	if ( m_YTexture.IsValid() )
		m_YTexture.Shutdown( true );
	if ( m_CbTexture.IsValid() )
		m_CbTexture.Shutdown( true );
	if ( m_CrTexture.IsValid() )
		m_CrTexture.Shutdown( true );

	delete m_pYRegenerator;
	delete m_pCbRegenerator;
	delete m_pCrRegenerator;
	m_pYRegenerator = nullptr;
	m_pCbRegenerator = nullptr;
	m_pCrRegenerator = nullptr;

	delete m_pAudioDecoder;
	delete m_pVideoDecoder;
	delete m_pDemuxer;
	delete m_pReader;
	m_pAudioDecoder = nullptr;
	m_pVideoDecoder = nullptr;
	m_pDemuxer = nullptr;
	m_pReader = nullptr;
	m_Pcm.clear();
	m_ResampledPcm.clear();
	m_PendingPcm.clear();
	m_nPendingPcmOffsetSamples = 0;
	for ( int plane = 0; plane < 3; ++plane )
		m_StagedPlanes[plane].clear();
}
