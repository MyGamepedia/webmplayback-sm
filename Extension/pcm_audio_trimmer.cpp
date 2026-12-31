#include "pcm_audio_trimmer.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace
{
constexpr unsigned long long kNanosecondsPerSecond = 1000000000ULL;

//-----------------------------------------------------------------------------
// Purpose: Compute the unsigned magnitude even for the most negative signed value.
//-----------------------------------------------------------------------------
unsigned long long SignedMagnitude( long long value )
{
	if ( value >= 0 )
		return static_cast<unsigned long long>( value );
	return static_cast<unsigned long long>( -( value + 1 ) ) + 1;
}
}

//-----------------------------------------------------------------------------
// Purpose: Round a duration to sample frames with saturation on overflow.
//-----------------------------------------------------------------------------
long long PcmAudioTrimmer::NanosecondsToFrames( unsigned long long nanoseconds, int sampleRate )
{
	if ( sampleRate <= 0 || nanoseconds == 0 )
		return 0;

	const unsigned long long rate = static_cast<unsigned long long>( sampleRate );
	// Split the duration before multiplying so long streams cannot wrap the product.
	const unsigned long long wholeSeconds = nanoseconds / kNanosecondsPerSecond;
	const unsigned long long remainder = nanoseconds % kNanosecondsPerSecond;
	const unsigned long long maximum = static_cast<unsigned long long>( ( std::numeric_limits<long long>::max )() );
	if ( wholeSeconds > maximum / rate )
		return ( std::numeric_limits<long long>::max )();

	const unsigned long long wholeFrames = wholeSeconds * rate;
	const unsigned long long partialFrames = ( remainder * rate + kNanosecondsPerSecond / 2 ) / kNanosecondsPerSecond;
	if ( wholeFrames > maximum - partialFrames )
		return ( std::numeric_limits<long long>::max )();
	return static_cast<long long>( wholeFrames + partialFrames );
}

//-----------------------------------------------------------------------------
// Purpose: Prefer the container delay over the decoder pre-skip.
//-----------------------------------------------------------------------------
void PcmAudioTrimmer::Reset(
	int channels, int sampleRate, unsigned long long codecDelayNs, long long fallbackInitialFrames )
{
	m_nChannels = channels;
	m_nSampleRate = sampleRate;
	m_nInitialFramesRemaining = codecDelayNs != 0 ? NanosecondsToFrames( codecDelayNs, sampleRate )
												  : ( std::max<long long> )( 0, fallbackInitialFrames );
}

//-----------------------------------------------------------------------------
// Purpose: Remove a leading interval while keeping all channels aligned.
//-----------------------------------------------------------------------------
bool PcmAudioTrimmer::DiscardFromStart( short *pBuffer, int &sampleFrames, long long requestedFrames )
{
	if ( requestedFrames <= 0 || sampleFrames == 0 )
		return true;
	if ( !pBuffer || sampleFrames < 0 || m_nChannels <= 0 )
		return false;

	const int discard = static_cast<int>( ( std::min<long long> )( requestedFrames, sampleFrames ) );
	const int remaining = sampleFrames - discard;
	if ( remaining > 0 )
	{
		std::memmove( pBuffer, pBuffer + static_cast<size_t>( discard ) * m_nChannels,
			static_cast<size_t>( remaining ) * m_nChannels * sizeof( short ) );
	}
	sampleFrames = remaining;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Trim initial delay and signed block padding before resampling.
//-----------------------------------------------------------------------------
bool PcmAudioTrimmer::Apply( long long discardPaddingNs, short *pBuffer, int &sampleFrames )
{
	if ( sampleFrames < 0 || m_nChannels <= 0 || m_nSampleRate <= 0 || ( sampleFrames > 0 && !pBuffer ) )
	{
		return false;
	}

	// Codec delay can span several packets. Carry the unused part forward.
	if ( m_nInitialFramesRemaining > 0 )
	{
		const long long discard = ( std::min<long long> )( m_nInitialFramesRemaining, sampleFrames );
		if ( !DiscardFromStart( pBuffer, sampleFrames, discard ) )
			return false;
		m_nInitialFramesRemaining -= discard;
	}

	if ( discardPaddingNs == 0 || sampleFrames == 0 )
		return true;

	const long long discardFrames = NanosecondsToFrames( SignedMagnitude( discardPaddingNs ), m_nSampleRate );
	if ( discardPaddingNs < 0 )
		return DiscardFromStart( pBuffer, sampleFrames, discardFrames );

	sampleFrames -= static_cast<int>( ( std::min<long long> )( discardFrames, sampleFrames ) );
	return true;
}
