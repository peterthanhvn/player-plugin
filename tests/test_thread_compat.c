#include "test_util.h"
#include "thread_compat.h"

/* Một producer đơn giản: khoá mutex, đặt cờ, báo cond. */
typedef struct {
  mutex_t mutex;
  cond_t  cond;
  int     ready;
  int     counter;
} Ctx;

static unsigned __stdcall worker(void *arg) {
  Ctx *c = (Ctx *)arg;
  for (int i = 0; i < 1000; i++)
    atom_inc32(&c->counter);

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
  c.counter = 0;

  thread_t t;
  CHECK(thread_create(&t, worker, &c) == 0);

  MUTEX_LOCK(&c.mutex);
  while (!c.ready)
    COND_WAIT(&c.cond, &c.mutex);
  MUTEX_UNLOCK(&c.mutex);

  thread_join(t);

  CHECK(c.ready == 1);
  CHECK(c.counter == 1000);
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
  test_atomic64();
  TEST_MAIN_END();
}
