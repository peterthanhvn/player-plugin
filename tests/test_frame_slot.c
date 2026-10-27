#include "test_util.h"

#include "frame_slot.h"

#include <libavutil/imgutils.h>

#include <string.h>

static PlayerFrameColor publish_color(int width, int height,
                                      enum AVColorSpace space,
                                      enum AVColorTransferCharacteristic trc,
                                      enum AVColorRange range) {
  PlayerFrameColor color;
  memset(&color, 0xff, sizeof(color));
  FrameSlot slot;
  CHECK(frame_slot_init(&slot) == 0);
  AVFrame *source = av_frame_alloc();
  source->format = AV_PIX_FMT_YUV420P;
  source->width = width;
  source->height = height;
  source->colorspace = space;
  source->color_trc = trc;
  source->color_range = range;
  CHECK(av_frame_get_buffer(source, 32) == 0);
  CHECK(frame_slot_publish(&slot, source, 0.0, 0.0, -1.0) == 0);
  PlayerFrame *frame = NULL;
  CHECK(frame_slot_acquire(&slot, 0, &frame) == 1);
  player_frame_color(frame, &color);
  player_frame_release(frame);
  av_frame_free(&source);
  frame_slot_destroy(&slot);
  return color;
}

static void test_frame_color_tags(void) {
  PlayerFrameColor c = publish_color(3840, 2160, AVCOL_SPC_BT2020_NCL,
                                     AVCOL_TRC_SMPTE2084, AVCOL_RANGE_MPEG);
  CHECK(c.matrix == PLAYER_MATRIX_BT2020 && c.transfer == PLAYER_TRANSFER_PQ);
  CHECK(c.range == PLAYER_RANGE_LIMITED);

  c = publish_color(1920, 1080, AVCOL_SPC_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED,
                    AVCOL_RANGE_UNSPECIFIED);
  CHECK(c.matrix == PLAYER_MATRIX_BT709 && c.transfer == PLAYER_TRANSFER_SDR);

  c = publish_color(720, 576, AVCOL_SPC_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED,
                    AVCOL_RANGE_UNSPECIFIED);
  CHECK(c.matrix == PLAYER_MATRIX_BT601);

  c = publish_color(1280, 720, AVCOL_SPC_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED,
                    AVCOL_RANGE_JPEG);
  CHECK(c.matrix == PLAYER_MATRIX_BT709 && c.range == PLAYER_RANGE_FULL);

  c = publish_color(1920, 1080, AVCOL_SPC_SMPTE170M, AVCOL_TRC_ARIB_STD_B67,
                    AVCOL_RANGE_MPEG);
  CHECK(c.matrix == PLAYER_MATRIX_BT601 && c.transfer == PLAYER_TRANSFER_HLG);

  c = publish_color(640, 480, AVCOL_SPC_BT709, AVCOL_TRC_BT709,
                    AVCOL_RANGE_MPEG);
  CHECK(c.matrix == PLAYER_MATRIX_BT709 && c.transfer == PLAYER_TRANSFER_SDR);

  c = publish_color(1920, 1080, AVCOL_SPC_BT2020_CL, AVCOL_TRC_BT709,
                    AVCOL_RANGE_MPEG);
  CHECK(c.matrix == PLAYER_MATRIX_BT2020);
  c = publish_color(1920, 1080, AVCOL_SPC_BT470BG, AVCOL_TRC_BT709,
                    AVCOL_RANGE_MPEG);
  CHECK(c.matrix == PLAYER_MATRIX_BT601);
  c = publish_color(1920, 1080, AVCOL_SPC_FCC, AVCOL_TRC_BT709,
                    AVCOL_RANGE_MPEG);
  CHECK(c.matrix == PLAYER_MATRIX_BT601);
}

static AVFrame *make_source(void) {
  AVFrame *source = av_frame_alloc();
  source->format = AV_PIX_FMT_YUV420P;
  source->width = 64;
  source->height = 32;
  CHECK(av_frame_get_buffer(source, 32) == 0);
  return source;
}

/* A newer frame replaces one the renderer has not taken yet: acquire returns
 * the newest, and the replaced frame's buffer reference is dropped at once. */
static void test_latest_wins(void) {
  FrameSlot slot;
  CHECK(frame_slot_init(&slot) == 0);
  AVFrame *a = make_source();
  AVFrame *b = make_source();
  AVFrame *c = make_source();

  CHECK(frame_slot_should_publish(&slot, 1) == 1);
  CHECK(frame_slot_publish(&slot, a, 1.0, 0.033, -1.0) == 0);
  CHECK(av_buffer_get_ref_count(a->buf[0]) == 2);

  CHECK(frame_slot_should_publish(&slot, 1) == 1);
  CHECK(frame_slot_publish(&slot, b, 1.033, 0.033, -1.0) == 1); /* superseded */
  CHECK(av_buffer_get_ref_count(a->buf[0]) == 1);                /* A released */
  CHECK(frame_slot_should_publish(&slot, 1) == 1);
  CHECK(frame_slot_publish(&slot, c, 1.066, 0.033, -1.0) == 1);
  CHECK(av_buffer_get_ref_count(b->buf[0]) == 1);

  PlayerFrame *frame = NULL;
  CHECK(frame_slot_acquire(&slot, 0, &frame) == 1);
  PlayerFrameInfo info;
  player_frame_info(frame, &info);
  CHECK(info.seq == 3);
  CHECK(info.pts == 1.066);
  CHECK(info.plane[0] == c->data[0]);

  /* Replacing an ACQUIRED frame is a normal publish, not a superseded one, and
   * the consumer's reference keeps that frame alive. */
  CHECK(frame_slot_publish(&slot, a, 1.1, 0.033, -1.0) == 0);
  CHECK(av_buffer_get_ref_count(c->buf[0]) == 2);
  player_frame_release(frame);
  CHECK(av_buffer_get_ref_count(c->buf[0]) == 1);

  frame_slot_destroy(&slot);
  CHECK(av_buffer_get_ref_count(a->buf[0]) == 1);
  av_frame_free(&a);
  av_frame_free(&b);
  av_frame_free(&c);
}

/* Tests the only FrameSlot implementation used by the player DLL. */
int main(void) {
  test_frame_color_tags();

  FrameSlot slot;
  CHECK(frame_slot_init(&slot) == 0);

  AVFrame *source = av_frame_alloc();
  CHECK(source != NULL);
  source->format = AV_PIX_FMT_YUV420P;
  source->width = 64;
  source->height = 32;
  source->color_range = AVCOL_RANGE_JPEG;
  CHECK(av_frame_get_buffer(source, 32) == 0);
  CHECK(frame_slot_should_publish(&slot, 0) == 1);
  CHECK(frame_slot_publish(&slot, source, 12.5, 0.04, 120.0) == 0);

  PlayerFrame *frame = NULL;
  CHECK(frame_slot_acquire(&slot, 0, &frame) == 1);
  PlayerFrameInfo info;
  player_frame_info(frame, &info);
  CHECK(info.width == 64);
  CHECK(info.height == 32);
  CHECK(info.format == PLAYER_PIX_I420);
  CHECK(info.range == PLAYER_RANGE_FULL);
  CHECK(info.seq == 1);
  CHECK(info.pts == 12.5);
  CHECK(info.duration == 0.04);
  CHECK(info.total_duration == 120.0);
  CHECK(info.plane[0] == source->data[0]);
  CHECK(frame_slot_should_publish(&slot, 0) == 1);
  player_frame_release(frame);

  /* Scaled frames: latest wins over ONE unacquired frame, then the slot stops
   * asking for more scaling until the consumer acquires (a stalled or hidden
   * consumer must not cost an sws_scale per source frame). */
  CHECK(frame_slot_publish(&slot, source, 13.0, 0.04, 120.0) == 0);
  CHECK(frame_slot_should_publish(&slot, 0) == 1);
  CHECK(frame_slot_publish(&slot, source, 13.04, 0.04, 120.0) == 1);
  CHECK(frame_slot_should_publish(&slot, 0) == 0);
  frame_slot_request_publish(&slot);
  CHECK(frame_slot_should_publish(&slot, 0) == 1);
  /* Passthrough (GPU) frames: always latest wins. */
  CHECK(frame_slot_should_publish(&slot, 1) == 1);

  source->format = AV_PIX_FMT_YUV420P10LE;
  CHECK(frame_slot_publish(&slot, source, 0.0, 0.0, -1.0) < 0);
  CHECK(frame_slot_seq(&slot) == 3);

  av_frame_free(&source);
  frame_slot_destroy(&slot);
  test_latest_wins();
  TEST_MAIN_END();
}
