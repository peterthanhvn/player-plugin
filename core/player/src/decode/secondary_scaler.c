#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <stdlib.h>
#include <string.h>

#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/log.h>

#include "secondary_scaler.h"

#define SS_VIEWS 64 /* input views cached for the current decoder pool (one per slice) */
#define SS_RING 2   /* staging textures per stream: copy into one, read the other */
#define SS_MAP_TIMEOUT_MS 100
#define SS_MAP_SPIN_MS 4

#define SS_RELEASE(p, type) do { if (p) { type##_Release(p); (p) = NULL; } } while (0)

typedef struct InputView {
  ID3D11Texture2D *texture; /* AddRef'd: a recycled address is never confused */
  int slice;
  ID3D11VideoProcessorInputView *view;
} InputView;

struct SecondaryScaler {
  ID3D11Device *device; /* AddRef'd; everything below belongs to it */
  ID3D11VideoDevice *vdev;
  ID3D11VideoContext *vctx;
  ID3D11VideoContext1 *vctx1;
  ID3D11VideoProcessorEnumerator *en;
  ID3D11VideoProcessor *vp;
  ID3D11Texture2D *output;  /* NV12, DEFAULT, render target, w x h */
  ID3D11VideoProcessorOutputView *output_view;
  ID3D11Texture2D *staging[SS_RING]; /* NV12, STAGING, CPU read, w x h */
  AVFrame *props[SS_RING];           /* properties of the frame copied into staging[i] */
  int pending;                       /* staging index holding an unread frame, -1 none */
  int next;                          /* staging index the next copy goes to */
  InputView views[SS_VIEWS];
  int nviews;
  int in_w, in_h, out_w, out_h;
  enum AVColorRange range;
  enum AVColorSpace space;
  int logged;
};

SecondaryScaler *secondary_scaler_create(void) {
  SecondaryScaler *s = calloc(1, sizeof(SecondaryScaler));
  if (!s)
    return NULL;
  s->pending = -1;
  for (int i = 0; i < SS_RING; ++i)
    if (!(s->props[i] = av_frame_alloc())) {
      secondary_scaler_destroy(s);
      return NULL;
    }
  return s;
}

static void drop_views(SecondaryScaler *s) {
  for (int i = 0; i < s->nviews; ++i) {
    SS_RELEASE(s->views[i].view, ID3D11VideoProcessorInputView);
    SS_RELEASE(s->views[i].texture, ID3D11Texture2D);
  }
  s->nviews = 0;
}

/* Everything that depends on the sizes (views are made against the enumerator). */
static void drop_processor(SecondaryScaler *s) {
  drop_views(s);
  SS_RELEASE(s->output_view, ID3D11VideoProcessorOutputView);
  SS_RELEASE(s->output, ID3D11Texture2D);
  for (int i = 0; i < SS_RING; ++i)
    SS_RELEASE(s->staging[i], ID3D11Texture2D);
  s->pending = -1; /* the ring restarts: its first frame yields no output */
  s->next = 0;
  SS_RELEASE(s->vp, ID3D11VideoProcessor);
  SS_RELEASE(s->en, ID3D11VideoProcessorEnumerator);
  s->in_w = s->in_h = s->out_w = s->out_h = 0;
}

static void drop_device(SecondaryScaler *s) {
  drop_processor(s);
  SS_RELEASE(s->vctx1, ID3D11VideoContext1);
  SS_RELEASE(s->vctx, ID3D11VideoContext);
  SS_RELEASE(s->vdev, ID3D11VideoDevice);
  SS_RELEASE(s->device, ID3D11Device);
}

static volatile LONG debug_fail_alloc; /* test hook: next N downloads fail with ENOMEM */

void secondary_scaler_debug_fail_alloc(int count) {
  InterlockedExchange(&debug_fail_alloc, count > 0 ? count : 0);
}

void secondary_scaler_reset(SecondaryScaler *s) {
  if (!s)
    return;
  s->pending = -1;
  for (int i = 0; i < SS_RING; ++i)
    av_frame_unref(s->props[i]);
}

void secondary_scaler_destroy(SecondaryScaler *s) {
  if (!s)
    return;
  drop_device(s);
  for (int i = 0; i < SS_RING; ++i)
    av_frame_free(&s->props[i]);
  free(s);
}

static int log_failure(SecondaryScaler *s, const char *what, HRESULT hr) {
  if (!s->logged) {
    s->logged = 1;
    av_log(NULL, AV_LOG_WARNING,
           "[hwdecode] secondary scaler: %s failed hr=0x%08lx; downloading full frames\n",
           what, (unsigned long)hr);
  }
  return AVERROR_EXTERNAL;
}

static int bind_device(SecondaryScaler *s, AVD3D11VADeviceContext *hwctx) {
  if (s->device == hwctx->device)
    return 0;
  drop_device(s); /* pooled device replaced (TDR) or first use */
  s->logged = 0;
  if (FAILED(ID3D11Device_QueryInterface(hwctx->device, &IID_ID3D11VideoDevice,
                                         (void **)&s->vdev)) ||
      FAILED(ID3D11DeviceContext_QueryInterface(hwctx->device_context, &IID_ID3D11VideoContext,
                                                (void **)&s->vctx))) {
    drop_device(s);
    return AVERROR(ENOSYS);
  }
  if (FAILED(ID3D11VideoContext_QueryInterface(s->vctx, &IID_ID3D11VideoContext1,
                                               (void **)&s->vctx1)))
    s->vctx1 = NULL;
  s->device = hwctx->device;
  ID3D11Device_AddRef(s->device);
  return 0;
}

static HRESULT make_texture(ID3D11Device *device, int w, int h, int staging,
                            ID3D11Texture2D **out) {
  D3D11_TEXTURE2D_DESC td;
  memset(&td, 0, sizeof(td));
  td.Width = (UINT)w;
  td.Height = (UINT)h;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_NV12;
  td.SampleDesc.Count = 1;
  td.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
  td.BindFlags = staging ? 0 : D3D11_BIND_RENDER_TARGET;
  td.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
  return ID3D11Device_CreateTexture2D(device, &td, NULL, out);
}

/* Context lock held. */
static int ensure_processor(SecondaryScaler *s, int in_w, int in_h, int w, int h) {
  if (s->vp && s->in_w == in_w && s->in_h == in_h && s->out_w == w && s->out_h == h)
    return 0;
  drop_processor(s);
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd;
  memset(&cd, 0, sizeof(cd));
  cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  cd.InputWidth = (UINT)in_w;
  cd.InputHeight = (UINT)in_h;
  cd.OutputWidth = (UINT)w;
  cd.OutputHeight = (UINT)h;
  cd.InputFrameRate.Numerator = cd.OutputFrameRate.Numerator = 30;
  cd.InputFrameRate.Denominator = cd.OutputFrameRate.Denominator = 1;
  cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorEnumerator(s->vdev, &cd, &s->en);
  if (FAILED(hr))
    return log_failure(s, "CreateVideoProcessorEnumerator", hr);
  UINT flags = 0;
  hr = ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(s->en, DXGI_FORMAT_NV12, &flags);
  if (FAILED(hr) || !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
      !(flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
    drop_processor(s);
    return log_failure(s, "NV12 -> NV12 video processor support", FAILED(hr) ? hr : E_NOTIMPL);
  }
  hr = ID3D11VideoDevice_CreateVideoProcessor(s->vdev, s->en, 0, &s->vp);
  if (SUCCEEDED(hr)) hr = make_texture(s->device, w, h, 0, &s->output);
  for (int i = 0; SUCCEEDED(hr) && i < SS_RING; ++i)
    hr = make_texture(s->device, w, h, 1, &s->staging[i]);
  if (SUCCEEDED(hr)) {
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od;
    memset(&od, 0, sizeof(od));
    od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    hr = ID3D11VideoDevice_CreateVideoProcessorOutputView(s->vdev, (ID3D11Resource *)s->output,
                                                          s->en, &od, &s->output_view);
  }
  if (FAILED(hr)) {
    drop_processor(s);
    return log_failure(s, "video processor / textures", hr);
  }
  /* Plain scaling: no driver enhancements, progressive. */
  ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(s->vctx, s->vp, 0, FALSE);
  ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(s->vctx, s->vp, 0,
                                                        D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  s->in_w = in_w; s->in_h = in_h; s->out_w = w; s->out_h = h;
  s->range = AVCOL_RANGE_NB; /* colour space set on the first blt */
  s->space = AVCOL_SPC_NB;
  return 0;
}

/* Input and output carry the same YCbCr space, so the processor only scales
 * (no matrix, no range change). Context lock held. */
static void set_color(SecondaryScaler *s, const AVFrame *f) {
  if (s->range == f->color_range && s->space == f->colorspace)
    return;
  s->range = f->color_range;
  s->space = f->colorspace;
  const int full = f->color_range == AVCOL_RANGE_JPEG;
  const int is2020 = f->colorspace == AVCOL_SPC_BT2020_NCL || f->colorspace == AVCOL_SPC_BT2020_CL;
  const int is601 = f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M ||
                    (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height < 720);
  if (s->vctx1) {
    DXGI_COLOR_SPACE_TYPE cs =
        is2020 ? (full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020
                       : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020)
        : is601 ? (full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601
                        : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601)
                : (full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709
                        : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    ID3D11VideoContext1_VideoProcessorSetStreamColorSpace1(s->vctx1, s->vp, 0, cs);
    ID3D11VideoContext1_VideoProcessorSetOutputColorSpace1(s->vctx1, s->vp, cs);
  } else {
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs;
    memset(&cs, 0, sizeof(cs));
    cs.YCbCr_Matrix = is601 ? 0 : 1;
    cs.Nominal_Range = full ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                            : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(s->vctx, s->vp, 0, &cs);
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(s->vctx, s->vp, &cs);
  }
}

/* Cached per slice of the decoder pool, which FFmpeg allocates as ONE
 * Texture2DArray. A different texture means the pool was replaced
 * (renegotiation): the cache is flushed at once so its references never keep
 * the old pool's surfaces alive. Context lock held. */
static ID3D11VideoProcessorInputView *input_view(SecondaryScaler *s, ID3D11Texture2D *texture,
                                                 int slice, HRESULT *hr) {
  if (s->nviews && s->views[0].texture != texture)
    drop_views(s);
  for (int i = 0; i < s->nviews; ++i)
    if (s->views[i].slice == slice)
      return s->views[i].view;
  if (s->nviews == SS_VIEWS)
    drop_views(s);
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC vd;
  memset(&vd, 0, sizeof(vd));
  vd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  vd.Texture2D.ArraySlice = (UINT)slice;
  ID3D11VideoProcessorInputView *view = NULL;
  *hr = ID3D11VideoDevice_CreateVideoProcessorInputView(s->vdev, (ID3D11Resource *)texture, s->en,
                                                        &vd, &view);
  if (FAILED(*hr))
    return NULL;
  InputView *e = &s->views[s->nviews++];
  e->texture = texture;
  ID3D11Texture2D_AddRef(texture);
  e->slice = slice;
  e->view = view;
  return view;
}

/* Context lock held: blt into the output texture, copy it into the next
 * staging texture and flush, so the GPU starts while this thread is outside
 * the lock. Nothing here waits for the GPU. */
static int blt_and_copy(SecondaryScaler *s, const AVFrame *frame, int w, int h) {
  ID3D11Texture2D *texture = (ID3D11Texture2D *)frame->data[0];
  const int slice = (int)(intptr_t)frame->data[1];
  HRESULT hr = S_OK;
  int result = ensure_processor(s, frame->width, frame->height, w, h);
  if (result < 0)
    return result;
  ID3D11VideoProcessorInputView *view = input_view(s, texture, slice, &hr);
  if (!view)
    return log_failure(s, "CreateVideoProcessorInputView", hr);
  set_color(s, frame);
  RECT src = {0, 0, frame->width, frame->height};
  RECT dst = {0, 0, w, h};
  ID3D11VideoContext_VideoProcessorSetStreamSourceRect(s->vctx, s->vp, 0, TRUE, &src);
  ID3D11VideoContext_VideoProcessorSetStreamDestRect(s->vctx, s->vp, 0, TRUE, &dst);
  ID3D11VideoContext_VideoProcessorSetOutputTargetRect(s->vctx, s->vp, TRUE, &dst);
  D3D11_VIDEO_PROCESSOR_STREAM stream;
  memset(&stream, 0, sizeof(stream));
  stream.Enable = TRUE;
  stream.pInputSurface = view;
  hr = ID3D11VideoContext_VideoProcessorBlt(s->vctx, s->vp, s->output_view, 0, 1, &stream);
  if (FAILED(hr))
    return log_failure(s, "VideoProcessorBlt", hr);
  ID3D11DeviceContext *context = NULL;
  ID3D11Device_GetImmediateContext(s->device, &context);
  ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)s->staging[s->next],
                                   (ID3D11Resource *)s->output);
  ID3D11DeviceContext_Flush(context);
  ID3D11DeviceContext_Release(context);
  return 0;
}

/* Outside the context lock. Map with DO_NOT_WAIT returns at once
 * (DXGI_ERROR_WAS_STILL_DRAWING while the copy is in flight); D3D's
 * multithread protection is held only for the duration of each call, so
 * other streams on this device keep submitting while this one polls. */
static int read_staging(SecondaryScaler *s, int index, AVFrame *out) {
  ID3D11DeviceContext *context = NULL;
  ID3D11Resource *staging = (ID3D11Resource *)s->staging[index];
  D3D11_MAPPED_SUBRESOURCE map;
  HRESULT hr;
  LARGE_INTEGER freq, start, now;
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&start);
  ID3D11Device_GetImmediateContext(s->device, &context);
  for (;;) {
    hr = ID3D11DeviceContext_Map(context, staging, 0, D3D11_MAP_READ,
                                 D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
    if (hr != DXGI_ERROR_WAS_STILL_DRAWING)
      break;
    QueryPerformanceCounter(&now);
    const double waited_ms = (now.QuadPart - start.QuadPart) * 1000.0 / (double)freq.QuadPart;
    if (waited_ms > SS_MAP_TIMEOUT_MS) {
      ID3D11DeviceContext_Release(context);
      return AVERROR(ETIMEDOUT); /* this frame only: no latch */
    }
    /* Yield for the first SS_MAP_SPIN_MS (a copy normally lands within a
     * millisecond or two; Sleep(1) can take a whole 15.6 ms timer tick), then
     * sleep. */
    if (waited_ms < SS_MAP_SPIN_MS)
      SwitchToThread();
    else
      Sleep(1);
  }
  if (SUCCEEDED(hr)) {
    const uint8_t *y = map.pData;
    const uint8_t *uv = y + (size_t)map.RowPitch * out->height; /* NV12: UV after Height rows */
    for (int row = 0; row < out->height; ++row)
      memcpy(out->data[0] + (size_t)row * out->linesize[0], y + (size_t)row * map.RowPitch,
             (size_t)out->width);
    for (int row = 0; row < out->height / 2; ++row)
      memcpy(out->data[1] + (size_t)row * out->linesize[1], uv + (size_t)row * map.RowPitch,
             (size_t)out->width);
    ID3D11DeviceContext_Unmap(context, staging, 0);
  }
  ID3D11DeviceContext_Release(context);
  return FAILED(hr) ? log_failure(s, "Map", hr) : 0;
}

int secondary_scaler_download(SecondaryScaler *s, const AVFrame *frame, int w, int h,
                              AVFrame *out) {
  if (!s || !frame || !out || frame->format != AV_PIX_FMT_D3D11 || !frame->hw_frames_ctx ||
      w < 2 || h < 2 || (w & 1) || (h & 1))
    return AVERROR(EINVAL);
  AVHWFramesContext *frames = (AVHWFramesContext *)frame->hw_frames_ctx->data;
  if (frames->sw_format != AV_PIX_FMT_NV12)
    return AVERROR(ENOSYS); /* P010 etc.: the caller downloads the full frame */
  AVD3D11VADeviceContext *hwctx = frames->device_ctx->hwctx;
  int result = bind_device(s, hwctx);
  if (result < 0)
    return result;

  /* Everything that can fail with ENOMEM happens before the ring advances,
   * so such a failure leaves the ring untouched and the caller may download
   * this frame in full without it reappearing on the next call. */
  out->format = AV_PIX_FMT_NV12;
  out->width = w;
  out->height = h;
  result = av_frame_get_buffer(out, 32);
#ifdef PLAYER_STATIC /* test builds only: no cost in the shipped library */
  if (result >= 0 && InterlockedCompareExchange(&debug_fail_alloc, 0, 0) > 0 &&
      InterlockedDecrement(&debug_fail_alloc) >= 0)
    result = AVERROR(ENOMEM);
#endif
  AVFrame *props = s->props[s->next];
  av_frame_unref(props);
  props->width = frame->width;
  props->height = frame->height;
  if (result >= 0)
    result = av_frame_copy_props(props, frame);
  if (result < 0) {
    av_frame_unref(out);
    return result;
  }
  /* The cell-sized image is far below 720 rows: keep the source's implied
   * matrix for an untagged source (HD -> BT.709, SD -> BT.601). */
  if (props->colorspace == AVCOL_SPC_UNSPECIFIED || props->colorspace == AVCOL_SPC_RESERVED)
    props->colorspace = frame->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;

  hwctx->lock(hwctx->lock_ctx);
  result = blt_and_copy(s, frame, w, h); /* may rebuild the ring (size change) */
  hwctx->unlock(hwctx->lock_ctx);
  if (result < 0) {
    av_frame_unref(out);
    return result;
  }
  const int cur = s->next, prev = s->pending;
  if (props != s->props[cur]) { /* ring rebuilt (next reset to 0): move the props along */
    s->props[1 - cur] = s->props[cur];
    s->props[cur] = props;
  }
  s->pending = cur;
  s->next = (cur + 1) % SS_RING;
  if (prev < 0) {
    av_frame_unref(out);
    return AVERROR(EAGAIN); /* first frame of the ring: output starts with the next call */
  }
  /* From here the current frame is queued: a failure loses only the
   * previous frame (ETIMEDOUT: drop it; EXTERNAL: the caller latches). */
  result = read_staging(s, prev, out);
  if (result >= 0 && av_frame_copy_props(out, s->props[prev]) < 0)
    result = AVERROR(ETIMEDOUT); /* side data alloc: treat as a dropped frame */
  if (result < 0)
    av_frame_unref(out);
  return result;
}

int secondary_scaler_drain(SecondaryScaler *s, AVFrame *out) {
  if (!s || !out)
    return AVERROR(EINVAL);
  const int prev = s->pending;
  if (prev < 0 || !s->staging[prev])
    return 0;
  out->format = AV_PIX_FMT_NV12;
  out->width = s->out_w;
  out->height = s->out_h;
  int result = av_frame_get_buffer(out, 32);
  if (result >= 0)
    result = read_staging(s, prev, out);
  if (result >= 0)
    result = av_frame_copy_props(out, s->props[prev]);
  secondary_scaler_reset(s); /* emitted (or lost) exactly once */
  if (result < 0) {
    av_frame_unref(out);
    return result;
  }
  return 1;
}
