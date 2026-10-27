#include "output_scaler.h"
#include "frame_slot.h"
#include "test_util.h"

#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>

#include <stdlib.h>
#include <string.h>

/* Four flat quadrants, told apart by luma and by chroma:
 *   top-left dark/neutral, top-right bright/neutral,
 *   bottom-left mid/blue-ish, bottom-right mid/red-ish. */
static AVFrame *make_quadrants(enum AVPixelFormat format, int width, int height) {
  static const uint8_t luma[4] = {32, 224, 128, 128};
  static const uint8_t cb[4] = {128, 128, 208, 96};
  static const uint8_t cr[4] = {128, 128, 96, 208};
  AVFrame *frame = av_frame_alloc();
  if (!frame)
    return NULL;
  frame->format = format;
  frame->width = width;
  frame->height = height;
  frame->color_range = AVCOL_RANGE_MPEG;
  if (av_frame_get_buffer(frame, 32) < 0 || av_frame_make_writable(frame) < 0) {
    av_frame_free(&frame);
    return NULL;
  }
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      frame->data[0][y * frame->linesize[0] + x] =
          luma[(y >= height / 2) * 2 + (x >= width / 2)];
  for (int y = 0; y < height / 2; ++y)
    for (int x = 0; x < width / 2; ++x) {
      const int q = (y >= height / 4) * 2 + (x >= width / 4);
      if (format == AV_PIX_FMT_NV12) {
        frame->data[1][y * frame->linesize[1] + x * 2] = cb[q];
        frame->data[1][y * frame->linesize[1] + x * 2 + 1] = cr[q];
      } else {
        frame->data[1][y * frame->linesize[1] + x] = cb[q];
        frame->data[2][y * frame->linesize[2] + x] = cr[q];
      }
    }
  return frame;
}

/* Every pixel of a BGRA frame must match one reference pixel, within the
 * rounding of the colour conversion. */
static int is_flat(const AVFrame *frame, const uint8_t reference[4]) {
  for (int y = 0; y < frame->height; ++y)
    for (int x = 0; x < frame->width; ++x)
      for (int c = 0; c < 3; ++c) {
        const int delta =
            frame->data[0][y * frame->linesize[0] + x * 4 + c] - reference[c];
        if (delta < -3 || delta > 3)
          return 0;
      }
  return 1;
}

static PlayerViewRect quadrant_view(double cx, double cy) {
  PlayerViewRect view;
  view.active = 1;
  view.cx = cx;
  view.cy = cy;
  view.size = 0.25; /* strictly inside one quadrant: no edge blending */
  return view;
}

/* A view must be cut out of the full-size source before scaling, with the
 * chroma planes cropped at the matching place. */
static void test_view_crop(enum AVPixelFormat format) {
  PlayerOutputScaler scaler;
  CHECK(output_scaler_init(&scaler) == 0);
  AVFrame *source = make_quadrants(format, 1280, 720);
  CHECK(source != NULL);
  if (!source) {
    output_scaler_destroy(&scaler);
    return;
  }

  static const double centres[4][2] = {
      {0.25, 0.25}, {0.75, 0.25}, {0.25, 0.75}, {0.75, 0.75}};
  uint8_t colours[4][4];

  /* The tile is larger than the crop: output is the crop, never upscaled. */
  output_scaler_set_size(&scaler, 1280, 720);
  for (int q = 0; q < 4; ++q) {
    const PlayerViewRect view = quadrant_view(centres[q][0], centres[q][1]);
    output_scaler_set_view(&scaler, &view);
    AVFrame *out = output_scaler_process(&scaler, source);
    CHECK(out != NULL);
    if (!out)
      continue;
    CHECK(out->format == AV_PIX_FMT_BGRA);
    CHECK(out->width == 320 && out->height == 180);
    memcpy(colours[q], out->data[0], 4);
    CHECK(is_flat(out, colours[q]));
  }
  /* Luma: dark vs bright top row. Chroma: blue-ish vs red-ish bottom row
   * (BGRA byte order: [0] is blue, [2] is red). */
  CHECK(colours[0][1] + 100 < colours[1][1]);
  CHECK(colours[2][0] > colours[2][2] + 40);
  CHECK(colours[3][2] > colours[3][0] + 40);

  /* The tile is smaller than the crop: the crop is scaled down to the tile. */
  output_scaler_set_size(&scaler, 160, 90);
  {
    const PlayerViewRect view = quadrant_view(0.75, 0.75);
    output_scaler_set_view(&scaler, &view);
    AVFrame *out = output_scaler_process(&scaler, source);
    CHECK(out != NULL);
    if (out) {
      CHECK(out->width == 160 && out->height == 90);
      CHECK(is_flat(out, colours[3]));
    }
  }

  /* Moving a view of the same size must not need a new size, only new pixels. */
  {
    const PlayerViewRect view = quadrant_view(0.25, 0.75);
    output_scaler_set_view(&scaler, &view);
    AVFrame *out = output_scaler_process(&scaler, source);
    CHECK(out != NULL);
    if (out) {
      CHECK(out->width == 160 && out->height == 90);
      CHECK(is_flat(out, colours[2]));
    }
  }

  /* Back to the whole frame: all four quadrants are in the picture again. */
  output_scaler_set_view(&scaler, NULL);
  output_scaler_set_size(&scaler, 640, 360);
  {
    AVFrame *out = output_scaler_process(&scaler, source);
    CHECK(out != NULL);
    if (out) {
      CHECK(out->width == 640 && out->height == 360);
      CHECK(!is_flat(out, colours[0]));
      const uint8_t *top_left = out->data[0] + 40 * out->linesize[0] + 40 * 4;
      const uint8_t *bottom_right =
          out->data[0] + 320 * out->linesize[0] + 600 * 4;
      CHECK(abs(top_left[1] - colours[0][1]) <= 3);
      CHECK(abs(bottom_right[2] - colours[3][2]) <= 3);
    }
  }

  /* An inactive view carrying stale coordinates is still the whole frame. */
  {
    PlayerViewRect stale = quadrant_view(0.25, 0.25);
    stale.active = 0;
    output_scaler_set_view(&scaler, &stale);
    AVFrame *out = output_scaler_process(&scaler, source);
    CHECK(out != NULL);
    if (out)
      CHECK(out->width == 640 && out->height == 360);
  }

  av_frame_free(&source);
  output_scaler_destroy(&scaler);
}

static void fill_luma(AVFrame *frame, uint8_t y, uint8_t c) {
  for (int row = 0; row < frame->height; ++row)
    memset(frame->data[0] + row * frame->linesize[0], y, frame->width);
  for (int row = 0; row < frame->height / 2; ++row) {
    memset(frame->data[1] + row * frame->linesize[1], c, frame->width / 2);
    memset(frame->data[2] + row * frame->linesize[2], c, frame->width / 2);
  }
}

/* Latest wins over the scaler's three-frame ring: five scaled frames
 * published with no acquire leave the newest intact in the slot, the replaced
 * ones are freed, and a frame the consumer holds is never rewritten. */
static void test_published_outputs_stay_intact(void) {
  PlayerOutputScaler scaler;
  CHECK(output_scaler_init(&scaler) == 0);
  output_scaler_set_size(&scaler, 64, 36);
  FrameSlot slot;
  CHECK(frame_slot_init(&slot) == 0);
  AVFrame *source = make_quadrants(AV_PIX_FMT_YUV420P, 128, 72);
  CHECK(source != NULL);

  /* Hold one frame like the renderer does: luma 40. */
  fill_luma(source, 40, 128);
  CHECK(frame_slot_publish(&slot, output_scaler_process(&scaler, source), 0.0,
                           0.0, -1.0) == 0);
  PlayerFrame *held = NULL;
  CHECK(frame_slot_acquire(&slot, 0, &held) == 1);
  PlayerFrameInfo info;
  player_frame_info(held, &info);
  const uint8_t held_blue = info.plane[0][0];

  AVBufferRef *previous = NULL;
  for (int i = 0; i < 5; ++i) {
    fill_luma(source, (uint8_t)(60 + 30 * i), 128);
    AVFrame *out = output_scaler_process(&scaler, source);
    CHECK(out != NULL);
    if (!out)
      break;
    CHECK(frame_slot_publish(&slot, out, 0.04 * (i + 1), 0.04, -1.0) ==
          (i > 0));
    /* The slot dropped the frame it replaced: what is left is the scaler's
     * ring slot and this test's own reference. */
    if (previous)
      CHECK(av_buffer_get_ref_count(previous) == 2);
    av_buffer_unref(&previous);
    previous = av_buffer_ref(out->buf[0]);
  }
  av_buffer_unref(&previous);

  /* The held frame was not overwritten by the ring wrapping around. */
  player_frame_info(held, &info);
  CHECK(info.plane[0][0] == held_blue);
  player_frame_release(held);

  PlayerFrame *latest = NULL;
  CHECK(frame_slot_acquire(&slot, 1, &latest) == 1);
  player_frame_info(latest, &info);
  CHECK(info.seq == 6);
  const uint8_t expected[4] = {info.plane[0][0], info.plane[0][1],
                               info.plane[0][2], 255};
  CHECK(info.plane[0][0] > held_blue + 100); /* luma 180, not 40 */
  /* Newest content, unmodified by the later ring slots: still flat. */
  AVFrame view = {0};
  view.width = info.width;
  view.height = info.height;
  view.data[0] = (uint8_t *)info.plane[0];
  view.linesize[0] = info.linesize[0];
  CHECK(is_flat(&view, expected));
  player_frame_release(latest);

  av_frame_free(&source);
  frame_slot_destroy(&slot);
  output_scaler_destroy(&scaler);
}

/* Secondary-GPU download size: cell size divided by the zoom, never above the
 * source, never below 1/8 of it, always even. */
/* BT.709-tagged SD-sized frame: converted with BT.709, not by its height.
 * Limited-range Y=81 Cb=90 Cr=240 is pure red (255,0,0) in BT.601 but
 * (~255,~22,~1) in... use a grey-free probe: Y=126 Cb=128 Cr=200. */
static void convert_one(enum AVColorSpace tag, uint8_t bgra[4]) {
  PlayerOutputScaler scaler;
  CHECK(output_scaler_init(&scaler) == 0);
  AVFrame *f = av_frame_alloc();
  f->format = AV_PIX_FMT_NV12;
  f->width = 960;
  f->height = 540;
  f->color_range = AVCOL_RANGE_MPEG;
  f->colorspace = tag;
  CHECK(av_frame_get_buffer(f, 32) == 0);
  memset(f->data[0], 126, (size_t)f->linesize[0] * f->height);
  for (int y = 0; y < f->height / 2; ++y)
    for (int x = 0; x < f->width / 2; ++x) {
      f->data[1][y * f->linesize[1] + 2 * x] = 128;
      f->data[1][y * f->linesize[1] + 2 * x + 1] = 200;
    }
  AVFrame *out = output_scaler_process(&scaler, f);
  CHECK(out != NULL);
  if (out)
    memcpy(bgra, out->data[0] + 270 * out->linesize[0] + 480 * 4, 4);
  av_frame_free(&f);
  output_scaler_destroy(&scaler);
}

static void test_tagged_matrix(void) {
  uint8_t c709[4] = {0}, c601[4] = {0}, untagged[4] = {0};
  convert_one(AVCOL_SPC_BT709, c709);
  convert_one(AVCOL_SPC_SMPTE170M, c601);
  convert_one(AVCOL_SPC_UNSPECIFIED, untagged);
  /* Y=126 Cr=200 limited: G = 1.164(Y-16) - k*(Cr-128).
   * BT.709 k=0.533 -> G ~ 90; BT.601 k=0.813 -> G ~ 70. R: 709 1.793 -> ~257
   * clipped 255; 601 1.596 -> ~243. */
  printf("tagged matrix: 709 BGR=%d,%d,%d 601 BGR=%d,%d,%d untagged=%d,%d,%d\n",
         c709[0], c709[1], c709[2], c601[0], c601[1], c601[2],
         untagged[0], untagged[1], untagged[2]);
  CHECK(c709[1] >= 87 && c709[1] <= 93);
  CHECK(c601[1] >= 67 && c601[1] <= 73);
  CHECK(c709[2] >= 252);
  CHECK(c601[2] >= 239 && c601[2] <= 247);
  /* Untagged 540-row frame: height rule -> BT.601 (unchanged fallback). */
  CHECK(untagged[1] == c601[1]);
  AVFrame probe = {0};
  probe.height = 2160;
  CHECK(output_scaler_sws_colorspace(&probe) == SWS_CS_ITU709);
  probe.height = 540;
  CHECK(output_scaler_sws_colorspace(&probe) == SWS_CS_ITU601);
  probe.colorspace = AVCOL_SPC_BT709;
  CHECK(output_scaler_sws_colorspace(&probe) == SWS_CS_ITU709);
  probe.colorspace = AVCOL_SPC_BT2020_NCL;
  CHECK(output_scaler_sws_colorspace(&probe) == SWS_CS_BT2020);
}

static void test_download_size(void) {
  PlayerViewRect inactive = {0, 0.5, 0.5, 1.0};
  PlayerViewRect quarter = {1, 0.5, 0.5, 0.25};
  PlayerViewRect half = {1, 0.5, 0.5, 0.5};
  int w = 0, h = 0;
  /* download_size_cell */
  output_download_size(3840, 2160, 960, 540, &inactive, &w, &h);
  CHECK(w == 960 && h == 540);
  output_download_size(3840, 2160, 960, 540, NULL, &w, &h);
  CHECK(w == 960 && h == 540);
  /* download_size_grows_with_zoom */
  output_download_size(3840, 2160, 960, 540, &quarter, &w, &h);
  CHECK(w == 3840 && h == 2160);
  output_download_size(3840, 2160, 960, 540, &half, &w, &h);
  CHECK(w == 1920 && h == 1080);
  /* download_size_floor_8x */
  output_download_size(3840, 2160, 320, 180, &inactive, &w, &h);
  CHECK(w == 480 && h == 270);
  /* download_size_no_request */
  output_download_size(3840, 2160, 0, 0, &inactive, &w, &h);
  CHECK(w == 3840 && h == 2160);
  /* never above the source */
  output_download_size(1280, 720, 1920, 1080, &inactive, &w, &h);
  CHECK(w == 1280 && h == 720);
  /* always even */
  output_download_size(3840, 2160, 961, 541, &inactive, &w, &h);
  CHECK(w == 962 && h == 542);
  output_download_size(3840, 2160, 1001, 601, &half, &w, &h);
  CHECK(!(w & 1) && !(h & 1) && w >= 2002 && h >= 1202);
  output_download_size(1000, 562, 100, 60, &inactive, &w, &h); /* floor 125x71 -> even */
  CHECK(!(w & 1) && !(h & 1) && w >= 125 && h >= 71 && w <= 1000 && h <= 562);

  /* the scaler's configured size and view */
  PlayerOutputScaler scaler;
  CHECK(output_scaler_init(&scaler) == 0);
  output_scaler_download_size(&scaler, 3840, 2160, &w, &h);
  CHECK(w == 3840 && h == 2160); /* no UI size yet */
  output_scaler_set_size(&scaler, 960, 540);
  output_scaler_download_size(&scaler, 3840, 2160, &w, &h);
  CHECK(w == 960 && h == 540);
  output_scaler_set_view(&scaler, &half);
  output_scaler_download_size(&scaler, 3840, 2160, &w, &h);
  CHECK(w == 1920 && h == 1080);
  output_scaler_destroy(&scaler);
}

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

  test_view_crop(AV_PIX_FMT_YUV420P);
  test_view_crop(AV_PIX_FMT_NV12);
  test_published_outputs_stay_intact();
  test_download_size();
  test_tagged_matrix();
  TEST_MAIN_END();
}
