/*
 * Hàng đợi AVPacket thread-safe giữa read thread và decode thread.
 * Một producer, một consumer.
 */
#ifndef PACKET_QUEUE_H
#define PACKET_QUEUE_H

#include <libavcodec/packet.h>

#include "thread_compat.h"

typedef struct PacketNode {
  AVPacket          *pkt;
  struct PacketNode *next;
} PacketNode;

typedef struct {
  PacketNode *head, *tail;
  int         count;
  int         max_count;
  int         abort;
  int         total_in, total_out; /* cumulative packets pushed / popped */
  mutex_t     mutex;
  cond_t      cond;
} PacketQueue;

void pq_init(PacketQueue *q, int max_count);
void pq_destroy(PacketQueue *q);
void pq_flush(PacketQueue *q);
void pq_abort(PacketQueue *q);

/* Đẩy một packet (chuyển quyền sở hữu nội dung qua av_packet_move_ref).
 * Chặn khi hàng đầy. Trả -1 nếu đã abort. */
int pq_push(PacketQueue *q, AVPacket *pkt);

/* Lấy một packet. Chặn khi hàng rỗng. Trả -1 nếu abort và hàng đã cạn. */
int pq_pop(PacketQueue *q, AVPacket *pkt);

/* Số packet đang nằm trong hàng. Điền thêm bộ đếm tích lũy nếu con trỏ khác NULL. */
int pq_count(PacketQueue *q, int *total_in, int *total_out);

#endif /* PACKET_QUEUE_H */
