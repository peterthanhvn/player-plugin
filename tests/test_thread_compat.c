#include "test_util.h"
#include "thread_compat.h"

#define NUM_THREADS 4
/* 200000 chứ không phải 10000: đo thực nghiệm trên máy build cho thấy 10000
 * vòng lặp/luồng quá ngắn để lộ race — 4 luồng thường chạy xong trước khi
 * luồng kế được lập lịch chồng lấn thật sự, nên bản sabotage (dùng (*p)++
 * thay atom_inc32) vẫn "pass" một cách giả. 200000 vòng/luồng thì bản
 * sabotage luôn fail rõ ràng (đã kiểm chứng), còn bản atomic vẫn pass ổn
 * định trong <100ms — thời gian không đáng kể so với TIMEOUT 30s của CTest. */
#define ITERATIONS  200000

/* Một producer đơn giản: khoá mutex, đặt cờ, báo cond. */
typedef struct {
  mutex_t mutex;
  cond_t  cond;
  int     ready;
} Ctx;

static unsigned __stdcall handshake_worker(void *arg) {
  Ctx *c = (Ctx *)arg;

  MUTEX_LOCK(&c->mutex);
  c->ready = 1;
  COND_SIGNAL(&c->cond);
  MUTEX_UNLOCK(&c->mutex);
  return 0;
}

static void test_thread_and_cond(void) {
  Ctx c;
  MUTEX_INIT(&c.mutex);
  COND_INIT(&c.cond);
  c.ready = 0;

  thread_t t;
  if (thread_create(&t, handshake_worker, &c) != 0) {
    printf("FAIL %s:%d: thread_create failed\n", __FILE__, __LINE__);
    test_failures++;
    return; /* bail out — nothing will ever signal c.cond below */
  }

  MUTEX_LOCK(&c.mutex);
  while (!c.ready)
    COND_WAIT(&c.cond, &c.mutex);
  MUTEX_UNLOCK(&c.mutex);

  thread_join(t);

  CHECK(c.ready == 1);
}

/* ---- Contention: nhiều thread cùng atom_inc32/atom_dec32 một biến chung ----
 * Một bộ đếm không-atomic (int++) sẽ mất cập nhật dưới tranh chấp thật; các
 * test này chỉ pass nếu atom_inc32/atom_dec32 thực sự nguyên tử.
 */
typedef struct {
  volatile int32_t *counter;
  volatile int32_t *go; /* start gate: workers spin until this becomes 1 */
  int               iterations;
} IncArg;

/* Threads created one-by-one via _beginthreadex can otherwise finish their
 * (short) loop before the next sibling is even created, masking races. The
 * gate lines every worker up so they all hammer the counter at once. */
static void wait_for_go(volatile int32_t *go) {
  while (!atom_load32(go))
    ;
}

static unsigned __stdcall inc_worker(void *arg) {
  IncArg *a = (IncArg *)arg;
  wait_for_go(a->go);
  for (int i = 0; i < a->iterations; i++)
    atom_inc32(a->counter);
  return 0;
}

static unsigned __stdcall inc_dec_worker(void *arg) {
  IncArg *a = (IncArg *)arg;
  wait_for_go(a->go);
  for (int i = 0; i < a->iterations; i++)
    atom_inc32(a->counter);
  for (int i = 0; i < a->iterations; i++)
    atom_dec32(a->counter);
  return 0;
}

static void test_atomic_inc_contention(void) {
  volatile int32_t counter = 0;
  volatile int32_t go      = 0;
  IncArg           arg     = { &counter, &go, ITERATIONS };
  thread_t         threads[NUM_THREADS];
  int              all_ok  = 1;

  for (int i = 0; i < NUM_THREADS; i++) {
    if (thread_create(&threads[i], inc_worker, &arg) != 0) {
      printf("FAIL %s:%d: thread_create failed\n", __FILE__, __LINE__);
      test_failures++;
      threads[i] = NULL; /* thread_join() no-ops on NULL, no dangling wait */
      all_ok = 0;
    }
  }

  atom_store32(&go, 1); /* release everyone at once */

  for (int i = 0; i < NUM_THREADS; i++)
    if (threads[i])
      thread_join(threads[i]);

  if (all_ok)
    CHECK(counter == NUM_THREADS * ITERATIONS);
}

static void test_atomic_inc_dec_contention(void) {
  volatile int32_t counter = 0;
  volatile int32_t go      = 0;
  IncArg           arg     = { &counter, &go, ITERATIONS };
  thread_t         threads[NUM_THREADS];
  int              all_ok  = 1;

  for (int i = 0; i < NUM_THREADS; i++) {
    if (thread_create(&threads[i], inc_dec_worker, &arg) != 0) {
      printf("FAIL %s:%d: thread_create failed\n", __FILE__, __LINE__);
      test_failures++;
      threads[i] = NULL;
      all_ok = 0;
    }
  }

  atom_store32(&go, 1);

  for (int i = 0; i < NUM_THREADS; i++)
    if (threads[i])
      thread_join(threads[i]);

  if (all_ok)
    CHECK(counter == 0);
}

static void test_atomic32(void) {
  volatile int32_t v = 0;

  atom_store32(&v, 5);
  CHECK(atom_load32(&v) == 5);

  CHECK(atom_inc32(&v) == 6);
  CHECK(atom_load32(&v) == 6);

  CHECK(atom_dec32(&v) == 5);
  CHECK(atom_load32(&v) == 5);

  /* Giá trị âm — bắt lỗi nếu implementation lỡ so sánh/ép kiểu unsigned. */
  atom_store32(&v, -1);
  CHECK(atom_load32(&v) == -1);
  CHECK(atom_dec32(&v) == -2);
  CHECK(atom_load32(&v) == -2);
}

static void test_atomic64(void) {
  volatile int64_t v = 0;
  atom_store64(&v, 42);
  CHECK(atom_load64(&v) == 42);
  atom_store64(&v, 0x1FFFFFFFFLL); /* > 32 bit */
  CHECK(atom_load64(&v) == 0x1FFFFFFFFLL);
}

int main(void) {
  test_thread_and_cond();
  test_atomic_inc_contention();
  test_atomic_inc_dec_contention();
  test_atomic32();
  test_atomic64();
  TEST_MAIN_END();
}
