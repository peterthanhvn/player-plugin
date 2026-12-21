#include "player_sync.h"
#include "player_stream.h"


#include "player_private.h"
#include "gpu_allocator.h"
#include "load_control_config.h"
#include <libavutil/log.h>
#include <math.h>

/* Cho lower_own_priority() */
#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
/* ============================================================================
 * FILTER GRAPH CONFIGURATION
 * ============================================================================
 */

double get_rotation(const int32_t *displaymatrix) {
  double theta = 0;
  if (displaymatrix)
    theta = -round(av_display_rotation_get(displaymatrix));

  theta -= 360 * floor(theta / 360 + 0.9 / 360);

  if (fabs(theta - 90 * round(theta / 90)) > 2)
    av_log(
        NULL, AV_LOG_WARNING,
        "Odd rotation angle.\n"
        "If you want to help, upload a sample "
        "of this file to https://streams.videolan.org/upload/ "
        "and contact the ffmpeg-devel mailing list. (ffmpeg-devel@ffmpeg.org)");

  return theta;
}

int configure_filtergraph(AVFilterGraph *graph, const char *filtergraph,
                          AVFilterContext *source_ctx,
                          AVFilterContext *sink_ctx) {
  int ret, i;
  int nb_filters = graph->nb_filters;
  AVFilterInOut *outputs = NULL, *inputs = NULL;

  if (filtergraph) {
    outputs = avfilter_inout_alloc();
    inputs = avfilter_inout_alloc();
    if (!outputs || !inputs) {
      ret = AVERROR(ENOMEM);
      goto fail;
    }

    outputs->name = av_strdup("in");
    outputs->filter_ctx = source_ctx;
    outputs->pad_idx = 0;
    outputs->next = NULL;

    inputs->name = av_strdup("out");
    inputs->filter_ctx = sink_ctx;
    inputs->pad_idx = 0;
    inputs->next = NULL;

    if ((ret = avfilter_graph_parse_ptr(graph, filtergraph, &inputs, &outputs,
                                        NULL)) < 0)
      goto fail;
  } else {
    if ((ret = avfilter_link(source_ctx, 0, sink_ctx, 0)) < 0)
      goto fail;
  }

  for (i = 0; i < graph->nb_filters - nb_filters; i++)
    FFSWAP(AVFilterContext *, graph->filters[i],
           graph->filters[i + nb_filters]);

  ret = avfilter_graph_config(graph, NULL);
fail:
  avfilter_inout_free(&outputs);
  avfilter_inout_free(&inputs);
  return ret;
}

int configure_video_filters(AVFilterGraph *graph, Player *is,
                            const char *vfilters, AVFrame *frame) {
  char buffersrc_args[256];
  int ret;
  AVFilterContext *filt_src = NULL, *filt_out = NULL, *last_filter = NULL;
  AVCodecParameters *codecpar = is->video_st->codecpar;
  AVRational fr = av_guess_frame_rate(is->ic, is->video_st, NULL);
  AVBufferSrcParameters *par = av_buffersrc_parameters_alloc();

  if (!par)
    return AVERROR(ENOMEM);

  graph->nb_threads = is->config.filter_nbthreads;

  snprintf(buffersrc_args, sizeof(buffersrc_args),
           "video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d",
           frame->width, frame->height, frame->format,
           is->video_st->time_base.num, is->video_st->time_base.den,
           codecpar->sample_aspect_ratio.num,
           FFMAX(codecpar->sample_aspect_ratio.den, 1));
  if (fr.num && fr.den)
    av_strlcatf(buffersrc_args, sizeof(buffersrc_args), ":frame_rate=%d/%d",
                fr.num, fr.den);

  if ((ret = avfilter_graph_create_filter(
           &filt_src, avfilter_get_by_name("buffer"), "ffplay_buffer",
           buffersrc_args, NULL, graph)) < 0)
    goto fail;
  par->hw_frames_ctx = frame->hw_frames_ctx;
  par->color_space = frame->colorspace;
  par->color_range = frame->color_range;
  ret = av_buffersrc_parameters_set(filt_src, par);
  if (ret < 0)
    goto fail;

  ret = avfilter_graph_create_filter(&filt_out,
                                     avfilter_get_by_name("buffersink"),
                                     "ffplay_buffersink", NULL, NULL, graph);
  if (ret < 0)
    goto fail;

  if (is->config.output_format > 0) {
    enum AVPixelFormat target_fmt;
    switch (is->config.output_format) {
    case PLAYER_PIX_FMT_NV12:
      target_fmt = AV_PIX_FMT_NV12;
      break;
    case PLAYER_PIX_FMT_RGB24:
      target_fmt = AV_PIX_FMT_RGB24;
      break;
    case PLAYER_PIX_FMT_RGBA:
      target_fmt = AV_PIX_FMT_RGBA;
      break;
    case PLAYER_PIX_FMT_BGRA:
      target_fmt = AV_PIX_FMT_BGRA;
      break;
    default:
      target_fmt = AV_PIX_FMT_NONE; /* no restriction */
      break;
    }
    if (target_fmt != AV_PIX_FMT_NONE) {
      const enum AVPixelFormat pix_fmts[] = {target_fmt, AV_PIX_FMT_NONE};
      if ((ret = av_opt_set_int_list(filt_out, "pix_fmts", pix_fmts,
                                     AV_PIX_FMT_NONE, AV_OPT_SEARCH_CHILDREN)) <
          0)
        goto fail;
    }
  } else if (!(frame->format == AV_PIX_FMT_D3D11 &&
               player_get_decode_backend(is) == PLAYER_DECODE_D3D11VA_QT)) {
    /* VideoItem supports these two CPU layouts. Constrain unusual software
     * outputs (notably 10-bit YUV) inside video_thread, never on the GUI or
     * render thread. Native Qt-device D3D11 frames bypass this conversion. */
    const enum AVPixelFormat render_formats[] = {
        AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12, AV_PIX_FMT_NONE};
    if ((ret = av_opt_set_int_list(filt_out, "pix_fmts", render_formats,
                                   AV_PIX_FMT_NONE,
                                   AV_OPT_SEARCH_CHILDREN)) < 0)
      goto fail;
  }

  last_filter = filt_out;

#define INSERT_FILT(name, arg)                                                 \
  do {                                                                         \
    AVFilterContext *filt_ctx;                                                 \
                                                                               \
    ret = avfilter_graph_create_filter(&filt_ctx, avfilter_get_by_name(name),  \
                                       "ffplay_" name, arg, NULL, graph);      \
    if (ret < 0)                                                               \
      goto fail;                                                               \
                                                                               \
    ret = avfilter_link(filt_ctx, 0, last_filter, 0);                          \
    if (ret < 0)                                                               \
      goto fail;                                                               \
                                                                               \
    last_filter = filt_ctx;                                                    \
  } while (0)

  if (is->config.autorotate) {
    double theta = 0.0;
    int32_t *displaymatrix = NULL;
    AVFrameSideData *sd =
        av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX);
    if (sd)
      displaymatrix = (int32_t *)sd->data;
    if (!displaymatrix) {
      const AVPacketSideData *psd =
          av_packet_side_data_get(is->video_st->codecpar->coded_side_data,
                                  is->video_st->codecpar->nb_coded_side_data,
                                  AV_PKT_DATA_DISPLAYMATRIX);
      if (psd)
        displaymatrix = (int32_t *)psd->data;
    }
    theta = get_rotation(displaymatrix);

    if (fabs(theta - 90) < 1.0) {
      INSERT_FILT("transpose", "clock");
    } else if (fabs(theta - 180) < 1.0) {
      INSERT_FILT("hflip", NULL);
      INSERT_FILT("vflip", NULL);
    } else if (fabs(theta - 270) < 1.0) {
      INSERT_FILT("transpose", "cclock");
    } else if (fabs(theta) > 1.0) {
      char rotate_buf[64];
      snprintf(rotate_buf, sizeof(rotate_buf), "%f*PI/180", theta);
      INSERT_FILT("rotate", rotate_buf);
    }
  }

  if ((ret = configure_filtergraph(graph, vfilters, filt_src, last_filter)) < 0)
    goto fail;

  is->in_video_filter = filt_src;
  is->out_video_filter = filt_out;

fail:
  av_freep(&par);
  return ret;
}

int configure_audio_filters(Player *is, const char *afilters,
                            int force_output_format) {
  static const enum AVSampleFormat sample_fmts[] = {AV_SAMPLE_FMT_S16,
                                                    AV_SAMPLE_FMT_NONE};
  int sample_rates[2] = {0, -1};
  AVFilterContext *filt_asrc = NULL, *filt_asink = NULL;
  char aresample_swr_opts[512] = "";
  AVBPrint bp;
  char asrc_args[256];
  int ret;

  avfilter_graph_free(&is->agraph);
  if (!(is->agraph = avfilter_graph_alloc()))
    return AVERROR(ENOMEM);
  is->agraph->nb_threads = is->config.filter_nbthreads;

  av_bprint_init(&bp, 0, AV_BPRINT_SIZE_AUTOMATIC);

  av_channel_layout_describe_bprint(&is->audio_filter_src.ch_layout, &bp);

  ret =
      snprintf(asrc_args, sizeof(asrc_args),
               "sample_rate=%d:sample_fmt=%s:time_base=%d/%d:channel_layout=%s",
               is->audio_filter_src.freq,
               av_get_sample_fmt_name(is->audio_filter_src.fmt), 1,
               is->audio_filter_src.freq, bp.str);

  ret = avfilter_graph_create_filter(
      &filt_asrc, avfilter_get_by_name("abuffer"), "ffplay_abuffer", asrc_args,
      NULL, is->agraph);
  if (ret < 0)
    goto end;

  ret = avfilter_graph_create_filter(
      &filt_asink, avfilter_get_by_name("abuffersink"), "ffplay_abuffersink",
      NULL, NULL, is->agraph);
  if (ret < 0)
    goto end;

  if ((ret = av_opt_set_int_list(filt_asink, "sample_fmts", sample_fmts,
                                 AV_SAMPLE_FMT_NONE, AV_OPT_SEARCH_CHILDREN)) <
      0)
    goto end;
  if ((ret = av_opt_set_int(filt_asink, "all_channel_counts", 1,
                            AV_OPT_SEARCH_CHILDREN)) < 0)
    goto end;

  if (force_output_format) {
    av_bprint_clear(&bp);
    av_channel_layout_describe_bprint(&is->audio_tgt.ch_layout, &bp);
    sample_rates[0] = is->audio_tgt.freq;
    if ((ret = av_opt_set_int(filt_asink, "all_channel_counts", 0,
                              AV_OPT_SEARCH_CHILDREN)) < 0)
      goto end;
    if ((ret = av_opt_set(filt_asink, "ch_layouts", bp.str,
                          AV_OPT_SEARCH_CHILDREN)) < 0)
      goto end;
    if ((ret = av_opt_set_int_list(filt_asink, "sample_rates", sample_rates, -1,
                                   AV_OPT_SEARCH_CHILDREN)) < 0)
      goto end;
  }

  if ((ret = configure_filtergraph(is->agraph, afilters, filt_asrc,
                                   filt_asink)) < 0)
    goto end;

  is->in_audio_filter = filt_asrc;
  is->out_audio_filter = filt_asink;

end:
  if (ret < 0)
    avfilter_graph_free(&is->agraph);
  av_bprint_finalize(&bp, NULL);

  return ret;
}

static double compute_target_delay(double delay, Player *is) {
  double sync_threshold, diff = 0;

  if (get_master_sync_type(is) != AV_SYNC_VIDEO_MASTER) {
    diff = get_clock(&is->vidclk) - get_master_clock(is);
    sync_threshold =
        FFMAX(AV_SYNC_THRESHOLD_MIN, FFMIN(AV_SYNC_THRESHOLD_MAX, delay));
    if (!isnan(diff) && fabs(diff) < is->max_frame_duration) {
      if (diff <= -sync_threshold)
        delay = FFMAX(0, delay + diff);
      else if (diff >= sync_threshold && delay > AV_SYNC_FRAMEDUP_THRESHOLD)
        delay = delay + diff;
      else if (diff >= sync_threshold)
        delay = 2 * delay;
    }
  }

  return delay;
}

static double vp_duration(Player *is, Frame *vp, Frame *nextvp) {
  if (vp->serial == nextvp->serial) {
    double duration = nextvp->pts - vp->pts;
    if (isnan(duration) || duration <= 0 || duration > is->max_frame_duration)
      return vp->duration;
    else
      return duration;
  } else {
    return 0.0;
  }
}

static void update_video_pts(Player *is, double pts, int serial) {
  set_clock(&is->vidclk, pts, serial);
  sync_clock_to_slave(&is->extclk, &is->vidclk);
  /* Moc de biet vidclk con "tuoi" hay dang ngoai suy chay khong. Doc o
   * get_video_frame(): framedrop chi duoc vut khi moc nay con moi. */
  is->vidclk_set_us = av_gettime_relative();
}

static void deliver_video_frame(Player *is, Frame *vp) {
  /* process_thread is the single publisher: the renderer sees only the frame
   * selected by the PTS scheduler, never every frame produced by decode. A
   * due frame replaces one the renderer has not taken yet (latest wins). */
  const int passthrough = vp->frame->format == AV_PIX_FMT_D3D11;
  if (!frame_slot_should_publish(&is->frame_slot, passthrough))
    return;

  AVFrame *output = output_scaler_process(&is->output_scaler, vp->frame);
  if (!output)
    return;
  const int published = frame_slot_publish(&is->frame_slot, output, vp->pts,
                                           vp->duration,
                                           player_get_duration(is));
  if (published < 0)
    return;
  stats_displayed(&is->stats);
  if (published > 0)
    stats_superseded(&is->stats);

  // if (is->video_callback) {
  //   PlayerVideoFrame frame;
  //   PlayerFrameRef frame_ref;
  //   frame.data[0] = vp->frame->data[0];
  //   frame.data[1] = vp->frame->data[1];
  //   frame.data[2] = vp->frame->data[2];
  //   frame.data[3] = vp->frame->data[3];
  //   frame.linesize[0] = vp->frame->linesize[0];
  //   frame.linesize[1] = vp->frame->linesize[1];
  //   frame.linesize[2] = vp->frame->linesize[2];
  //   frame.linesize[3] = vp->frame->linesize[3];
  //   frame.width = vp->width;
  //   frame.height = vp->height;
  //   frame.format = vp->format;
  //   frame.pts = vp->pts;
  //   frame.duration = vp->duration;
  //   frame.pos = vp->pos;

  //   frame_ref.data[0] = vp->frame->data[0];
  //   frame_ref.data[1] = vp->frame->data[1];
  //   frame_ref.data[2] = vp->frame->data[2];
  //   frame_ref.data[3] = vp->frame->data[3];
  //   frame_ref.linesize[0] = vp->frame->linesize[0];
  //   frame_ref.linesize[1] = vp->frame->linesize[1];
  //   frame_ref.linesize[2] = vp->frame->linesize[2];
  //   frame_ref.linesize[3] = vp->frame->linesize[3];
  //   frame_ref.width = vp->width;
  //   frame_ref.height = vp->height;
  //   frame_ref.format = vp->format;
  //   frame_ref.pts = vp->pts;
  //   frame_ref.duration = vp->duration;
  //   frame_ref.total_duration = player_get_duration(is); /* media length (0/neg if live) */
  //   frame_ref.valid = 1;

  //   if (vp->enqueue_ts > 0) {
  //     int64_t pipeline_ms = (av_gettime_relative() - vp->enqueue_ts) / 1000;
  //     if (pipeline_ms > 700 || atomic_load(&is->stats.displayed) % 30 == 0)
  //       av_log(NULL, AV_LOG_DEBUG,
  //              "[LAT] url=%-40.40s enqueue→display=%lldms pictq=%d vq=%d\n",
  //              is->filename ? is->filename : "?",
  //              (long long)pipeline_ms, is->pictq.size, is->videoq.nb_packets);
  //   }

  //   int64_t cb_t0 = av_gettime_relative();
  //   is->video_callback(is->video_callback_data, &frame_ref);
  //   int64_t cb_ms = (av_gettime_relative() - cb_t0) / 1000;
  //   if (cb_ms > 20) {
  //     av_log(NULL, AV_LOG_DEBUG,
  //            "[CB] url=%-40.40s callback=%lldms pictq=%d vq=%d\n",
  //            is->filename ? is->filename : "?",
  //            (long long)cb_ms, is->pictq.size, is->videoq.nb_packets);
  //   }
  //   stats_displayed(&is->stats);
  // }
}

void video_refresh(Player *is, double *remaining_time) {
  double time;

  if (!is->paused && get_master_sync_type(is) == AV_SYNC_EXTERNAL_CLOCK &&
      is->realtime)
    check_external_clock_speed(is);

  if (is->video_st) {
    /* The output changed (size or Zoom Detail view): show it now rather than
     * with the next frame, which may be far away — paused, waiting for a
     * keyframe after a decoder switch, or a stalled source. */
    if (player_atomic_exchange(&is->output_refresh_requested, 0))
      is->force_refresh = 1;
  retry:
    if (frame_queue_nb_remaining(&is->pictq) == 0) {
      av_log(NULL, AV_LOG_DEBUG, "video_refresh: no picture in queue\n");
      /* No new picture; the last shown one is still held by the queue. */
      if (is->force_refresh && is->pictq.rindex_shown)
        deliver_video_frame(is, frame_queue_peek_last(&is->pictq));
    } else {
      double last_duration, duration, delay;
      Frame *vp, *lastvp;

      /* dequeue the picture */
      lastvp = frame_queue_peek_last(&is->pictq);
      vp = frame_queue_peek(&is->pictq);

      if (vp->serial != is->videoq.serial) {
        frame_queue_next(&is->pictq);
        goto retry;
      }

      if (lastvp->serial != vp->serial)
        is->frame_timer = av_gettime_relative() / 1000000.0;

      if (is->paused)
        goto display;

      /* compute nominal last_duration */
      last_duration = vp_duration(is, lastvp, vp);
      /* ahihi:// client: latch live_edge when the one-shot boundary frame is
       * displayed. Before it, frames are startup backlog → fast-forward (no
       * pacing). The edge frame and everything after pace normally. */
      if (is->is_client_source && vp->live_edge && !is->live_edge)
        is->live_edge = 1;

      if (is->is_client_source && !is->live_edge) {
        /* Backlog: bypass PTS pacing. Display immediately and ask the process
         * loop to call us again with no sleep, draining the backlog at full
         * speed. frame_timer = now keeps the handoff to live pacing clean. */
        delay = 0;
        is->frame_timer = av_gettime_relative() / 1000000.0;
        *remaining_time = 0;
      } else {
        delay = compute_target_delay(last_duration, is);
        /* Scale delay by playback speed so frames are scheduled faster/slower */
        if (is->playback_speed > 0.0) {
          delay /= is->playback_speed;
        }

        /* Soft live-catchup for realtime client-source streams.
         *
         * Root cause: server ring buffer delivers packets at its own clock rate
         * (e.g. 140ms/frame) while camera PTS declares a slightly slower rate
         * (e.g. 142.87ms/frame).  The client displays at PTS rate, so vq grows
         * ~0.14 frame/sec until lag reaches ~2 s after ~1–2 minutes.
         *
         * Fix: when pipeline depth exceeds the realtime tolerance (700 ms),
         * shrink the display delay proportionally so process_thread consumes
         * pictq frames faster and video_thread drains the excess vq depth.
         * Speedup is graduated (0% at 700 ms → 30% at 2100 ms) so motion
         * does not appear to stutter.  Hysteresis (start >700 ms, stop <500 ms)
         * prevents toggling when pipeline hovers near the threshold.
         *
         * At max 30% speedup the display rate goes from 7 fps to ~10 fps,
         * draining 11 queued frames in ~4 seconds with no visual freeze. */
        if (is->realtime && is->is_client_source && is->live_edge &&
            vp->enqueue_ts > 0) {
          int64_t pipeline_ms = (av_gettime_relative() - vp->enqueue_ts) / 1000;
          if (pipeline_ms > 700) {
            if (!is->softcatch_active) {
              is->softcatch_active = 1;
              av_log(NULL, AV_LOG_DEBUG,
                     "[SOFTCATCH] START pipeline=%lldms vq=%d\n",
                     (long long)pipeline_ms, is->videoq.nb_packets);
            }
            double excess = FFMIN((double)(pipeline_ms - 700) / 1400.0, 1.0);
            delay *= (1.0 - excess * 0.15);  /* 0 %→ 30 % speedup */
            if (delay < 0.0) delay = 0.0;
          } else if (is->softcatch_active && pipeline_ms < 500) {
            is->softcatch_active = 0;
            av_log(NULL, AV_LOG_DEBUG,
                   "[SOFTCATCH] END pipeline=%lldms vq=%d\n",
                   (long long)pipeline_ms, is->videoq.nb_packets);
          }
        }
      }

      time = av_gettime_relative() / 1000000.0;
      if (time < is->frame_timer + delay) {
        double wait = is->frame_timer + delay - time;
        *remaining_time = FFMIN(wait, *remaining_time);
        if (wait > 0.040)
          av_log(NULL, AV_LOG_DEBUG,
                 "[VR] frame not due: wait=%.0fms delay=%.0fms pictq=%d vq=%d url=%.50s\n",
                 wait * 1000.0, delay * 1000.0,
                 is->pictq.size, is->videoq.nb_packets,
                 is->filename ? is->filename : "?");
        goto display;
      }

      is->frame_timer += delay;
      if (delay > 0 && time - is->frame_timer > AV_SYNC_THRESHOLD_MAX)
        is->frame_timer = time;

      ffp_mutex_lock(is->pictq.mutex);
      if (!isnan(vp->pts))
        update_video_pts(is, vp->pts, vp->serial);
      ffp_mutex_unlock(is->pictq.mutex);

      if (frame_queue_nb_remaining(&is->pictq) > 1) {
        Frame *nextvp = frame_queue_peek_next(&is->pictq);
        duration = vp_duration(is, vp, nextvp);
        if (!is->step &&
            (is->config.framedrop > 0 ||
             (is->config.framedrop &&
              get_master_sync_type(is) != AV_SYNC_VIDEO_MASTER)) &&
            time > is->frame_timer + duration) {
          stats_drop(&is->stats, STATS_DROP_LATE);
          frame_queue_next(&is->pictq);
          goto retry;
        }
      }

      frame_queue_next(&is->pictq);
      is->force_refresh = 1;

      {
        static int64_t last_advance_time = 0;
        int64_t now_us = av_gettime_relative();
        if (last_advance_time && atomic_load(&is->stats.displayed) % 30 == 0) {
          int64_t actual_interval_ms = (now_us - last_advance_time) / 1000 / 30;
          av_log(NULL, AV_LOG_DEBUG,
                 "[VR] url=%-35.35s avg_interval=%lldms pictq=%d vq=%d delay=%.0fms\n",
                 is->filename ? is->filename : "?",
                 (long long)actual_interval_ms,
                 is->pictq.size, is->videoq.nb_packets, delay * 1000.0);
        }
        last_advance_time = now_us;
      }

      if (is->step && !is->paused)
        is->paused = is->last_paused = 1;
    }
  display:
    /* display picture */
    if (is->force_refresh && is->pictq.rindex_shown) {
      deliver_video_frame(is, frame_queue_peek_last(&is->pictq));
    }
  }
  is->force_refresh = 0;
}

/* *decoded counts every picture out of the decoder (shown, dropped or
 * still in the readback ring): the saturated guard's decode rate. */
static int get_video_frame(Player *is, AVFrame *frame, uint64_t *decoded) {
  int got_picture;

  if (is->viddec.avctx) {
    if (is->accurate_seek_v_active) {
    //   /* Seek: skip non-reference frames to find target fast */
    //   is->viddec.avctx->skip_frame = AVDISCARD_NONREF;
    //   is->viddec.avctx->skip_loop_filter = AVDISCARD_ALL;
    // } else if (is->realtime && is->videoq.nb_packets > 30) {
    //   /* Fix 3 — Live catch-up tier 1: vq > 30 (~2.5s at 12fps).
    //    * Skip non-reference (B) frames so decoder consumes packets faster
    //    * without blocking video_thread as long in queue_picture. */
      is->viddec.avctx->skip_frame = AVDISCARD_NONREF;
      is->viddec.avctx->skip_loop_filter = AVDISCARD_ALL;
    } else {
      is->viddec.avctx->skip_frame = AVDISCARD_DEFAULT;
      is->viddec.avctx->skip_loop_filter = AVDISCARD_DEFAULT;
    }
  }

  int64_t start_time = av_gettime_relative();
  if ((got_picture = decoder_decode_frame(&is->viddec, frame, NULL)) < 0)
    return -1;
  if (got_picture)
    ++*decoded;

  /* End of stream (decoder_decode_frame returns 0 once with finished set):
   * the secondary readback ring still holds the last frame; emit it. */
  int drained = 0;
  if (!got_picture && is->viddec.finished == is->viddec.pkt_serial) {
    AVFrame *last = NULL;
    if (hw_decoder_drain(is->hw_decoder, &last) > 0 && last) {
      av_frame_unref(frame);
      av_frame_move_ref(frame, last);
      got_picture = drained = 1;
    }
  }

  if (got_picture) {
    AVFrame *resolved = NULL;
    int native_nv12 = 0;
    int download_w = 0, download_h = 0;
    int resolve_ret = 0;
    if (!drained) {
      if (frame->format == AV_PIX_FMT_D3D11)
        output_scaler_download_size(&is->output_scaler, frame->width,
                                    frame->height, &download_w, &download_h);
      /* A frame of another packet serial never leaves the readback ring. */
      hw_decoder_set_serial(is->hw_decoder, is->viddec.pkt_serial);
      resolve_ret = hw_decoder_resolve_frame(is->hw_decoder, frame, &resolved,
                                             &native_nv12, download_w, download_h);
    } else {
      resolved = frame;
    }
    /* EAGAIN: secondary readback ring warming up (one frame late); EINVAL: a
     * GPU frame that must not reach Qt. Drop this frame, keep decoding. */
    if (resolve_ret == AVERROR(EAGAIN) || resolve_ret == AVERROR(EINVAL)) {
      av_frame_unref(frame);
      return 0;
    }
    /* d3d11va-shared session on a lost device (TDR, driver reset): drop the
     * frame and keep the thread; video_thread moves the stream to software
     * (lost_gpu_step). Any other failure (a Qt-device download) ends the
     * thread as before. */
    if (resolve_ret < 0 && hw_decoder_device_error(is->hw_decoder)) {
      av_frame_unref(frame);
      return 0;
    }
    if (resolve_ret < 0)
      return resolve_ret;
    if (resolved != frame) {
      av_frame_unref(frame);
      av_frame_move_ref(frame, resolved);
    }

    double dpts = NAN;

    if (frame->pts != AV_NOPTS_VALUE)
      dpts = av_q2d(is->video_st->time_base) * frame->pts;

    if (is->accurate_seek_v_active && !isnan(dpts)) {
      if (dpts < is->seek_target_time - 0.05) {
        av_frame_unref(frame);
        return 0;
      } else {
        is->accurate_seek_v_active = 0;
      }
    }

    frame->sample_aspect_ratio =
        av_guess_sample_aspect_ratio(is->ic, is->video_st, frame);

    /* Moc so sanh phai con "tuoi" thi framedrop moi duoc phep vut.
     *
     * get_master_clock() -> get_clock(&vidclk) = pts_drift + time, tuc no
     * NGOAI SUY theo gio thuc; con vidclk chi duoc set lai khi mot frame THAT
     * SU hien ra (update_video_pts). Neu lau roi khong frame nao hien thi moc
     * nay da chay truoc noi dung va khong con bang chung nao chong do: moi
     * frame se bi do la tre => vut => cang khong co gi hien => moc cang chay
     * xa. Moc chi co the duoc day tien boi chinh nhung frame dang bi vut.
     *
     * Nen: chi tin vidclk khi no vua duoc set gan day.
     *   - Tut hau NHAT THOI (giat mang, cum frame nang, sau seek): frame van
     *     dang hien deu => moc tuoi => framedrop chay dung nhu thiet ke, vut
     *     vai frame roi duoi kip.
     *   - Tut hau THUONG TRUC (20 luong 4K60): khong gi hien duoc => moc thiu
     *     => framedrop tu tat => frame chay lai => moc tuoi lai => framedrop
     *     tu bat lai. Tu dieu chinh, khong can nguoi chinh tay.
     *
     * Viec vut bot tai khi qua tai thuong truc thuoc ve tang packet
     * (VIDEOQ_MAX_PACKETS) — bo GOP truoc khi decode thi re hon nhieu. */
    int64_t fd_now = av_gettime_relative();
    int clock_fresh = is->vidclk_set_us != 0 &&
                      (fd_now - is->vidclk_set_us) < FRAMEDROP_CLOCK_STALE_US;

    if (clock_fresh &&
        (is->config.framedrop > 0 ||
         (is->config.framedrop &&
          get_master_sync_type(is) != AV_SYNC_VIDEO_MASTER))) {
      if (frame->pts != AV_NOPTS_VALUE) {
        double diff = dpts - get_master_clock(is);
        if (!isnan(diff) && fabs(diff) < AV_NOSYNC_THRESHOLD &&
            diff - is->frame_last_filter_delay < 0 &&
            is->viddec.pkt_serial == is->vidclk.serial &&
            is->videoq.nb_packets) {
          stats_drop(&is->stats, STATS_DROP_EARLY);
          av_frame_unref(frame);
          got_picture = 0;
        }
      }
    }
  }

  return got_picture;
}

static int queue_picture(Player *is, AVFrame *src_frame, double pts,
                         double duration, int64_t pos, int serial, int live_edge) {
  Frame *vp;
  int pictq_before = is->pictq.size;
  int64_t t_qp = av_gettime_relative();
  if (!(vp = frame_queue_peek_writable(&is->pictq)))
    return -1;
  int64_t wait_ms = (av_gettime_relative() - t_qp) / 1000;
  if (wait_ms > 10)
    av_log(NULL, AV_LOG_DEBUG,
           "[QP] pictq full(%d/%d) blocked=%lldms vq=%d url=%.50s\n",
           pictq_before, is->pictq.max_size, (long long)wait_ms,
           is->videoq.nb_packets, is->filename ? is->filename : "?");

  vp->sar = src_frame->sample_aspect_ratio;
  vp->uploaded = 0;

  vp->width = src_frame->width;
  vp->height = src_frame->height;
  vp->format = src_frame->format;

  vp->pts = pts;
  vp->duration = duration;
  vp->pos = pos;
  vp->serial = serial;
  vp->live_edge = live_edge;

  if (src_frame->opaque_ref) {
    FrameData *fd = (FrameData *)src_frame->opaque_ref->data;
    vp->enqueue_ts = fd->enqueue_ts;
  } else {
    vp->enqueue_ts = 0;
  }

  av_frame_move_ref(vp->frame, src_frame);
  frame_queue_push(&is->pictq);
  stats_decoded(&is->stats, 1);
  return 0;
}

/* Ha uu tien thread decode xuong duoi thread tao ra player.
 *
 * Voi nhieu luong mo cung luc, so thread decode vuot so core; o cung muc uu
 * tien chung tranh CPU truc tiep voi UI thread cua ung dung — nguoi dung thay
 * la giao dien khuc chu khong phai video cham. Decode la viec throughput, bi
 * preempt thi khong sao; UI thi co.
 *
 * player-sample lam dung viec nay (lower_own_priority) va do la mot phan ly do
 * no "nhe" hon khi chay 20 luong. Best-effort — that bai thi bo qua. */
static void lower_own_priority(void) {
#if defined(_WIN32)
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
  /* nice tren Linux la per-thread nhung chi khi goi dung tid — truyen 0 se
   * renice ca process, ke ca UI. */
  (void)setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
}

/* ---- Saturated guard and lost-GPU fallback (spec 5.5, 5.7) -------------- */

#ifdef PLAYER_STATIC
/* Test hook: > 0 scales the decoded fps the saturated guard sees and treats
 * the window as decoder-bound (as a GPU that cannot keep up would be). */
static volatile double debug_saturation_ratio;
void player_debug_saturation_input(double decoded_ratio) {
  debug_saturation_ratio = decoded_ratio > 0 ? decoded_ratio : 0;
}
#endif

/* Share of a window the decoder may spend blocked on a full picture queue
 * and still count as the bottleneck. */
#define GPU_HEALTH_OUTPUT_WAIT_SHARE 0.10

/* Per video_thread state. */
typedef struct GpuHealth {
  GaSatWindow window;
  int64_t start;          /* start of the current 1 s window, 0 = none */
  uint64_t decoded;       /* decoded counter at the window start */
  uint64_t input_waits;   /* viddec.input_waits at the window start */
  uint64_t arrived;       /* videoq.put_count at the window start */
  int empty_seen;         /* the queue was empty at an iteration this window */
  int64_t output_wait_us; /* time blocked on the picture queue this window */
  int adapter;            /* GPU of the window */
  int serial;             /* packet serial of the window (a seek restarts it) */
  GaRateWindow rate;      /* measured arrival rate of a live stream (reprice) */
  int64_t fallback_next;  /* next software-fallback attempt, 0 = now */
  int fallback_logged;
} GpuHealth;

static uint64_t videoq_put_count(Player *is) {
  ffp_mutex_lock(is->videoq.mutex);
  uint64_t n = is->videoq.put_count;
  ffp_mutex_unlock(is->videoq.mutex);
  return n;
}

static void gpu_health_restart(Player *is, GpuHealth *h, int64_t now, uint64_t decoded,
                               int adapter, int serial) {
  memset(&h->window, 0, sizeof(h->window));
  memset(&h->rate, 0, sizeof(h->rate)); /* new session or seek: measure again */
  h->start = now;
  h->decoded = decoded;
  h->input_waits = is->viddec.input_waits;
  h->arrived = videoq_put_count(is);
  h->empty_seen = 0;
  h->output_wait_us = 0;
  h->adapter = adapter;
  h->serial = serial;
}

/* Once per second for a GPU stream: decoded fps of the last window vs the
 * reference rate (ga_saturation_step). A window counts only when the
 * decoder was the bottleneck all along: the packet queue never ran empty,
 * the decoder never waited for a packet, and it barely waited on the
 * picture queue. Live sources also measure the arrival rate (an undeclared
 * rate is never taken as 30). 5 s behind -> the adapter is flagged saturated
 * (no new stream; this one is not moved). Pause, step, a seek (including
 * accurate seek), a backend change or a blocked window (> 3 s) restart the
 * count. Called once per loop iteration. */
static void gpu_health_step(Player *is, GpuHealth *h, uint64_t decoded,
                            double source_fps, int64_t now) {
  const int adapter = hw_decoder_device_error(is->hw_decoder)
                          ? -1 : hw_decoder_adapter(is->hw_decoder);
  const int serial = is->viddec.pkt_serial;
  if (adapter < 0 || is->paused || is->step || is->accurate_seek_v_active) {
    h->start = 0;
    return;
  }
  if (!h->start || adapter != h->adapter || serial != h->serial) {
    gpu_health_restart(is, h, now, decoded, adapter, serial);
    return;
  }
  if (is->videoq.nb_packets == 0)
    h->empty_seen = 1;
  const int64_t elapsed = now - h->start;
  if (elapsed < 1000)
    return;
  if (elapsed > 3000) { /* the thread waited (input, pause edge): not a sample */
    gpu_health_restart(is, h, now, decoded, adapter, serial);
    return;
  }
  GaSatSample sample;
  sample.decoded_fps = (double)(decoded - h->decoded) * 1000.0 / (double)elapsed;
  /* The decode target follows the playback speed. */
  const double speed = is->playback_speed > 0 ? is->playback_speed : 1.0;
  sample.source_fps = source_fps > 0 && source_fps <= 240 ? source_fps * speed : 0;
  const uint64_t arrived = videoq_put_count(is);
  /* Files: the reader is throttled by the queue, so arrival follows the
   * decoder; only live sources have an independent arrival rate. */
  sample.arrival_fps = is->realtime || is->is_client_source
                           ? (double)(arrived - h->arrived) * 1000.0 / (double)elapsed
                           : -1;
  sample.starved = h->empty_seen || is->videoq.nb_packets == 0 ||
                   is->viddec.input_waits != h->input_waits ||
                   h->output_wait_us > (int64_t)(GPU_HEALTH_OUTPUT_WAIT_SHARE * elapsed * 1000);
#ifdef PLAYER_STATIC
  if (debug_saturation_ratio > 0) {
    sample.decoded_fps *= debug_saturation_ratio;
    sample.starved = 0;
  }
#endif
  h->start = now;
  h->decoded = decoded;
  h->input_waits = is->viddec.input_waits;
  h->arrived = arrived;
  h->empty_seen = 0;
  h->output_wait_us = 0;
  /* Live streams are costed at open from a declared rate (ahihi:// declares
   * none: 30); once the arrival rate is stable, the session's allocator cost
   * follows it, so later streams see the real room on this GPU. */
  double measured = 0;
  if (sample.arrival_fps > 0 && speed == 1.0 &&
      ga_rate_step(&h->rate, sample.arrival_fps, hw_decoder_costed_fps(is->hw_decoder), &measured))
    hw_decoder_reprice(is->hw_decoder, measured, is->video_st->codecpar->width,
                       is->video_st->codecpar->height, is->filename);
  if (ga_saturation_step(&h->window, &sample, now))
    hw_decoder_mark_saturated(is->hw_decoder, is->filename);
}

/* The d3d11va-shared device of this stream is lost: reopen in software,
 * retried at most every GPU_DEVICE_ERROR_RETRY_MS on failure. */
static void lost_gpu_step(Player *is, GpuHealth *h, int64_t now) {
  if (!hw_decoder_device_error(is->hw_decoder) || now < h->fallback_next)
    return;
  int result = player_fallback_to_software(is);
  if (result >= 0) {
    h->fallback_next = 0;
    h->fallback_logged = 0;
    h->start = 0;
    return;
  }
  h->fallback_next = now + GPU_DEVICE_ERROR_RETRY_MS;
  if (!h->fallback_logged) {
    h->fallback_logged = 1;
    char text[96];
    av_strerror(result, text, sizeof(text));
    av_log(NULL, AV_LOG_WARNING,
           "[hwdecode] software fallback failed: %s url=%s; retrying every %d ms\n",
           text, is->filename ? is->filename : "(none)", GPU_DEVICE_ERROR_RETRY_MS);
  }
}

int video_thread(void *arg) {
  Player *is = arg;
  AVFrame *frame = av_frame_alloc();
  double pts;
  double duration;
  int ret;
  AVRational tb = is->video_st->time_base;
  AVRational frame_rate = av_guess_frame_rate(is->ic, is->video_st, NULL);

  AVFilterGraph *graph = NULL;
  AVFilterContext *filt_out = NULL, *filt_in = NULL;
  int last_w = 0;
  int last_h = 0;
  enum AVPixelFormat last_format = -2;
  int last_serial = -1;
  int last_vfilter_idx = 0;
  /* Source rate for the saturated guard (the filter rate may differ). */
  const AVRational guessed_rate = frame_rate;
  const double source_fps =
      guessed_rate.num > 0 && guessed_rate.den > 0 ? av_q2d(guessed_rate) : 0;
  GpuHealth health;
  memset(&health, 0, sizeof(health));
  uint64_t decoded = 0;

  if (!frame)
    return AVERROR(ENOMEM);

  lower_own_priority();

  for (;;) {
    int64_t iter_start = av_gettime_relative();
    {
      const int64_t now = player_tick_ms();
      lost_gpu_step(is, &health, now);
      gpu_health_step(is, &health, decoded, source_fps, now);
    }

    ret = get_video_frame(is, frame, &decoded);
    if (ret < 0)
      goto the_end;
    if (!ret)
      continue;
    if (atomic_load(&is->stats.enabled) && frame->width > 0 &&
        frame->height > 0) {
      is->stats_video_width = frame->width;
      is->stats_video_height = frame->height;
    }
    /* Capture per-frame metadata from the RAW decoded frame. opaque_ref does
     * NOT survive the filter graph (buffersrc->buffersink), so read the
     * live-edge marker and pkt_pos here, before av_buffersrc_add_frame. */
    int frame_live_edge = 0;
    int64_t frame_pkt_pos = -1;
    if (frame->opaque_ref) {
      FrameData *rfd = (FrameData *)frame->opaque_ref->data;
      frame_live_edge = rfd->live_edge;
      frame_pkt_pos = rfd->pkt_pos;
    }

    int64_t decode_end = av_gettime_relative();
    if (last_w != frame->width || last_h != frame->height ||
        last_format != frame->format || last_serial != is->viddec.pkt_serial ||
        last_vfilter_idx != is->vfilter_idx) {
      av_log(
          NULL, AV_LOG_DEBUG,
          "Video frame changed from size:%dx%d format:%s serial:%d to "
          "size:%dx%d format:%s serial:%d\n",
          last_w, last_h,
          (const char *)av_x_if_null(av_get_pix_fmt_name(last_format), "none"),
          last_serial, frame->width, frame->height,
          (const char *)av_x_if_null(av_get_pix_fmt_name(frame->format),
                                     "none"),
          is->viddec.pkt_serial);
      avfilter_graph_free(&graph);
      graph = avfilter_graph_alloc();
      if (!graph) {
        ret = AVERROR(ENOMEM);
        goto the_end;
      }
      graph->nb_threads = is->config.filter_nbthreads;
      char *vfilters_snapshot = player_get_video_filter(is);
      ret = configure_video_filters(graph, is, vfilters_snapshot, frame);
      av_free(vfilters_snapshot);
      if (ret < 0)
        goto the_end;
      filt_in = is->in_video_filter;
      filt_out = is->out_video_filter;
      last_w = frame->width;
      last_h = frame->height;
      last_format = frame->format;
      last_serial = is->viddec.pkt_serial;
      last_vfilter_idx = is->vfilter_idx;
      frame_rate = av_buffersink_get_frame_rate(filt_out);
    }

    ret = av_buffersrc_add_frame(filt_in, frame);
    if (ret < 0)
      goto the_end;

    int64_t filter_start = av_gettime_relative();
    int64_t total_sink_time = 0;
    int64_t total_queue_time = 0;

    while (ret >= 0) {
      is->frame_last_returned_time = av_gettime_relative() / 1000000.0;

      int64_t t1 = av_gettime_relative();
      ret = av_buffersink_get_frame_flags(filt_out, frame, 0);
      int64_t t2 = av_gettime_relative();
      total_sink_time += (t2 - t1);

      if (ret < 0) {
        if (ret == AVERROR_EOF)
          is->viddec.finished = is->viddec.pkt_serial;
        ret = 0;
        break;
      }

      is->frame_last_filter_delay =
          av_gettime_relative() / 1000000.0 - is->frame_last_returned_time;
      if (fabs(is->frame_last_filter_delay) > AV_NOSYNC_THRESHOLD / 10.0)
        is->frame_last_filter_delay = 0;
      tb = av_buffersink_get_time_base(filt_out);
      duration = (frame_rate.num && frame_rate.den
                      ? av_q2d((AVRational){frame_rate.den, frame_rate.num})
                      : 0);
      pts = (frame->pts == AV_NOPTS_VALUE) ? NAN : frame->pts * av_q2d(tb);

      // /* Live-stream backlog recovery: drop this decoded frame when videoq has
      //  * too many packets. Lets video_thread drain vq without blocking on a
      //  * full pictq. Viewer sees a skip rather than a growing delay. */
      /* KHONG vut frame o day.
       *
       * Ban truoc vut frame vua decode xong khi videoq vuot nguong. O 60fps,
       * 31 packet chi la nua giay buffer, nen bat ky luong live nao hoi cham
       * la dinh nguong ngay — va do la vong xoay chet: vut het frame => khong
       * gi hien ra => queue van phinh vi nguon nhanh hon decode => khong bao
       * gio tut lai duoi nguong => khong bao gio hien them frame nao. Do duoc
       * 1921 frame bi vut moi luong.
       *
       * Sai lam goc la vut SAI CHO: den day ta da tra tien decode 4K roi. Viec
       * vut bot tai nay chuyen han sang tang packet
       * (packet_queue_overflow_locked), noi mot GOP bi bo di truoc khi decode
       * gan nhu mien phi. */
      int64_t t3 = av_gettime_relative();
      ret = queue_picture(is, frame, pts, duration, frame_pkt_pos,
                          is->viddec.pkt_serial, frame_live_edge);
      int64_t t4 = av_gettime_relative();
      total_queue_time += (t4 - t3);
      health.output_wait_us += t4 - t3; /* blocked on a full picture queue */

      av_frame_unref(frame);
      if (is->videoq.serial != is->viddec.pkt_serial)
        break;
    }

    int64_t iter_end = av_gettime_relative();
    int64_t decode_ms = (decode_end - iter_start) / 1000;
    int64_t sink_ms = total_sink_time / 1000;
    int64_t queue_ms = total_queue_time / 1000;
    int64_t total_ms = (iter_end - iter_start) / 1000;
    /* Log every ~30 frames. Uses stats.dec_v so each
     * camera instance logs independently (no shared static variable). */
    if (atomic_load(&is->stats.dec_v) % 30 == 0) {
      av_log(NULL, AV_LOG_DEBUG,
             "[VT] url=%-40.40s vq=%3d pictq=%d | "
             "decode=%3lldms sink=%3lldms queue=%3lldms total=%3lldms\n",
             is->filename ? is->filename : "?",
             is->videoq.nb_packets, is->pictq.size,
             (long long)decode_ms, (long long)sink_ms,
             (long long)queue_ms, (long long)total_ms);
    }

    if (ret < 0)
      goto the_end;
  }
the_end:
  avfilter_graph_free(&graph);
  av_frame_free(&frame);
  return 0;
}
