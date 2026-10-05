#include "hw_decoder.h"
#include "gpu_probe.h"
#include "player_private.h"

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

#define HW_REASON_SIZE 192

struct HwDecoder {
  PlayerDecodeMode mode;
  void *external_d3d11_device;

  AVBufferRef *device_ctx;
  enum AVPixelFormat pixel_format;
  AVFrame *transfer_frame;

  PlayerDecodeBackend active_backend;
  PlayerDecodeBackend configured_backend;
  int format_rejected;
  int fallback_logged;
  int gpu_slot_reserved;
  int adapter;

  char reason[HW_REASON_SIZE];
  FFPMutex *mutex;
};

static SRWLOCK shared_device_lock = SRWLOCK_INIT;
static AVBufferRef *shared_device;
static volatile LONG shared_adapter = -1;

static void set_status(HwDecoder *hw, PlayerDecodeBackend active,
                       const char *reason) {
  ffp_mutex_lock(hw->mutex);
  hw->active_backend = active;
  av_strlcpy(hw->reason, reason ? reason : "", sizeof(hw->reason));
  ffp_mutex_unlock(hw->mutex);
}

static void set_active_backend(HwDecoder *hw, PlayerDecodeBackend active) {
  ffp_mutex_lock(hw->mutex);
  hw->active_backend = active;
  ffp_mutex_unlock(hw->mutex);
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
  set_status(hw, PLAYER_DECODE_SOFTWARE, reason);
  av_log(NULL, AV_LOG_WARNING, "[player] %s; trying next backend\n", reason);
}

static int acquire_shared_device(AVBufferRef **output) {
  int result = 0;
  *output = NULL;
  AcquireSRWLockExclusive(&shared_device_lock);
  if (!shared_device)
    result = av_hwdevice_ctx_create(&shared_device,
                                    AV_HWDEVICE_TYPE_D3D11VA, NULL, NULL, 0);
  if (result >= 0 && !(*output = av_buffer_ref(shared_device)))
    result = AVERROR(ENOMEM);
  ReleaseSRWLockExclusive(&shared_device_lock);
  return result;
}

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

static int codec_supports_d3d11va(const AVCodec *codec,
                                  enum AVPixelFormat *pixel_format) {
  if (!codec)
    return 0;
  for (int index = 0;; ++index) {
    const AVCodecHWConfig *config = avcodec_get_hw_config(codec, index);
    if (!config)
      return 0;
    if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
        config->device_type == AV_HWDEVICE_TYPE_D3D11VA) {
      *pixel_format = config->pix_fmt;
      return 1;
    }
  }
}

static enum AVPixelFormat select_format(AVCodecContext *context,
                                        const enum AVPixelFormat *formats) {
  HwDecoder *hw = context->opaque;
  if (!hw)
    return AV_PIX_FMT_NONE;

  /* FFmpeg removes a failed hardware format only from the local choices of
   * the current ff_get_format() call. A later codec reconfiguration creates a
   * fresh list containing D3D11 again. Keep the fallback sticky for this
   * decoder session; otherwise a software stream retries D3D11 indefinitely
   * and can become hardware-backed after its admission reservation was
   * already released. release_session() clears the latch on a real reopen. */
  if (!hw->format_rejected) {
    for (const enum AVPixelFormat *format = formats;
         *format != AV_PIX_FMT_NONE; ++format) {
      if (*format == hw->pixel_format) {
        /* Camera IP thuong phat profile_idc=66 ma khong bat
         * constraint_set1_flag, nen ff_h264_get_profile() tra ve BASELINE
         * (66) thay vi CONSTRAINED_BASELINE (578). dxva2.c chi chap nhan
         * 578/77/100 (prof_h264_high) nen loai sach moi GUID H.264 va ca
         * fleet camera roi ve software du GPU thua suc giai ma. Noi dung
         * stream van la constrained baseline (khong FMO/ASO) -- da kiem
         * chung PPS num_slice_groups_minus1=0. Co nay chi tat dung buoc so
         * khop profile; kiem tra GUID va surface format cua driver van giu
         * nguyen, nen stream that su khong hop van fallback software sach. */
        // if (context->codec_id == AV_CODEC_ID_H264 &&
        //     context->profile == AV_PROFILE_H264_BASELINE) {
        //   context->hwaccel_flags |= AV_HWACCEL_FLAG_ALLOW_PROFILE_MISMATCH;
        //   av_log(NULL, AV_LOG_INFO,
        //          "[hwdecode] H.264 baseline without constraint_set1; "
        //          "allowing DXVA profile mismatch %dx%d\n",
        //          context->width, context->height);
        // }
        /* Keep an earlier Qt-device failure reason when shared D3D11VA is the
         * backend that succeeded. QML needs that reason to explain fallback. */
        set_active_backend(hw, hw->configured_backend);
        return *format;
      }
    }

    hw->format_rejected = 1;
    if (hw->gpu_slot_reserved) {
      decode_scheduler_release_gpu_slot();
      hw->gpu_slot_reserved = 0;
    }
    if (!hw->fallback_logged) {
      hw->fallback_logged = 1;
      /* Ly do that cua DXVA (vi du "No decoder device for codec found" khi
       * camera phat H.264 profile_idc=66 ma khong bat constraint_set1_flag)
       * nam o muc AV_LOG_VERBOSE nen bi capture_level=AV_LOG_INFO nuot mat.
       * In kem codec/profile/kich thuoc de chan doan ngay tu log nay. */
      av_log(NULL, AV_LOG_WARNING,
             "[hwdecode] D3D11 runtime format rejected; locking decoder "
             "session to software codec=%s profile=%d %dx%d "
             "(dxva reason at -loglevel verbose)\n",
             avcodec_get_name(context->codec_id), context->profile,
             context->width, context->height);
    }
  }

  if (hw->mode == PLAYER_DECODE_MODE_HARDWARE_ONLY) {
    set_status(hw, PLAYER_DECODE_SOFTWARE,
               "D3D11VA runtime format unavailable; software fallback disabled");
    return AV_PIX_FMT_NONE;
  }
  set_status(hw, PLAYER_DECODE_SOFTWARE,
             "D3D11VA runtime format unavailable; using software decode");
  for (const enum AVPixelFormat *format = formats;
       *format != AV_PIX_FMT_NONE; ++format) {
    const AVPixFmtDescriptor *descriptor = av_pix_fmt_desc_get(*format);
    if (descriptor && !(descriptor->flags & AV_PIX_FMT_FLAG_HWACCEL))
      return *format;
  }
  return AV_PIX_FMT_NONE;
}

static void release_session(HwDecoder *hw) {
  if (hw->gpu_slot_reserved) {
    decode_scheduler_release_gpu_slot();
    hw->gpu_slot_reserved = 0;
  }
  av_frame_free(&hw->transfer_frame);
  av_buffer_unref(&hw->device_ctx);
  hw->pixel_format = AV_PIX_FMT_NONE;
  hw->configured_backend = PLAYER_DECODE_SOFTWARE;
  hw->format_rejected = 0;
  hw->fallback_logged = 0;
  set_status(hw, PLAYER_DECODE_SOFTWARE, "");
}

HwDecoder *hw_decoder_create(void) {
  HwDecoder *hw = calloc(1, sizeof(*hw));
  if (!hw)
    return NULL;
  hw->mutex = ffp_mutex_create();
  if (!hw->mutex) {
    free(hw);
    return NULL;
  }
  hw->pixel_format = AV_PIX_FMT_NONE;
  hw->adapter = -1;
  return hw;
}

void hw_decoder_destroy(HwDecoder *hw) {
  if (!hw)
    return;
  release_session(hw);
  ffp_mutex_destroy(hw->mutex);
  free(hw);
}

void hw_decoder_set_enabled(HwDecoder *hw, int enabled) {
  if (hw)
    hw->mode = enabled ? PLAYER_DECODE_MODE_AUTO : PLAYER_DECODE_MODE_SOFTWARE_ONLY;
}

void hw_decoder_set_mode(HwDecoder *hw, PlayerDecodeMode mode) {
  if (hw) hw->mode = mode;
}

void hw_decoder_set_d3d11_device(HwDecoder *hw, void *device) {
  if (hw) {
    hw->external_d3d11_device = device;
    hw->adapter = device ? gpu_probe_attach(device) : -1;
  }
}

int hw_decoder_configure(HwDecoder *hw, AVCodecContext *context,
                         const AVCodec *codec) {
  if (!hw || !context || !codec)
    return AVERROR(EINVAL);
  release_session(hw);
  if (hw->mode == PLAYER_DECODE_MODE_SOFTWARE_ONLY)
    return 0;
  if (!decode_scheduler_reserve_gpu_slot()) {
    set_status(hw, PLAYER_DECODE_SOFTWARE, "initial GPU slots occupied or GPU admission paused");
    return hw->mode == PLAYER_DECODE_MODE_HARDWARE_ONLY ? AVERROR(ENOSPC) : 0;
  }
  hw->gpu_slot_reserved = 1;
  if (!codec_supports_d3d11va(codec, &hw->pixel_format)) {
    set_status(hw, PLAYER_DECODE_SOFTWARE,
               "decoder does not support D3D11VA; using software decode");
    release_session(hw);
    return AVERROR(ENOTSUP);
  }

  int result = AVERROR(ENODEV);
  if (hw->external_d3d11_device) {
    result = create_qt_device(hw->external_d3d11_device, &hw->device_ctx);
    if (result >= 0)
      hw->configured_backend = PLAYER_DECODE_D3D11VA_QT;
    else
      set_failure(hw, PLAYER_DECODE_D3D11VA_QT, "setup", result);
  }
  if (!hw->device_ctx) {
    result = acquire_shared_device(&hw->device_ctx);
    if (result >= 0)
      hw->configured_backend = PLAYER_DECODE_D3D11VA_SHARED;
    else
      set_failure(hw, PLAYER_DECODE_D3D11VA_SHARED, "setup", result);
  }
  if (!hw->device_ctx) {
    release_session(hw);
    return result;
  }

  AVHWDeviceContext *base = (AVHWDeviceContext *)hw->device_ctx->data;
  AVD3D11VADeviceContext *d3d = base->hwctx;
  hw->adapter = gpu_probe_attach(d3d->device);
  if (hw->configured_backend == PLAYER_DECODE_D3D11VA_SHARED)
    InterlockedExchange(&shared_adapter,hw->adapter);
  context->opaque = hw;
  context->get_format = select_format;
  context->hw_device_ctx = av_buffer_ref(hw->device_ctx);
  if (!context->hw_device_ctx) {
    release_session(hw);
    return AVERROR(ENOMEM);
  }

  hw->transfer_frame = av_frame_alloc();
  if (!hw->transfer_frame) {
    release_session(hw);
    return AVERROR(ENOMEM);
  }
  return 0;
}

int hw_decoder_adapter(HwDecoder *hw) {
  if (!hw) return -1;
  return hw->adapter>=0 ? hw->adapter :
      (int)InterlockedCompareExchange(&shared_adapter,0,0);
}
void hw_decoder_close(HwDecoder *hw) {
  if (hw)
    release_session(hw);
}

int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame,
                             AVFrame **resolved, int *native_nv12) {
  if (!hw || !frame || !resolved || !native_nv12)
    return AVERROR(EINVAL);
  *resolved = frame;
  *native_nv12 = 0;

  PlayerDecodeBackend backend = hw_decoder_backend(hw);
  if (backend == PLAYER_DECODE_SOFTWARE ||
      frame->format != hw->pixel_format)
    return 0;

  if (backend == PLAYER_DECODE_D3D11VA_QT && frame->hw_frames_ctx) {
    AVHWFramesContext *frames = (AVHWFramesContext *)frame->hw_frames_ctx->data;
    if (frames->sw_format == AV_PIX_FMT_NV12) {
      *native_nv12 = 1;
      return 0;
    }
  }

  av_frame_unref(hw->transfer_frame);
  int result = av_hwframe_transfer_data(hw->transfer_frame, frame, 0);
  if (result < 0)
    return result;
  av_frame_copy_props(hw->transfer_frame, frame);
  *resolved = hw->transfer_frame;
  return 0;
}

PlayerDecodeBackend hw_decoder_backend(HwDecoder *hw) {
  if (!hw)
    return PLAYER_DECODE_SOFTWARE;
  ffp_mutex_lock(hw->mutex);
  PlayerDecodeBackend backend = hw->active_backend;
  ffp_mutex_unlock(hw->mutex);
  return backend;
}

size_t hw_decoder_fallback_reason(HwDecoder *hw, char *buffer,
                                  size_t buffer_size) {
  if (!buffer || buffer_size == 0)
    return 0;
  buffer[0] = '\0';
  if (!hw)
    return 0;
  ffp_mutex_lock(hw->mutex);
  size_t length = strlen(hw->reason);
  if (length >= buffer_size)
    length = buffer_size - 1;
  memcpy(buffer, hw->reason, length);
  buffer[length] = '\0';
  ffp_mutex_unlock(hw->mutex);
  return length;
}

void player_set_hardware_decode(Player *player, int enabled) {
  if (!player)
    return;
  player->config.decode_mode = enabled ? PLAYER_DECODE_MODE_AUTO
                                       : PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  hw_decoder_set_enabled(player->hw_decoder, enabled);
  av_freep(&player->config.hwaccel);
  if (enabled)
    player->config.hwaccel = av_strdup("d3d11va");
}

void player_set_decode_mode(Player *player, PlayerDecodeMode mode) {
  if (!player || mode < PLAYER_DECODE_MODE_AUTO ||
      mode > PLAYER_DECODE_MODE_SOFTWARE_ONLY) return;
  player->config.decode_mode = mode;
  hw_decoder_set_mode(player->hw_decoder, mode);
  av_freep(&player->config.hwaccel);
  if (mode != PLAYER_DECODE_MODE_SOFTWARE_ONLY)
    player->config.hwaccel = av_strdup("d3d11va");
}

void player_set_d3d11_device(Player *player, void *device) {
  if (player)
    hw_decoder_set_d3d11_device(player->hw_decoder, device);
}

void player_set_performance_log(Player *player, int enabled) {
  if (player)
    player->performance_log = enabled != 0;
}

PlayerDecodeBackend player_get_decode_backend(Player *player) {
  return player ? hw_decoder_backend(player->hw_decoder)
                : PLAYER_DECODE_SOFTWARE;
}

int player_is_hardware_decode_active(Player *player) {
  return player_get_decode_backend(player) != PLAYER_DECODE_SOFTWARE;
}

const char *player_decode_backend_name(PlayerDecodeBackend backend) {
  return hw_decoder_backend_name(backend);
}

size_t player_get_fallback_reason(Player *player, char *buffer,
                                  size_t buffer_size) {
  return hw_decoder_fallback_reason(player ? player->hw_decoder : NULL,
                                    buffer, buffer_size);
}

int player_request_decode_backend(Player *player, int use_hardware) {
  if (!player) return AVERROR(EINVAL);
  if (player->video_stream < 0) return AVERROR(EAGAIN);
  if (use_hardware && player->config.decode_mode == PLAYER_DECODE_MODE_SOFTWARE_ONLY)
    return AVERROR(EPERM);
  if (use_hardware && InterlockedCompareExchange(&player->hw_promotion_blocked,0,0))
    return AVERROR(ENOTSUP);
  InterlockedExchange(&player->decode_switch_request,use_hardware ? 1 : 2);
  return 0;
}
