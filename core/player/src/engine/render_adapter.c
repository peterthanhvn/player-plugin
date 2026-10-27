/* Qt's render adapter, selected once per process during player_global_init.
 * See render_adapter.h for the policy; this file also owns the env apply. */
#include "render_adapter.h"
#include "gpu_counters.h"
#include "gpu_probe.h"
#include "load_control_config.h"
#include "player_sync.h"

#include <libavutil/log.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QT_ENV "QT_D3D_ADAPTER_INDEX"
#define OVERRIDE_ENV "PLAYER_RENDER_ADAPTER"

/* ---- pure policy ---- */

static int parse_hex_part(const char **p, const char *end, uint32_t *out) {
  const char *s = *p;
  if (end - s < 3 || s[0] != '0' || (s[1] != 'x' && s[1] != 'X'))
    return 0;
  s += 2;
  uint32_t v = 0;
  int digits = 0;
  while (s < end && isxdigit((unsigned char)*s)) {
    if (++digits > 8)
      return 0;
    int c = tolower((unsigned char)*s);
    v = (v << 4) | (uint32_t)(c <= '9' ? c - '0' : c - 'a' + 10);
    ++s;
  }
  if (!digits)
    return 0;
  *out = v;
  *p = s;
  return 1;
}

int render_adapter_parse_luid(const char *text, uint32_t *luid_low, int32_t *luid_high) {
  if (!text)
    return 0;
  const char *end = text + strlen(text);
  const char *colon = strchr(text, ':');
  if (!colon)
    return 0;
  uint32_t high = 0, low = 0;
  const char *p = text;
  if (!parse_hex_part(&p, colon, &high) || p != colon)
    return 0;
  p = colon + 1;
  if (!parse_hex_part(&p, end, &low) || p != end)
    return 0;
  if (!high && !low)
    return 0; /* never a real adapter */
  *luid_low = low;
  *luid_high = (int32_t)high;
  return 1;
}

/* Trims ASCII blanks into buf; returns buf (empty when text is NULL). */
static const char *trimmed(const char *text, char *buf, size_t size) {
  buf[0] = '\0';
  if (!text)
    return buf;
  while (*text && isspace((unsigned char)*text))
    ++text;
  size_t n = strlen(text);
  while (n && isspace((unsigned char)text[n - 1]))
    --n;
  if (n >= size)
    n = size - 1;
  memcpy(buf, text, n);
  buf[n] = '\0';
  return buf;
}

static int is_off(const char *s) {
  return tolower((unsigned char)s[0]) == 'o' && tolower((unsigned char)s[1]) == 'f' &&
         tolower((unsigned char)s[2]) == 'f' && s[3] == '\0';
}

RenderAdapterDecision render_adapter_decide(const RenderAdapterCandidate *c, int n,
                                            const char *qt_env, const char *override) {
  RenderAdapterDecision d = {-1, PLAYER_RENDER_ADAPTER_NONE, RENDER_ADAPTER_WARN_NONE};
  char buf[64];
  const char *ov = trimmed(override, buf, sizeof(buf));
  if (qt_env) {
    d.reason = PLAYER_RENDER_ADAPTER_PRESET;
    return d;
  }
  if (is_off(ov)) {
    d.reason = PLAYER_RENDER_ADAPTER_OFF;
    return d;
  }
  if (!c || n <= 0)
    return d;
  if (n == 1) {
    d.reason = PLAYER_RENDER_ADAPTER_SINGLE_GPU;
    if (ov[0])
      d.warning = RENDER_ADAPTER_WARN_SINGLE_GPU_OVERRIDE;
    return d;
  }
  if (ov[0]) {
    uint32_t low;
    int32_t high;
    if (!render_adapter_parse_luid(ov, &low, &high)) {
      d.warning = RENDER_ADAPTER_WARN_GARBAGE;
    } else {
      for (int i = 0; i < n; ++i)
        if (c[i].luid_low == low && c[i].luid_high == high) {
          d.pick = i;
          d.reason = PLAYER_RENDER_ADAPTER_OVERRIDE;
          return d;
        }
      d.warning = RENDER_ADAPTER_WARN_STALE; /* LUIDs are per boot */
    }
  }
  GpuRenderCandidate rc[LOAD_GPU_MAX_ADAPTERS];
  int m = n < LOAD_GPU_MAX_ADAPTERS ? n : LOAD_GPU_MAX_ADAPTERS;
  for (int i = 0; i < m; ++i) {
    rc[i].decode_engines = c[i].decode_engines;
    rc[i].available_mib = c[i].available_mib;
  }
  d.pick = gpu_pick_render_adapter(rc, m);
  d.reason = d.pick >= 0 ? PLAYER_RENDER_ADAPTER_RECOMMENDED : PLAYER_RENDER_ADAPTER_NONE;
  return d;
}

/* ---- probe source ---- */

/* Live hardware adapters; decode engines from D3DKMT at enumeration, memory
 * from one DXGI read: no periodic sampling. */
static int probe_enumerate(RenderAdapterCandidate *out, int max) {
  int n = 0;
  int count = gpu_probe_enumerate();
  for (int i = 0; i < count && n < max; ++i) {
    GpuAdapterInfo info;
    if (!gpu_probe_adapter_info(i, &info))
      continue;
    out[n].luid_low = info.luid_low;
    out[n].luid_high = info.luid_high;
    out[n].decode_engines = info.decode_engines;
    gpu_probe_available_mib(i, &out[n].available_mib);
    snprintf(out[n].name, sizeof(out[n].name), "%s", info.name);
    ++n;
  }
  return n;
}

static RenderAdapterEnumerateFn g_enumerate = probe_enumerate;
static RenderAdapterIndexFn g_dxgi_index = gpu_probe_dxgi_index;

void render_adapter_debug_set_source(RenderAdapterEnumerateFn enumerate,
                                     RenderAdapterIndexFn dxgi_index) {
  g_enumerate = enumerate ? enumerate : probe_enumerate;
  g_dxgi_index = dxgi_index ? dxgi_index : gpu_probe_dxgi_index;
}

/* ---- once-per-process apply ---- */

static PlayerLock g_lock = PLAYER_LOCK_INIT;
static int g_initialized;
static PlayerRenderAdapterStatus g_status;
/* -1 unknown (nobody checked: init reached through player_create before the
 * plugin's run, or a host without the plugin), 0 the plugin found no render
 * device yet, 1 Qt already has one. */
static volatile long g_late = -1;

void render_adapter_set_in_time(int in_time) {
  player_atomic_exchange(&g_late, in_time ? 0 : 1);
}

void render_adapter_debug_reset(void) {
  player_lock(&g_lock);
  g_initialized = 0;
  memset(&g_status, 0, sizeof(g_status));
  player_unlock(&g_lock);
  player_atomic_exchange(&g_late, -1);
}

static const char *reason_name(int reason) {
  switch (reason) {
  case PLAYER_RENDER_ADAPTER_PRESET: return "preset";
  case PLAYER_RENDER_ADAPTER_OFF: return "off";
  case PLAYER_RENDER_ADAPTER_OVERRIDE: return "override";
  case PLAYER_RENDER_ADAPTER_RECOMMENDED: return "recommended";
  case PLAYER_RENDER_ADAPTER_SINGLE_GPU: return "single-gpu";
  case PLAYER_RENDER_ADAPTER_ERROR: return "error";
  default: return "none";
  }
}

/* Qt reads the variable through the CRT (qEnvironmentVariableIsSet/IntValue
 * -> ::getenv, qEnvironmentVariable -> _wgetenv_s). player.dll and Qt6Core
 * share the universal CRT (/MD, ucrtbase.dll), so one _putenv_s reaches Qt;
 * the OS block is set too for code that calls GetEnvironmentVariable and for
 * child processes. */
static int set_env(const char *name, const char *value) {
#ifdef _WIN32
  int ok = _putenv_s(name, value) == 0;
  ok &= SetEnvironmentVariableA(name, value) != 0;
  return ok;
#else
  return setenv(name, value, 1) == 0;
#endif
}

static void apply_locked(void) {
  RenderAdapterCandidate c[LOAD_GPU_MAX_ADAPTERS];
  memset(c, 0, sizeof(c));
  const char *qt_env = getenv(QT_ENV);
  const char *override = getenv(OVERRIDE_ENV);
  int n = g_enumerate(c, LOAD_GPU_MAX_ADAPTERS);
  if (n < 0)
    n = 0;
  RenderAdapterDecision d = render_adapter_decide(c, n, qt_env, override);
  long late = player_atomic_load(&g_late);
  int in_time = late < 0 ? -1 : !late; /* -1: unknown, still applied (best effort) */

  memset(&g_status, 0, sizeof(g_status));
  g_status.dxgi_index = -1;
  g_status.reason = d.reason;
  g_status.in_time = in_time;

  if (d.warning == RENDER_ADAPTER_WARN_GARBAGE)
    av_log(NULL, AV_LOG_WARNING,
           "[render-adapter] %s=\"%s\" is not 'off' or '0x<high>:0x<low>'; using the recommended adapter\n",
           OVERRIDE_ENV, override);
  else if (d.warning == RENDER_ADAPTER_WARN_SINGLE_GPU_OVERRIDE)
    av_log(NULL, AV_LOG_WARNING,
           "[render-adapter] %s=%s ignored on a single-GPU machine\n", OVERRIDE_ENV, override);
  else if (d.warning == RENDER_ADAPTER_WARN_STALE)
    av_log(NULL, AV_LOG_WARNING,
           "[render-adapter] %s=%s is not present this boot; using the recommended adapter\n",
           OVERRIDE_ENV, override);

  const char *desc = "none";
  if (d.reason == PLAYER_RENDER_ADAPTER_PRESET) {
    char *endp = NULL;
    long v = strtol(qt_env, &endp, 10);
    g_status.dxgi_index = (endp != qt_env && v >= 0 && v < 0x10000) ? (int)v : -1;
    desc = "preset";
  } else if (d.pick >= 0) {
    g_status.luid_low = c[d.pick].luid_low;
    g_status.luid_high = c[d.pick].luid_high;
    desc = c[d.pick].name;
    int index = g_dxgi_index ? g_dxgi_index(c[d.pick].luid_low, c[d.pick].luid_high) : -1;
    if (index < 0) {
      g_status.reason = PLAYER_RENDER_ADAPTER_ERROR;
      av_log(NULL, AV_LOG_WARNING,
             "[render-adapter] luid=0x%08x:%08x has no DXGI index; Qt keeps its default\n",
             (unsigned)c[d.pick].luid_high, c[d.pick].luid_low);
    } else {
      g_status.dxgi_index = index;
      if (in_time == 0) {
        av_log(NULL, AV_LOG_WARNING,
               "[render-adapter] too late: Qt render device already created; "
               "QT_D3D_ADAPTER_INDEX left unchanged\n");
      } else {
        char value[16];
        snprintf(value, sizeof(value), "%d", index);
        if (set_env(QT_ENV, value))
          g_status.applied = 1;
        else
          av_log(NULL, AV_LOG_WARNING, "[render-adapter] cannot set %s\n", QT_ENV);
      }
    }
  }
  /* in_time=? : nobody checked for an existing Qt render device, so
   * applied=1 is a best effort, not a guarantee that Qt uses the adapter. */
  av_log(NULL, AV_LOG_INFO,
         "[render-adapter] chosen=%s luid=0x%08x:%08x index=%d reason=%s in_time=%s applied=%d\n",
         desc, (unsigned)g_status.luid_high, g_status.luid_low, g_status.dxgi_index,
         reason_name(g_status.reason), in_time < 0 ? "?" : (in_time ? "1" : "0"),
         g_status.applied);
}

int render_adapter_init(void) {
  player_lock(&g_lock);
  if (!g_initialized) {
    apply_locked();
    g_initialized = 1;
  }
  player_unlock(&g_lock);
  return 0;
}

int player_render_adapter_status(PlayerRenderAdapterStatus *out) {
  int rc = -1;
  player_lock_shared(&g_lock);
  if (g_initialized) {
    if (out)
      *out = g_status;
    rc = 0;
  }
  player_unlock_shared(&g_lock);
  return rc;
}

void player_render_adapter_set_in_time(int in_time) {
  render_adapter_set_in_time(in_time);
}
