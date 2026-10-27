#ifndef PLAYER_STREAM_H
#define PLAYER_STREAM_H

#include "player.h"

/* Lost-GPU fallback (spec 5.7): reopens the video decoder in software and
 * releases the GPU ticket. 0 ok (or already software), < 0 retry later
 * (the video thread retries at most every GPU_DEVICE_ERROR_RETRY_MS);
 * AVERROR(EPERM) in PLAYER_DECODE_MODE_HARDWARE_ONLY. Video thread only. */
int player_fallback_to_software(Player *is);
int stream_component_open(Player *player, int stream_index);
void stream_component_close(Player *player, int stream_index);
void stream_cycle_channel(Player *player, int codec_type);

#endif
