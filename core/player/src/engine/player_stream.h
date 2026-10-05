#ifndef PLAYER_STREAM_H
#define PLAYER_STREAM_H

#include "player.h"

int player_switch_video_decoder(Player *player, int use_hardware);
int stream_component_open(Player *player, int stream_index);
void stream_component_close(Player *player, int stream_index);
void stream_cycle_channel(Player *player, int codec_type);

#endif
