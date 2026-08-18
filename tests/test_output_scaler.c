#include "output_scaler.h"
#include "test_util.h"

#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>

#include <string.h>

int main(void) {
  PlayerOutputScaler scaler;
  CHECK(output_scaler_init(&scaler) == 0);

  AVFrame *source = av_frame_alloc();
  CHECK(source != NULL);
  source->format = AV_PIX_FMT_YUV420P;
  source->width = 3840;
  source->height = 2160;
  source->color_range = AVCOL_RANGE_MPEG;
  CHECK(av_frame_get_buffer(source, 32) == 0);
  CHECK(av_frame_make_writable(source) == 0);
  for (int y = 0; y < source->height; ++y)
    memset(source->data[0] + y * source->linesize[0], 96, source->width);
  for (int y = 0; y < source->height / 2; ++y) {
    memset(source->data[1] + y * source->linesize[1], 128, source->width / 2);
    memset(source->data[2] + y * source->linesize[2], 128, source->width / 2);
  }

  output_scaler_set_size(&scaler, 640, 361);
  AVFrame *scaled = output_scaler_process(&scaler, source);
  CHECK(scaled != NULL);
  CHECK(scaled != source);
  CHECK(scaled->format == AV_PIX_FMT_BGRA);
  CHECK(scaled->width == 640);
  CHECK(scaled->height == 360);
  CHECK(scaled->data[0] != NULL);
  CHECK(scaled->linesize[0] >= scaled->width * 4);

  /* Exercise the three-frame reuse ring under sustained presentation. */
  for (int i = 0; i < 29; ++i) {
    scaled = output_scaler_process(&scaler, source);
    CHECK(scaled != NULL);
    CHECK(scaled->width == 640 && scaled->height == 360);
  }

  output_scaler_set_size(&scaler, 7680, 4320);
  scaled = output_scaler_process(&scaler, source);
  CHECK(scaled != NULL);
  CHECK(scaled->width == source->width);
  CHECK(scaled->height == source->height);

  AVFrame hardware = {0};
  hardware.format = AV_PIX_FMT_D3D11;
  hardware.width = 640;
  hardware.height = 360;
  CHECK(output_scaler_process(&scaler, &hardware) == &hardware);

  av_frame_free(&source);
  output_scaler_destroy(&scaler);
  return 0;
}
