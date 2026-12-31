/*
  MIT License
  Copyright (c) 2016 Błażej Szczygieł

  See WebMDemuxer.hpp for the complete license text. This local adaptation
  preserves Matroska CodecDelay and DiscardPadding for decoded-audio trimming.
*/

#include "WebMDemuxer.hpp"

#include <mkvparser/mkvparser.h>

#include <cassert>
#include <cstdlib>
#include <cstring>

//-----------------------------------------------------------------------------
// Purpose: Initialize an empty packet with no allocated payload.
//-----------------------------------------------------------------------------
WebMFrame::WebMFrame()
	: bufferSize( 0 ), bufferCapacity( 0 ), buffer( nullptr ), time( 0.0 ), key( false ), discardPaddingNs( 0 )
{
}

//-----------------------------------------------------------------------------
// Purpose: Release the reusable packet buffer.
//-----------------------------------------------------------------------------
WebMFrame::~WebMFrame()
{
	std::free( buffer );
}

//-----------------------------------------------------------------------------
// Purpose: Parse the segment and select the requested video and audio tracks.
//-----------------------------------------------------------------------------
WebMDemuxer::WebMDemuxer( mkvparser::IMkvReader *pReader, int videoTrack, int audioTrack )
	: m_pReader( pReader ), m_pSegment( nullptr ), m_pCluster( nullptr ), m_pBlock( nullptr ), m_pBlockEntry( nullptr ),
	  m_nBlockFrameIndex( 0 ), m_pVideoTrack( nullptr ), m_VideoCodec( NO_VIDEO ), m_pAudioTrack( nullptr ),
	  m_AudioCodec( NO_AUDIO ), m_bIsOpen( false ), m_bEos( false ), m_flFramerate( 0.0 )
{
	long long position = 0;
	if ( mkvparser::EBMLHeader().Parse( m_pReader, position ) ||
		mkvparser::Segment::CreateInstance( m_pReader, position, m_pSegment ) || m_pSegment->Load() < 0 )
	{
		return;
	}

	const mkvparser::Tracks *pTracks = m_pSegment->GetTracks();
	const unsigned long trackCount = pTracks->GetTracksCount();
	int currentVideoTrack = -1;
	int currentAudioTrack = -1;
	for ( unsigned long index = 0; index < trackCount; ++index )
	{
		const mkvparser::Track *pTrack = pTracks->GetTrackByIndex( index );
		const char *pszCodecID = pTrack->GetCodecId();
		if ( !pszCodecID )
			continue;

		if ( ( !m_pVideoTrack || currentVideoTrack != videoTrack ) && pTrack->GetType() == mkvparser::Track::kVideo )
		{
			if ( std::strcmp( pszCodecID, "V_VP8" ) == 0 )
				m_VideoCodec = VIDEO_VP8;
			else if ( std::strcmp( pszCodecID, "V_VP9" ) == 0 )
				m_VideoCodec = VIDEO_VP9;
			if ( m_VideoCodec != NO_VIDEO )
				m_pVideoTrack = static_cast<const mkvparser::VideoTrack *>( pTrack );
			++currentVideoTrack;
		}
		if ( ( !m_pAudioTrack || currentAudioTrack != audioTrack ) && pTrack->GetType() == mkvparser::Track::kAudio )
		{
			if ( std::strcmp( pszCodecID, "A_VORBIS" ) == 0 )
				m_AudioCodec = AUDIO_VORBIS;
			else if ( std::strcmp( pszCodecID, "A_OPUS" ) == 0 )
				m_AudioCodec = AUDIO_OPUS;
			if ( m_AudioCodec != NO_AUDIO )
				m_pAudioTrack = static_cast<const mkvparser::AudioTrack *>( pTrack );
			++currentAudioTrack;
		}
	}

	if ( m_pVideoTrack || m_pAudioTrack )
		m_bIsOpen = true;
}

//-----------------------------------------------------------------------------
// Purpose: Release the parsed segment without taking ownership of the reader.
//-----------------------------------------------------------------------------
WebMDemuxer::~WebMDemuxer()
{
	delete m_pSegment;
	// The caller owns the reader and keeps it alive through segment destruction.
}

//-----------------------------------------------------------------------------
// Purpose: Convert the segment duration from nanoseconds to seconds.
//-----------------------------------------------------------------------------
double WebMDemuxer::getLength() const
{
	return m_pSegment->GetDuration() / 1e9;
}

//-----------------------------------------------------------------------------
// Purpose: Report the selected video compression format.
//-----------------------------------------------------------------------------
WebMDemuxer::VIDEO_CODEC WebMDemuxer::getVideoCodec() const
{
	return m_VideoCodec;
}

//-----------------------------------------------------------------------------
// Purpose: Read the coded width of the selected video track.
//-----------------------------------------------------------------------------
int WebMDemuxer::getWidth() const
{
	return static_cast<int>( m_pVideoTrack->GetWidth() );
}

//-----------------------------------------------------------------------------
// Purpose: Read the coded height of the selected video track.
//-----------------------------------------------------------------------------
int WebMDemuxer::getHeight() const
{
	return static_cast<int>( m_pVideoTrack->GetHeight() );
}

//-----------------------------------------------------------------------------
// Purpose: Report the selected audio compression format.
//-----------------------------------------------------------------------------
WebMDemuxer::AUDIO_CODEC WebMDemuxer::getAudioCodec() const
{
	return m_AudioCodec;
}

//-----------------------------------------------------------------------------
// Purpose: Borrow codec initialization bytes from the audio track.
//-----------------------------------------------------------------------------
const unsigned char *WebMDemuxer::getAudioExtradata( size_t &size ) const
{
	return m_pAudioTrack->GetCodecPrivate( size );
}

//-----------------------------------------------------------------------------
// Purpose: Read the initial audio delay in nanoseconds when audio is present.
//-----------------------------------------------------------------------------
unsigned long long WebMDemuxer::getAudioCodecDelay() const
{
	return m_pAudioTrack ? m_pAudioTrack->GetCodecDelay() : 0;
}

//-----------------------------------------------------------------------------
// Purpose: Return the sample rate declared in the container.
//-----------------------------------------------------------------------------
double WebMDemuxer::getSampleRate() const
{
	return m_pAudioTrack->GetSamplingRate();
}

//-----------------------------------------------------------------------------
// Purpose: Read the selected track's channel count.
//-----------------------------------------------------------------------------
int WebMDemuxer::getChannels() const
{
	return static_cast<int>( m_pAudioTrack->GetChannels() );
}

//-----------------------------------------------------------------------------
// Purpose: Report the bit depth declared by the audio track.
//-----------------------------------------------------------------------------
int WebMDemuxer::getAudioDepth() const
{
	return static_cast<int>( m_pAudioTrack->GetBitDepth() );
}

//-----------------------------------------------------------------------------
// Purpose: Read one requested packet while preserving block timing and padding.
//-----------------------------------------------------------------------------
bool WebMDemuxer::readFrame( WebMFrame *pVideoFrame, WebMFrame *pAudioFrame )
{
	const long videoTrackNumber = pVideoFrame && m_pVideoTrack ? m_pVideoTrack->GetNumber() : 0;
	const long audioTrackNumber = pAudioFrame && m_pAudioTrack ? m_pAudioTrack->GetNumber() : 0;
	bool blockEntryEOS = false;

	if ( pVideoFrame )
	{
		pVideoFrame->bufferSize = 0;
		pVideoFrame->discardPaddingNs = 0;
	}
	if ( pAudioFrame )
	{
		pAudioFrame->bufferSize = 0;
		pAudioFrame->discardPaddingNs = 0;
	}

	if ( ( videoTrackNumber == 0 && audioTrackNumber == 0 ) || m_bEos )
		return false;
	if ( !m_pCluster )
		m_pCluster = m_pSegment->GetFirst();

	do
	{
		// Keep the current block until every laced frame has been consumed.
		bool getNewBlock = false;
		long status = 0;
		// Advance to a new cluster only after exhausting its block entries.
		if ( !m_pBlockEntry && !blockEntryEOS )
		{
			status = m_pCluster->GetFirst( m_pBlockEntry );
			getNewBlock = true;
		}
		else if ( blockEntryEOS || m_pBlockEntry->EOS() )
		{
			m_pCluster = m_pSegment->GetNext( m_pCluster );
			if ( !m_pCluster || m_pCluster->EOS() )
			{
				m_bEos = true;
				return false;
			}
			status = m_pCluster->GetFirst( m_pBlockEntry );
			blockEntryEOS = false;
			getNewBlock = true;
		}
		else if ( !m_pBlock || m_nBlockFrameIndex == m_pBlock->GetFrameCount() ||
			notSupportedTrackNumber( videoTrackNumber, audioTrackNumber ) )
		{
			status = m_pCluster->GetNext( m_pBlockEntry, m_pBlockEntry );
			if ( !m_pBlockEntry || m_pBlockEntry->EOS() )
			{
				blockEntryEOS = true;
				continue;
			}
			getNewBlock = true;
		}
		if ( status || !m_pBlockEntry )
			return false;
		if ( getNewBlock )
		{
			m_pBlock = m_pBlockEntry->GetBlock();
			m_nBlockFrameIndex = 0;
		}
	} while ( blockEntryEOS || notSupportedTrackNumber( videoTrackNumber, audioTrackNumber ) );

	WebMFrame *pFrame = nullptr;
	const long trackNumber = static_cast<long>( m_pBlock->GetTrackNumber() );
	if ( trackNumber == videoTrackNumber )
		pFrame = pVideoFrame;
	else if ( trackNumber == audioTrackNumber )
		pFrame = pAudioFrame;
	else
	{
		assert( false );
		return false;
	}

	const int blockFrameIndex = m_nBlockFrameIndex++;
	const int blockFrameCount = m_pBlock->GetFrameCount();
	const mkvparser::Block::Frame &blockFrame = m_pBlock->GetFrame( blockFrameIndex );
	if ( blockFrame.len > pFrame->bufferCapacity )
	{
		unsigned char *pNewBuffer =
			static_cast<unsigned char *>( std::realloc( pFrame->buffer, static_cast<size_t>( blockFrame.len ) ) );
		if ( !pNewBuffer )
			return false;
		pFrame->buffer = pNewBuffer;
		pFrame->bufferCapacity = blockFrame.len;
	}
	pFrame->bufferSize = blockFrame.len;
	pFrame->time = m_pBlock->GetTime( m_pCluster ) / 1e9;
	pFrame->key = m_pBlock->IsKey();

	// Apply padding once per laced block, at the end selected by its sign.
	const long long discardPadding = m_pBlock->GetDiscardPadding();
	if ( ( discardPadding > 0 && blockFrameIndex == blockFrameCount - 1 ) ||
		( discardPadding < 0 && blockFrameIndex == 0 ) )
	{
		pFrame->discardPaddingNs = discardPadding;
	}

	return blockFrame.Read( m_pReader, pFrame->buffer ) == 0;
}

//-----------------------------------------------------------------------------
// Purpose: Skip blocks belonging to unrequested tracks.
//-----------------------------------------------------------------------------
bool WebMDemuxer::notSupportedTrackNumber( long videoTrackNumber, long audioTrackNumber ) const
{
	const long trackNumber = static_cast<long>( m_pBlock->GetTrackNumber() );
	return trackNumber != videoTrackNumber && trackNumber != audioTrackNumber;
}

//-----------------------------------------------------------------------------
// Purpose: Estimate the frame rate from the first packets and rewind.
//-----------------------------------------------------------------------------
double WebMDemuxer::getFrameRate()
{
	if ( m_flFramerate != 0.0 )
		return m_flFramerate;

	WebMFrame videoFrame;
	unsigned int frames = 0;
	while ( frames < 50 && readFrame( &videoFrame, nullptr ) )
		++frames;
	m_flFramerate = frames > 1 && videoFrame.time > 0.0 ? ( frames - 1 ) / videoFrame.time : 0.0;
	resetVideo();
	return m_flFramerate;
}
