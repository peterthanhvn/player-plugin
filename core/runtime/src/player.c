
#include "player_internal.h"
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
}

/* pthread_once: runs player_init_libxml2 exactly once even if many players are created
 * concurrently from the thread pool (player_global_init's g_initialized guard is not
 * thread-safe on its own). */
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

int player_global_init(void) {
#ifdef _WIN32
  InitOnceExecuteOnce(&g_xml_once, player_init_libxml2_once, NULL, NULL);
#else
  pthread_once(&g_xml_once, player_init_libxml2);
#endif

  if (g_initialized)
    return 0;

  av_log_set_level(AV_LOG_ERROR); /* default log level, can be overridden by player_set_log_level() */

  /* Initialize network */
  avformat_network_init();

  g_initialized = 1;
  return 0;
}

void player_global_deinit(void) {
  if (!g_initialized)
    return;

  avformat_network_deinit();
  g_initialized = 0;
}

/* ============================================================================
 * UTILITY FUNCTIONS
 * ============================================================================
 */

void player_set_state(Player *player, PlayerState state) {
  if (player->state != state) {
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
  }else{
    if (player->state == PLAYER_STATE_NODATA){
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

  ffp_mutex_lock(player->hw_mutex);
  player->last_error_code = error_code;
  av_strlcpy(player->last_error, buf, sizeof(player->last_error));
  ffp_mutex_unlock(player->hw_mutex);

  av_log(NULL, AV_LOG_ERROR, "Player error: %s\n", buf);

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
  av_log(NULL, AV_LOG_INFO, "is_realtime: %s\n", s->iformat->name);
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

Player *player_create(void) {
  if (!g_initialized) {
    if (player_global_init() < 0)
      return NULL;
  }

  Player *is = av_mallocz(sizeof(Player));
  if (!is)
    return NULL;

  if (frame_slot_init(&is->frame_slot) < 0) {
    av_free(is);
    return NULL;
  }
  is->hw_mutex = ffp_mutex_create();
  if (!is->hw_mutex) {
    frame_slot_destroy(&is->frame_slot);
    av_free(is);
    return NULL;
  }
  is->hw_pixel_format = AV_PIX_FMT_NONE;
  is->configured_decode_backend = PLAYER_DECODE_SOFTWARE;
  is->active_decode_backend = PLAYER_DECODE_SOFTWARE;

  /* Apply defaults */
  is->config.audio_volume = 100;
  is->config.sync_mode = PLAYER_SYNC_VIDEO_MASTER;
  is->config.timeout_ms = 10000;
  is->config.max_queue_size = MAX_QUEUE_SIZE;
  is->config.framedrop = -1;
  is->config.autorotate = 1;
  is->config.decoder_threads = 0;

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
    ffp_mutex_destroy(is->hw_mutex);
    frame_slot_destroy(&is->frame_slot);
    av_free(is);
    return NULL;
  }

  /* Recording state (remux) */
  is->rec_mutex = ffp_mutex_create();
  if (!is->rec_mutex) {
    ffp_mutex_destroy(is->vfilter_mutex);
    frame_slot_destroy(&is->frame_slot);
    ffp_mutex_destroy(is->hw_mutex);
    av_free(is);
    return NULL;
  }
  is->rec_video_in_idx = -1;
  is->rec_audio_in_idx = -1;
  is->rec_video_out_idx = -1;
  is->rec_audio_out_idx = -1;
  is->rec_start_time_us = AV_NOPTS_VALUE;

  return is;
}

void player_destroy(Player *player) {
  if (!player)
    return;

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
  av_frame_free(&player->hw_transfer_frame);
  if (player->hw_mutex)
    ffp_mutex_destroy(player->hw_mutex);

  av_free(player->filename);
  av_free(player);
  av_log(NULL, AV_LOG_INFO, "Player destroyed\n");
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

void player_set_hardware_decode(Player *player, int enabled) {
  if (!player)
    return;
  av_freep(&player->config.hwaccel);
  if (enabled)
    player->config.hwaccel = av_strdup("d3d11va");
}

void player_set_d3d11_device(Player *player, void *device) {
  if (player)
    player->external_d3d11_device = device;
}

void player_set_performance_log(Player *player, int enabled) {
  if (player)
    player->performance_log = enabled != 0;
}

PlayerDecodeBackend player_get_decode_backend(Player *player) {
  if (!player)
    return PLAYER_DECODE_SOFTWARE;
  ffp_mutex_lock(player->hw_mutex);
  PlayerDecodeBackend backend = player->active_decode_backend;
  ffp_mutex_unlock(player->hw_mutex);
  return backend;
}

int player_is_hardware_decode_active(Player *player) {
  return player_get_decode_backend(player) != PLAYER_DECODE_SOFTWARE;
}

const char *player_decode_backend_name(PlayerDecodeBackend backend) {
  switch (backend) {
  case PLAYER_DECODE_D3D11VA_QT: return "d3d11va-qt";
  case PLAYER_DECODE_D3D11VA_SHARED: return "d3d11va-shared";
  default: return "software";
  }
}

size_t player_get_fallback_reason(Player *player, char *buffer,
                                  size_t buffer_size) {
  if (!buffer || buffer_size == 0)
    return 0;
  buffer[0] = '\0';
  if (!player)
    return 0;
  ffp_mutex_lock(player->hw_mutex);
  size_t length = strlen(player->hw_fallback_reason);
  if (length >= buffer_size)
    length = buffer_size - 1;
  memcpy(buffer, player->hw_fallback_reason, length);
  buffer[length] = '\0';
  ffp_mutex_unlock(player->hw_mutex);
  return length;
}

void player_set_log_level(int level) { av_log_set_level(level); }

/* ============================================================================
 * STATE QUERY
 * ============================================================================
 */

PlayerState player_get_state(Player *player) {
  return player ? player->state : PLAYER_STATE_IDLE;
}

size_t player_get_error(Player *player, char *buffer, size_t buffer_size) {
  if (!buffer || buffer_size == 0)
    return 0;
  buffer[0] = '\0';
  if (!player)
    return 0;
  ffp_mutex_lock(player->hw_mutex);
  size_t length = strlen(player->last_error);
  if (length >= buffer_size)
    length = buffer_size - 1;
  memcpy(buffer, player->last_error, length);
  buffer[length] = '\0';
  ffp_mutex_unlock(player->hw_mutex);
  return length;
}

int player_is_playing(Player *player) {
  return player && player->state == PLAYER_STATE_PLAYING && !player->paused;
}

int player_is_paused(Player *player) { return player && player->paused; }

double player_get_current_time(Player *player) {
  if (!player)
    return 0.0;
  return get_master_clock(player);
}

double player_get_duration(Player *player) {
  if (!player || !player->ic)
    return -1.0;
  if (player->ic->duration != AV_NOPTS_VALUE)
    return (double)player->ic->duration / AV_TIME_BASE;
  return -1.0;
}

int player_is_seekable(Player *player) {
  if (!player || !player->ic)
    return 0;
  return !player->realtime && player->ic->pb && player->ic->pb->seekable;
}

int player_is_realtime(Player *player) {
  return player ? player->realtime : 0;
}

/* ============================================================================
 * STREAM INFO
 * ============================================================================
 */

int player_get_video_width(Player *player) {
  if (!player || !player->video_st)
    return 0;
  return player->video_st->codecpar->width;
}

int player_get_video_height(Player *player) {
  if (!player || !player->video_st)
    return 0;
  return player->video_st->codecpar->height;
}

double player_get_video_fps(Player *player) {
  if (!player || !player->video_st)
    return 0.0;
  AVRational fr = av_guess_frame_rate(player->ic, player->video_st, NULL);
  return av_q2d(fr);
}

int player_get_width(Player *player) { return player_get_video_width(player); }
int player_get_height(Player *player) { return player_get_video_height(player); }
double player_get_fps(Player *player) { return player_get_video_fps(player); }

int player_get_audio_sample_rate(Player *player) {
  if (!player || !player->audio_st)
    return 0;
  return player->audio_st->codecpar->sample_rate;
}

int player_get_audio_channels(Player *player) {
  if (!player || !player->audio_st)
    return 0;
  return player->audio_st->codecpar->ch_layout.nb_channels;
}

const char *player_get_video_codec(Player *player) {
  if (!player || !player->video_st)
    return NULL;
  const AVCodec *codec =
      avcodec_find_decoder(player->video_st->codecpar->codec_id);
  return codec ? codec->name : "unknown";
}

const char *player_get_audio_codec(Player *player) {
  if (!player || !player->audio_st)
    return NULL;
  const AVCodec *codec =
      avcodec_find_decoder(player->audio_st->codecpar->codec_id);
  return codec ? codec->name : "unknown";
}

void player_set_audio_render_latency_us(Player *player,
                                           int64_t latency_us) {
  if (!player)
    return;
  player->audio_render_latency_us = latency_us;
}

int player_get_audio_spec(Player *player, int *freq, int *channels,
                             int *sample_fmt, int *bytes_per_sec) {
  if (!player || !player->audio_st) {
    if (freq) *freq = 0;
    if (channels) *channels = 0;
    if (sample_fmt) *sample_fmt = 0;
    if (bytes_per_sec) *bytes_per_sec = 0;
    return -1;
  }
  if (freq) *freq = player->audio_tgt.freq;
  if (channels) *channels = player->audio_tgt.ch_layout.nb_channels;
  if (sample_fmt) *sample_fmt = (int)player->audio_tgt.fmt;
  if (bytes_per_sec) *bytes_per_sec = player->audio_tgt.bytes_per_sec;
  return 0;
}

double player_get_audio_clock(Player *player) {
  if (!player || !player->audclk.queue_serial)
    return NAN;
  return get_clock(&player->audclk);
}

double player_get_video_clock(Player *player) {
  if (!player || !player->vidclk.queue_serial)
    return NAN;
  return get_clock(&player->vidclk);
}

/* ============================================================================
 * CALLBACKS
 * ============================================================================
 */

void player_set_video_callback(Player *player,
                                  PlayerVideoCallback callback,
                                  void *user_data) {
  if (!player)
    return;
  player->video_callback = callback;
  player->video_callback_data = user_data;
}

void player_set_audio_callback(Player *player,
                                  PlayerAudioCallback callback,
                                  void *user_data) {
  if (!player)
    return;
  player->audio_callback = callback;
  player->audio_callback_data = user_data;
}

void player_set_state_callback(Player *player,
                                  PlayerStateCallback callback,
                                  void *user_data) {
  if (!player)
    return;
  player->state_callback = callback;
  player->state_callback_data = user_data;
}

void player_set_error_callback(Player *player,
                                  PlayerErrorCallback callback,
                                  void *user_data) {
  if (!player)
    return;
  player->error_callback = callback;
  player->error_callback_data = user_data;
}

void player_set_position_callback(Player *player,
                                     PlayerPositionCallback callback,
                                     void *user_data, int interval_ms) {
  if (!player)
    return;
  player->position_callback = callback;
  player->position_callback_data = user_data;
  player->position_interval_ms = interval_ms > 0 ? interval_ms : 500;
}

/* ============================================================================
 * VOLUME CONTROL
 * ============================================================================
 */

void player_set_volume(Player *player, int volume) {
  if (!player)
    return;
  player->audio_volume =
      av_clip(FFP_MIX_MAXVOLUME * volume / 100, 0, FFP_MIX_MAXVOLUME);
}

int player_get_volume(Player *player) {
  if (!player)
    return 0;
  return player->audio_volume * 100 / FFP_MIX_MAXVOLUME;
}

void player_set_muted(Player *player, int muted) {
  if (!player)
    return;
  player->muted = muted;
}

int player_is_muted(Player *player) { return player ? player->muted : 0; }

void player_set_speed(Player *player, double speed) {
  if (!player)
    return;
  /* Clamp speed to reasonable range */
  speed = av_clipd(speed, 0.25, 4.0);
  player->playback_speed = speed;

  /* Apply speed to all clocks to ensure consistent interpolation and sync */
  set_clock_speed(&player->extclk, speed);
  set_clock_speed(&player->vidclk, speed);
  set_clock_speed(&player->audclk, speed);
}

double player_get_speed(Player *player) {
  if (!player)
    return 1.0;
  return player->playback_speed;
}

/* ============================================================================
 * FILTER CONTROL
 * ============================================================================
 */

void player_set_video_filter(Player *player, const char *vfilters) {
  if (!player)
    return;
  ffp_mutex_lock(player->vfilter_mutex);
  av_freep(&player->config.vfilters);
  player->config.vfilters = vfilters ? av_strdup(vfilters) : NULL;
  player->vfilter_idx++;
  ffp_mutex_unlock(player->vfilter_mutex);
}

PLAYER_API char *player_get_video_filter(Player *player) {
  if (!player)
    return NULL;
  ffp_mutex_lock(player->vfilter_mutex);
  char *copy = player->config.vfilters ? av_strdup(player->config.vfilters) : NULL;
  ffp_mutex_unlock(player->vfilter_mutex);
  return copy;
}

/* ============================================================================
 * FRAME PROCESSING
 * ============================================================================
 */

double player_process(Player *player) {
  double remaining_time = 0.01; /* 10ms default */

  if (!player)
    return remaining_time;

  /* Allow processing in both PLAYING and PAUSED states.
   * When PAUSED, video_refresh still renders the last frame (freeze frame)
   * which is needed for seek-while-paused to display the new position. */
  if (player->state != PLAYER_STATE_PLAYING &&
      player->state != PLAYER_STATE_PAUSED)
    return remaining_time;

  if (player->video_st) {
    video_refresh(player, &remaining_time);
  }

  /* Position is now delivered inline with each video frame (PlayerFrameRef.
   * position / total_duration in deliver_video_frame), so the periodic
   * position_callback is no longer fired here. */

  stats_tick(player);

  return remaining_time;
}

/* Zero-copy frame access: returns pointer to internal frame data.
 * The data is valid until the next player_process() call.
 * Returns 1 if a frame is available, 0 if not. */
int player_get_frame(Player *player, PlayerFrameRef *frame_ref) {
  if (!player || !frame_ref) {
    if (frame_ref)
      frame_ref->valid = 0;
    return 0;
  }

  memset(frame_ref, 0, sizeof(PlayerFrameRef));

  if (!player->video_st || !player->pictq.rindex_shown) {
    frame_ref->valid = 0;
    return 0;
  }

  /* Peek the last shown frame — this is the current display frame.
   * Its data pointers point directly into the AVFrame buffer inside
   * the frame queue. No copy is performed. */
  Frame *vp = frame_queue_peek_last(&player->pictq);
  if (!vp || !vp->frame || !vp->frame->data[0]) {
    frame_ref->valid = 0;
    return 0;
  }

  /* Fill frame ref with zero-copy pointers */
  frame_ref->data[0] = vp->frame->data[0];
  frame_ref->data[1] = vp->frame->data[1];
  frame_ref->data[2] = vp->frame->data[2];
  frame_ref->data[3] = vp->frame->data[3];
  frame_ref->linesize[0] = vp->frame->linesize[0];
  frame_ref->linesize[1] = vp->frame->linesize[1];
  frame_ref->linesize[2] = vp->frame->linesize[2];
  frame_ref->linesize[3] = vp->frame->linesize[3];
  frame_ref->width = vp->width;
  frame_ref->height = vp->height;
  frame_ref->format = vp->format;
  frame_ref->pts = vp->pts;
  frame_ref->duration = vp->duration;
  frame_ref->valid = 1;

  return 1;
}

/* Release frame reference. Currently a no-op since frames are managed
 * by the internal frame queue. Provided for API symmetry and future use. */
void player_frame_ref_release(Player *player, PlayerFrameRef *frame_ref) {
  (void)player;
  if (frame_ref) {
    memset(frame_ref, 0, sizeof(PlayerFrameRef));
  }
}

/* ============================================================================
 * STATISTICS
 * ============================================================================
 */

void player_get_stats(Player *player, PlayerStats *stats) {
  if (!player || !stats)
    return;

  PlayerStatsCore *sc = &player->stats;
  memset(stats, 0, sizeof(*stats));
  stats->video_frames_decoded = atomic_load(&sc->dec_v);
  stats->video_frames_displayed = atomic_load(&sc->displayed);
  stats->video_frames_dropped = atomic_load(&sc->drop_early) + atomic_load(&sc->drop_late) + atomic_load(&sc->drop_queue);
  stats->audio_frames_decoded = atomic_load(&sc->dec_a);
  stats->video_queue_size = player->videoq.nb_packets;
  stats->audio_queue_size = player->audioq.nb_packets;
  stats->video_frame_queue_size = frame_queue_nb_remaining(&player->pictq);
  stats->audio_frame_queue_size = frame_queue_nb_remaining(&player->sampq);
  stats->bytes_read = atomic_load(&sc->in_bytes_v) + atomic_load(&sc->in_bytes_a);
}

void player_cycle_stream(Player *player, int codec_type) {
  if (!player)
    return;
  stream_cycle_channel(player, codec_type);
}
