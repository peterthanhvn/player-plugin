#ifndef PLAYER_CORE_FRAME_SLOT_H
#define PLAYER_CORE_FRAME_SLOT_H

#include "player.h"
#include "player_compat.h"

#include <libavutil/frame.h>

struct PlayerFrame {
  AVFrame *frame;
  volatile long refcount;
  PlayerPixFmt format;
  PlayerColorRange range;
  uint64_t seq;
  double pts;
  double duration;
  double total_duration;
};

typedef struct FrameSlot {
  PlayerFrame *latest;
  uint64_t seq;
  uint64_t acquired_seq;
  FFPMutex *mutex;
} FrameSlot;

int frame_slot_init(FrameSlot *slot);
void frame_slot_destroy(FrameSlot *slot);
int frame_slot_publish(FrameSlot *slot, AVFrame *source, double pts,
                       double duration, double total_duration);
int frame_slot_acquire(FrameSlot *slot, uint64_t last_seq, PlayerFrame **out);
uint64_t frame_slot_seq(FrameSlot *slot);
/* A new output is useful only after the consumer acquired the current one.
 * This check is intentionally before expensive scale/GPU adaptation. */
int frame_slot_should_publish(FrameSlot *slot);
/* Source switches and output-size changes need one fresh frame even when the
 * previous source's last frame was never acquired. */
void frame_slot_request_publish(FrameSlot *slot);

#endif
