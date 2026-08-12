
#include "player_internal.h"

void frame_queue_unref_item(Frame *vp) {
  av_frame_unref(vp->frame);
  avsubtitle_free(&vp->sub);
}

int frame_queue_init(FrameQueue *f, PacketQueue *pktq, int max_size,
                     int keep_last) {
  int i;
  memset(f, 0, sizeof(FrameQueue));
  if (!(f->mutex = ffp_mutex_create())) {
    av_log(NULL, AV_LOG_FATAL, "ffp_mutex_create(): %s\n", ffp_get_error());
    return AVERROR(ENOMEM);
  }
  if (!(f->cond = ffp_cond_create())) {
    av_log(NULL, AV_LOG_FATAL, "ffp_cond_create(): %s\n", ffp_get_error());
    ffp_mutex_destroy(f->mutex);
    f->mutex = NULL;
    return AVERROR(ENOMEM);
  }
  f->pktq = pktq;
  f->max_size = FFMIN(max_size, FRAME_QUEUE_SIZE);
  f->keep_last = !!keep_last;
  for (i = 0; i < f->max_size; i++)
    if (!(f->queue[i].frame = av_frame_alloc()))
      return AVERROR(ENOMEM);
  return 0;
}

void frame_queue_destroy(FrameQueue *f) {
  if (!f)
    return;
  int i;
  for (i = 0; i < f->max_size; i++) {
    Frame *vp = &f->queue[i];
    frame_queue_unref_item(vp);
    av_frame_free(&vp->frame);
  }
  if (f->mutex)
    ffp_mutex_destroy(f->mutex);
  if (f->cond)
    ffp_cond_destroy(f->cond);
  memset(f, 0, sizeof(*f));
}

void frame_queue_signal(FrameQueue *f) {
  ffp_mutex_lock(f->mutex);
  ffp_cond_signal(f->cond);
  ffp_mutex_unlock(f->mutex);
}

Frame *frame_queue_peek(FrameQueue *f) {
  return &f->queue[(f->rindex + f->rindex_shown) % f->max_size];
}

Frame *frame_queue_peek_next(FrameQueue *f) {
  return &f->queue[(f->rindex + f->rindex_shown + 1) % f->max_size];
}

Frame *frame_queue_peek_last(FrameQueue *f) { return &f->queue[f->rindex]; }

Frame *frame_queue_peek_writable(FrameQueue *f) {
  /* wait until we have space to put a new frame */
  ffp_mutex_lock(f->mutex);
  while (f->size >= f->max_size && !f->pktq->abort_request) {
    ffp_cond_wait(f->cond, f->mutex);
  }
  ffp_mutex_unlock(f->mutex);

  if (f->pktq->abort_request)
    return NULL;

  return &f->queue[f->windex];
}

Frame *frame_queue_peek_readable(FrameQueue *f) {
  /* wait until we have a readable new frame */
  ffp_mutex_lock(f->mutex);
  while (f->size - f->rindex_shown <= 0 && !f->pktq->abort_request) {
    ffp_cond_wait(f->cond, f->mutex);
  }
  ffp_mutex_unlock(f->mutex);

  if (f->pktq->abort_request)
    return NULL;

  return &f->queue[(f->rindex + f->rindex_shown) % f->max_size];
}

void frame_queue_push(FrameQueue *f) {
  if (++f->windex == f->max_size)
    f->windex = 0;
  ffp_mutex_lock(f->mutex);
  f->size++;
  ffp_cond_signal(f->cond);
  ffp_mutex_unlock(f->mutex);
}

void frame_queue_next(FrameQueue *f) {
  if (f->keep_last && !f->rindex_shown) {
    f->rindex_shown = 1;
    return;
  }
  frame_queue_unref_item(&f->queue[f->rindex]);
  if (++f->rindex == f->max_size)
    f->rindex = 0;
  ffp_mutex_lock(f->mutex);
  f->size--;
  ffp_cond_signal(f->cond);
  ffp_mutex_unlock(f->mutex);
}

/* return the number of undisplayed frames in the queue */
int frame_queue_nb_remaining(FrameQueue *f) {
  return f->size - f->rindex_shown;
}

/* return last shown position */
int64_t frame_queue_last_pos(FrameQueue *f) {
  Frame *fp = &f->queue[f->rindex];
  if (f->rindex_shown && fp->serial == f->pktq->serial)
    return fp->pos;
  else
    return -1;
}
