#ifndef PLAYER_RECORD_H
#define PLAYER_RECORD_H

#include "player.h"
#include <libavcodec/packet.h>

void player_record_write_packet(Player *player, AVPacket *packet);

#endif
