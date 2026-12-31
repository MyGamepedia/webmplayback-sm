// Corrected adaptation of libsimplewebm's Opus/Vorbis decoder (MIT).
#include "OpusVorbisDecoder.hpp"

#include <opus/opus.h>
#include <vorbis/codec.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

struct VorbisDecoder
{
	vorbis_info info;
	vorbis_dsp_state dspState;
	vorbis_block block;
	ogg_packet packet;
	bool hasDspState;
	bool hasBlock;
};

//-----------------------------------------------------------------------------
// Purpose: Open the selected codec and configure stream delay trimming.
//-----------------------------------------------------------------------------
OpusVorbisDecoder::OpusVorbisDecoder( const WebMDemuxer &demuxer )
	: m_pVorbis( nullptr ), m_pOpus( nullptr ), m_nBufferSamples( 0 ), m_nChannels( 0 ), m_nSampleRate( 0 ),
	  m_nOpusPreSkipFrames( 0 )
{
	m_nChannels = demuxer.getChannels();
	const double sampleRate = demuxer.getSampleRate();
	if ( std::isfinite( sampleRate ) && sampleRate >= 1.0 &&
		sampleRate <= static_cast<double>( ( std::numeric_limits<int>::max )() ) )
	{
		m_nSampleRate = static_cast<int>( std::lround( sampleRate ) );
	}

	bool opened = false;
	switch ( demuxer.getAudioCodec() )
	{
	case WebMDemuxer::AUDIO_VORBIS:
		opened = openVorbis( demuxer );
		break;
	case WebMDemuxer::AUDIO_OPUS:
		opened = openOpus( demuxer );
		break;
	default:
		break;
	}
	if ( !opened )
		close();
	else
		m_Trimmer.Reset( m_nChannels, m_nSampleRate, demuxer.getAudioCodecDelay(), m_nOpusPreSkipFrames );
}

//-----------------------------------------------------------------------------
// Purpose: Release whichever decoder was initialized.
//-----------------------------------------------------------------------------
OpusVorbisDecoder::~OpusVorbisDecoder()
{
	close();
}

//-----------------------------------------------------------------------------
// Purpose: Check whether a supported audio decoder is available.
//-----------------------------------------------------------------------------
bool OpusVorbisDecoder::isOpen() const
{
	return m_pVorbis != nullptr || m_pOpus != nullptr;
}

//-----------------------------------------------------------------------------
// Purpose: Decode and trim one packet into signed interleaved PCM.
//-----------------------------------------------------------------------------
bool OpusVorbisDecoder::getPCMS16( WebMFrame &frame, short *pBuffer, int &numOutSamples )
{
	numOutSamples = 0;
	if ( !frame.isValid() || !pBuffer )
		return false;

	if ( m_pVorbis )
	{
		m_pVorbis->packet.packet = frame.buffer;
		m_pVorbis->packet.bytes = frame.bufferSize;
		if ( vorbis_synthesis( &m_pVorbis->block, &m_pVorbis->packet ) != 0 ||
			vorbis_synthesis_blockin( &m_pVorbis->dspState, &m_pVorbis->block ) != 0 )
		{
			return false;
		}

		int totalFrames = 0;
		// Vorbis returns one float array per channel. The ring expects interleaved shorts.
		float **ppChannels = nullptr;
		int available = vorbis_synthesis_pcmout( &m_pVorbis->dspState, &ppChannels );
		while ( available > 0 && totalFrames < m_nBufferSamples )
		{
			const int remaining = m_nBufferSamples - totalFrames;
			const int nFramesToConvert = available < remaining ? available : remaining;
			for ( int channel = 0; channel < m_nChannels; ++channel )
			{
				const float *pSource = ppChannels[channel];
				for ( int sample = 0; sample < nFramesToConvert; ++sample )
				{
					int value = static_cast<int>( pSource[sample] * 32767.0f );
					if ( value > 32767 )
						value = 32767;
					else if ( value < -32768 )
						value = -32768;
					pBuffer[( totalFrames + sample ) * m_nChannels + channel] = static_cast<short>( value );
				}
			}
			vorbis_synthesis_read( &m_pVorbis->dspState, nFramesToConvert );
			totalFrames += nFramesToConvert;
			available = vorbis_synthesis_pcmout( &m_pVorbis->dspState, &ppChannels );
		}
		numOutSamples = totalFrames;
		return m_Trimmer.Apply( frame.discardPaddingNs, pBuffer, numOutSamples );
	}

	if ( m_pOpus )
	{
		const int samples = opus_decode(
			m_pOpus, frame.buffer, static_cast<opus_int32>( frame.bufferSize ), pBuffer, m_nBufferSamples, 0 );
		if ( samples >= 0 )
		{
			numOutSamples = samples;
			return m_Trimmer.Apply( frame.discardPaddingNs, pBuffer, numOutSamples );
		}
	}
	return false;
}

//-----------------------------------------------------------------------------
// Purpose: Unpack the three Xiph headers and validate the Vorbis stream format.
//-----------------------------------------------------------------------------
bool OpusVorbisDecoder::openVorbis( const WebMDemuxer &demuxer )
{
	size_t extraSize = 0;
	const unsigned char *pCodecData = demuxer.getAudioExtradata( extraSize );
	if ( !pCodecData || extraSize < 3 || pCodecData[0] != 2 || m_nChannels < 1 || m_nChannels > 2 ||
		m_nSampleRate <= 0 )
		return false;

	size_t headerSize[3] = { 0, 0, 0 };
	size_t offset = 1;
	// Xiph lacing continues a header length for every full 255-byte unit.
	for ( int iHeader = 0; iHeader < 2; ++iHeader )
	{
		for ( ;; )
		{
			if ( offset >= extraSize )
				return false;
			headerSize[iHeader] += pCodecData[offset];
			if ( pCodecData[offset++] < 0xff )
				break;
		}
	}
	if ( headerSize[0] + headerSize[1] + offset > extraSize )
		return false;
	headerSize[2] = extraSize - headerSize[0] - headerSize[1] - offset;

	ogg_packet headers[3]{};
	headers[0].packet = const_cast<unsigned char *>( pCodecData + offset );
	headers[0].bytes = static_cast<long>( headerSize[0] );
	headers[0].b_o_s = 1;
	headers[1].packet = const_cast<unsigned char *>( pCodecData + offset + headerSize[0] );
	headers[1].bytes = static_cast<long>( headerSize[1] );
	headers[2].packet = const_cast<unsigned char *>( pCodecData + offset + headerSize[0] + headerSize[1] );
	headers[2].bytes = static_cast<long>( headerSize[2] );

	m_pVorbis = new VorbisDecoder{};
	vorbis_info_init( &m_pVorbis->info );
	vorbis_comment comment;
	vorbis_comment_init( &comment );
	for ( int iHeader = 0; iHeader < 3; ++iHeader )
	{
		if ( vorbis_synthesis_headerin( &m_pVorbis->info, &comment, &headers[iHeader] ) != 0 )
		{
			vorbis_comment_clear( &comment );
			return false;
		}
	}
	vorbis_comment_clear( &comment );

	if ( vorbis_synthesis_init( &m_pVorbis->dspState, &m_pVorbis->info ) != 0 )
		return false;
	m_pVorbis->hasDspState = true;
	if ( m_pVorbis->info.channels != m_nChannels || m_pVorbis->info.rate != static_cast<long>( m_nSampleRate ) )
	{
		return false;
	}
	if ( vorbis_block_init( &m_pVorbis->dspState, &m_pVorbis->block ) != 0 )
		return false;
	m_pVorbis->hasBlock = true;
	std::memset( &m_pVorbis->packet, 0, sizeof( m_pVorbis->packet ) );
	m_nBufferSamples = 4096;
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Convert Opus pre-skip from the 48 kHz time base to output frames.
//-----------------------------------------------------------------------------
bool OpusVorbisDecoder::openOpus( const WebMDemuxer &demuxer )
{
	if ( m_nChannels < 1 || m_nChannels > 2 || m_nSampleRate <= 0 )
		return false;

	size_t extraSize = 0;
	const unsigned char *pCodecData = demuxer.getAudioExtradata( extraSize );
	if ( pCodecData && extraSize >= 19 && std::memcmp( pCodecData, "OpusHead", 8 ) == 0 )
	{
		// OpusHead stores pre-skip at 48 kHz regardless of the playback rate.
		const unsigned int preSkip =
			static_cast<unsigned int>( pCodecData[10] ) | ( static_cast<unsigned int>( pCodecData[11] ) << 8 );
		m_nOpusPreSkipFrames =
			static_cast<long long>( ( static_cast<unsigned long long>( preSkip ) * m_nSampleRate + 24000 ) / 48000 );
	}

	const opus_int32 sampleRate = static_cast<opus_int32>( m_nSampleRate );
	int error = OPUS_OK;
	m_pOpus = opus_decoder_create( sampleRate, m_nChannels, &error );
	if ( error != OPUS_OK || !m_pOpus )
		return false;
	m_nBufferSamples = static_cast<int>( sampleRate * 0.06 + 0.5 );
	return true;
}

//-----------------------------------------------------------------------------
// Purpose: Unwind partially initialized codec state in reverse order.
//-----------------------------------------------------------------------------
void OpusVorbisDecoder::close()
{
	if ( m_pVorbis )
	{
		if ( m_pVorbis->hasBlock )
			vorbis_block_clear( &m_pVorbis->block );
		if ( m_pVorbis->hasDspState )
			vorbis_dsp_clear( &m_pVorbis->dspState );
		vorbis_info_clear( &m_pVorbis->info );
		delete m_pVorbis;
		m_pVorbis = nullptr;
	}
	if ( m_pOpus )
	{
		opus_decoder_destroy( m_pOpus );
		m_pOpus = nullptr;
	}
	m_nBufferSamples = 0;
}
