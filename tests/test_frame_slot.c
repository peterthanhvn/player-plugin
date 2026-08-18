#include "test_util.h"

#include "frame_slot.h"

#include <libavutil/imgutils.h>

/* Tests the only FrameSlot implementation used by the player DLL. */
int main(void) {
  FrameSlot slot;
  CHECK(frame_slot_init(&slot) == 0);

  AVFrame *source = av_frame_alloc();
  CHECK(source != NULL);
  source->format = AV_PIX_FMT_YUV420P;
  source->width = 64;
  source->height = 32;
  source->color_range = AVCOL_RANGE_JPEG;
  CHECK(av_frame_get_buffer(source, 32) == 0);
  CHECK(frame_slot_should_publish(&slot) == 1);
  CHECK(frame_slot_publish(&slot, source, 12.5, 0.04, 120.0) == 0);
  CHECK(frame_slot_should_publish(&slot) == 0);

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
  CHECK(frame_slot_should_publish(&slot) == 1);
  player_frame_release(frame);

  CHECK(frame_slot_publish(&slot, source, 13.0, 0.04, 120.0) == 0);
  CHECK(frame_slot_should_publish(&slot) == 0);
  frame_slot_request_publish(&slot);
  CHECK(frame_slot_should_publish(&slot) == 1);

  source->format = AV_PIX_FMT_YUV420P10LE;
  CHECK(frame_slot_publish(&slot, source, 0.0, 0.0, -1.0) < 0);
  CHECK(frame_slot_seq(&slot) == 2);

  av_frame_free(&source);
  frame_slot_destroy(&slot);
  TEST_MAIN_END();
}
