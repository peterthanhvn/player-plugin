#include "player.h"
#include "test_util.h"

#include <libavutil/log.h>

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define sleep_ms(ms) Sleep(ms)
#else
#include <unistd.h>
#define sleep_ms(ms) usleep((ms) * 1000)
#endif

static int file_contains(const char *path, const char *needle) {
  FILE *file = fopen(path, "rb");
  if (!file)
    return 0;
  char buffer[32768];
  size_t size = fread(buffer, 1, sizeof(buffer) - 1, file);
  fclose(file);
  buffer[size] = '\0';
  return strstr(buffer, needle) != NULL;
}

int main(void) {
  const char *path = "test_player_log_output.log";
  remove(path);
  /* A host may query GPUs before player_global_init: that first enumeration
   * logs to stderr only. The PROBE lines must still reach the captured
   * history, and so must the render adapter choice made during init. */
  uint32_t luid_low = 0;
  int32_t luid_high = 0;
  int have_gpu = player_recommended_render_adapter(&luid_low, &luid_high) == 0;
  CHECK(player_global_init() == 0);

#if PLAYER_ENABLE_DIAGNOSTIC_LOG
  player_log_write(PLAYER_LOG_LEVEL_WARNING, "test", "history marker");
  CHECK(player_log_start_export(path, PLAYER_LOG_LEVEL_INFO,
                                2U * 1024U * 1024U) == 0);
  player_log_write(PLAYER_LOG_LEVEL_INFO, "test", "live marker");
  av_log(NULL, AV_LOG_WARNING, "ffmpeg marker\n");
  player_log_stop_export();
  CHECK(player_log_wait_for_stop(1000) == 0);
  CHECK(player_log_get_state() == PLAYER_LOG_EXPORT_STOPPED);
  CHECK(file_contains(path, "history marker"));
  CHECK(file_contains(path, "live marker"));
  CHECK(file_contains(path, "ffmpeg marker"));
  CHECK(file_contains(path, "[render-adapter] chosen="));
  if (have_gpu)
    CHECK(file_contains(path, "[gpu-probe] adapter=0 luid="));
  else
    printf("no hardware GPU: gpu-probe history check skipped\n");
  CHECK(player_log_dropped_count() == 0);

  /* A full fixed-name log must clear itself and keep exporting instead of
   * stopping for the rest of the application session. */
  CHECK(player_log_start_export(path, PLAYER_LOG_LEVEL_INFO, 512) == 0);
  for (int i = 0; i < 40; ++i)
    player_log_write(PLAYER_LOG_LEVEL_INFO, "test",
                     "rollover filler %02d abcdefghijklmnopqrstuvwxyz", i);
  player_log_write(PLAYER_LOG_LEVEL_INFO, "test", "post rollover marker");
  sleep_ms(100);
  CHECK(player_log_get_state() == PLAYER_LOG_EXPORTING);
  player_log_stop_export();
  CHECK(player_log_wait_for_stop(1000) == 0);
  CHECK(file_contains(path, "Previous content cleared"));
  CHECK(file_contains(path, "post rollover marker"));
#else
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "test", "disabled marker");
  CHECK(player_log_start_export(path, PLAYER_LOG_LEVEL_INFO, 1024) == -5);
  CHECK(player_log_get_state() == PLAYER_LOG_EXPORT_STOPPED);
  CHECK(player_log_dropped_count() == 0);
  CHECK(!file_contains(path, "disabled marker"));
#endif

  player_global_deinit();
  remove(path);
  TEST_MAIN_END();
}
