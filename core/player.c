/*
 * Simple Player Library — Implementation
 *
 * Pipeline:
 *   player_open(url)
 *       ↓
 *   avformat_open_input → find video stream → open decoder
 *       ↓
 *   [Read Thread]   → av_read_frame()       → Packet Queue
 *       ↓
 *   [Decode Thread] → avcodec_send/receive  → chuẩn hoá format → Frame Slot
 *       ↓
 *   player_acquire_frame() (consumer tự upload lên GPU)
 */

#include "player.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d10_1.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>

#include "frame_slot.h"
#include "packet_queue.h"
#include "pix_fmt_map.h"
#include "thread_compat.h"

#define PACKET_QUEUE_MAX 64
#define ERROR_BUF_SIZE   192
#define PERF_LOG_INTERVAL_US 2000000
#define OPEN_TIMEOUT_US  20000000 /* 5 s cho toàn bộ giai đoạn mở */

/* ============================================================================
 * PLAYER STRUCT
 * ============================================================================
 */

struct Player {
  /* FFmpeg contexts */
  AVFormatContext *fmt_ctx;
  int              video_stream_idx;
  AVCodecContext  *codec_ctx;
  AVBufferRef     *hw_device_ctx;
  enum AVPixelFormat hw_pix_fmt;
  AVFrame         *hw_transfer_frame;
  int              hardware_decode_requested;
  volatile int32_t active_decode_backend;
  PlayerDecodeBackend configured_hw_backend;
  int              hardware_format_rejected;
  int              hardware_fallback_logged;
  void            *external_d3d11_device;
  int              performance_log;

  /* Đường chuyển đổi cho các pixel format lạ → I420 */
  struct SwsContext *sws_ctx;
  AVFrame           *conv_frame;
  int                sws_src_w, sws_src_h, sws_src_fmt;
  PlayerColorRange   sws_src_range; /* dải màu context hiện tại được tạo cho */

  /* Video info */
  int    width, height; /* kích thước nguồn */
  double fps;

  /* Threads */
  thread_t         read_tid;
  thread_t         decode_tid;
  volatile int     running; /* 1 khi thread đã được tạo và chưa join */
  volatile int32_t state;   /* PlayerState, đọc/ghi nguyên tử */

  /* Hạn chót (av_gettime_relative) cho giai đoạn mở; 0 = không giới hạn.
   * Đặt trước avformat_open_input và xoá về 0 ngay khi mở xong, nếu không
   * interrupt callback sẽ giết luôn av_read_frame của read thread. */
  volatile int64_t open_deadline;

  /* Bộ đệm lỗi bị luồng decode/read ghi trong khi GUI thread đọc, nên mọi truy
   * cập phải nằm dưới error_mutex. Đây là lý do player_get_error chép ra buffer
   * của người gọi thay vì trả con trỏ vào đây. */
  char    error[ERROR_BUF_SIZE];
  char    fallback_reason[ERROR_BUF_SIZE];
  mutex_t error_mutex;

  PacketQueue pkt_queue;
  FrameSlot   slot;
};

/* A single D3D11 device is shared by every Player. Creating one device per
 * camera exhausts driver resources quickly on large grids. The process-level
 * reference intentionally lives until DLL/process shutdown; each Player owns
 * an independent AVBufferRef cloned from it. */
static SRWLOCK      g_hw_device_lock = SRWLOCK_INIT;
static AVBufferRef *g_hw_device_ctx  = NULL;

static int acquire_shared_hardware_device(AVBufferRef **out) {
  int ret = 0;
  *out = NULL;

  AcquireSRWLockExclusive(&g_hw_device_lock);
  if (!g_hw_device_ctx)
    ret = av_hwdevice_ctx_create(&g_hw_device_ctx, AV_HWDEVICE_TYPE_D3D11VA,
                                 NULL, NULL, 0);
  if (ret >= 0) {
    *out = av_buffer_ref(g_hw_device_ctx);
    if (!*out)
      ret = AVERROR(ENOMEM);
  }
  ReleaseSRWLockExclusive(&g_hw_device_lock);
  return ret;
}

static int create_hardware_device_from_d3d11(void *native_device,
                                             AVBufferRef **out) {
  AVBufferRef *ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
  if (!ref)
    return AVERROR(ENOMEM);
  AVHWDeviceContext *base = (AVHWDeviceContext *)ref->data;
  AVD3D11VADeviceContext *d3d = (AVD3D11VADeviceContext *)base->hwctx;
  d3d->device = (ID3D11Device *)native_device;
  ID3D11Device_AddRef(d3d->device);
  ID3D11Device_GetImmediateContext(d3d->device, &d3d->device_context);

  ID3D10Multithread *multithread = NULL;
  if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(
          d3d->device_context, &IID_ID3D10Multithread,
          (void **)&multithread))) {
    ID3D10Multithread_SetMultithreadProtected(multithread, TRUE);
    ID3D10Multithread_Release(multithread);
  }

  const int ret = av_hwdevice_ctx_init(ref);
  if (ret < 0) {
    av_buffer_unref(&ref);
    return ret;
  }
  *out = ref;
  return 0;
}

static enum AVPixelFormat get_hardware_format(AVCodecContext *ctx,
                                               const enum AVPixelFormat *formats) {
  Player *p = (Player *)ctx->opaque;
  for (const enum AVPixelFormat *fmt = formats; *fmt != AV_PIX_FMT_NONE; ++fmt) {
    if (*fmt == p->hw_pix_fmt) {
      atom_store32(&p->active_decode_backend, p->configured_hw_backend);
      printf("[player] hardware decode active: %s\n",
             player_decode_backend_name(p->configured_hw_backend));
      return *fmt;
    }
  }

  /* FFmpeg calls get_format again after a hardware setup failure. Returning
   * NONE here makes every following packet fail with decode_slice_header/no
   * frame. Select the first CPU format so the same decoder can continue. */
  atom_store32(&p->active_decode_backend, PLAYER_DECODE_SOFTWARE);
  p->hardware_format_rejected = 1;
  MUTEX_LOCK(&p->error_mutex);
  snprintf(p->fallback_reason, sizeof(p->fallback_reason),
           "D3D11VA runtime format unavailable");
  MUTEX_UNLOCK(&p->error_mutex);
  for (const enum AVPixelFormat *fmt = formats; *fmt != AV_PIX_FMT_NONE; ++fmt) {
    const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(*fmt);
    if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
      if (!p->hardware_fallback_logged) {
        fprintf(stderr, "[player] D3D11VA runtime setup failed, using software decode\n");
        p->hardware_fallback_logged = 1;
      }
      return *fmt;
    }
  }

  fprintf(stderr, "[player] no usable hardware or software pixel format\n");
  return AV_PIX_FMT_NONE;
}

static int configure_hardware_decoder(Player *p, AVCodecContext *ctx,
                                      const AVCodec *codec,
                                      PlayerDecodeBackend backend) {
  const AVCodecHWConfig *config = NULL;
  for (int i = 0; (config = avcodec_get_hw_config(codec, i)) != NULL; ++i) {
    if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
        config->device_type == AV_HWDEVICE_TYPE_D3D11VA) {
      p->hw_pix_fmt = config->pix_fmt;
      break;
    }
  }
  if (!config)
    return AVERROR(ENOSYS);

  int ret = backend == PLAYER_DECODE_D3D11VA_QT
                ? create_hardware_device_from_d3d11(p->external_d3d11_device,
                                                    &p->hw_device_ctx)
                : acquire_shared_hardware_device(&p->hw_device_ctx);
  if (ret < 0)
    return ret;

  ctx->opaque        = p;
  ctx->get_format    = get_hardware_format;
  ctx->hw_device_ctx = av_buffer_ref(p->hw_device_ctx);
  if (!ctx->hw_device_ctx)
    return AVERROR(ENOMEM);
  p->configured_hw_backend = backend;
  p->hardware_format_rejected = 0;
  return 0;
}

static void reset_hardware_decoder(Player *p) {
  av_frame_free(&p->hw_transfer_frame);
  av_buffer_unref(&p->hw_device_ctx);
  p->hw_pix_fmt = AV_PIX_FMT_NONE;
  atom_store32(&p->active_decode_backend, PLAYER_DECODE_SOFTWARE);
  p->configured_hw_backend = PLAYER_DECODE_SOFTWARE;
  p->hardware_format_rejected = 0;
  p->hardware_fallback_logged = 0;
}

static void set_fallback_reason(Player *p, const char *reason) {
  MUTEX_LOCK(&p->error_mutex);
  snprintf(p->fallback_reason, sizeof(p->fallback_reason), "%s",
           reason ? reason : "");
  MUTEX_UNLOCK(&p->error_mutex);
}

static void set_hardware_failure(Player *p, PlayerDecodeBackend backend,
                                 const char *stage, int averr) {
  char errbuf[96];
  char reason[ERROR_BUF_SIZE];
  av_strerror(averr, errbuf, sizeof(errbuf));
  snprintf(reason, sizeof(reason), "%s %s failed: %s",
           player_decode_backend_name(backend), stage, errbuf);
  set_fallback_reason(p, reason);
  fprintf(stderr, "[player] %s; trying next decode backend\n", reason);
}

static void set_state(Player *p, PlayerState st) {
  atom_store32(&p->state, (int32_t)st);
}

/* Đặt chuỗi lỗi dưới khoá rồi chuyển state sang ERROR. */
static void set_error_str(Player *p, const char *msg) {
  MUTEX_LOCK(&p->error_mutex);
  snprintf(p->error, sizeof(p->error), "%s", msg);
  MUTEX_UNLOCK(&p->error_mutex);
  set_state(p, PLAYER_STATE_ERROR);
  fprintf(stderr, "[player] %s\n", msg);
}

static void set_error(Player *p, const char *prefix, int averr) {
  char errbuf[128];
  char msg[ERROR_BUF_SIZE];
  av_strerror(averr, errbuf, sizeof(errbuf));
  snprintf(msg, sizeof(msg), "%s: %s", prefix, errbuf);
  set_error_str(p, msg);
}

static void clear_error(Player *p) {
  MUTEX_LOCK(&p->error_mutex);
  p->error[0] = '\0';
  MUTEX_UNLOCK(&p->error_mutex);
}

/* Interrupt callback — gỡ kẹt av_read_frame khi đang đóng, và cắt giai đoạn mở
 * khi quá hạn.
 *
 * Hạn chót là cần thiết chứ không thừa: option timeout của từng protocol không
 * phủ hết mọi trường hợp (một host không định tuyến được có thể treo ở TCP
 * connect tới khi OS bỏ cuộc, hàng chục giây), và mỗi protocol lại có tên option
 * riêng. Đây là cơ chế duy nhất đảm bảo player_open luôn trả về đúng hẹn, bất kể
 * URL thuộc loại nào. */
static int decode_interrupt_cb(void *ctx) {
  Player *p = (Player *)ctx;
  if (!p->running)
    return 1;

  int64_t deadline = p->open_deadline;
  if (deadline != 0 && av_gettime_relative() > deadline)
    return 1;

  return 0;
}

/* ============================================================================
 * FORMAT CONVERSION — chỉ dùng cho pixel format mà GPU shader không hiểu
 * ============================================================================
 */

/* sws_scale frame → p->conv_frame (I420). Trả 0 nếu thành công.
 *
 * src_range là dải màu THẬT của nguồn, lấy từ pix_fmt_map. Bắt buộc phải truyền
 * vào sws_setColorspaceDetails: swscale chỉ tự suy ra dải màu từ TÊN format
 * (YUVJ* → full), nên với nguồn full-range mang tên thường — ví dụ HEVC Main10
 * cho yuv420p10le + color_range=JPEG — nó sẽ không đổi thang giá trị mẫu, và
 * frame ra vẫn là 0-255 trong khi ta lại gán nhãn LIMITED. */
static int convert_to_i420(Player *p, AVFrame *frame, PlayerColorRange src_range) {
  int w = frame->width;
  int h = frame->height;

  if (!p->sws_ctx || p->sws_src_w != w || p->sws_src_h != h ||
      p->sws_src_fmt != frame->format || p->sws_src_range != src_range) {
    if (p->sws_ctx)
      sws_freeContext(p->sws_ctx);

    p->sws_ctx = sws_getContext(w, h, frame->format, w, h, AV_PIX_FMT_YUV420P,
                                SWS_BILINEAR, NULL, NULL, NULL);
    if (!p->sws_ctx) {
      char msg[ERROR_BUF_SIZE];
      snprintf(msg, sizeof(msg), "sws_getContext failed for fmt %d", frame->format);
      set_error_str(p, msg);
      return -1;
    }

    /* Ép srcRange theo dải màu thật, dstRange = 0 (limited). Nhờ vậy nhãn
     * PLAYER_RANGE_LIMITED gán cho frame sau khi convert mới là sự thật. */
    sws_setColorspaceDetails(p->sws_ctx,
                             sws_getCoefficients(SWS_CS_DEFAULT),
                             src_range == PLAYER_RANGE_FULL ? 1 : 0,
                             sws_getCoefficients(SWS_CS_DEFAULT),
                             0, /* dstRange: limited */
                             0, 1 << 16, 1 << 16);

    p->sws_src_w     = w;
    p->sws_src_h     = h;
    p->sws_src_fmt   = frame->format;
    p->sws_src_range = src_range;

    av_frame_free(&p->conv_frame);
    p->conv_frame = av_frame_alloc();
    if (!p->conv_frame) {
      set_error_str(p, "conv frame alloc failed");
      return -1;
    }
    p->conv_frame->format = AV_PIX_FMT_YUV420P;
    p->conv_frame->width  = w;
    p->conv_frame->height = h;
    if (av_frame_get_buffer(p->conv_frame, 32) < 0) {
      av_frame_free(&p->conv_frame);
      set_error_str(p, "conv frame alloc failed");
      return -1;
    }
    printf("[player] format conversion enabled: %d -> yuv420p (%dx%d)\n",
           frame->format, w, h);
  }

  /* Consumer có thể đang giữ ref của lần convert trước; make_writable sẽ cấp
   * buffer mới khi cần, tránh ghi đè lên frame người ta đang đọc. */
  if (av_frame_make_writable(p->conv_frame) < 0)
    return -1;

  sws_scale(p->sws_ctx, (const uint8_t *const *)frame->data, frame->linesize, 0,
            h, p->conv_frame->data, p->conv_frame->linesize);
  return 0;
}

/* ============================================================================
 * READ THREAD — reads packets from the demuxer and pushes to the queue
 * ============================================================================
 */

static unsigned __stdcall read_thread_func(void *arg) {
  Player   *p   = (Player *)arg;
  AVPacket *pkt = av_packet_alloc();
  int64_t perf_start = av_gettime_relative();
  int64_t perf_bytes = 0;
  int     perf_packets = 0;

  printf("[player] read thread started\n");

  while (p->running) {
    int ret = av_read_frame(p->fmt_ctx, pkt);
    if (ret < 0) {
      if (ret == AVERROR_EOF)
        set_state(p, PLAYER_STATE_ENDED);
      else if (p->running) /* running == 0 nghĩa là đang đóng chủ động */
        set_error(p, "read failed", ret);
      break;
    }

    if (pkt->stream_index == p->video_stream_idx) {
      perf_bytes += pkt->size;
      ++perf_packets;
      if (pq_push(&p->pkt_queue, pkt) < 0) {
        av_packet_unref(pkt);
        break;
      }

      const int64_t now = av_gettime_relative();
      if (p->performance_log && now - perf_start >= PERF_LOG_INTERVAL_US) {
        int total_in, total_out;
        const int queue = pq_count(&p->pkt_queue, &total_in, &total_out);
        const double seconds = (now - perf_start) / 1000000.0;
        fprintf(stderr,
                "[INPUT-PERF] p=%p input=%.2fMbps packet_rate=%.1fpps "
                "queue=%d/%d total_in=%d total_out=%d\n",
                (void *)p, perf_bytes * 8.0 / (seconds * 1000000.0),
                perf_packets / seconds, queue, PACKET_QUEUE_MAX,
                total_in, total_out);
        perf_start = now;
        perf_bytes = 0;
        perf_packets = 0;
      }
    } else {
      av_packet_unref(pkt);
    }
  }

  pq_abort(&p->pkt_queue);
  av_packet_free(&pkt);
  printf("[player] read thread exited\n");
  return 0;
}

/* ============================================================================
 * DECODE THREAD — decodes packets and publishes frames to the slot
 * ============================================================================
 */

static unsigned __stdcall decode_thread_func(void *arg) {
  Player   *p     = (Player *)arg;
  AVPacket *pkt   = av_packet_alloc();
  AVFrame  *frame = av_frame_alloc();
  int64_t perf_start = av_gettime_relative();
  int     perf_packets = 0;
  int     perf_frames = 0;

  printf("[player] decode thread started\n");

  while (p->running) {
    if (pq_pop(&p->pkt_queue, pkt) < 0)
      break;
    ++perf_packets;

    int ret = avcodec_send_packet(p->codec_ctx, pkt);
    av_packet_unref(pkt);
    if (ret < 0)
      continue;

    while (ret >= 0) {
      ret = avcodec_receive_frame(p->codec_ctx, frame);
      if (ret < 0)
        break;
      ++perf_frames;

      AVFrame *decoded = frame;
      if (player_get_decode_backend(p) != PLAYER_DECODE_SOFTWARE &&
          frame->format == p->hw_pix_fmt) {
        AVHWFramesContext *frames = (AVHWFramesContext *)frame->hw_frames_ctx->data;
        if (player_get_decode_backend(p) == PLAYER_DECODE_D3D11VA_QT &&
            frames->sw_format == AV_PIX_FMT_NV12) {
          p->width = frame->width;
          p->height = frame->height;
          const PlayerColorRange range = frame->color_range == AVCOL_RANGE_JPEG
                                             ? PLAYER_RANGE_FULL
                                             : PLAYER_RANGE_LIMITED;
          frame_slot_publish(&p->slot, frame, PLAYER_PIX_BGRA, range);
          av_frame_unref(frame);
          continue;
        }

        av_frame_unref(p->hw_transfer_frame);
        ret = av_hwframe_transfer_data(p->hw_transfer_frame, frame, 0);
        if (ret < 0) {
          set_error(p, "hardware frame transfer failed", ret);
          av_frame_unref(frame);
          pq_abort(&p->pkt_queue);
          break;
        }
        av_frame_copy_props(p->hw_transfer_frame, frame);
        decoded = p->hw_transfer_frame;
      }

      p->width  = decoded->width;
      p->height = decoded->height;

      PlayerColorRange range;
      PlayerPixFmt fmt = pix_fmt_map(decoded->format, decoded->color_range, &range);

      AVFrame *out = decoded;
      if (fmt == PLAYER_PIX_NONE) {
        /* convert_to_i420 đã ép srcRange theo `range` và dstRange = limited,
         * nên frame ra thật sự là limited — nhãn dưới đây không phải giả định. */
        if (convert_to_i420(p, decoded, range) < 0) {
          av_frame_unref(frame);
          continue;
        }
        out   = p->conv_frame;
        fmt   = PLAYER_PIX_I420;
        range = PLAYER_RANGE_LIMITED;
      }

      frame_slot_publish(&p->slot, out, fmt, range);
      av_frame_unref(frame);
    }

    const int64_t now = av_gettime_relative();
    if (p->performance_log && now - perf_start >= PERF_LOG_INTERVAL_US) {
      int total_in, total_out;
      const int queue = pq_count(&p->pkt_queue, &total_in, &total_out);
      const double seconds = (now - perf_start) / 1000000.0;
      fprintf(stderr,
              "[DECODE-PERF] p=%p mode=%s codec=%s size=%dx%d "
              "source_fps=%.2f packet_rate=%.1fpps decode_fps=%.2f "
              "queue=%d/%d\n",
              (void *)p,
              player_decode_backend_name(player_get_decode_backend(p)),
              p->codec_ctx && p->codec_ctx->codec ? p->codec_ctx->codec->name : "?",
              p->width, p->height, p->fps, perf_packets / seconds,
              perf_frames / seconds, queue, PACKET_QUEUE_MAX);
      perf_start = now;
      perf_packets = 0;
      perf_frames = 0;
    }
  }

  av_packet_free(&pkt);
  av_frame_free(&frame);
  printf("[player] decode thread exited\n");
  return 0;
}

/* ============================================================================
 * PUBLIC API
 * ============================================================================
 */

PLAYER_API Player *player_create(void) {
  Player *p = calloc(1, sizeof(Player));
  if (!p)
    return NULL;
  frame_slot_init(&p->slot);
  MUTEX_INIT(&p->error_mutex);
  p->hw_pix_fmt = AV_PIX_FMT_NONE;
  atom_store32(&p->active_decode_backend, PLAYER_DECODE_SOFTWARE);
  set_state(p, PLAYER_STATE_IDLE);
  return p;
}

PLAYER_API void player_set_hardware_decode(Player *p, int enabled) {
  if (p && !p->running)
    p->hardware_decode_requested = enabled != 0;
}

PLAYER_API void player_set_d3d11_device(Player *p, void *device) {
  if (p && !p->running)
    p->external_d3d11_device = device;
}

PLAYER_API void player_set_performance_log(Player *p, int enabled) {
  if (p && !p->running)
    p->performance_log = enabled != 0;
}

PLAYER_API int player_is_hardware_decode_active(Player *p) {
  return p && player_get_decode_backend(p) != PLAYER_DECODE_SOFTWARE;
}

PLAYER_API PlayerDecodeBackend player_get_decode_backend(Player *p) {
  return p ? (PlayerDecodeBackend)atom_load32(&p->active_decode_backend)
           : PLAYER_DECODE_SOFTWARE;
}

PLAYER_API const char *player_decode_backend_name(PlayerDecodeBackend backend) {
  switch (backend) {
  case PLAYER_DECODE_D3D11VA_QT: return "d3d11va-qt";
  case PLAYER_DECODE_D3D11VA_SHARED: return "d3d11va-shared";
  default: return "software";
  }
}

PLAYER_API size_t player_get_fallback_reason(Player *p, char *buf,
                                             size_t bufsize) {
  if (!buf || bufsize == 0)
    return 0;
  buf[0] = '\0';
  if (!p)
    return 0;
  MUTEX_LOCK(&p->error_mutex);
  size_t len = strlen(p->fallback_reason);
  if (len >= bufsize)
    len = bufsize - 1;
  memcpy(buf, p->fallback_reason, len);
  MUTEX_UNLOCK(&p->error_mutex);
  buf[len] = '\0';
  return len;
}

PLAYER_API void player_destroy(Player *p) {
  if (!p)
    return;
  player_close(p);
  frame_slot_destroy(&p->slot);
  MUTEX_DESTROY(&p->error_mutex);
  free(p);
}

PLAYER_API int player_open(Player *p, const char *url, const char *id, int index) {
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

  clear_error(p);
  set_fallback_reason(p, "");
  atom_store32(&p->active_decode_backend, PLAYER_DECODE_SOFTWARE);
  set_state(p, PLAYER_STATE_OPENING);
  printf("[player] opening: %s\n", url);

  AVFormatContext *fmt_ctx = avformat_alloc_context();
  fmt_ctx->interrupt_callback.callback = decode_interrupt_cb;
  fmt_ctx->interrupt_callback.opaque   = p;

  AVDictionary *opts = NULL;
  av_dict_set(&opts, "rtsp_transport", "tcp", 0);
  /* FFmpeg 6 đổi tên option của RTSP demuxer từ `stimeout` thành `timeout`.
   * Đặt cả hai để chạy được trên cả bản cũ lẫn mới; option lạ bị bỏ qua im lặng.
   * Dù vậy vẫn không được tin vào chúng — xem open_deadline bên dưới. */
  av_dict_set(&opts, "timeout", "5000000", 0);  /* FFmpeg >= 5 */
  av_dict_set(&opts, "stimeout", "5000000", 0); /* FFmpeg cũ */

  p->running       = 1; /* phải là 1 trước khi mở để interrupt_cb trả 0 */
  p->open_deadline = av_gettime_relative() + OPEN_TIMEOUT_US;

  int ret = avformat_open_input(&fmt_ctx, url, NULL, &opts);
  av_dict_free(&opts);
  if (ret < 0) {
    /* Khi deadline cắt ngang, FFmpeg trả AVERROR_EXIT với chuỗi "Immediate exit
     * requested" — đúng về kỹ thuật nhưng vô nghĩa với người dùng cuối, vốn chỉ
     * thấy nó hiện trên ô camera. Nói thẳng nguyên nhân thật. */
    const int timed_out = p->open_deadline != 0 &&
                          av_gettime_relative() > p->open_deadline;
    if (timed_out) {
      char msg[ERROR_BUF_SIZE];
      snprintf(msg, sizeof(msg), "connection timed out after %d s",
               OPEN_TIMEOUT_US / 1000000);
      set_error_str(p, msg);
    } else {
      set_error(p, "open failed", ret);
    }
    p->running       = 0;
    p->open_deadline = 0;
    avformat_free_context(fmt_ctx);
    return ret;
  }

  ret = avformat_find_stream_info(fmt_ctx, NULL);

  /* Xong giai đoạn mạng — bỏ hạn chót TRƯỚC khi read thread chạy, nếu không
   * callback sẽ cắt av_read_frame ngay ở giây thứ 5 của luồng phát bình thường. */
  p->open_deadline = 0;

  if (ret < 0) {
    set_error(p, "avformat_find_stream_info failed", ret);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return ret;
  }

  int video_idx = av_find_best_stream(fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
  if (video_idx < 0) {
    set_error_str(p, "no video stream found");
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return -1;
  }

  AVCodecParameters *codecpar = fmt_ctx->streams[video_idx]->codecpar;
  const AVCodec     *codec    = avcodec_find_decoder(codecpar->codec_id);
  if (!codec) {
    char msg[ERROR_BUF_SIZE];
    snprintf(msg, sizeof(msg), "decoder not found for codec_id %d",
             codecpar->codec_id);
    set_error_str(p, msg);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return -1;
  }

  AVCodecContext *codec_ctx = NULL;
  int decoder_opened = 0;

  if (p->hardware_decode_requested) {
    PlayerDecodeBackend candidates[2];
    int candidate_count = 0;
    if (p->external_d3d11_device)
      candidates[candidate_count++] = PLAYER_DECODE_D3D11VA_QT;
    candidates[candidate_count++] = PLAYER_DECODE_D3D11VA_SHARED;

    for (int i = 0; i < candidate_count && !decoder_opened; ++i) {
      const PlayerDecodeBackend backend = candidates[i];
      codec_ctx = avcodec_alloc_context3(codec);
      if (!codec_ctx) {
        ret = AVERROR(ENOMEM);
        break;
      }
      avcodec_parameters_to_context(codec_ctx, codecpar);
      codec_ctx->thread_count = 2;

      ret = configure_hardware_decoder(p, codec_ctx, codec, backend);
      if (ret < 0) {
        set_hardware_failure(p, backend, "setup", ret);
        avcodec_free_context(&codec_ctx);
        reset_hardware_decoder(p);
        continue;
      }

      ret = avcodec_open2(codec_ctx, codec, NULL);
      if (ret < 0) {
        set_hardware_failure(p, backend, "open", ret);
        avcodec_free_context(&codec_ctx);
        reset_hardware_decoder(p);
        continue;
      }

      if (p->hardware_format_rejected) {
        ret = AVERROR(ENOSYS);
        set_hardware_failure(p, backend, "runtime format", ret);
        avcodec_free_context(&codec_ctx);
        reset_hardware_decoder(p);
        continue;
      }

      p->hw_transfer_frame = av_frame_alloc();
      if (!p->hw_transfer_frame) {
        ret = AVERROR(ENOMEM);
        set_hardware_failure(p, backend, "transfer frame allocation", ret);
        avcodec_free_context(&codec_ctx);
        reset_hardware_decoder(p);
        continue;
      }
      atom_store32(&p->active_decode_backend, backend);
      decoder_opened = 1;
    }
  }

  if (!decoder_opened) {
    codec_ctx = avcodec_alloc_context3(codec);
    if (codec_ctx) {
      avcodec_parameters_to_context(codec_ctx, codecpar);
      codec_ctx->thread_count = 2;
      ret = avcodec_open2(codec_ctx, codec, NULL);
      decoder_opened = ret >= 0;
      atom_store32(&p->active_decode_backend, PLAYER_DECODE_SOFTWARE);
      if (p->hardware_decode_requested && decoder_opened)
        fprintf(stderr, "[player] hardware backends unavailable; using software decode\n");
    } else {
      ret = AVERROR(ENOMEM);
    }
  }
  if (ret < 0) {
    set_error(p, "avcodec_open2 failed", ret);
    avcodec_free_context(&codec_ctx);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return ret;
  }

  AVStream *st  = fmt_ctx->streams[video_idx];
  double    fps = 0.0;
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
  p->conv_frame       = NULL;
  p->sws_src_w        = 0;
  p->sws_src_h        = 0;
  p->sws_src_fmt      = AV_PIX_FMT_NONE;
  p->sws_src_range    = PLAYER_RANGE_LIMITED;

  printf("[player] codec opened: %s, %dx%d @ %.2f fps, decode=%s\n", codec->name,
         p->width, p->height, fps,
         player_decode_backend_name(player_get_decode_backend(p)));

  pq_init(&p->pkt_queue, PACKET_QUEUE_MAX);
  set_state(p, PLAYER_STATE_PLAYING);

  if (thread_create(&p->read_tid, read_thread_func, p) != 0) {
    set_error_str(p, "read thread_create failed");
    p->running = 0;
    pq_destroy(&p->pkt_queue);
    avcodec_free_context(&p->codec_ctx);
    reset_hardware_decoder(p);
    avformat_close_input(&p->fmt_ctx);
    return -1;
  }

  if (thread_create(&p->decode_tid, decode_thread_func, p) != 0) {
    /* read thread đã chạy — phải gỡ nó xuống trước khi giải phóng context,
     * nếu không nó sẽ đọc trên fmt_ctx đã bị free. */
    p->running = 0;
    pq_abort(&p->pkt_queue);
    thread_join(p->read_tid);
    p->read_tid = NULL;
    pq_destroy(&p->pkt_queue);
    avcodec_free_context(&p->codec_ctx);
    reset_hardware_decoder(p);
    avformat_close_input(&p->fmt_ctx);
    /* Đặt sau cùng: read thread vừa join có thể đã ghi một lỗi khác vào đây. */
    set_error_str(p, "decode thread_create failed");
    return -1;
  }

  printf("[player] started\n");
  return 0;
}

PLAYER_API void player_close(Player *p) {
  if (!p || !p->running)
    return;

  printf("[player] closing...\n");

  /* running = 0 khiến decode_interrupt_cb trả 1, gỡ kẹt av_read_frame. */
  p->running = 0;
  pq_abort(&p->pkt_queue);

  thread_join(p->read_tid);
  thread_join(p->decode_tid);
  p->read_tid   = NULL;
  p->decode_tid = NULL;

  int total_in, total_out;
  int left = pq_count(&p->pkt_queue, &total_in, &total_out);
  printf("[player] queue: %d packets left at close (in=%d out=%d)\n", left,
         total_in, total_out);

  pq_destroy(&p->pkt_queue);

  if (p->sws_ctx) {
    sws_freeContext(p->sws_ctx);
    p->sws_ctx = NULL;
  }
  av_frame_free(&p->conv_frame);
  reset_hardware_decoder(p);
  if (p->codec_ctx)
    avcodec_free_context(&p->codec_ctx);
  if (p->fmt_ctx)
    avformat_close_input(&p->fmt_ctx);

  /* Giữ nguyên ERROR/ENDED để tầng trên còn đọc được lý do dừng. */
  if (player_get_state(p) == PLAYER_STATE_PLAYING)
    set_state(p, PLAYER_STATE_IDLE);

  printf("[player] closed\n");
}

PLAYER_API int player_acquire_frame(Player *p, uint64_t last_seq, PlayerFrame **out) {
  if (!p || !out) {
    if (out)
      *out = NULL;
    return 0;
  }
  return frame_slot_acquire(&p->slot, last_seq, out);
}

PLAYER_API uint64_t player_latest_seq(Player *p) {
  return p ? frame_slot_seq(&p->slot) : 0;
}

PLAYER_API PlayerState player_get_state(Player *p) {
  return p ? (PlayerState)atom_load32(&p->state) : PLAYER_STATE_IDLE;
}

PLAYER_API size_t player_get_error(Player *p, char *buf, size_t bufsize) {
  if (!buf || bufsize == 0)
    return 0;
  buf[0] = '\0';
  if (!p)
    return 0;

  MUTEX_LOCK(&p->error_mutex);
  size_t len = strlen(p->error);
  if (len >= bufsize)
    len = bufsize - 1;
  memcpy(buf, p->error, len);
  MUTEX_UNLOCK(&p->error_mutex);

  buf[len] = '\0';
  return len;
}

PLAYER_API int    player_get_width(Player *p)  { return p ? p->width  : 0;   }
PLAYER_API int    player_get_height(Player *p) { return p ? p->height : 0;   }
PLAYER_API double player_get_fps(Player *p)    { return p ? p->fps    : 0.0; }
