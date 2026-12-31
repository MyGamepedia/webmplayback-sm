#ifndef _INCLUDE_WEBMPLAYER_MATERIAL_H_
#define _INCLUDE_WEBMPLAYER_MATERIAL_H_

#include "pcm_speed_resampler.h"
#include "OpusVorbisDecoder.hpp"
#include "VPXDecoder.hpp"
#include "WebMDemuxer.hpp"
#include "webm_reader.h"

#include <materialsystem/MaterialSystemUtil.h>
#include <materialsystem/itexture.h>


#if defined( _WIN32 )
#include <Windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <dsound.h>
#else
#include "sdl_sound_buffer.h"
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

struct WebmPlaybackOptions
{
	float fillX = 1.0f;
	float fillY = 1.0f;
	float originX = 0.0f;
	float originY = 0.0f;
	bool playSound = true;
	float speed = 1.0f;
	bool blocking = false;
	bool canBeSkipped = false;
};

class YuvTextureRegenerator final : public ITextureRegenerator
{
public:
	YuvTextureRegenerator( int plane, int imageWidth, int imageHeight );

	void RegenerateTextureBits( ITexture *pTexture, IVTFTexture *pVtfTexture, Rect_t *pSubRect ) override;
	//-----------------------------------------------------------------------------
	// Purpose: Leave destruction to the player that owns this regenerator.
	//-----------------------------------------------------------------------------
	void Release() override {}

	void SetImage( VPXDecoder::Image *pImage );

private:
	int m_nPlane;
	int m_nImageWidth;
	int m_nImageHeight;
	VPXDecoder::Image *m_pImage = nullptr;
};

class WebmMaterial final
{
public:
	enum class PlaybackState
	{
		Idle,
		Priming,
		Ready,
		Playing,
		Rebuffering,
		Paused,
		Finished,
		Failed
	};

	WebmMaterial();
	~WebmMaterial();

	bool Initialize( const char *pszDisplayPath, const char *pszPhysicalPath, const WebmPlaybackOptions &options,
		std::string &error, std::string &warning );
	bool Start();
	bool Update();
	void Draw();
	void SetPaused( bool paused );
	unsigned int SuggestedWaitMilliseconds() const;
	void RecordSwapDuration( double milliseconds );
	void LogDiagnostics() const;

	bool IsPaused() const { return m_State == PlaybackState::Paused; }
	bool IsFinished() const { return m_bEnded; }
	bool CanBeSkipped() const { return m_Options.canBeSkipped; }
	const std::string &DisplayPath() const { return m_DisplayPath; }

private:
	struct DecodedVideoFrame
	{
		double timestamp = 0.0;
		std::vector<unsigned char> planes[3];
	};

	bool CreateVideoMaterial( std::string &error );
	bool CreateSound( std::string &warning );
	void DestroySound();
	bool ClearSoundRange( DWORD offset, DWORD bytes );
	bool ClearSoundBuffer();
	bool UpdateSoundPlaybackPosition();
	bool WriteAudio( const short *pSamples, int sampleFrames );
	bool GeneratePendingAudio( bool endOfInput );
	bool DrainPendingAudio();
	bool SilenceAudioTailIfReady();
	size_t PendingAudioFrames() const;
	unsigned long long QueuedAudioBytes() const;
	bool IsAudioDrained() const;
	bool IsAudioInputExhausted() const;
	bool IsAudioReadyToStart() const;
	bool StartSoundIfReady();
	bool RebaseSoundBuffer();
	void SwitchToFallbackClock();
	bool NeedsMoreDemux( double targetTime ) const;
	bool PumpDemux( double targetTime );
	bool CollectDecodedImages();
	bool DecodeVideoLookahead();
	bool CopyDecodedImage( const VPXDecoder::Image &image, double timestamp, DecodedVideoFrame &frame );
	bool UploadDecodedFrame( DecodedVideoFrame &&frame );
	bool PresentFirstVideoFrame();
	bool PresentDueVideoFrames();
	bool BeginPlaying();
	bool UpdateInternal();
	bool HasPendingVideo() const;
	void MarkFailed();
	void MarkFinished();
	void ClearQueuedFrames();
	void Shutdown();

private:
	std::string m_DisplayPath;
	std::string m_PhysicalPath;
	WebmPlaybackOptions m_Options;

	WebmMkvReader *m_pReader = nullptr;
	WebMDemuxer *m_pDemuxer = nullptr;
	VPXDecoder *m_pVideoDecoder = nullptr;
	OpusVorbisDecoder *m_pAudioDecoder = nullptr;
	WebMFrame m_AudioFrame;
	VPXDecoder::Image m_DecodedImage{};
	VPXDecoder::Image m_StagedImage{};
	PcmSpeedResampler m_AudioResampler;
	std::deque<WebMFrame *> m_VideoFrames;
	std::deque<double> m_DecoderTimestamps;
	std::deque<DecodedVideoFrame> m_DecodedVideoFrames;
	std::vector<short> m_Pcm;
	std::vector<short> m_ResampledPcm;
	std::vector<short> m_PendingPcm;
	size_t m_nPendingPcmOffsetSamples = 0;
	std::vector<unsigned char> m_StagedPlanes[3];

	CMaterialReference m_Material;
	CTextureReference m_YTexture;
	CTextureReference m_CbTexture;
	CTextureReference m_CrTexture;
	YuvTextureRegenerator *m_pYRegenerator = nullptr;
	YuvTextureRegenerator *m_pCbRegenerator = nullptr;
	YuvTextureRegenerator *m_pCrRegenerator = nullptr;

	int m_nVideoWidth = 0;
	int m_nVideoHeight = 0;
	int m_nTextureWidth = 0;
	int m_nTextureHeight = 0;
	bool m_bImageReady = false;

#if defined( _WIN32 )
	IDirectSound *m_pSoundDevice = nullptr;
	IDirectSoundBuffer *m_pSoundBuffer = nullptr;
#else
	SDLSoundBuffer *m_pSoundBuffer = nullptr;
#endif
	DWORD m_nSoundBufferBytes = 0;
	DWORD m_nSoundWriteOffset = 0;
	DWORD m_nSoundBufferedBytes = 0;
	DWORD m_nSoundTargetBufferedBytes = 0;
	DWORD m_nSoundAverageBytesPerSecond = 0;
	DWORD m_nPreviousPlayCursor = 0;
	int m_nBytesPerSampleFrame = 0;
	bool m_bSoundStarted = false;
	bool m_bSoundPlayCursorValid = false;
	bool m_bAudioTailSilenced = false;
	bool m_bAudioClockComplete = false;
	bool m_bDecoderFlushed = false;
	uint64_t m_nTotalAudioBytesPlayed = 0;
	std::chrono::steady_clock::time_point m_LastSoundCursorPoll{};

	bool m_bStarted = false;
	bool m_bStopped = false;
	bool m_bEnded = false;
	PlaybackState m_State = PlaybackState::Idle;
	PlaybackState m_ResumeState = PlaybackState::Idle;
	double m_flPlaybackTime = 0.0;
	std::chrono::steady_clock::time_point m_PreviousTick{};
	std::chrono::steady_clock::time_point m_PrimeStartedAt{};

	double m_flPrimeDurationMilliseconds = 0.0;
	double m_flMaxUpdateMilliseconds = 0.0;
	double m_flMaxDrawMilliseconds = 0.0;
	double m_flMaxTextureUploadMilliseconds = 0.0;
	double m_flMaxSwapMilliseconds = 0.0;
	double m_flLastPresentedVideoTimestamp = 0.0;
	uint64_t m_nVideoFramesPresented = 0;
	uint64_t m_nVideoFramesDropped = 0;
	uint64_t m_nAudioUnderruns = 0;
};

#endif
