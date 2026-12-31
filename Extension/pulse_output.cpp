#include "pulse_output.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>

namespace
{
const std::chrono::milliseconds CONNECT_TIMEOUT( 1000 );

//-----------------------------------------------------------------------------
// Purpose: Bound each handshake even if the session audio server stops responding.
//-----------------------------------------------------------------------------
template <typename State, typename Query>
bool WaitForReady( State ready, Query queryState, pa_mainloop *pLoop, decltype( &pa_mainloop_iterate ) pfnIterate )
{
	const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + CONNECT_TIMEOUT;
	while ( queryState() != ready )
	{
		// Both state enums put failure and termination after the ready state.
		if ( queryState() > ready || std::chrono::steady_clock::now() >= deadline )
			return false;
		const int nEvents = pfnIterate( pLoop, 0, nullptr );
		if ( nEvents < 0 )
			return false;
		if ( nEvents == 0 )
			usleep( 1000 );
	}
	return true;
}
}

//-----------------------------------------------------------------------------
// Purpose: Release only the stream and connection created for this movie.
//-----------------------------------------------------------------------------
PulseOutput::~PulseOutput()
{
	CloseStream();
	if ( m_pContext )
	{
		Disconnect( m_pContext );
		ReleaseContext( m_pContext );
	}
	if ( m_pLoop )
		FreeLoop( m_pLoop );
	if ( m_pModule )
		dlclose( m_pModule );
}

//-----------------------------------------------------------------------------
// Purpose: Connect to the user's PulseAudio or PipeWire-Pulse server on demand.
//-----------------------------------------------------------------------------
bool PulseOutput::Open( int nChannels, int nSampleRate, std::string &error )
{
	m_pModule = dlopen( "libpulse.so.0", RTLD_NOW | RTLD_LOCAL );
	if ( !m_pModule )
	{
		error = dlerror();
		return false;
	}

#define LOAD_PULSE( member, symbol ) \
	member = reinterpret_cast<decltype( member )>( dlsym( m_pModule, #symbol ) ); \
	if ( !member ) { error = "Missing " #symbol; return false; }

	LOAD_PULSE( NewLoop, pa_mainloop_new )
	LOAD_PULSE( FreeLoop, pa_mainloop_free )
	LOAD_PULSE( LoopAPI, pa_mainloop_get_api )
	LOAD_PULSE( Iterate, pa_mainloop_iterate )
	LOAD_PULSE( NewContext, pa_context_new )
	LOAD_PULSE( Connect, pa_context_connect )
	LOAD_PULSE( ContextState, pa_context_get_state )
	LOAD_PULSE( ContextError, pa_context_errno )
	LOAD_PULSE( ErrorText, pa_strerror )
	LOAD_PULSE( Disconnect, pa_context_disconnect )
	LOAD_PULSE( ReleaseContext, pa_context_unref )
	LOAD_PULSE( NewStream, pa_stream_new )
	LOAD_PULSE( ConnectPlayback, pa_stream_connect_playback )
	LOAD_PULSE( StreamState, pa_stream_get_state )
	LOAD_PULSE( DisconnectStream, pa_stream_disconnect )
	LOAD_PULSE( ReleaseStream, pa_stream_unref )
	LOAD_PULSE( WritableSize, pa_stream_writable_size )
	LOAD_PULSE( Write, pa_stream_write )
	LOAD_PULSE( StreamTime, pa_stream_get_time )
	LOAD_PULSE( Cork, pa_stream_cork )
	LOAD_PULSE( ReleaseOperation, pa_operation_unref )
#undef LOAD_PULSE

	m_pLoop = NewLoop();
	if ( m_pLoop )
		m_pContext = NewContext( LoopAPI( m_pLoop ), "Black Mesa" );
	if ( !m_pContext )
	{
		error = "Could not create PulseAudio context";
		return false;
	}

	m_Format = { PA_SAMPLE_S16LE, static_cast<uint32_t>( nSampleRate ), static_cast<uint8_t>( nChannels ) };
	if ( Connect( m_pContext, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr ) < 0 ||
		!WaitForReady( PA_CONTEXT_READY, [this] { return ContextState( m_pContext ); }, m_pLoop, Iterate ) ||
		!OpenStream() )
	{
		const int nError = ContextError( m_pContext );
		error = nError == PA_OK ? "PulseAudio stream did not become ready" : ErrorText( nError );
		return false;
	}
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Prime in a paused state. Use the server clock for A/V sync and
//          request enough queued data for several frames of 24 fps video.
//-----------------------------------------------------------------------------
bool PulseOutput::OpenStream()
{
	m_pStream = NewStream( m_pContext, "WebM playback", &m_Format, nullptr );
	if ( !m_pStream )
		return false;

	const uint32_t nFrameBytes = sizeof( short ) * m_Format.channels;
	const uint32_t nPeriodBytes = std::max( 1u, m_Format.rate / 50 ) * nFrameBytes;
	const pa_buffer_attr buffer = { UINT32_MAX, 8 * nPeriodBytes, UINT32_MAX, nPeriodBytes, UINT32_MAX };
	const pa_stream_flags_t flags = static_cast<pa_stream_flags_t>( PA_STREAM_START_CORKED |
		PA_STREAM_INTERPOLATE_TIMING | PA_STREAM_AUTO_TIMING_UPDATE | PA_STREAM_ADJUST_LATENCY );
	if ( ConnectPlayback( m_pStream, nullptr, &buffer, flags, nullptr, nullptr ) < 0 ||
		!WaitForReady( PA_STREAM_READY, [this] { return StreamState( m_pStream ); }, m_pLoop, Iterate ) )
		return false;

	// A newly uncorked sink may discard its first period while synchronizing.
	// Prime with up to 100 ms of silence and exclude it from the movie clock.
	const size_t nAvailable = WritableSize( m_pStream );
	if ( nAvailable == SIZE_MAX )
		return false;
	m_nPrerollFrames = std::min( m_Format.rate / 10, nAvailable / nFrameBytes );
	if ( !m_nPrerollFrames )
		return true;
	const std::vector<unsigned char> silence( m_nPrerollFrames * nFrameBytes, 0 );
	return Write( m_pStream, silence.data(), silence.size(), nullptr, 0, PA_SEEK_RELATIVE ) >= 0;
}

//-----------------------------------------------------------------------------
// Purpose: Discard queued audio immediately on skip, replacement or shutdown.
//-----------------------------------------------------------------------------
void PulseOutput::CloseStream()
{
	if ( m_pStream )
	{
		DisconnectStream( m_pStream );
		ReleaseStream( m_pStream );
		m_pStream = nullptr;
	}
}

//-----------------------------------------------------------------------------
// Purpose: Start a fresh server clock only after a ring underrun or drain.
//-----------------------------------------------------------------------------
void PulseOutput::Reset()
{
	CloseStream();
}

//-----------------------------------------------------------------------------
// Purpose: Dispatch pending messages without waiting on the game thread.
//-----------------------------------------------------------------------------
bool PulseOutput::Pump()
{
	for ( int iIteration = 0; iIteration < 8; ++iIteration )
	{
		const int nEvents = Iterate( m_pLoop, 0, nullptr );
		if ( nEvents < 0 )
			return false;
		if ( nEvents == 0 )
			break;
	}
	return StreamState( m_pStream ) == PA_STREAM_READY;
}

//-----------------------------------------------------------------------------
// Purpose: Pause or resume the existing queue without dropping pending PCM.
//-----------------------------------------------------------------------------
bool PulseOutput::SetPaused( bool bPaused )
{
	if ( !m_pStream )
		return bPaused;
	pa_operation *pOperation = Cork( m_pStream, bPaused, nullptr, nullptr );
	if ( !pOperation )
		return false;
	ReleaseOperation( pOperation );
	return Pump();
}

//-----------------------------------------------------------------------------
// Purpose: Copy requested PCM from the ring and report actual playback time.
//          The caller owns the ring during this call, including at wraparound.
//-----------------------------------------------------------------------------
bool PulseOutput::Poll( std::vector<unsigned char> &ring, uint32_t nStart, uint64_t &nSubmitted, uint64_t &nPlayed )
{
	if ( !m_pStream && !OpenStream() )
		return false;
	if ( !Pump() )
		return false;

	const size_t nRequested = WritableSize( m_pStream );
	if ( nRequested == SIZE_MAX )
		return false;

	// Never submit more than half a ring ahead, even if a server advertises an
	// oversized queue. The producer must have time to refill consumed samples.
	const size_t nFrameBytes = m_Format.channels * sizeof( short );
	const size_t nAhead = static_cast<size_t>( nSubmitted - nPlayed );
	size_t nRemaining = nAhead < ring.size() / 2 ? std::min( nRequested, ring.size() / 2 - nAhead ) : 0;
	nRemaining -= nRemaining % nFrameBytes;
	while ( nRemaining )
	{
		const size_t nOffset = ( nStart + nSubmitted ) % ring.size();
		const size_t nBytes = std::min( nRemaining, ring.size() - nOffset );
		if ( Write( m_pStream, &ring[nOffset], nBytes, nullptr, 0, PA_SEEK_RELATIVE ) < 0 )
			return false;
		std::memset( &ring[nOffset], 0, nBytes );
		nSubmitted += nBytes;
		nRemaining -= nBytes;
	}

	// Dispatch writes in this frame rather than waiting for another render.
	if ( nRequested && !Pump() )
		return false;

	// Timing data is unavailable until the first server reply. Never report
	// unsubmitted bytes or move the cursor backwards while timing converges.
	pa_usec_t nTime = 0;
	if ( StreamTime( m_pStream, &nTime ) == 0 )
	{
		const uint64_t nFrames = nTime * m_Format.rate / 1000000;
		if ( nFrames > m_nPrerollFrames )
		{
			const uint64_t nBytes = ( nFrames - m_nPrerollFrames ) * nFrameBytes;
			nPlayed = std::max( nPlayed, std::min( nSubmitted, nBytes ) );
		}
	}
	return true;
}
