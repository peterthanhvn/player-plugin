
#include "player_private.h"
#include "cpu_sampler.h"
#include "gpu_device_pool.h"
#include "gpu_probe.h"
#include "player_log.h"
#include "player_sync.h"
#include "render_adapter.h"
#include "cpu_qos.h"
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <math.h>
#ifndef _WIN32
#include <pthread.h>
#endif
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

/* Library version */
#define PLAYER_VERSION "1.0.0"

/* Global state */
static int g_initialized = 0;
static PlayerLock g_runtime_lock = PLAYER_LOCK_INIT;
static int g_runtime_users, g_runtime_stopping, g_runtime_deinitializing;

/* ============================================================================
 * LIBRARY FUNCTIONS
 * ============================================================================
 */

const char *player_version(void) { return PLAYER_VERSION; }

const char *player_ffmpeg_version(void) { return av_version_info(); }

/* libxml2 is a PROCESS-GLOBAL dependency of FFmpeg's DASH/HLS demuxers. Its parser/dict
 * mutex must be created via xmlInitParser() ONCE, on a single thread, before any read_thread
 * parses a manifest; and it must NOT be torn down while streams are still open. FFmpeg's
 * dashdec calls xmlCleanupParser() on stream close, which DESTROYS that global mutex while
 * another camera is mid-parse -> RtlEnterCriticalSection on a freed section -> access
 * violation. Fix: (a) init libxml2 once here, (b) neutralize xmlCleanupParser so the global
 * state lives for the whole process (the OS reclaims it at exit). libxml2 is resolved
 * dynamically so the build needs no libxml2 headers / import lib. */
/* Resolve a libxml2 export from whatever libxml2 FFmpeg already loaded. */
static void *player_libxml2_sym(const char *name) {
#if defined(_WIN32)
  HMODULE h = GetModuleHandleA("libxml2-2.dll");
  if (!h)
    h = LoadLibraryA("libxml2-2.dll");
  return h ? (void *)GetProcAddress(h, name) : NULL;
#else
  /* libxml2 is already loaded as an FFmpeg dependency; dlopen by soname just bumps its
   * refcount and returns the loaded handle, so dlsym resolves the same symbols. */
  static const char *const candidates[] = {
#if defined(__APPLE__)
      "libxml2.2.dylib", "libxml2.dylib",
#else
      "libxml2.so.2", "libxml2.so",
#endif
      NULL};
  for (int i = 0; candidates[i]; i++) {
    /* RTLD_LOCAL (not GLOBAL): resolve the symbol without exporting libxml2 into the global
     * scope, so it can't interpose the separate FFmpeg/libxml2 that PyAV (import av) bundles. */
    void *h = dlopen(candidates[i], RTLD_NOW | RTLD_LOCAL);
    if (h) {
      void *sym = dlsym(h, name);
      if (sym)
        return sym;
    }
  }
  return NULL;
#endif
}

/* Overwrite a function's entry with a `ret` so it becomes a permanent no-op — used to
 * neutralize xmlCleanupParser. Handles W^X (VirtualProtect / mprotect) and the correct
 * `ret` encoding per CPU (x86/x86-64 vs AArch64), plus an i-cache flush on ARM. */
static void player_patch_ret(void *fn) {
  if (!fn)
    return;
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm64__)
  const unsigned char ret_code[] = {0xC0, 0x03, 0x5F, 0xD6}; /* AArch64: RET */
#else
  const unsigned char ret_code[] = {0xC3};                   /* x86/x86-64: RET */
#endif
  const size_t n = sizeof(ret_code);
#if defined(_WIN32)
  DWORD old = 0;
  if (VirtualProtect(fn, n, PAGE_EXECUTE_READWRITE, &old)) {
    memcpy(fn, ret_code, n);
    FlushInstructionCache(GetCurrentProcess(), fn, n);
    VirtualProtect(fn, n, old, &old);
  }
#else
  long ps = sysconf(_SC_PAGESIZE);
  uintptr_t addr = (uintptr_t)fn;
  uintptr_t page = addr & ~((uintptr_t)ps - 1);
  size_t len = (size_t)(addr - page) + n;
  if (mprotect((void *)page, len, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
    memcpy(fn, ret_code, n);
    __builtin___clear_cache((char *)fn, (char *)fn + n); /* no-op on x86, needed on ARM */
    mprotect((void *)page, len, PROT_READ | PROT_EXEC);
  }
#endif
}

static void player_init_libxml2(void) {
  av_log(NULL, AV_LOG_ERROR, "player_init_libxml2: initializing libxml2 parser\n");
  void (*xml_init)(void) = (void (*)(void))player_libxml2_sym("xmlInitParser");
  if (xml_init)
    xml_init();
  /* FFmpeg's dashdec calls xmlCleanupParser() on close, destroying the global mutex while
   * other cameras parse -> crash. Turn it into a no-op so libxml2 stays up for the whole
   * process (freed by the OS at exit). */
  player_patch_ret(player_libxml2_sym("xmlCleanupParser"));
  /* This function is protected by InitOnce/pthread_once, so native logging
   * initialization is safe even when many cameras create players together. */
  player_log_init(0);
  /* A host may still enumerate GPUs before this (player_gpu_adapter_count,
   * player_recommended_render_adapter); those PROBE lines reached stderr only.
   * Re-emit them first: when nothing was enumerated yet this prints nothing
   * and render_adapter_init's enumeration logs each adapter once. */
  gpu_probe_log_adapters();
  /* Qt's render GPU (QT_D3D_ADAPTER_INDEX). First caller wins: the QML
   * plugin's startup (QCoreApplication pre-routine, or
   * player_plugin_process_startup from prepare() / a queued call), which also
   * reports whether Qt already has a render device; or player_create / a
   * host without the plugin, where in_time stays unknown. */
  render_adapter_init();
  /* Open-time GPU allocator: capacity of every enumerated adapter, logged
   * once each ([gpu-alloc] adapter=N ...). */
  hw_decoder_alloc_init();
  /* A video wall keeps playing while another application has the focus:
   * Windows must not power-throttle it as background work (cpu_qos.h). */
  av_log(NULL, AV_LOG_INFO, "[cpu-qos] power throttling opt-out=%d\n", cpu_qos_process_opt_out());
}

int player_render_thread_qos(void) {
  const int pinned = cpu_qos_pin_current_thread();
  static volatile long logged;
#ifdef _WIN32
  if (!InterlockedExchange(&logged, 1))
#else
  if (!__sync_lock_test_and_set(&logged, 1))
#endif
    av_log(NULL, AV_LOG_INFO, "[cpu-qos] render thread on performance cores=%d\n", pinned);
  return pinned;
}

/* Process-lifetime XML/log setup; network/session state is separately protected
 * by g_runtime_lock for concurrent creation and teardown. */
#ifdef _WIN32
static INIT_ONCE g_xml_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK player_init_libxml2_once(PINIT_ONCE once, PVOID parameter,
                                               PVOID *context) {
  (void)once;
  (void)parameter;
  (void)context;
  player_init_libxml2();
  return TRUE;
}
#else
static pthread_once_t g_xml_once = PTHREAD_ONCE_INIT;
#endif

static int player_global_init_locked(void) {
  if (g_runtime_stopping) return AVERROR(EBUSY);
#ifdef _WIN32
  InitOnceExecuteOnce(&g_xml_once, player_init_libxml2_once, NULL, NULL);
#else
  pthread_once(&g_xml_once, player_init_libxml2);
#endif

  if (g_initialized)
    return 0;

  // av_log_set_level(AV_LOG_ERROR); /* default log level, can be overridden by player_set_log_level() */

  /* Initialize network */
  avformat_network_init();

  g_initialized = 1;
  return 0;
}

int player_global_init(void) {
  player_lock(&g_runtime_lock);
  int rc=player_global_init_locked();
  player_unlock(&g_runtime_lock);
  return rc;
}

void player_global_request_shutdown(void) {
  player_lock(&g_runtime_lock);
  g_runtime_stopping=1;
  player_unlock(&g_runtime_lock);
}

int player_global_try_deinit(void) {
  player_lock(&g_runtime_lock);
  if (g_runtime_users || g_runtime_deinitializing) {
    player_unlock(&g_runtime_lock);
    return AVERROR(EBUSY);
  }
  g_runtime_stopping=1;
  g_runtime_deinitializing=1;
  int initialized=g_initialized;
  player_unlock(&g_runtime_lock);
  /* No runtime lock across joins, driver calls or log callbacks. */
  av_log(NULL,AV_LOG_INFO,"[player-runtime] deinit begin\n");
  cpu_sampler_stop();
  /* No player is left: no ticket or decoder references the allocator, the
   * pooled devices or the probe's adapters. */
  hw_decoder_alloc_shutdown();
  gpu_device_pool_shutdown();
  gpu_probe_shutdown();
  if (initialized) avformat_network_deinit();
  av_log(NULL,AV_LOG_INFO,"[player-runtime] sampler and network stopped; draining log export\n");
  player_log_stop_export();
  int log_result=player_log_wait_for_stop(3000);
  player_lock(&g_runtime_lock);
  g_initialized=0;
  g_runtime_deinitializing=0;
  g_runtime_stopping=log_result<0; /* keep admission closed until logger drains */
  player_unlock(&g_runtime_lock);
  return log_result<0 ? AVERROR(ETIMEDOUT) : 0;
}

void player_global_deinit(void) {
  int result=player_global_try_deinit();
  if(result<0)
    av_log(NULL,AV_LOG_WARNING,
        "[player-runtime] deinit incomplete: active Player, teardown or log writer; error=%d\n",
        result);
}

/* ============================================================================
 * UTILITY FUNCTIONS
 * ============================================================================
 */

static const char *player_state_name(PlayerState state) {
  switch (state) {
  case PLAYER_STATE_IDLE: return "IDLE";
  case PLAYER_STATE_OPENING: return "OPENING";
  case PLAYER_STATE_SWITCHING: return "SWITCHING";
  case PLAYER_STATE_PLAYING: return "PLAYING";
  case PLAYER_STATE_PAUSED: return "PAUSED";
  case PLAYER_STATE_STOPPED: return "STOPPED";
  case PLAYER_STATE_NODATA: return "NODATA";
  case PLAYER_STATE_ERROR: return "ERROR";
  case PLAYER_STATE_EOF: return "EOF";
  default: return "UNKNOWN";
  }
}

void player_set_state(Player *player, PlayerState state) {
  if (!player)
    return;
  if (player->state != state) {
    PlayerState previous = player->state;
    PLAYER_DIAGNOSTIC_LOG(
        state == PLAYER_STATE_ERROR ? PLAYER_LOG_LEVEL_ERROR
                                    : PLAYER_LOG_LEVEL_INFO,
        "lifecycle", "player=%p state=%s->%s url=%s", (void *)player,
        player_state_name(previous), player_state_name(state),
        player->filename ? player->filename : "(none)");
    if ((player->state == PLAYER_STATE_EOF &&
         state == PLAYER_STATE_ERROR) ||
        (player->state == PLAYER_STATE_ERROR &&
         state == PLAYER_STATE_EOF)) {
      player->state = state;
    } else {
      player->state = state;
      if (player->state_callback) {
        player->state_callback(player->state_callback_data, state);
      }
    }
  } else {
    if (player->state == PLAYER_STATE_NODATA && player->state_callback) {
      player->state_callback(player->state_callback_data, state);
    }
  }
}

void player_report_error(Player *player, int error_code, const char *fmt,
                            ...) {
  char buf[1024];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);

  ffp_mutex_lock(player->state_mutex);
  player->last_error_code = error_code;
  av_strlcpy(player->last_error, buf, sizeof(player->last_error));
  ffp_mutex_unlock(player->state_mutex);

  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_ERROR, "lifecycle",
                        "player=%p error_code=%d message=%s url=%s",
                        (void *)player, error_code, buf,
                        player->filename ? player->filename : "(none)");
  av_log(NULL, AV_LOG_ERROR, "Player error: %s url=%s\n", buf,
         player->filename ? player->filename : "(none)");

  if (player->error_callback) {
    player->error_callback(player->error_callback_data, error_code, buf);
  }

  player_set_state(player, PLAYER_STATE_ERROR);
}

int cmp_audio_fmts(enum AVSampleFormat fmt1, int64_t channel_count1,
                   enum AVSampleFormat fmt2, int64_t channel_count2) {
  if (channel_count1 == 1 && channel_count2 == 1)
    return av_get_packed_sample_fmt(fmt1) != av_get_packed_sample_fmt(fmt2);
  else
    return channel_count1 != channel_count2 || fmt1 != fmt2;
}

int stream_has_enough_packets(AVStream *st, int stream_id, PacketQueue *queue) {
  return stream_id < 0 || queue->abort_request ||
         (st->disposition & AV_DISPOSITION_ATTACHED_PIC) ||
         queue->nb_packets > MIN_FRAMES &&
             (!queue->duration ||
              av_q2d(st->time_base) * queue->duration > 1.0);
}

int is_realtime(AVFormatContext *s) {
  av_log(NULL, AV_LOG_DEBUG, "is_realtime: %s\n", s->iformat->name);
  if (!strcmp(s->iformat->name, "rtp") || !strcmp(s->iformat->name, "rtsp") ||
      !strcmp(s->iformat->name, "sdp") || !strcmp(s->iformat->name, "flv"))
    return 1;

  if (s->pb && (!strncmp(s->url, "rtp:", 4) || !strncmp(s->url, "udp:", 4)))
    return 1;
  return 0;
}

/* ============================================================================
 * SYNC FUNCTIONS
 * ============================================================================
 */

int get_master_sync_type(Player *is) {
  if (is->av_sync_type == AV_SYNC_VIDEO_MASTER) {
    if (is->video_st)
      return AV_SYNC_VIDEO_MASTER;
    else
      return AV_SYNC_AUDIO_MASTER;
  } else if (is->av_sync_type == AV_SYNC_AUDIO_MASTER) {
    if (is->audio_st)
      return AV_SYNC_AUDIO_MASTER;
    else
      return AV_SYNC_EXTERNAL_CLOCK;
  } else {
    return AV_SYNC_EXTERNAL_CLOCK;
  }
}

double get_master_clock(Player *is) {
  double val;

  switch (get_master_sync_type(is)) {
  case AV_SYNC_VIDEO_MASTER:
    val = get_clock(&is->vidclk);
    break;
  case AV_SYNC_AUDIO_MASTER:
    val = get_clock(&is->audclk);
    break;
  default:
    val = get_clock(&is->extclk);
    break;
  }
  return val;
}

void check_external_clock_speed(Player *is) {
  if (is->video_stream >= 0 &&
          is->videoq.nb_packets <= EXTERNAL_CLOCK_MIN_FRAMES ||
      is->audio_stream >= 0 &&
          is->audioq.nb_packets <= EXTERNAL_CLOCK_MIN_FRAMES) {
    set_clock_speed(&is->extclk,
                    FFMAX(EXTERNAL_CLOCK_SPEED_MIN,
                          is->extclk.speed - EXTERNAL_CLOCK_SPEED_STEP));
  } else if ((is->video_stream < 0 ||
              is->videoq.nb_packets > EXTERNAL_CLOCK_MAX_FRAMES) &&
             (is->audio_stream < 0 ||
              is->audioq.nb_packets > EXTERNAL_CLOCK_MAX_FRAMES)) {
    set_clock_speed(&is->extclk,
                    FFMIN(EXTERNAL_CLOCK_SPEED_MAX,
                          is->extclk.speed + EXTERNAL_CLOCK_SPEED_STEP));
  } else {
    double speed = is->extclk.speed;
    if (speed != 1.0)
      set_clock_speed(&is->extclk, speed + EXTERNAL_CLOCK_SPEED_STEP *
                                               (1.0 - speed) /
                                               fabs(1.0 - speed));
  }
}

/* ============================================================================
 * OPTION ROUTING — mirrors ffplay's opt_default() from cmdutils.c
 * ============================================================================
 */

typedef enum { OPT_INT, OPT_BOOL, OPT_STR } PlayerOptType;

typedef struct {
  const char *name;
  PlayerOptType type;
  size_t offset; /* offsetof into PlayerConfig */
} PlayerOptDef;

#define _OPT_INT(n, f) {n, OPT_INT, offsetof(PlayerConfig, f)}
#define _OPT_BOOL(n, f) {n, OPT_BOOL, offsetof(PlayerConfig, f)}
#define _OPT_STR(n, f) {n, OPT_STR, offsetof(PlayerConfig, f)}

static const PlayerOptDef player_opt_table[] = {
    _OPT_BOOL("video_disable", video_disable),
    _OPT_BOOL("audio_disable", audio_disable),
    _OPT_INT("output_format", output_format),
    _OPT_INT("audio_volume", audio_volume),
    _OPT_INT("sync_mode", sync_mode),
    _OPT_INT("timeout_ms", timeout_ms),
    _OPT_INT("max_queue_size", max_queue_size),
    _OPT_INT("lowres", lowres),
    _OPT_BOOL("fast", fast),
    _OPT_INT("decoder_threads", decoder_threads),
    _OPT_STR("hwaccel", hwaccel),
    _OPT_INT("framedrop", framedrop),
    _OPT_STR("vfilters", vfilters),
    _OPT_STR("afilters", afilters),
    _OPT_BOOL("autorotate", autorotate),
    _OPT_INT("filter_nbthreads", filter_nbthreads),
    {NULL}};

#undef _OPT_INT
#undef _OPT_BOOL
#undef _OPT_STR

/* Auto-route an unknown key to format_opts or codec_opts via AVOption
 * introspection — same logic as opt_default() in ffplay's cmdutils.c */
static void route_avopt(const char *key, const char *val,
                        AVDictionary **fmt_opts, AVDictionary **cod_opts) {
  const AVClass *fc = avformat_get_class();
  const AVClass *cc = avcodec_get_class();

  int in_fmt =
      (av_opt_find((void *)&fc, key, NULL, 0,
                   AV_OPT_SEARCH_CHILDREN | AV_OPT_SEARCH_FAKE_OBJ) != NULL);
  int in_cod =
      (av_opt_find((void *)&cc, key, NULL, 0,
                   AV_OPT_SEARCH_CHILDREN | AV_OPT_SEARCH_FAKE_OBJ) != NULL);

  if (in_fmt)
    av_dict_set(fmt_opts, key, val, 0);
  if (in_cod)
    av_dict_set(cod_opts, key, val, 0);
  if (!in_fmt && !in_cod) {
    av_log(NULL, AV_LOG_WARNING,
           "player_set_opt: unknown option '%s', routing to format_opts\n",
           key);
    av_dict_set(fmt_opts, key, val, 0);
  }
}

int player_set_opt(Player *player, const char *key, const char *value) {
  if (!player || !key)
    return AVERROR(EINVAL);

  /* Search player option table */
  for (const PlayerOptDef *d = player_opt_table; d->name; d++) {
    if (strcmp(d->name, key) != 0)
      continue;

    void *ptr = (char *)&player->config + d->offset;
    if (d->type == OPT_STR) {
      char **sp = (char **)ptr;
      av_freep(sp);
      *sp = value ? av_strdup(value) : NULL;
    } else {
      int v = value ? (int)strtol(value, NULL, 10) : 0;
      *(int *)ptr = v;
      /* Propagate special fields immediately */
      if (d->offset == offsetof(PlayerConfig, sync_mode))
        player->av_sync_type = v;
      else if (d->offset == offsetof(PlayerConfig, audio_volume))
        player->audio_volume =
            av_clip(FFP_MIX_MAXVOLUME * v / 100, 0, FFP_MIX_MAXVOLUME);
    }
    return 0;
  }

  /* Not a player option — auto-route to format/codec dict */
  route_avopt(key, value, &player->pending_format_opts,
              &player->pending_codec_opts);
  return 0;
}

/* ============================================================================
 * PLAYER LIFECYCLE
 * ============================================================================
 */

static Player *player_create_internal(void) {

  Player *is = av_mallocz(sizeof(Player));
  if (!is)
    return NULL;

  if (frame_slot_init(&is->frame_slot) < 0) {
    av_free(is);
    return NULL;
  }
  if (output_scaler_init(&is->output_scaler) < 0) {
    frame_slot_destroy(&is->frame_slot);
    av_free(is);
    return NULL;
  }
  is->state_mutex = ffp_mutex_create();
  if (!is->state_mutex) {
    output_scaler_destroy(&is->output_scaler);
    frame_slot_destroy(&is->frame_slot);
    av_free(is);
    return NULL;
  }
  is->hw_decoder = hw_decoder_create();
  if (!is->hw_decoder) {
    ffp_mutex_destroy(is->state_mutex);
    output_scaler_destroy(&is->output_scaler);
    frame_slot_destroy(&is->frame_slot);
    av_free(is);
    return NULL;
  }

  /* Apply defaults */
  is->config.audio_volume = 100;
  is->config.sync_mode = PLAYER_SYNC_VIDEO_MASTER;
  is->config.timeout_ms = 10000;
  is->config.max_queue_size = MAX_QUEUE_SIZE;
  is->config.framedrop = -1;
  is->config.autorotate = 1;
  is->config.decoder_threads = 0;
  is->config.decode_mode = PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  is->config.max_render_fps = 30;

  /* Source defaults */
  is->url_source = URL_SOURCE_AUTO;

  /* Initialize indices */
  is->video_stream = -1;
  is->audio_stream = -1;
  is->subtitle_stream = -1;
  is->last_video_stream = -1;
  is->last_audio_stream = -1;
  is->last_subtitle_stream = -1;

  /* Initialize state */
  is->state = PLAYER_STATE_IDLE;
  is->av_sync_type = is->config.sync_mode;
  is->audio_volume = FFP_MIX_MAXVOLUME * is->config.audio_volume / 100;
  is->playback_speed = 1.0;

  is->vfilter_mutex = ffp_mutex_create();
  if (!is->vfilter_mutex) {
    hw_decoder_destroy(is->hw_decoder);
    ffp_mutex_destroy(is->state_mutex);
    output_scaler_destroy(&is->output_scaler);
    frame_slot_destroy(&is->frame_slot);
    av_free(is);
    return NULL;
  }

  /* Recording state (remux) */
  is->rec_mutex = ffp_mutex_create();
  if (!is->rec_mutex) {
    ffp_mutex_destroy(is->vfilter_mutex);
    output_scaler_destroy(&is->output_scaler);
    frame_slot_destroy(&is->frame_slot);
    hw_decoder_destroy(is->hw_decoder);
    ffp_mutex_destroy(is->state_mutex);
    av_free(is);
    return NULL;
  }
  is->rec_video_in_idx = -1;
  is->rec_audio_in_idx = -1;
  is->rec_video_out_idx = -1;
  is->rec_audio_out_idx = -1;
  is->rec_start_time_us = AV_NOPTS_VALUE;

  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                        "player=%p created timeout_ms=%d url=(none)",
                        (void *)is, is->config.timeout_ms);

  cpu_sampler_start();
  return is;
}

Player *player_create(void) {
  player_lock(&g_runtime_lock);
  int rc=player_global_init_locked();
  if(rc<0) {
    player_unlock(&g_runtime_lock);
    return NULL;
  }
  ++g_runtime_users; /* includes creation in flight and destruction in flight */
  player_unlock(&g_runtime_lock);
  Player *p=player_create_internal();
  if(!p) {
    player_lock(&g_runtime_lock);
    --g_runtime_users;
    player_unlock(&g_runtime_lock);
  }
  return p;
}

void player_destroy(Player *player) {
  if (!player)
    return;

  char *destroy_url = av_strdup(player->filename ? player->filename : "(none)");

  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                        "player=%p destroy begin state=%s url=%s",
                        (void *)player, player_state_name(player->state),
                        player->filename ? player->filename : "(none)");

  /* Stop playback first */
  player_stop(player);
  player_set_state(player, PLAYER_STATE_STOPPED);
  /* Finalize any active recording (read_thread is stopped, so this is safe) */
  player_stop_recording(player);

  /* Free pending AVDictionary opts */
  av_dict_free(&player->pending_format_opts);
  av_dict_free(&player->pending_codec_opts);

  /* Free owned config strings */
  av_freep(&player->config.hwaccel);
  av_freep(&player->config.vfilters);
  av_freep(&player->config.afilters);

  if (player->vfilter_mutex) {
    ffp_mutex_destroy(player->vfilter_mutex);
    player->vfilter_mutex = NULL;
  }

  if (player->rec_mutex) {
    ffp_mutex_destroy(player->rec_mutex);
    player->rec_mutex = NULL;
  }

  frame_slot_destroy(&player->frame_slot);
  output_scaler_destroy(&player->output_scaler);
  hw_decoder_destroy(player->hw_decoder);
  if (player->state_mutex)
    ffp_mutex_destroy(player->state_mutex);

  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                        "player=%p destroy complete url=%s", (void *)player,
                        destroy_url ? destroy_url : "(none)");
  av_free(destroy_url);
  av_free(player->filename);
  av_free(player);
  av_log(NULL, AV_LOG_DEBUG, "Player destroyed\n");
  player_lock(&g_runtime_lock);
  --g_runtime_users;
  player_unlock(&g_runtime_lock);
}

int player_acquire_frame(Player *player, uint64_t last_seq,
                         PlayerFrame **out) {
  if (!out)
    return 0;
  *out = NULL;
  return player ? frame_slot_acquire(&player->frame_slot, last_seq, out) : 0;
}

uint64_t player_latest_seq(Player *player) {
  return player ? frame_slot_seq(&player->frame_slot) : 0;
}

void player_set_log_level(int level) {
#if PLAYER_ENABLE_DIAGNOSTIC_LOG
  av_log_set_level(level);
#else
  (void)level;
  av_log_set_level(AV_LOG_QUIET);
#endif
}
