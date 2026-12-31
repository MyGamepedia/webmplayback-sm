#ifndef _INCLUDE_WEBMPLAYER_VPX_RUNTIME_H_
#define _INCLUDE_WEBMPLAYER_VPX_RUNTIME_H_

#include <string>
#include <vpx/vpx_decoder.h>
#include <vpx/vp8dx.h>

class VpxRuntime final
{
public:
	static bool Load( std::string &error );
	static void Unload();
	static bool IsLoaded();
	static const char *Version();

	static vpx_codec_iface_t *Vp8Decoder();
	static vpx_codec_iface_t *Vp9Decoder();
	static vpx_codec_err_t DecoderInit( vpx_codec_ctx_t *pContext, vpx_codec_iface_t *pInterface,
		const vpx_codec_dec_cfg_t *pConfig, vpx_codec_flags_t flags );
	static vpx_codec_err_t Decode(
		vpx_codec_ctx_t *pContext, const uint8_t *pData, unsigned int dataSize, void *pUserPrivate, long deadline );
	static vpx_image_t *GetFrame( vpx_codec_ctx_t *pContext, vpx_codec_iter_t *pIterator );
	static vpx_codec_err_t Destroy( vpx_codec_ctx_t *pContext );
};

#endif
