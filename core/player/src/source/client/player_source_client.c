/*
 * Player client packet source.
 * Replaces FFmpeg avformat demux with the player-sample TCP protocol client.
 * This is the only translation unit that knows both the client and FFmpeg.
 */

#include "player_private.h"
#include "client.h"
#include "describe_info.h"
#include "player_url.h"

#include <libavutil/time.h>
#include <string.h>

typedef struct ClientSource {
  Client client;
  int video_desc_index; /* index into describe->streams of the chosen video */
  int audio_desc_index; /* index into describe->streams of the chosen audio; -1 if none */
  int live_edge_seen;   /* enqueue-side latch: the one-shot live-edge packet arrived;
                         * audio before it is backlog and dropped */
} ClientSource;

/* Build a synthetic AVFormatContext with a video stream and (optionally) an
 * audio stream. Sets is->ic, is->video_stream, and is->audio_stream.
 * `a` may be NULL when the server has no audio stream. */
static int build_format_ctx(Player *is, DescribeStreamInfo *v,
                            DescribeStreamInfo *a) {
  AVFormatContext *ic = avformat_alloc_context();
  if (!ic) return AVERROR(ENOMEM);

  /* ---- video stream (always index 0) ---- */
  AVStream *vst = avformat_new_stream(ic, NULL);
  if (!vst) { avformat_free_context(ic); return AVERROR(ENOMEM); }

  vst->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
  vst->codecpar->codec_id   = (enum AVCodecID)v->codec_id;
  vst->codecpar->width      = v->width;
  vst->codecpar->height     = v->height;
  vst->codecpar->format     = v->pix_fmt; /* may be -1; decoder will infer */

  if (v->extradata && v->extradata_size > 0) {
    vst->codecpar->extradata =
        (uint8_t *)av_mallocz(v->extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!vst->codecpar->extradata) { avformat_free_context(ic); return AVERROR(ENOMEM); }
    memcpy(vst->codecpar->extradata, v->extradata, v->extradata_size);
    vst->codecpar->extradata_size = v->extradata_size;
  }

  /* RISK #1 (spec 5.1): assume server PTS is expressed in describe timebase.
   * Fall back to 1/90000 when not provided. VERIFY against a live stream. */
  if (v->tb_num > 0 && v->tb_den > 0)
    vst->time_base = (AVRational){v->tb_num, v->tb_den};
  else
    vst->time_base = (AVRational){1, 90000};

  /* Declared rate (frame_rate, else fps). av_guess_frame_rate reads
   * r_frame_rate, so both are set: the GPU allocator costs the stream with
   * it at open instead of the 30 fps default. */
  const double declared = describe_stream_rate(v);
  if (declared > 0) {
    const AVRational fr = v->fr_num > 0 && v->fr_den > 0 &&
                                  (double)v->fr_num / v->fr_den == declared
                              ? (AVRational){v->fr_num, v->fr_den}
                              : av_d2q(declared, 1001000);
    vst->avg_frame_rate = fr;
    vst->r_frame_rate = fr;
  }

  is->ic           = ic;
  is->video_stream = vst->index; /* 0 */
  is->audio_stream = -1;
  is->videoq.key_probe_codec_id =
      (vst->codecpar->codec_id == AV_CODEC_ID_H264 ||
       vst->codecpar->codec_id == AV_CODEC_ID_HEVC)
          ? vst->codecpar->codec_id
          : AV_CODEC_ID_NONE;

  /* ---- audio stream (optional) ---- */
  if (a && a->codec_id > 0 && a->sample_rate > 0) {
    AVStream *ast = avformat_new_stream(ic, NULL);
    if (!ast) {
      av_log(NULL, AV_LOG_WARNING,
             "[ahihi] failed to allocate audio AVStream url=%s\n",
             is->filename ? is->filename : "(none)");
      return 0; /* non-fatal: continue video-only */
    }

    ast->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
    ast->codecpar->codec_id   = (enum AVCodecID)a->codec_id;
    ast->codecpar->sample_rate = a->sample_rate;

    int nb_ch = a->channels > 0 ? a->channels : 1;
    av_channel_layout_default(&ast->codecpar->ch_layout, nb_ch);

    /* sample_fmt -1 means unknown; the decoder will set it after open */
    if (a->sample_fmt >= 0)
      ast->codecpar->format = a->sample_fmt;

    ast->codecpar->frame_size = a->frame_size;

    if (a->extradata && a->extradata_size > 0) {
      ast->codecpar->extradata =
          (uint8_t *)av_mallocz(a->extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
      if (ast->codecpar->extradata) {
        memcpy(ast->codecpar->extradata, a->extradata, a->extradata_size);
        ast->codecpar->extradata_size = a->extradata_size;
      }
    }

    /* Audio timebase: prefer describe value, fall back to 1/sample_rate. */
    if (a->tb_num > 0 && a->tb_den > 0)
      ast->time_base = (AVRational){a->tb_num, a->tb_den};
    else
      ast->time_base = (AVRational){1, a->sample_rate};

    is->audio_stream = ast->index; /* 1 */
    av_log(NULL, AV_LOG_DEBUG,
           "[ahihi] audio AVStream added: codec=%d rate=%d ch=%d tb=%d/%d\n",
           a->codec_id, a->sample_rate, nb_ch,
           ast->time_base.num, ast->time_base.den);
  }

  return 0;
}

/* Called from the client's read thread for every DATA packet.
 * Routes video packets to videoq and audio packets to audioq. */
static void on_client_data(void *user_data, int32_t stream_index, int64_t pts,
                           int64_t dts, int64_t duration, uint32_t flags,
                           int64_t recv_ts, uint8_t *data, size_t size) {
  Player *is = (Player *)user_data;
  if (!is || is->abort_request || is->read_abort_request) return;
  if (!data || size == 0) return;

  ClientSource *src = (ClientSource *)is->client_source;
  if (!src) return;

  int is_video = (stream_index == src->video_desc_index);
  int is_audio = (src->audio_desc_index >= 0 &&
                  stream_index == src->audio_desc_index &&
                  is->audio_stream >= 0);

  if (!is_video && !is_audio) return; /* unknown / unsupported stream */

  if (is_video && (is->videoq.abort_request || is->video_stream < 0)) return;
  if (is_audio && is->audioq.abort_request) return;

  /* DATA_FLAG_LIVE_EDGE is a ONE-SHOT marker on the single cache->live boundary
   * packet. Latch it (enqueue-side) so audio before the edge is dropped. */
  int is_live_edge = !!(flags & DATA_FLAG_LIVE_EDGE);
  if (is_live_edge) src->live_edge_seen = 1;

  /* Audio backlog is dropped: fast-forwarding video would desync paced audio,
   * so audio only plays from the live edge onward. */
  if (is_audio && !src->live_edge_seen) return;




  AVPacket *pkt = av_packet_alloc();
  if (!pkt) return;
  if (av_new_packet(pkt, (int)size) < 0) {
    av_packet_free(&pkt);
    return;
  }
  memcpy(pkt->data, data, size);
  pkt->pts      = (pts != 0 || dts != 0) ? pts : AV_NOPTS_VALUE;
  pkt->dts      = dts;
  pkt->duration = duration;
  if (is_video) {
    pkt->stream_index = is->video_stream;
    if (flags & DATA_FLAG_KEYFRAME) pkt->flags |= AV_PKT_FLAG_KEY;

    /* Record only after stream_index + keyframe flag are set, so the tap can
     * detect the first keyframe and route to the correct output stream. */
    player_record_write_packet(is, pkt);

    /* Carry the LATCHED live state to the decoded frame: 0 for startup backlog,
     * 1 from the cache->live edge onward (sticky). Using the latch (not the raw
     * one-shot bit) makes it robust — any live frame triggers live pacing even
     * if the single edge frame is lost. decoder.c only allocs opaque_ref when
     * absent, so pre-setting it here is respected. */
    pkt->opaque_ref = av_buffer_allocz(sizeof(FrameData));
    if (pkt->opaque_ref) {
      FrameData *fd = (FrameData *)pkt->opaque_ref->data;
      fd->live_edge   = src->live_edge_seen;
      fd->pkt_pos     = -1;  /* client source has no file byte-position */
      fd->enqueue_ts  = av_gettime_relative();
    }

    /* RISK #1 diagnostic: log first packet so PTS timebase can be verified. */
    if (atomic_load(&is->stats.in_bytes_v) < 1) {
      av_log(NULL, AV_LOG_DEBUG,
             "[ahihi] first video pkt pts=%lld dts=%lld dur=%lld size=%zu key=%d "
             "tb=%d/%d\n",
             (long long)pts, (long long)dts, (long long)duration, size,
             (flags & DATA_FLAG_KEYFRAME) ? 1 : 0,
             is->video_st ? is->video_st->time_base.num : 0,
             is->video_st ? is->video_st->time_base.den : 0);
    }

    packet_queue_put(&is->videoq, pkt);
    stats_input(&is->stats, 1, (int)size);
    is->last_read_time = av_gettime_relative();
  } else {
    /* Audio live-catchup: same root cause as video — server pushes audio
     * slightly faster than the decode+output pipeline can consume it, so
     * audioq grows unboundedly over time.  Drop incoming packets once the
     * queue exceeds ~800 ms (20 pkts × 40 ms) to keep the backlog bounded.
     * The audio_decode_thread drains what is already queued; new packets
     * resume once the depth falls back below the threshold naturally.
     * Only applied after the live edge so backlog audio is not disturbed. */
    pkt->stream_index = is->audio_stream;
    /* Tap before the live-catchup drop so the recording captures every audio
     * packet even while the playback queue is being throttled. */
    player_record_write_packet(is, pkt);
    if (src->live_edge_seen && is->audioq.nb_packets > 20) {
      stats_drop(&is->stats, STATS_DROP_QUEUE);
      av_packet_free(&pkt);
      return;
    }
    packet_queue_put(&is->audioq, pkt);
    stats_input(&is->stats, 0, (int)size);
  }

  /* Queue-depth monitor (~1/sec): watch backlog fill/drain and the cache->live
   * transition. videoq/audioq = packet queues, pictq = decoded frames waiting. */
  {
    static int64_t last_qlog = 0;
    int64_t now = av_gettime_relative();
    if (now - last_qlog >= 5000000) {
      last_qlog = now;
      int64_t tmp = av_gettime();
      int64_t age_ms = (av_gettime() - recv_ts) / 1000;
      av_log(NULL, AV_LOG_DEBUG,
             "[PKT] url=%s videoq=%d pkts/%dKB  audioq=%d pkts/%dKB  pictq=%d/%d\n",
             is->filename,
             is->videoq.nb_packets, (int)(is->videoq.size / 1024),
             is->audioq.nb_packets, (int)(is->audioq.size / 1024),
             is->pictq.size, is->pictq.max_size);
    }
  }

  av_packet_free(&pkt);
}

/* Called from client's read thread when PACKET_STATE reports a codec change.
   Setting running=0 causes read_loop to exit after the current packet, which
   the idle loop below detects and converts to PLAYER_STATE_EOF — triggering
   Python reopen() to reinitialize the decoder with the new codec. */
static void on_client_codec_change(void *user_data, int new_codec_id) {
  Player *is = (Player *)user_data;
  av_log(NULL, AV_LOG_DEBUG,
         "[ahihi] codec changed to %d — stopping client read loop\n", new_codec_id);
  ClientSource *src = (ClientSource *)is->client_source;
  if (src) src->client.running = 0;
}

int client_source_read_thread(void *arg) {
  Player *is = (Player *)arg;
  char ip[64], id[64];
  uint16_t port;
  int index;

  if (player_parse_url(is->filename, ip, sizeof(ip), &port, id, sizeof(id),
                    &index) != 0) {
    player_report_error(is, AVERROR(EINVAL), "Bad ahihi:// URL: %s",
                           is->filename);
    return 0;
  }

  ClientSource *src = (ClientSource *)av_mallocz(sizeof(ClientSource));
  if (!src) {
    player_report_error(is, AVERROR(ENOMEM), "client source alloc failed");
    return 0;
  }
  src->audio_desc_index = -1; /* no audio until describe says otherwise */
  src->client.url = is->filename;
  is->client_source = src;

  /* client_connect also performs describe and parses is->client.describe. */
  if (client_connect(&src->client, ip, port, id, index) != 0) {
    player_report_error(is, AVERROR(EIO), "client_connect failed: %s:%u",
                           ip, port);
    return 0;
  }

  /* Find first video and first audio stream in describe. */
  DescribeStreamInfo *v = NULL, *a = NULL;
  if (src->client.describe) {
    for (int i = 0; i < src->client.describe->count; ++i) {
      DescribeStreamInfo *s = &src->client.describe->streams[i];
      if (!v && s->media_type == DESC_MEDIA_VIDEO) {
        v = s;
        src->video_desc_index = i;
      }
      if (!a && s->media_type == DESC_MEDIA_AUDIO) {
        a = s;
        src->audio_desc_index = i;
      }
    }
  }
  if (!v) {
    player_report_error(is, AVERROR(EINVAL),
                           "describe returned no video stream");
    return 0;
  }
  if (v->codec_id <= 0) v->codec_id = src->client.codec_id; /* legacy fallback */

  av_log(NULL, AV_LOG_DEBUG,
         "[ahihi] describe: video idx=%d codec=%d, audio idx=%d codec=%d rate=%d\n",
         src->video_desc_index, v->codec_id,
         src->audio_desc_index, a ? a->codec_id : -1, a ? a->sample_rate : 0);
  /* Every stream the server described, as parsed: shows which fields it
   * sends (0 / -1 / -99 = absent). frame_rate is what the GPU allocator costs
   * the stream with; without it the stream is costed at 30 fps. */
  for (int i = 0; i < src->client.describe->count; ++i) {
    const DescribeStreamInfo *s = &src->client.describe->streams[i];
    av_log(NULL, AV_LOG_INFO,
           "[ahihi] describe stream=%d/%d index=%d type=%d codec=%d profile=%d level=%d "
           "bit_rate=%lld timebase=%d/%d frame_rate=%d/%d fps=%.3f %dx%d pix_fmt=%d "
           "sample_rate=%d channels=%d sample_fmt=%d frame_size=%d extradata=%d url=%s\n",
           i, src->client.describe->count, s->index, s->media_type, s->codec_id, s->profile,
           s->level, (long long)s->bit_rate, s->tb_num, s->tb_den, s->fr_num, s->fr_den, s->fps,
           s->width, s->height, s->pix_fmt, s->sample_rate, s->channels, s->sample_fmt,
           s->frame_size, s->extradata_size, is->filename ? is->filename : "(none)");
  }

  if (build_format_ctx(is, v, a) < 0) {
    player_report_error(is, AVERROR(ENOMEM), "synthetic ctx build failed");
    return 0;
  }

  is->realtime = 1;
  is->max_frame_duration = 0.2;
  is->live_edge = 0;  /* new connection: fast-forward its startup backlog */

  if (stream_component_open(is, is->video_stream) < 0) {
    player_report_error(is, AVERROR(EINVAL), "failed to open video decoder");
    return 0;
  }

  /* Open audio decoder — non-fatal if it fails. */
  if (is->audio_stream >= 0) {
    if (stream_component_open(is, is->audio_stream) < 0) {
      av_log(NULL, AV_LOG_WARNING,
             "[ahihi] failed to open audio decoder — continuing without audio url=%s\n",
             is->filename ? is->filename : "(none)");
      is->audio_stream = -1;
      src->audio_desc_index = -1;
    }
  }

  /* Wire the data callback, then ask the server to start streaming. */
  src->client.user_data        = is;
  src->client.data_cb          = on_client_data;
  src->client.codec_change_cb  = on_client_codec_change;

  char *play_res = client_play(&src->client);
  if (play_res)
    free(play_res);
  else
    av_log(NULL, AV_LOG_WARNING,
           "[ahihi] no response to play command (server may still stream) url=%s\n",
           is->filename ? is->filename : "(none)");

  player_set_state(is, PLAYER_STATE_PLAYING);
  is->last_read_time = av_gettime_relative();

  /* Idle loop: packets arrive via on_client_data on the client's read thread.
   * Here we only watch for abort and disconnect. */
  for (;;) {
    if (is->abort_request || is->read_abort_request) break;
    if (!src->client.running) {
      av_log(NULL, AV_LOG_WARNING, "[ahihi] client disconnected url=%s\n",
             is->filename ? is->filename : "(none)");
      player_set_state(is, PLAYER_STATE_EOF);
      break;
    }
    ffp_mutex_lock(is->wait_mutex);
    ffp_cond_wait_timeout(is->continue_read_thread, is->wait_mutex, 100);
    ffp_mutex_unlock(is->wait_mutex);
  }
  return 0;
}

void client_source_close(Player *is) {
  ClientSource *src = (ClientSource *)is->client_source;
  if (src) {
    /* Teardown safety: callers (stream_close) set is->abort_request and
     * packet_queue_abort(&is->videoq / &is->audioq) BEFORE calling this, so
     * any in-flight on_client_data returns early. client_disconnect() then
     * joins the client read thread, guaranteeing no callback runs past this
     * point; only then is the synthetic format context freed. */
    src->client.data_cb = NULL;
    client_disconnect(&src->client);
    av_freep(&is->client_source); /* frees src and nulls the field */
  }
  if (is->ic) {
    avformat_free_context(is->ic); /* synthetic: NOT avformat_close_input */
    is->ic = NULL;
  }
}
