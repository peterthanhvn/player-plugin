/* Render adapter module: pure policy (render_adapter_decide) and the
 * once-per-process apply step (render_adapter_init) with an injected adapter
 * source, so no real GPU is needed. */
#include "render_adapter.h"
#include "player.h"
#include "test_thread.h"
#include "test_util.h"

#include <libavutil/log.h>

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define QT_ENV "QT_D3D_ADAPTER_INDEX"

static RenderAdapterCandidate two[] = {
  {0x9701, 0, 1, 3000.0, "NVIDIA test"},
  {0xb0cb, 0, 2, 1500.0, "Intel test"},
};

static void test_decide(void) {
  RenderAdapterDecision d;

  /* preset: QT_D3D_ADAPTER_INDEX already set wins over everything. */
  d = render_adapter_decide(two, 2, "0", "0x00000000:0x00009701");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_PRESET && d.pick == -1);

  d = render_adapter_decide(two, 2, NULL, "off");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_OFF && d.pick == -1);
  d = render_adapter_decide(two, 2, NULL, "  OFF ");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_OFF);

  /* override valid: the named LUID even though it has fewer engines. */
  d = render_adapter_decide(two, 2, NULL, "0x00000000:0x00009701");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_OVERRIDE && d.pick == 0 &&
        d.warning == RENDER_ADAPTER_WARN_NONE);

  /* override stale: well formed, absent this boot -> recommended + warning. */
  d = render_adapter_decide(two, 2, NULL, "0x00000000:0x0000dead");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_RECOMMENDED && d.pick == 1 &&
        d.warning == RENDER_ADAPTER_WARN_STALE);

  /* override garbage -> recommended + warning. */
  d = render_adapter_decide(two, 2, NULL, "garbage");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_RECOMMENDED && d.pick == 1 &&
        d.warning == RENDER_ADAPTER_WARN_GARBAGE);

  d = render_adapter_decide(two, 2, NULL, NULL);
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_RECOMMENDED && d.pick == 1 &&
        d.warning == RENDER_ADAPTER_WARN_NONE);
  d = render_adapter_decide(two, 2, NULL, "   ");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_RECOMMENDED && d.pick == 1);

  /* single GPU: nothing to choose, even with an override. */
  d = render_adapter_decide(two, 1, NULL, "0x00000000:0x00009701");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_SINGLE_GPU && d.pick == -1);
  /* ...and the ignored override is reported (garbage, stale or valid alike). */
  CHECK(d.warning == RENDER_ADAPTER_WARN_SINGLE_GPU_OVERRIDE);
  d = render_adapter_decide(two, 1, NULL, "garbage");
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_SINGLE_GPU &&
        d.warning == RENDER_ADAPTER_WARN_SINGLE_GPU_OVERRIDE);
  d = render_adapter_decide(two, 1, NULL, NULL);
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_SINGLE_GPU && d.warning == RENDER_ADAPTER_WARN_NONE);

  /* zero engines (D3DKMT failed everywhere): memory decides. */
  RenderAdapterCandidate zero[] = {{1, 0, 0, 500, "a"}, {2, 0, 0, 4000, "b"}};
  d = render_adapter_decide(zero, 2, NULL, NULL);
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_RECOMMENDED && d.pick == 1);

  d = render_adapter_decide(NULL, 0, NULL, NULL);
  CHECK(d.reason == PLAYER_RENDER_ADAPTER_NONE && d.pick == -1);
}

static void test_parse_luid(void) {
  uint32_t low = 0;
  int32_t high = 0;
  const char *bad[] = {"0x00000000:0x00000000", "0:0xb0ad", "0x0:b0ad", "0x0:0x_b0ad",
                       "0x0:+0xb0ad", "0x0:-0x1", "0x0:0xb0ad:0x1", "0x100000000:0x1",
                       " 0x0 : 0x1", "0x:0x1", "", NULL};
  for (int i = 0; i < (int)(sizeof(bad) / sizeof(bad[0])); ++i)
    CHECK(!render_adapter_parse_luid(bad[i], &low, &high));
  CHECK(render_adapter_parse_luid("0x00000000:0x0000B0AD", &low, &high) &&
        low == 0xb0ad && high == 0);
  CHECK(render_adapter_parse_luid("0xffffffff:0x10", &low, &high) &&
        low == 0x10 && high == -1);
}

/* ---- init once with an injected source ---- */

static int fake_enumerate(RenderAdapterCandidate *out, int max) {
  int n = max < 2 ? max : 2;
  memcpy(out, two, (size_t)n * sizeof(*out));
  return n;
}
static int fake_index(uint32_t luid_low, int32_t luid_high) {
  (void)luid_high;
  return luid_low == 0xb0cb ? 1 : 0;
}

static PlayerLock g_lines_lock = PLAYER_LOCK_INIT;
static int g_chosen_lines, g_late_lines, g_unknown_lines, g_single_lines;

static void count_callback(void *ctx, int level, const char *fmt, va_list args) {
  (void)ctx;
  (void)level;
  char line[512];
  vsnprintf(line, sizeof(line), fmt, args);
  player_lock(&g_lines_lock);
  if (strstr(line, "[render-adapter] chosen=")) ++g_chosen_lines;
  if (strstr(line, "[render-adapter] too late")) ++g_late_lines;
  if (strstr(line, "[render-adapter] chosen=") && strstr(line, " in_time=? "))
    ++g_unknown_lines;
  if (strstr(line, "ignored on a single-GPU machine")) ++g_single_lines;
  player_unlock(&g_lines_lock);
}

static void unset_env(const char *name) {
#ifdef _WIN32
  _putenv_s(name, "");
  SetEnvironmentVariableA(name, NULL);
#else
  unsetenv(name);
#endif
}

TEST_THREAD_FN(init_thread) {
  (void)arg;
  render_adapter_init();
  TEST_THREAD_RETURN;
}

static void test_init_once(void) {
  unset_env(QT_ENV);
  unset_env("PLAYER_RENDER_ADAPTER");
  render_adapter_debug_reset();
  render_adapter_debug_set_source(fake_enumerate, fake_index);
  av_log_set_callback(count_callback);

  PlayerRenderAdapterStatus st;
  CHECK(player_render_adapter_status(&st) < 0); /* not initialised yet */

  TestThread threads[4];
  int started[4];
  for (int i = 0; i < 4; ++i) started[i] = test_thread_start(&threads[i], init_thread, NULL);
  for (int i = 0; i < 4; ++i)
    if (started[i]) CHECK(test_thread_join(threads[i], 5000));
  CHECK(render_adapter_init() == 0);

  CHECK(g_chosen_lines == 1);
  CHECK(player_render_adapter_status(&st) == 0);
  CHECK(st.reason == PLAYER_RENDER_ADAPTER_RECOMMENDED);
  CHECK(st.luid_low == 0xb0cb && st.luid_high == 0);
  /* Nobody told the core whether Qt already has its device (no plugin
   * check, e.g. player_create first or a host without the plugin): unknown,
   * still applied as a best effort. */
  CHECK(st.dxgi_index == 1 && st.in_time == -1 && st.applied == 1);
  CHECK(g_unknown_lines == 1);
  const char *value = getenv(QT_ENV);
  CHECK(value && strcmp(value, "1") == 0);
#ifdef _WIN32
  char os_value[16] = {0};
  CHECK(GetEnvironmentVariableA(QT_ENV, os_value, sizeof(os_value)) == 1 &&
        strcmp(os_value, "1") == 0);
#endif

  /* Preset: an existing QT_D3D_ADAPTER_INDEX is kept and reported. */
  render_adapter_debug_reset();
  g_chosen_lines = 0;
#ifdef _WIN32
  _putenv_s(QT_ENV, "0");
#else
  setenv(QT_ENV, "0", 1);
#endif
  CHECK(render_adapter_init() == 0);
  CHECK(player_render_adapter_status(&st) == 0);
  CHECK(st.reason == PLAYER_RENDER_ADAPTER_PRESET && st.applied == 0 && st.dxgi_index == 0);
  value = getenv(QT_ENV);
  CHECK(value && strcmp(value, "0") == 0);
  CHECK(g_chosen_lines == 1);

  /* Too late: Qt already made its device -> warn, leave the env alone. */
  unset_env(QT_ENV);
  render_adapter_debug_reset();
  render_adapter_set_in_time(0);
  CHECK(render_adapter_init() == 0);
  CHECK(player_render_adapter_status(&st) == 0);
  CHECK(st.reason == PLAYER_RENDER_ADAPTER_RECOMMENDED && st.in_time == 0 && st.applied == 0);
  CHECK(getenv(QT_ENV) == NULL);
  CHECK(g_late_lines == 1);

  /* The plugin checked: in_time=1 is reported as known. */
  unset_env(QT_ENV);
  render_adapter_debug_reset();
  render_adapter_set_in_time(1);
  g_unknown_lines = 0;
  CHECK(render_adapter_init() == 0);
  CHECK(player_render_adapter_status(&st) == 0);
  CHECK(st.in_time == 1 && st.applied == 1);
  CHECK(g_unknown_lines == 0);

  /* debug_reset forgets the plugin's answer again. */
  unset_env(QT_ENV);
  render_adapter_debug_reset();
  CHECK(render_adapter_init() == 0);
  CHECK(player_render_adapter_status(&st) == 0 && st.in_time == -1);

  av_log_set_callback(av_log_default_callback);
  render_adapter_debug_reset();
  render_adapter_debug_set_source(NULL, NULL);
  unset_env(QT_ENV);
}

static int one_enumerate(RenderAdapterCandidate *out, int max) {
  (void)max;
  out[0] = two[0];
  return 1;
}

static void test_single_gpu_override_logged(void) {
  unset_env(QT_ENV);
#ifdef _WIN32
  _putenv_s("PLAYER_RENDER_ADAPTER", "0x00000000:0x00009701");
#else
  setenv("PLAYER_RENDER_ADAPTER", "0x00000000:0x00009701", 1);
#endif
  render_adapter_debug_reset();
  render_adapter_debug_set_source(one_enumerate, fake_index);
  g_single_lines = 0;
  av_log_set_callback(count_callback);
  CHECK(render_adapter_init() == 0);
  av_log_set_callback(av_log_default_callback);
  PlayerRenderAdapterStatus st;
  CHECK(player_render_adapter_status(&st) == 0);
  CHECK(st.reason == PLAYER_RENDER_ADAPTER_SINGLE_GPU && st.applied == 0);
  CHECK(g_single_lines == 1);
  CHECK(getenv(QT_ENV) == NULL);
  unset_env("PLAYER_RENDER_ADAPTER");
  render_adapter_debug_reset();
  render_adapter_debug_set_source(NULL, NULL);
}

static int no_index(uint32_t luid_low, int32_t luid_high) {
  (void)luid_low;
  (void)luid_high;
  return -1;
}

static void test_index_error(void) {
  unset_env(QT_ENV);
  render_adapter_debug_reset();
  render_adapter_debug_set_source(fake_enumerate, no_index);
  CHECK(render_adapter_init() == 0);
  PlayerRenderAdapterStatus st;
  CHECK(player_render_adapter_status(&st) == 0);
  CHECK(st.reason == PLAYER_RENDER_ADAPTER_ERROR && st.applied == 0 && st.dxgi_index == -1);
  CHECK(getenv(QT_ENV) == NULL);
  render_adapter_debug_reset();
  render_adapter_debug_set_source(NULL, NULL);
}

int main(void) {
  test_decide();
  test_parse_luid();
  test_init_once();
  test_index_error();
  test_single_gpu_override_logged();
  printf("render adapter failures=%d\n", test_failures);
  TEST_MAIN_END();
}
