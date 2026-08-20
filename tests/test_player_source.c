#include "player_types.h"
#include "player_url.h"
#include "test_util.h"

int main(void) {
  CHECK(player_select_is_client(PLAYER_SOURCE_AUTO,
                                "ahihi://127.0.0.1:9003?id=x") == 1);
  CHECK(player_select_is_client(PLAYER_SOURCE_AUTO,
                                "rtsp://127.0.0.1/live") == 0);
  CHECK(player_select_is_client(PLAYER_SOURCE_AUTO,
                                "https://host/manifest.mpd") == 0);
  CHECK(player_select_is_client(PLAYER_SOURCE_AUTO, NULL) == 0);

  CHECK(player_select_is_client(PLAYER_SOURCE_CLIENT,
                                "rtsp://127.0.0.1/live") == 1);
  CHECK(player_select_is_client(PLAYER_SOURCE_CLIENT, NULL) == 1);
  CHECK(player_select_is_client(PLAYER_SOURCE_AVFORMAT,
                                "ahihi://127.0.0.1:9003?id=x") == 0);
  CHECK(player_select_is_client(PLAYER_SOURCE_AVFORMAT, NULL) == 0);

  TEST_MAIN_END();
}
