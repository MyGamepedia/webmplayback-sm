#ifndef _INCLUDE_WEBMPLAYER_PULSE_OUTPUT_H_
#define _INCLUDE_WEBMPLAYER_PULSE_OUTPUT_H_

#include <pulse/error.h>
#include <pulse/mainloop.h>
#include <pulse/stream.h>

#include <string>
#include <vector>

//-----------------------------------------------------------------------------
// Purpose: Feed an independent PulseAudio stream on the game thread when the
//          engine already owns SDL's only output. No callbacks outlive a poll.
//-----------------------------------------------------------------------------
class PulseOutput final
{
public:
	PulseOutput() = default;
	PulseOutput( const PulseOutput & ) = delete;
	PulseOutput &operator=( const PulseOutput & ) = delete;
	~PulseOutput();

	bool Open( int nChannels, int nSampleRate, std::string &error );
	bool SetPaused( bool bPaused );
	void Reset();
	bool Poll( std::vector<unsigned char> &ring, uint32_t nStart, uint64_t &nSubmitted, uint64_t &nPlayed );

private:
	bool OpenStream();
	void CloseStream();
	bool Pump();

	void *m_pModule = nullptr;
	pa_mainloop *m_pLoop = nullptr;
	pa_context *m_pContext = nullptr;
	pa_stream *m_pStream = nullptr;
	pa_sample_spec m_Format{};
	uint32_t m_nPrerollFrames = 0;

	// Use the public header types without a load-time dependency on libpulse.
	decltype( &pa_mainloop_new ) NewLoop = nullptr;
	decltype( &pa_mainloop_free ) FreeLoop = nullptr;
	decltype( &pa_mainloop_get_api ) LoopAPI = nullptr;
	decltype( &pa_mainloop_iterate ) Iterate = nullptr;
	decltype( &pa_context_new ) NewContext = nullptr;
	decltype( &pa_context_connect ) Connect = nullptr;
	decltype( &pa_context_get_state ) ContextState = nullptr;
	decltype( &pa_context_errno ) ContextError = nullptr;
	decltype( &pa_strerror ) ErrorText = nullptr;
	decltype( &pa_context_disconnect ) Disconnect = nullptr;
	decltype( &pa_context_unref ) ReleaseContext = nullptr;
	decltype( &pa_stream_new ) NewStream = nullptr;
	decltype( &pa_stream_connect_playback ) ConnectPlayback = nullptr;
	decltype( &pa_stream_get_state ) StreamState = nullptr;
	decltype( &pa_stream_disconnect ) DisconnectStream = nullptr;
	decltype( &pa_stream_unref ) ReleaseStream = nullptr;
	decltype( &pa_stream_writable_size ) WritableSize = nullptr;
	decltype( &pa_stream_write ) Write = nullptr;
	decltype( &pa_stream_get_time ) StreamTime = nullptr;
	decltype( &pa_stream_cork ) Cork = nullptr;
	decltype( &pa_operation_unref ) ReleaseOperation = nullptr;
};

#endif
