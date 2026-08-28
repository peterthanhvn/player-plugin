#include "player_private.h"
int player_process_thread(void *arg) {
  Player *is = arg;
  while (!is->abort_request) {
    ffp_mutex_lock(is->wait_mutex);
    while (is->reopening && !is->abort_request)
      ffp_cond_wait(is->continue_read_thread, is->wait_mutex);
    if (is->abort_request) {
      ffp_mutex_unlock(is->wait_mutex);
      break;
    }
    is->process_active = 1;
    ffp_mutex_unlock(is->wait_mutex);

    int64_t start = av_gettime_relative();
    double remaining = player_process(is);

    /* Network timeout detects a dead source. This detects the complementary
     * failure mode where packets still arrive but decode/render stops
     * producing visible frames. Log transitions only to avoid loop spam. */
    /* Reuse the cycle timestamp above: avoid an extra clock syscall on every
     * render tick solely for diagnostics. */
    const int64_t health_now = start;
    const int64_t frame_age_ms = is->vidclk_set_us > 0
        ? (health_now - is->vidclk_set_us) / 1000 : 0;
    if (is->state == PLAYER_STATE_PLAYING && is->video_st &&
        is->vidclk_set_us > 0 && frame_age_ms >= 5000) {
      if (!is->video_stall_reported) {
        is->video_stall_reported = 1;
        PLAYER_DIAGNOSTIC_LOG(
            PLAYER_LOG_LEVEL_WARNING, "lifecycle",
            "player=%p video stalled frame_age=%lldms last_packet_age=%lldms vq=%d fq=%d url=%.160s",
            (void *)is, (long long)frame_age_ms,
            (long long)(is->last_read_time > 0
                ? (health_now - is->last_read_time) / 1000 : -1),
            is->videoq.nb_packets, frame_queue_nb_remaining(&is->pictq),
            is->filename ? is->filename : "(none)");
      }
    } else if (is->video_stall_reported &&
               is->vidclk_set_us > 0 && frame_age_ms < 1000) {
      is->video_stall_reported = 0;
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_INFO, "lifecycle",
          "player=%p video recovered frame_age=%lldms vq=%d fq=%d url=%.160s",
          (void *)is, (long long)frame_age_ms, is->videoq.nb_packets,
          frame_queue_nb_remaining(&is->pictq),
          is->filename ? is->filename : "(none)");
    }

    ffp_mutex_lock(is->wait_mutex);
    is->process_active = 0;
    /* continue_read_thread is also the 100 ms sleep condition used by the
     * client-source read loop. Broadcasting on every render tick woke that
     * thread at 100-1000 Hz, creating heavy wait_mutex contention and making
     * repeated Main/Sub teardown intermittently stall. Only player_reopen()
     * waits for process_active, so wake waiters only while that barrier is
     * actually armed. */
    if (is->reopening)
      ffp_cond_broadcast(is->continue_read_thread);
    ffp_mutex_unlock(is->wait_mutex);
    if (remaining > 0.040 && is->pictq.size > 0)
      av_log(NULL, AV_LOG_DEBUG,
             "[PT] long sleep=%.0fms pictq=%d/%d vq=%d url=%.50s\n",
             remaining * 1000.0, is->pictq.size, is->pictq.max_size,
             is->videoq.nb_packets,
             is->filename ? is->filename : "?");

    /* video_refresh may return exactly zero around a due frame.  Passing zero
       to av_usleep turns this per-player scheduler into a busy yield loop
       (observed at 12k-29k calls/s).  A 1 ms floor is far below a 30 fps frame
       interval while bounding scheduler wake-ups to at most ~1000/s. */
    const int64_t sleep_us = FFMAX((int64_t)(remaining * 1000000.0), 1000);
    av_usleep((unsigned int)sleep_us);

    int64_t actual_ms = (av_gettime_relative() - start) / 1000;
    if (actual_ms > 60)
      av_log(NULL, AV_LOG_DEBUG,
             "[PT] slow cycle=%lldms (intended=%.0fms) pictq=%d vq=%d url=%.50s\n",
             (long long)actual_ms, remaining * 1000.0,
             is->pictq.size, is->videoq.nb_packets,
             is->filename ? is->filename : "?");

  }
  return 0;
}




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

void player_frame_ref_release(Player *player, PlayerFrameRef *frame_ref) {
  (void)player;
  if (frame_ref) {
    memset(frame_ref, 0, sizeof(PlayerFrameRef));
  }
}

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
