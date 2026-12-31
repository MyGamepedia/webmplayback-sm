#include "OpusVorbisDecoder.hpp"
#include "VPXDecoder.hpp"
#include "WebMDemuxer.hpp"
#include "vpx_runtime.h"

#include "webm_reader.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
//-----------------------------------------------------------------------------
// Purpose: Label the video format in the smoke test report.
//-----------------------------------------------------------------------------
const char *VideoCodecName( WebMDemuxer::VIDEO_CODEC codec )
{
	return codec == WebMDemuxer::VIDEO_VP8 ? "VP8" : codec == WebMDemuxer::VIDEO_VP9 ? "VP9" : "none";
}

//-----------------------------------------------------------------------------
// Purpose: Label the audio format in the smoke test report.
//-----------------------------------------------------------------------------
const char *AudioCodecName( WebMDemuxer::AUDIO_CODEC codec )
{
	return codec == WebMDemuxer::AUDIO_VORBIS ? "Vorbis" : codec == WebMDemuxer::AUDIO_OPUS ? "Opus" : "none";
}

// FNV-1a over the visible Y, Cb and Cr bytes, one line per frame.
//-----------------------------------------------------------------------------
// Purpose: Hash visible plane bytes independently of decoder row padding.
//-----------------------------------------------------------------------------
void WriteImageHash( const VPXDecoder::Image &image, FILE *pOutput )
{
	if ( !pOutput )
		return;
	unsigned int hash = 2166136261u;
	for ( int plane = 0; plane < 3; ++plane )
	{
		const int width = plane == 0 ? image.w : ( image.w + 1 ) / 2;
		const int height = plane == 0 ? image.h : ( image.h + 1 ) / 2;
		for ( int y = 0; y < height; ++y )
		{
			const unsigned char *pRow = image.planes[plane] + y * image.linesize[plane];
			for ( int x = 0; x < width; ++x )
				hash = ( hash ^ pRow[x] ) * 16777619u;
		}
	}
	std::fprintf( pOutput, "%08x\n", hash );
}
}

//-----------------------------------------------------------------------------
// Purpose: Decode a complete movie and report video and audio totals.
//-----------------------------------------------------------------------------
int main( int argc, char **argv )
{
	if ( argc != 2 && argc != 3 )
	{
		std::fprintf( stderr, "usage: codec_smoke <video.webm> [frame hash output]\n" );
		return 2;
	}

	FILE *pHashFile = argc == 3 ? std::fopen( argv[2], "wb" ) : nullptr;
	if ( argc == 3 && !pHashFile )
	{
		std::fprintf( stderr, "could not create the frame hash output\n" );
		return 2;
	}

	std::string error;
	if ( !VpxRuntime::Load( error ) )
	{
		std::fprintf( stderr, "libvpx load failed: %s\n", error.c_str() );
		return 3;
	}

	// The stack-owned decoder must be destroyed before its DLL is unloaded.
	std::atexit( VpxRuntime::Unload );

	WebmMkvReader reader( argv[1] );
	if ( !reader.IsOpen() )
	{
		std::fprintf( stderr, "could not open input\n" );
		return 4;
	}

	WebMDemuxer demuxer( &reader );
	if ( !demuxer.isOpen() || demuxer.getVideoCodec() == WebMDemuxer::NO_VIDEO )
	{
		std::fprintf( stderr, "unsupported or invalid WebM\n" );
		return 5;
	}

	VPXDecoder videoDecoder( demuxer, 2 );
	if ( !videoDecoder.isOpen() )
	{
		std::fprintf( stderr, "could not initialize %s decoder\n", VideoCodecName( demuxer.getVideoCodec() ) );
		return 6;
	}

	OpusVorbisDecoder *pAudioDecoder = nullptr;
	std::vector<short> pcm;
	if ( demuxer.getAudioCodec() != WebMDemuxer::NO_AUDIO )
	{
		pAudioDecoder = new OpusVorbisDecoder( demuxer );
		if ( !pAudioDecoder->isOpen() )
		{
			std::fprintf( stderr, "could not initialize %s decoder\n", AudioCodecName( demuxer.getAudioCodec() ) );
			delete pAudioDecoder;
			return 7;
		}
		pcm.resize(
			static_cast<size_t>( pAudioDecoder->getBufferSamples() ) * static_cast<size_t>( demuxer.getChannels() ) );
	}

	WebMFrame videoFrame;
	WebMFrame audioFrame;
	int packets = 0;
	int videoPackets = 0;
	int images = 0;
	int audioPackets = 0;
	long long audioSampleFrames = 0;
	long long signedDiscardPaddingNs = 0;
	while ( demuxer.readFrame( &videoFrame, pAudioDecoder ? &audioFrame : nullptr ) )
	{
		++packets;
		if ( videoFrame.isValid() )
		{
			++videoPackets;
			if ( !videoDecoder.decode( videoFrame ) )
			{
				std::fprintf( stderr, "video decode failed at packet %d\n", packets );
				delete pAudioDecoder;
				return 8;
			}

			for ( ;; )
			{
				VPXDecoder::Image image{};
				const VPXDecoder::IMAGE_ERROR imageResult = videoDecoder.getImage( image );
				if ( imageResult == VPXDecoder::NO_FRAME )
					break;
				if ( imageResult != VPXDecoder::NO_IMAGE_ERROR || image.chromaShiftW != 1 || image.chromaShiftH != 1 ||
					image.w <= 0 || image.h <= 0 )
				{
					std::fprintf( stderr, "unsupported decoded image layout\n" );
					delete pAudioDecoder;
					return 9;
				}
				WriteImageHash( image, pHashFile );
				++images;
			}
		}

		if ( pAudioDecoder && audioFrame.isValid() )
		{
			signedDiscardPaddingNs += audioFrame.discardPaddingNs;
			int sampleFrames = 0;
			if ( !pAudioDecoder->getPCMS16( audioFrame, pcm.data(), sampleFrames ) )
			{
				std::fprintf( stderr, "audio decode failed at packet %d\n", packets );
				delete pAudioDecoder;
				return 10;
			}
			++audioPackets;
			audioSampleFrames += sampleFrames;
		}
	}

	// Drain images retained by the frame threads before checking the totals.
	if ( !videoDecoder.flush() )
	{
		std::fprintf( stderr, "video decoder flush failed\n" );
		delete pAudioDecoder;
		return 11;
	}
	for ( ;; )
	{
		VPXDecoder::Image image{};
		const VPXDecoder::IMAGE_ERROR imageResult = videoDecoder.getImage( image );
		if ( imageResult == VPXDecoder::NO_FRAME )
			break;
		if ( imageResult != VPXDecoder::NO_IMAGE_ERROR || image.chromaShiftW != 1 || image.chromaShiftH != 1 ||
			image.w <= 0 || image.h <= 0 )
		{
			std::fprintf( stderr, "unsupported flushed image layout\n" );
			delete pAudioDecoder;
			return 12;
		}
		WriteImageHash( image, pHashFile );
		++images;
	}
	if ( pHashFile )
		std::fclose( pHashFile );

	std::printf( "libvpx=%s video=%s %dx%d images=%d video_packets=%d audio=%s packets=%d "
				 "audio_packets=%d codec_delay_ns=%llu discard_padding_ns=%lld "
				 "audio_sample_frames=%lld\n",
		VpxRuntime::Version(), VideoCodecName( demuxer.getVideoCodec() ), demuxer.getWidth(), demuxer.getHeight(),
		images, videoPackets, AudioCodecName( demuxer.getAudioCodec() ), packets, audioPackets,
		demuxer.getAudioCodecDelay(), signedDiscardPaddingNs, audioSampleFrames );

	delete pAudioDecoder;

	if ( images <= 0 )
	{
		std::fprintf( stderr, "no video images were decoded\n" );
		return 13;
	}
	if ( demuxer.getAudioCodec() != WebMDemuxer::NO_AUDIO && audioSampleFrames <= 0 )
	{
		std::fprintf( stderr, "no audio samples were decoded\n" );
		return 14;
	}
	return 0;
}
