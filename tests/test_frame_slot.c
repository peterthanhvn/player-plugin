#include "test_util.h"
#include "frame_slot.h"

#include <libavutil/frame.h>
#include <string.h>

/* AVFrame YUV420P 64x64 với plane Y tô toàn giá trị `tag`. */
static AVFrame *make_frame(uint8_t tag) {
  AVFrame *f = av_frame_alloc();
  f->format = AV_PIX_FMT_YUV420P;
  f->width  = 64;
  f->height = 64;
  av_frame_get_buffer(f, 32);
  memset(f->data[0], tag, (size_t)f->linesize[0] * f->height);
  return f;
}

static void test_publish_then_acquire(void) {
  FrameSlot s;
  frame_slot_init(&s);

  CHECK(frame_slot_seq(&s) == 0);

  PlayerFrame *got = NULL;
  CHECK(frame_slot_acquire(&s, 0, &got) == 0); /* chưa có frame nào */
  CHECK(got == NULL);

  AVFrame *src = make_frame(0xAB);
  CHECK(frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED) == 0);
  av_frame_free(&src); /* slot đã giữ ref riêng */

  CHECK(frame_slot_seq(&s) == 1);
  CHECK(frame_slot_acquire(&s, 0, &got) == 1);
  CHECK(got != NULL);

  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.width == 64);
  CHECK(info.height == 64);
  CHECK(info.format == PLAYER_PIX_I420);
  CHECK(info.range == PLAYER_RANGE_LIMITED);
  CHECK(info.seq == 1);
  CHECK(info.plane[0] != NULL);
  CHECK(info.linesize[0] >= 64);
  CHECK(info.plane[0][0] == 0xAB);

  player_frame_release(got);
  frame_slot_destroy(&s);
}

static void test_acquire_skips_stale_seq(void) {
  FrameSlot s;
  frame_slot_init(&s);

  AVFrame *src = make_frame(0x11);
  frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
  av_frame_free(&src);

  PlayerFrame *got = NULL;
  CHECK(frame_slot_acquire(&s, 1, &got) == 0); /* đã thấy seq 1 rồi */
  CHECK(got == NULL);

  src = make_frame(0x22);
  frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
  av_frame_free(&src);

  CHECK(frame_slot_acquire(&s, 1, &got) == 1); /* seq 2 là mới */
  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.seq == 2);
  CHECK(info.plane[0][0] == 0x22);

  player_frame_release(got);
  frame_slot_destroy(&s);
}

/* Quy tắc 1 của spec: frame phải sống sót sau khi slot bị hủy. */
static void test_frame_outlives_slot(void) {
  FrameSlot s;
  frame_slot_init(&s);

  AVFrame *src = make_frame(0x5C);
  frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
  av_frame_free(&src);

  PlayerFrame *got = NULL;
  CHECK(frame_slot_acquire(&s, 0, &got) == 1);

  frame_slot_destroy(&s); /* mô phỏng player_destroy khi consumer còn cầm frame */

  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.plane[0][0] == 0x5C); /* dữ liệu vẫn đọc được */

  player_frame_release(got); /* không được crash, không rò rỉ */
}

static void test_nv12_reports_two_planes(void) {
  FrameSlot s;
  frame_slot_init(&s);

  AVFrame *f = av_frame_alloc();
  f->format = AV_PIX_FMT_NV12;
  f->width = 32;
  f->height = 32;
  av_frame_get_buffer(f, 32);
  frame_slot_publish(&s, f, PLAYER_PIX_NV12, PLAYER_RANGE_LIMITED);
  av_frame_free(&f);

  PlayerFrame *got = NULL;
  frame_slot_acquire(&s, 0, &got);

  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.plane[0] != NULL);
  CHECK(info.plane[1] != NULL);
  CHECK(info.plane[2] == NULL); /* plane thứ 3 phải rỗng với NV12 */

  player_frame_release(got);
  frame_slot_destroy(&s);
}

/* ============================================================================
 * Concurrency — bốn test trên đều đơn luồng, không hề chạm nhánh tranh chấp
 * thật giữa publish và acquire, nên không thể bắt được lỗi refcount hay
 * use-after-free mà đơn vị này tồn tại để ngăn. Các test dưới đây cho publish
 * và acquire chạy thật sự song song trên nhiều luồng.
 * ============================================================================
 */

#include "thread_compat.h"

#define GATE_SPIN(go) do { } while (!atom_load32((go)))

/* ---- 1) Publisher đua với nhiều consumer ----
 * Một luồng publish liên tục, vài luồng consumer liên tục acquire → đọc toàn
 * bộ plane Y → release. Mỗi frame được tô một giá trị (tag) duy nhất; nếu
 * refcount có bug (frame bị free trong khi consumer còn đọc), consumer hoặc
 * sẽ crash hoặc sẽ đọc được byte không đồng nhất với tag ban đầu (dữ liệu bị
 * "xé" giữa hai frame khác nhau do vùng nhớ đã bị tái sử dụng).
 */
#define PUB_ACQ_PUBLISH_COUNT  4000
#define PUB_ACQ_CONSUMERS      3
#define PUB_ACQ_CONSUMER_ITERS 20000

typedef struct {
  FrameSlot        *s;
  volatile int32_t *go;
  int               count;
} PubArg;

static unsigned __stdcall pub_worker(void *arg) {
  PubArg *a = (PubArg *)arg;
  GATE_SPIN(a->go);
  for (int i = 0; i < a->count; i++) {
    AVFrame *f = make_frame((uint8_t)(i & 0xFF));
    frame_slot_publish(a->s, f, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
    av_frame_free(&f); /* slot đã giữ ref riêng, giống các test đơn luồng ở trên */
  }
  return 0;
}

typedef struct {
  FrameSlot        *s;
  volatile int32_t *go;
  int               iters;
  int               acquired;  /* số lần acquire thành công */
  int               consistent; /* 1 nếu MỌI frame đọc được đều đồng nhất */
} ConsArg;

static unsigned __stdcall cons_worker(void *arg) {
  ConsArg *a = (ConsArg *)arg;
  a->acquired   = 0;
  a->consistent = 1;
  uint64_t last_seq = 0;

  GATE_SPIN(a->go);

  for (int i = 0; i < a->iters; i++) {
    PlayerFrame *got = NULL;
    if (!frame_slot_acquire(a->s, last_seq, &got))
      continue;

    PlayerFrameInfo info;
    player_frame_info(got, &info);
    last_seq = info.seq;
    a->acquired++;

    uint8_t tag = info.plane[0][0];
    for (int y = 0; y < info.height; y++) {
      const uint8_t *row = info.plane[0] + (size_t)y * info.linesize[0];
      for (int x = 0; x < info.width; x++) {
        if (row[x] != tag) {
          a->consistent = 0;
          y = info.height; /* thoát cả hai vòng */
          break;
        }
      }
    }

    player_frame_release(got);
  }
  return 0;
}

static void test_concurrent_publish_and_acquire(void) {
  FrameSlot s;
  frame_slot_init(&s);

  volatile int32_t go = 0;
  PubArg  pub_arg = { &s, &go, PUB_ACQ_PUBLISH_COUNT };
  ConsArg cons_args[PUB_ACQ_CONSUMERS];
  thread_t pub_thread;
  thread_t cons_threads[PUB_ACQ_CONSUMERS];

  int pub_ok = (thread_create(&pub_thread, pub_worker, &pub_arg) == 0);
  CHECK(pub_ok);

  int cons_ok[PUB_ACQ_CONSUMERS];
  for (int i = 0; i < PUB_ACQ_CONSUMERS; i++) {
    cons_args[i].s = &s;
    cons_args[i].go = &go;
    cons_args[i].iters = PUB_ACQ_CONSUMER_ITERS;
    cons_ok[i] = (thread_create(&cons_threads[i], cons_worker, &cons_args[i]) == 0);
    CHECK(cons_ok[i]);
    if (!cons_ok[i])
      cons_threads[i] = NULL;
  }

  atom_store32(&go, 1); /* thả toàn bộ publisher + consumer chạy cùng lúc */

  if (pub_ok)
    thread_join(pub_thread);

  int total_acquired = 0;
  for (int i = 0; i < PUB_ACQ_CONSUMERS; i++) {
    if (cons_ok[i]) {
      thread_join(cons_threads[i]);
      CHECK(cons_args[i].consistent); /* không có frame nào bị đọc "xé" */
      total_acquired += cons_args[i].acquired;
    }
  }

  if (pub_ok) {
    CHECK(frame_slot_seq(&s) == PUB_ACQ_PUBLISH_COUNT);
    CHECK(total_acquired > 0); /* nếu bằng 0, test không thực sự đua với gì cả */

    /* "Không rò rỉ": không thể đếm tổng số PlayerFrame đã alloc/free từ đây mà
     * không đọc vùng nhớ đã free (undefined behaviour) hoặc thêm móc đo đếm
     * vào frame_slot.c chỉ để phục vụ test (xem ghi chú ở báo cáo). Điều có
     * thể kiểm chứng trung thực: sau khi mọi consumer đã release hết, frame
     * còn sống (frame mới nhất) phải có đúng 1 ref — ref của slot. Nếu > 1,
     * một consumer nào đó đã quên release. */
    CHECK(atom_load32(&s.latest->refcount) == 1);
  }

  frame_slot_destroy(&s);
}

/* ---- 2) Bất biến cốt lõi: consumer giữ ref trong khi frame_slot_destroy
 * chạy song song, rồi release sau đó ----
 * Đây chính là kịch bản C++ layer đóng stream ở thread pool trong khi render
 * thread đang cầm PlayerFrame để upload GPU texture. Test dưới bắt các
 * holder-thread giữ ref TRƯỚC (acquire xong rồi mới thả cổng "go"), rồi để
 * chúng đọc pixel liên tục trong khi main thread gọi frame_slot_destroy ngay
 * lập tức — không có đồng bộ nào khác giữa hai bên ngoài cổng "go" chung, nên
 * việc đọc và destroy thực sự chồng lấn theo lịch trình hệ điều hành.
 */
#define OUTLIVE_HOLDERS    4
#define OUTLIVE_READ_ITERS 20000
#define OUTLIVE_TAG        0x7A

typedef struct {
  PlayerFrame      *frame;
  volatile int32_t *go;
  int               iters;
  int               ok; /* 1 nếu MỌI lần đọc trong vòng lặp đều thấy đúng tag */
} HolderArg;

static unsigned __stdcall holder_worker(void *arg) {
  HolderArg *a = (HolderArg *)arg;
  a->ok = 1;

  GATE_SPIN(a->go);

  for (int i = 0; i < a->iters; i++) {
    PlayerFrameInfo info;
    player_frame_info(a->frame, &info); /* đọc trong khi slot có thể đang bị destroy */
    if (info.plane[0][0] != OUTLIVE_TAG)
      a->ok = 0;
  }

  player_frame_release(a->frame);
  return 0;
}

static void test_frame_outlives_slot_concurrent_destroy(void) {
  FrameSlot s;
  frame_slot_init(&s);

  AVFrame *src = make_frame(OUTLIVE_TAG);
  CHECK(frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED) == 0);
  av_frame_free(&src);

  volatile int32_t go = 0;
  HolderArg args[OUTLIVE_HOLDERS];
  thread_t  threads[OUTLIVE_HOLDERS];

  for (int i = 0; i < OUTLIVE_HOLDERS; i++) {
    PlayerFrame *got = NULL;
    /* Mọi holder giữ ref TRƯỚC khi go được thả — khớp với bất biến đã công bố
     * (frame_slot_acquire song song với frame_slot_destroy không nằm trong
     * cam kết của module này, xem core/frame_slot.h). */
    CHECK(frame_slot_acquire(&s, 0, &got) == 1);
    args[i].frame = got;
    args[i].go    = &go;
    args[i].iters = OUTLIVE_READ_ITERS;
    args[i].ok    = 0;
    if (thread_create(&threads[i], holder_worker, &args[i]) != 0) {
      CHECK(0); /* thread_create không nên thất bại trong test này */
      threads[i] = NULL;
      player_frame_release(got); /* tránh rò rỉ nếu tạo thread thất bại */
    }
  }

  atom_store32(&go, 1);       /* thả holder threads bắt đầu đọc... */
  frame_slot_destroy(&s);      /* ...và hủy slot ngay lập tức, không chờ chúng */

  for (int i = 0; i < OUTLIVE_HOLDERS; i++)
    if (threads[i])
      thread_join(threads[i]);

  for (int i = 0; i < OUTLIVE_HOLDERS; i++)
    CHECK(args[i].ok);
}

/* ---- 3) Câu hỏi "seq consistency" nêu trong task ----
 * frame_slot_publish ghi s->latest RỒI MỚI atom_store64(&s->seq, ...) trong
 * lúc giữ mutex; frame_slot_seq() đọc s->seq không khoá. Nếu thứ tự/rào bộ
 * nhớ sai, một reader có thể quan sát frame_slot_seq() == N nhưng
 * frame_slot_acquire(s, N-1, ...) lại trả 0 (tức là "thấy" một seq mà chưa
 * chắc đã acquire được) — đúng là điều task yêu cầu suy xét. Test này cho một
 * publisher chạy thật và vài reader kiểm tra bất biến đó hàng chục nghìn lần
 * dưới tranh chấp thật, thay vì chỉ suy luận trên giấy.
 */
#define SEQ_PUBLISH_COUNT 3000
#define SEQ_READERS       3
#define SEQ_READER_ITERS  20000

typedef struct {
  FrameSlot        *s;
  volatile int32_t *go;
  int               count;
} SeqPubArg;

static unsigned __stdcall seq_pub_worker(void *arg) {
  SeqPubArg *a = (SeqPubArg *)arg;
  GATE_SPIN(a->go);
  for (int i = 0; i < a->count; i++) {
    AVFrame *f = make_frame((uint8_t)(i & 0xFF));
    frame_slot_publish(a->s, f, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
    av_frame_free(&f);
  }
  return 0;
}

typedef struct {
  FrameSlot        *s;
  volatile int32_t *go;
  int               iters;
  int               checked;   /* số lần thực sự quan sát seq > 0 và kiểm tra */
  int               violation; /* 1 nếu bắt được vi phạm bất biến seq/acquire */
} SeqReaderArg;

static unsigned __stdcall seq_reader_worker(void *arg) {
  SeqReaderArg *a = (SeqReaderArg *)arg;
  a->checked   = 0;
  a->violation = 0;

  GATE_SPIN(a->go);

  for (int i = 0; i < a->iters; i++) {
    uint64_t observed = frame_slot_seq(a->s);
    if (observed == 0)
      continue;

    PlayerFrame *got = NULL;
    int r = frame_slot_acquire(a->s, observed - 1, &got);
    a->checked++;
    if (!r) {
      a->violation = 1; /* thấy seq observed, nhưng acquire(observed-1) trả 0 */
    } else {
      player_frame_release(got);
    }
  }
  return 0;
}

static void test_seq_observation_implies_acquirable(void) {
  FrameSlot s;
  frame_slot_init(&s);

  volatile int32_t go = 0;
  SeqPubArg    pub_arg = { &s, &go, SEQ_PUBLISH_COUNT };
  SeqReaderArg rd_args[SEQ_READERS];
  thread_t     pub_thread;
  thread_t     rd_threads[SEQ_READERS];

  int pub_ok = (thread_create(&pub_thread, seq_pub_worker, &pub_arg) == 0);
  CHECK(pub_ok);

  int rd_ok[SEQ_READERS];
  for (int i = 0; i < SEQ_READERS; i++) {
    rd_args[i].s = &s;
    rd_args[i].go = &go;
    rd_args[i].iters = SEQ_READER_ITERS;
    rd_ok[i] = (thread_create(&rd_threads[i], seq_reader_worker, &rd_args[i]) == 0);
    CHECK(rd_ok[i]);
    if (!rd_ok[i])
      rd_threads[i] = NULL;
  }

  atom_store32(&go, 1);

  if (pub_ok)
    thread_join(pub_thread);

  int total_checked = 0;
  for (int i = 0; i < SEQ_READERS; i++) {
    if (rd_ok[i]) {
      thread_join(rd_threads[i]);
      CHECK(rd_args[i].violation == 0);
      total_checked += rd_args[i].checked;
    }
  }
  CHECK(total_checked > 0); /* nếu bằng 0, test này không thực sự thử gì cả */

  frame_slot_destroy(&s);
}

int main(void) {
  test_publish_then_acquire();
  test_acquire_skips_stale_seq();
  test_frame_outlives_slot();
  test_nv12_reports_two_planes();
  test_concurrent_publish_and_acquire();
  test_frame_outlives_slot_concurrent_destroy();
  test_seq_observation_implies_acquirable();
  TEST_MAIN_END();
}
