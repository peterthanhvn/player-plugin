/* ============================================================================
 * player_record.c — Live recording via remux (raw packet copy, no re-encode)
 *
 * Taps packets demuxed in read_thread (player_stream.c) and writes them to
 * an output container unchanged. Recording starts at the first video keyframe
 * so the file is independently decodable; A/V timestamps are rebased to a
 * common origin so the file starts near 0 and stays in sync.
 * ============================================================================
 */

#include "player_private.h"

/* Reset all rec_* state and free the output container.
 * Caller MUST hold player->rec_mutex. */
static void record_close_locked(Player *is) {
  if (is->rec_oc) {
    /* Header was written in start_recording(), so the trailer is always valid. */
    av_write_trailer(is->rec_oc);
    if (!(is->rec_oc->oformat->flags & AVFMT_NOFILE) && is->rec_oc->pb)
      avio_closep(&is->rec_oc->pb);
    avformat_free_context(is->rec_oc);
    is->rec_oc = NULL;
    av_log(NULL, AV_LOG_DEBUG, "[REC] stopped\n");
  }
  is->rec_video_in_idx = -1;
  is->rec_audio_in_idx = -1;
  is->rec_video_out_idx = -1;
  is->rec_audio_out_idx = -1;
  is->rec_started = 0;
  is->rec_start_time_us = AV_NOPTS_VALUE;
}

/* Can this container mux this codec as-is? Recording is a pure remux, so a
 * stream whose codec has no tag in the output container (e.g. G.711 pcm_mulaw
 * from an IP camera into MP4) makes avformat_write_header() fail and kills the
 * whole recording. Detect it up front so we can drop just that one stream. */
static int record_codec_supported(const AVOutputFormat *ofmt,
                                  enum AVCodecID codec_id) {
  unsigned int tag = 0;
  int q;
  if (!ofmt)
    return 0;
  q = avformat_query_codec(ofmt, codec_id, FF_COMPLIANCE_NORMAL);
  if (q >= 0)
    return q > 0;
  /* Muxer has no opinion — fall back to the container's own tag table. */
  return ofmt->codec_tag && av_codec_get_tag2(ofmt->codec_tag, codec_id, &tag);
}

/* Copy codec params of one input stream into a new output stream.
 * Returns the new output stream index, or -1 on failure. */
static int record_add_stream(AVFormatContext *oc, AVStream *in_st) {
  AVStream *out = avformat_new_stream(oc, NULL);
  if (!out)
    return -1;
  if (avcodec_parameters_copy(out->codecpar, in_st->codecpar) < 0)
    return -1;
  out->codecpar->codec_tag = 0; /* let the muxer pick a valid tag */
  out->time_base = in_st->time_base;
  return out->index;
}

int player_start_recording(Player *player, const char *output_path) {
  AVFormatContext *oc = NULL;
  AVDictionary *mux_opts = NULL;
  int ret = -1;

  if (!player || !output_path)
    return -1;

  ffp_mutex_lock(player->rec_mutex);

  if (player->rec_oc) { /* already recording */
    av_log(NULL, AV_LOG_WARNING,
           "[REC] start ignored: already recording url=%s\n",
           player->filename ? player->filename : "(none)");
    goto done;
  }
  if (!player->ic) {
    av_log(NULL, AV_LOG_ERROR,
           "[REC] cannot start: no input opened url=%s\n",
           player->filename ? player->filename : "(none)");
    goto done;
  }

  if (avformat_alloc_output_context2(&oc, NULL, NULL, output_path) < 0 || !oc) {
    av_log(NULL, AV_LOG_ERROR,
           "[REC] alloc output failed: %s url=%s\n", output_path,
           player->filename ? player->filename : "(none)");
    goto done;
  }

  player->rec_video_in_idx = -1;
  player->rec_audio_in_idx = -1;
  player->rec_video_out_idx = -1;
  player->rec_audio_out_idx = -1;

  /* Skips below are logged at ERROR on purpose: the host sets the global
   * av_log level to AV_LOG_ERROR, so a WARNING would be invisible and the
   * missing track would look like a silent bug. */
  if (player->video_st) {
    enum AVCodecID cid = player->video_st->codecpar->codec_id;
    if (!record_codec_supported(oc->oformat, cid)) {
      av_log(NULL, AV_LOG_ERROR,
             "[REC] skipping video: %s not muxable into %s url=%s\n",
             avcodec_get_name(cid), oc->oformat->name,
             player->filename ? player->filename : "(none)");
    } else {
      int oi = record_add_stream(oc, player->video_st);
      if (oi < 0)
        goto fail;
      player->rec_video_in_idx = player->video_stream;
      player->rec_video_out_idx = oi;
    }
  }
  if (player->audio_st) {
    enum AVCodecID cid = player->audio_st->codecpar->codec_id;
    if (!record_codec_supported(oc->oformat, cid)) {
      /* Common with IP cameras: G.711 audio into MP4. Record video only
       * rather than failing — the user gets a usable file, just no sound. */
      av_log(NULL, AV_LOG_ERROR,
             "[REC] skipping audio: %s not muxable into %s url=%s\n",
             avcodec_get_name(cid), oc->oformat->name,
             player->filename ? player->filename : "(none)");
    } else {
      int oi = record_add_stream(oc, player->audio_st);
      if (oi < 0)
        goto fail;
      player->rec_audio_in_idx = player->audio_stream;
      player->rec_audio_out_idx = oi;
    }
  }

  if (player->rec_video_out_idx < 0 && player->rec_audio_out_idx < 0) {
    av_log(NULL, AV_LOG_ERROR, "[REC] no recordable streams url=%s\n",
           player->filename ? player->filename : "(none)");
    goto fail;
  }

  if (!(oc->oformat->flags & AVFMT_NOFILE)) {
    if (avio_open(&oc->pb, output_path, AVIO_FLAG_WRITE) < 0) {
      av_log(NULL, AV_LOG_ERROR, "[REC] avio_open failed: %s url=%s\n",
             output_path, player->filename ? player->filename : "(none)");
      goto fail;
    }
  }

  /* Fragmented MP4: the file stays playable even if the app crashes mid-record. */
  av_dict_set(&mux_opts, "movflags",
              "frag_keyframe+empty_moov+default_base_moof", 0);
  if (avformat_write_header(oc, &mux_opts) < 0) {
    av_log(NULL, AV_LOG_ERROR, "[REC] write_header failed: %s url=%s\n",
           output_path, player->filename ? player->filename : "(none)");
    av_dict_free(&mux_opts);
    if (!(oc->oformat->flags & AVFMT_NOFILE) && oc->pb)
      avio_closep(&oc->pb);
    goto fail;
  }
  av_dict_free(&mux_opts);

  player->rec_oc = oc;
  player->rec_started = 0;
  player->rec_start_time_us = AV_NOPTS_VALUE;
  av_log(NULL, AV_LOG_DEBUG, "[REC] started (waiting for keyframe): %s\n",
         output_path);
  ret = 0;
  goto done;

fail:
  if (oc) {
    if (!(oc->oformat->flags & AVFMT_NOFILE) && oc->pb)
      avio_closep(&oc->pb);
    avformat_free_context(oc);
  }
  player->rec_video_in_idx = -1;
  player->rec_audio_in_idx = -1;
  player->rec_video_out_idx = -1;
  player->rec_audio_out_idx = -1;
  ret = -1;

done:
  ffp_mutex_unlock(player->rec_mutex);
  return ret;
}

int player_stop_recording(Player *player) {
  int ret = -1;
  if (!player)
    return -1;
  ffp_mutex_lock(player->rec_mutex);
  if (player->rec_oc) {
    record_close_locked(player);
    ret = 0;
  }
  ffp_mutex_unlock(player->rec_mutex);
  return ret;
}

int player_is_recording(Player *player) {
  int r;
  if (!player || !player->rec_mutex)
    return 0;
  ffp_mutex_lock(player->rec_mutex);
  r = (player->rec_oc != NULL);
  ffp_mutex_unlock(player->rec_mutex);
  return r;
}

void player_record_write_packet(Player *is, AVPacket *pkt) {
  int out_idx, is_video, werr;
  AVStream *in_st, *out_st;
  AVPacket *clone;
  int64_t off;

  if (!is || !pkt)
    return;
  /* Lock-free fast path: rec_oc is only set under rec_mutex; a stale NULL just
   * skips this packet, a stale non-NULL is re-checked under the lock below. */
  if (!is->rec_oc)
    return;

  ffp_mutex_lock(is->rec_mutex);
  if (!is->rec_oc)
    goto unlock;

  out_idx = -1;
  is_video = 0;
  in_st = NULL;

  if (pkt->stream_index == is->rec_video_in_idx && is->rec_video_out_idx >= 0) {
    out_idx = is->rec_video_out_idx;
    in_st = is->ic->streams[is->rec_video_in_idx];
    is_video = 1;
  } else if (pkt->stream_index == is->rec_audio_in_idx &&
             is->rec_audio_out_idx >= 0) {
    out_idx = is->rec_audio_out_idx;
    in_st = is->ic->streams[is->rec_audio_in_idx];
  } else {
    goto unlock; /* not a recorded stream */
  }

  /* Establish a common A/V origin at the first video keyframe. */
  if (!is->rec_started) {
    int64_t first;
    if (!is_video || !(pkt->flags & AV_PKT_FLAG_KEY))
      goto unlock;
    first = (pkt->dts != AV_NOPTS_VALUE) ? pkt->dts : pkt->pts;
    is->rec_start_time_us =
        (first == AV_NOPTS_VALUE)
            ? 0
            : av_rescale_q(first, in_st->time_base, AV_TIME_BASE_Q);
    is->rec_started = 1;
    av_log(NULL, AV_LOG_DEBUG, "[REC] first keyframe — writing\n");
  }

  out_st = is->rec_oc->streams[out_idx];

  /* Clone so the decode path keeps the original packet/timestamps intact. */
  clone = av_packet_clone(pkt);
  if (!clone)
    goto unlock;
  clone->stream_index = out_idx;

  /* Rebase both streams by the same wall-clock origin to preserve A/V sync. */
  off = av_rescale_q(is->rec_start_time_us, AV_TIME_BASE_Q, in_st->time_base);
  if (clone->pts != AV_NOPTS_VALUE) {
    clone->pts -= off;
    if (clone->pts < 0)
      clone->pts = 0;
  }
  if (clone->dts != AV_NOPTS_VALUE) {
    clone->dts -= off;
    if (clone->dts < 0)
      clone->dts = 0;
  }
  av_packet_rescale_ts(clone, in_st->time_base, out_st->time_base);
  clone->pos = -1;

  werr = av_interleaved_write_frame(is->rec_oc, clone);
  av_packet_free(&clone);
  if (werr < 0) {
    char eb[128];
    av_strerror(werr, eb, sizeof(eb));
    av_log(NULL, AV_LOG_WARNING, "[REC] write_frame error: %s url=%s\n",
           eb, is->filename ? is->filename : "(none)");
  }

unlock:
  ffp_mutex_unlock(is->rec_mutex);
}
