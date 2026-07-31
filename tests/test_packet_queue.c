#include "test_util.h"
#include "packet_queue.h"

#include <string.h>

#include <libavcodec/packet.h>

/* Tạo một AVPacket có buffer thật, đánh dấu bằng giá trị byte đầu tiên. */
static AVPacket *make_pkt(uint8_t tag) {
  AVPacket *pkt = av_packet_alloc();
  av_new_packet(pkt, 16);
  pkt->data[0] = tag;
  return pkt;
}

static void test_push_pop_order(void) {
  PacketQueue q;
  pq_init(&q, 8);

  for (uint8_t i = 0; i < 3; i++) {
    AVPacket *pkt = make_pkt(i);
    CHECK(pq_push(&q, pkt) == 0);
    av_packet_free(&pkt);
  }

  int total_in = 0, total_out = 0;
  CHECK(pq_count(&q, &total_in, &total_out) == 3);
  CHECK(total_in == 3);
  CHECK(total_out == 0);

  AVPacket *out = av_packet_alloc();
  for (uint8_t i = 0; i < 3; i++) {
    CHECK(pq_pop(&q, out) == 0);      /* FIFO: ra đúng thứ tự vào */
    CHECK(out->data[0] == i);
    av_packet_unref(out);
  }
  av_packet_free(&out);

  CHECK(pq_count(&q, &total_in, &total_out) == 0);
  CHECK(total_out == 3);

  pq_destroy(&q);
}

static void test_abort_unblocks_pop(void) {
  PacketQueue q;
  pq_init(&q, 8);

  pq_abort(&q); /* abort trước, pop không được chặn */

  AVPacket *out = av_packet_alloc();
  CHECK(pq_pop(&q, out) == -1);
  av_packet_free(&out);

  /* push sau khi abort cũng phải trả -1, không rò rỉ packet */
  AVPacket *pkt = make_pkt(9);
  CHECK(pq_push(&q, pkt) == -1);
  av_packet_free(&pkt);

  pq_destroy(&q);
}

static void test_flush_drops_everything(void) {
  PacketQueue q;
  pq_init(&q, 8);

  for (uint8_t i = 0; i < 4; i++) {
    AVPacket *pkt = make_pkt(i);
    pq_push(&q, pkt);
    av_packet_free(&pkt);
  }
  pq_flush(&q);

  CHECK(pq_count(&q, NULL, NULL) == 0);
  pq_destroy(&q);
}

/* ---- Concurrency: producer + consumer thực sự chạy song song ----
 * Ba test trên đều đơn luồng, không hề đi qua nhánh chặn (COND_WAIT) trong
 * pq_push khi đầy hay pq_pop khi rỗng — tức là không kiểm chứng được lý do
 * hàng đợi này tồn tại. Dùng capacity nhỏ (4) và số lượng packet vừa đủ (500)
 * để ép cả hai luồng phải chặn nhiều lần qua lại (tỉ lệ 125:1 so với capacity
 * đã đủ tạo hàng trăm lượt chuyển trạng thái đầy/rỗng ở cả hai chiều — quét
 * số lượng lớn hơn không bắt thêm được lỗi nào, chỉ tốn thời gian chạy), rồi
 * kiểm tra toàn bộ gói tin đến đúng, đủ, đúng thứ tự (FIFO).
 */
#define CONCURRENT_CAPACITY   4
#define CONCURRENT_NUM_PKTS   500

typedef struct {
  PacketQueue *q;
  int          num_pkts;
} ProducerArg;

typedef struct {
  PacketQueue *q;
  int          num_pkts;
  int          ok;   /* 1 nếu mọi packet nhận được đúng thứ tự, tuần tự tăng */
  int          received;
} ConsumerArg;

static unsigned __stdcall producer_worker(void *arg) {
  ProducerArg *a = (ProducerArg *)arg;
  for (int i = 0; i < a->num_pkts; i++) {
    AVPacket *pkt = av_packet_alloc();
    av_new_packet(pkt, sizeof(int));
    memcpy(pkt->data, &i, sizeof(int));
    if (pq_push(a->q, pkt) != 0) {
      /* không nên xảy ra: chưa ai abort trong test này */
      av_packet_free(&pkt);
    } else {
      av_packet_free(&pkt); /* quyền sở hữu nội dung đã move vào queue */
    }
  }
  return 0;
}

static unsigned __stdcall consumer_worker(void *arg) {
  ConsumerArg *a = (ConsumerArg *)arg;
  AVPacket    *pkt = av_packet_alloc();
  a->ok = 1;
  a->received = 0;

  int expected = 0;
  while (a->received < a->num_pkts) {
    if (pq_pop(a->q, pkt) != 0) {
      a->ok = 0; /* abort không nên xảy ra ở test này */
      break;
    }
    int got;
    memcpy(&got, pkt->data, sizeof(int));
    if (got != expected)
      a->ok = 0;
    expected++;
    a->received++;
    av_packet_unref(pkt);
  }

  av_packet_free(&pkt);
  return 0;
}

static void test_concurrent_producer_consumer(void) {
  PacketQueue q;
  pq_init(&q, CONCURRENT_CAPACITY);

  ProducerArg prod_arg = { &q, CONCURRENT_NUM_PKTS };
  ConsumerArg cons_arg = { &q, CONCURRENT_NUM_PKTS, 0, 0 };

  thread_t producer, consumer;
  int producer_ok = (thread_create(&producer, producer_worker, &prod_arg) == 0);
  CHECK(producer_ok);
  int consumer_ok = (thread_create(&consumer, consumer_worker, &cons_arg) == 0);
  CHECK(consumer_ok);

  if (producer_ok)
    thread_join(producer);
  if (consumer_ok)
    thread_join(consumer);

  /* Chỉ tin cậy kết quả khi cả hai luồng thực sự được tạo — nếu không, đợi
   * consumer đủ số packet sẽ treo vĩnh viễn vì producer chưa từng chạy. */
  if (producer_ok && consumer_ok) {
    CHECK(cons_arg.ok);
    CHECK(cons_arg.received == CONCURRENT_NUM_PKTS);

    int total_in = 0, total_out = 0;
    CHECK(pq_count(&q, &total_in, &total_out) == 0);
    CHECK(total_in == CONCURRENT_NUM_PKTS);
    CHECK(total_out == CONCURRENT_NUM_PKTS);
  }

  pq_destroy(&q);
}

/* ---- Abort phải đánh thức một consumer đang chặn trong pq_pop ----
 * player_close() dựa vào việc này để không bị treo: decode thread có thể
 * đang ngủ chờ packet, và pq_abort() phải khiến pq_pop() trả về ngay lập
 * tức thay vì chờ COND_WAIT thêm gói tin không bao giờ đến.
 */
typedef struct {
  PacketQueue     *q;
  volatile int32_t entering; /* worker sắp gọi pq_pop */
  volatile int32_t done;     /* pq_pop đã trả về */
  int              ret;
} AbortArg;

static unsigned __stdcall blocked_pop_worker(void *arg) {
  AbortArg *a = (AbortArg *)arg;
  AVPacket *pkt = av_packet_alloc();
  atom_store32(&a->entering, 1); /* báo TRƯỚC khi chặn */
  a->ret = pq_pop(a->q, pkt);    /* hàng rỗng -> phải chặn cho tới khi abort */
  av_packet_free(&pkt);
  atom_store32(&a->done, 1);
  return 0;
}

static void test_abort_wakes_blocked_pop(void) {
  PacketQueue q;
  pq_init(&q, 8); /* rỗng: consumer chắc chắn chặn trong COND_WAIT */

  AbortArg arg = { &q, 0, 0, -99 };
  thread_t consumer;
  int consumer_ok = (thread_create(&consumer, blocked_pop_worker, &arg) == 0);
  CHECK(consumer_ok);

  if (consumer_ok) {
    /* Chờ worker báo là nó sắp chặn. Điều kiện này giải quyết được ngay,
     * khác với cờ done vốn chỉ bật SAU khi abort — đó là lý do vòng chờ cũ
     * luôn chạy hết 1000 vòng Sleep(1) (~11s vì độ hạt timer Windows). */
    for (int i = 0; i < 200 && !atom_load32(&arg.entering); i++)
      Sleep(1);
    CHECK(atom_load32(&arg.entering) == 1);

    Sleep(20); /* nhường thời gian để worker thực sự vào COND_WAIT */

    /* Từ đây, abort đúng bất kể worker đã thực sự vào COND_WAIT hay vẫn
     * đang trên đường tới đó: nếu đã ở COND_WAIT, broadcast đánh thức nó;
     * nếu chưa, nó sẽ thấy cờ abort ngay khi vào pq_pop và không chờ nữa. */
    pq_abort(&q);
    thread_join(consumer);

    CHECK(atom_load32(&arg.done) == 1);
    CHECK(arg.ret == -1);
  }

  pq_destroy(&q);
}

int main(void) {
  test_push_pop_order();
  test_abort_unblocks_pop();
  test_flush_drops_everything();
  test_concurrent_producer_consumer();
  test_abort_wakes_blocked_pop();
  TEST_MAIN_END();
}
