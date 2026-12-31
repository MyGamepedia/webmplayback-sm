#include "pcm_audio_trimmer.h"

#include <cstdio>
#include <vector>

namespace
{
constexpr int kChannels = 2;
constexpr int kSampleRate = 48000;

//-----------------------------------------------------------------------------
// Purpose: Build distinguishable stereo frames for trimming assertions.
//-----------------------------------------------------------------------------
std::vector<short> MakeFrames( int frames )
{
	std::vector<short> result( static_cast<size_t>( frames ) * kChannels );
	for ( int frame = 0; frame < frames; ++frame )
	{
		result[frame * kChannels] = static_cast<short>( frame );
		result[frame * kChannels + 1] = static_cast<short>( -frame );
	}
	return result;
}

//-----------------------------------------------------------------------------
// Purpose: Print the first failed trimming expectation.
//-----------------------------------------------------------------------------
bool Expect( bool condition, const char *pszMessage )
{
	if ( !condition )
		std::fprintf( stderr, "%s\n", pszMessage );
	return condition;
}
}

//-----------------------------------------------------------------------------
// Purpose: Verify codec delay and both signs of block padding.
//-----------------------------------------------------------------------------
int main()
{
	{
		PcmAudioTrimmer trimmer;
		trimmer.Reset( kChannels, kSampleRate, 6500000, 999 );
		std::vector<short> pcm = MakeFrames( 960 );
		int frames = 960;
		if ( !trimmer.Apply( 0, pcm.data(), frames ) ||
			!Expect( frames == 648, "short initial delay length mismatch" ) ||
			!Expect( pcm[0] == 312, "short initial delay start mismatch" ) ||
			!Expect( trimmer.InitialFramesRemaining() == 0, "CodecDelay must take precedence over OpusHead fallback" ) )
			return 1;
	}

	{
		PcmAudioTrimmer trimmer;
		trimmer.Reset( kChannels, kSampleRate, 25000000, 0 );
		std::vector<short> first = MakeFrames( 960 );
		int firstFrames = 960;
		if ( !trimmer.Apply( 0, first.data(), firstFrames ) ||
			!Expect( firstFrames == 0, "spanning delay first packet mismatch" ) ||
			!Expect( trimmer.InitialFramesRemaining() == 240, "spanning delay remaining count mismatch" ) )
			return 2;

		std::vector<short> second = MakeFrames( 960 );
		int secondFrames = 960;
		if ( !trimmer.Apply( 0, second.data(), secondFrames ) ||
			!Expect( secondFrames == 720, "spanning delay second packet mismatch" ) ||
			!Expect( second[0] == 240, "spanning delay second start mismatch" ) )
			return 3;
	}

	{
		PcmAudioTrimmer trimmer;
		trimmer.Reset( kChannels, kSampleRate, 0, 0 );
		std::vector<short> pcm = MakeFrames( 960 );
		int frames = 960;
		if ( !trimmer.Apply( 13500000, pcm.data(), frames ) ||
			!Expect( frames == 312, "positive DiscardPadding mismatch" ) ||
			!Expect( pcm[0] == 0, "positive DiscardPadding changed the start" ) )
			return 4;
	}

	{
		PcmAudioTrimmer trimmer;
		trimmer.Reset( kChannels, kSampleRate, 0, 0 );
		std::vector<short> pcm = MakeFrames( 960 );
		int frames = 960;
		if ( !trimmer.Apply( -4166667, pcm.data(), frames ) ||
			!Expect( frames == 760, "negative DiscardPadding mismatch" ) ||
			!Expect( pcm[0] == 200, "negative DiscardPadding start mismatch" ) )
			return 5;
	}

	{
		PcmAudioTrimmer trimmer;
		trimmer.Reset( kChannels, kSampleRate, 6500000, 0 );
		std::vector<short> first = MakeFrames( 960 );
		std::vector<short> last = MakeFrames( 960 );
		int firstFrames = 960;
		int lastFrames = 960;
		if ( !trimmer.Apply( 0, first.data(), firstFrames ) || !trimmer.Apply( 13500000, last.data(), lastFrames ) ||
			!Expect( firstFrames + lastFrames == 960, "combined intro boundary trim must remove exactly 960 frames" ) )
			return 6;
	}

	std::puts( "PCM audio trimming tests passed" );
	return 0;
}
