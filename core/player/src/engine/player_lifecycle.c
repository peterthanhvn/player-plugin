#include "player_sync.h"
#include "player_private.h"

static void stream_close(Player *is) {
  is->abort_request = 1;
  player_atomic_exchange(&is->decode_switch_request,0);

  packet_queue_abort(&is->videoq);
  packet_queue_abort(&is->audioq);
  packet_queue_abort(&is->subtitleq);

  /* A software video decoder may be asleep in the global CPU load gate rather
   * than in its packet queue.  Setting videoq.abort_request is the predicate
   * that makes it leave, but the scheduler condition must also be signalled;
   * otherwise closing this cell relies on an unrelated decoder releasing a
   * slot and can stall forever when no such release occurs. */
  decode_scheduler_wake_all();

  if (is->continue_read_thread)
    ffp_cond_broadcast(is->continue_read_thread);

  if (is->process_tid) {
    ffp_thread_wait(is->process_tid, NULL);
    is->process_tid = NULL;
  }

  if (is->read_tid) {
    ffp_thread_wait(is->read_tid, NULL);
    is->read_tid = NULL;
  }

  /* close each stream */
  if (is->audio_stream >= 0)
    stream_component_close(is, is->audio_stream);
  if (is->video_stream >= 0)
    stream_component_close(is, is->video_stream);
  if (is->subtitle_stream >= 0)
    stream_component_close(is, is->subtitle_stream);

  player_source_close(is);

  packet_queue_destroy(&is->videoq);
  packet_queue_destroy(&is->audioq);
  packet_queue_destroy(&is->subtitleq);

  /* free all pictures */
  frame_queue_destroy(&is->pictq);
  frame_queue_destroy(&is->sampq);
  frame_queue_destroy(&is->subpq);
  if (is->continue_read_thread)
    ffp_cond_destroy(is->continue_read_thread);
  is->continue_read_thread = NULL;
  if (is->wait_mutex)
    ffp_mutex_destroy(is->wait_mutex);
  is->wait_mutex = NULL;
  sws_freeContext(is->sub_convert_ctx);
  av_free(is->filename);
  is->filename = NULL;
  is->ic = NULL;

  // player_set_state(is, PLAYER_STATE_STOPPED);
}

/* Reset per-stream state while preserving Player-wide configuration and the
 * persistent output slot. Both full open and reconnect use this function. */
static void player_reset_stream_state(Player *p) {
  p->abort_request           = 0;
  p->read_abort_request      = 0;
  p->eof                     = 0;
  p->seek_req                = 0;
  p->last_read_time          = 0;
  p->open_start_time         = 0;
  p->accurate_seek_v_active  = 0;
  p->accurate_seek_a_active  = 0;
  p->audio_clock_serial      = -1;
  p->queue_attachments_req   = 0;
  p->live_edge               = 0;
  p->softcatch_active        = 0;
  p->vpkt_count              = 0;
  p->vidclk_set_us           = 0;
  p->video_stall_reported    = 0;
  p->force_refresh           = 0;
  p->audio_pace_start        = 0;
  p->audio_pace_bytes        = 0;
  p->audio_pace_last         = 0;
  p->last_position_update    = 0;
}

int player_open(Player *player, const char *url, double seek_time,
                   PlayerSourceType source, URLSourceType url_source) {
  if (!player)
    return -1;

  /* url == NULL means "clear the current stream": tear down any active
   * playback, forget the old URL, and report STOPPED. */
  if (!url) {
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                          "player=%p clear requested url=%s", (void *)player,
                          player->filename ? player->filename : "(none)");
    av_log(NULL, AV_LOG_ERROR,
           "player_open: url=NULL — clearing current stream url=%s\n",
           player->filename ? player->filename : "(none)");
    if (player->ic || player->read_tid || player->process_tid)
      player_stop(player);         /* stream_close frees + NULLs filename */
    av_freep(&player->filename);   /* clear old URL even if no stream was active */
    player_set_state(player, PLAYER_STATE_STOPPED);  
    return PLAYER_STATE_STOPPED;
  }

  PLAYER_DIAGNOSTIC_LOG(
      PLAYER_LOG_LEVEL_INFO, "lifecycle",
      "player=%p open requested source=%d url_source=%d seek=%.3f url=%s",
      (void *)player, (int)source, (int)url_source, seek_time, url);

  /* The previous source may have left an unconsumed frame in the persistent
   * slot. Allow one fresh publication for duplicate seek or full reopen. */
  frame_slot_request_publish(&player->frame_slot);


  /* Check for duplicate URL if player is currently active */
  if (player->filename && strcmp(player->filename, url) == 0 &&
      (player->read_tid || player->process_tid)) {
    if (player->realtime) {
      av_log(NULL, AV_LOG_DEBUG,
             "player_open: Duplicate live stream URL, skipping\n");
      return 0; /* Skip */
    } else {
      av_log(NULL, AV_LOG_DEBUG,
             "player_open: Duplicate playback URL, seeking to %.2f\n",
             seek_time);
      /* Restore PLAYING state first so Python side sees the state transition.
       * At EOF/STOPPED the state never went back to PLAYING, so seek alone
       * would be invisible to the caller. */
      player_set_state(player, PLAYER_STATE_PLAYING);
      player_seek(player, seek_time);
      return 0; /* Seek instead of open */
    }
  }
  if (!player->filename || strcmp(player->filename,url) != 0)
    player_atomic_exchange(&player->hw_promotion_blocked,0);
  av_log(NULL, AV_LOG_DEBUG, "player_open: start\n");
  player->seek_time = seek_time;

  if (player->filename)
    player_set_state(player, PLAYER_STATE_SWITCHING);
  else
    player_set_state(player, PLAYER_STATE_OPENING);
  /* Close any existing stream (check both ic and running threads) */
  if (player->ic || player->read_tid || player->process_tid) {
    av_log(NULL, AV_LOG_DEBUG, "player_open: stop player\n");
    player_stop(player);
  }

  player_reset_stream_state(player);

  player->filename = av_strdup(url);
  if (!player->filename) {
    player_report_error(player, AVERROR(ENOMEM),
                        "player_open: could not copy URL");
    return AVERROR(ENOMEM);
  }
  player->source_type = source;
  player->url_source = url_source;
  stats_reset(&player->stats);
  player_source_select(player, source, url);

  /* ---- ROUND 6: TAT cho ep framedrop=1 o nguon client ----
   *
   * Comment cu noi framedrop=1 giup "giam do tre dau-cuoi". Dung khi qua tai
   * NHAT THOI. Khi qua tai THUONG TRUC (20 luong 4K60) thi no vut 100% frame:
   * do duoc 208/240 cua so o muc dung 100%, 26 fps decode ra chi con 0.5 fps
   * hien thi. Tat di thi len 32 fps va het dung hinh (log5 vs log6).
   *
   * Co che: sync = VIDEO_MASTER, get_master_clock() tra get_clock(&vidclk), ma
   * get_clock ngoai suy tien theo GIO THUC tu lan set cuoi. vidclk chi duoc dat
   * lai khi mot frame THAT SU hien ra. Decoder qua tai khong duoi kip gio thuc
   * -> moi frame deu bi tinh la tre ~1s -> vut -> khong frame nao hien ->
   * vidclk van ngoai suy tiep -> vut vinh vien. Do duoc diff = -0.8..-1.2s dung
   * yen o do.
   *
   * Frame bi xu la "tre" so voi mot dong ho ma chi chinh no moi day tien duoc,
   * nhung no khong bao gio day duoc vi da bi vut.
   *
   * Viec vut bot tai chuyen han sang tang packet (VIDEOQ_MAX_PACKETS) — bo
   * nguyen GOP truoc khi decode thi re, thay vi tra tien decode 4K roi vut.
   * Day cung la cach player-sample lam. */
  /* if (player->is_client_source && player->config.framedrop == -1)
    player->config.framedrop = 1; */

  /* Initialize queues */
  if (packet_queue_init(&player->videoq, &player->stats) < 0 ||
      packet_queue_init(&player->audioq, &player->stats) < 0 ||
      packet_queue_init(&player->subtitleq, NULL) < 0)
    goto fail;

  /* Live sources push from a socket thread that must never be blocked, so the
   * video queue absorbs overflow by discarding GOPs instead (packet_queue_put).
   * File playback is left unbounded: the read thread already applies
   * backpressure there, and dropping would skip GOPs during normal playback.
   *
   * Gia tri cu the duoc tinh tu fps trong stream_component_open() theo
   * VIDEOQ_MAX_LATENCY_S — mot noi duy nhat cho ca hai duong mo stream. */

  if (frame_queue_init(&player->pictq, &player->videoq,
                       VIDEO_PICTURE_QUEUE_SIZE, 1) < 0)
    goto fail;
  if (frame_queue_init(&player->sampq, &player->audioq, SAMPLE_QUEUE_SIZE, 1) <
      0)
    goto fail;
  if (frame_queue_init(&player->subpq, &player->subtitleq,
                       SUBPICTURE_QUEUE_SIZE, 0) < 0)
    goto fail;

  if (!(player->continue_read_thread = ffp_cond_create())) {
    av_log(NULL, AV_LOG_FATAL, "ffp_cond_create(): %s\n", ffp_get_error());
    goto fail;
  }

  if (!(player->wait_mutex = ffp_mutex_create())) {
    av_log(NULL, AV_LOG_FATAL, "ffp_mutex_create(): %s\n", ffp_get_error());
    goto fail;
  }

  init_clock(&player->vidclk, &player->videoq.serial);
  init_clock(&player->audclk, &player->audioq.serial);
  init_clock(&player->extclk, &player->extclk.serial);
  player->audio_clock_serial = -1;

  player->audio_diff_avg_coef = exp(log(0.01) / AUDIO_DIFF_AVG_NB);

  /* Start read thread */
  player->read_tid =
      ffp_thread_create(player_source_read_thread, "read_thread", player);
  if (!player->read_tid) {
    av_log(NULL, AV_LOG_FATAL, "ffp_thread_create(): %s\n", ffp_get_error());
    goto fail;
  }

  /* Start process thread */
  player->process_tid =
      ffp_thread_create(player_process_thread, "process_thread", player);
  if (!player->process_tid) {
    av_log(NULL, AV_LOG_FATAL, "ffp_thread_create() for process failed: %s\n",
           ffp_get_error());
    goto fail;
  }
  player_play(player);
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                        "player=%p worker threads started url=%s",
                        (void *)player, player->filename);
  return 0;

fail:
  stream_close(player);
  player_report_error(player, AVERROR(ENOMEM),
                      "player_open: failed to initialize playback resources");
  return -1;
}

void player_stop(Player *player) {
  if (!player)
    return;
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                        "player=%p stop requested state=%d url=%s",
                        (void *)player, (int)player->state,
                        player->filename ? player->filename : "(none)");
  if (player->ic || player->read_tid || player->process_tid) {
    stream_close(player);
  }
}

int player_reopen(Player *player, const char *url, double seek_time) {
  char *new_filename = NULL;
  int ret = 0;

  /* player_stop() destroys these resources. Reopen is deliberately a fast
   * path for an opened Player whose process thread is still alive. */
  if (!player || !player->process_tid || !player->filename ||
      !player->continue_read_thread || !player->wait_mutex ||
      !player->videoq.mutex || !player->audioq.mutex ||
      !player->subtitleq.mutex)
    return AVERROR(EINVAL);

  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                        "player=%p reconnect begin seek=%.3f url=%s",
                        (void *)player, seek_time,
                        url ? url : player->filename);

  if (url) {
    new_filename = av_strdup(url);
    if (!new_filename) {
      player_report_error(player, AVERROR(ENOMEM),
                          "player_reopen: could not copy URL");
      return AVERROR(ENOMEM);
    }
  }

  if (url && player->filename && strcmp(player->filename,url) != 0)
    player_atomic_exchange(&player->hw_promotion_blocked,0);
  av_log(NULL, AV_LOG_DEBUG, "player_reopen: start (url=%s)\n",
         url ? url : "(same)");

  /* process_thread owns the display-side reads of pictq/video_st/clocks.
   * Wait until its current cycle is complete, then keep it parked until all
   * stream components and clocks have been rebuilt. */
  ffp_mutex_lock(player->wait_mutex);
  player->reopening = 1;
  ffp_cond_broadcast(player->continue_read_thread);
  while (player->process_active)
    ffp_cond_wait(player->continue_read_thread, player->wait_mutex);
  ffp_mutex_unlock(player->wait_mutex);

  player->read_abort_request = 1;

  if (player->continue_read_thread)
    ffp_cond_broadcast(player->continue_read_thread);

  if (player->read_tid) {
    ffp_thread_wait(player->read_tid, NULL);
    player->read_tid = NULL;
  }
  av_log(NULL, AV_LOG_DEBUG, "player_reopen: read_tid joined\n");

  /* A recording context is bound to the old AVStream indices, codec
   * parameters and time bases. Finalize that segment before replacing ic. */
  player_stop_recording(player);

  if (player->subtitle_stream >= 0)
    stream_component_close(player, player->subtitle_stream);
  if (player->video_stream >= 0)
    stream_component_close(player, player->video_stream);
  if (player->audio_stream >= 0)
    stream_component_close(player, player->audio_stream);
  av_log(NULL, AV_LOG_DEBUG, "player_reopen: stream components closed\n");

  player_source_close(player);

  if (new_filename) {
    av_freep(&player->filename);
    player->filename = new_filename;
    new_filename = NULL;
  }

  /* Reuse the source chosen at open() (re-derive for AUTO against new URL). */
  player_source_select(player, player->source_type, player->filename);

  packet_queue_start(&player->videoq);
  packet_queue_start(&player->audioq);
  packet_queue_start(&player->subtitleq);

  player_reset_stream_state(player);
  /* Reconnect thi phai phat tiep, khong ke truoc do nguoi dung co tam dung. */
  player->paused      = 0;
  player->last_paused = 0;
  player->seek_time   = seek_time;

  stats_reset(&player->stats);

  init_clock(&player->vidclk, &player->videoq.serial);
  init_clock(&player->audclk, &player->audioq.serial);
  init_clock(&player->extclk, &player->extclk.serial);

  player_set_state(player, PLAYER_STATE_OPENING);

  player->read_tid =
      ffp_thread_create(player_source_read_thread, "read_thread", player);
  if (!player->read_tid) {
    ret = AVERROR(ENOMEM);
    player_report_error(player, ret,
                        "player_reopen: could not create read thread");
    goto done;
  }

  av_log(NULL, AV_LOG_DEBUG, "player_reopen: new read_thread started\n");
done:
  av_free(new_filename);
  ffp_mutex_lock(player->wait_mutex);
  player->reopening = 0;
  ffp_cond_broadcast(player->continue_read_thread);
  ffp_mutex_unlock(player->wait_mutex);
  PLAYER_DIAGNOSTIC_LOG(
      ret < 0 ? PLAYER_LOG_LEVEL_ERROR : PLAYER_LOG_LEVEL_INFO, "lifecycle",
      "player=%p reconnect end result=%d state=%d url=%s",
      (void *)player, ret, (int)player->state,
      player->filename ? player->filename : "(none)");
  return ret;
}
