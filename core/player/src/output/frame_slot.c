#include "frame_slot.h"

#include <libavutil/pixfmt.h>

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define FRAME_REF_INC(value) InterlockedIncrement((volatile LONG *)(value))
#define FRAME_REF_DEC(value) InterlockedDecrement((volatile LONG *)(value))
#else
#define FRAME_REF_INC(value) __atomic_add_fetch((value), 1, __ATOMIC_ACQ_REL)
#define FRAME_REF_DEC(value) __atomic_sub_fetch((value), 1, __ATOMIC_ACQ_REL)
#endif

static PlayerPixFmt map_pixel_format(const AVFrame *frame) {
  switch ((enum AVPixelFormat)frame->format) {
  case AV_PIX_FMT_YUV420P:
  case AV_PIX_FMT_YUVJ420P:
    return PLAYER_PIX_I420;
  case AV_PIX_FMT_NV12:
    return PLAYER_PIX_NV12;
  case AV_PIX_FMT_BGRA:
    return PLAYER_PIX_BGRA;
#ifdef _WIN32
  case AV_PIX_FMT_D3D11:
    return PLAYER_PIX_D3D11_NV12;
#endif
  default:
    return PLAYER_PIX_NONE;
  }
}

static PlayerColorMatrix map_matrix(const AVFrame *frame) {
  switch (frame->colorspace) {
  case AVCOL_SPC_BT709:
    return PLAYER_MATRIX_BT709;
  case AVCOL_SPC_BT470BG:
  case AVCOL_SPC_SMPTE170M:
  case AVCOL_SPC_FCC:
    return PLAYER_MATRIX_BT601;
  case AVCOL_SPC_BT2020_NCL:
  case AVCOL_SPC_BT2020_CL:
    return PLAYER_MATRIX_BT2020;
  default:
    /* Untagged (or a matrix we do not render): HD is BT.709, SD is BT.601. */
    return frame->height >= 720 ? PLAYER_MATRIX_BT709 : PLAYER_MATRIX_BT601;
  }
}

static PlayerTransfer map_transfer(const AVFrame *frame) {
  switch (frame->color_trc) {
  case AVCOL_TRC_SMPTE2084:
    return PLAYER_TRANSFER_PQ;
  case AVCOL_TRC_ARIB_STD_B67:
    return PLAYER_TRANSFER_HLG;
  default:
    return PLAYER_TRANSFER_SDR;
  }
}

static void frame_free(PlayerFrame *frame) {
  av_frame_free(&frame->frame);
  free(frame);
}

void player_frame_release(PlayerFrame *frame) {
  if (frame && FRAME_REF_DEC(&frame->refcount) == 0)
    frame_free(frame);
}

int frame_slot_init(FrameSlot *slot) {
  memset(slot, 0, sizeof(*slot));
  slot->mutex = ffp_mutex_create();
  return slot->mutex ? 0 : -1;
}

void frame_slot_destroy(FrameSlot *slot) {
  if (!slot->mutex)
    return;
  ffp_mutex_lock(slot->mutex);
  PlayerFrame *old = slot->latest;
  slot->latest = NULL;
  ffp_mutex_unlock(slot->mutex);
  player_frame_release(old);
  ffp_mutex_destroy(slot->mutex);
  slot->mutex = NULL;
}

int frame_slot_publish(FrameSlot *slot, AVFrame *source, double pts,
                       double duration, double total_duration) {
  PlayerPixFmt format = map_pixel_format(source);
  if (format == PLAYER_PIX_NONE)
    return -1;

  PlayerFrame *published = calloc(1, sizeof(*published));
  if (!published)
    return -1;
  published->frame = av_frame_alloc();
  if (!published->frame || av_frame_ref(published->frame, source) < 0) {
    av_frame_free(&published->frame);
    free(published);
    return -1;
  }
  published->refcount = 1;
  published->format = format;
  published->range = source->color_range == AVCOL_RANGE_JPEG
                         ? PLAYER_RANGE_FULL
                         : PLAYER_RANGE_LIMITED;
  published->matrix = map_matrix(source);
  published->transfer = map_transfer(source);
  published->pts = pts;
  published->duration = duration;
  published->total_duration = total_duration;

  ffp_mutex_lock(slot->mutex);
  published->seq = ++slot->seq;
  PlayerFrame *old = slot->latest;
  /* Latest wins: an older frame the consumer never took is replaced, not
   * kept. The slot's reference to it is dropped below; nothing else held it. */
  const int superseded = old && slot->acquired_seq < old->seq;
  slot->latest = published;
  ffp_mutex_unlock(slot->mutex);
  player_frame_release(old);
  return superseded;
}

int frame_slot_acquire(FrameSlot *slot, uint64_t last_seq, PlayerFrame **out) {
  *out = NULL;
  ffp_mutex_lock(slot->mutex);
  if (slot->latest && slot->latest->seq > last_seq) {
    FRAME_REF_INC(&slot->latest->refcount);
    *out = slot->latest;
    slot->acquired_seq = slot->latest->seq;
  }
  ffp_mutex_unlock(slot->mutex);
  return *out != NULL;
}

uint64_t frame_slot_seq(FrameSlot *slot) {
  ffp_mutex_lock(slot->mutex);
  uint64_t seq = slot->seq;
  ffp_mutex_unlock(slot->mutex);
  return seq;
}

int frame_slot_should_publish(FrameSlot *slot, int passthrough) {
  if (passthrough)
    return 1;
  ffp_mutex_lock(slot->mutex);
  /* Allow one frame on top of the one the consumer last took: the newest
   * frame wins over a single pending one (the consumer syncs a little late),
   * but a consumer that stopped taking frames costs no further scaling. */
  const int should_publish = !slot->latest ||
                             slot->latest->seq - slot->acquired_seq <= 1;
  ffp_mutex_unlock(slot->mutex);
  return should_publish;
}

void frame_slot_request_publish(FrameSlot *slot) {
  ffp_mutex_lock(slot->mutex);
  if (slot->latest)
    slot->acquired_seq = slot->latest->seq;
  ffp_mutex_unlock(slot->mutex);
}

void player_frame_color(const PlayerFrame *frame, PlayerFrameColor *out) {
  if (!out)
    return;
  out->matrix = PLAYER_MATRIX_BT601;
  out->range = PLAYER_RANGE_LIMITED;
  out->transfer = PLAYER_TRANSFER_SDR;
  if (!frame)
    return;
  out->matrix = frame->matrix;
  out->range = frame->range;
  out->transfer = frame->transfer;
}

void player_frame_info(const PlayerFrame *frame, PlayerFrameInfo *info) {
  memset(info, 0, sizeof(*info));
  if (!frame || !frame->frame)
    return;
  info->width = frame->frame->width;
  info->height = frame->frame->height;
  info->format = frame->format;
  info->range = frame->range;
  info->seq = frame->seq;
  info->pts = frame->pts;
  info->duration = frame->duration;
  info->total_duration = frame->total_duration;
  if (frame->format == PLAYER_PIX_D3D11_NV12) {
    info->native_texture = frame->frame->data[0];
    info->native_slice = (unsigned int)(uintptr_t)frame->frame->data[1];
    return;
  }
  int planes = frame->format == PLAYER_PIX_I420
                   ? 3
                   : (frame->format == PLAYER_PIX_NV12 ? 2 : 1);
  for (int i = 0; i < planes; ++i) {
    info->plane[i] = frame->frame->data[i];
    info->linesize[i] = frame->frame->linesize[i];
  }
}
