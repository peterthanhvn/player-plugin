#include "hw_decoder.h"
#include "gpu_probe.h"
#include "gpu_device_pool.h"
#include "gpu_allocator.h"
#include "gpu_capacity.h"
#include "secondary_scaler.h"
#include "load_control_config.h"
#include "player_private.h"
#include "player_sync.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d10_1.h>
#include <dxgi1_2.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/pixdesc.h>

#define HW_REASON_SIZE 192

/* gpu_allocator.h stays FFmpeg-free with its own copy of the codec ids. */
_Static_assert(GA_AV_CODEC_ID_H264 == AV_CODEC_ID_H264, "GA_AV_CODEC_ID_H264 != AV_CODEC_ID_H264");
_Static_assert(GA_AV_CODEC_ID_HEVC == AV_CODEC_ID_HEVC, "GA_AV_CODEC_ID_HEVC != AV_CODEC_ID_HEVC");

struct HwDecoder {
  PlayerDecodeMode mode;
  void *external_d3d11_device;

  AVBufferRef *device_ctx;
  enum AVPixelFormat pixel_format;
  AVFrame *transfer_frame;
  /* Secondary-GPU sessions: scale on that GPU, download cell-sized NV12. */
  SecondaryScaler *secondary;
  int secondary_failed; /* video processor refused / not NV12: full downloads this session */
  unsigned secondary_logged; /* error codes already logged this session (bit per kind) */
  int passthrough_logged;
  /* A secondary-GPU (d3d11va-shared) download failed outright: the device is
   * lost or broken (TDR, driver reset). The video thread drops its frames.
   * Cleared with the session. Video thread only. */
  int device_error;
  int serial; /* packet serial of the frames in the readback ring */

  PlayerDecodeBackend active_backend;
  PlayerDecodeBackend configured_backend;
  int format_rejected;
  int fallback_logged;
  /* Open-time allocator placement of the current session (target
   * GA_TARGET_REFUSED when none is held; ga_release is idempotent). */
  GaTicket ticket;
  double fps;         /* source rate for the next configure (0 = unknown -> 30) */
  int max_render_fps; /* render rate cap of the cell (default 30) */
  int adapter;        /* adapter of the current device session, -1 none */
  int qt_adapter;     /* adapter of the Qt device, -1 none */
  int pool_has_srv; /* guarded by mutex */

  char url[512];       /* source URL for the placement line ("" = none) */
  char reason[HW_REASON_SIZE];
  FFPMutex *mutex;
};

static volatile LONG debug_refuse_srv_pool;
static volatile LONG debug_fail_qt_device;
static volatile LONG debug_fail_shared_transfer;
static volatile LONG debug_fail_shared_decode;

static void latch_device_error(HwDecoder *hw);

/* Live placement after every change, one line (open, close, CPU fallback):
 * every adapter by index and name, Qt's render adapter marked. */
static void log_alloc_summary(const HwDecoder *hw, const char *event) {
  GaSummary s;
  ga_summary(&s);
  GpuAdapterInfo info[GA_MAX_ADAPTERS];
  const char *names[GA_MAX_ADAPTERS] = {0};
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i)
    if (s.present[i] && gpu_probe_adapter_info(i, &info[i]))
      names[i] = info[i].name;
  char line[1200];
  ga_format_summary(&s, hw ? hw->qt_adapter : -1, names, line, sizeof(line));
  av_log(NULL, AV_LOG_INFO, "[gpu-alloc] summary %s %s\n", event, line);
}

/* The stream decodes on the CPU from here on; counted once. */
static void alloc_to_cpu(HwDecoder *hw) {
  const int was = hw->ticket.target;
  ga_release_to_cpu(&hw->ticket);
  if (was != GA_TARGET_CPU)
    log_alloc_summary(hw, "cpu");
}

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
  av_log(NULL, AV_LOG_WARNING, "[hwdecode] %s; software decode\n", reason);
}

static int codec_bit_depth(const AVCodecContext *context) {
  const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(context->sw_pix_fmt != AV_PIX_FMT_NONE
                                                        ? context->sw_pix_fmt : context->pix_fmt);
  if (d && d->nb_components > 0) return d->comp[0].depth;
  return context->bits_per_raw_sample > 8 ? context->bits_per_raw_sample : 8;
}

/* Plugin-owned device of `adapter` (the "d3d11va-shared" backend). The codec
 * mask the allocator used is per size class; the exact size is checked here on
 * the chosen device (no device creation). */
static int acquire_pool_device(AVCodecContext *context, int adapter,
                               AVBufferRef **output) {
  int result = gpu_device_pool_acquire(adapter, output);
  if (result < 0)
    return result;
  if (context->width > 0 && context->height > 0 &&
      !gpu_device_pool_supports(*output, context->codec_id, context->profile,
                                codec_bit_depth(context), context->width,
                                context->height)) {
    av_buffer_unref(output);
    return AVERROR(ENOTSUP);
  }
  return 0;
}

/* 1 when the frame's surfaces belong to Qt's device. */
static int frame_on_qt_device(HwDecoder *hw, const AVFrame *frame) {
  if (!hw->external_d3d11_device || !frame->hw_frames_ctx)
    return 0;
  AVHWFramesContext *frames = (AVHWFramesContext *)frame->hw_frames_ctx->data;
  AVD3D11VADeviceContext *d3d = frames->device_ctx->hwctx;
  return d3d->device == (ID3D11Device *)hw->external_d3d11_device;
}

/* Bit per error kind, so each code is logged once per session. */
static void log_secondary_once(HwDecoder *hw, int error, const char *action) {
  unsigned bit = error == AVERROR(ENOSYS) ? 1u : error == AVERROR(ENOMEM) ? 2u :
                 error == AVERROR(ETIMEDOUT) ? 4u : error == AVERROR_EXTERNAL ? 8u : 16u;
  if (hw->secondary_logged & bit)
    return;
  hw->secondary_logged |= bit;
  char text[96];
  av_strerror(error, text, sizeof(text));
  av_log(NULL, AV_LOG_WARNING, "[hwdecode] secondary download: %s (%d); %s\n",
         text, error, action);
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

/* Builds the decoder pool exactly as FFmpeg's ff_decode_get_hw_frames_ctx
 * would (avcodec_get_hw_frames_parameters already counts extra_hw_frames and
 * frame threads; +3 restores the 4 base work surfaces FFmpeg guarantees), but
 * with D3D11_BIND_SHADER_RESOURCE when `srv` is set so the plugin can sample
 * each slice with Nv12Shader. The bind costs no memory (measured in
 * player-sample). */
#define POOL_REASON_PREFIX "shader-resource pool"

/* stage (out): 1 when avcodec_get_hw_frames_parameters failed, 2 when
 * av_hwframe_ctx_init (the driver creating the surfaces) failed. */
static int new_frames_ctx(AVCodecContext *context, enum AVPixelFormat format,
                          int srv, AVBufferRef **output, int *stage) {
  *stage = 1;
  int result = avcodec_get_hw_frames_parameters(
      context, context->hw_device_ctx, format, output);
  if (result < 0)
    return result;
  *stage = 2;
  AVHWFramesContext *frames = (AVHWFramesContext *)(*output)->data;
  if (frames->initial_pool_size)
    frames->initial_pool_size += 3;
  if (srv) {
    ((AVD3D11VAFramesContext *)frames->hwctx)->BindFlags |=
        D3D11_BIND_SHADER_RESOURCE;
    if (InterlockedCompareExchange(&debug_refuse_srv_pool, 0, 0)) {
      av_buffer_unref(output);
      return AVERROR(EINVAL);
    }
  }
  result = av_hwframe_ctx_init(*output);
  if (result < 0)
    av_buffer_unref(output);
  return result;
}

/* Sets or clears (reason NULL) a pool reason without touching a reason set by
 * anything else (e.g. an earlier backend failure). */
static void set_pool_reason(HwDecoder *hw, const char *reason) {
  ffp_mutex_lock(hw->mutex);
  if (reason)
    av_strlcpy(hw->reason, reason, sizeof(hw->reason));
  else if (!strncmp(hw->reason, POOL_REASON_PREFIX, strlen(POOL_REASON_PREFIX)))
    hw->reason[0] = '\0';
  ffp_mutex_unlock(hw->mutex);
}

/* VRAM settle (allocator in-flight share, see gpu_allocator.h ga_settle):
 * once the decoder's surfaces exist they are in the live DXGI reading the
 * next reserve uses, so the ticket must stop counting them.
 * - Qt sessions: the plugin builds the pool in get_format (make_frames_ctx);
 *   right after av_hwframe_ctx_init the pool's bytes are settled
 *   (keep = estimate - pool, 0 when the pool covers it).
 * - The remainder (and d3d11va-shared sessions, whose pool FFmpeg builds
 *   after get_format) settles at the first hardware frame
 *   (hw_decoder_resolve_frame), as player-sample does for D3D11.
 * Both run on the thread that owns the session; ga_settle is idempotent. */
static void settle_pool(HwDecoder *hw, const AVBufferRef *frames_ref) {
  const AVHWFramesContext *frames = (const AVHWFramesContext *)frames_ref->data;
  const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(frames->sw_format);
  const uint64_t bytes_per_sample = d && d->comp[0].depth > 8 ? 2 : 1;
  const uint64_t pool = (uint64_t)(frames->initial_pool_size > 0 ? frames->initial_pool_size : 0) *
                        (uint64_t)frames->width * (uint64_t)frames->height * 3 / 2 *
                        bytes_per_sample;
  const uint64_t est = hw->ticket.vram;
  ga_settle(&hw->ticket, pool < est ? est - pool : 0);
}

/* Qt-device sessions only, on every get_format (FFmpeg drops hw_frames_ctx
 * before each renegotiation, e.g. a main/sub stream resolution change).
 * - SRV bind refused by the driver: decoder-only pool (that stream presents
 *   with the video processor).
 * - frames parameters failed (or the decoder-only pool failed too):
 *   hw_frames_ctx stays NULL and FFmpeg builds its own pool as before.
 * A later renegotiation that gets the SRV pool clears the reason. */
static void make_frames_ctx(HwDecoder *hw, AVCodecContext *context,
                            enum AVPixelFormat format) {
  AVBufferRef *frames = NULL;
  int stage = 0;
  int has_srv = 1;
  int result = new_frames_ctx(context, format, 1, &frames, &stage);
  if (result < 0) {
    char error_text[96];
    char reason[HW_REASON_SIZE];
    av_strerror(result, error_text, sizeof(error_text));
    has_srv = 0;
    if (stage == 2) {
      snprintf(reason, sizeof(reason),
               POOL_REASON_PREFIX " refused: SRV bind refused (%s); "
               "decoder-only pool, video processor present", error_text);
      result = new_frames_ctx(context, format, 0, &frames, &stage);
    } else {
      snprintf(reason, sizeof(reason),
               POOL_REASON_PREFIX " not built: frames-parameters failed (%s); "
               "FFmpeg's own pool, video processor present", error_text);
    }
    av_log(NULL, AV_LOG_WARNING, "[hwdecode] %s %dx%d\n", reason,
           context->width, context->height);
    set_pool_reason(hw, reason);
  } else {
    set_pool_reason(hw, NULL);
  }
  ffp_mutex_lock(hw->mutex);
  hw->pool_has_srv = result >= 0 && has_srv;
  ffp_mutex_unlock(hw->mutex);
  if (result < 0)
    return;
  settle_pool(hw, frames);
  av_buffer_unref(&context->hw_frames_ctx);
  context->hw_frames_ctx = frames;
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
        if (hw->configured_backend == PLAYER_DECODE_D3D11VA_QT)
          make_frames_ctx(hw, context, *format);
        return *format;
      }
    }

    hw->format_rejected = 1;
    alloc_to_cpu(hw); /* decodes on the CPU from here on */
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

/* keep_reason: a failed configure keeps its fallback reason for QML/Python. */
static void release_resources(HwDecoder *hw, int keep_reason) {
  if (ga_release(&hw->ticket))
    log_alloc_summary(hw, "close");
  av_frame_free(&hw->transfer_frame);
  /* Textures of the old device go with the session (bounded: one output and
   * two staging textures of the download size per stream). */
  secondary_scaler_destroy(hw->secondary);
  hw->secondary = NULL;
  hw->secondary_failed = 0;
  hw->secondary_logged = 0;
  hw->passthrough_logged = 0;
  hw->device_error = 0;
  av_buffer_unref(&hw->device_ctx);
  hw->adapter = -1;
  hw->pixel_format = AV_PIX_FMT_NONE;
  hw->configured_backend = PLAYER_DECODE_SOFTWARE;
  hw->format_rejected = 0;
  hw->fallback_logged = 0;
  if (keep_reason)
    set_active_backend(hw, PLAYER_DECODE_SOFTWARE);
  else
    set_status(hw, PLAYER_DECODE_SOFTWARE, "");
  ffp_mutex_lock(hw->mutex);
  hw->pool_has_srv = 0;
  ffp_mutex_unlock(hw->mutex);
}

static void release_session(HwDecoder *hw) { release_resources(hw, 0); }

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
  hw->qt_adapter = -1;
  hw->ticket.target = GA_TARGET_REFUSED;
  hw->max_render_fps = 30;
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

/* A new device (window moved to another adapter) moves qt_adapter. */
void hw_decoder_set_d3d11_device(HwDecoder *hw, void *device) {
  if (!hw)
    return;
  hw->external_d3d11_device = device;
  hw->qt_adapter = device ? gpu_probe_attach(device) : -1;
}

int hw_decoder_qt_adapter(HwDecoder *hw) {
  return hw ? hw->qt_adapter : -1;
}

void hw_decoder_flush(HwDecoder *hw) {
  if (hw)
    secondary_scaler_reset(hw->secondary);
}

void hw_decoder_set_serial(HwDecoder *hw, int serial) {
  if (!hw || hw->serial == serial)
    return;
  hw->serial = serial;
  secondary_scaler_reset(hw->secondary); /* never emit across a serial change */
}

int hw_decoder_drain(HwDecoder *hw, AVFrame **resolved) {
  if (!hw || !resolved || !hw->secondary || !hw->transfer_frame)
    return 0;
  if (hw_decoder_backend(hw) != PLAYER_DECODE_D3D11VA_SHARED) {
    secondary_scaler_reset(hw->secondary); /* left over from a rejected session */
    return 0;
  }
  av_frame_unref(hw->transfer_frame);
  int result = secondary_scaler_drain(hw->secondary, hw->transfer_frame);
  if (result > 0)
    *resolved = hw->transfer_frame;
  return result;
}

void hw_decoder_debug_fail_qt_device(int fail) {
  InterlockedExchange(&debug_fail_qt_device, fail ? 1 : 0);
}

/* ---- Open-time GPU allocator --------------------------------------------- */

/* Adapters handed to the allocator so far (gpu_probe indexes are
 * append-only). Lock order: alloc_lock -> gpu_probe lock / allocator lock. */
static SRWLOCK alloc_lock = SRWLOCK_INIT;
static int alloc_known;
static int alloc_file_loaded;
/* Adapters excluded after a device loss or a removal (spec 5.7), guarded by
 * alloc_lock. Re-admitted when enumeration lists the adapter again and a
 * pooled acquire succeeds, tried at most once per readmit interval. */
static int alloc_lost[GA_MAX_ADAPTERS];
static int64_t alloc_next_try[GA_MAX_ADAPTERS];
/* Bumped on every loss or removal, excluded already or not: a re-admission
 * probe whose snapshot is stale keeps the adapter excluded. */
static unsigned alloc_loss_gen[GA_MAX_ADAPTERS];
static volatile LONG alloc_readmit_ms = GPU_READMIT_INTERVAL_MS;
#ifdef PLAYER_STATIC
static void (*debug_readmit_probe_hook)(int adapter);
#endif

static void alloc_lost_clear_locked(void) {
  memset(alloc_lost, 0, sizeof(alloc_lost));
  memset(alloc_next_try, 0, sizeof(alloc_next_try));
  memset(alloc_loss_gen, 0, sizeof(alloc_loss_gen));
}

/* Caller holds alloc_lock exclusively. Excludes `adapter` from placement;
 * 1 on the transition (the caller logs). */
static int alloc_exclude_locked(int adapter) {
  if (adapter < 0 || adapter >= GA_MAX_ADAPTERS)
    return 0;
  ++alloc_loss_gen[adapter]; /* even when excluded already: voids a probe in flight */
  if (alloc_lost[adapter])
    return 0;
  alloc_lost[adapter] = 1;
  alloc_next_try[adapter] =
      player_tick_ms() + InterlockedCompareExchange(&alloc_readmit_ms, 0, 0);
  ga_set_excluded(adapter, 1);
  return 1;
}

/* Video thread: the d3d11va-shared session's device is lost. Latched for the
 * session; the adapter takes no new stream until it is re-admitted. */
static void latch_device_error(HwDecoder *hw) {
  if (hw->device_error)
    return;
  hw->device_error = 1;
  AcquireSRWLockExclusive(&alloc_lock);
  const int excluded = alloc_exclude_locked(hw->adapter);
  ReleaseSRWLockExclusive(&alloc_lock);
  if (excluded)
    av_log(NULL, AV_LOG_WARNING, "[gpu-alloc] adapter=%d excluded (device lost)\n",
           hw->adapter);
}

/* Caller holds alloc_lock exclusively. Hands adapter i to the allocator:
 * capacity (calibration file, table, uncalibrated default), the integrated
 * flag, present; logs its line. 0 when the probe does not list it. */
static int alloc_add_locked(int i) {
  GpuAdapterInfo info;
  GaAdapter a;
  memset(&a, 0, sizeof(a));
  if (!gpu_probe_adapter_info(i, &info))
    return 0;
  GcSource source = gpu_capacity_lookup(info.vendor_id, info.device_id, info.subsys_id, &a);
  a.integrated = info.integrated;
  a.present = 1;
  a.excluded = alloc_lost[i];
  ga_set_adapter(i, &a);
  char render[32];
  if (a.render_cap > 0) snprintf(render, sizeof(render), "%.0f", a.render_cap);
  else snprintf(render, sizeof(render), "off");
  av_log(NULL, AV_LOG_INFO,
         "[gpu-alloc] adapter=%d name=%s hevc=%.0f h264=%.0f render=%s source=%s\n",
         i, info.name, a.decode_cap[GA_CODEC_HEVC], a.decode_cap[GA_CODEC_H264], render,
         gc_source_name(source));
  return 1;
}

/* Caller holds alloc_lock exclusively. Adds the adapters enumerated since the
 * last call and excludes the known ones the probe reports removed. Returns
 * the adapter count. */
static int alloc_sync_locked(void) {
  if (!alloc_file_loaded) {
    alloc_file_loaded = 1;
    const char *path = gpu_capacity_default_path();
    int warned = gpu_capacity_warn_count();
    if (gpu_capacity_load_file(path) == 0)
      av_log(NULL, AV_LOG_INFO, "[gpu-alloc] capacity file %s loaded\n", path);
    else if (gpu_capacity_warn_count() != warned)
      av_log(NULL, AV_LOG_WARNING, "[gpu-alloc] capacity file %s malformed, ignored\n", path);
  }
  int count = gpu_probe_enumerate();
  if (count > GA_MAX_ADAPTERS) count = GA_MAX_ADAPTERS;
  GpuAdapterInfo info;
  for (int i = 0; i < alloc_known && i < count; ++i)
    if (!alloc_lost[i] && !gpu_probe_adapter_info(i, &info) && alloc_exclude_locked(i))
      av_log(NULL, AV_LOG_WARNING, "[gpu-alloc] adapter=%d excluded (removed)\n", i);
  for (int i = alloc_known; i < count; ++i) {
    if (!alloc_add_locked(i)) {
      GaAdapter a;
      memset(&a, 0, sizeof(a));
      ga_set_adapter(i, &a); /* removed before we saw it: not present */
      alloc_exclude_locked(i); /* added once it is listed again */
    }
  }
  if (count > alloc_known) alloc_known = count;
  return count;
}

/* Re-admission (spec 5.7): an excluded adapter that enumeration lists again
 * becomes a candidate once a pooled device acquire on it succeeds (the pool
 * rebuilds a removed device). At most one attempt per adapter per readmit
 * interval, so a still-broken GPU costs one device creation per interval, not
 * one per open. The pool is never called under alloc_lock. */
static void alloc_readmit(void) {
  int candidates[GA_MAX_ADAPTERS];
  unsigned generation[GA_MAX_ADAPTERS];
  int n = 0;
  const int64_t now = player_tick_ms();
  AcquireSRWLockExclusive(&alloc_lock);
  for (int i = 0; i < alloc_known && i < GA_MAX_ADAPTERS; ++i) {
    GpuAdapterInfo info;
    if (alloc_lost[i] && now >= alloc_next_try[i] && gpu_probe_adapter_info(i, &info)) {
      alloc_next_try[i] = now + InterlockedCompareExchange(&alloc_readmit_ms, 0, 0);
      generation[n] = alloc_loss_gen[i];
      candidates[n++] = i;
    }
  }
  ReleaseSRWLockExclusive(&alloc_lock);
  for (int k = 0; k < n; ++k) {
    const int i = candidates[k];
    AVBufferRef *device = NULL;
    const int result = gpu_device_pool_acquire(i, &device);
    av_buffer_unref(&device);
#ifdef PLAYER_STATIC /* test hook: a loss latched while the probe runs */
    if (debug_readmit_probe_hook) debug_readmit_probe_hook(i);
#endif
    if (result < 0) {
      char text[96];
      av_strerror(result, text, sizeof(text));
      av_log(NULL, AV_LOG_INFO, "[gpu-alloc] adapter=%d still excluded: device acquire %s\n",
             i, text);
      continue;
    }
    AcquireSRWLockExclusive(&alloc_lock);
    int readmitted = 0;
    /* Lost again while the probe ran: stays excluded until the next try. */
    if (alloc_lost[i] && alloc_loss_gen[i] == generation[k]) {
      alloc_lost[i] = 0;
      readmitted = alloc_add_locked(i); /* fresh capacity, excluded = 0 */
      if (!readmitted) alloc_lost[i] = 1; /* vanished meanwhile */
    }
    ReleaseSRWLockExclusive(&alloc_lock);
    if (readmitted)
      av_log(NULL, AV_LOG_INFO, "[gpu-alloc] adapter=%d re-admitted\n", i);
  }
}

void hw_decoder_debug_readmit_interval(int ms) {
#ifdef PLAYER_STATIC
  const LONG interval = ms >= 0 ? ms : GPU_READMIT_INTERVAL_MS;
  InterlockedExchange(&alloc_readmit_ms, interval);
  AcquireSRWLockExclusive(&alloc_lock);
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i)
    if (alloc_lost[i]) alloc_next_try[i] = player_tick_ms() + interval;
  ReleaseSRWLockExclusive(&alloc_lock);
#else
  (void)ms;
#endif
}

void hw_decoder_debug_readmit_probe_hook(void (*hook)(int adapter)) {
#ifdef PLAYER_STATIC
  debug_readmit_probe_hook = hook;
#else
  (void)hook;
#endif
}

void hw_decoder_alloc_init(void) {
  AcquireSRWLockExclusive(&alloc_lock);
  alloc_sync_locked();
  ReleaseSRWLockExclusive(&alloc_lock);
  /* Codec masks of the usual camera codecs, once (one device per adapter),
   * so a burst of first opens hits the cache. Outside alloc_lock. */
  gpu_device_pool_warm();
}

void hw_decoder_alloc_shutdown(void) {
  AcquireSRWLockExclusive(&alloc_lock);
  ga_reset();
  alloc_known = 0; /* the next configure re-adds every adapter */
  alloc_lost_clear_locked();
  ReleaseSRWLockExclusive(&alloc_lock);
}

void hw_decoder_debug_alloc_reinit(void) {
#ifdef PLAYER_STATIC
  AcquireSRWLockExclusive(&alloc_lock);
  ga_reset();
  alloc_known = 0;
  alloc_lost_clear_locked();
  alloc_sync_locked();
  ReleaseSRWLockExclusive(&alloc_lock);
#endif
}

double hw_decoder_debug_ticket_cost(HwDecoder *hw) {
#ifdef PLAYER_STATIC
  return hw ? hw->ticket.cost : 0;
#else
  (void)hw;
  return 0;
#endif
}

void hw_decoder_set_stream_rate(HwDecoder *hw, double fps, int max_render_fps) {
  if (!hw) return;
  hw->fps = fps;
  hw->max_render_fps = max_render_fps > 0 ? max_render_fps : 30;
}

void hw_decoder_set_url(HwDecoder *hw, const char *url) {
  if (!hw) return;
  snprintf(hw->url, sizeof(hw->url), "%s", url ? url : "");
}

const char *hw_decoder_debug_alloc_reason(HwDecoder *hw) {
#ifdef PLAYER_STATIC
  return hw ? hw->ticket.reason : "";
#else
  (void)hw;
  return "";
#endif
}

static volatile LONG64 debug_pool_mask = -1; /* test hook; -1 = real query */

void hw_decoder_debug_pool_mask(long long mask) {
#ifdef PLAYER_STATIC
  InterlockedExchange64(&debug_pool_mask, mask < 0 ? -1 : (LONG64)(uint32_t)mask);
#else
  (void)mask;
#endif
}

static uint32_t pool_codec_mask(const AVCodecContext *context, int depth) {
  const LONG64 forced = InterlockedCompareExchange64(&debug_pool_mask, 0, 0);
  if (forced >= 0)
    return (uint32_t)forced;
  return gpu_device_pool_codec_mask(context->codec_id, context->profile, depth,
                                    context->width, context->height);
}

/* Adapters that decode this stream (gpu_device_pool_codec_mask, cached per
 * size class). The pool's answer is used as is: when it says Qt's adapter
 * cannot decode the stream, another adapter that can takes it (DXVA would
 * reject it at get_format and it would land on the CPU). Qt's adapter is
 * added only when the query gave nothing (failed: a Qt-device open is still
 * verified by DXVA at get_format) and on the one-adapter shortcut (no device
 * query). */
static uint32_t alloc_codec_mask(HwDecoder *hw, const AVCodecContext *context, int depth,
                                 int adapters) {
  const uint32_t qt_bit = hw->qt_adapter >= 0 && hw->qt_adapter < 32 ? 1u << hw->qt_adapter : 0u;
  if (qt_bit && adapters <= 1)
    return qt_bit;
  const uint32_t mask = pool_codec_mask(context, depth);
  return mask ? mask : qt_bit;
}

/* Memory snapshot for the allocator's VRAM / RAM rule. */
static void alloc_memory(GaRequest *rq) {
  for (int i = 0; i < GA_MAX_ADAPTERS; ++i) {
    double mib = 0;
    if (gpu_probe_available_mib(i, &mib)) {
      rq->mem[i].known = 1;
      rq->mem[i].usage = 0;
      rq->mem[i].budget = (uint64_t)(mib * 1048576.0);
    }
  }
  MEMORYSTATUSEX status;
  status.dwLength = sizeof(status);
  rq->avail_ram = GlobalMemoryStatusEx(&status) ? (uint64_t)status.ullAvailPhys : UINT64_MAX;
}

/* Places this session with the allocator. */
static int alloc_reserve(HwDecoder *hw, AVCodecContext *context) {
  AcquireSRWLockExclusive(&alloc_lock);
  const int adapters = alloc_sync_locked();
  ReleaseSRWLockExclusive(&alloc_lock);
  alloc_readmit();

  const int depth = codec_bit_depth(context);
  const int w = context->width > 0 && context->height > 0 ? context->width : 3840;
  const int h = context->width > 0 && context->height > 0 ? context->height : 2160;
  if (context->width <= 0 || context->height <= 0)
    av_log(NULL, AV_LOG_INFO, "[gpu-alloc] size unknown; costed as 3840x2160\n");
  double fps = hw->fps > 0 && hw->fps <= 240 ? hw->fps : 30.0;
  double render_fps = fps < hw->max_render_fps ? fps : hw->max_render_fps;

  GaRequest rq;
  memset(&rq, 0, sizeof(rq));
  rq.codec = ga_codec_class(context->codec_id);
  rq.cost = ga_stream_cost(context->width, context->height, hw->fps);
  rq.render_cost = ga_stream_cost(context->width, context->height, render_fps);
  rq.bit_depth = depth;
  rq.hardware_only = hw->mode == PLAYER_DECODE_MODE_HARDWARE_ONLY;
  rq.qt_adapter = hw->qt_adapter;
  /* Size-class mask; the exact size is checked on the pooled device
   * (acquire_pool_device). */
  rq.codec_mask = alloc_codec_mask(hw, context, depth, adapters);
  /* 29 surfaces of the source (4K pool), 1.5 bytes/pixel (NV12), twice for
   * P010; at least 64 MiB. */
  uint64_t vram = (uint64_t)(29.0 * w * h * 1.5 * (depth > 8 ? 2 : 1));
  if (vram < ((uint64_t)64 << 20)) vram = (uint64_t)64 << 20;
  rq.vram_estimate = vram;
  alloc_memory(&rq);

  int target = ga_reserve(&rq, &hw->ticket);
  char where[32];
  if (target >= 0 && target == hw->qt_adapter && hw->external_d3d11_device)
    snprintf(where, sizeof(where), "qt");
  else if (target >= 0)
    snprintf(where, sizeof(where), "adapter=%d", target);
  else
    snprintf(where, sizeof(where), target == GA_TARGET_CPU ? "cpu" : "refused");
  av_log(NULL, AV_LOG_INFO,
         "[gpu-alloc] open url=%s cost=%.1f render_cost=%.1f %dx%d fps=%.2f codec=%s "
         "depth=%d qt_adapter=%d mask=0x%x -> %s reason=%s\n",
         hw->url[0] ? hw->url : "(none)", hw->ticket.cost, rq.render_cost, context->width, context->height, fps,
         avcodec_get_name(context->codec_id), depth, hw->qt_adapter, rq.codec_mask, where,
         hw->ticket.reason);
  log_alloc_summary(hw, "open");
  return target;
}

int hw_decoder_configure(HwDecoder *hw, AVCodecContext *context,
                         const AVCodec *codec) {
  if (!hw || !context || !codec)
    return AVERROR(EINVAL);
  release_session(hw);
  if (hw->mode == PLAYER_DECODE_MODE_SOFTWARE_ONLY) {
    alloc_to_cpu(hw);
    return 0;
  }
  if (!codec_supports_d3d11va(codec, &hw->pixel_format)) {
    set_status(hw, PLAYER_DECODE_SOFTWARE,
               "decoder does not support D3D11VA; using software decode");
    release_session(hw);
    alloc_to_cpu(hw); /* the AUTO caller goes on in software */
    return AVERROR(ENOTSUP);
  }
  const int placed = alloc_reserve(hw, context);
  if (placed < 0) {
    set_status(hw, PLAYER_DECODE_SOFTWARE, hw->ticket.reason);
    hw->pixel_format = AV_PIX_FMT_NONE;
    return placed == GA_TARGET_REFUSED ? AVERROR(ENOSPC) : 0;
  }

  /* Device choice: the allocator's adapter.
   * - Qt's adapter (with a Qt device): Qt's device, zero copy. A Qt-device
   *   failure goes to software with the reason, never to another GPU.
   * - Any other adapter, or no Qt device (non-D3D11 RHI): the plugin-owned
   *   pooled device of that adapter (d3d11va-shared); Qt's device is never
   *   used for another adapter. */
  int result = AVERROR(ENODEV);
  const int use_qt = hw->external_d3d11_device && placed == hw->qt_adapter;
  if (use_qt) {
    hw->configured_backend = PLAYER_DECODE_D3D11VA_QT;
    result = InterlockedCompareExchange(&debug_fail_qt_device, 0, 0)
                 ? AVERROR_EXTERNAL
                 : create_qt_device(hw->external_d3d11_device, &hw->device_ctx);
    if (result >= 0)
      hw->adapter = hw->qt_adapter;
  } else {
    hw->configured_backend = PLAYER_DECODE_D3D11VA_SHARED;
    int adapter = placed;
    result = acquire_pool_device(context, adapter, &hw->device_ctx);
    if (result >= 0)
      hw->adapter = adapter;
  }
  if (result < 0) {
    set_failure(hw, hw->configured_backend, "setup", result);
    release_resources(hw, 1);
    if (hw->mode == PLAYER_DECODE_MODE_HARDWARE_ONLY)
      return result;
    alloc_to_cpu(hw); /* AUTO: software decode */
    return 0;
  }
  if (hw->adapter < 0) { /* device on an adapter the probe skipped */
    AVHWDeviceContext *base = (AVHWDeviceContext *)hw->device_ctx->data;
    hw->adapter = gpu_probe_attach(((AVD3D11VADeviceContext *)base->hwctx)->device);
  }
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

/* Adapter of the current GPU session: set once configure attached a device,
 * -1 when software (no device, or the runtime format was rejected). */
int hw_decoder_adapter(HwDecoder *hw) {
  if (!hw || !hw->device_ctx || hw->format_rejected) return -1;
  return hw->adapter;
}

/* Keeps a failed configure's reason (no session was built): the stream stays
 * on software and QML/Python still see why. */
void hw_decoder_close(HwDecoder *hw) {
  if (!hw)
    return;
  if (hw->device_error) {
    /* Lost GPU: the stream goes on in software; QML/Python see why. */
    char reason[HW_REASON_SIZE];
    snprintf(reason, sizeof(reason),
             "d3d11va-shared device lost on adapter %d; software decode", hw->adapter);
    release_resources(hw, 1);
    alloc_to_cpu(hw);
    set_status(hw, PLAYER_DECODE_SOFTWARE, reason);
    return;
  }
  release_resources(hw, hw->device_ctx == NULL);
}

int hw_decoder_mark_saturated(HwDecoder *hw, const char *url) {
  if (!hw || !hw->device_ctx || hw->format_rejected)
    return 0;
  const int adapter = hw->ticket.target;
  if (adapter < 0)
    return 0; /* no placement held: nothing to flag */
  if (ga_set_saturated(adapter, 1))
    return 0; /* already flagged (by this or another stream) */
  av_log(NULL, AV_LOG_WARNING, "[gpu-alloc] adapter=%d saturated (%s)\n", adapter,
         url ? url : "(none)");
  return 1;
}

double hw_decoder_costed_fps(HwDecoder *hw) {
  return hw && hw->fps > 0 && hw->fps <= 240 ? hw->fps : 30.0;
}

int hw_decoder_reprice(HwDecoder *hw, double fps, int width, int height, const char *url) {
  if (!hw || !hw->device_ctx || hw->format_rejected || !(fps > 0) || fps > 240)
    return 0;
  const double before_fps = hw_decoder_costed_fps(hw);
  const double before = hw->ticket.cost;
  const double render_fps = fps < hw->max_render_fps ? fps : hw->max_render_fps;
  if (!ga_reprice(&hw->ticket, ga_stream_cost(width, height, fps),
                  ga_stream_cost(width, height, render_fps)))
    return 0;
  av_log(NULL, AV_LOG_INFO,
         "[gpu-alloc] reprice url=%s fps %.2f -> %.2f (measured arrival) cost %.1f -> %.1f\n",
         url ? url : "(none)", before_fps, fps, before, hw->ticket.cost);
  log_alloc_summary(hw, "reprice");
  return 1;
}

int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame,
                             AVFrame **resolved, int *native_nv12,
                             int download_w, int download_h) {
  if (!hw || !frame || !resolved || !native_nv12)
    return AVERROR(EINVAL);
  *resolved = frame;
  *native_nv12 = 0;

  PlayerDecodeBackend backend = hw_decoder_backend(hw);
  if (backend == PLAYER_DECODE_SOFTWARE ||
      frame->format != hw->pixel_format) {
    /* Not through the scaler: the queued frame is older than this one. */
    secondary_scaler_reset(hw->secondary);
    /* A GPU surface this session cannot resolve (stale frame after a
     * fallback): never hand it on as if it were displayable. */
    if (frame->format == AV_PIX_FMT_D3D11) {
      if (!hw->passthrough_logged) {
        hw->passthrough_logged = 1;
        av_log(NULL, AV_LOG_ERROR,
               "[hwdecode] D3D11 frame outside a GPU session; dropping it\n");
      }
      return AVERROR(EINVAL);
    }
    return 0;
  }

  /* First hardware frame: every surface of this session exists. */
  if (hw->ticket.vram)
    ga_settle(&hw->ticket, 0);

  /* Zero copy only for Qt's own device: a texture of any other device must
   * never reach Qt (defence in depth; configure already guarantees it). */
  if (backend == PLAYER_DECODE_D3D11VA_QT && frame->hw_frames_ctx) {
    AVHWFramesContext *frames = (AVHWFramesContext *)frame->hw_frames_ctx->data;
    if (frames->sw_format == AV_PIX_FMT_NV12) {
      if (!frame_on_qt_device(hw, frame)) {
        if (!hw->passthrough_logged) {
          hw->passthrough_logged = 1;
          av_log(NULL, AV_LOG_ERROR,
                 "[hwdecode] d3d11va-qt frame is not on Qt's device; dropping it\n");
        }
        return AVERROR(EINVAL);
      }
      *native_nv12 = 1;
      return 0;
    }
  }

  /* A broken secondary session stays broken until it ends (see
   * hw_decoder_device_error): no more D3D calls on that device. */
  if (backend == PLAYER_DECODE_D3D11VA_SHARED && hw->device_error)
    return AVERROR_EXTERNAL;
  av_frame_unref(hw->transfer_frame);
  /* Secondary GPU (not Qt's device): Qt never sees this device's textures.
   * Smaller than the source -> scale on this GPU and download the cell-sized
   * NV12 image; the software path (output_scaler crop/scale) takes it from
   * there. Not smaller, or the video processor failed -> full download. */
  if (backend == PLAYER_DECODE_D3D11VA_SHARED && !hw->secondary_failed &&
      download_w > 0 && download_h > 0 &&
      (download_w < frame->width || download_h < frame->height)) {
    if (!hw->secondary)
      hw->secondary = secondary_scaler_create();
    int scaled =
#ifdef PLAYER_STATIC /* test hook: as a removed device would */
                 InterlockedCompareExchange(&debug_fail_shared_transfer, 0, 0)
                     ? AVERROR_EXTERNAL :
#endif
                 hw->secondary
                     ? secondary_scaler_download(hw->secondary, frame, download_w,
                                                 download_h, hw->transfer_frame)
                     : AVERROR(ENOMEM);
    if (scaled >= 0) {
      *resolved = hw->transfer_frame;
      return 0;
    }
    av_frame_unref(hw->transfer_frame);
    /* EAGAIN: first frame of the readback ring, nothing to show yet (one
     * frame of latency, see secondary_scaler.h). The frame is dropped. */
    if (scaled == AVERROR(EAGAIN))
      return AVERROR(EAGAIN);
    /* ETIMEDOUT: the previous frame's readback missed its 100 ms bound; this
     * frame is already queued in the ring, so drop the late one (a full
     * download now would show this frame twice). Not latched. */
    if (scaled == AVERROR(ETIMEDOUT)) {
      log_secondary_once(hw, scaled, "frame dropped");
      return AVERROR(EAGAIN);
    }
    if (scaled == AVERROR_EXTERNAL || scaled == AVERROR(ENOSYS)) {
      /* Video processor refused, or not NV12 (P010): full downloads for
       * the rest of the session. */
      hw->secondary_failed = 1;
      log_secondary_once(hw, scaled, "full-size downloads for this session");
    } else {
      /* ENOMEM, ...: this frame only (the ring did not advance), retried
       * next frame. */
      log_secondary_once(hw, scaled, "full-size download for this frame");
    }
  }
  /* This frame bypasses the scaler: whatever the ring still queues is older
   * than it and must never come out after it. */
  secondary_scaler_reset(hw->secondary);
  int result =
#ifdef PLAYER_STATIC /* test hook: Map on a removed device */
      backend == PLAYER_DECODE_D3D11VA_SHARED &&
              InterlockedCompareExchange(&debug_fail_shared_transfer, 0, 0)
          ? AVERROR_EXTERNAL :
#endif
          av_hwframe_transfer_data(hw->transfer_frame, frame, 0);
  if (result < 0) {
    av_frame_unref(hw->transfer_frame);
    if (backend == PLAYER_DECODE_D3D11VA_SHARED) {
      /* Even the plain download failed (TDR / removed device: the video
       * processor and Map both fail). Latched for the session; the video
       * thread drops frames and demotes the stream to software. The pool
       * rebuilds a removed device on the next acquire. */
      latch_device_error(hw);
      HRESULT removed = S_OK;
      AVHWFramesContext *frames =
          frame->hw_frames_ctx ? (AVHWFramesContext *)frame->hw_frames_ctx->data : NULL;
      if (frames && frames->device_ctx && frames->device_ctx->hwctx) {
        ID3D11Device *device = ((AVD3D11VADeviceContext *)frames->device_ctx->hwctx)->device;
        if (device)
          removed = ID3D11Device_GetDeviceRemovedReason(device);
      }
      char text[96];
      av_strerror(result, text, sizeof(text));
      av_log(NULL, AV_LOG_ERROR,
             "[hwdecode] d3d11va-shared download failed: %s (%d) adapter=%d "
             "removed_reason=0x%08lx; software fallback\n",
             text, result, hw->adapter, (unsigned long)removed);
    }
    return result;
  }
  av_frame_copy_props(hw->transfer_frame, frame);
  *resolved = hw->transfer_frame;
  return 0;
}

int hw_decoder_device_error(HwDecoder *hw) {
  return hw ? hw->device_error : 0;
}

int hw_decoder_check_device_lost(HwDecoder *hw) {
  if (!hw)
    return 0;
  if (hw->device_error)
    return 1;
  /* Only after a failed decode call, so the query costs nothing per frame. */
  if (hw_decoder_backend(hw) != PLAYER_DECODE_D3D11VA_SHARED || !hw->device_ctx)
    return 0;
  AVHWDeviceContext *base = (AVHWDeviceContext *)hw->device_ctx->data;
  ID3D11Device *device = base && base->hwctx
                             ? ((AVD3D11VADeviceContext *)base->hwctx)->device
                             : NULL;
  HRESULT removed = device ? ID3D11Device_GetDeviceRemovedReason(device) : S_OK;
#ifdef PLAYER_STATIC /* test hook: the device reports itself removed */
  if (InterlockedCompareExchange(&debug_fail_shared_decode, 0, 0))
    removed = DXGI_ERROR_DEVICE_REMOVED;
#endif
  if (removed == S_OK)
    return 0; /* an ordinary bitstream error: the decoder carries on */
  latch_device_error(hw);
  av_log(NULL, AV_LOG_ERROR,
         "[hwdecode] d3d11va-shared decode failed on a removed device adapter=%d "
         "removed_reason=0x%08lx; software fallback\n",
         hw->adapter, (unsigned long)removed);
  return 1;
}

void hw_decoder_debug_fail_shared_decode(int fail) {
  InterlockedExchange(&debug_fail_shared_decode, fail ? 1 : 0);
}

int hw_decoder_debug_decode_failing(HwDecoder *hw) {
#ifdef PLAYER_STATIC
  return hw && InterlockedCompareExchange(&debug_fail_shared_decode, 0, 0) &&
         hw_decoder_backend(hw) == PLAYER_DECODE_D3D11VA_SHARED;
#else
  (void)hw;
  return 0;
#endif
}

int hw_decoder_pool_has_srv(HwDecoder *hw) {
  if (!hw)
    return 0;
  ffp_mutex_lock(hw->mutex);
  int has_srv = hw->pool_has_srv;
  ffp_mutex_unlock(hw->mutex);
  return has_srv;
}

void hw_decoder_debug_fail_shared_transfer(int fail) {
  InterlockedExchange(&debug_fail_shared_transfer, fail ? 1 : 0);
}

void hw_decoder_debug_refuse_srv_pool(int refuse) {
  InterlockedExchange(&debug_refuse_srv_pool, refuse ? 1 : 0);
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

void player_set_max_render_fps(Player *player, int fps) {
  if (player)
    player->config.max_render_fps = fps > 0 ? (fps > 240 ? 240 : fps) : 30;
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
