#include "pcm_speed_resampler.h"

#include <algorithm>
#include <cmath>

//-----------------------------------------------------------------------------
// Purpose: Begin a new stream at the requested source step.
//-----------------------------------------------------------------------------
void PcmSpeedResampler::Reset( int channels, double speed )
{
	Clear();
	m_nChannels = channels;
	m_flSpeed = speed;
}

//-----------------------------------------------------------------------------
// Purpose: Discard buffered samples and fractional phase.
//-----------------------------------------------------------------------------
void PcmSpeedResampler::Clear()
{
	m_nChannels = 0;
	m_flSpeed = 1.0;
	m_flSourcePosition = 0.0;
	m_Input.clear();
}

//-----------------------------------------------------------------------------
// Purpose: Append one interleaved packet without exceeding vector capacity.
//-----------------------------------------------------------------------------
bool PcmSpeedResampler::Push( const short *pInput, int inputFrames )
{
	if ( !pInput || inputFrames <= 0 || m_nChannels <= 0 || !std::isfinite( m_flSpeed ) || m_flSpeed <= 0.0 )
	{
		return false;
	}

	const size_t sampleCount = static_cast<size_t>( inputFrames ) * m_nChannels;
	if ( sampleCount > m_Input.max_size() - m_Input.size() )
		return false;
	try
	{
		m_Input.insert( m_Input.end(), pInput, pInput + sampleCount );
	}
	catch ( ... )
	{
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Check that interpolation has enough neighboring samples.
//-----------------------------------------------------------------------------
bool PcmSpeedResampler::HasPendingInput( bool endOfInput ) const
{
	if ( m_nChannels <= 0 )
		return false;
	const size_t frames = m_Input.size() / static_cast<size_t>( m_nChannels );
	if ( frames == 0 || m_flSourcePosition >= static_cast<double>( frames ) )
		return false;
	return endOfInput || m_flSourcePosition + 1.0 < static_cast<double>( frames );
}

//-----------------------------------------------------------------------------
// Purpose: Keep the boundary sample needed by the next packet.
//-----------------------------------------------------------------------------
void PcmSpeedResampler::CompactInput( bool endOfInput )
{
	if ( m_nChannels <= 0 || m_Input.empty() )
		return;

	const size_t frames = m_Input.size() / static_cast<size_t>( m_nChannels );
	// A packet boundary still needs the last sample for interpolation.
	const size_t maximumDiscard = endOfInput ? frames : ( frames > 0 ? frames - 1 : 0 );
	size_t discard = maximumDiscard;
	if ( m_flSourcePosition < static_cast<double>( maximumDiscard ) )
		discard = static_cast<size_t>( m_flSourcePosition );
	if ( discard == 0 )
		return;

	m_Input.erase( m_Input.begin(), m_Input.begin() + discard * m_nChannels );
	m_flSourcePosition -= static_cast<double>( discard );
	if ( m_Input.empty() )
		m_flSourcePosition = 0.0;
}

//-----------------------------------------------------------------------------
// Purpose: Interpolate complete output frames while preserving fractional phase.
//-----------------------------------------------------------------------------
bool PcmSpeedResampler::Produce( size_t maxOutputFrames, bool endOfInput, std::vector<short> &output )
{
	output.clear();
	if ( maxOutputFrames == 0 )
		return true;
	if ( m_nChannels <= 0 || !std::isfinite( m_flSpeed ) || m_flSpeed <= 0.0 ||
		maxOutputFrames > output.max_size() / static_cast<size_t>( m_nChannels ) )
	{
		return false;
	}

	try
	{
		output.resize( maxOutputFrames * static_cast<size_t>( m_nChannels ) );
	}
	catch ( ... )
	{
		return false;
	}

	size_t producedFrames = 0;
	while ( producedFrames < maxOutputFrames )
	{
		const size_t sourceFrames = m_Input.size() / static_cast<size_t>( m_nChannels );
		if ( sourceFrames == 0 || m_flSourcePosition >= static_cast<double>( sourceFrames ) )
			break;

		// Wait for a right neighbor unless EOF permits extending the final sample.
		const size_t leftFrame = static_cast<size_t>( m_flSourcePosition );
		if ( !endOfInput && leftFrame + 1 >= sourceFrames )
			break;
		const size_t rightFrame = ( std::min )( leftFrame + 1, sourceFrames - 1 );
		const double fraction = m_flSourcePosition - static_cast<double>( leftFrame );

		for ( int channel = 0; channel < m_nChannels; ++channel )
		{
			const double left = m_Input[leftFrame * m_nChannels + channel];
			const double right = m_Input[rightFrame * m_nChannels + channel];
			long sample = std::lround( left + ( right - left ) * fraction );
			sample = ( std::max<long> )( -32768, ( std::min<long> )( 32767, sample ) );
			output[producedFrames * m_nChannels + channel] = static_cast<short>( sample );
		}

		++producedFrames;
		m_flSourcePosition += m_flSpeed;
	}

	output.resize( producedFrames * static_cast<size_t>( m_nChannels ) );
	CompactInput( endOfInput );
	return true;
}
