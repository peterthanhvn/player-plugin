#include "test_util.h"

#include "player.h"

#include <string.h>

int main(void) {
  Player *player = player_create();
  CHECK(player != NULL);
  CHECK(player_get_state(player) == PLAYER_STATE_IDLE);
  CHECK(player_get_decode_backend(player) == PLAYER_DECODE_SOFTWARE);
  CHECK(strcmp(player_decode_backend_name(PLAYER_DECODE_SOFTWARE),
               "software") == 0);

  player_set_hardware_decode(player, 1);
  player_set_d3d11_device(player, NULL);
  player_set_performance_log(player, 1);
  CHECK(player_is_hardware_decode_active(player) == 0);

  player_destroy(player);
  TEST_MAIN_END();
}
