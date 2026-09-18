#include "player_private.h"

#include <libavutil/log.h>
#include <math.h>

static int synchronize_audio(Player *is, int nb_samples) {
  int wanted_nb_samples = nb_samples;

  /* if not master, then we try to remove or add samples to correct the clock */
  if (get_master_sync_type(is) != PLAYER_SYNC_AUDIO_MASTER) {
    double diff, avg_diff;
    int min_nb_samples, max_nb_samples;

    diff = get_clock(&is->audclk) - get_master_clock(is);

    if (!isnan(diff) && fabs(diff) < AV_NOSYNC_THRESHOLD) {
      is->audio_diff_cum = diff + is->audio_diff_avg_coef * is->audio_diff_cum;
      if (is->audio_diff_avg_count < AUDIO_DIFF_AVG_NB) {
        /* not enough measures to have a correct estimate */
        is->audio_diff_avg_count++;
      } else {
        /* estimate the A-V difference */
        avg_diff = is->audio_diff_cum * (1.0 - is->audio_diff_avg_coef);

        if (fabs(avg_diff) >= is->audio_diff_threshold) {
          wanted_nb_samples = nb_samples + (int)(diff * is->audio_src.freq);
          min_nb_samples =
              ((nb_samples * (100 - SAMPLE_CORRECTION_PERCENT_MAX) / 100));
          max_nb_samples =
              ((nb_samples * (100 + SAMPLE_CORRECTION_PERCENT_MAX) / 100));
          wanted_nb_samples =
              av_clip(wanted_nb_samples, min_nb_samples, max_nb_samples);
        }
        av_log(NULL, AV_LOG_TRACE,
               "diff=%f adiff=%f sample_diff=%d apts=%0.3f %f\n", diff,
               avg_diff, wanted_nb_samples - nb_samples, is->audio_clock,
               is->audio_diff_threshold);
      }
    } else {
      /* too big difference : may be initial PTS errors, so
         reset A-V filter */
      is->audio_diff_avg_count = 0;
      is->audio_diff_cum = 0;
    }
  }

  return wanted_nb_samples;
}

static int audio_decode_frame(Player *is) {
  int data_size, resampled_data_size;
  av_unused double audio_clock0;
  int wanted_nb_samples;
  Frame *af;

  if (is->paused)
    return -1;

  do {
    if (!(af = frame_queue_peek_readable(&is->sampq)))
      return -1;
    frame_queue_next(&is->sampq);
  } while (af->serial != is->audioq.serial);

  data_size =
      av_samples_get_buffer_size(NULL, af->frame->ch_layout.nb_channels,
                                 af->frame->nb_samples, af->frame->format, 1);

  wanted_nb_samples = synchronize_audio(is, af->frame->nb_samples);

  if (af->frame->format != is->audio_src.fmt ||
      av_channel_layout_compare(&af->frame->ch_layout,
                                &is->audio_src.ch_layout) ||
      af->frame->sample_rate != is->audio_src.freq) {

    swr_free(&is->swr_ctx);
    swr_alloc_set_opts2(&is->swr_ctx, &is->audio_tgt.ch_layout,
                        is->audio_tgt.fmt, is->audio_tgt.freq,
                        &af->frame->ch_layout, af->frame->format,
                        af->frame->sample_rate, 0, NULL);
    if (!is->swr_ctx || swr_init(is->swr_ctx) < 0) {
      av_log(NULL, AV_LOG_ERROR,
             "Cannot create sample rate converter url=%s\n",
             is->filename ? is->filename : "(none)");
      swr_free(&is->swr_ctx);
      return -1;
    }
    if (av_channel_layout_copy(&is->audio_src.ch_layout,
                               &af->frame->ch_layout) < 0)
      return -1;
    is->audio_src.freq = af->frame->sample_rate;
    is->audio_src.fmt = af->frame->format;
  }

  if (is->swr_ctx) {
    const uint8_t **in = (const uint8_t **)af->frame->extended_data;
    uint8_t **out = &is->audio_buf1;
    int out_count = (int64_t)wanted_nb_samples * is->audio_tgt.freq /
                        af->frame->sample_rate +
                    256;
    int out_size =
        av_samples_get_buffer_size(NULL, is->audio_tgt.ch_layout.nb_channels,
                                   out_count, is->audio_tgt.fmt, 0);
    if (out_size < 0) {
      av_log(NULL, AV_LOG_ERROR,
             "av_samples_get_buffer_size() failed url=%s\n",
             is->filename ? is->filename : "(none)");
      return -1;
    }
    av_fast_malloc(&is->audio_buf1, &is->audio_buf1_size, out_size);
    if (!is->audio_buf1)
      return AVERROR(ENOMEM);
    int len2 =
        swr_convert(is->swr_ctx, out, out_count, in, af->frame->nb_samples);
    if (len2 < 0) {
      av_log(NULL, AV_LOG_ERROR, "swr_convert() failed url=%s\n",
             is->filename ? is->filename : "(none)");
      return -1;
    }
    is->audio_buf = is->audio_buf1;
    resampled_data_size = len2 * is->audio_tgt.ch_layout.nb_channels *
                          av_get_bytes_per_sample(is->audio_tgt.fmt);
  } else {
    is->audio_buf = af->frame->data[0];
    resampled_data_size = data_size;
  }

  audio_clock0 = is->audio_clock;
  /* update the audio clock with the pts */
  if (!isnan(af->pts))
    is->audio_clock =
        af->pts + (double)af->frame->nb_samples / af->frame->sample_rate;
  else
    is->audio_clock = NAN;
  is->audio_clock_serial = af->serial;

  stats_decoded(&is->stats, 0);
  return resampled_data_size;
}

int audio_decode_frame_internal(Player *is) {
  return audio_decode_frame(is);
}

int audio_thread(void *arg) {
  Player *is = arg;
  av_log(NULL, AV_LOG_DEBUG, "audio_thread STARTED\n");
  AVFrame *frame = av_frame_alloc();
  Frame *af;
  int last_serial = -1;
  int reconfigure;
  int got_frame = 0;
  AVRational tb;
  int ret = 0;

  if (!frame) {
    av_log(NULL, AV_LOG_ERROR, "audio_thread: frame alloc FAILED url=%s\n",
           is->filename ? is->filename : "(none)");
    return AVERROR(ENOMEM);
  }
  av_log(NULL, AV_LOG_DEBUG, "audio_thread: frame allocated, entering loop\n");

  do {
    if ((got_frame = decoder_decode_frame(&is->auddec, frame, NULL)) < 0)
      goto the_end;

    if (got_frame) {

      tb = (AVRational){1, frame->sample_rate};

      double dpts = NAN;
      if (frame->pts != AV_NOPTS_VALUE) {
        dpts = av_q2d(tb) * frame->pts;
      }
      if (is->accurate_seek_a_active && !isnan(dpts)) {
        if (dpts < is->seek_target_time - 0.05) {
          av_frame_unref(frame);
          continue;
        } else {
          is->accurate_seek_a_active = 0;
        }
      }

      reconfigure =
          cmp_audio_fmts(is->audio_filter_src.fmt,
                         is->audio_filter_src.ch_layout.nb_channels,
                         frame->format, frame->ch_layout.nb_channels) ||
          av_channel_layout_compare(&is->audio_filter_src.ch_layout,
                                    &frame->ch_layout) ||
          is->audio_filter_src.freq != frame->sample_rate ||
          is->auddec.pkt_serial != last_serial;

      if (reconfigure) {
        char buf1[1024], buf2[1024];
        av_channel_layout_describe(&is->audio_filter_src.ch_layout, buf1,
                                   sizeof(buf1));
        av_channel_layout_describe(&frame->ch_layout, buf2, sizeof(buf2));
        av_log(NULL, AV_LOG_DEBUG,
               "Audio frame changed from rate:%d ch:%d fmt:%s layout:%s "
               "serial:%d to rate:%d ch:%d fmt:%s layout:%s serial:%d\n",
               is->audio_filter_src.freq,
               is->audio_filter_src.ch_layout.nb_channels,
               av_get_sample_fmt_name(is->audio_filter_src.fmt), buf1,
               last_serial, frame->sample_rate, frame->ch_layout.nb_channels,
               av_get_sample_fmt_name(frame->format), buf2,
               is->auddec.pkt_serial);

        is->audio_filter_src.fmt = frame->format;
        ret = av_channel_layout_copy(&is->audio_filter_src.ch_layout,
                                     &frame->ch_layout);
        if (ret < 0)
          goto the_end;
        is->audio_filter_src.freq = frame->sample_rate;
        last_serial = is->auddec.pkt_serial;

        if ((ret = configure_audio_filters(is, is->config.afilters, 1)) < 0)
          goto the_end;
      }

      if ((ret = av_buffersrc_add_frame(is->in_audio_filter, frame)) < 0)
        goto the_end;

      while ((ret = av_buffersink_get_frame_flags(is->out_audio_filter, frame,
                                                  0)) >= 0) {
        FrameData *fd =
            frame->opaque_ref ? (FrameData *)frame->opaque_ref->data : NULL;
        tb = av_buffersink_get_time_base(is->out_audio_filter);
        if (!(af = frame_queue_peek_writable(&is->sampq)))
          goto the_end;

        af->pts =
            (frame->pts == AV_NOPTS_VALUE) ? NAN : frame->pts * av_q2d(tb);
        af->pos = fd ? fd->pkt_pos : -1;
        af->serial = is->auddec.pkt_serial;
        af->duration =
            av_q2d((AVRational){frame->nb_samples, frame->sample_rate});

        av_frame_move_ref(af->frame, frame);
        frame_queue_push(&is->sampq);

        if (is->audioq.serial != is->auddec.pkt_serial)
          break;
      }
      if (ret == AVERROR_EOF)
        is->auddec.finished = is->auddec.pkt_serial;
    }
  } while (ret >= 0 || ret == AVERROR(EAGAIN) || ret == AVERROR_EOF);
the_end:
  avfilter_graph_free(&is->agraph);
  av_frame_free(&frame);
  return ret;
}
