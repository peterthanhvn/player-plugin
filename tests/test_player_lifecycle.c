#include "test_util.h"

#include "player.h"

#include <string.h>

static void stats_callback(void *opaque, const PlayerStatsReport *report) {
  (void)opaque;
  (void)report;
}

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

  player_set_stats_callback(player, stats_callback, NULL, 1000,
                            PLAYER_STATS_ALL);
  player_configure_stats(player, 250, PLAYER_STATS_NONE);
  player_configure_stats(player, 500, PLAYER_STATS_ALL);

  /* Reopen is only valid while a successfully opened Player still owns its
   * process thread and queue synchronization objects. It must fail safely on
   * a fresh/stopped instance instead of dereferencing NULL queue mutexes. */
  CHECK(player_reopen(player, NULL, 0.0) < 0);

  CHECK(player_global_try_deinit() < 0);
  player_global_request_shutdown();
  CHECK(player_create() == NULL);
  CHECK(player_global_try_deinit() < 0);
  player_destroy(player);
  CHECK(player_global_try_deinit() == 0);
  CHECK(player_global_try_deinit() == 0);
  player = player_create(); /* a new native session is allowed */
  CHECK(player != NULL);
  player_destroy(player);
  CHECK(player_global_try_deinit() == 0);
  TEST_MAIN_END();
}
