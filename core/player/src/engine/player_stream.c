#include <windows.h>

#include "player_private.h"
#include "player_url.h"
#include <libavutil/log.h>
#include <math.h>

static int audio_output_thread(void *arg) {
  Player *is = arg;
  /* Deliver a fixed DURATION (~30ms) per block, not a fixed byte count: a fixed
     4096-byte block is 21ms at 48kHz stereo but 256ms at 8kHz mono (G.711 camera
     audio) -> larger than the sink buffer -> the consumer underruns every block
     and the audio garbles ("op op"). Size by bytes_per_sec, aligned to a frame. */
  int frame_sz = is->audio_tgt.frame_size > 0 ? is->audio_tgt.frame_size : 4;
  int buf_size = is->audio_tgt.bytes_per_sec > 0
                     ? (is->audio_tgt.bytes_per_sec * 30 / 1000)
                     : 4096;
  buf_size -= buf_size % frame_sz;
  if (buf_size < frame_sz * 64)
    buf_size = frame_sz * 64; /* floor to keep callbacks reasonable */
  uint8_t *silence_buf = av_mallocz(buf_size);
  if (!silence_buf)
    return AVERROR(ENOMEM);

  av_log(NULL, AV_LOG_DEBUG, "audio_output_thread STARTED\n");

  while (is->audio_output_running) {
    if (is->paused || !is->audio_st) {
      av_usleep(10000); /* sleep 10ms when paused */
      continue;
    }

    int remaining = buf_size;
    uint8_t *output_buf = av_mallocz(buf_size);
    if (!output_buf)
      break;

    int output_pos = 0;

    /* ffplay has no playback-rate audio; mute (deliver silence) when speed != 1.0 */
    int eff_muted = is->muted ||
                    (is->playback_speed > 0.0 &&
                     fabs(is->playback_speed - 1.0) > 0.01);

    while (remaining > 0 && is->audio_output_running) {
      if (is->audio_buf_index >= (int)is->audio_buf_size) {
        int audio_size = audio_decode_frame_internal(is);
        if (audio_size < 0) {
          /* if error, just output silence */
          is->audio_buf = NULL;
          is->audio_buf_size = FFP_AUDIO_MIN_BUFFER_SIZE /
                               is->audio_tgt.frame_size *
                               is->audio_tgt.frame_size;
        } else {
          is->audio_buf_size = audio_size;
        }
        is->audio_buf_index = 0;
      }

      int len1 = is->audio_buf_size - is->audio_buf_index;
      if (len1 > remaining)
        len1 = remaining;

      if (!eff_muted && is->audio_buf && is->audio_volume == FFP_MIX_MAXVOLUME)
        memcpy(output_buf + output_pos,
               (uint8_t *)is->audio_buf + is->audio_buf_index, len1);
      else {
        memset(output_buf + output_pos, 0, len1);
        if (!eff_muted && is->audio_buf)
          ffp_mix_audio(output_buf + output_pos,
                        (uint8_t *)is->audio_buf + is->audio_buf_index, len1,
                        is->audio_volume);
      }

      remaining -= len1;
      output_pos += len1;
      is->audio_buf_index += len1;
    }

    is->audio_write_buf_size = is->audio_buf_size - is->audio_buf_index;
    /* Update audio clock */
    if (!isnan(is->audio_clock)) {
      double set_audio_clock;
      int64_t now_us = av_gettime_relative();
      if (is->audio_render_latency_us > 0) {
        /* Anchor to the consumer sink's REAL latency (ffplay/VLC model). */
        set_audio_clock =
            is->audio_clock - (double)is->audio_render_latency_us / 1000000.0;
      } else {
        /* Fallback: ffplay's hardware-buffer estimate. */
        set_audio_clock =
            is->audio_clock - (double)(2 * is->audio_hw_buf_size +
                                       is->audio_write_buf_size) /
                                  is->audio_tgt.bytes_per_sec;
      }
      set_clock_at(&is->audclk, set_audio_clock, is->audio_clock_serial,
                   now_us / 1000000.0);
      sync_clock_to_slave(&is->extclk, &is->audclk);

      /* [ACLK] runtime-proof log, throttled ~1s. Per-player state = multi-camera safe. */
      if (now_us - is->aclk_log_last_us >= 1000000) {
        double a = get_clock(&is->audclk), v = get_clock(&is->vidclk);
        av_log(NULL, AV_LOG_DEBUG,
               "[ACLK] url=%.40s lat_us=%lld audclk=%.3f vidclk=%.3f avdiff=%+.0fms\n",
               is->filename ? is->filename : "?",
               (long long)is->audio_render_latency_us, a, v, (a - v) * 1000.0);
        is->aclk_log_last_us = now_us;
      }
    }

    /* Deliver audio via callback */
    if (is->audio_callback && output_pos > 0) {
      PlayerAudioFrame audio_frame;
      audio_frame.data = output_buf;
      audio_frame.size = output_pos;
      audio_frame.sample_rate = is->audio_tgt.freq;
      audio_frame.channels = is->audio_tgt.ch_layout.nb_channels;
      audio_frame.format = is->audio_tgt.fmt;
      audio_frame.pts = is->audio_clock;
      is->audio_callback(is->audio_callback_data, &audio_frame);
    }

    av_free(output_buf);

    /* Cumulative real-time pacing. A fixed per-block sleep drifts UNDER real-time
       on Windows (Sleep() has ~16ms granularity, so a 21ms request sleeps ~31ms)
       -> the consumer starves and audio turns raspy. Instead sleep until this
       block's cumulative due time, so timer jitter and processing overhead self-
       correct and the average delivery rate equals real-time. */
    if (is->audio_tgt.bytes_per_sec > 0) {
      double speed = is->playback_speed > 0.0 ? is->playback_speed : 1.0;
      int64_t now = av_gettime_relative();
      /* (Re)anchor after a gap (startup/pause/seek/stall) to avoid burst catch-up. */
      if (is->audio_pace_start == 0 || now - is->audio_pace_last > 300000) {
        is->audio_pace_start = now;
        is->audio_pace_bytes = 0;
      }
      is->audio_pace_bytes += output_pos;
      int64_t due = is->audio_pace_start +
                    (int64_t)((double)is->audio_pace_bytes /
                              is->audio_tgt.bytes_per_sec * 1000000.0 / speed);
      now = av_gettime_relative();
      if (due > now) {
        /* Chia nho de con kiem duoc co dung. av_usleep() lien mach khien
         * stream_component_close() phai cho tron giac ngu nay truoc khi
         * ffp_thread_wait(audio_tid) tra ve — do duoc 2474ms. Tong thoi gian
         * ngu khong doi nen nhip audio giu nguyen. */
        int64_t remain = due - now;
        while (remain > 0 && is->audio_output_running) {
          int64_t chunk = remain > 10000 ? 10000 : remain;   /* 10ms */
          av_usleep((unsigned int)chunk);
          remain -= chunk;
        }
      }
      is->audio_pace_last = av_gettime_relative();
    } else {
      av_usleep(10000);
    }
  }

  av_free(silence_buf);
  av_log(NULL, AV_LOG_DEBUG, "audio_output_thread STOPPED\n");
  return 0;
}

static int audio_open(Player *is, AVChannelLayout *wanted_channel_layout,
                      int wanted_sample_rate, AudioParams *audio_hw_params) {
  int wanted_nb_channels = wanted_channel_layout->nb_channels;

  if (wanted_channel_layout->order != AV_CHANNEL_ORDER_NATIVE) {
    av_channel_layout_uninit(wanted_channel_layout);
    av_channel_layout_default(wanted_channel_layout, wanted_nb_channels);
  }
  wanted_nb_channels = wanted_channel_layout->nb_channels;

  if (wanted_sample_rate <= 0 || wanted_nb_channels <= 0) {
    av_log(NULL, AV_LOG_ERROR,
           "Invalid sample rate or channel count! url=%s\n",
           is->filename ? is->filename : "(none)");
    return -1;
  }

  audio_hw_params->fmt = AV_SAMPLE_FMT_S16;
  audio_hw_params->freq = wanted_sample_rate;
  if (av_channel_layout_copy(&audio_hw_params->ch_layout,
                             wanted_channel_layout) < 0)
    return -1;
  audio_hw_params->frame_size = av_samples_get_buffer_size(
      NULL, audio_hw_params->ch_layout.nb_channels, 1, audio_hw_params->fmt, 1);
  audio_hw_params->bytes_per_sec = av_samples_get_buffer_size(
      NULL, audio_hw_params->ch_layout.nb_channels, audio_hw_params->freq,
      audio_hw_params->fmt, 1);
  if (audio_hw_params->bytes_per_sec <= 0 || audio_hw_params->frame_size <= 0) {
    av_log(NULL, AV_LOG_ERROR,
           "av_samples_get_buffer_size failed url=%s\n",
           is->filename ? is->filename : "(none)");
    return -1;
  }

  /* Return a simulated buffer size */
  int buf_size =
      FFMAX(FFP_AUDIO_MIN_BUFFER_SIZE,
            2 << av_log2(wanted_sample_rate / FFP_AUDIO_MAX_CALLBACKS_PER_SEC));
  buf_size *= audio_hw_params->frame_size;
  return buf_size;
}

int player_switch_video_decoder(Player *is, int use_hardware) {
  if (!is || is->video_stream < 0 || !is->video_st)
    return AVERROR(EINVAL);

  Decoder *d = &is->viddec;
  if (!d->avctx)
    return AVERROR(EINVAL);

  const int already_hardware =
      hw_decoder_backend(is->hw_decoder) != PLAYER_DECODE_SOFTWARE ||
      (!use_hardware && d->avctx->hw_device_ctx != NULL);
  if (!!use_hardware == already_hardware)
    return 0;
  /* Nguoi dung ep software thi khong ai duoc tu y nang len hardware. */
  if (use_hardware &&
      is->config.decode_mode == PLAYER_DECODE_MODE_SOFTWARE_ONLY)
    return AVERROR(EPERM);
  /* Luong nay da thu GPU va hong that su: khong dung lai nua.
   *
   * Kiem o DAY chu khong chi o player_request_decode_backend() vi day moi la
   * noi thuc thi: yeu cau co the duoc dat luc co chan chua bat, roi co duoc
   * bat ngay sau do (luc xac nhan get_format), va video_thread van nuot yeu
   * cau cu - dung lai ca decoder cho mot lan chac chan hong. */
  if (use_hardware && InterlockedCompareExchange(&is->hw_promotion_blocked,0,0))
    return AVERROR(ENOTSUP);

  const AVCodec *codec =
      avcodec_find_decoder(is->video_st->codecpar->codec_id);
  if (!codec)
    return AVERROR(EINVAL);

  AVDictionary *opts = NULL;
  AVCodecContext *avctx = avcodec_alloc_context3(NULL);
  if (!avctx)
    return AVERROR(ENOMEM);

  int ret = avcodec_parameters_to_context(avctx, is->video_st->codecpar);
  if (ret < 0)
    goto fail;
  avctx->pkt_timebase = is->video_st->time_base;
  avctx->codec_id = codec->id;

  /* Giu y het cau hinh cua stream_component_open: khong thi moi lan doi
   * decoder lai am tham doi ca threading lan cac co. */
  int lowres = is->config.lowres;
  if (lowres > codec->max_lowres)
    lowres = codec->max_lowres;
  avctx->lowres = lowres;
  if (is->realtime || is->is_client_source) {
    avctx->thread_count =
        is->config.decoder_threads > 0 ? is->config.decoder_threads : 2;
    avctx->thread_type = FF_THREAD_SLICE;
  } else if (is->config.decoder_threads > 0) {
    avctx->thread_count = is->config.decoder_threads;
  }
  if (is->config.fast)
    avctx->flags2 |= AV_CODEC_FLAG2_FAST;
  avctx->flags |= AV_CODEC_FLAG_COPY_OPAQUE;

  AVRational guessed_rate = av_guess_frame_rate(is->ic, is->video_st, NULL);
  double fps = guessed_rate.den ? av_q2d(guessed_rate) : 0.0;

  if (use_hardware) {
    ret = hw_decoder_configure(is->hw_decoder, avctx, codec);
    /* configure() tra 0 ca khi bi tu choi dat cho (che do AUTO); luc do khong
     * co hw_device_ctx nao duoc gan nen doi cung vo nghia. */
    if (ret < 0 || !avctx->hw_device_ctx) {
      hw_decoder_close(is->hw_decoder);
      if (ret >= 0)
        ret = AVERROR(ENOSPC);
      goto fail;
    }
  }

  av_dict_copy(&opts, is->pending_codec_opts, 0);
  ret = avcodec_open2(avctx, codec, &opts);
  av_dict_free(&opts);
  opts = NULL;
  if (ret < 0) {
    if (use_hardware)
      hw_decoder_close(is->hw_decoder);
    goto fail;
  }

  /* Tu day khong con duong lui. */
  AVCodecContext *old = d->avctx;
  d->avctx = avctx;
  av_packet_unref(d->pkt);
  d->packet_pending = 0;
  d->finished = 0;
  avcodec_free_context(&old);

  /* Nha dat cho + device SAU khi context cu da bien mat: context cu con giu
   * reference rieng toi hw_device_ctx nen tha som cung khong giai phong duoc
   * gi ma con rui ro. */
  if (!use_hardware)
    hw_decoder_close(is->hw_decoder);

  /* Decoder moi chua co DPB: phai bat dau lai tu keyframe. */
  packet_queue_resync_to_key(&is->videoq);

  /* Chu y: sang hardware thi day MOI CHI la "da gan device va mo codec".
   * DXVA co quyen tu choi o get_format khi giai ma goi dau tien, luc do ta am
   * tham roi ve software. video_thread kiem tra lai sau frame dau. */
  av_log(NULL, AV_LOG_INFO,
         "[hwdecode] runtime switch -> %s (%dx%d @%.1f fps) url=%s\n",
         use_hardware ? "hardware (cho get_format xac nhan)" : "software",
         avctx->width, avctx->height, fps,
         is->filename ? is->filename : "(none)");
  return 0;

fail:
  av_dict_free(&opts);
  avcodec_free_context(&avctx);
  return ret;
}

int stream_component_open(Player *is, int stream_index) {
  AVFormatContext *ic = is->ic;
  AVCodecContext *avctx;
  const AVCodec *codec;
  AVDictionary *opts = NULL;
  const AVDictionaryEntry *t = NULL;
  int sample_rate;
  AVChannelLayout ch_layout = {0};
  int ret = 0;
  int stream_lowres = is->config.lowres;

  if (stream_index < 0 || stream_index >= (int)ic->nb_streams)
    return -1;

  avctx = avcodec_alloc_context3(NULL);
  if (!avctx)
    return AVERROR(ENOMEM);

  ret =
      avcodec_parameters_to_context(avctx, ic->streams[stream_index]->codecpar);
  if (ret < 0)
    goto fail;
  avctx->pkt_timebase = ic->streams[stream_index]->time_base;

  codec = avcodec_find_decoder(avctx->codec_id);

  if (!codec) {
    av_log(NULL, AV_LOG_WARNING,
           "No decoder could be found for codec %s url=%s\n",
           avcodec_get_name(avctx->codec_id),
           is->filename ? is->filename : "(none)");
    ret = AVERROR(EINVAL);
    goto fail;
  }

  avctx->codec_id = codec->id;
  if (stream_lowres > codec->max_lowres) {
    av_log(avctx, AV_LOG_WARNING,
           "The maximum value for lowres supported by the decoder is %d url=%s\n",
           codec->max_lowres, is->filename ? is->filename : "(none)");
    stream_lowres = codec->max_lowres;
  }
  avctx->lowres = stream_lowres;

  /* Threading cua decoder cho nguon live.
   *
   * FFmpeg mac dinh thread_count = 0 = "mot thread moi core", nen N stream
   * tren may M core doi N*M thread decode. 20 luong tren 12 core = 240 thread
   * tranh 12 core, khong stream nao tien deu duoc — mot so stream doi rat lau,
   * dung dung hien tuong "co stream bi dung rat lau".
   *
   * Nang hon: thread_type mac dinh uu tien FF_THREAD_FRAME cho H.264/HEVC, tuc
   * decoder GIU LAI toi thread_count frame truoc khi nha ra frame dau tien. Voi
   * 12 thread va 4K60 dang qua tai, do la hang giay cho doi, roi nha ra MOT CUC.
   * Cuc do dap vao pictq chi co 3 cho, va pacing lai nha ra nho giot — vao cuc
   * ra nho giot chinh la hinh dang cua "giat".
   *
   * player-sample dat dung 2 + FF_THREAD_SLICE va viet han comment canh bao ve
   * hanh vi giu frame nay (player.c:987-994). Lam theo.
   *
   * Chi ap cho nguon live: file playback mot luong van nen dung frame-threading
   * mac dinh vi no nhanh hon. */
  if (avctx->codec_type == AVMEDIA_TYPE_VIDEO &&
      (is->realtime || is->is_client_source)) {
    avctx->thread_count =
        is->config.decoder_threads > 0 ? is->config.decoder_threads : 2;
    avctx->thread_type = FF_THREAD_SLICE;
  } else if (is->config.decoder_threads > 0) {
    avctx->thread_count = is->config.decoder_threads;
  }

  if (is->config.fast)
    avctx->flags2 |= AV_CODEC_FLAG2_FAST;

  /* Propagate pkt->opaque_ref (FrameData) to the decoded frame so the per-frame
   * live_edge marker survives decoding. Must precede avcodec_open2. */
  avctx->flags |= AV_CODEC_FLAG_COPY_OPAQUE;

  // /* Stricter error recognition so concealed/corrupt H.264 frames are flagged
  //  * with AV_FRAME_FLAG_CORRUPT and can be dropped upstream. */
  // avctx->err_recognition |= AV_EF_CAREFUL;

  if (avctx->codec_type == AVMEDIA_TYPE_VIDEO) {
    int wants_d3d11va = is->config.hwaccel &&
                        !strcmp(is->config.hwaccel, "d3d11va");
    hw_decoder_set_mode(is->hw_decoder,
                        wants_d3d11va ? is->config.decode_mode
                                         : PLAYER_DECODE_MODE_SOFTWARE_ONLY);
    av_log(NULL, AV_LOG_INFO,
           "stream_component_open: url=%s codec=%s lowres=%d threads=%d hwaccel=%s decode_mode=%d\n",
           is->filename ? is->filename : "(none)",
           avcodec_get_name(avctx->codec_id), avctx->lowres,
           avctx->thread_count, is->config.hwaccel ? is->config.hwaccel : "(none)",
           is->config.decode_mode);
    if (is->config.hwaccel && !wants_d3d11va)
      av_log(NULL, AV_LOG_WARNING,
             "Unsupported hwaccel '%s' in the QRhi pipeline; using software url=%s\n",
             is->config.hwaccel,
             is->filename ? is->filename : "(none)");
    if ((ret = hw_decoder_configure(is->hw_decoder, avctx, codec)) < 0) {
      av_log(NULL, AV_LOG_WARNING, "Creating HW Accel failed url=%s\n",
             is->filename ? is->filename : "(none)");
      if (is->config.decode_mode == PLAYER_DECODE_MODE_HARDWARE_ONLY)
        goto fail;
      /* AUTO continues without HW accel. */
    }
  }

  av_dict_copy(&opts, is->pending_codec_opts, 0);

  if ((ret = avcodec_open2(avctx, codec, &opts)) < 0) {
    goto fail;
  }
  if ((t = av_dict_get(opts, "", NULL, AV_DICT_IGNORE_SUFFIX))) {
    av_log(NULL, AV_LOG_WARNING, "Codec option %s not found. url=%s\n",
           t->key, is->filename ? is->filename : "(none)");
    /* Note: Only log warning to mirror ffplay behavior, do not abort */
  }

  is->eof = 0;
  ic->streams[stream_index]->discard = AVDISCARD_DEFAULT;
  switch (avctx->codec_type) {
  case AVMEDIA_TYPE_AUDIO: {
    AVFilterContext *sink;

    is->audio_filter_src.freq = avctx->sample_rate;
    ret = av_channel_layout_copy(&is->audio_filter_src.ch_layout,
                                 &avctx->ch_layout);
    if (ret < 0)
      goto fail;
    is->audio_filter_src.fmt = avctx->sample_fmt;
    if ((ret = configure_audio_filters(is, is->config.afilters, 0)) < 0)
      goto fail;
    sink = is->out_audio_filter;
    sample_rate = av_buffersink_get_sample_rate(sink);
    ret = av_buffersink_get_ch_layout(sink, &ch_layout);
    if (ret < 0)
      goto fail;
  }

    if ((ret = audio_open(is, &ch_layout, sample_rate, &is->audio_tgt)) < 0) {
      av_log(NULL, AV_LOG_WARNING,
             "Audio output unavailable, continuing without audio url=%s\n",
             is->filename ? is->filename : "(none)");
      avcodec_free_context(&avctx);
      ret = 0; /* Not a fatal error */
      goto out;
    }
    is->audio_hw_buf_size = ret;
    is->audio_src = is->audio_tgt;
    is->audio_buf_size = 0;
    is->audio_buf_index = 0;

    is->audio_diff_avg_coef = exp(log(0.01) / AUDIO_DIFF_AVG_NB);
    is->audio_diff_avg_count = 0;
    is->audio_diff_threshold =
        (double)(is->audio_hw_buf_size) / is->audio_tgt.bytes_per_sec;

    is->audio_stream = stream_index;
    is->audio_st = ic->streams[stream_index];

    if ((ret = decoder_init(&is->auddec, avctx, &is->audioq,
                            is->continue_read_thread)) < 0)
      goto fail;
    if (is->ic->iformat && (is->ic->iformat->flags & AVFMT_NOTIMESTAMPS)) {
      is->auddec.start_pts = is->audio_st->start_time;
      is->auddec.start_pts_tb = is->audio_st->time_base;
    }
    if ((ret = decoder_start(&is->auddec, audio_thread, "audio_decoder", is)) <
        0)
      goto out;

    /* Start audio output thread */
    is->audio_output_running = 1;
    is->audio_tid = ffp_thread_create(audio_output_thread, "audio_output", is);
    if (!is->audio_tid) {
      av_log(NULL, AV_LOG_WARNING,
             "Could not create audio output thread url=%s\n",
             is->filename ? is->filename : "(none)");
    }
    break;
  case AVMEDIA_TYPE_VIDEO:
    is->video_stream = stream_index;
    is->video_st = ic->streams[stream_index];

    /* Bat chinh sach chan videoq — CHI cho noi dung LIVE. Gia tri o day chi la
     * TRAN BO NHO; cap lam viec that duoc packet_queue_overflow_locked() tinh
     * tu toc do packet DO DUOC luc chay, theo VIDEOQ_MAX_LATENCY_S.
     *
     * Khong tinh cap tu fps o day: av_guess_frame_rate() tra ve 0 cho nguon
     * client-source (server bao fps=0, frame_rate=0/0), nen moi lan doan deu
     * thanh gia tri mac dinh sai. Do truc tiep thi khong phu thuoc metadata.
     *
     * PHAI loai VIDEOPLAYBACK ra, va khong duoc chi dua vao realtime /
     * is_client_source:
     *   - player_select_is_client() (player_url.c) chi nhin scheme "ahihi://",
     *     khong nhin url_source;
     *   - player_source_client.c dat is->realtime = 1 VO DIEU KIEN cho moi
     *     nguon client.
     * Nen mot ban ghi phat lai qua ahihi:// van thoa ca hai co, va se bi vut
     * GOP nhu the dang xem live — mat noi dung va hong seek. Voi playback thi
     * khong co khai niem "tre so voi thuc te" de ma bao ve.
     *
     * Nhanh else la co y: player_reopen() KHONG init lai queue, nen neu khong
     * tat tuong minh thi max_packets cua lan mo truoc se con nguyen. */
    if ((is->realtime || is->is_client_source) &&
        is->url_source != URL_SOURCE_VIDEOPLAYBACK)
      is->videoq.max_packets = VIDEOQ_MAX_PACKETS;
    else
      is->videoq.max_packets = 0; /* 0 = khong ap chinh sach nao */

    if ((ret = decoder_init(&is->viddec, avctx, &is->videoq,
                            is->continue_read_thread)) < 0)
      goto fail;
    is->viddec.hw_decoder = is->hw_decoder;
    if ((ret = decoder_start(&is->viddec, video_thread, "video_decoder", is)) <
        0)
      goto out;
    is->queue_attachments_req = 1;
    break;
  case AVMEDIA_TYPE_SUBTITLE:
    is->subtitle_stream = stream_index;
    is->subtitle_st = ic->streams[stream_index];

    if ((ret = decoder_init(&is->subdec, avctx, &is->subtitleq,
                            is->continue_read_thread)) < 0)
      goto fail;
    if ((ret = decoder_start(&is->subdec, subtitle_thread, "subtitle_decoder",
                             is)) < 0)
      goto out;
    break;
  default:
    break;
  }
  goto out;

fail:
  if (avctx && avctx->codec_type == AVMEDIA_TYPE_VIDEO)
    hw_decoder_close(is->hw_decoder);
  avcodec_free_context(&avctx);
out:
  av_channel_layout_uninit(&ch_layout);
  av_dict_free(&opts);

  return ret;
}

void stream_component_close(Player *is, int stream_index) {
  AVFormatContext *ic = is->ic;
  AVCodecParameters *codecpar;

  if (stream_index < 0 || stream_index >= (int)ic->nb_streams)
    return;
  codecpar = ic->streams[stream_index]->codecpar;

  switch (codecpar->codec_type) {
  case AVMEDIA_TYPE_AUDIO:
    decoder_abort(&is->auddec, &is->sampq);
    /* Stop audio output thread */
    is->audio_output_running = 0;
    if (is->audio_tid) {
      ffp_thread_wait(is->audio_tid, NULL);
      is->audio_tid = NULL;
    }
    decoder_destroy(&is->auddec);
    swr_free(&is->swr_ctx);
    avfilter_graph_free(&is->agraph);
    av_freep(&is->audio_buf1);
    is->audio_buf1_size = 0;
    is->audio_buf = NULL;
    break;
  case AVMEDIA_TYPE_VIDEO:
    decoder_abort(&is->viddec, &is->pictq);
    decoder_destroy(&is->viddec);
    hw_decoder_close(is->hw_decoder);
    break;
  case AVMEDIA_TYPE_SUBTITLE:
    decoder_abort(&is->subdec, &is->subpq);
    decoder_destroy(&is->subdec);
    break;
  default:
    break;
  }

  ic->streams[stream_index]->discard = AVDISCARD_ALL;
  switch (codecpar->codec_type) {
  case AVMEDIA_TYPE_AUDIO:
    is->audio_st = NULL;
    is->audio_stream = -1;
    break;
  case AVMEDIA_TYPE_VIDEO:
    is->video_st = NULL;
    is->video_stream = -1;
    break;
  case AVMEDIA_TYPE_SUBTITLE:
    is->subtitle_st = NULL;
    is->subtitle_stream = -1;
    break;
  default:
    break;
  }
}


static int decode_interrupt_cb(void *ctx) {
  Player *is = ctx;
  if (is->abort_request || is->read_abort_request)
    return 1;
  /* Timeout during avformat_open_input / avformat_find_stream_info.
   * last_read_time is 0 in this phase, so we use open_start_time instead.
   * This handles servers that accept TCP but never send data. */
  if (is->config.timeout_ms > 0 && is->open_start_time > 0) {
    int64_t elapsed_ms = (av_gettime_relative() - is->open_start_time) / 1000;
    if (elapsed_ms > is->config.timeout_ms) {
      av_log(NULL, AV_LOG_ERROR,
             "[LIFECYCLE] open timeout player=%p elapsed=%lldms limit=%dms url=%s\n",
             (void *)is, (long long)elapsed_ms, is->config.timeout_ms,
             is->filename ? is->filename : "(none)");
      player_set_state(is, PLAYER_STATE_ERROR);
      is->read_abort_request = 1;
      return 1;
    }
  }
  /* Interrupt FFmpeg's blocking I/O when no data arrives within timeout_ms.
   * last_read_time is 0 before the first successful av_read_frame(), so the
   * timeout only applies once the stream is actually running.
   * Skip timeout check when intentionally paused: the server stops sending on
   * RTSP PAUSE (or DASH pauses segment fetching), so no data is expected. */
  if (is->realtime && !is->paused && is->config.timeout_ms > 0 && is->last_read_time > 0) {
    int64_t elapsed_ms = (av_gettime_relative() - is->last_read_time) / 1000;
    if (elapsed_ms > is->config.timeout_ms) {
      av_log(NULL, AV_LOG_ERROR,
             "[LIFECYCLE] network stall player=%p no_data=%lldms limit=%dms url=%s\n",
             (void *)is, (long long)elapsed_ms, is->config.timeout_ms,
             is->filename ? is->filename : "(none)");
      player_set_state(is, PLAYER_STATE_ERROR);
      is->read_abort_request = 1; /* use read_abort_request so process_thread
                                   * is not affected and reopen can succeed */
      return 1;
    }
  }
  return 0;
}

int avformat_source_read_thread(void *arg) {
  Player *is = arg;
  AVFormatContext *ic = NULL;
  int err, i, ret;
  int st_index[AVMEDIA_TYPE_NB];
  AVPacket *pkt = NULL;
  int64_t stream_start_time;
  int pkt_in_play_range = 0;
  AVDictionary *format_opts = NULL;
  const AVDictionaryEntry *t;
  int scan_all_pmts_set = 0;
  int64_t pkt_ts;

  memset(st_index, -1, sizeof(st_index));
  is->eof = 0;

  pkt = av_packet_alloc();
  if (!pkt) {
    av_log(NULL, AV_LOG_FATAL, "Could not allocate packet.\n");
    ret = AVERROR(ENOMEM);
    goto fail;
  }

  ic = avformat_alloc_context();
  if (!ic) {
    av_log(NULL, AV_LOG_FATAL, "Could not allocate context.\n");
    ret = AVERROR(ENOMEM);
    goto fail;
  }
  ic->interrupt_callback.callback = decode_interrupt_cb;
  ic->interrupt_callback.opaque = is;

  if (!av_dict_get(format_opts, "scan_all_pmts", NULL, AV_DICT_MATCH_CASE)) {
    av_dict_set(&format_opts, "scan_all_pmts", "1", AV_DICT_DONT_OVERWRITE);
    scan_all_pmts_set = 1;
  }

  av_dict_copy(&format_opts, is->pending_format_opts, 0);

  int is_rtsp = is->filename && (strncmp(is->filename, "rtsp://", 7) == 0 ||
                                 strncmp(is->filename, "rtsps://", 8) == 0 ||
                                 strncmp(is->filename, "https://", 8) == 0);

  if (is_rtsp && is->config.timeout_ms > 0) {
    char timeout_str[32];
    snprintf(timeout_str, sizeof(timeout_str), "%lld",
             (long long)is->config.timeout_ms * 1000);
    av_dict_set(&format_opts, "timeout", timeout_str, AV_DICT_DONT_OVERWRITE);
  }
  is->open_start_time = av_gettime_relative();
  err = avformat_open_input(&ic, is->filename, is->iformat, &format_opts);
  is->open_start_time = 0;
  if (err < 0) {
    player_report_error(is, err, "Could not open input: %s", is->filename);
    ret = -1;
    goto fail;
  }
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "lifecycle",
                        "player=%p input opened url=%s", (void *)is,
                        is->filename ? is->filename : "(none)");
  if (scan_all_pmts_set)
    av_dict_set(&format_opts, "scan_all_pmts", NULL, AV_DICT_MATCH_CASE);

  if ((t = av_dict_get(format_opts, "", NULL, AV_DICT_IGNORE_SUFFIX))) {
    av_log(NULL, AV_LOG_ERROR, "Option %s not found. url=%s\n", t->key,
           is->filename ? is->filename : "(none)");
    ret = AVERROR_OPTION_NOT_FOUND;
    goto fail;
  }
  is->ic = ic;

  av_format_inject_global_side_data(ic);

  err = avformat_find_stream_info(ic, NULL);
  if (err < 0) {
    av_log(NULL, AV_LOG_WARNING,
           "could not find codec parameters url=%s\n",
           is->filename ? is->filename : "(none)");
  }

  if (ic->pb)
    ic->pb->eof_reached = 0;
  is->max_frame_duration =
      (ic->iformat->flags & AVFMT_TS_DISCONT) ? 10.0 : 3600.0;
  is->realtime = is_realtime(ic) ? is->url_source == URL_SOURCE_AUTO : 0;
  av_log(NULL, AV_LOG_DEBUG, "Input is %srealtime\n", is->realtime ? "" : "not ");
  if (is->realtime) {
    // Đối với RTSP, nếu rớt gói gây ra PTS jump > 200ms, ta coi đó là lỗi
    // mạng
    // và ÉP sử dụng FPS mặc định (0.04s) thay vì bắt luồng hình ảnh phải
    is->max_frame_duration = 0.2;
    /* videoq.max_packets duoc tinh tu fps trong stream_component_open() —
     * mot noi duy nhat, dung cho ca duong client source lan avformat. */
  }
  /* Find streams */
  for (i = 0; i < (int)ic->nb_streams; i++) {
    AVStream *st = ic->streams[i];
    enum AVMediaType type = st->codecpar->codec_type;
    st->discard = AVDISCARD_ALL;
    if (type >= 0 && st_index[type] == -1)
      st_index[type] = i;
  }

  /* Prefer video stream */
  if (!is->config.video_disable)
    st_index[AVMEDIA_TYPE_VIDEO] = av_find_best_stream(
        ic, AVMEDIA_TYPE_VIDEO, st_index[AVMEDIA_TYPE_VIDEO], -1, NULL, 0);
  if (!is->config.audio_disable)
    st_index[AVMEDIA_TYPE_AUDIO] = av_find_best_stream(
        ic, AVMEDIA_TYPE_AUDIO, st_index[AVMEDIA_TYPE_AUDIO],
        st_index[AVMEDIA_TYPE_VIDEO], NULL, 0);
  st_index[AVMEDIA_TYPE_SUBTITLE] = av_find_best_stream(
      ic, AVMEDIA_TYPE_SUBTITLE, st_index[AVMEDIA_TYPE_SUBTITLE],
      (st_index[AVMEDIA_TYPE_AUDIO] >= 0 ? st_index[AVMEDIA_TYPE_AUDIO]
                                         : st_index[AVMEDIA_TYPE_VIDEO]),
      NULL, 0);

  if (is->config.audio_disable)
    st_index[AVMEDIA_TYPE_AUDIO] = -1;
  if (is->config.video_disable)
    st_index[AVMEDIA_TYPE_VIDEO] = -1;

  av_log(NULL, AV_LOG_DEBUG, "Stream indices: audio=%d video=%d subtitle=%d\n",
         st_index[AVMEDIA_TYPE_AUDIO], st_index[AVMEDIA_TYPE_VIDEO],
         st_index[AVMEDIA_TYPE_SUBTITLE]);

  /* Open streams */
  if (st_index[AVMEDIA_TYPE_AUDIO] >= 0) {
    av_log(NULL, AV_LOG_DEBUG, "Opening audio stream %d\n",
           st_index[AVMEDIA_TYPE_AUDIO]);
    stream_component_open(is, st_index[AVMEDIA_TYPE_AUDIO]);
  } else {
    av_log(NULL, AV_LOG_WARNING,
           "No audio stream found (audio_disable=%d) url=%s\n",
           is->config.audio_disable,
           is->filename ? is->filename : "(none)");
  }

  ret = -1;
  if (st_index[AVMEDIA_TYPE_VIDEO] >= 0) {
    ret = stream_component_open(is, st_index[AVMEDIA_TYPE_VIDEO]);
  }

  if (st_index[AVMEDIA_TYPE_SUBTITLE] >= 0) {
    stream_component_open(is, st_index[AVMEDIA_TYPE_SUBTITLE]);
  }
  av_log(NULL, AV_LOG_DEBUG, "video_stream: %d, audio_stream: %d\n",
         is->video_stream, is->audio_stream);
  if (is->video_stream < 0 && is->audio_stream < 0) {
    av_log(NULL, AV_LOG_FATAL,
           "Failed to open file '%s' or configure filtergraph\n", is->filename);
    ret = -1;
    goto fail;
  }

  int infinite_buffer = -1; /* -1 = auto */
  if (infinite_buffer < 0 && is->realtime)
    infinite_buffer = 1;

  if (is->abort_request)
    goto fail;

  player_set_state(is, PLAYER_STATE_PLAYING);
  PLAYER_DIAGNOSTIC_LOG(
      PLAYER_LOG_LEVEL_INFO, "lifecycle",
      "player=%p stream ready realtime=%d video=%d audio=%d url=%s",
      (void *)is, is->realtime, is->video_stream, is->audio_stream,
      is->filename ? is->filename : "(none)");

  /* Perform initial seek if requested */
  if (is->seek_time > 0) {
    player_seek(is, is->seek_time);
  }

  /* Arm the read-stall timeout.  last_read_time was 0 until now, so the
   * decode_interrupt_cb was not firing during open/probe. */
  is->last_read_time = av_gettime_relative();
  int64_t last_log_time = 0;
  for (;;) {
    if (is->abort_request || is->read_abort_request)
      break;
    if (is->paused != is->last_paused) {
      is->last_paused = is->paused;
      if (is->paused) {
        is->read_pause_return = av_read_pause(ic);
      } else {
        av_read_play(ic);
        is->last_read_time = av_gettime_relative();
      }
    }
    if (is->seek_req) {
      int64_t seek_target = is->seek_pos;
      int64_t seek_min =
          is->seek_rel > 0 ? seek_target - is->seek_rel + 2 : INT64_MIN;
      int64_t seek_max =
          is->seek_rel < 0 ? seek_target - is->seek_rel - 2 : INT64_MAX;

      int stream_index = -1;
      int64_t seek_target_sc = seek_target;
      int64_t seek_min_sc = seek_min;
      int64_t seek_max_sc = seek_max;

      if (is->video_stream >= 0 && is->video_st) {
        stream_index = is->video_stream;
        seek_target_sc =
            av_rescale_q(seek_target, AV_TIME_BASE_Q, is->video_st->time_base);
        if (seek_min != INT64_MIN)
          seek_min_sc =
              av_rescale_q(seek_min, AV_TIME_BASE_Q, is->video_st->time_base);
        if (seek_max != INT64_MAX)
          seek_max_sc =
              av_rescale_q(seek_max, AV_TIME_BASE_Q, is->video_st->time_base);
      }

      ret = avformat_seek_file(is->ic, stream_index, seek_min_sc,
                               seek_target_sc, seek_max_sc, is->seek_flags);
      if (ret < 0) {
        av_log(NULL, AV_LOG_ERROR, "error while seeking url=%s\n",
               is->filename ? is->filename : "(none)");
      } else {
        if (is->audio_stream >= 0) {
          packet_queue_flush(&is->audioq);
          is->accurate_seek_a_active = 1;
        }
        if (is->subtitle_stream >= 0)
          packet_queue_flush(&is->subtitleq);
        if (is->video_stream >= 0) {
          packet_queue_flush(&is->videoq);
          is->accurate_seek_v_active = 1;
        }
        if (is->seek_flags & AVSEEK_FLAG_BYTE) {
          set_clock(&is->extclk, NAN, 0);
        } else {
          set_clock(&is->extclk, seek_target / (double)AV_TIME_BASE, 0);
        }
      }
      is->seek_req = 0;
      is->queue_attachments_req = 1;
      is->eof = 0;
    }
    if (is->queue_attachments_req) {
      if (is->video_st &&
          is->video_st->disposition & AV_DISPOSITION_ATTACHED_PIC) {
        if ((ret = av_packet_ref(pkt, &is->video_st->attached_pic)) < 0)
          goto fail;
        packet_queue_put(&is->videoq, pkt);
        packet_queue_put_nullpacket(&is->videoq, pkt, is->video_stream);
      }
      is->queue_attachments_req = 0;
    }
    if (is->paused && is->read_pause_return != AVERROR(ENOSYS)) {
      ffp_mutex_lock(is->wait_mutex);
      ffp_cond_wait_timeout(is->continue_read_thread, is->wait_mutex, 10);
      ffp_mutex_unlock(is->wait_mutex);
      continue;
    }

    /* if the queue are full, no need to read more */
    if (/* LOW LATENCY HARD CAPS: Luôn luôn chặn, kể cả khi infinite_buffer=1 */
        // (is->videoq.nb_packets > 30) || (is->audioq.nb_packets > 50) ||
        (infinite_buffer < 1 &&
         ((is->audioq.size + is->videoq.size + is->subtitleq.size >
           is->config.max_queue_size) ||
          (stream_has_enough_packets(is->audio_st, is->audio_stream,
                                     &is->audioq) &&
           stream_has_enough_packets(is->video_st, is->video_stream,
                                     &is->videoq) &&
           stream_has_enough_packets(is->subtitle_st, is->subtitle_stream,
                                     &is->subtitleq))))) {
      av_log(NULL, AV_LOG_DEBUG,
             "Read thread waiting for queues to drain (audioq=%d videoq=%d "
             "subtitleq=%d)\n",
             is->audioq.nb_packets, is->videoq.nb_packets,
             is->subtitleq.nb_packets);
      /* wait 10 ms */
      ffp_mutex_lock(is->wait_mutex);
      ffp_cond_wait_timeout(is->continue_read_thread, is->wait_mutex, 10);
      ffp_mutex_unlock(is->wait_mutex);
      continue;
    }
    /* EOF detection for file playback: fires after null packets sent (is->eof=1)
     * AND all decoders have drained AND all frames have been displayed.
     * is->eof is set when av_read_frame() returns AVERROR_EOF (before drain),
     * so the correct gate is `is->eof` (not `!is->eof`). */
    if (is->eof && !is->realtime && !is->paused &&
        is->state != PLAYER_STATE_EOF &&
        (!is->audio_st || (is->auddec.finished == is->audioq.serial &&
                           frame_queue_nb_remaining(&is->sampq) == 0)) &&
        (!is->video_st || (is->viddec.finished == is->videoq.serial &&
                           frame_queue_nb_remaining(&is->pictq) == 0))) {
      // av_log(NULL, AV_LOG_WARNING,
      //        "[PLAYER] END STREAM VIDEO: url=%s\n",
      //        is->filename ? is->filename : "?");
      player_set_state(is, PLAYER_STATE_STOPPED);
    }
    ret = av_read_frame(ic, pkt);

    if (ret < 0) {
      if (is->abort_request || is->read_abort_request)
        goto fail;

      /* Case: clean stream end (RTSP TEARDOWN, file EOF) */
      if (ret == AVERROR_EOF || avio_feof(ic->pb)) {
        if (!is->eof) {
          if (is->video_stream >= 0)
            packet_queue_put_nullpacket(&is->videoq, pkt, is->video_stream);
          if (is->audio_stream >= 0)
            packet_queue_put_nullpacket(&is->audioq, pkt, is->audio_stream);
          if (is->subtitle_stream >= 0)
            packet_queue_put_nullpacket(&is->subtitleq, pkt,
                                        is->subtitle_stream);
          is->eof = 1;
        }
        if (is->realtime) {
          /* Realtime stream ended cleanly → EOF, not ERROR */
          av_log(NULL, AV_LOG_WARNING,
                 "[PLAYER] END STREAM LIVE: url=%s\n",
                 is->filename ? is->filename : "?");
          player_set_state(is, PLAYER_STATE_EOF);
          ret = 0;
          goto fail;
        }
      }

      /* Case: hard I/O error (ECONNRESET, EPIPE, etc.) */
      if (ic->pb && ic->pb->error) {
        av_log(NULL, AV_LOG_ERROR, "Stream I/O error: %d url=%s\n",
               ic->pb->error, is->filename ? is->filename : "(none)");
        ret = ic->pb->error; /* preserve non-zero so fail label sets ERROR */
        goto fail;
      }

      /* Case: transient error on realtime (EAGAIN, UDP jitter) — retry */
      if (is->realtime) {
        av_usleep(10000); /* 10 ms */
        continue;
      }

      /* File: original wait+retry */
      ffp_mutex_lock(is->wait_mutex);
      ffp_cond_wait_timeout(is->continue_read_thread, is->wait_mutex, 10);
      ffp_mutex_unlock(is->wait_mutex);
      continue;
    } else {
      is->eof = 0;
      is->last_read_time = av_gettime_relative();
    }

    stream_start_time = ic->streams[pkt->stream_index]->start_time;
    pkt_ts = pkt->pts == AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
    pkt_in_play_range = 1;

    player_record_write_packet(is, pkt);

    if (pkt->stream_index == is->audio_stream && pkt_in_play_range) {
      stats_input(&is->stats, 0, pkt->size);
      packet_queue_put(&is->audioq, pkt);
    } else if (pkt->stream_index == is->video_stream && pkt_in_play_range &&
               !(is->video_st->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
      {
        static int64_t last_pkt_time = 0;
        int64_t now_us = av_gettime_relative();
        int64_t delta_ms = last_pkt_time ? (now_us - last_pkt_time) / 1000 : 0;
        if (now_us - last_log_time >= 5000000) {
          av_log(NULL, AV_LOG_DEBUG,
                 "[PKT] url=%s t=%+4lldms pts=%.3f size=%5d vq=%d aq=%d\n",
                 is->filename ? is->filename : "(null)",
                 (long long)delta_ms,
                 pkt_ts != AV_NOPTS_VALUE
                     ? pkt_ts * av_q2d(ic->streams[pkt->stream_index]->time_base)
                     : -1.0,
                 pkt->size, is->videoq.nb_packets, is->audioq.nb_packets);
          last_log_time = now_us;
        }
        last_pkt_time = now_us;
      }
        stats_input(&is->stats, 1, pkt->size);
        packet_queue_put(&is->videoq, pkt);
    } else if (pkt->stream_index == is->subtitle_stream && pkt_in_play_range) {
      packet_queue_put(&is->subtitleq, pkt);
    } else {
      av_packet_unref(pkt);
    }
  }

  ret = 0;
fail:
  if (ic && !is->ic)
    avformat_close_input(&ic);

  av_packet_free(&pkt);
  av_dict_free(&format_opts);

  if (ret != 0 && !is->abort_request && !is->read_abort_request)
    player_set_state(is, PLAYER_STATE_ERROR);

  return 0;
}



void stream_cycle_channel(Player *is, int codec_type) {
  AVFormatContext *ic = is->ic;
  int start_index, stream_index;
  int old_index;
  AVStream *st;
  AVProgram *p = NULL;
  int nb_streams = is->ic->nb_streams;

  if (codec_type == AVMEDIA_TYPE_VIDEO) {
    start_index = is->last_video_stream;
    old_index = is->video_stream;
  } else if (codec_type == AVMEDIA_TYPE_AUDIO) {
    start_index = is->last_audio_stream;
    old_index = is->audio_stream;
  } else {
    start_index = is->last_subtitle_stream;
    old_index = is->subtitle_stream;
  }
  stream_index = start_index;

  if (codec_type != AVMEDIA_TYPE_VIDEO && is->video_stream != -1) {
    p = av_find_program_from_stream(ic, NULL, is->video_stream);
    if (p) {
      nb_streams = p->nb_stream_indexes;
      for (start_index = 0; start_index < nb_streams; start_index++)
        if (p->stream_index[start_index] == stream_index)
          break;
      if (start_index == nb_streams)
        start_index = -1;
      stream_index = start_index;
    }
  }

  for (;;) {
    if (++stream_index >= nb_streams) {
      if (codec_type == AVMEDIA_TYPE_SUBTITLE) {
        stream_index = -1;
        is->last_subtitle_stream = -1;
        goto the_end;
      }
      if (start_index == -1)
        return;
      stream_index = 0;
    }
    if (stream_index == start_index)
      return;
    st = is->ic->streams[p ? p->stream_index[stream_index] : stream_index];
    if (st->codecpar->codec_type == codec_type) {
      /* check that parameters are OK */
      switch (codec_type) {
      case AVMEDIA_TYPE_AUDIO:
        if (st->codecpar->sample_rate != 0 &&
            st->codecpar->ch_layout.nb_channels != 0)
          goto the_end;
        break;
      case AVMEDIA_TYPE_VIDEO:
      case AVMEDIA_TYPE_SUBTITLE:
        goto the_end;
      default:
        break;
      }
    }
  }
the_end:
  if (p && stream_index != -1)
    stream_index = p->stream_index[stream_index];
  av_log(NULL, AV_LOG_DEBUG, "Switch %s stream from #%d to #%d\n",
         av_get_media_type_string(codec_type), old_index, stream_index);

  stream_component_close(is, old_index);
  stream_component_open(is, stream_index);
}

int player_seek_chapter(Player *player, int incr) {
  int64_t pos;
  int i;

  if (!player || !player->ic || !player->ic->nb_chapters)
    return -1;

  pos = get_master_clock(player) * AV_TIME_BASE;

  /* find the current chapter */
  for (i = 0; i < player->ic->nb_chapters; i++) {
    AVChapter *ch = player->ic->chapters[i];
    if (av_compare_ts(pos, AV_TIME_BASE_Q, ch->start, ch->time_base) < 0) {
      i--;
      break;
    }
  }

  i += incr;
  i = FFMAX(i, 0);
  if (i >= (int)player->ic->nb_chapters)
    return -1;

  av_log(NULL, AV_LOG_VERBOSE, "Seeking to chapter %d\n", i);
  player_seek(player, av_rescale_q(player->ic->chapters[i]->start,
                                      player->ic->chapters[i]->time_base,
                                      AV_TIME_BASE_Q) /
                             (double)AV_TIME_BASE);
  return 0;
}

int player_seek(Player *player, double seconds) {
  if (!player || !player->ic)
    return -1;
  if (player->is_client_source)
    return -1; /* live client source is not seekable */

  int64_t pos = (int64_t)(seconds * AV_TIME_BASE);
  if (player->ic->start_time != AV_NOPTS_VALUE)
    pos += player->ic->start_time;

  player->seek_pos = pos;
  player->seek_rel = 0;
  player->seek_flags = AVSEEK_FLAG_BACKWARD;
  player->seek_req = 1;

  player->seek_target_time = (double)pos / AV_TIME_BASE;
  ffp_cond_signal(player->continue_read_thread);
  return 0;
}

int player_seek_relative(Player *player, double offset) {
  if (!player || !player->ic)
    return -1;
  if (player->is_client_source)
    return -1;

  double pos = get_master_clock(player);
  if (isnan(pos))
    pos = (double)player->seek_pos / AV_TIME_BASE;
  pos += offset;
  if (player->ic->start_time != AV_NOPTS_VALUE &&
      pos < player->ic->start_time / (double)AV_TIME_BASE)
    pos = player->ic->start_time / (double)AV_TIME_BASE;
  return player_seek(player, pos);
}
