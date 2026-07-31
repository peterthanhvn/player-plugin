/*
 * Simple Player Library — Implementation
 *
 * Pipeline:
 *   player_open(url)
 *       ↓
 *   avformat_open_input → find video stream → open decoder
 *       ↓
 *   [Read Thread]   → av_read_frame()      → Packet Queue
 *       ↓
 *   [Decode Thread] → avcodec_send/receive  → sws_scale(YUV→RGB24)
 *       ↓
 *   frame_callback / player_get_frame()
 */

#include "player.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>

/* ============================================================================
 * PACKET QUEUE — thread-safe queue between read and decode threads
 * ============================================================================
 */

typedef struct PacketNode {
  AVPacket *pkt;
  struct PacketNode *next;
} PacketNode;

typedef struct {
  PacketNode *head, *tail;
  int count;
  int max_count;
  int abort;
  int total_in, total_out; /* cumulative packets pushed / popped */
  pthread_mutex_t mutex;
  pthread_cond_t cond;
} PacketQueue;

static void pq_init(PacketQueue *q, int max_count) {
  memset(q, 0, sizeof(*q));
  q->max_count = max_count;
  pthread_mutex_init(&q->mutex, NULL);
  pthread_cond_init(&q->cond, NULL);
}

static void pq_flush(PacketQueue *q) {
  pthread_mutex_lock(&q->mutex);
  PacketNode *node = q->head;
  while (node) {
    PacketNode *next = node->next;
    av_packet_free(&node->pkt);
    free(node);
    node = next;
  }
  q->head = q->tail = NULL;
  q->count = 0;
  pthread_mutex_unlock(&q->mutex);
}

static void pq_destroy(PacketQueue *q) {
  pq_flush(q);
  pthread_mutex_destroy(&q->mutex);
  pthread_cond_destroy(&q->cond);
}

/* Snapshot the queue depth. Also fills the cumulative in/out counters when
 * total_in / total_out are non-NULL. */
static int pq_count(PacketQueue *q, int *total_in, int *total_out) {
  pthread_mutex_lock(&q->mutex);
  int count = q->count;
  if (total_in)  *total_in  = q->total_in;
  if (total_out) *total_out = q->total_out;
  pthread_mutex_unlock(&q->mutex);
  return count;
}

static void pq_abort(PacketQueue *q) {
  pthread_mutex_lock(&q->mutex);
  q->abort = 1;
  pthread_cond_broadcast(&q->cond);
  pthread_mutex_unlock(&q->mutex);
}

/* Push a packet. Blocks if queue is full. Returns -1 if aborted. */
static int pq_push(PacketQueue *q, AVPacket *pkt) {
  PacketNode *node = malloc(sizeof(PacketNode));
  node->pkt = av_packet_alloc();
  av_packet_move_ref(node->pkt, pkt);
  node->next = NULL;

  pthread_mutex_lock(&q->mutex);

  while (q->count >= q->max_count && !q->abort)
    pthread_cond_wait(&q->cond, &q->mutex);

  if (q->abort) {
    av_packet_free(&node->pkt);
    free(node);
    pthread_mutex_unlock(&q->mutex);
    return -1;
  }

  if (!q->tail)
    q->head = q->tail = node;
  else {
    q->tail->next = node;
    q->tail = node;
  }
  q->count++;
  printf("[player] q->count++: %d\n",q->count);
  q->total_in++;

  pthread_cond_signal(&q->cond);
  pthread_mutex_unlock(&q->mutex);
  return 0;
}

/* Pop a packet. Blocks if queue is empty. Returns -1 if aborted. */
static int pq_pop(PacketQueue *q, AVPacket *pkt) {
  pthread_mutex_lock(&q->mutex);

  while (q->count == 0 && !q->abort)
    pthread_cond_wait(&q->cond, &q->mutex);

  if (q->abort && q->count == 0) {
    pthread_mutex_unlock(&q->mutex);
    return -1;
  }

  PacketNode *node = q->head;
  q->head = node->next;
  if (!q->head)
    q->tail = NULL;
  q->count--;
  q->total_out++;

  av_packet_move_ref(pkt, node->pkt);
  av_packet_free(&node->pkt);
  free(node);

  pthread_cond_signal(&q->cond);
  pthread_mutex_unlock(&q->mutex);
  return 0;
}

/* ============================================================================
 * PLAYER STRUCT
 * ============================================================================
 */

struct Player {
  /* FFmpeg contexts */
  AVFormatContext *fmt_ctx;
  int video_stream_idx;
  AVCodecContext *codec_ctx;
  struct SwsContext *sws_ctx;
  int sws_src_w, sws_src_h;
  int sws_src_fmt;

  /* Video info */
  int width, height;
  int src_w, src_h;
  volatile int display_w, display_h;
  double fps;

  /* Threads */
  pthread_t read_tid;
  pthread_t decode_tid;
  volatile int running;

  /* Packet queue */
  PacketQueue pkt_queue;

  /* Output frame buffers */
  uint8_t *decode_buf;
  uint8_t *read_buf;
  int frame_size;
  int has_new_frame;
  pthread_mutex_t frame_mutex;

  /* Callback */
  player_frame_callback frame_cb;
  void *cb_user_data;
};

/* Interrupt callback — unblocks av_read_frame when player is closing */
static int decode_interrupt_cb(void *ctx) {
  Player *p = (Player *)ctx;
  return p->running ? 0 : 1;
}

/* ============================================================================
 * PIXEL FORMAT HELPERS
 * ============================================================================
 */

static enum AVPixelFormat normalize_pix_fmt(enum AVPixelFormat fmt) {
  switch (fmt) {
  case AV_PIX_FMT_YUVJ420P: return AV_PIX_FMT_YUV420P;
  case AV_PIX_FMT_YUVJ422P: return AV_PIX_FMT_YUV422P;
  case AV_PIX_FMT_YUVJ444P: return AV_PIX_FMT_YUV444P;
  case AV_PIX_FMT_YUVJ440P: return AV_PIX_FMT_YUV440P;
  default:                   return fmt;
  }
}

static int ensure_sws_and_buffers(Player *p, AVFrame *frame) {
  enum AVPixelFormat src_fmt = normalize_pix_fmt(frame->format);
  int w = frame->width;
  int h = frame->height;

  int out_w = (p->display_w > 0) ? p->display_w : w;
  int out_h = (p->display_h > 0) ? p->display_h : h;

  if (p->sws_ctx && p->sws_src_w == w && p->sws_src_h == h &&
      p->sws_src_fmt == (int)src_fmt && p->width == out_w && p->height == out_h)
    return 0;

  p->src_w = w;
  p->src_h = h;

  printf("[player] sws init: %dx%d -> %dx%d fmt=%d\n", w, h, out_w, out_h, src_fmt);

  if (p->sws_ctx)
    sws_freeContext(p->sws_ctx);

  p->sws_ctx = sws_getContext(w, h, src_fmt, out_w, out_h, AV_PIX_FMT_RGB24,
                              SWS_BILINEAR, NULL, NULL, NULL);
  if (!p->sws_ctx) {
    printf("[player] sws_getContext failed!\n");
    return -1;
  }

  p->sws_src_w = w;
  p->sws_src_h = h;
  p->sws_src_fmt = (int)src_fmt;

  int new_size = out_w * out_h * 3;

  if (new_size != p->frame_size) {
    pthread_mutex_lock(&p->frame_mutex);

    if (p->decode_buf) av_free(p->decode_buf);
    if (p->read_buf)   av_free(p->read_buf);

    p->decode_buf = (uint8_t *)av_malloc(new_size);
    p->read_buf   = p->frame_cb ? NULL : (uint8_t *)av_malloc(new_size);

    int alloc_ok = p->decode_buf && (p->frame_cb || p->read_buf);
    if (alloc_ok) {
      memset(p->decode_buf, 0, new_size);
      if (p->read_buf) memset(p->read_buf, 0, new_size);
      printf("[player] allocated buffers: %d bytes\n", new_size);
    } else {
      printf("[player] FAILED to allocate buffers: %d bytes\n", new_size);
      if (p->decode_buf) { av_free(p->decode_buf); p->decode_buf = NULL; }
      if (p->read_buf)   { av_free(p->read_buf);   p->read_buf   = NULL; }
    }

    p->frame_size    = new_size;
    p->has_new_frame = 0;

    pthread_mutex_unlock(&p->frame_mutex);
  }

  p->width  = out_w;
  p->height = out_h;

  return 0;
}

/* ============================================================================
 * READ THREAD — reads packets from the demuxer and pushes to the queue
 * ============================================================================
 */

static void *read_thread_func(void *arg) {
  Player *p = (Player *)arg;
  AVPacket *pkt = av_packet_alloc();

  /* Queue-depth stats, reported once per second */
  int64_t last_log = av_gettime_relative();
  int last_in = 0, last_out = 0;

  printf("[player] read thread started\n");

  while (p->running) {
    int ret = av_read_frame(p->fmt_ctx, pkt);
    if (ret < 0) {
      /* EOF or network error — stop. */
      break;
    }

    if (pkt->stream_index == p->video_stream_idx) {
      if (pq_push(&p->pkt_queue, pkt) < 0) {
        av_packet_unref(pkt);
        break;
      }

      int64_t now = av_gettime_relative();
      if (now - last_log >= 1000000) {
        int total_in, total_out;
        int count = pq_count(&p->pkt_queue, &total_in, &total_out);
        // printf("[player] queue: %d/%d packets  (in=%d out=%d per sec)\n",
        //        count, p->pkt_queue.max_count, total_in - last_in,
        //        total_out - last_out);
        last_in  = total_in;
        last_out = total_out;
        last_log = now;
      }
    } else {
      av_packet_unref(pkt);
    }
  }

  pq_abort(&p->pkt_queue);
  av_packet_free(&pkt);
  printf("[player] read thread exited\n");
  return NULL;
}

/* ============================================================================
 * DECODE THREAD — decodes packets into RGB frames
 * ============================================================================
 */

static void *decode_thread_func(void *arg) {
  Player *p = (Player *)arg;
  AVPacket *pkt = av_packet_alloc();
  AVFrame *frame = av_frame_alloc();

  printf("[player] decode thread started\n");

  while (p->running) {
    if (pq_pop(&p->pkt_queue, pkt) < 0)
      break;

    int ret = avcodec_send_packet(p->codec_ctx, pkt);
    av_packet_unref(pkt);
    if (ret < 0)
      continue;

    while (ret >= 0) {
      ret = avcodec_receive_frame(p->codec_ctx, frame);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
        break;
      if (ret < 0)
        break;

      if (ensure_sws_and_buffers(p, frame) < 0) {
        av_frame_unref(frame);
        continue;
      }

      uint8_t *dst_data[1]    = {p->decode_buf};
      int      dst_linesize[1] = {p->width * 3};

      if (p->sws_ctx && p->decode_buf) {
        sws_scale(p->sws_ctx, (const uint8_t *const *)frame->data,
                  frame->linesize, 0, frame->height, dst_data, dst_linesize);
      }

      if (p->frame_cb) {
        p->frame_cb(p->cb_user_data, p->decode_buf, p->frame_size,
                    p->width, p->height);
      } else {
        pthread_mutex_lock(&p->frame_mutex);
        if (p->read_buf && p->decode_buf) {
          memcpy(p->read_buf, p->decode_buf, p->frame_size);
          p->has_new_frame = 1;
        }
        pthread_mutex_unlock(&p->frame_mutex);
      }

      av_frame_unref(frame);
    }
  }

  av_packet_free(&pkt);
  av_frame_free(&frame);
  printf("[player] decode thread exited\n");
  return NULL;
}

/* ============================================================================
 * PUBLIC API
 * ============================================================================
 */

PLAYER_API Player *player_create(void) {
  Player *p = calloc(1, sizeof(Player));
  if (!p)
    return NULL;
  pthread_mutex_init(&p->frame_mutex, NULL);
  return p;
}

PLAYER_API void player_destroy(Player *p) {
  if (!p)
    return;
  player_close(p);
  pthread_mutex_destroy(&p->frame_mutex);
  free(p);
}

PLAYER_API int player_open(Player *p, const char *url, const char *id,
                           int index) {
  (void)id;
  (void)index;

  if (!p) {
    fprintf(stderr, "[player] player_open: p is NULL\n");
    return -1;
  }
  if (!url) {
    fprintf(stderr, "[player] player_open: url is NULL\n");
    return -1;
  }

  if (p->running)
    player_close(p);

  printf("[player] opening: %s\n", url);

  /* Allocate format context with interrupt callback so av_read_frame
   * can be unblocked cleanly on player_close. */
  AVFormatContext *fmt_ctx = avformat_alloc_context();
  fmt_ctx->interrupt_callback.callback = decode_interrupt_cb;
  fmt_ctx->interrupt_callback.opaque   = p;

  /* RTSP options */
  AVDictionary *opts = NULL;
  av_dict_set(&opts, "rtsp_transport", "tcp", 0);
  av_dict_set(&opts, "stimeout",       "5000000", 0); /* 5 s */

  p->running = 1; /* must be 1 before open so interrupt_cb returns 0 */

  int ret = avformat_open_input(&fmt_ctx, url, NULL, &opts);
  av_dict_free(&opts);
  if (ret < 0) {
    char errbuf[128];
    av_strerror(ret, errbuf, sizeof(errbuf));
    fprintf(stderr, "[player] avformat_open_input failed: %s\n", errbuf);
    p->running = 0;
    avformat_free_context(fmt_ctx);
    return ret;
  }

  ret = avformat_find_stream_info(fmt_ctx, NULL);
  if (ret < 0) {
    fprintf(stderr, "[player] avformat_find_stream_info failed\n");
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return ret;
  }

  /* Find the best video stream */
  int video_idx = av_find_best_stream(fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
  if (video_idx < 0) {
    fprintf(stderr, "[player] no video stream found\n");
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return -1;
  }

  AVCodecParameters *codecpar = fmt_ctx->streams[video_idx]->codecpar;
  const AVCodec *codec = avcodec_find_decoder(codecpar->codec_id);
  if (!codec) {
    fprintf(stderr, "[player] decoder not found for codec_id %d\n", codecpar->codec_id);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return -1;
  }

  AVCodecContext *codec_ctx = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(codec_ctx, codecpar);
  codec_ctx->thread_count = 2;

  ret = avcodec_open2(codec_ctx, codec, NULL);
  if (ret < 0) {
    fprintf(stderr, "[player] avcodec_open2 failed: %d\n", ret);
    avcodec_free_context(&codec_ctx);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return ret;
  }

  /* Calculate FPS from stream metadata */
  AVStream *st = fmt_ctx->streams[video_idx];
  double fps = 0.0;
  if (st->avg_frame_rate.den && st->avg_frame_rate.num)
    fps = av_q2d(st->avg_frame_rate);
  else if (st->r_frame_rate.den && st->r_frame_rate.num)
    fps = av_q2d(st->r_frame_rate);

  p->fmt_ctx          = fmt_ctx;
  p->video_stream_idx = video_idx;
  p->codec_ctx        = codec_ctx;
  p->width            = codec_ctx->width;
  p->height           = codec_ctx->height;
  p->fps              = fps;
  p->sws_ctx          = NULL;
  p->decode_buf       = NULL;
  p->read_buf         = NULL;
  p->frame_size       = 0;
  p->has_new_frame    = 0;
  p->src_w            = 0;
  p->src_h            = 0;

  printf("[player] codec opened: %s, %dx%d @ %.2f fps\n",
         codec->name, p->width, p->height, fps);

  pq_init(&p->pkt_queue, 64);
  pthread_create(&p->read_tid,   NULL, read_thread_func,   p);
  pthread_create(&p->decode_tid, NULL, decode_thread_func, p);

  printf("[player] started\n");
  return 0;
}

PLAYER_API void player_close(Player *p) {
  if (!p || !p->running)
    return;

  printf("[player] closing...\n");

  /* Signal both threads to stop.
   * decode_interrupt_cb returns 1 when running==0, which unblocks av_read_frame. */
  p->running = 0;
  pq_abort(&p->pkt_queue);

  pthread_join(p->read_tid,   NULL);
  pthread_join(p->decode_tid, NULL);

  int total_in, total_out;
  int left = pq_count(&p->pkt_queue, &total_in, &total_out);
  printf("[player] queue: %d packets left at close (in=%d out=%d)\n",
         left, total_in, total_out);

  pq_destroy(&p->pkt_queue);

  if (p->sws_ctx) {
    sws_freeContext(p->sws_ctx);
    p->sws_ctx = NULL;
  }
  if (p->codec_ctx) {
    avcodec_free_context(&p->codec_ctx);
  }
  if (p->fmt_ctx) {
    avformat_close_input(&p->fmt_ctx);
  }
  if (p->decode_buf) {
    av_free(p->decode_buf);
    p->decode_buf = NULL;
  }
  if (p->read_buf) {
    av_free(p->read_buf);
    p->read_buf = NULL;
  }

  p->has_new_frame = 0;
  printf("[player] closed\n");
}

PLAYER_API int player_get_frame(Player *p, uint8_t *out_buf, int buf_size,
                                int *width, int *height) {
  if (!p || !p->running || !out_buf)
    return 0;

  pthread_mutex_lock(&p->frame_mutex);

  if (!p->has_new_frame || !p->read_buf) {
    pthread_mutex_unlock(&p->frame_mutex);
    return 0;
  }

  if (buf_size < p->frame_size) {
    pthread_mutex_unlock(&p->frame_mutex);
    return 0;
  }

  memcpy(out_buf, p->read_buf, p->frame_size);
  *width  = p->width;
  *height = p->height;
  p->has_new_frame = 0;

  pthread_mutex_unlock(&p->frame_mutex);
  return 1;
}

PLAYER_API int player_get_frame_size(Player *p) {
  return p ? p->frame_size : 0;
}

PLAYER_API int    player_get_width(Player *p)  { return p ? p->width  : 0;   }
PLAYER_API int    player_get_height(Player *p) { return p ? p->height : 0;   }
PLAYER_API double player_get_fps(Player *p)    { return p ? p->fps    : 0.0; }
PLAYER_API int    player_is_running(Player *p) { return p ? p->running : 0;  }

PLAYER_API void player_set_frame_callback(Player *p, player_frame_callback cb,
                                          void *user_data) {
  if (!p)
    return;
  p->frame_cb      = cb;
  p->cb_user_data  = user_data;
}

PLAYER_API void player_set_display_size(Player *p, int w, int h) {
  if (!p)
    return;
  p->display_w = w;
  p->display_h = h;
  p->sws_src_w = 0; /* force sws recreation on next frame */
  p->sws_src_h = 0;
}

PLAYER_API int player_get_src_width(Player *p)  { return p ? p->src_w : 0; }
PLAYER_API int player_get_src_height(Player *p) { return p ? p->src_h : 0; }
