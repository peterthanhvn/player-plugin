#ifndef PLAYER_RUNTIME_FRAME_SLOT_H
#define PLAYER_RUNTIME_FRAME_SLOT_H

#include "player.h"
#include "player_compat.h"

#include <libavutil/frame.h>

struct PlayerFrame {
  AVFrame *frame;
  volatile long refcount;
  PlayerPixFmt format;
  PlayerColorRange range;
  uint64_t seq;
};

typedef struct FrameSlot {
  PlayerFrame *latest;
  uint64_t seq;
  FFPMutex *mutex;
} FrameSlot;

int frame_slot_init(FrameSlot *slot);
void frame_slot_destroy(FrameSlot *slot);
int frame_slot_publish(FrameSlot *slot, AVFrame *source);
int frame_slot_acquire(FrameSlot *slot, uint64_t last_seq, PlayerFrame **out);
uint64_t frame_slot_seq(FrameSlot *slot);

#endif
