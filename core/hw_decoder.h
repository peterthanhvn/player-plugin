#ifndef HW_DECODER_H
#define HW_DECODER_H

#include <stddef.h>

#include <libavcodec/avcodec.h>

#include "player.h"

typedef struct HwDecoder HwDecoder;

HwDecoder *hw_decoder_create(void);
void       hw_decoder_destroy(HwDecoder *hw);

void hw_decoder_set_enabled(HwDecoder *hw, int enabled);
void hw_decoder_set_d3d11_device(HwDecoder *hw, void *device);

/* Opens either the best available D3D11VA candidate or a software decoder.
 * On success, ownership of *out_ctx belongs to the caller. */
int hw_decoder_open(HwDecoder *hw, const AVCodec *codec,
                    const AVCodecParameters *params, int thread_count,
                    AVCodecContext **out_ctx);

/* Releases per-session GPU resources, preserving requested configuration. */
void hw_decoder_close(HwDecoder *hw);

/* Normalizes one decoder output for the renderer.
 * native_nv12=1 means decoded is the original D3D11 frame on Qt's device.
 * Otherwise decoded is either the original software frame or an owned transfer
 * frame valid until the next call/close. */
int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame,
                             AVFrame **decoded, int *native_nv12);

PlayerDecodeBackend hw_decoder_backend(HwDecoder *hw);
const char *hw_decoder_backend_name(PlayerDecodeBackend backend);
size_t hw_decoder_fallback_reason(HwDecoder *hw, char *buf, size_t bufsize);

#endif /* HW_DECODER_H */
