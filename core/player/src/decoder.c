
#include "player_internal.h"

static DecodeWorkClass decoder_work_class(Decoder *d) {
  return d->hw_decoder &&
                 hw_decoder_backend(d->hw_decoder) != PLAYER_DECODE_SOFTWARE
             ? DECODE_WORK_HARDWARE : DECODE_WORK_SOFTWARE;
}

int decoder_init(Decoder *d, AVCodecContext *avctx, PacketQueue *queue,
                 FFPCond *empty_queue_cond) {
  memset(d, 0, sizeof(Decoder));
  d->pkt = av_packet_alloc();
  if (!d->pkt)
    return AVERROR(ENOMEM);
  d->avctx = avctx;
  d->queue = queue;
  d->empty_queue_cond = empty_queue_cond;
  d->start_pts = AV_NOPTS_VALUE;
  d->pkt_serial = -1;
  return 0;
}

int decoder_decode_frame(Decoder *d, AVFrame *frame, AVSubtitle *sub) {
  int ret = AVERROR(EAGAIN);
  for (;;) {
    if (d->queue->serial == d->pkt_serial) {
      do {
        if (d->queue->abort_request)
          return -1;

        switch (d->avctx->codec_type) {
        case AVMEDIA_TYPE_VIDEO:
          {
          DecodeWorkClass work_class = decoder_work_class(d);
          if (decode_scheduler_acquire(work_class, d->software_weight,
                                       &d->queue->abort_request) < 0)
            return -1;
          ret = avcodec_receive_frame(d->avctx, frame);
          decode_scheduler_release(work_class, d->software_weight);
          if (ret >= 0) {
            frame->pts = frame->best_effort_timestamp;
          }
          }
          break;
        case AVMEDIA_TYPE_AUDIO:
          ret = avcodec_receive_frame(d->avctx, frame);
          if (ret >= 0) {
            AVRational tb = (AVRational){1, frame->sample_rate};
            if (frame->pts != AV_NOPTS_VALUE)
              frame->pts = av_rescale_q(frame->pts, d->avctx->pkt_timebase, tb);
            else if (d->next_pts != AV_NOPTS_VALUE)
              frame->pts = av_rescale_q(d->next_pts, d->next_pts_tb, tb);
            if (frame->pts != AV_NOPTS_VALUE) {
              d->next_pts = frame->pts + frame->nb_samples;
              d->next_pts_tb = tb;
            }
          }
          break;
        default:
          break;
        }
        if (ret == AVERROR_EOF) {
          d->finished = d->pkt_serial;
          avcodec_flush_buffers(d->avctx);
          return 0;
        }
        if (ret >= 0) {
          return 1;
        }
      } while (ret != AVERROR(EAGAIN));
    }

    do {
      if (d->queue->nb_packets == 0)
        ffp_cond_signal(d->empty_queue_cond);
      if (d->packet_pending) {
        d->packet_pending = 0;
      } else {
        int old_serial = d->pkt_serial;
        if (packet_queue_get(d->queue, d->pkt, 1, &d->pkt_serial) < 0)
          return -1;
        if (old_serial != d->pkt_serial) {
          avcodec_flush_buffers(d->avctx);
          d->finished = 0;
          d->next_pts = d->start_pts;
          d->next_pts_tb = d->start_pts_tb;
        } else if (packet_queue_take_flush(d->queue)) {
          /* Vua nhay GOP o tang packet: don DPB nhung KHONG dung serial, de
           * video_thread khoi dung lai filter graph. */
          avcodec_flush_buffers(d->avctx);
        }
      }
      if (d->queue->serial == d->pkt_serial)
        break;
      av_packet_unref(d->pkt);
    } while (1);

    if (d->avctx->codec_type == AVMEDIA_TYPE_SUBTITLE) {
      int got_frame = 0;
      ret = avcodec_decode_subtitle2(d->avctx, sub, &got_frame, d->pkt);
      if (ret < 0) {
        ret = AVERROR(EAGAIN);
      } else {
        if (got_frame && !d->pkt->data) {
          d->packet_pending = 1;
        }
        ret = got_frame ? 0 : (d->pkt->data ? AVERROR(EAGAIN) : AVERROR_EOF);
      }
      av_packet_unref(d->pkt);
    } else {
      if (d->pkt->buf && !d->pkt->opaque_ref) {
        FrameData *fd;
        d->pkt->opaque_ref = av_buffer_allocz(sizeof(*fd));
        if (!d->pkt->opaque_ref)
          return AVERROR(ENOMEM);
        fd = (FrameData *)d->pkt->opaque_ref->data;
        fd->pkt_pos = d->pkt->pos;
      }

      DecodeWorkClass send_class = DECODE_WORK_SOFTWARE;
      if (d->avctx->codec_type == AVMEDIA_TYPE_VIDEO) {
        send_class = decoder_work_class(d);
        if (decode_scheduler_acquire(send_class, d->software_weight,
                                     &d->queue->abort_request) < 0)
          return -1;
      }
      int send_ret = avcodec_send_packet(d->avctx, d->pkt);
      if (d->avctx->codec_type == AVMEDIA_TYPE_VIDEO)
        decode_scheduler_release(send_class, d->software_weight);
      if (send_ret == AVERROR(EAGAIN)) {
        av_log(d->avctx, AV_LOG_ERROR,
               "Receive_frame and send_packet both returned EAGAIN, which is "
               "an API violation.\n");
        d->packet_pending = 1;
      } else {
        av_packet_unref(d->pkt);
      }
    }
  }
}

void decoder_destroy(Decoder *d) {
  av_packet_free(&d->pkt);
  avcodec_free_context(&d->avctx);
}

void decoder_abort(Decoder *d, FrameQueue *fq) {
  packet_queue_abort(d->queue);
  frame_queue_signal(fq);
  if (d->decoder_tid) {
    ffp_thread_wait(d->decoder_tid, NULL);
    d->decoder_tid = NULL;
  }
  packet_queue_flush(d->queue);
}

int decoder_start(Decoder *d, int (*fn)(void *), const char *thread_name,
                  void *arg) {
  packet_queue_start(d->queue);
  d->decoder_tid = ffp_thread_create(fn, thread_name, arg);
  if (!d->decoder_tid) {
    av_log(NULL, AV_LOG_ERROR, "ffp_thread_create(): %s\n", ffp_get_error());
    return AVERROR(ENOMEM);
  }
  return 0;
}
