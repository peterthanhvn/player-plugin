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
  /* Dùng chung cho cả "có chỗ trống" và "có dữ liệu". COND_SIGNAL trong
   * pq_push/pq_pop chỉ đúng vì mô hình 1 producer / 1 consumer khiến tối đa
   * một luồng chờ tại mỗi thời điểm. Nếu về sau thêm consumer thứ hai, phải
   * đổi sang COND_BROADCAST hoặc tách thành hai condition variable, nếu không
   * sẽ mất tín hiệu đánh thức và deadlock. */
  cond_t      cond;
} PacketQueue;

void pq_init(PacketQueue *q, int max_count);

/* Giải phóng mọi packet còn lại. NGƯỜI GỌI phải bảo đảm không còn luồng nào
 * đang ở trong pq_push/pq_pop: gọi pq_abort rồi join cả producer lẫn consumer
 * TRƯỚC khi gọi hàm này. Không làm vậy là hành vi không xác định — một luồng
 * còn kẹt trong COND_WAIT vẫn đang tham chiếu q->mutex và q->cond. */
void pq_destroy(PacketQueue *q);
void pq_flush(PacketQueue *q);
void pq_abort(PacketQueue *q);

/* Đẩy một packet (chuyển quyền sở hữu nội dung qua av_packet_move_ref).
 * Chặn khi hàng đầy. Trả -1 khi đã abort hoặc khi cấp phát thất bại. Lưu ý
 * hai trường hợp để lại pkt ở trạng thái khác nhau: khi abort thì nội dung
 * pkt ĐÃ bị chuyển đi (pkt rỗng), khi cấp phát thất bại thì pkt còn nguyên. */
int pq_push(PacketQueue *q, AVPacket *pkt);

/* Lấy một packet. Chặn khi hàng rỗng. Trả -1 nếu abort và hàng đã cạn.
 * Packet đích phải rỗng (vừa alloc hoặc đã unref) — av_packet_move_ref
 * không tự unref đích. */
int pq_pop(PacketQueue *q, AVPacket *pkt);

/* Số packet đang nằm trong hàng. Điền thêm bộ đếm tích lũy nếu con trỏ khác NULL. */
int pq_count(PacketQueue *q, int *total_in, int *total_out);

#endif /* PACKET_QUEUE_H */
