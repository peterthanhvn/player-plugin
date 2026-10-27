#include "player_private.h"
#include "gpu_counters.h"
#include "gpu_probe.h"
#include "load_control_config.h"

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
  ffp_mutex_lock(player->state_mutex);
  size_t length = strlen(player->last_error);
  if (length >= buffer_size)
    length = buffer_size - 1;
  memcpy(buffer, player->last_error, length);
  buffer[length] = '\0';
  ffp_mutex_unlock(player->state_mutex);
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
 * RENDER ADAPTER
 * ============================================================================
 */

int player_recommended_render_adapter(uint32_t *luid_low, int32_t *luid_high) {
  GpuRenderCandidate c[LOAD_GPU_MAX_ADAPTERS];
  GpuAdapterInfo info[LOAD_GPU_MAX_ADAPTERS];
  int n = 0;
  int count = gpu_probe_enumerate();
  /* Probe indexes are stable but may hold removed adapters: keep only live
   * ones. Decode engines come from D3DKMT at enumeration, memory from one
   * DXGI read, so this works before player_global_init. */
  for (int i = 0; i < count && n < LOAD_GPU_MAX_ADAPTERS; ++i) {
    if (!gpu_probe_adapter_info(i, &info[n]))
      continue;
    c[n].decode_engines = info[n].decode_engines;
    gpu_probe_available_mib(i, &c[n].available_mib);
    ++n;
  }
  int best = gpu_pick_render_adapter(c, n);
  if (best < 0)
    return -1;
  if (luid_low)
    *luid_low = info[best].luid_low;
  if (luid_high)
    *luid_high = info[best].luid_high;
  return 0;
}

int player_gpu_adapter_count(void) {
  /* Live adapters only: a removed one keeps its probe slot. */
  GpuAdapterInfo info;
  int live = 0;
  int count = gpu_probe_enumerate();
  for (int i = 0; i < count; ++i)
    live += gpu_probe_adapter_info(i, &info);
  return live;
}
