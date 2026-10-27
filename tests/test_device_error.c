/* Lost-GPU fallback and saturated guard, end to end (spec 5.5, 5.7). Without
 * a Qt device the GPU open is a d3d11va-shared session on an enumerated
 * adapter, so one GPU is enough.
 * Mode (argv[2]):
 * - "transfer" (default): every download of the shared session fails, as on
 *   a removed device (TDR);
 * - "decode": the decode step fails and the device reports itself removed;
 *   in both, within 3 s the stream decodes in software, frames keep coming
 *   (>= 15 in 3 s and still in the last second: 4K HEVC in software on a
 *   loaded CPU is slow, so the floor proves progress, not a rate), the
 *   adapter is excluded from placement (also after the stream closed) and
 *   "[gpu-alloc] adapter=N excluded (device lost)" is logged;
 * - "saturated": the health check is fed 50 % of the source rate (test hook
 *   player_debug_saturation_input): first 6 s at the real rate are never
 *   flagged, then after 5 s of samples the adapter is flagged saturated, the
 *   stream keeps running on it, a new reserve skips it, and closing the
 *   stream clears it.
 * The clip must keep the player PLAYING for the whole test (a 4K clip of a
 * few minutes; CMake defaults to C:/tmp/tg4k/long_10min.mp4).
 * Exit 77 (skip): no clip, or no d3d11va-shared session on this machine. */
#include "player.h"
#include "player_private.h"
#include "player_sync.h"
#include "hw_decoder.h"
#include "gpu_allocator.h"
#include "test_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PLAYER_STATIC test hook (player_video.c): > 0 scales the decoded fps the
 * health check sees; 0 = real input. */
void player_debug_saturation_input(double decoded_ratio);

static uint64_t seq;

/* Pull frames for ms; returns frames seen in that time. */
static uint64_t pump(Player *p, int ms) {
  uint64_t start = seq;
  int64_t end = player_tick_ms() + ms;
  while (player_tick_ms() < end) {
    PlayerFrame *f = NULL;
    if (player_acquire_frame(p, seq, &f)) {
      PlayerFrameInfo info;
      player_frame_info(f, &info);
      seq = info.seq;
      player_frame_release(f);
    }
    player_sleep_ms(5);
  }
  return seq - start;
}

/* Where a new small stream that only `adapter` decodes would be placed
 * (memory ample): adapter, or GA_TARGET_CPU with the reason. */
static int reserve_only_on(int adapter, char *reason, size_t size) {
  GaRequest rq;
  memset(&rq, 0, sizeof(rq));
  rq.codec = GA_CODEC_H264;
  rq.cost = rq.render_cost = 1;
  rq.bit_depth = 8;
  rq.qt_adapter = -1;
  rq.codec_mask = 1u << adapter;
  rq.vram_estimate = 1;
  rq.avail_ram = UINT64_MAX;
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i) {
    rq.mem[i].known = 1;
    rq.mem[i].budget = (uint64_t)1 << 40;
  }
  GaTicket t;
  int target = ga_reserve(&rq, &t);
  if (reason) snprintf(reason, size, "%s", t.reason);
  ga_release(&t);
  return target;
}

static int file_contains(const char *path, const char *needle) {
  FILE *file = fopen(path, "rb");
  if (!file) return 0;
  static char buffer[8 << 20];
  size_t size = fread(buffer, 1, sizeof(buffer) - 1, file);
  fclose(file);
  buffer[size] = '\0';
  return strstr(buffer, needle) != NULL;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    puts("usage: test_device_error <clip> [transfer|decode|saturated]");
    return 2;
  }
  FILE *clip = fopen(argv[1], "rb");
  if (!clip) {
    printf("SKIP: clip %s not found\n", argv[1]);
    return 77;
  }
  fclose(clip);
  const char *mode = argc > 2 ? argv[2] : "transfer";
  const int decode_mode = !strcmp(mode, "decode");
  const int saturated_mode = !strcmp(mode, "saturated");
  printf("mode=%s\n", mode);
  player_global_init();
  player_log_set_console_enabled(1);
  char log_path[64];
  snprintf(log_path, sizeof(log_path), "test_device_error_%s.log", mode);
  remove(log_path);
#if PLAYER_ENABLE_DIAGNOSTIC_LOG
  CHECK(player_log_start_export(log_path, PLAYER_LOG_LEVEL_INFO, 64u << 20) == 0);
#endif
  Player *p = player_create();
  CHECK(p != NULL);
  if (!p) return 1;
  player_set_decode_mode(p, PLAYER_DECODE_MODE_AUTO);
  player_set_output_size(p, 640, 360); /* smaller than the source: scaler path */
  CHECK(player_open(p, argv[1], 0, PLAYER_SOURCE_AUTO, URL_SOURCE_LIVE) == 0);

  int shared = 0;
  for (int i = 0; i < 50 && !shared; ++i) {
    pump(p, 100);
    shared = player_get_decode_backend(p) == PLAYER_DECODE_D3D11VA_SHARED && seq > 3;
  }
  if (!shared) {
    printf("SKIP: no d3d11va-shared session (backend=%s frames=%llu)\n",
           player_decode_backend_name(player_get_decode_backend(p)),
           (unsigned long long)seq);
    player_destroy(p);
    player_global_deinit();
    return 77;
  }
  const int adapter = hw_decoder_adapter(p->hw_decoder);
  printf("shared session up on adapter %d, frames=%llu\n", adapter,
         (unsigned long long)seq);
  CHECK(adapter >= 0);
  if (adapter < 0) {
    player_destroy(p);
    player_global_deinit();
    TEST_MAIN_END();
  }
  CHECK(hw_decoder_device_error(p->hw_decoder) == 0);
  CHECK(reserve_only_on(adapter, NULL, 0) == adapter);
  char expected[600];
  char reason[160] = "";

  if (saturated_mode) {
    /* At the real rate: never flagged (longer than the 5 s hold). */
    for (int i = 0; i < 65; ++i) {
      pump(p, 100);
      if (reserve_only_on(adapter, NULL, 0) != adapter) {
        printf("flagged at the real rate after %d ms\n", (i + 1) * 100);
        CHECK(!"saturated at the real rate");
        break;
      }
    }
    player_debug_saturation_input(0.5);
    int flagged = 0;
    int64_t start = player_tick_ms();
    while (!flagged && player_tick_ms() - start < 9000) {
      pump(p, 100);
      flagged = reserve_only_on(adapter, reason, sizeof(reason)) == GA_TARGET_CPU;
    }
    int64_t took = player_tick_ms() - start;
    printf("saturated after %lld ms (reason: %s)\n", (long long)took, reason);
    CHECK(flagged);
    CHECK(took >= 4000); /* a 5 s run of 1 s windows, not one window */
    CHECK(strstr(reason, "saturated") != NULL);
    /* The running stream is not moved. */
    uint64_t window = pump(p, 1000);
    printf("after the flag: backend=%s frames in 1 s=%llu\n",
           player_decode_backend_name(player_get_decode_backend(p)),
           (unsigned long long)window);
    CHECK(window >= 15);
    CHECK(player_get_decode_backend(p) == PLAYER_DECODE_D3D11VA_SHARED);
    CHECK(hw_decoder_adapter(p->hw_decoder) == adapter);
    player_debug_saturation_input(0);
    snprintf(expected, sizeof(expected), "[gpu-alloc] adapter=%d saturated (%s)", adapter,
             argv[1]);
  } else {
    if (decode_mode)
      hw_decoder_debug_fail_shared_decode(1);
    else
      hw_decoder_debug_fail_shared_transfer(1);
    int64_t start = player_tick_ms();
    int software = 0;
    while (!software && player_tick_ms() - start < 3000) {
      pump(p, 50);
      software = player_get_decode_backend(p) == PLAYER_DECODE_SOFTWARE &&
                 hw_decoder_adapter(p->hw_decoder) < 0;
    }
    printf("software after %lld ms\n", (long long)(player_tick_ms() - start));
    CHECK(software);
    char fallback[192];
    player_get_fallback_reason(p, fallback, sizeof(fallback));
    printf("fallback reason: %s\n", fallback);
    CHECK(strstr(fallback, "device lost") != NULL);
    /* The adapter is excluded for new streams. */
    CHECK(reserve_only_on(adapter, reason, sizeof(reason)) == GA_TARGET_CPU);
    CHECK(strstr(reason, "excluded") != NULL);
    /* Frames keep arriving (the hooks stay armed: software ignores them). */
    uint64_t window = pump(p, 2000);
    uint64_t last = pump(p, 1000);
    window += last;
    printf("after the fallback: backend=%s frames in 3 s=%llu (last 1 s=%llu) state=%d\n",
           player_decode_backend_name(player_get_decode_backend(p)),
           (unsigned long long)window, (unsigned long long)last, (int)player_get_state(p));
    CHECK(window >= 15);
    CHECK(last >= 1);
    CHECK(player_get_state(p) == PLAYER_STATE_PLAYING);
    CHECK(player_get_decode_backend(p) == PLAYER_DECODE_SOFTWARE);
    hw_decoder_debug_fail_shared_transfer(0);
    hw_decoder_debug_fail_shared_decode(0);
    snprintf(expected, sizeof(expected), "[gpu-alloc] adapter=%d excluded (device lost)",
             adapter);
  }

  /* Closing joins every thread: none is wedged on the broken device. */
  int64_t t = player_tick_ms();
  player_destroy(p);
  int64_t close_ms = player_tick_ms() - t;
  printf("destroy took %lld ms\n", (long long)close_ms);
  CHECK(close_ms < 5000);
  if (saturated_mode)
    CHECK(reserve_only_on(adapter, NULL, 0) == adapter); /* closing clears it */
  else
    CHECK(reserve_only_on(adapter, NULL, 0) == GA_TARGET_CPU); /* sticky */
#if PLAYER_ENABLE_DIAGNOSTIC_LOG
  player_log_stop_export();
  CHECK(player_log_wait_for_stop(3000) == 0);
  printf("expect log: %s\n", expected);
  CHECK(file_contains(log_path, expected));
#endif
  player_global_deinit();
  TEST_MAIN_END();
}
