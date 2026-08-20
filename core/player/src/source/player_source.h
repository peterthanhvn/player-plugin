#ifndef PLAYER_SOURCE_H
#define PLAYER_SOURCE_H

#include "player.h"

void player_source_select(Player *player, PlayerSourceType source,
                          const char *url);
int player_source_read_thread(void *arg);
void player_source_close(Player *player);

/* AVFormat implementation dispatched by player_source_read_thread(). */
int avformat_source_read_thread(void *arg);

#endif
