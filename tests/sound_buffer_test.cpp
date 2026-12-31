// Exercises SDLSoundBuffer with the game's own SDL2 library. Run with
// SDL_AUDIODRIVER=disk and SDL_DISKAUDIOFILE set to verify the played samples.
#include "sdl_sound_buffer.h"

#include <dlfcn.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

namespace
{
const int SAMPLE_RATE = 48000;
const int CHANNELS = 2;
const DWORD FRAME_BYTES = CHANNELS * sizeof( short );
const DWORD BYTES_PER_SECOND = SAMPLE_RATE * FRAME_BYTES;

int g_nFailures = 0;

//-----------------------------------------------------------------------------
// Purpose: Record a failed sound buffer expectation.
//-----------------------------------------------------------------------------
void Check( bool bPassed, const char *pszName )
{
	std::printf( "%s %s\n", bPassed ? "PASS" : "FAIL", pszName );
	if ( !bPassed )
		++g_nFailures;
}

//-----------------------------------------------------------------------------
// Purpose: Write a nonzero sample sequence that identifies its own position.
//-----------------------------------------------------------------------------
bool WriteSequence( SDLSoundBuffer *pBuffer, DWORD nOffset, DWORD nBytes, unsigned int &nSequence )
{
	void *pParts[2] = {};
	DWORD nPartBytes[2] = {};
	if ( FAILED( pBuffer->Lock( nOffset, nBytes, &pParts[0], &nPartBytes[0], &pParts[1], &nPartBytes[1], 0 ) ) )
		return false;
	for ( int nPart = 0; nPart < 2; ++nPart )
	{
		short *pSamples = static_cast<short *>( pParts[nPart] );
		for ( DWORD i = 0; i < nPartBytes[nPart] / sizeof( short ); ++i )
			pSamples[i] = static_cast<short>( nSequence++ % 30000 + 1 );
	}
	return SUCCEEDED( pBuffer->Unlock( pParts[0], nPartBytes[0], pParts[1], nPartBytes[1] ) );
}

//-----------------------------------------------------------------------------
// Purpose: Measure elapsed monotonic time for the device test.
//-----------------------------------------------------------------------------
double Seconds( std::chrono::steady_clock::time_point started )
{
	return std::chrono::duration<double>( std::chrono::steady_clock::now() - started ).count();
}
}

//-----------------------------------------------------------------------------
// Purpose: Exercise the playback cursor, pause and wraparound on a live device.
//-----------------------------------------------------------------------------
int main( int argc, char **argv )
{
	std::setbuf( stdout, nullptr );
	std::string error;
	Check( !SDLRuntime::Load( error ), "no private SDL copy is loaded" );
	if ( argc < 2 || !dlopen( argv[1], RTLD_NOW | RTLD_LOCAL ) )
	{
		std::printf( "Could not load SDL2: %s\n", argc < 2 ? "no path" : dlerror() );
		return 2;
	}

	// SDL's dummy driver, like the game's single-output driver, rejects a
	// second device. Hold the first one throughout the fallback test.
	const bool bBusy = argc > 3;
	SDLSoundBuffer *pEngine = nullptr;
	if ( bBusy )
	{
		pEngine = SDLSoundBuffer::Create( CHANNELS, SAMPLE_RATE, BYTES_PER_SECOND, error );
		if ( !pEngine || !error.empty() )
		{
			std::printf( "FAIL engine: %s\n", error.c_str() );
			return 4;
		}
		pEngine->Play( 0, 0, DSBPLAY_LOOPING );
	}

	// A half second ring makes the cursor wrap several times.
	const DWORD nRingBytes = BYTES_PER_SECOND / 2;
	SDLSoundBuffer *pBuffer = SDLSoundBuffer::Create( CHANNELS, SAMPLE_RATE, nRingBytes, error );
	if ( bBusy )
	{
		std::printf( "SDL fallback: %s\n", error.c_str() );
		Check( error.find( "already open" ) != std::string::npos, "SDL output is already open" );
		if ( std::strcmp( argv[3], "missing" ) == 0 )
		{
			Check( !pBuffer && error.find( "PulseAudio:" ) != std::string::npos, "both failures are reported" );
			if ( pBuffer )
				pBuffer->Release();
			pEngine->Release();
			SDLRuntime::Unload();
			return g_nFailures != 0;
		}
	}
	if ( !pBuffer )
	{
		std::printf( "FAIL create: %s\n", error.c_str() );
		return 3;
	}

	unsigned int nSequence = 0;
	DWORD nPlay = 1;
	DWORD nWrite = 1;
	Check( SUCCEEDED( pBuffer->SetCurrentPosition( 0 ) ) && WriteSequence( pBuffer, 0, nRingBytes, nSequence ), "initial fill" );
	usleep( 100000 );
	Check( SUCCEEDED( pBuffer->GetCurrentPosition( &nPlay, &nWrite ) ) && nPlay == 0 && nWrite == 0, "stopped buffer does not advance" );

	const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
	pBuffer->Play( 0, 0, DSBPLAY_LOOPING );
	DWORD nPrevious = 0;
	DWORD nWriteOffset = 0;
	DWORD nFree = 0;
	unsigned long long nPlayed = 0;
	DWORD nLargestStep = 0;
	int nDistinctSteps = 0;
	bool bAligned = true;
	bool bStreamed = true;
	while ( Seconds( started ) < 3.0 )
	{
		usleep( 4000 );
		if ( FAILED( pBuffer->GetCurrentPosition( &nPlay, &nWrite ) ) )
			break;
		const DWORD nStep = ( nPlay + nRingBytes - nPrevious ) % nRingBytes;
		nPrevious = nPlay;
		nPlayed += nStep;
		nFree += nStep;
		nLargestStep = std::max( nLargestStep, nStep );
		nDistinctSteps += nStep != 0;
		bAligned &= nPlay % FRAME_BYTES == 0;
		if ( nFree != 0 )
		{
			bStreamed &= WriteSequence( pBuffer, nWriteOffset, nFree, nSequence );
			nWriteOffset = ( nWriteOffset + nFree ) % nRingBytes;
			nFree = 0;
		}
	}
	const double flClock = static_cast<double>( nPlayed ) / BYTES_PER_SECOND;
	std::printf( "clock=%.3fs real=%.3fs largest_step=%.1fms steps=%d\n", flClock, Seconds( started ),
		nLargestStep * 1000.0 / BYTES_PER_SECOND, nDistinctSteps );
	Check( flClock > 2.75 && flClock < 3.05, "cursor follows real time" );
	Check( nLargestStep < BYTES_PER_SECOND / 10, "cursor never moves backwards" );
	Check( nDistinctSteps > ( bBusy ? 120 : 280 ), "cursor is interpolated between device periods" );
	Check( bAligned && bStreamed, "streaming writes" );

	pBuffer->Stop();
	DWORD nStopped = 0;
	pBuffer->GetCurrentPosition( &nStopped, &nWrite );
	usleep( 200000 );
	pBuffer->GetCurrentPosition( &nPlay, &nWrite );
	Check( nPlay == nStopped, "cursor holds while paused" );
	pBuffer->Play( 0, 0, DSBPLAY_LOOPING );
	for ( int i = 0; i < 10; ++i )
	{
		usleep( 10000 );
		pBuffer->GetCurrentPosition( &nPlay, &nWrite );
	}
	const DWORD nResumed = ( nPlay + nRingBytes - nStopped ) % nRingBytes;
	Check( nResumed > 0 && nResumed < BYTES_PER_SECOND / 5, "cursor continues after a pause" );

	if ( !bBusy )
	{
		// Holding the device lock blocks callbacks like a hung sound server would.
		SDLRuntime::Functions().LockAudioDevice( 2 );
		usleep( 2200000 );
		Check( FAILED( pBuffer->GetCurrentPosition( &nPlay, &nWrite ) ), "stalled device is reported" );
		SDLRuntime::Functions().UnlockAudioDevice( 2 );
	}
	pBuffer->Stop();
	pBuffer->Release();
	if ( pEngine )
	{
		Check( SUCCEEDED( pEngine->GetCurrentPosition( &nPlay, &nWrite ) ) && nWrite != 0, "engine device is still active" );
		pEngine->Release();
	}
	SDLRuntime::Unload();

	// The dump also contains the silence that SDL writes around the stream.
	const char *pszDump = argc > 2 ? argv[2] : nullptr;
	if ( FILE *pDump = pszDump ? std::fopen( pszDump, "rb" ) : nullptr )
	{
		unsigned int nExpected = 0;
		bool bMatches = true;
		unsigned int nBad = 0;
		short nSample = 0;
		while ( nExpected < 2 * 3 * SAMPLE_RATE * 9 / 10 && std::fread( &nSample, sizeof( nSample ), 1, pDump ) == 1 )
		{
			if ( nSample == 0 )
				continue;
			if ( nExpected == 0 )
				std::printf( "First sample %d\n", nSample );
			if ( nSample != static_cast<short>( nExpected % 30000 + 1 ) )
			{
				if ( nBad++ < 8 )
					std::printf( "Mismatch at %u: %d\n", nExpected, nSample );
				bMatches = false;
			}
			++nExpected;
		}
		std::fclose( pDump );
		std::printf( "compared %u samples\n", nExpected );
		Check( bMatches && nExpected > SAMPLE_RATE, "played samples are complete and in order" );
	}
	else if ( pszDump )
		Check( false, "audio capture exists" );
	return g_nFailures != 0;
}
