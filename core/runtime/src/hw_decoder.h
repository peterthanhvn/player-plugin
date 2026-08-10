#ifndef PLAYER_RUNTIME_HW_DECODER_H
#define PLAYER_RUNTIME_HW_DECODER_H

#include <libavcodec/avcodec.h>

typedef struct Player Player;

/* Configure the already prepared codec context. `codec` is explicit because
 * avctx->codec is NULL until avcodec_open2() for this production pipeline. */
int hw_decoder_configure(Player *player, AVCodecContext *avctx,
                         const AVCodec *codec);
int hw_decoder_resolve_frame(Player *player, AVFrame *decoded,
                             AVFrame **resolved);

#endif
