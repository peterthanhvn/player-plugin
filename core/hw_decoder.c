#include "hw_decoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d10_1.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/pixdesc.h>

#include "thread_compat.h"

#define HW_REASON_SIZE 192

struct HwDecoder {
  int requested;
  void *external_d3d11_device;

  AVBufferRef *device_ctx;
  enum AVPixelFormat pixel_format;
  AVFrame *transfer_frame;

  volatile int32_t active_backend;
  PlayerDecodeBackend configured_backend;
  int format_rejected;
  int fallback_logged;

  char reason[HW_REASON_SIZE];
  mutex_t reason_mutex;
};

/* All players share the fallback device. Native rendering uses Qt's device
 * instead; this one exists only to keep hardware decode available when Qt's
 * device cannot initialize the decoder. */
static SRWLOCK g_shared_device_lock = SRWLOCK_INIT;
static AVBufferRef *g_shared_device = NULL;

static void set_reason(HwDecoder *hw, const char *reason) {
  MUTEX_LOCK(&hw->reason_mutex);
  snprintf(hw->reason, sizeof(hw->reason), "%s", reason ? reason : "");
  MUTEX_UNLOCK(&hw->reason_mutex);
}

const char *hw_decoder_backend_name(PlayerDecodeBackend backend) {
  switch (backend) {
  case PLAYER_DECODE_D3D11VA_QT: return "d3d11va-qt";
  case PLAYER_DECODE_D3D11VA_SHARED: return "d3d11va-shared";
  default: return "software";
  }
}

static void set_failure(HwDecoder *hw, PlayerDecodeBackend backend,
                        const char *stage, int error) {
  char error_text[96];
  char reason[HW_REASON_SIZE];
  av_strerror(error, error_text, sizeof(error_text));
  snprintf(reason, sizeof(reason), "%s %s failed: %s",
           hw_decoder_backend_name(backend), stage, error_text);
  set_reason(hw, reason);
  fprintf(stderr, "[player] %s; trying next decode backend\n", reason);
}

static int acquire_shared_device(AVBufferRef **out) {
  int ret = 0;
  *out = NULL;
  AcquireSRWLockExclusive(&g_shared_device_lock);
  if (!g_shared_device)
    ret = av_hwdevice_ctx_create(&g_shared_device, AV_HWDEVICE_TYPE_D3D11VA,
                                 NULL, NULL, 0);
  if (ret >= 0) {
    *out = av_buffer_ref(g_shared_device);
    if (!*out)
      ret = AVERROR(ENOMEM);
  }
  ReleaseSRWLockExclusive(&g_shared_device_lock);
  return ret;
}

static int create_qt_device(void *native_device, AVBufferRef **out) {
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

static enum AVPixelFormat select_format(AVCodecContext *ctx,
                                        const enum AVPixelFormat *formats) {
  HwDecoder *hw = (HwDecoder *)ctx->opaque;
  for (const enum AVPixelFormat *fmt = formats;
       *fmt != AV_PIX_FMT_NONE; ++fmt) {
    if (*fmt == hw->pixel_format) {
      atom_store32(&hw->active_backend, hw->configured_backend);
      printf("[player] hardware decode active: %s\n",
             hw_decoder_backend_name(hw->configured_backend));
      return *fmt;
    }
  }

  atom_store32(&hw->active_backend, PLAYER_DECODE_SOFTWARE);
  hw->format_rejected = 1;
  set_reason(hw, "D3D11VA runtime format unavailable");
  for (const enum AVPixelFormat *fmt = formats;
       *fmt != AV_PIX_FMT_NONE; ++fmt) {
    const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(*fmt);
    if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
      if (!hw->fallback_logged) {
        fprintf(stderr, "[player] D3D11VA runtime setup failed, using software decode\n");
        hw->fallback_logged = 1;
      }
      return *fmt;
    }
  }
  fprintf(stderr, "[player] no usable hardware or software pixel format\n");
  return AV_PIX_FMT_NONE;
}

static int codec_supports_d3d11va(const AVCodec *codec,
                                   enum AVPixelFormat *pixel_format) {
  const AVCodecHWConfig *config = NULL;
  for (int i = 0; (config = avcodec_get_hw_config(codec, i)) != NULL; ++i) {
    if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
        config->device_type == AV_HWDEVICE_TYPE_D3D11VA) {
      *pixel_format = config->pix_fmt;
      return 1;
    }
  }
  return 0;
}

static void release_session_resources(HwDecoder *hw) {
  av_frame_free(&hw->transfer_frame);
  av_buffer_unref(&hw->device_ctx);
  hw->pixel_format = AV_PIX_FMT_NONE;
  hw->configured_backend = PLAYER_DECODE_SOFTWARE;
  hw->format_rejected = 0;
  hw->fallback_logged = 0;
  atom_store32(&hw->active_backend, PLAYER_DECODE_SOFTWARE);
}

static int configure_candidate(HwDecoder *hw, AVCodecContext *ctx,
                               const AVCodec *codec,
                               PlayerDecodeBackend backend) {
  if (!codec_supports_d3d11va(codec, &hw->pixel_format))
    return AVERROR(ENOSYS);

  int ret = backend == PLAYER_DECODE_D3D11VA_QT
                ? create_qt_device(hw->external_d3d11_device, &hw->device_ctx)
                : acquire_shared_device(&hw->device_ctx);
  if (ret < 0)
    return ret;

  ctx->opaque = hw;
  ctx->get_format = select_format;
  ctx->hw_device_ctx = av_buffer_ref(hw->device_ctx);
  if (!ctx->hw_device_ctx)
    return AVERROR(ENOMEM);

  hw->configured_backend = backend;
  hw->format_rejected = 0;
  return 0;
}

static AVCodecContext *new_codec_context(const AVCodec *codec,
                                         const AVCodecParameters *params,
                                         int thread_count) {
  AVCodecContext *ctx = avcodec_alloc_context3(codec);
  if (!ctx)
    return NULL;
  const int ret = avcodec_parameters_to_context(ctx, params);
  if (ret < 0) {
    avcodec_free_context(&ctx);
    return NULL;
  }
  ctx->thread_count = thread_count;
  return ctx;
}

HwDecoder *hw_decoder_create(void) {
  HwDecoder *hw = (HwDecoder *)calloc(1, sizeof(*hw));
  if (!hw)
    return NULL;
  MUTEX_INIT(&hw->reason_mutex);
  hw->pixel_format = AV_PIX_FMT_NONE;
  atom_store32(&hw->active_backend, PLAYER_DECODE_SOFTWARE);
  return hw;
}

void hw_decoder_destroy(HwDecoder *hw) {
  if (!hw)
    return;
  release_session_resources(hw);
  MUTEX_DESTROY(&hw->reason_mutex);
  free(hw);
}

void hw_decoder_set_enabled(HwDecoder *hw, int enabled) {
  if (hw)
    hw->requested = enabled != 0;
}

void hw_decoder_set_d3d11_device(HwDecoder *hw, void *device) {
  if (hw)
    hw->external_d3d11_device = device;
}

int hw_decoder_open(HwDecoder *hw, const AVCodec *codec,
                    const AVCodecParameters *params, int thread_count,
                    AVCodecContext **out_ctx) {
  if (!hw || !codec || !params || !out_ctx)
    return AVERROR(EINVAL);
  *out_ctx = NULL;
  release_session_resources(hw);
  set_reason(hw, "");

  int ret = AVERROR(ENOSYS);
  if (hw->requested) {
    PlayerDecodeBackend candidates[2];
    int count = 0;
    if (hw->external_d3d11_device)
      candidates[count++] = PLAYER_DECODE_D3D11VA_QT;
    candidates[count++] = PLAYER_DECODE_D3D11VA_SHARED;

    for (int i = 0; i < count; ++i) {
      const PlayerDecodeBackend backend = candidates[i];
      AVCodecContext *ctx = new_codec_context(codec, params, thread_count);
      if (!ctx)
        return AVERROR(ENOMEM);

      ret = configure_candidate(hw, ctx, codec, backend);
      if (ret < 0) {
        set_failure(hw, backend, "setup", ret);
        avcodec_free_context(&ctx);
        release_session_resources(hw);
        continue;
      }

      ret = avcodec_open2(ctx, codec, NULL);
      if (ret < 0) {
        set_failure(hw, backend, "open", ret);
        avcodec_free_context(&ctx);
        release_session_resources(hw);
        continue;
      }

      if (hw->format_rejected) {
        ret = AVERROR(ENOSYS);
        set_failure(hw, backend, "runtime format", ret);
        avcodec_free_context(&ctx);
        release_session_resources(hw);
        continue;
      }

      hw->transfer_frame = av_frame_alloc();
      if (!hw->transfer_frame) {
        set_failure(hw, backend, "transfer frame allocation", AVERROR(ENOMEM));
        avcodec_free_context(&ctx);
        release_session_resources(hw);
        continue;
      }
      atom_store32(&hw->active_backend, backend);
      *out_ctx = ctx;
      return 0;
    }
  }

  AVCodecContext *ctx = new_codec_context(codec, params, thread_count);
  if (!ctx)
    return AVERROR(ENOMEM);
  ret = avcodec_open2(ctx, codec, NULL);
  if (ret < 0) {
    avcodec_free_context(&ctx);
    return ret;
  }
  atom_store32(&hw->active_backend, PLAYER_DECODE_SOFTWARE);
  if (hw->requested)
    fprintf(stderr, "[player] hardware backends unavailable; using software decode\n");
  *out_ctx = ctx;
  return 0;
}

void hw_decoder_close(HwDecoder *hw) {
  if (hw)
    release_session_resources(hw);
}

int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame,
                             AVFrame **decoded, int *native_nv12) {
  if (!hw || !frame || !decoded || !native_nv12)
    return AVERROR(EINVAL);
  *decoded = frame;
  *native_nv12 = 0;

  if (hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE ||
      frame->format != hw->pixel_format)
    return 0;

  if (hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_QT &&
      frame->hw_frames_ctx) {
    AVHWFramesContext *frames = (AVHWFramesContext *)frame->hw_frames_ctx->data;
    if (frames->sw_format == AV_PIX_FMT_NV12) {
      *native_nv12 = 1;
      return 0;
    }
  }

  av_frame_unref(hw->transfer_frame);
  int ret = av_hwframe_transfer_data(hw->transfer_frame, frame, 0);
  if (ret < 0)
    return ret;
  av_frame_copy_props(hw->transfer_frame, frame);
  *decoded = hw->transfer_frame;
  return 0;
}

PlayerDecodeBackend hw_decoder_backend(HwDecoder *hw) {
  return hw ? (PlayerDecodeBackend)atom_load32(&hw->active_backend)
            : PLAYER_DECODE_SOFTWARE;
}

size_t hw_decoder_fallback_reason(HwDecoder *hw, char *buf, size_t bufsize) {
  if (!buf || bufsize == 0)
    return 0;
  buf[0] = '\0';
  if (!hw)
    return 0;
  MUTEX_LOCK(&hw->reason_mutex);
  size_t len = strlen(hw->reason);
  if (len >= bufsize)
    len = bufsize - 1;
  memcpy(buf, hw->reason, len);
  MUTEX_UNLOCK(&hw->reason_mutex);
  buf[len] = '\0';
  return len;
}
