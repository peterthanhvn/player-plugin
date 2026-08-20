#include "player_private.h"
#include "player_source.h"
#include "player_url.h"
#include "client_source.h"

void player_source_select(Player *player, PlayerSourceType source,
                          const char *url) {
  if (!player)
    return;
  player->is_client_source =
      player_select_is_client((int)source, url);
}

int player_source_read_thread(void *arg) {
  Player *player = arg;
  if (!player)
    return AVERROR(EINVAL);
  return player->is_client_source
             ? client_source_read_thread(player)
             : avformat_source_read_thread(player);
}

void player_source_close(Player *player) {
  if (!player)
    return;
  if (player->is_client_source)
    client_source_close(player);
  else if (player->ic)
    avformat_close_input(&player->ic);
}
