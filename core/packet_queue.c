#include "packet_queue.h"

#include <stdlib.h>
#include <string.h>

void pq_init(PacketQueue *q, int max_count) {
  memset(q, 0, sizeof(*q));
  q->max_count = max_count;
  MUTEX_INIT(&q->mutex);
  COND_INIT(&q->cond);
}

void pq_flush(PacketQueue *q) {
  MUTEX_LOCK(&q->mutex);
  PacketNode *node = q->head;
  while (node) {
    PacketNode *next = node->next;
    av_packet_free(&node->pkt);
    free(node);
    node = next;
  }
  q->head = q->tail = NULL;
  q->count = 0;
  COND_BROADCAST(&q->cond); /* producer đang chờ chỗ trống phải được đánh thức */
  MUTEX_UNLOCK(&q->mutex);
}

void pq_destroy(PacketQueue *q) {
  pq_flush(q);
  MUTEX_DESTROY(&q->mutex);
  COND_DESTROY(&q->cond);
}

void pq_abort(PacketQueue *q) {
  MUTEX_LOCK(&q->mutex);
  q->abort = 1;
  COND_BROADCAST(&q->cond);
  MUTEX_UNLOCK(&q->mutex);
}

int pq_count(PacketQueue *q, int *total_in, int *total_out) {
  MUTEX_LOCK(&q->mutex);
  int count = q->count;
  if (total_in)
    *total_in = q->total_in;
  if (total_out)
    *total_out = q->total_out;
  MUTEX_UNLOCK(&q->mutex);
  return count;
}

int pq_push(PacketQueue *q, AVPacket *pkt) {
  PacketNode *node = malloc(sizeof(PacketNode));
  if (!node)
    return -1;
  node->pkt = av_packet_alloc();
  av_packet_move_ref(node->pkt, pkt);
  node->next = NULL;

  MUTEX_LOCK(&q->mutex);

  while (q->count >= q->max_count && !q->abort)
    COND_WAIT(&q->cond, &q->mutex);

  if (q->abort) {
    MUTEX_UNLOCK(&q->mutex);
    av_packet_free(&node->pkt);
    free(node);
    return -1;
  }

  if (!q->tail)
    q->head = q->tail = node;
  else {
    q->tail->next = node;
    q->tail = node;
  }
  q->count++;
  q->total_in++;

  COND_SIGNAL(&q->cond);
  MUTEX_UNLOCK(&q->mutex);
  return 0;
}

int pq_pop(PacketQueue *q, AVPacket *pkt) {
  MUTEX_LOCK(&q->mutex);

  while (q->count == 0 && !q->abort)
    COND_WAIT(&q->cond, &q->mutex);

  if (q->count == 0) { /* chỉ xảy ra khi abort */
    MUTEX_UNLOCK(&q->mutex);
    return -1;
  }

  PacketNode *node = q->head;
  q->head = node->next;
  if (!q->head)
    q->tail = NULL;
  q->count--;
  q->total_out++;

  av_packet_move_ref(pkt, node->pkt);
  av_packet_free(&node->pkt);
  free(node);

  COND_SIGNAL(&q->cond);
  MUTEX_UNLOCK(&q->mutex);
  return 0;
}
