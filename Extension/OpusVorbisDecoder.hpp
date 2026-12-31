/*
  MIT License
  Copyright (c) 2016 Błażej Szczygieł

  See WebMDemuxer.hpp for the complete license text.
*/

#ifndef OPUSVORBISDECODER_HPP
#define OPUSVORBISDECODER_HPP
#if defined( _WIN32 )
#pragma once
#endif

#include "WebMDemuxer.hpp"
#include "pcm_audio_trimmer.h"

struct VorbisDecoder;
struct OpusDecoder;

class OpusVorbisDecoder
{
	OpusVorbisDecoder( const OpusVorbisDecoder & );
	void operator=( const OpusVorbisDecoder & );

public:
	OpusVorbisDecoder( const WebMDemuxer &demuxer );
	~OpusVorbisDecoder();

	bool isOpen() const;
	int getBufferSamples() const { return m_nBufferSamples; }
	bool getPCMS16( WebMFrame &frame, short *pBuffer, int &numOutSamples );

private:
	bool openVorbis( const WebMDemuxer &demuxer );
	bool openOpus( const WebMDemuxer &demuxer );
	void close();

	VorbisDecoder *m_pVorbis;
	OpusDecoder *m_pOpus;
	int m_nBufferSamples;
	int m_nChannels;
	int m_nSampleRate;
	long long m_nOpusPreSkipFrames;
	PcmAudioTrimmer m_Trimmer;
};

#endif
