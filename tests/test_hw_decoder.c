#include "test_util.h"

#include "hw_decoder.h"
#include "gpu_allocator.h"
#include "gpu_capacity.h"
#include <libavformat/avformat.h>
#include "gpu_probe.h"
#include "gpu_device_pool.h"
#include "secondary_scaler.h"
#include "output_scaler.h"
#include "test_thread.h"
#include <libswscale/swscale.h>

#include <math.h>
#include <stdarg.h>
#include <string.h>

/* Sessions the allocator counts on every adapter. */
static int ga_sessions(int adapter) {
  int n = 0;
  ga_debug_load(adapter, NULL, NULL, &n);
  return n;
}
static int ga_total_sessions(void) {
  int n = 0;
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i) n += ga_sessions(i);
  return n;
}
/* Only `adapter` is a candidate for the next opens (every other adapter is
 * excluded in the allocator); hw_decoder_debug_alloc_reinit undoes it. */
static void only_adapter(int adapter) {
  hw_decoder_debug_alloc_reinit();
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i) ga_set_excluded(i, i != adapter);
}

#ifdef _WIN32
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d11.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#endif

/* Exercises context->get_format, the callback the real D3D11VA hw_decoder.c
 * installs on the AVCodecContext to negotiate/reject the hardware pixel
 * format at runtime. hw_decoder_none.c (non-Windows) never touches
 * get_format — hw_decoder_configure() just reports "not supported" and lets
 * the engine's existing AUTO-mode fallback go straight to software decode
 * (see hw_decoder_none.c) — so this scenario is Windows-only by construction. */
#ifdef _WIN32
static void test_sticky_runtime_fallback(void) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  CHECK(codec != NULL);

  AVCodecContext *context = avcodec_alloc_context3(codec);
  CHECK(context != NULL);
  context->width = 640;
  context->height = 360;

  HwDecoder *hw = hw_decoder_create();
  CHECK(hw != NULL);
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);

  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(context->get_format != NULL);

  const enum AVPixelFormat first_choices[] = {
      AV_PIX_FMT_D3D11, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  CHECK(context->get_format(context, first_choices) == AV_PIX_FMT_D3D11);

  /* This is how FFmpeg calls get_format again after hwaccel_init() rejects
   * D3D11: the failed format is absent from this invocation's local list. */
  const enum AVPixelFormat fallback_choices[] = {
      AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  CHECK(context->get_format(context, fallback_choices) == AV_PIX_FMT_YUV420P);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);

  /* A later codec reconfiguration restores the full format list. The session
   * must remain software instead of retrying D3D11 without a reservation. */
  CHECK(context->get_format(context, first_choices) == AV_PIX_FMT_YUV420P);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);

  /* Runtime fallback released the allocator ticket (exactly once). */
  CHECK(ga_total_sessions() == 0);
  hw_decoder_close(hw);
  CHECK(ga_total_sessions() == 0);

  hw_decoder_destroy(hw);
  avcodec_free_context(&context);
}

/* A hardware D3D11 device with video support stands in for Qt's device.
 * NULL when the machine has none (CI VM, RDP without GPU): callers print SKIP. */
static ID3D11Device *create_video_device(void) {
  ID3D11Device *device = NULL;
  HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                 D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
                                 D3D11_SDK_VERSION, &device, NULL, NULL);
  return SUCCEEDED(hr) ? device : NULL;
}

/* Configures and opens an H.264 context on `device` (the Qt path), then runs
 * get_format the way ff_get_format does: hw_frames_ctx starts NULL. */
static AVCodecContext *open_qt_context(HwDecoder *hw, ID3D11Device *device) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *context = avcodec_alloc_context3(codec);
  if (!context) return NULL;
  context->width = context->coded_width = 640;
  context->height = context->coded_height = 360;
  context->thread_count = 1;
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);
  CHECK(avcodec_open2(context, codec, NULL) == 0);
  return context;
}

static int expected_pool_size(AVCodecContext *context) {
  AVBufferRef *params = NULL;
  if (avcodec_get_hw_frames_parameters(context, context->hw_device_ctx,
                                       AV_PIX_FMT_D3D11, &params) < 0)
    return -1;
  int size = ((AVHWFramesContext *)params->data)->initial_pool_size;
  av_buffer_unref(&params);
  return size + 3;
}

static const enum AVPixelFormat qt_choices[] = {
    AV_PIX_FMT_D3D11, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};

static void test_qt_pool_has_srv_bind(ID3D11Device *device) {
  HwDecoder *hw = hw_decoder_create();
  AVCodecContext *context = open_qt_context(hw, device);
  CHECK(context != NULL);
  if (!context) return;
  int expected = expected_pool_size(context);
  CHECK(expected > 3);

  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_QT);
  CHECK(context->hw_frames_ctx != NULL);
  if (context->hw_frames_ctx) {
    AVHWFramesContext *frames = (AVHWFramesContext *)context->hw_frames_ctx->data;
    AVD3D11VAFramesContext *d3d = frames->hwctx;
    CHECK(d3d->BindFlags & D3D11_BIND_SHADER_RESOURCE);
    CHECK(d3d->BindFlags & D3D11_BIND_DECODER);
    CHECK(frames->initial_pool_size == expected);
  }
  CHECK(hw_decoder_pool_has_srv(hw) == 1);

  /* Renegotiation (resolution change): FFmpeg drops the old pool before
   * calling get_format again; a fresh pool with the bind must be built. */
  av_buffer_unref(&context->hw_frames_ctx);
  context->width = context->coded_width = 1280;
  context->height = context->coded_height = 720;
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(context->hw_frames_ctx != NULL);
  if (context->hw_frames_ctx) {
    AVHWFramesContext *frames = (AVHWFramesContext *)context->hw_frames_ctx->data;
    CHECK(frames->width >= 1280 && frames->height >= 720);
    CHECK(((AVD3D11VAFramesContext *)frames->hwctx)->BindFlags &
          D3D11_BIND_SHADER_RESOURCE);
  }

  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

static void test_srv_refusal_falls_back_to_decoder_pool(ID3D11Device *device) {
  HwDecoder *hw = hw_decoder_create();
  AVCodecContext *context = open_qt_context(hw, device);
  CHECK(context != NULL);
  if (!context) return;
  hw_decoder_debug_refuse_srv_pool(1);
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  hw_decoder_debug_refuse_srv_pool(0);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_QT);
  CHECK(context->hw_frames_ctx != NULL);
  if (context->hw_frames_ctx) {
    AVHWFramesContext *frames = (AVHWFramesContext *)context->hw_frames_ctx->data;
    AVD3D11VAFramesContext *d3d = frames->hwctx;
    CHECK(!(d3d->BindFlags & D3D11_BIND_SHADER_RESOURCE));
    CHECK(d3d->BindFlags & D3D11_BIND_DECODER);
  }
  CHECK(hw_decoder_pool_has_srv(hw) == 0);
  char reason[192];
  hw_decoder_fallback_reason(hw, reason, sizeof(reason));
  CHECK(strstr(reason, "shader-resource pool refused") != NULL);
  CHECK(strstr(reason, "SRV bind refused") != NULL);

  /* A later renegotiation (new resolution) that gets the SRV pool clears the
   * refusal: the reason must not describe a pool that no longer exists. */
  av_buffer_unref(&context->hw_frames_ctx);
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(hw_decoder_pool_has_srv(hw) == 1);
  hw_decoder_fallback_reason(hw, reason, sizeof(reason));
  CHECK(strlen(reason) == 0);

  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

static void test_qt_device_pool(void) {
  ID3D11Device *device = create_video_device();
  if (!device) {
    printf("SKIP qt device pool: no hardware D3D11 device with video support\n");
    return;
  }
  test_qt_pool_has_srv_bind(device);
  test_srv_refusal_falls_back_to_decoder_pool(device);
  ID3D11Device_Release(device);
}

/* ---- Task 14: target adapter ------------------------------------------- */

static AVCodecContext *h264_context(void) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *context = avcodec_alloc_context3(codec);
  if (!context) return NULL;
  context->width = context->coded_width = 640;
  context->height = context->coded_height = 360;
  context->thread_count = 1;
  return context;
}

static int context_adapter(AVCodecContext *context) {
  if (!context->hw_device_ctx) return -1;
  AVHWDeviceContext *base = (AVHWDeviceContext *)context->hw_device_ctx->data;
  return gpu_probe_attach(((AVD3D11VADeviceContext *)base->hwctx)->device);
}

/* Qt's device fails: the initial open never falls back to another device. */
static void test_initial_open_never_uses_secondary(ID3D11Device *device) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *context = h264_context();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  hw_decoder_debug_fail_qt_device(1);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  hw_decoder_debug_fail_qt_device(0);
  CHECK(context->hw_device_ctx == NULL);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);
  CHECK(hw_decoder_adapter(hw) == -1);
  char reason[192];
  hw_decoder_fallback_reason(hw, reason, sizeof(reason));
  CHECK(strstr(reason, "d3d11va-qt") != NULL);
  /* The allocator ticket was given back. */
  CHECK(ga_total_sessions() == 0);
  hw_decoder_destroy(hw);
  avcodec_free_context(&context);
}

/* The allocator places on another adapter (Qt's excluded): that adapter's
 * pooled device, never Qt's device. */
static void test_placed_secondary(ID3D11Device *device, int qt, int other) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *context = h264_context();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  CHECK(hw_decoder_qt_adapter(hw) == qt);
  only_adapter(other);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(context->hw_device_ctx != NULL);
  CHECK(hw_decoder_adapter(hw) == other);
  CHECK(hw_decoder_qt_adapter(hw) == qt);
  CHECK(context_adapter(context) == other);
  CHECK(avcodec_open2(context, codec, NULL) == 0);
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_SHARED);
  avcodec_free_context(&context);

  /* Qt's adapter available again: the next configure goes back to Qt's device. */
  hw_decoder_debug_alloc_reinit();
  context = h264_context();
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(hw_decoder_adapter(hw) == qt);
  CHECK(context_adapter(context) == qt);
  CHECK(avcodec_open2(context, codec, NULL) == 0);
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_QT);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  hw_decoder_debug_alloc_reinit();
}

static void test_placed_on_qt_uses_qt_device(ID3D11Device *device, int qt) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *context = h264_context();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  only_adapter(qt);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(hw_decoder_adapter(hw) == qt);
  CHECK(avcodec_open2(context, codec, NULL) == 0);
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_QT);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  hw_decoder_debug_alloc_reinit();
}

/* ---- Task 15: secondary download --------------------------------------- */

/* NV12 1280x720 on the pooled device of `adapter`, flat Y=200 U=90 V=160, scaled
 * on that GPU to 320x180 and downloaded. */
static void secondary_download_on(int adapter) {
  AVBufferRef *device = NULL, *frames_ref = NULL;
  AVFrame *sw = av_frame_alloc(), *hwf = av_frame_alloc(), *out = av_frame_alloc();
  SecondaryScaler *scaler = secondary_scaler_create();
  CHECK(scaler != NULL);
  CHECK(gpu_device_pool_acquire(adapter, &device) >= 0 && device);
  if (!device || !sw || !hwf || !out || !scaler) goto done;
  frames_ref = av_hwframe_ctx_alloc(device);
  AVHWFramesContext *frames = (AVHWFramesContext *)frames_ref->data;
  frames->format = AV_PIX_FMT_D3D11;
  frames->sw_format = AV_PIX_FMT_NV12;
  frames->width = 1280;
  frames->height = 720;
  frames->initial_pool_size = 4;
  ((AVD3D11VAFramesContext *)frames->hwctx)->BindFlags = D3D11_BIND_DECODER;
  CHECK(av_hwframe_ctx_init(frames_ref) == 0);
  CHECK(av_hwframe_get_buffer(frames_ref, hwf, 0) == 0);
  sw->format = AV_PIX_FMT_NV12;
  sw->width = 1280;
  sw->height = 720;
  CHECK(av_frame_get_buffer(sw, 32) == 0);
  for (int y = 0; y < 720; ++y)
    memset(sw->data[0] + y * sw->linesize[0], 200, 1280);
  for (int y = 0; y < 360; ++y)
    for (int x = 0; x < 640; ++x) {
      sw->data[1][y * sw->linesize[1] + 2 * x] = 90;
      sw->data[1][y * sw->linesize[1] + 2 * x + 1] = 160;
    }
  CHECK(av_hwframe_transfer_data(hwf, sw, 0) == 0);
  hwf->color_range = AVCOL_RANGE_MPEG;
  hwf->colorspace = AVCOL_SPC_BT709;
  hwf->pts = 1234;

  /* One frame of latency: the first call fills the ring, the second returns
   * the first frame (pts 1234), the third the second (pts 1235). */
  CHECK(secondary_scaler_download(scaler, hwf, 320, 180, out) == AVERROR(EAGAIN));
  CHECK(out->buf[0] == NULL);
  hwf->pts = 1235;
  hwf->colorspace = AVCOL_SPC_UNSPECIFIED; /* untagged 720p: implied BT.709 */
  CHECK(secondary_scaler_download(scaler, hwf, 320, 180, out) == 0);
  CHECK(out->format == AV_PIX_FMT_NV12);
  CHECK(out->width == 320 && out->height == 180);
  CHECK(out->color_range == AVCOL_RANGE_MPEG);
  CHECK(out->pts == 1234);
  CHECK(out->colorspace == AVCOL_SPC_BT709);
  av_frame_unref(out);
  hwf->pts = 1236;
  CHECK(secondary_scaler_download(scaler, hwf, 320, 180, out) == 0);
  CHECK(out->pts == 1235);
  /* untagged_source_keeps_implied_matrix: the 320x180 image of an untagged
   * 720p source is BT.709, not BT.601 by its own height. */
  CHECK(out->colorspace == AVCOL_SPC_BT709);
  CHECK(output_scaler_sws_colorspace(out) == SWS_CS_ITU709);
  if (out->format == AV_PIX_FMT_NV12 && out->data[0] && out->data[1]) {
    int yv = out->data[0][90 * out->linesize[0] + 160];
    int u = out->data[1][45 * out->linesize[1] + 160];
    int v = out->data[1][45 * out->linesize[1] + 161];
    printf("adapter %d secondary download centre Y=%d U=%d V=%d\n", adapter, yv, u, v);
    CHECK(yv >= 198 && yv <= 202);
    CHECK(u >= 88 && u <= 92);
    CHECK(v >= 158 && v <= 162);
  }
  /* A new size rebuilds the textures; the ring restarts. */
  av_frame_unref(out);
  CHECK(secondary_scaler_download(scaler, hwf, 640, 360, out) == AVERROR(EAGAIN));
  CHECK(secondary_scaler_download(scaler, hwf, 640, 360, out) == 0);
  CHECK(out->width == 640 && out->height == 360);

done:
  secondary_scaler_destroy(scaler);
  av_frame_free(&out);
  av_frame_free(&hwf);
  av_frame_free(&sw);
  av_buffer_unref(&frames_ref);
  av_buffer_unref(&device);
}

/* ---- Fix round 1 ------------------------------------------------------- */

typedef struct Worker {
  AVBufferRef *frames_ref;
  int frames;          /* downloads to perform */
  double fps;          /* measured */
  int failures;
} Worker;

static int fill_hw_frame(AVBufferRef *frames_ref, AVFrame *hwf) {
  AVFrame *sw = av_frame_alloc();
  int ok = sw != NULL;
  if (ok) {
    sw->format = AV_PIX_FMT_NV12;
    sw->width = 3840;
    sw->height = 2160;
    ok = av_frame_get_buffer(sw, 32) == 0;
  }
  if (ok) {
    memset(sw->data[0], 120, (size_t)sw->linesize[0] * sw->height);
    memset(sw->data[1], 128, (size_t)sw->linesize[1] * sw->height / 2);
    ok = av_hwframe_get_buffer(frames_ref, hwf, 0) == 0 &&
         av_hwframe_transfer_data(hwf, sw, 0) == 0;
  }
  av_frame_free(&sw);
  return ok;
}

TEST_THREAD_FN(download_worker) {
  Worker *w = arg;
  SecondaryScaler *scaler = secondary_scaler_create();
  AVFrame *hwf = av_frame_alloc(), *out = av_frame_alloc();
  if (!scaler || !hwf || !out || !fill_hw_frame(w->frames_ref, hwf)) {
    w->failures = 1;
  } else {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    secondary_scaler_download(scaler, hwf, 960, 540, out); /* warm: EAGAIN */
    av_frame_unref(out);
    QueryPerformanceCounter(&a);
    for (int i = 0; i < w->frames; ++i) {
      if (secondary_scaler_download(scaler, hwf, 960, 540, out) < 0) ++w->failures;
      av_frame_unref(out);
    }
    QueryPerformanceCounter(&b);
    w->fps = w->frames * (double)f.QuadPart / (double)(b.QuadPart - a.QuadPart);
  }
  av_frame_free(&out);
  av_frame_free(&hwf);
  secondary_scaler_destroy(scaler);
  TEST_THREAD_RETURN;
}

/* GPU ceiling without any lock contention: ONE thread driving 4 scalers
 * round-robin (each ring keeps its copy in flight while the others submit). */
static double round_robin_fps(AVBufferRef *frames_ref, int frames) {
  SecondaryScaler *sc[4] = {0};
  AVFrame *hwf = av_frame_alloc(), *out = av_frame_alloc();
  double fps = 0;
  int ok = hwf && out && fill_hw_frame(frames_ref, hwf);
  for (int i = 0; ok && i < 4; ++i) {
    ok = (sc[i] = secondary_scaler_create()) != NULL;
    if (ok) secondary_scaler_download(sc[i], hwf, 960, 540, out); /* warm: EAGAIN */
    av_frame_unref(out);
  }
  if (ok) {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    for (int n = 0; n < frames; ++n) {
      CHECK(secondary_scaler_download(sc[n & 3], hwf, 960, 540, out) == 0);
      /* untagged 4K source -> 960x540 image keeps the source's BT.709 */
      if (n == 0)
        CHECK(out->colorspace == AVCOL_SPC_BT709 &&
              output_scaler_sws_colorspace(out) == SWS_CS_ITU709);
      av_frame_unref(out);
    }
    QueryPerformanceCounter(&b);
    fps = frames * (double)f.QuadPart / (double)(b.QuadPart - a.QuadPart);
  }
  for (int i = 0; i < 4; ++i) secondary_scaler_destroy(sc[i]);
  av_frame_free(&out);
  av_frame_free(&hwf);
  return fps;
}

/* Readback does not serialise streams: 4 concurrent 4K -> 960x540 streams on
 * one pooled device reach >= 2x the single-stream rate in aggregate, or, when
 * the GPU itself is the limit, >= 80 % of what ONE thread gets from 4 rings
 * with no lock contention (a lock held across the readback stays near 1x).
 *
 * Timing is noisy on a shared desktop: the measurement runs up to 3 times and
 * the best attempt counts. Still under the bar -> a WARNING line only, unless
 * the environment variable PLAYER_PERF_STRICT is set, in which case it fails.
 * Correctness (no failed download) is always checked. */
static void parallel_downloads_on(int adapter) {
  AVBufferRef *device = NULL, *frames_ref = NULL;
  if (gpu_device_pool_acquire(adapter, &device) < 0) return;
  frames_ref = av_hwframe_ctx_alloc(device);
  AVHWFramesContext *frames = (AVHWFramesContext *)frames_ref->data;
  frames->format = AV_PIX_FMT_D3D11;
  frames->sw_format = AV_PIX_FMT_NV12;
  frames->width = 3840;
  frames->height = 2160;
  frames->initial_pool_size = 8;
  ((AVD3D11VAFramesContext *)frames->hwctx)->BindFlags = D3D11_BIND_DECODER;
  CHECK(av_hwframe_ctx_init(frames_ref) == 0);

  int met = 0, failures = 0;
  for (int attempt = 1; attempt <= 3 && !met; ++attempt) {
    Worker single = {frames_ref, 120, 0, 0};
    TestThread t;
    CHECK(test_thread_start(&t, download_worker, &single));
    CHECK(test_thread_join(t, 30000));
    Worker four[4];
    TestThread threads[4];
    for (int i = 0; i < 4; ++i) {
      four[i] = (Worker){frames_ref, 120, 0, 0};
      CHECK(test_thread_start(&threads[i], download_worker, &four[i]));
    }
    double aggregate = 0;
    failures += single.failures;
    for (int i = 0; i < 4; ++i) {
      CHECK(test_thread_join(threads[i], 60000));
      aggregate += four[i].fps;
      failures += four[i].failures;
    }
    const double ceiling = round_robin_fps(frames_ref, 480);
    met = aggregate >= 2.0 * single.fps || aggregate >= 0.8 * ceiling;
    printf("adapter %d secondary readback 4K->960x540 (attempt %d): single %.1f fps, 4 concurrent "
           "aggregate %.1f fps (%.2fx), one-thread 4-stream ceiling %.1f fps (%.0f%%)%s\n",
           adapter, attempt, single.fps, aggregate, single.fps > 0 ? aggregate / single.fps : 0,
           ceiling, ceiling > 0 ? 100.0 * aggregate / ceiling : 0, met ? "" : " - under the bar");
  }
  CHECK(failures == 0);
  if (!met) {
    if (getenv("PLAYER_PERF_STRICT")) {
      CHECK(met);
    } else {
      printf("WARNING adapter %d: parallel readback under the bar after 3 attempts "
             "(set PLAYER_PERF_STRICT to fail)\n", adapter);
    }
  }
  av_buffer_unref(&frames_ref);
  av_buffer_unref(&device);
}

/* resolve_frame on a d3d11va-shared session: cell size -> scaled NV12 (after
 * one EAGAIN), no request -> full-size NV12. */
static void resolve_shared_session(ID3D11Device *qt_device, int other) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *context = h264_context();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, qt_device);
  only_adapter(other);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(avcodec_open2(context, codec, NULL) == 0);
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_SHARED);

  AVBufferRef *frames_ref = av_hwframe_ctx_alloc(context->hw_device_ctx);
  AVHWFramesContext *frames = (AVHWFramesContext *)frames_ref->data;
  frames->format = AV_PIX_FMT_D3D11;
  frames->sw_format = AV_PIX_FMT_NV12;
  frames->width = 1280;
  frames->height = 720;
  frames->initial_pool_size = 2;
  CHECK(av_hwframe_ctx_init(frames_ref) == 0);
  AVFrame *hwf = av_frame_alloc();
  CHECK(av_hwframe_get_buffer(frames_ref, hwf, 0) == 0);

  AVFrame *resolved = NULL;
  int native = -1;
  /* shared session: the allocator's VRAM settles at the first frame */
  const uint64_t in_flight = ga_debug_inflight(other);
  CHECK(in_flight >= ((uint64_t)64 << 20));
  CHECK(hw_decoder_resolve_frame(hw, hwf, &resolved, &native, 640, 360) == AVERROR(EAGAIN));
  CHECK(ga_debug_inflight(other) == in_flight - ((uint64_t)64 << 20));
  CHECK(hw_decoder_resolve_frame(hw, hwf, &resolved, &native, 640, 360) == 0);
  CHECK(native == 0 && resolved != hwf);
  CHECK(resolved->format == AV_PIX_FMT_NV12 && resolved->width == 640 && resolved->height == 360);
  CHECK(hw_decoder_resolve_frame(hw, hwf, &resolved, &native, 0, 0) == 0);
  CHECK(resolved->format == AV_PIX_FMT_NV12 && resolved->width == 1280 && resolved->height == 720);

  av_frame_free(&hwf);
  av_buffer_unref(&frames_ref);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  hw_decoder_debug_alloc_reinit();
}

/* A Qt-backend frame whose surfaces are on another device never passes
 * through (defence in depth). */
static void resolve_rejects_foreign_qt_frame(ID3D11Device *qt_device, int other) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  AVCodecContext *context = h264_context();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, qt_device);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(avcodec_open2(context, codec, NULL) == 0);
  CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_QT);
  AVBufferRef *foreign = NULL, *frames_ref = NULL;
  CHECK(gpu_device_pool_acquire(other, &foreign) >= 0);
  frames_ref = av_hwframe_ctx_alloc(foreign);
  AVHWFramesContext *frames = (AVHWFramesContext *)frames_ref->data;
  frames->format = AV_PIX_FMT_D3D11;
  frames->sw_format = AV_PIX_FMT_NV12;
  frames->width = 640;
  frames->height = 360;
  frames->initial_pool_size = 1;
  CHECK(av_hwframe_ctx_init(frames_ref) == 0);
  AVFrame *hwf = av_frame_alloc();
  CHECK(av_hwframe_get_buffer(frames_ref, hwf, 0) == 0);
  AVFrame *resolved = NULL;
  int native = -1;
  CHECK(hw_decoder_resolve_frame(hw, hwf, &resolved, &native, 0, 0) == AVERROR(EINVAL));
  CHECK(native == 0);
  av_frame_free(&hwf);
  av_buffer_unref(&frames_ref);
  av_buffer_unref(&foreign);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

/* Qt's adapter follows the decoder's device between two real adapters, and
 * the allocator places on whichever adapter holds Qt's device. */
static ID3D11Device *device_on(int adapter) {
  void *dxgi = NULL;
  ID3D11Device *device = NULL;
  if (!gpu_probe_adapter_dxgi(adapter, &dxgi)) return NULL;
  D3D11CreateDevice((IDXGIAdapter *)dxgi, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                    D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0, D3D11_SDK_VERSION,
                    &device, NULL, NULL);
  IUnknown_Release((IUnknown *)dxgi);
  return device;
}

static void qt_adapter_follows_device(int a, int b) {
  ID3D11Device *da = device_on(a), *db = device_on(b);
  CHECK(da && db);
  if (!da || !db) goto done;
  hw_decoder_debug_alloc_reinit();
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  ID3D11Device *devices[3] = {da, db, da};
  const int adapters[3] = {a, b, a};
  for (int i = 0; i < 3; ++i) {
    hw_decoder_set_d3d11_device(hw, devices[i]); /* window moved */
    CHECK(hw_decoder_qt_adapter(hw) == adapters[i]);
    AVCodecContext *context = h264_context();
    CHECK(hw_decoder_configure(hw, context, codec) == 0);
    CHECK(hw_decoder_adapter(hw) == adapters[i]); /* Qt's adapter first */
    CHECK(ga_sessions(adapters[i]) == 1 && ga_total_sessions() == 1);
    avcodec_free_context(&context);
  }
  hw_decoder_set_d3d11_device(hw, NULL);
  CHECK(hw_decoder_qt_adapter(hw) == -1);
  hw_decoder_destroy(hw);
  CHECK(ga_total_sessions() == 0);
done:
  if (da) ID3D11Device_Release(da);
  if (db) ID3D11Device_Release(db);
}

/* An exact-size refusal on the placed adapter's pooled device decodes on the
 * CPU (AUTO: not an error) and gives the placement back; a normal size on
 * the same adapter opens there. */
static void exact_size_refusal_goes_software(ID3D11Device *qt_device, int other) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, qt_device);
  only_adapter(other);
  AVCodecContext *context = h264_context();
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(context->hw_device_ctx != NULL && hw_decoder_adapter(hw) == other);
  avcodec_free_context(&context);
  context = h264_context();
  /* 5K: beyond every H.264 DXVA decoder (4096 wide), yet within the VRAM
   * estimate; costed at 1 fps so capacity admits it and the exact-size check
   * on the pooled device is what refuses it. */
  context->width = context->coded_width = 5120;
  context->height = context->coded_height = 2880;
  hw_decoder_set_stream_rate(hw, 1, 30);
  CHECK(hw_decoder_configure(hw, context, codec) == 0); /* AUTO: software, not an error */
  CHECK(context->hw_device_ctx == NULL);
  CHECK(hw_decoder_adapter(hw) == -1);
  CHECK(ga_total_sessions() == 0);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  hw_decoder_debug_alloc_reinit();
}

static void test_fix_round_1(void) {
  ID3D11Device *device = create_video_device();
  int count = gpu_probe_enumerate();
  if (!device || count < 1) {
    printf("SKIP fix-round tests: no hardware adapter\n");
    if (device) ID3D11Device_Release(device);
    return;
  }
  int qt = gpu_probe_attach(device), other = -1;
  for (int i = 0; i < count && other < 0; ++i) {
    GpuAdapterInfo info;
    if (i != qt && gpu_probe_adapter_info(i, &info)) other = i;
  }
  for (int i = 0; i < count; ++i) {
    GpuAdapterInfo info;
    if (gpu_probe_adapter_info(i, &info)) parallel_downloads_on(i);
  }
  if (other < 0) {
    printf("SKIP resolve_shared/foreign/qt_adapter_follows: one hardware adapter\n");
  } else {
    resolve_shared_session(device, other);
    resolve_rejects_foreign_qt_frame(device, other);
    qt_adapter_follows_device(qt, other);
    exact_size_refusal_goes_software(device, other);
  }
  ID3D11Device_Release(device);
}

static void test_secondary_download_scales(void) {
  int count = gpu_probe_enumerate();
  if (count < 1) {
    printf("SKIP secondary_download_scales: no hardware adapter\n");
    return;
  }
  for (int i = 0; i < count; ++i) {
    GpuAdapterInfo info;
    if (gpu_probe_adapter_info(i, &info))
      secondary_download_on(i);
  }
}

static void test_target_adapter(void) {
  ID3D11Device *device = create_video_device();
  if (!device) {
    printf("SKIP target adapter: no hardware D3D11 device with video support\n");
    return;
  }
  int qt = gpu_probe_attach(device);
  CHECK(qt >= 0);
  test_initial_open_never_uses_secondary(device);
  test_placed_on_qt_uses_qt_device(device, qt);
  int other = -1;
  int count = gpu_probe_enumerate();
  for (int i = 0; i < count && other < 0; ++i) {
    GpuAdapterInfo info;
    if (i != qt && gpu_probe_adapter_info(i, &info)) other = i;
  }
  if (other < 0)
    printf("SKIP placed_secondary: one hardware adapter\n");
  else
    test_placed_secondary(device, qt, other);
  ID3D11Device_Release(device);
}

/* ---- Fix round 2: the readback ring never emits stale / out-of-order frames */

typedef struct Ring {
  HwDecoder *hw;
  AVCodecContext *context;
  AVBufferRef *frames_ref;
  AVFrame *hwf;
  int64_t shown[64];
  int nshown;
} Ring;

/* A d3d11va-shared session without a Qt device (the pooled device of the
 * adapter the allocator chose), so these run on one-GPU machines too. */
static int ring_open(Ring *r) {
  memset(r, 0, sizeof(*r));
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  r->context = h264_context();
  r->hw = hw_decoder_create();
  hw_decoder_set_mode(r->hw, PLAYER_DECODE_MODE_AUTO);
  if (hw_decoder_configure(r->hw, r->context, codec) != 0 || !r->context->hw_device_ctx ||
      avcodec_open2(r->context, codec, NULL) != 0 ||
      r->context->get_format(r->context, qt_choices) != AV_PIX_FMT_D3D11 ||
      hw_decoder_backend(r->hw) != PLAYER_DECODE_D3D11VA_SHARED)
    return 0;
  r->frames_ref = av_hwframe_ctx_alloc(r->context->hw_device_ctx);
  AVHWFramesContext *frames = (AVHWFramesContext *)r->frames_ref->data;
  frames->format = AV_PIX_FMT_D3D11;
  frames->sw_format = AV_PIX_FMT_NV12;
  frames->width = 1280;
  frames->height = 720;
  frames->initial_pool_size = 2;
  if (av_hwframe_ctx_init(r->frames_ref) != 0) return 0;
  r->hwf = av_frame_alloc();
  return av_hwframe_get_buffer(r->frames_ref, r->hwf, 0) == 0;
}

static void ring_close(Ring *r) {
  av_frame_free(&r->hwf);
  av_buffer_unref(&r->frames_ref);
  avcodec_free_context(&r->context);
  hw_decoder_destroy(r->hw);
}

/* Decode "frame pts" and resolve it at w x h (0 = full). Returns the pts
 * shown (recorded), or -1 for no output (EAGAIN). */
static int64_t ring_step(Ring *r, int64_t pts, int w, int h) {
  AVFrame *resolved = NULL;
  int native = -1;
  r->hwf->pts = pts;
  int ret = hw_decoder_resolve_frame(r->hw, r->hwf, &resolved, &native, w, h);
  if (ret == AVERROR(EAGAIN)) return -1;
  CHECK(ret == 0 && resolved && resolved != r->hwf && native == 0);
  if (ret != 0 || !resolved) return -2;
  /* cell size, or the full-size fallback (w == 0, or an ENOMEM frame) */
  CHECK((resolved->width == w && resolved->height == h) ||
        (resolved->width == 1280 && resolved->height == 720));
  if (r->nshown < 64) r->shown[r->nshown++] = resolved->pts;
  return resolved->pts;
}

static int ring_monotonic(const Ring *r) {
  for (int i = 1; i < r->nshown; ++i)
    if (r->shown[i] <= r->shown[i - 1]) return 0;
  return 1;
}

static void test_fix_round_2(void) {
  Ring r;
  if (!ring_open(&r)) {
    printf("SKIP fix-round-2 ring tests: no d3d11va-shared session\n");
    ring_close(&r);
    return;
  }
  /* (1) cell -> full -> cell: the full frame resets the ring, so the frame
   * queued before it never comes out after it. */
  CHECK(ring_step(&r, 1, 640, 360) == -1);
  CHECK(ring_step(&r, 2, 640, 360) == 1);
  CHECK(ring_step(&r, 3, 0, 0) == 3);         /* full size, bypasses the ring */
  CHECK(ring_step(&r, 4, 640, 360) == -1);    /* not 2 */
  CHECK(ring_step(&r, 5, 640, 360) == 4);
  CHECK(ring_monotonic(&r));

  /* (2) ENOMEM at K = 7: K is downloaded in full, K-1 = 6 is never shown
   * after it. */
  CHECK(ring_step(&r, 6, 640, 360) == 5);
  secondary_scaler_debug_fail_alloc(1);
  CHECK(ring_step(&r, 7, 640, 360) == 7);     /* full-size fallback for K */
  CHECK(ring_step(&r, 8, 640, 360) == -1);    /* not 6 */
  CHECK(ring_step(&r, 9, 640, 360) == 8);
  CHECK(ring_monotonic(&r));

  /* (3) flush between frames: the first output after the flush is a
   * post-flush frame (EAGAIN, then the new frame), never the queued one. */
  hw_decoder_flush(r.hw);                      /* 9 was queued: discarded */
  CHECK(ring_step(&r, 20, 640, 360) == -1);
  CHECK(ring_step(&r, 21, 640, 360) == 20);
  /* ... and a packet-serial change does the same (seek with a new serial;
   * the pts may go backwards across serials, which is legitimate). */
  hw_decoder_set_serial(r.hw, 7);
  r.nshown = 0;
  CHECK(ring_step(&r, 2, 640, 360) == -1);     /* 21 is never shown */
  CHECK(ring_step(&r, 3, 640, 360) == 2);
  hw_decoder_set_serial(r.hw, 7);              /* same serial: nothing dropped */
  CHECK(ring_step(&r, 4, 640, 360) == 3);

  /* (4) EOF drain: the last frame comes out once. */
  AVFrame *last = NULL;
  CHECK(hw_decoder_drain(r.hw, &last) == 1);
  CHECK(last && last->pts == 4 && last->width == 640 && last->height == 360 &&
        last->format == AV_PIX_FMT_NV12);
  last = NULL;
  CHECK(hw_decoder_drain(r.hw, &last) == 0 && last == NULL);
  CHECK(ring_step(&r, 5, 640, 360) == -1);     /* after a drain the ring restarts */

  /* (5, round 3) a frame of another format (software frame) takes the early
   * return: the queued 5 is discarded, nothing to drain. */
  AVFrame *sw = av_frame_alloc();
  sw->format = AV_PIX_FMT_YUV420P;
  sw->width = 64;
  sw->height = 64;
  CHECK(av_frame_get_buffer(sw, 32) == 0);
  AVFrame *res = NULL;
  int native = -1;
  CHECK(hw_decoder_resolve_frame(r.hw, sw, &res, &native, 640, 360) == 0 && res == sw);
  last = NULL;
  CHECK(hw_decoder_drain(r.hw, &last) == 0 && last == NULL);
  av_frame_free(&sw);

  /* (6, round 3) mid-stream get_format rejection (session -> software) after
   * a frame was queued: the drain emits nothing. */
  CHECK(ring_step(&r, 6, 640, 360) == -1);     /* 6 queued */
  static const enum AVPixelFormat sw_only[] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  CHECK(r.context->get_format(r.context, sw_only) == AV_PIX_FMT_YUV420P);
  CHECK(hw_decoder_backend(r.hw) == PLAYER_DECODE_SOFTWARE);
  last = NULL;
  CHECK(hw_decoder_drain(r.hw, &last) == 0 && last == NULL);
  ring_close(&r);
  secondary_scaler_debug_fail_alloc(0);
}

/* ---- Final fix I-1: a failed secondary download marks the session broken */
static void test_shared_device_error(void) {
  Ring r;
  if (!ring_open(&r)) {
    printf("SKIP shared_device_error: no d3d11va-shared session\n");
    ring_close(&r);
    return;
  }
  AVFrame *resolved = NULL;
  int native = -1;
  CHECK(ring_step(&r, 1, 640, 360) == -1);
  CHECK(ring_step(&r, 2, 640, 360) == 1);
  CHECK(hw_decoder_device_error(r.hw) == 0);
  hw_decoder_debug_fail_shared_transfer(1);
  /* scaler fails (EXTERNAL) -> full transfer fails too: an error, flagged */
  int ret = hw_decoder_resolve_frame(r.hw, r.hwf, &resolved, &native, 640, 360);
  CHECK(ret < 0 && ret != AVERROR(EAGAIN));
  CHECK(hw_decoder_device_error(r.hw) == 1);
  /* full-size request on the broken session: still an error, still flagged */
  ret = hw_decoder_resolve_frame(r.hw, r.hwf, &resolved, &native, 0, 0);
  CHECK(ret < 0 && hw_decoder_device_error(r.hw) == 1);
  hw_decoder_debug_fail_shared_transfer(0);
  /* sticky for the session even once the device would answer again */
  ret = hw_decoder_resolve_frame(r.hw, r.hwf, &resolved, &native, 0, 0);
  CHECK(ret < 0 && hw_decoder_device_error(r.hw) == 1);
  /* the next session starts clean */
  hw_decoder_close(r.hw);
  CHECK(hw_decoder_device_error(r.hw) == 0);
  ring_close(&r);
  hw_decoder_debug_alloc_reinit(); /* the loss excluded the adapter */
}

/* Qt-device sessions ignore the hook and are never flagged. */
static void test_qt_device_never_device_error(void) {
  ID3D11Device *device = create_video_device();
  if (!device) {
    printf("SKIP qt_device_never_device_error: no hardware adapter\n");
    return;
  }
  HwDecoder *hw = hw_decoder_create();
  AVCodecContext *context = open_qt_context(hw, device);
  CHECK(context != NULL);
  if (context) {
    CHECK(context->get_format(context, qt_choices) == AV_PIX_FMT_D3D11);
    CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_QT);
    AVFrame *hwf = av_frame_alloc();
    CHECK(av_hwframe_get_buffer(context->hw_frames_ctx, hwf, 0) == 0);
    AVFrame *resolved = NULL;
    int native = -1;
    hw_decoder_debug_fail_shared_transfer(1);
    CHECK(hw_decoder_resolve_frame(hw, hwf, &resolved, &native, 320, 180) == 0);
    CHECK(native == 1 && resolved == hwf);
    hw_decoder_debug_fail_shared_transfer(0);
    CHECK(hw_decoder_device_error(hw) == 0);
    av_frame_free(&hwf);
    avcodec_free_context(&context);
  }
  hw_decoder_destroy(hw);
  ID3D11Device_Release(device);
}
/* ---- Task 5: saturated guard and device-lost exclusion ------------------ */

/* Where a new stream that only `adapter` decodes would go (memory known and
 * ample): adapter, or GA_TARGET_CPU with the reason in *reason. */
static int reserve_only_on(int adapter, char *reason, size_t size) {
  GaRequest rq;
  memset(&rq, 0, sizeof(rq));
  rq.codec = GA_CODEC_H264;
  rq.cost = rq.render_cost = 1;
  rq.bit_depth = 8;
  rq.qt_adapter = -1;
  rq.codec_mask = 1u << adapter;
  rq.vram_estimate = 1;
  rq.avail_ram = UINT64_MAX;
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i) {
    rq.mem[i].known = 1;
    rq.mem[i].budget = (uint64_t)1 << 40;
  }
  GaTicket t;
  int target = ga_reserve(&rq, &t);
  if (reason) snprintf(reason, size, "%s", t.reason);
  ga_release(&t);
  return target;
}

/* A configure of a throwaway decoder: runs the allocator's enumeration
 * refresh (where re-admission happens). */
static void refresh_enumeration(void) {
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  AVCodecContext *context = h264_context();
  hw_decoder_configure(hw, context, avcodec_find_decoder(AV_CODEC_ID_H264));
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

/* saturated: hw_decoder_mark_saturated flags the session's adapter once (the
 * next reserve skips it), closing that stream clears it; software sessions
 * are never flagged. */
static void mark_saturated_flags_adapter(void) {
  hw_decoder_debug_alloc_reinit();
  Ring r;
  if (!ring_open(&r)) {
    printf("SKIP mark_saturated: no d3d11va-shared session\n");
    ring_close(&r);
    return;
  }
  const int adapter = hw_decoder_adapter(r.hw);
  CHECK(adapter >= 0);
  CHECK(reserve_only_on(adapter, NULL, 0) == adapter);
  CHECK(hw_decoder_mark_saturated(r.hw, "test://sat") == 1);
  CHECK(hw_decoder_mark_saturated(r.hw, "test://sat") == 0); /* one log per transition */
  char reason[160];
  CHECK(reserve_only_on(adapter, reason, sizeof(reason)) == GA_TARGET_CPU);
  CHECK(strstr(reason, "saturated") != NULL);
  hw_decoder_close(r.hw);
  CHECK(reserve_only_on(adapter, NULL, 0) == adapter);
  CHECK(hw_decoder_mark_saturated(r.hw, "test://sat") == 0); /* no session */
  ring_close(&r);
  HwDecoder *sw = hw_decoder_create();
  CHECK(hw_decoder_mark_saturated(sw, "test://sw") == 0);
  hw_decoder_destroy(sw);
  hw_decoder_debug_alloc_reinit();
}

/* A second loss latched while alloc_readmit probes the adapter (between its
 * pooled acquire and the re-admission) must keep the adapter excluded. */
static HwDecoder *relost_hw;
static void relose_during_probe(int adapter) {
  (void)adapter;
  if (!relost_hw) return;
  hw_decoder_debug_fail_shared_decode(1);
  CHECK(hw_decoder_check_device_lost(relost_hw) == 1);
  hw_decoder_debug_fail_shared_decode(0);
}

static void loss_during_readmit_probe_stays_excluded(void) {
  hw_decoder_debug_alloc_reinit();
  Ring a, b;
  if (!ring_open(&a)) {
    printf("SKIP loss_during_readmit_probe: no d3d11va-shared session\n");
    ring_close(&a);
    return;
  }
  const int adapter = hw_decoder_adapter(a.hw);
  /* a second session on the same adapter, still healthy */
  if (!ring_open(&b) || hw_decoder_adapter(b.hw) != adapter) {
    printf("SKIP loss_during_readmit_probe: no second session on adapter %d\n", adapter);
    ring_close(&b);
    ring_close(&a);
    hw_decoder_debug_alloc_reinit();
    return;
  }
  hw_decoder_debug_fail_shared_decode(1);
  CHECK(hw_decoder_check_device_lost(a.hw) == 1);
  hw_decoder_debug_fail_shared_decode(0);
  CHECK(reserve_only_on(adapter, NULL, 0) == GA_TARGET_CPU);
  /* the probe succeeds, but b loses the device meanwhile */
  relost_hw = b.hw;
  hw_decoder_debug_readmit_probe_hook(relose_during_probe);
  hw_decoder_debug_readmit_interval(0);
  refresh_enumeration();
  hw_decoder_debug_readmit_probe_hook(NULL);
  relost_hw = NULL;
  CHECK(hw_decoder_device_error(b.hw) == 1);
  CHECK(reserve_only_on(adapter, NULL, 0) == GA_TARGET_CPU);
  /* the next attempt, with no new loss, re-admits it */
  refresh_enumeration();
  CHECK(reserve_only_on(adapter, NULL, 0) == adapter);
  hw_decoder_debug_readmit_interval(-1);
  ring_close(&b);
  ring_close(&a);
  hw_decoder_debug_alloc_reinit();
}

/* device lost: the latch excludes the adapter (survives close); enumeration
 * re-admits it once a pooled acquire succeeds, at most once per interval. */
static void device_error_excludes_adapter(void) {
  hw_decoder_debug_alloc_reinit();
  Ring r;
  if (!ring_open(&r)) {
    printf("SKIP device_error_excludes: no d3d11va-shared session\n");
    ring_close(&r);
    return;
  }
  const int adapter = hw_decoder_adapter(r.hw);
  CHECK(adapter >= 0);
  CHECK(ring_step(&r, 1, 640, 360) == -1);
  hw_decoder_debug_fail_shared_transfer(1);
  AVFrame *resolved = NULL;
  int native = -1;
  CHECK(hw_decoder_resolve_frame(r.hw, r.hwf, &resolved, &native, 640, 360) < 0);
  hw_decoder_debug_fail_shared_transfer(0);
  CHECK(hw_decoder_device_error(r.hw) == 1);
  char reason[160];
  CHECK(reserve_only_on(adapter, reason, sizeof(reason)) == GA_TARGET_CPU);
  CHECK(strstr(reason, "excluded") != NULL);
  hw_decoder_close(r.hw);
  char fallback[192];
  hw_decoder_fallback_reason(r.hw, fallback, sizeof(fallback));
  printf("device lost reason: %s\n", fallback);
  CHECK(strstr(fallback, "device lost") != NULL);
  CHECK(reserve_only_on(adapter, NULL, 0) == GA_TARGET_CPU); /* close keeps it */
  ring_close(&r);
  /* within the re-admission interval: still excluded, no device attempt */
  refresh_enumeration();
  CHECK(reserve_only_on(adapter, NULL, 0) == GA_TARGET_CPU);
  hw_decoder_debug_readmit_interval(0);
  refresh_enumeration();
  CHECK(reserve_only_on(adapter, NULL, 0) == adapter);
  hw_decoder_debug_readmit_interval(-1);
  /* decode-step loss excludes too */
  if (!ring_open(&r)) {
    ring_close(&r);
    return;
  }
  hw_decoder_debug_fail_shared_decode(1);
  CHECK(hw_decoder_check_device_lost(r.hw) == 1);
  hw_decoder_debug_fail_shared_decode(0);
  CHECK(reserve_only_on(hw_decoder_adapter(r.hw), NULL, 0) == GA_TARGET_CPU);
  ring_close(&r);
  hw_decoder_debug_alloc_reinit();
  CHECK(reserve_only_on(adapter, NULL, 0) == adapter);
}

/* ---- Open-time GPU allocator (replaces the four GPU slots) ------------- */

static AVCodecContext *sized_context(enum AVCodecID id, int w, int h) {
  const AVCodec *codec = avcodec_find_decoder(id);
  AVCodecContext *context = avcodec_alloc_context3(codec);
  if (!context) return NULL;
  context->width = context->coded_width = w;
  context->height = context->coded_height = h;
  context->thread_count = 1;
  return context;
}

/* Adapter whose vendor is `vendor`, -1 when absent. */
static int adapter_of_vendor(unsigned vendor) {
  int count = gpu_probe_enumerate();
  for (int i = 0; i < count; ++i) {
    GpuAdapterInfo info;
    if (gpu_probe_adapter_info(i, &info) && info.vendor_id == vendor) return i;
  }
  return -1;
}

/* Qt's device: on Intel when there is one (the burst case of this machine),
 * else DXGI's default adapter. *qt = its adapter, *other = another adapter
 * or -1. NULL when the machine has no hardware video device. */
static ID3D11Device *alloc_qt_device(int *qt, int *other) {
  int intel = adapter_of_vendor(0x8086);
  ID3D11Device *device = intel >= 0 ? device_on(intel) : NULL;
  if (!device) device = create_video_device();
  *qt = device ? gpu_probe_attach(device) : -1;
  *other = -1;
  int count = gpu_probe_enumerate();
  for (int i = 0; i < count && *other < 0; ++i) {
    GpuAdapterInfo info;
    if (i != *qt && gpu_probe_adapter_info(i, &info)) *other = i;
  }
  return device;
}

/* get_format the way FFmpeg calls it: the backend the session ends up on. */
static PlayerDecodeBackend negotiated(HwDecoder *hw, AVCodecContext *context) {
  const AVCodec *codec = avcodec_find_decoder(context->codec_id);
  if (!context->hw_device_ctx || avcodec_open2(context, codec, NULL) != 0)
    return PLAYER_DECODE_SOFTWARE;
  if (context->get_format(context, qt_choices) != AV_PIX_FMT_D3D11)
    return PLAYER_DECODE_SOFTWARE;
  return hw_decoder_backend(hw);
}

/* burst_places_beyond_four: 8 opens at once all land on Qt's GPU (the four
 * initial slots are gone; capacity decides). */
static void burst_places_beyond_four(ID3D11Device *device, int qt) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *hw[8];
  AVCodecContext *context[8];
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  for (int i = 0; i < 8; ++i) {
    hw[i] = hw_decoder_create();
    hw_decoder_set_mode(hw[i], PLAYER_DECODE_MODE_AUTO);
    hw_decoder_set_d3d11_device(hw[i], device);
    context[i] = sized_context(AV_CODEC_ID_H264, 640, 360);
    CHECK(hw_decoder_configure(hw[i], context[i], codec) == 0);
    CHECK(hw_decoder_adapter(hw[i]) == qt);
  }
  CHECK(ga_sessions(qt) == 8);
  int on_qt = 0;
  for (int i = 0; i < 8; ++i)
    on_qt += negotiated(hw[i], context[i]) == PLAYER_DECODE_D3D11VA_QT;
  printf("burst: %d of 8 on d3d11va-qt\n", on_qt);
  CHECK(on_qt == 8);
  for (int i = 0; i < 8; ++i) {
    avcodec_free_context(&context[i]);
    hw_decoder_destroy(hw[i]);
  }
  CHECK(ga_total_sessions() == 0);
}

/* qt_full_goes_secondary: Qt's GPU at HEVC 1000 MPix/s takes three 4K30
 * streams (3 x 248.8 / 1000 = 0.75 <= 0.8); the fourth goes to the other
 * adapter's pooled device. */
static void qt_full_goes_secondary(ID3D11Device *device, int qt, int other) {
  hw_decoder_debug_alloc_reinit();
  GpuAdapterInfo info;
  CHECK(gpu_probe_adapter_info(qt, &info));
  GaAdapter a;
  memset(&a, 0, sizeof(a));
  gpu_capacity_lookup(info.vendor_id, info.device_id, info.subsys_id, &a);
  a.decode_cap[GA_CODEC_HEVC] = 1000;
  a.integrated = info.integrated;
  a.present = 1;
  ga_set_adapter(qt, &a);
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
  HwDecoder *hw[4];
  AVCodecContext *context[4];
  for (int i = 0; i < 4; ++i) {
    hw[i] = hw_decoder_create();
    hw_decoder_set_mode(hw[i], PLAYER_DECODE_MODE_AUTO);
    hw_decoder_set_d3d11_device(hw[i], device);
    hw_decoder_set_stream_rate(hw[i], 30, 30);
    context[i] = sized_context(AV_CODEC_ID_HEVC, 3840, 2160);
    CHECK(hw_decoder_configure(hw[i], context[i], codec) == 0);
  }
  for (int i = 0; i < 3; ++i) CHECK(hw_decoder_adapter(hw[i]) == qt);
  CHECK(hw_decoder_adapter(hw[3]) == other);
  CHECK(ga_sessions(qt) == 3 && ga_sessions(other) == 1);
  CHECK(negotiated(hw[3], context[3]) == PLAYER_DECODE_D3D11VA_SHARED);
  for (int i = 0; i < 4; ++i) {
    avcodec_free_context(&context[i]);
    hw_decoder_destroy(hw[i]);
  }
  CHECK(ga_total_sessions() == 0);
  hw_decoder_debug_alloc_reinit();
}

/* fps_zero_costs_30: a source without a frame rate is costed at 30 fps. */
static void fps_zero_costs_30(ID3D11Device *device) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  hw_decoder_set_stream_rate(hw, 0, 30);
  AVCodecContext *context = sized_context(AV_CODEC_ID_HEVC, 3840, 2160);
  CHECK(hw_decoder_configure(hw, context, avcodec_find_decoder(AV_CODEC_ID_HEVC)) == 0);
  double cost = hw_decoder_debug_ticket_cost(hw);
  printf("fps 0 4K cost %.3f\n", cost);
  CHECK(fabs(cost - 248.832) < 1e-6);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

/* reopen_releases_previous_ticket: a reconfigure (source switch, runtime
 * switch) keeps one ticket per stream, and close returns it. */
static void reopen_releases_previous_ticket(ID3D11Device *device, int qt) {
  hw_decoder_debug_alloc_reinit();
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  for (int i = 0; i < 3; ++i) {
    AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
    CHECK(hw_decoder_configure(hw, context, codec) == 0);
    CHECK(ga_sessions(qt) == 1);
    avcodec_free_context(&context);
  }
  hw_decoder_close(hw);
  CHECK(ga_total_sessions() == 0);
  hw_decoder_close(hw); /* idempotent */
  CHECK(ga_total_sessions() == 0);
  hw_decoder_destroy(hw);
}

/* format_reject_releases_ticket: get_format refusing D3D11 gives the ticket
 * back at once (the stream decodes on the CPU), and close does not release
 * it twice. */
static void format_reject_releases_ticket(ID3D11Device *device, int qt) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *keep = hw_decoder_create(); /* another stream on Qt's GPU */
  hw_decoder_set_mode(keep, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(keep, device);
  AVCodecContext *kept = sized_context(AV_CODEC_ID_H264, 640, 360);
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  CHECK(hw_decoder_configure(keep, kept, codec) == 0);
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(ga_sessions(qt) == 2);
  static const enum AVPixelFormat sw_only[] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  CHECK(context->get_format(context, sw_only) == AV_PIX_FMT_YUV420P);
  CHECK(ga_sessions(qt) == 1);
  hw_decoder_close(hw);
  CHECK(ga_sessions(qt) == 1);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  avcodec_free_context(&kept);
  hw_decoder_destroy(keep);
  CHECK(ga_total_sessions() == 0);
}

/* no_qt_device_uses_pooled_adapter: without a Qt device the stream decodes
 * on the plugin-owned device of the adapter the allocator chose. */
static void no_qt_device_uses_pooled_adapter(void) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, avcodec_find_decoder(AV_CODEC_ID_H264)) == 0);
  int adapter = hw_decoder_adapter(hw);
  CHECK(adapter >= 0);
  CHECK(context_adapter(context) == adapter);
  CHECK(ga_sessions(adapter) == 1 && ga_total_sessions() == 1);
  CHECK(negotiated(hw, context) == PLAYER_DECODE_D3D11VA_SHARED);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  CHECK(ga_total_sessions() == 0);
}

/* software_only_never_reserves */
static void software_only_never_reserves(ID3D11Device *device) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_SOFTWARE_ONLY);
  hw_decoder_set_d3d11_device(hw, device);
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, avcodec_find_decoder(AV_CODEC_ID_H264)) == 0);
  CHECK(context->hw_device_ctx == NULL);
  CHECK(ga_total_sessions() == 0);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

/* No capacity anywhere: AUTO decodes on the CPU with the allocator's reason;
 * HARDWARE_ONLY fails the open with ENOSPC. */
static void no_capacity_cpu_or_refused(ID3D11Device *device) {
  hw_decoder_debug_alloc_reinit();
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i) ga_set_excluded(i, 1);
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(context->hw_device_ctx == NULL);
  char reason[192];
  hw_decoder_fallback_reason(hw, reason, sizeof(reason));
  CHECK(strstr(reason, "fallback cpu") != NULL);
  CHECK(strcmp(reason, hw_decoder_debug_alloc_reason(hw)) == 0);
  hw_decoder_close(hw); /* the reason stays for QML */
  hw_decoder_fallback_reason(hw, reason, sizeof(reason));
  CHECK(strstr(reason, "fallback cpu") != NULL);
  avcodec_free_context(&context);
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_HARDWARE_ONLY);
  context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, codec) == AVERROR(ENOSPC));
  CHECK(context->hw_device_ctx == NULL);
  CHECK(ga_total_sessions() == 0);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  hw_decoder_debug_alloc_reinit();
}

/* ---- Fix round 1: settle the allocator's VRAM once surfaces exist ------- */

/* Decodes up to `frames` frames of `path` on hw (stream configured through
 * hw_decoder_configure, so the allocator placed it) and resolves each one as
 * the video thread does. Returns frames resolved (>= 0), -1 on open errors. */
typedef struct DecodeRun {
  AVFormatContext *fmt;
  AVCodecContext *context;
  HwDecoder *hw;
  int stream;
} DecodeRun;

static int run_open(DecodeRun *r, const char *path, ID3D11Device *device) {
  memset(r, 0, sizeof(*r));
  r->stream = -1;
  if (avformat_open_input(&r->fmt, path, NULL, NULL) < 0) return -1;
  if (avformat_find_stream_info(r->fmt, NULL) < 0) return -1;
  r->stream = av_find_best_stream(r->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
  if (r->stream < 0) return -1;
  AVStream *st = r->fmt->streams[r->stream];
  const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
  r->context = avcodec_alloc_context3(codec);
  if (!r->context || avcodec_parameters_to_context(r->context, st->codecpar) < 0) return -1;
  r->context->thread_count = 1;
  r->hw = hw_decoder_create();
  hw_decoder_set_mode(r->hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(r->hw, device);
  AVRational rate = av_guess_frame_rate(r->fmt, st, NULL);
  hw_decoder_set_stream_rate(r->hw, rate.den ? av_q2d(rate) : 0, 30);
  if (hw_decoder_configure(r->hw, r->context, codec) != 0 || !r->context->hw_device_ctx) return -1;
  return avcodec_open2(r->context, codec, NULL) == 0 ? 0 : -1;
}

static int run_decode(DecodeRun *r, int frames) {
  AVPacket *pkt = av_packet_alloc();
  AVFrame *frame = av_frame_alloc();
  int got = 0;
  while (got < frames && av_read_frame(r->fmt, pkt) >= 0) {
    if (pkt->stream_index == r->stream && avcodec_send_packet(r->context, pkt) >= 0) {
      while (got < frames && avcodec_receive_frame(r->context, frame) == 0) {
        AVFrame *resolved = NULL;
        int native = 0;
        hw_decoder_resolve_frame(r->hw, frame, &resolved, &native, 0, 0);
        ++got;
        av_frame_unref(frame);
      }
    }
    av_packet_unref(pkt);
  }
  av_frame_free(&frame);
  av_packet_free(&pkt);
  return got;
}

static void run_close(DecodeRun *r) {
  avcodec_free_context(&r->context);
  avformat_close_input(&r->fmt);
  hw_decoder_destroy(r->hw);
}

/* After N 4K decodes produced a frame each, their in-flight VRAM is 0 (the
 * surfaces are in the live DXGI reading), so the next reserve sees
 * usage + inflight without the double count. Before the first frame the Qt
 * session already settled the pool part (get_format). */
static int test_settle_on_surfaces(const char *clip) {
  FILE *f = fopen(clip, "rb");
  if (!f) {
    printf("SKIP settle_on_surfaces: clip %s not found\n", clip);
    return 0;
  }
  fclose(f);
  int qt = -1, other = -1;
  ID3D11Device *device = alloc_qt_device(&qt, &other);
  if (!device || qt < 0) {
    printf("SKIP settle_on_surfaces: no hardware D3D11 device with video support\n");
    if (device) ID3D11Device_Release(device);
    return 77;
  }
  hw_decoder_debug_alloc_reinit();
  enum { N = 3 };
  DecodeRun runs[N];
  int opened = 0;
  for (int i = 0; i < N; ++i) {
    if (run_open(&runs[i], clip, device) != 0) {
      run_close(&runs[i]);
      break;
    }
    ++opened;
  }
  CHECK(opened == N);
  uint64_t before = ga_debug_inflight(qt);
  printf("settle: %d sessions on adapter %d, in flight before decode %.1f MiB\n",
         opened, qt, before / 1048576.0);
  CHECK(before > 0);
  for (int i = 0; i < opened; ++i) {
    int got = run_decode(&runs[i], 2);
    CHECK(got >= 1);
    CHECK(hw_decoder_backend(runs[i].hw) != PLAYER_DECODE_SOFTWARE);
  }
  uint64_t after = ga_debug_inflight(qt);
  printf("settle: in flight after first frames %.1f MiB\n", after / 1048576.0);
  CHECK(after == 0);
  CHECK(ga_sessions(qt) == opened);
  for (int i = 0; i < opened; ++i) run_close(&runs[i]);
  CHECK(ga_total_sessions() == 0 && ga_debug_inflight(qt) == 0);
  ID3D11Device_Release(device);
  return 0;
}

/* get_format on a Qt session settles the pool's share at once (before any
 * frame): keep = estimate - pool bytes. */
static void qt_pool_settles_at_get_format(ID3D11Device *device, int qt) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, avcodec_find_decoder(AV_CODEC_ID_H264)) == 0);
  uint64_t reserved = ga_debug_inflight(qt);
  CHECK(reserved == (uint64_t)64 << 20); /* 640x360: the 64 MiB floor */
  CHECK(negotiated(hw, context) == PLAYER_DECODE_D3D11VA_QT);
  uint64_t pool = 0;
  if (context->hw_frames_ctx) {
    AVHWFramesContext *frames = (AVHWFramesContext *)context->hw_frames_ctx->data;
    pool = (uint64_t)frames->initial_pool_size * frames->width * frames->height * 3 / 2;
  }
  printf("qt pool %.1f MiB, in flight after get_format %.1f MiB\n", pool / 1048576.0,
         ga_debug_inflight(qt) / 1048576.0);
  CHECK(pool > 0 && ga_debug_inflight(qt) == reserved - pool);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
  CHECK(ga_debug_inflight(qt) == 0);
}

/* After a get_format rejection the allocator's reason no longer says the
 * stream is on a GPU. */
static void reject_clears_alloc_reason(ID3D11Device *device) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, avcodec_find_decoder(AV_CODEC_ID_H264)) == 0);
  CHECK(strcmp(hw_decoder_debug_alloc_reason(hw), "qt") == 0);
  static const enum AVPixelFormat sw_only[] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  CHECK(context->get_format(context, sw_only) == AV_PIX_FMT_YUV420P);
  CHECK(strcmp(hw_decoder_debug_alloc_reason(hw), "qt") != 0);
  CHECK(strcmp(hw_decoder_debug_alloc_reason(hw), "headroom") != 0);
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

/* qt_without_codec_goes_other: the pool says only the other adapter decodes
 * the stream; it is placed there (d3d11va-shared), not forced onto Qt's
 * adapter. A failed query (mask 0) still lets Qt's adapter try. */
static void qt_without_codec_goes_other(ID3D11Device *device, int qt, int other) {
  hw_decoder_debug_alloc_reinit();
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  hw_decoder_debug_pool_mask(1u << other);
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(hw_decoder_adapter(hw) == other);
  CHECK(ga_sessions(qt) == 0 && ga_sessions(other) == 1);
  avcodec_free_context(&context);
  hw_decoder_debug_pool_mask(0); /* query failed: Qt's adapter still tries */
  context = sized_context(AV_CODEC_ID_H264, 640, 360);
  CHECK(hw_decoder_configure(hw, context, codec) == 0);
  CHECK(hw_decoder_adapter(hw) == qt);
  avcodec_free_context(&context);
  hw_decoder_debug_pool_mask(-1);
  hw_decoder_destroy(hw);
  CHECK(ga_total_sessions() == 0);
}

/* open_log_one_line (spec 5.9): the placement is ONE line
 * "[gpu-alloc] open url=... cost=... -> qt|adapter=N|cpu reason=...". */
static char open_lines[4][1024];
static int open_line_count;
static void open_log_capture(void *avcl, int level, const char *fmt, va_list vl) {
  (void)avcl; (void)level;
  char line[1024];
  vsnprintf(line, sizeof(line), fmt, vl);
  if (strstr(line, "[gpu-alloc] open") && open_line_count < 4)
    snprintf(open_lines[open_line_count++], sizeof(open_lines[0]), "%s", line);
}
static void open_log_one_line(ID3D11Device *device) {
  hw_decoder_debug_alloc_reinit();
  HwDecoder *hw = hw_decoder_create();
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);
  hw_decoder_set_d3d11_device(hw, device);
  hw_decoder_set_url(hw, "rtsp://cam-17/main");
  AVCodecContext *context = sized_context(AV_CODEC_ID_H264, 640, 360);
  open_line_count = 0;
  av_log_set_callback(open_log_capture);
  CHECK(hw_decoder_configure(hw, context, avcodec_find_decoder(AV_CODEC_ID_H264)) == 0);
  av_log_set_callback(av_log_default_callback);
  CHECK(open_line_count == 1);
  if (open_line_count >= 1) {
    printf("open line: %s", open_lines[0]);
    const char *url = strstr(open_lines[0], "url=rtsp://cam-17/main");
    const char *cost = strstr(open_lines[0], "cost=");
    const char *arrow = strstr(open_lines[0], " -> ");
    const char *reason = strstr(open_lines[0], "reason=");
    CHECK(url && cost && arrow && reason && url < cost && cost < arrow && arrow < reason);
  }
  avcodec_free_context(&context);
  hw_decoder_destroy(hw);
}

static void test_allocator_placement(void) {
  int qt = -1, other = -1;
  ID3D11Device *device = alloc_qt_device(&qt, &other);
  if (!device || qt < 0) {
    printf("SKIP allocator placement: no hardware D3D11 device with video support\n");
    if (device) ID3D11Device_Release(device);
    return;
  }
  burst_places_beyond_four(device, qt);
  fps_zero_costs_30(device);
  reopen_releases_previous_ticket(device, qt);
  format_reject_releases_ticket(device, qt);
  no_qt_device_uses_pooled_adapter();
  software_only_never_reserves(device);
  no_capacity_cpu_or_refused(device);
  qt_pool_settles_at_get_format(device, qt);
  reject_clears_alloc_reason(device);
  open_log_one_line(device);
  if (other < 0)
    printf("SKIP qt_full_goes_secondary: one hardware adapter\n");
  else {
    qt_full_goes_secondary(device, qt, other);
    qt_without_codec_goes_other(device, qt, other);
  }
  ID3D11Device_Release(device);
}
#endif

/* argv[1]: a 4K clip for the settle test (missing: that part skips). */
int main(int argc, char **argv) {
  (void)argc;
  (void)argv;
  HwDecoder *hw = hw_decoder_create();
  CHECK(hw != NULL);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);
  CHECK(strcmp(hw_decoder_backend_name(PLAYER_DECODE_SOFTWARE),
               "software") == 0);

  hw_decoder_set_enabled(hw, 1);
  hw_decoder_set_d3d11_device(hw, NULL);
  hw_decoder_close(hw);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);

  char reason[192];
  CHECK(hw_decoder_fallback_reason(hw, reason, sizeof(reason)) == 0);
  hw_decoder_destroy(hw);

#ifdef _WIN32
  test_sticky_runtime_fallback();
  test_qt_device_pool();
  test_target_adapter();
  test_secondary_download_scales();
  test_fix_round_1();
  test_fix_round_2();
  test_shared_device_error();
  test_qt_device_never_device_error();
  mark_saturated_flags_adapter();
  device_error_excludes_adapter();
  loss_during_readmit_probe_stays_excluded();
  test_allocator_placement();
  int settle = test_settle_on_surfaces(argc > 1 ? argv[1] : "");
  if (settle == 77 && !test_failures) {
    printf("settle_on_surfaces skipped (no hardware)\n");
    return 77;
  }
#endif
  TEST_MAIN_END();
}
