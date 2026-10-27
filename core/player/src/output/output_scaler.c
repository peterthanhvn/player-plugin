#include "output_scaler.h"

#include "player.h"

#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>

#include <math.h>
#include <string.h>

static void reset_frames(PlayerOutputScaler *scaler) {
  for (int i = 0; i < 3; ++i)
    av_frame_unref(scaler->frames[i]);
}

int output_scaler_init(PlayerOutputScaler *scaler) {
  memset(scaler, 0, sizeof(*scaler));
  player_view_reset(&scaler->view);
  scaler->config_mutex = ffp_mutex_create();
  if (!scaler->config_mutex)
    return -1;
  for (int i = 0; i < 3; ++i) {
    scaler->frames[i] = av_frame_alloc();
    if (!scaler->frames[i]) {
      output_scaler_destroy(scaler);
      return -1;
    }
  }
  return 0;
}

void output_scaler_destroy(PlayerOutputScaler *scaler) {
  if (!scaler)
    return;
  sws_freeContext(scaler->sws);
  scaler->sws = NULL;
  for (int i = 0; i < 3; ++i)
    av_frame_free(&scaler->frames[i]);
  if (scaler->config_mutex)
    ffp_mutex_destroy(scaler->config_mutex);
  scaler->config_mutex = NULL;
}

void output_scaler_set_size(PlayerOutputScaler *scaler, int width, int height) {
  if (!scaler || !scaler->config_mutex)
    return;
  if (width < 0)
    width = 0;
  if (height < 0)
    height = 0;
  width &= ~1;
  height &= ~1;
  ffp_mutex_lock(scaler->config_mutex);
  scaler->requested_width = width;
  scaler->requested_height = height;
  ffp_mutex_unlock(scaler->config_mutex);
}

void output_scaler_set_view(PlayerOutputScaler *scaler,
                            const PlayerViewRect *view) {
  if (!scaler || !scaler->config_mutex)
    return;
  ffp_mutex_lock(scaler->config_mutex);
  if (view)
    scaler->view = *view;
  else
    player_view_reset(&scaler->view);
  ffp_mutex_unlock(scaler->config_mutex);
}

static int download_axis(int src, int req, double view_size) {
  if (src <= 0)
    return 0;
  if (req <= 0)
    return src;
  /* -1e-9: 960 / 0.25 must stay 3840, not round up past it. */
  int size = (int)ceil(req / view_size - 1e-9);
  const int floor8 = (src + 7) / 8;
  if (size < floor8)
    size = floor8;
  size = (size + 1) & ~1;
  if (size > src)
    size = src & ~1 ? src & ~1 : src;
  return size < 2 ? FFMIN(2, src) : size;
}

void output_download_size(int src_w, int src_h, int req_w, int req_h,
                          const PlayerViewRect *view, int *w, int *h) {
  double view_size = view && view->active && view->size > 0 && view->size < 1
                         ? view->size : 1.0;
  if (req_w <= 0 || req_h <= 0)
    req_w = req_h = 0; /* no UI size yet: source size */
  if (w)
    *w = download_axis(src_w, req_w, view_size);
  if (h)
    *h = download_axis(src_h, req_h, view_size);
}

void output_scaler_download_size(PlayerOutputScaler *scaler, int src_w,
                                 int src_h, int *w, int *h) {
  int req_w = 0, req_h = 0;
  PlayerViewRect view;
  player_view_reset(&view);
  if (scaler && scaler->config_mutex) {
    ffp_mutex_lock(scaler->config_mutex);
    req_w = scaler->requested_width;
    req_h = scaler->requested_height;
    view = scaler->view;
    ffp_mutex_unlock(scaler->config_mutex);
  }
  output_download_size(src_w, src_h, req_w, req_h, &view, w, h);
}

/* Same choice as frame_slot.c map_matrix: the frame's tag, else HD (>= 720
 * rows) BT.709 and SD BT.601. A secondary-GPU download is cell-sized, so an
 * untagged one carries its source's implied matrix (secondary_scaler). */
int output_scaler_sws_colorspace(const AVFrame *source) {
  switch (source->colorspace) {
  case AVCOL_SPC_BT709:
    return SWS_CS_ITU709;
  case AVCOL_SPC_BT470BG:
  case AVCOL_SPC_SMPTE170M:
  case AVCOL_SPC_FCC:
    return SWS_CS_ITU601;
  case AVCOL_SPC_BT2020_NCL:
  case AVCOL_SPC_BT2020_CL:
    return SWS_CS_BT2020;
  default:
    return source->height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601;
  }
}

typedef struct CropRect {
  int x, y, width, height;
} CropRect;

/* Point each plane at the top-left pixel of the crop. The crop is even-aligned
 * (player_view_source_rect), so subsampled chroma planes shift by whole
 * samples. */
static int crop_planes(const AVFrame *source, const CropRect *crop,
                       const uint8_t *data[4]) {
  const AVPixFmtDescriptor *desc =
      av_pix_fmt_desc_get((enum AVPixelFormat)source->format);
  if (!desc)
    return -1;
  int step[4] = {0, 0, 0, 0};
  av_image_fill_max_pixsteps(step, NULL, desc);
  for (int plane = 0; plane < 4; ++plane) {
    data[plane] = source->data[plane];
    if (!source->data[plane] || step[plane] <= 0)
      continue;
    const int chroma = plane == 1 || plane == 2;
    const int x = chroma ? crop->x >> desc->log2_chroma_w : crop->x;
    const int y = chroma ? crop->y >> desc->log2_chroma_h : crop->y;
    data[plane] += (ptrdiff_t)y * source->linesize[plane] +
                   (ptrdiff_t)x * step[plane];
  }
  return 0;
}

AVFrame *output_scaler_process(PlayerOutputScaler *scaler, AVFrame *source) {
  if (!scaler || !source || source->width <= 0 || source->height <= 0)
    return NULL;
  if (source->format == AV_PIX_FMT_D3D11)
    return source;

  int requested_width, requested_height;
  PlayerViewRect view;
  ffp_mutex_lock(scaler->config_mutex);
  requested_width = scaler->requested_width;
  requested_height = scaler->requested_height;
  view = scaler->view;
  ffp_mutex_unlock(scaler->config_mutex);

  /* Whole frame unless a Zoom Detail view is active. Pixels are derived per
   * frame, so one view follows the camera across main/sub resolutions. */
  CropRect crop;
  player_view_source_rect(&view, source->width, source->height, &crop.x,
                          &crop.y, &crop.width, &crop.height);

  /* No UI size yet: still normalize software output to BGRA, at source size,
   * so the Qt plugin never needs a second YUV conversion path. */
  int output_width = requested_width > 0
                         ? FFMIN(requested_width, crop.width)
                         : crop.width;
  int output_height = requested_height > 0
                          ? FFMIN(requested_height, crop.height)
                          : crop.height;
  output_width = FFMAX(2, output_width & ~1);
  output_height = FFMAX(2, output_height & ~1);

  const int strong_downscale = crop.width >= output_width * 2 ||
                               crop.height >= output_height * 2;
  const int flags = (strong_downscale ? SWS_AREA : SWS_BILINEAR) |
                    SWS_ACCURATE_RND;
  const int changed = scaler->source_width != source->width ||
                      scaler->source_height != source->height ||
                      scaler->source_format != source->format ||
                      scaler->crop_width != crop.width ||
                      scaler->crop_height != crop.height ||
                      scaler->output_width != output_width ||
                      scaler->output_height != output_height ||
                      scaler->scale_flags != flags;
  if (changed) {
    scaler->sws = sws_getCachedContext(
        scaler->sws, crop.width, crop.height,
        (enum AVPixelFormat)source->format, output_width, output_height,
        AV_PIX_FMT_BGRA, flags, NULL, NULL, NULL);
    if (!scaler->sws)
      return NULL;
    reset_frames(scaler);
    scaler->source_width = source->width;
    scaler->source_height = source->height;
    scaler->source_format = source->format;
    scaler->crop_width = crop.width;
    scaler->crop_height = crop.height;
    scaler->output_width = output_width;
    scaler->output_height = output_height;
    scaler->scale_flags = flags;
  }

  /* A ring slot whose buffer is still referenced elsewhere (frame slot or
   * renderer) gets a fresh buffer; the referenced one is never rewritten, so
   * the caller may publish any number of outputs before the consumer takes
   * one. sws_scale writes every pixel, so nothing needs copying. */
  AVFrame *output = scaler->frames[scaler->next_frame++ % 3];
  if (output->format != AV_PIX_FMT_BGRA || output->width != output_width ||
      output->height != output_height || !av_frame_is_writable(output)) {
    av_frame_unref(output);
    output->format = AV_PIX_FMT_BGRA;
    output->width = output_width;
    output->height = output_height;
    if (av_frame_get_buffer(output, 32) < 0)
      return NULL;
  }

  const int color_space = output_scaler_sws_colorspace(source);
  const int *coefficients = sws_getCoefficients(color_space);
  const int source_full_range = source->color_range == AVCOL_RANGE_JPEG;
  if (sws_setColorspaceDetails(scaler->sws, coefficients, source_full_range,
                               coefficients, 1, 0, 1 << 16, 1 << 16) < 0)
    return NULL;

  const uint8_t *planes[4];
  if (crop_planes(source, &crop, planes) < 0)
    return NULL;
  if (sws_scale(scaler->sws, planes, source->linesize, 0, crop.height,
                output->data, output->linesize) != output_height)
    return NULL;

  output->pts = source->pts;
  output->color_range = AVCOL_RANGE_JPEG;
  output->colorspace = source->colorspace;
  return output;
}
