#include "frame_slot.h"
#include "pix_fmt_map.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void frame_slot_init(FrameSlot *s) {
  s->latest = NULL;
  s->seq    = 0;
  MUTEX_INIT(&s->mutex);
}

static void frame_free(struct PlayerFrame *f) {
  av_frame_free(&f->frame);
  free(f);
}

void player_frame_release(PlayerFrame *f) {
  if (!f)
    return;
  if (atom_dec32(&f->refcount) == 0)
    frame_free(f);
}

void frame_slot_destroy(FrameSlot *s) {
  MUTEX_LOCK(&s->mutex);
  struct PlayerFrame *old = s->latest;
  s->latest = NULL;
  MUTEX_UNLOCK(&s->mutex);

  player_frame_release(old); /* consumer còn ref thì frame vẫn sống */
  MUTEX_DESTROY(&s->mutex);
}

int frame_slot_publish(FrameSlot *s, AVFrame *src, PlayerPixFmt fmt,
                       PlayerColorRange range) {
  struct PlayerFrame *pf = calloc(1, sizeof(*pf));
  if (!pf)
    return -1;

  pf->frame = av_frame_alloc();
  if (!pf->frame) {
    free(pf);
    return -1;
  }
  if (av_frame_ref(pf->frame, src) < 0) {
    av_frame_free(&pf->frame);
    free(pf);
    return -1;
  }

  pf->refcount = 1; /* ref này thuộc về slot */
  pf->format   = fmt;
  pf->range    = range;

  MUTEX_LOCK(&s->mutex);
  /* Dùng atom_load64 chứ không đọc thường, để mọi truy cập s->seq trong file này
   * đều qua atomic. Dưới mutex thì đọc thường cũng đúng, nhưng nếu về sau ai đó
   * bỏ mutex khỏi publish vì nghĩ "seq vốn atomic rồi" thì phép cộng ở đây trở
   * thành read-modify-write có race. Giá phải trả chỉ là một lock cmpxchg mỗi
   * frame. */
  pf->seq = (uint64_t)atom_load64(&s->seq) + 1;
  struct PlayerFrame *old = s->latest;
  s->latest = pf;
  atom_store64(&s->seq, (int64_t)pf->seq);
  MUTEX_UNLOCK(&s->mutex);

  player_frame_release(old); /* thả ngoài khoá: có thể kéo theo av_frame_free */
  return 0;
}

int frame_slot_acquire(FrameSlot *s, uint64_t last_seq, struct PlayerFrame **out) {
  *out = NULL;

  MUTEX_LOCK(&s->mutex);
  struct PlayerFrame *f = s->latest;
  if (f && f->seq > last_seq) {
    atom_inc32(&f->refcount);
    *out = f;
  }
  MUTEX_UNLOCK(&s->mutex);

  return *out ? 1 : 0;
}

uint64_t frame_slot_seq(FrameSlot *s) {
  return (uint64_t)atom_load64(&s->seq);
}

void player_frame_info(const PlayerFrame *f, PlayerFrameInfo *info) {
  memset(info, 0, sizeof(*info));
  if (!f || !f->frame)
    return;

  info->width  = f->frame->width;
  info->height = f->frame->height;
  info->format = f->format;
  info->range  = f->range;
  info->seq    = f->seq;

  if (f->format == PLAYER_PIX_BGRA) {
    info->native_texture = f->frame->data[0];
    info->native_slice = (unsigned int)(uintptr_t)f->frame->data[1];
    return;
  }

  int planes = pix_fmt_plane_count(f->format);
  for (int i = 0; i < planes; i++) {
    info->plane[i]    = f->frame->data[i];
    info->linesize[i] = f->frame->linesize[i];
  }
}
