#include "player_internal.h"
#include "hw_decoder.h"

#include <libavutil/error.h>
#include <libavutil/pixdesc.h>

#ifdef _WIN32
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d10_1.h>
#include <libavutil/hwcontext_d3d11va.h>

static SRWLOCK shared_device_lock = SRWLOCK_INIT;
static AVBufferRef *shared_device;
#endif

static void set_backend(Player *is, PlayerDecodeBackend configured,
                        PlayerDecodeBackend active, const char *reason) {
  ffp_mutex_lock(is->hw_mutex);
  is->configured_decode_backend = configured;
  is->active_decode_backend = active;
  av_strlcpy(is->hw_fallback_reason, reason ? reason : "",
             sizeof(is->hw_fallback_reason));
  ffp_mutex_unlock(is->hw_mutex);
}

static enum AVPixelFormat get_hw_format(AVCodecContext *ctx,
                                        const enum AVPixelFormat *formats) {
  Player *is = ctx->opaque;
  for (const enum AVPixelFormat *format = formats;
       *format != AV_PIX_FMT_NONE; ++format) {
    if (*format == is->hw_pixel_format) {
      set_backend(is, is->configured_decode_backend,
                  is->configured_decode_backend, "");
      return *format;
    }
  }

  set_backend(is, is->configured_decode_backend, PLAYER_DECODE_SOFTWARE,
              "D3D11VA runtime format unavailable");
  for (const enum AVPixelFormat *format = formats;
       *format != AV_PIX_FMT_NONE; ++format) {
    const AVPixFmtDescriptor *descriptor = av_pix_fmt_desc_get(*format);
    if (descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL))
      return *format;
  }
  return AV_PIX_FMT_NONE;
}

static int find_hw_format(const AVCodec *codec, enum AVHWDeviceType type,
                          enum AVPixelFormat *pixel_format) {
  for (int index = 0;; ++index) {
    const AVCodecHWConfig *config = avcodec_get_hw_config(codec, index);
    if (!config)
      return AVERROR(ENOTSUP);
    if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
        config->device_type == type) {
      *pixel_format = config->pix_fmt;
      return 0;
    }
  }
}

#ifdef _WIN32
static int create_qt_device(void *native_device, AVBufferRef **output) {
  AVBufferRef *reference = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
  if (!reference)
    return AVERROR(ENOMEM);
  AVHWDeviceContext *base = (AVHWDeviceContext *)reference->data;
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
  int result = av_hwdevice_ctx_init(reference);
  if (result < 0)
    av_buffer_unref(&reference);
  else
    *output = reference;
  return result;
}

static int acquire_shared_device(AVBufferRef **output) {
  int result = 0;
  AcquireSRWLockExclusive(&shared_device_lock);
  if (!shared_device)
    result = av_hwdevice_ctx_create(&shared_device,
                                    AV_HWDEVICE_TYPE_D3D11VA, NULL, NULL, 0);
  if (result >= 0 && !(*output = av_buffer_ref(shared_device)))
    result = AVERROR(ENOMEM);
  ReleaseSRWLockExclusive(&shared_device_lock);
  return result;
}
#endif

int hw_decoder_configure(Player *is, AVCodecContext *avctx,
                         const AVCodec *codec) {
  if (!is->config.hwaccel)
    return 0;

  enum AVHWDeviceType type = av_hwdevice_find_type_by_name(is->config.hwaccel);
  if (type == AV_HWDEVICE_TYPE_NONE)
    return AVERROR(ENOTSUP);
  int result = find_hw_format(codec, type, &is->hw_pixel_format);
  if (result < 0)
    return result;

  AVBufferRef *device = NULL;
#ifdef _WIN32
  if (type == AV_HWDEVICE_TYPE_D3D11VA) {
    if (is->external_d3d11_device) {
      result = create_qt_device(is->external_d3d11_device, &device);
      if (result >= 0)
        set_backend(is, PLAYER_DECODE_D3D11VA_QT,
                    PLAYER_DECODE_SOFTWARE, "");
    }
    if (!device) {
      result = acquire_shared_device(&device);
      if (result >= 0)
        set_backend(is, PLAYER_DECODE_D3D11VA_SHARED,
                    PLAYER_DECODE_SOFTWARE,
                    is->external_d3d11_device
                        ? "d3d11va-qt setup failed; using shared device"
                        : "");
    }
  } else
#endif
  {
    result = av_hwdevice_ctx_create(&device, type, NULL, NULL, 0);
  }

  if (result < 0 || !device) {
    set_backend(is, PLAYER_DECODE_SOFTWARE, PLAYER_DECODE_SOFTWARE,
                "hardware device setup failed; using software decode");
    return result < 0 ? result : AVERROR(ENODEV);
  }

  avctx->hw_device_ctx = device;
  avctx->opaque = is;
  avctx->get_format = get_hw_format;
  return 0;
}

int hw_decoder_resolve_frame(Player *is, AVFrame *decoded,
                             AVFrame **resolved) {
  *resolved = decoded;
  if (player_get_decode_backend(is) != PLAYER_DECODE_D3D11VA_SHARED ||
      decoded->format != is->hw_pixel_format)
    return 0;

  if (!is->hw_transfer_frame) {
    is->hw_transfer_frame = av_frame_alloc();
    if (!is->hw_transfer_frame)
      return AVERROR(ENOMEM);
  }
  av_frame_unref(is->hw_transfer_frame);
  int result = av_hwframe_transfer_data(is->hw_transfer_frame, decoded, 0);
  if (result < 0)
    return result;
  av_frame_copy_props(is->hw_transfer_frame, decoded);
  *resolved = is->hw_transfer_frame;
  return 0;
}

void player_set_hardware_decode(Player *player, int enabled) {
  if (!player)
    return;
  av_freep(&player->config.hwaccel);
  if (enabled)
    player->config.hwaccel = av_strdup("d3d11va");
}

void player_set_d3d11_device(Player *player, void *device) {
  if (player)
    player->external_d3d11_device = device;
}

void player_set_performance_log(Player *player, int enabled) {
  if (player)
    player->performance_log = enabled != 0;
}

PlayerDecodeBackend player_get_decode_backend(Player *player) {
  if (!player)
    return PLAYER_DECODE_SOFTWARE;
  ffp_mutex_lock(player->hw_mutex);
  PlayerDecodeBackend backend = player->active_decode_backend;
  ffp_mutex_unlock(player->hw_mutex);
  return backend;
}

int player_is_hardware_decode_active(Player *player) {
  return player_get_decode_backend(player) != PLAYER_DECODE_SOFTWARE;
}

const char *player_decode_backend_name(PlayerDecodeBackend backend) {
  switch (backend) {
  case PLAYER_DECODE_D3D11VA_QT: return "d3d11va-qt";
  case PLAYER_DECODE_D3D11VA_SHARED: return "d3d11va-shared";
  default: return "software";
  }
}

size_t player_get_fallback_reason(Player *player, char *buffer,
                                  size_t buffer_size) {
  if (!buffer || buffer_size == 0)
    return 0;
  buffer[0] = '\0';
  if (!player)
    return 0;
  ffp_mutex_lock(player->hw_mutex);
  size_t length = strlen(player->hw_fallback_reason);
  if (length >= buffer_size)
    length = buffer_size - 1;
  memcpy(buffer, player->hw_fallback_reason, length);
  buffer[length] = '\0';
  ffp_mutex_unlock(player->hw_mutex);
  return length;
}
