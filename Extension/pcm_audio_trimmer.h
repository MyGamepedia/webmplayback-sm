#ifndef _INCLUDE_WEBMPLAYER_PCM_AUDIO_TRIMMER_H_
#define _INCLUDE_WEBMPLAYER_PCM_AUDIO_TRIMMER_H_

class PcmAudioTrimmer final
{
public:
	void Reset( int channels, int sampleRate, unsigned long long codecDelayNs, long long fallbackInitialFrames );
	bool Apply( long long discardPaddingNs, short *pBuffer, int &sampleFrames );

	long long InitialFramesRemaining() const { return m_nInitialFramesRemaining; }
	static long long NanosecondsToFrames( unsigned long long nanoseconds, int sampleRate );

private:
	bool DiscardFromStart( short *pBuffer, int &sampleFrames, long long frames );

private:
	int m_nChannels = 0;
	int m_nSampleRate = 0;
	long long m_nInitialFramesRemaining = 0;
};

#endif
