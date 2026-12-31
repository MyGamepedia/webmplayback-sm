#include "pcm_speed_resampler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
constexpr int kChannels = 2;
constexpr int kInputFrames = 48017;

//-----------------------------------------------------------------------------
// Purpose: Collect available output without losing packet boundaries.
//-----------------------------------------------------------------------------
bool Drain( PcmSpeedResampler &resampler, bool endOfInput, std::vector<short> &result )
{
	for ( ;; )
	{
		std::vector<short> chunk;
		if ( !resampler.Produce( 257, endOfInput, chunk ) )
			return false;
		result.insert( result.end(), chunk.begin(), chunk.end() );
		if ( chunk.empty() )
			return true;
	}
}

//-----------------------------------------------------------------------------
// Purpose: Exercise the resampler with whole or fragmented input.
//-----------------------------------------------------------------------------
bool Resample( const std::vector<short> &input, double speed, bool streaming, std::vector<short> &output )
{
	PcmSpeedResampler resampler;
	resampler.Reset( kChannels, speed );

	int position = 0;
	while ( position < kInputFrames )
	{
		// Vary packet lengths to exercise phase continuity across input boundaries.
		const int requested = streaming ? 1 + ( ( position * 37 ) % 997 ) : kInputFrames;
		const int frames = ( std::min )( requested, kInputFrames - position );
		if ( !resampler.Push( input.data() + position * kChannels, frames ) || !Drain( resampler, false, output ) )
		{
			return false;
		}
		position += frames;
	}
	return Drain( resampler, true, output ) && !resampler.HasPendingInput( true );
}
}

//-----------------------------------------------------------------------------
// Purpose: Compare fragmented and continuous playback at multiple speeds.
//-----------------------------------------------------------------------------
int main()
{
	std::vector<short> input( static_cast<size_t>( kInputFrames ) * kChannels );
	for ( int frame = 0; frame < kInputFrames; ++frame )
	{
		input[frame * kChannels] = static_cast<short>( ( frame * 29 ) % 60001 - 30000 );
		input[frame * kChannels + 1] = static_cast<short>( ( frame * 43 ) % 60001 - 30000 );
	}

	const double speeds[] = { 0.5, 1.0, 2.0, 3.0, 4.6, 6.0 };
	for ( double speed : speeds )
	{
		std::vector<short> contiguous;
		std::vector<short> streaming;
		if ( !Resample( input, speed, false, contiguous ) || !Resample( input, speed, true, streaming ) )
		{
			std::fprintf( stderr, "resampler failed at %.3fx\n", speed );
			return 1;
		}
		if ( contiguous != streaming )
		{
			std::fprintf( stderr, "packet-boundary discontinuity at %.3fx\n", speed );
			return 2;
		}

		const size_t frames = streaming.size() / kChannels;
		const size_t expected = static_cast<size_t>( std::ceil( static_cast<double>( kInputFrames ) / speed ) );
		if ( frames != expected )
		{
			std::fprintf( stderr, "wrong length at %.3fx: got %zu expected %zu\n", speed, frames, expected );
			return 3;
		}
		std::printf( "speed=%.3f output_frames=%zu ok\n", speed, frames );
	}
	return 0;
}
