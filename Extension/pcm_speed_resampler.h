#ifndef _INCLUDE_WEBMPLAYER_PCM_SPEED_RESAMPLER_H_
#define _INCLUDE_WEBMPLAYER_PCM_SPEED_RESAMPLER_H_

#include <cstddef>
#include <vector>

class PcmSpeedResampler final
{
public:
	void Reset( int channels, double speed );
	void Clear();

	bool Push( const short *pInput, int inputFrames );
	bool Produce( size_t maxOutputFrames, bool endOfInput, std::vector<short> &output );
	bool HasPendingInput( bool endOfInput ) const;

private:
	void CompactInput( bool endOfInput );

private:
	int m_nChannels = 0;
	double m_flSpeed = 1.0;
	double m_flSourcePosition = 0.0;
	std::vector<short> m_Input;
};

#endif
