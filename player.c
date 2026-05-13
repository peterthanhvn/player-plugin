/*
 * Simple Player Library — Implementation
 *
 * Pipeline:
 *   player_open(url)
 *       ↓
 *   [Read Thread]   → av_read_frame()      → Packet Queue
 *       ↓
 *   [Decode Thread] → avcodec_send/receive  → sws_scale(YUV→RGB24)
 *       ↓
 *   [Double Buffer] → player_get_frame()    → Python/App
 *
 * All in one file for simplicity (~350 lines).
 */

#include "player.h"
#include "client.h"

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
 *
 *   Read Thread --push--> [PacketQueue] --pop--> Decode Thread
 *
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
  int abort; /* set to 1 to unblock all waiters */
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

  /* Wait if queue is full */
  while (q->count >= q->max_count && !q->abort)
    pthread_cond_wait(&q->cond, &q->mutex);

  if (q->abort) {
    av_packet_free(&node->pkt);
    free(node);
    pthread_mutex_unlock(&q->mutex);
    return -1;
  }

  /* Enqueue */
  if (!q->tail)
    q->head = q->tail = node;
  else {
    q->tail->next = node;
    q->tail = node;
  }
  q->count++;

  pthread_cond_signal(&q->cond); /* wake up consumer */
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

  /* Dequeue */
  PacketNode *node = q->head;
  q->head = node->next;
  if (!q->head)
    q->tail = NULL;
  q->count--;

  av_packet_move_ref(pkt, node->pkt);
  av_packet_free(&node->pkt);
  free(node);

  pthread_cond_signal(&q->cond); /* wake up producer if was full */
  pthread_mutex_unlock(&q->mutex);
  return 0;
}

/* ============================================================================
 * PLAYER STRUCT
 * ============================================================================
 */

struct Player {
  /* FFmpeg contexts */
  AVCodecContext *codec_ctx;
  struct SwsContext *sws_ctx;
  int sws_src_w, sws_src_h; /* dimensions sws_ctx was created for */
  int sws_src_fmt;          /* pixel format sws_ctx was created for */

  /* Video info */
  int width, height; /* current output dimensions (after display scaling) */
  int src_w, src_h;  /* original source frame dimensions */
  volatile int display_w,
      display_h; /* requested output size (0 = use source) */
  double fps;

  /* Threads */
  pthread_t decode_tid;
  volatile int running;

  /* Packet queue (read → decode) */
  PacketQueue pkt_queue;

  /* Output frame buffer
   *   - decode writes to decode_buf (its own private buffer)
   *   - after sws_scale, copies to read_buf under mutex
   *   - player_get_frame returns pointer to read_buf
   *   This avoids race conditions: decode and Python never access the same
   * buffer
   */
  uint8_t *decode_buf; /* decode thread writes here (private, no lock needed) */
  uint8_t *read_buf;   /* player_get_frame returns this (protected by mutex) */
  int frame_size;      /* width * height * 3 (RGB24) */
  int has_new_frame;   /* flag: new frame available for reading */
  pthread_mutex_t frame_mutex;

  Client client;

  /* Callback */
  player_frame_callback frame_cb;
  void *cb_user_data;
};

/*
 * Normalize deprecated YUVJ pixel formats to their standard equivalents.
 * YUVJ420P → YUV420P, etc. This avoids the "deprecated pixel format" warning
 * and prevents potential issues with sws_scale.
 */
static enum AVPixelFormat normalize_pix_fmt(enum AVPixelFormat fmt) {
  switch (fmt) {
  case AV_PIX_FMT_YUVJ420P:
    return AV_PIX_FMT_YUV420P;
  case AV_PIX_FMT_YUVJ422P:
    return AV_PIX_FMT_YUV422P;
  case AV_PIX_FMT_YUVJ444P:
    return AV_PIX_FMT_YUV444P;
  case AV_PIX_FMT_YUVJ440P:
    return AV_PIX_FMT_YUV440P;
  default:
    return fmt;
  }
}

/*
 * (Re)create sws_ctx and buffers if frame dimensions/format changed.
 * Called from decode thread on each decoded frame.
 */
static int ensure_sws_and_buffers(Player *p, AVFrame *frame) {
  enum AVPixelFormat src_fmt = normalize_pix_fmt(frame->format);
  int w = frame->width;
  int h = frame->height;

  /* Output dimensions: use display size if set, otherwise source */
  int out_w = (p->display_w > 0) ? p->display_w : w;
  int out_h = (p->display_h > 0) ? p->display_h : h;

  /* Already matching? */
  if (p->sws_ctx && p->sws_src_w == w && p->sws_src_h == h &&
      p->sws_src_fmt == (int)src_fmt && p->width == out_w && p->height == out_h)
    return 0;

  p->src_w = w;
  p->src_h = h;

  printf("[player] sws init: %dx%d -> %dx%d fmt=%d\n", w, h, out_w, out_h,
         src_fmt);

  /* Free old */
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

  /* Reallocate output buffers */
  int new_size = out_w * out_h * 3;

  if (new_size != p->frame_size) {
    pthread_mutex_lock(&p->frame_mutex);

    if (p->decode_buf)
      av_free(p->decode_buf);
    if (p->read_buf)
      av_free(p->read_buf);

    p->decode_buf = (uint8_t *)av_malloc(new_size);
    /* read_buf is only needed for polling mode (player_get_frame).
     * Skip the allocation when a callback is registered. */
    p->read_buf = p->frame_cb ? NULL : (uint8_t *)av_malloc(new_size);

    int alloc_ok = p->decode_buf && (p->frame_cb || p->read_buf);
    if (alloc_ok) {
      memset(p->decode_buf, 0, new_size);
      if (p->read_buf)
        memset(p->read_buf, 0, new_size);
      printf("[player] allocated buffers: %d bytes\n", new_size);
    } else {
      printf("[player] FAILED to allocate buffers: %d bytes\n", new_size);
      if (p->decode_buf) {
        av_free(p->decode_buf);
        p->decode_buf = NULL;
      }
      if (p->read_buf) {
        av_free(p->read_buf);
        p->read_buf = NULL;
      }
    }

    p->frame_size = new_size;
    p->has_new_frame = 0;

    pthread_mutex_unlock(&p->frame_mutex);
  }

  /* Update output dimensions */
  p->width = out_w;
  p->height = out_h;

  return 0;
}

/* ============================================================================
 * DECODE THREAD — decodes packets into RGB frames
 *
 *   Loop: pop packet → avcodec_send/receive → sws_scale → write to buffer
 *
 * ============================================================================
 */

static void *decode_thread_func(void *arg) {
  Player *p = (Player *)arg;
  AVPacket *pkt = av_packet_alloc();
  AVFrame *frame = av_frame_alloc();

  printf("[player] decode thread started\n");

  while (p->running) {
    /* Get next packet from queue (blocks if empty) */
    if (pq_pop(&p->pkt_queue, pkt) < 0)
      break; /* aborted */

    /* Send packet to decoder */
    int ret = avcodec_send_packet(p->codec_ctx, pkt);
    av_packet_unref(pkt);
    if (ret < 0)
      continue;

    /* Receive all decoded frames from this packet */
    while (ret >= 0) {
      ret = avcodec_receive_frame(p->codec_ctx, frame);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
        break;
      if (ret < 0)
        break;

      /*
       * Ensure sws_ctx matches this frame's actual format/size.
       * On first frame (or resolution change), this creates/recreates
       * the converter and reallocates output buffers.
       */
      if (ensure_sws_and_buffers(p, frame) < 0) {
        av_frame_unref(frame);
        continue;
      }

      /*
       * Convert YUV → RGB24 into decode_buf (private to this thread).
       */
      uint8_t *dst_data[1] = {p->decode_buf};
      int dst_linesize[1] = {p->width * 3};

      if (p->sws_ctx && p->decode_buf) {
        sws_scale(p->sws_ctx, (const uint8_t *const *)frame->data,
                  frame->linesize, 0, frame->height, dst_data, dst_linesize);
      }

      /*
       * Deliver frame:
       *  - Callback mode: call directly on decode_buf — no copy needed.
       *    decode_buf is private to this thread; callback must not hold the
       * ptr.
       *  - Polling mode: copy to read_buf under mutex so player_get_frame
       *    can safely read from a different thread.
       */
      if (p->frame_cb) {
        p->frame_cb(p->cb_user_data, p->decode_buf, p->frame_size, p->width,
                    p->height);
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

static void player_client_data_cb(void *user_data, int32_t stream_index,
                                  int64_t pts, uint8_t *data, size_t size) {
  Player *p = (Player *)user_data;
  if (!p->running)
    return;

  AVPacket *pkt = av_packet_alloc();
  if (!pkt)
    return;

  if (av_new_packet(pkt, (int)size) < 0) {
    av_packet_free(&pkt);
    return;
  }

  memcpy(pkt->data, data, size);
  pkt->pts = pts;
  pkt->dts = pts;
  pkt->stream_index = stream_index;

  if (pq_push(&p->pkt_queue, pkt) < 0) {
    av_packet_free(&pkt);
  }
}

PLAYER_API int player_open(Player *p, const char *url, const char *id,
                           int index) {
  if (!p) {
    fprintf(stderr, "[player] player_open: handle p is NULL!\n");
    return -1;
  }
  if (!url) {
    fprintf(stderr, "[player] player_open: url is NULL!\n");
    return -1;
  }

  /* If already open, close first */
  if (p->running)
    player_close(p);

  printf("[player] opening: %s\n", url);

  /* Initialize client */
  memset(&p->client, 0, sizeof(p->client));
  p->client.id = strdup(id);
  p->client.user_data = p;
  p->client.data_cb = player_client_data_cb;

  // Extract IP/Port from URL if needed, but for now use fixed as in client.c
  int conn_ret = client_connect(&p->client, "192.168.1.212", 9002, id, index);
  if (conn_ret < 0) {
    fprintf(stderr, "[player] client_connect failed (ret=%d)\n", conn_ret);
    return -1;
  }
  char *play_res = client_play(&p->client);
  if (play_res)
    free(play_res);

  /* Copy dữ liệu sang một con trỏ mới để lưu trữ */
  AVCodecParameters *saved_par = avcodec_parameters_alloc();
  if (!saved_par) {
    fprintf(stderr, "[player] avcodec_parameters_alloc failed\n");
    client_disconnect(&p->client);
    return -1;
  }
  saved_par->codec_id = p->client.codec_id > 0 ? p->client.codec_id : 27;

  const AVCodec *codec = avcodec_find_decoder(saved_par->codec_id);
  if (!codec) {
    printf("[player] decoder not found for codec_id %d\n", saved_par->codec_id);
    avcodec_parameters_free(&saved_par);
    client_disconnect(&p->client);
    return -1;
  }

  p->codec_ctx = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(p->codec_ctx, saved_par);
  avcodec_parameters_free(&saved_par);
  p->codec_ctx->thread_count = 2;

  int ret = avcodec_open2(p->codec_ctx, codec, NULL);
  if (ret < 0) {
    printf("[player] avcodec_open2 failed: %d\n", ret);
    avcodec_free_context(&p->codec_ctx);
    client_disconnect(&p->client);
    return ret;
  }

  p->width = p->codec_ctx->width;
  p->height = p->codec_ctx->height;
  // p->fps = 13;

  printf("[player] codec opened, width=%d, height=%d\n", p->width, p->height);

  /*
   * NOTE: sws_ctx and output buffers are NOT created here.
   * They are lazy-initialized in the decode thread on the first frame,
   * because the actual pixel format and dimensions may differ from
   * what codecpar reports (common with H.264 YUVJ420P streams).
   */
  p->sws_ctx = NULL;
  p->decode_buf = NULL;
  p->read_buf = NULL;
  p->frame_size = 0;
  p->has_new_frame = 0;
  p->src_w = 0;
  p->src_h = 0;
  /* display_w/display_h are preserved across open/close so the caller
   * does not need to re-apply them after each player_open call. */

  pq_init(&p->pkt_queue, 64);
  p->running = 1;
  pthread_create(&p->decode_tid, NULL, decode_thread_func, p);

  printf("[player] started\n");
  return 0;
}

PLAYER_API void player_close(Player *p) {
  if (!p || !p->running)
    return;

  printf("[player] closing...\n");

  /* Signal threads to stop */
  p->running = 0;
  pq_abort(&p->pkt_queue);

  /* Wait for threads */
  pthread_join(p->decode_tid, NULL);

  /* Free resources */
  pq_destroy(&p->pkt_queue);

  if (p->sws_ctx) {
    sws_freeContext(p->sws_ctx);
    p->sws_ctx = NULL;
  }
  if (p->codec_ctx) {
    avcodec_free_context(&p->codec_ctx);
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
  client_disconnect(&p->client);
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

  /* Check caller buffer is large enough */
  if (buf_size < p->frame_size) {
    pthread_mutex_unlock(&p->frame_mutex);
    return 0;
  }

  /*
   * Copy frame data into caller's buffer while holding the lock.
   * After unlock, decode thread may overwrite read_buf, but caller's
   * buffer is safe — it's owned by the caller.
   */
  memcpy(out_buf, p->read_buf, p->frame_size);
  *width = p->width;
  *height = p->height;
  p->has_new_frame = 0;

  pthread_mutex_unlock(&p->frame_mutex);
  return 1;
}

PLAYER_API int player_get_frame_size(Player *p) {
  return p ? p->frame_size : 0;
}

PLAYER_API int player_get_width(Player *p) { return p ? p->width : 0; }

PLAYER_API int player_get_height(Player *p) { return p ? p->height : 0; }

PLAYER_API double player_get_fps(Player *p) { return p ? p->fps : 0.0; }

PLAYER_API int player_is_running(Player *p) { return p ? p->running : 0; }

PLAYER_API void player_set_frame_callback(Player *p, player_frame_callback cb,
                                          void *user_data) {
  if (!p)
    return;
  p->frame_cb = cb;
  p->cb_user_data = user_data;
}

PLAYER_API void player_set_display_size(Player *p, int w, int h) {
  if (!p)
    return;
  p->display_w = w;
  p->display_h = h;
  /* Force sws_ctx recreation on next frame by invalidating the cached src dims
   */
  p->sws_src_w = 0;
  p->sws_src_h = 0;
}

PLAYER_API int player_get_src_width(Player *p) { return p ? p->src_w : 0; }

PLAYER_API int player_get_src_height(Player *p) { return p ? p->src_h : 0; }
