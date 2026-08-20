#ifndef PLAYER_CLIENT_SOURCE_H
#define PLAYER_CLIENT_SOURCE_H

#include "player.h"

int client_source_read_thread(void *arg);
void client_source_close(Player *player);

#endif
