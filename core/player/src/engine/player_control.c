#include "player_private.h"
#include "player_sync.h"

void player_play(Player *player) {
  if (!player)
    return;
  if (!player->paused)
    return;

  player->frame_timer += av_gettime_relative() / 1000000.0
                       - player->vidclk.last_updated;
  if (player->read_pause_return != AVERROR(ENOSYS))
    player->vidclk.paused = 0;
  set_clock(&player->vidclk, get_clock(&player->vidclk), player->vidclk.serial);
  set_clock(&player->extclk, get_clock(&player->extclk), player->extclk.serial);

  player->last_read_time = av_gettime_relative();

  player->paused = player->audclk.paused = player->vidclk.paused
                 = player->extclk.paused = 0;

  if (player->continue_read_thread)
    ffp_cond_signal(player->continue_read_thread);

  player_set_state(player, PLAYER_STATE_PLAYING);
}

void player_pause(Player *player) {
  if (!player)
    return;
  if (player->paused)
    return;

  set_clock(&player->extclk, get_clock(&player->extclk), player->extclk.serial);
  player->paused = player->audclk.paused = player->vidclk.paused
                 = player->extclk.paused = 1;
  av_log(NULL, AV_LOG_DEBUG, "player_pause: pause playback %d\n",player->paused);
  player_set_state(player, PLAYER_STATE_PAUSED);
}

void player_toggle_pause(Player *player) {
  if (!player)
    return;
  if (player->paused)
    player_play(player);
  else
    player_pause(player);
  player->step = 0;
}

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
  speed = av_clipd(speed, 0.25, 4.0);
  player->playback_speed = speed;
  set_clock_speed(&player->extclk, speed);
  set_clock_speed(&player->vidclk, speed);
  set_clock_speed(&player->audclk, speed);
}

double player_get_speed(Player *player) {
  if (!player)
    return 1.0;
  return player->playback_speed;
}

void player_set_video_filter(Player *player, const char *vfilters) {
  if (!player)
    return;
  ffp_mutex_lock(player->vfilter_mutex);
  av_freep(&player->config.vfilters);
  player->config.vfilters = vfilters ? av_strdup(vfilters) : NULL;
  player->vfilter_idx++;
  ffp_mutex_unlock(player->vfilter_mutex);
}

char *player_get_video_filter(Player *player) {
  if (!player)
    return NULL;
  ffp_mutex_lock(player->vfilter_mutex);
  char *copy = player->config.vfilters ? av_strdup(player->config.vfilters) : NULL;
  ffp_mutex_unlock(player->vfilter_mutex);
  return copy;
}

void player_set_output_size(Player *player, int width, int height) {
  if (!player)
    return;
  output_scaler_set_size(&player->output_scaler, width, height);
  frame_slot_request_publish(&player->frame_slot);
  player_atomic_exchange(&player->output_refresh_requested, 1);
}

void player_set_view_rect(Player *player, const PlayerViewRect *view) {
  if (!player)
    return;
  output_scaler_set_view(&player->output_scaler, view);
  frame_slot_request_publish(&player->frame_slot);
  player_atomic_exchange(&player->output_refresh_requested, 1);
}

void player_cycle_stream(Player *player, int codec_type) {
  if (!player)
    return;
  stream_cycle_channel(player, codec_type);
}
