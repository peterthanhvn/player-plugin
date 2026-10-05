#include "output_scaler.h"

#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>

#include <string.h>

static void reset_frames(PlayerOutputScaler *scaler) {
  for (int i = 0; i < 3; ++i)
    av_frame_unref(scaler->frames[i]);
}

int output_scaler_init(PlayerOutputScaler *scaler) {
  memset(scaler, 0, sizeof(*scaler));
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

AVFrame *output_scaler_process(PlayerOutputScaler *scaler, AVFrame *source) {
  if (!scaler || !source || source->width <= 0 || source->height <= 0)
    return NULL;
  if (source->format == AV_PIX_FMT_D3D11)
    return source;

  int requested_width, requested_height;
  ffp_mutex_lock(scaler->config_mutex);
  requested_width = scaler->requested_width;
  requested_height = scaler->requested_height;
  ffp_mutex_unlock(scaler->config_mutex);

  /* No UI size yet: still normalize software output to BGRA, at source size,
   * so the Qt plugin never needs a second YUV conversion path. */
  int output_width = requested_width > 0
                         ? FFMIN(requested_width, source->width)
                         : source->width;
  int output_height = requested_height > 0
                          ? FFMIN(requested_height, source->height)
                          : source->height;
  output_width = FFMAX(2, output_width & ~1);
  output_height = FFMAX(2, output_height & ~1);

  const int strong_downscale = source->width >= output_width * 2 ||
                               source->height >= output_height * 2;
  const int flags = (strong_downscale ? SWS_AREA : SWS_BILINEAR) |
                    SWS_ACCURATE_RND;
  const int changed = scaler->source_width != source->width ||
                      scaler->source_height != source->height ||
                      scaler->source_format != source->format ||
                      scaler->output_width != output_width ||
                      scaler->output_height != output_height ||
                      scaler->scale_flags != flags;
  if (changed) {
    scaler->sws = sws_getCachedContext(
        scaler->sws, source->width, source->height,
        (enum AVPixelFormat)source->format, output_width, output_height,
        AV_PIX_FMT_BGRA, flags, NULL, NULL, NULL);
    if (!scaler->sws)
      return NULL;
    reset_frames(scaler);
    scaler->source_width = source->width;
    scaler->source_height = source->height;
    scaler->source_format = source->format;
    scaler->output_width = output_width;
    scaler->output_height = output_height;
    scaler->scale_flags = flags;
  }

  AVFrame *output = scaler->frames[scaler->next_frame++ % 3];
  if (output->format != AV_PIX_FMT_BGRA || output->width != output_width ||
      output->height != output_height) {
    av_frame_unref(output);
    output->format = AV_PIX_FMT_BGRA;
    output->width = output_width;
    output->height = output_height;
    if (av_frame_get_buffer(output, 32) < 0)
      return NULL;
  } else if (av_frame_make_writable(output) < 0) {
    return NULL;
  }

  const int color_space = source->height >= 720 ? SWS_CS_ITU709
                                                 : SWS_CS_ITU601;
  const int *coefficients = sws_getCoefficients(color_space);
  const int source_full_range = source->color_range == AVCOL_RANGE_JPEG;
  if (sws_setColorspaceDetails(scaler->sws, coefficients, source_full_range,
                               coefficients, 1, 0, 1 << 16, 1 << 16) < 0)
    return NULL;

  if (sws_scale(scaler->sws, (const uint8_t *const *)source->data,
                source->linesize, 0, source->height, output->data,
                output->linesize) !=
      output_height)
    return NULL;

  output->pts = source->pts;
  output->color_range = AVCOL_RANGE_JPEG;
  output->colorspace = source->colorspace;
  return output;
}
