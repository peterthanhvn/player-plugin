#ifndef PLAYER_CORE_HW_DECODER_H
#define PLAYER_CORE_HW_DECODER_H

#include <stddef.h>

#include <libavcodec/avcodec.h>

#include "player.h"

typedef struct HwDecoder HwDecoder;

HwDecoder *hw_decoder_create(void);
void hw_decoder_destroy(HwDecoder *hw);

void hw_decoder_set_enabled(HwDecoder *hw, int enabled);
void hw_decoder_set_mode(HwDecoder *hw, PlayerDecodeMode mode);
void hw_decoder_set_d3d11_device(HwDecoder *hw, void *device);

/* Attach the best available D3D11VA device to a codec context that was
 * prepared by player_stream.c. The production core remains responsible for
 * codec options and avcodec_open2(). */
int hw_decoder_configure(HwDecoder *hw, AVCodecContext *avctx,
                         const AVCodec *codec);
void hw_decoder_close(HwDecoder *hw);
int hw_decoder_adapter(HwDecoder *hw);

int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame,
                             AVFrame **resolved, int *native_nv12);

PlayerDecodeBackend hw_decoder_backend(HwDecoder *hw);
const char *hw_decoder_backend_name(PlayerDecodeBackend backend);
size_t hw_decoder_fallback_reason(HwDecoder *hw, char *buffer,
                                  size_t buffer_size);

#endif
