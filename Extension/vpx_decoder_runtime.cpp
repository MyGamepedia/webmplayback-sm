// Runtime-loaded adaptation of libsimplewebm's VPXDecoder.
#include "WebMDemuxer.hpp"
#include "VPXDecoder.hpp"
#include "vpx_runtime.h"

#include <vpx/vpx_decoder.h>
#include <vpx/vp8dx.h>

//-----------------------------------------------------------------------------
// Purpose: Select the VP8 or VP9 interface and bound the frame thread count.
//-----------------------------------------------------------------------------
VPXDecoder::VPXDecoder( const WebMDemuxer &demuxer, unsigned threads )
	: m_pContext( nullptr ), m_pIterator( nullptr ), m_nDelay( 0 ), m_nLastColorSpace( VPX_CS_UNKNOWN )
{
	if ( !VpxRuntime::IsLoaded() )
		return;

	if ( threads > 8 )
		threads = 8;
	else if ( threads < 1 )
		threads = 1;

	const vpx_codec_dec_cfg_t codecConfig = { threads, 0, 0 };
	vpx_codec_iface_t *pCodec = nullptr;
	switch ( demuxer.getVideoCodec() )
	{
	case WebMDemuxer::VIDEO_VP8:
		pCodec = VpxRuntime::Vp8Decoder();
		break;
	case WebMDemuxer::VIDEO_VP9:
		pCodec = VpxRuntime::Vp9Decoder();
		m_nDelay = static_cast<int>( threads ) - 1;
		break;
	default:
		return;
	}

	m_pContext = new vpx_codec_ctx_t;
	if ( !pCodec ||
		VpxRuntime::DecoderInit( reinterpret_cast<vpx_codec_ctx_t *>( m_pContext ), pCodec, &codecConfig,
			m_nDelay > 0 ? VPX_CODEC_USE_FRAME_THREADING : 0 ) != VPX_CODEC_OK )
	{
		delete reinterpret_cast<vpx_codec_ctx_t *>( m_pContext );
		m_pContext = nullptr;
	}
}

//-----------------------------------------------------------------------------
// Purpose: Destroy the decoder before freeing its context.
//-----------------------------------------------------------------------------
VPXDecoder::~VPXDecoder()
{
	if ( m_pContext )
	{
		VpxRuntime::Destroy( reinterpret_cast<vpx_codec_ctx_t *>( m_pContext ) );
		delete reinterpret_cast<vpx_codec_ctx_t *>( m_pContext );
	}
}

//-----------------------------------------------------------------------------
// Purpose: Submit one compressed packet and restart image iteration.
//-----------------------------------------------------------------------------
bool VPXDecoder::decode( const WebMFrame &frame )
{
	if ( !m_pContext || !frame.isValid() )
		return false;
	m_pIterator = nullptr;
	return VpxRuntime::Decode( reinterpret_cast<vpx_codec_ctx_t *>( m_pContext ), frame.buffer,
			   static_cast<unsigned int>( frame.bufferSize ), nullptr, 0 ) == VPX_CODEC_OK;
}

//-----------------------------------------------------------------------------
// Purpose: Ask libvpx to return any frames delayed by threading.
//-----------------------------------------------------------------------------
bool VPXDecoder::flush()
{
	if ( !m_pContext )
		return false;
	m_pIterator = nullptr;
	return VpxRuntime::Decode( reinterpret_cast<vpx_codec_ctx_t *>( m_pContext ), nullptr, 0, nullptr, 0 ) ==
		VPX_CODEC_OK;
}

//-----------------------------------------------------------------------------
// Purpose: Expose a borrowed planar image with consistent chroma ordering.
//-----------------------------------------------------------------------------
VPXDecoder::IMAGE_ERROR VPXDecoder::getImage( Image &image )
{
	if ( !m_pContext )
		return NO_FRAME;

	vpx_codec_iter_t frameIterator = reinterpret_cast<vpx_codec_iter_t>( const_cast<void *>( m_pIterator ) );
	vpx_image_t *pImage = VpxRuntime::GetFrame( reinterpret_cast<vpx_codec_ctx_t *>( m_pContext ), &frameIterator );
	m_pIterator = frameIterator;
	if ( !pImage )
		return NO_FRAME;

	if ( pImage->cs != VPX_CS_UNKNOWN )
		m_nLastColorSpace = pImage->cs;
	if ( !( pImage->fmt & VPX_IMG_FMT_PLANAR ) ||
		( pImage->fmt & ( VPX_IMG_FMT_HAS_ALPHA | VPX_IMG_FMT_HIGHBITDEPTH ) ) || !pImage->stride[0] ||
		!pImage->stride[1] || !pImage->stride[2] )
	{
		return UNSUPPORTED_FRAME;
	}

	// Normalize YV12 and I420 to the same plane order for the shader.
	const int uPlane = !!( pImage->fmt & VPX_IMG_FMT_UV_FLIP ) + 1;
	const int vPlane = !( pImage->fmt & VPX_IMG_FMT_UV_FLIP ) + 1;
	image.w = pImage->d_w;
	image.h = pImage->d_h;
	image.cs = m_nLastColorSpace;
	image.chromaShiftW = pImage->x_chroma_shift;
	image.chromaShiftH = pImage->y_chroma_shift;
	image.planes[0] = pImage->planes[0];
	image.planes[1] = pImage->planes[uPlane];
	image.planes[2] = pImage->planes[vPlane];
	image.linesize[0] = pImage->stride[0];
	image.linesize[1] = pImage->stride[uPlane];
	image.linesize[2] = pImage->stride[vPlane];
	return NO_IMAGE_ERROR;
}

namespace
{
//-----------------------------------------------------------------------------
// Purpose: Round up when subsampling an odd plane dimension.
//-----------------------------------------------------------------------------
int CeilRshift( int value, int shift )
{
	return ( value + ( 1 << shift ) - 1 ) >> shift;
}
}

//-----------------------------------------------------------------------------
// Purpose: Compute the visible width of a luma or chroma plane.
//-----------------------------------------------------------------------------
int VPXDecoder::Image::getWidth( int plane ) const
{
	return plane == 0 ? w : CeilRshift( w, chromaShiftW );
}

//-----------------------------------------------------------------------------
// Purpose: Compute the visible height of a luma or chroma plane.
//-----------------------------------------------------------------------------
int VPXDecoder::Image::getHeight( int plane ) const
{
	return plane == 0 ? h : ( ( h + ( 1 << chromaShiftH ) - 1 ) >> chromaShiftH );
}
