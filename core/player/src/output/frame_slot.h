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
  PlayerColorMatrix matrix;
  PlayerTransfer transfer;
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
/* Replaces the slot's frame (latest wins). Returns 1 when the replaced frame
 * was never acquired (superseded), 0 otherwise, < 0 on error. */
int frame_slot_publish(FrameSlot *slot, AVFrame *source, double pts,
                       double duration, double total_duration);
int frame_slot_acquire(FrameSlot *slot, uint64_t last_seq, PlayerFrame **out);
uint64_t frame_slot_seq(FrameSlot *slot);
/* Checked before the output scaler runs. Passthrough frames (D3D11, a
 * reference to the decoder surface, no scaling) always publish: the newest
 * frame replaces an unacquired one. Scaled frames publish while the consumer
 * is at most one frame behind, so a stalled consumer stops costing sws_scale.
 * Correctness never depends on this: the scaler never rewrites a buffer the
 * slot still references (output_scaler_process). */
int frame_slot_should_publish(FrameSlot *slot, int passthrough);
/* Source switches and output-size changes need one fresh frame even when the
 * previous source's last frame was never acquired. */
void frame_slot_request_publish(FrameSlot *slot);

#endif
