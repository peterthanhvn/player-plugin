#include "decode_scheduler.h"
#include "test_thread.h"
#include <stdio.h>
static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL line %d: %s\n",__LINE__,#x); ++failures; } } while(0)
static volatile int abort_wait;
static volatile long result=99;
TEST_THREAD_FN(worker) {
  (void)arg;
  int r=decode_scheduler_acquire(DECODE_WORK_SOFTWARE,&abort_wait);
  player_atomic_exchange(&result,r);
  if(!r) decode_scheduler_release(DECODE_WORK_SOFTWARE);
  TEST_THREAD_RETURN;
}
int main(void) {
  int active,queued,cap,delay;
  for(int i=0;i<4;++i) CHECK(decode_scheduler_reserve_gpu_slot());
  CHECK(!decode_scheduler_reserve_gpu_slot());
  for(int i=0;i<4;++i) decode_scheduler_release_gpu_slot();
  decode_scheduler_cpu_sample(99,1);
  decode_scheduler_stats(&active,&queued,&cap,&delay);
  CHECK(cap==1 && delay>0);
  volatile int running=0;
  CHECK(!decode_scheduler_acquire(DECODE_WORK_SOFTWARE,&running));
  TestThread h;
  CHECK(test_thread_start(&h,worker,NULL));
  player_sleep_ms(80);
  decode_scheduler_stats(&active,&queued,&cap,&delay);
  CHECK(active==1 && queued==1 && result==99);
  abort_wait=1;
  CHECK(test_thread_join(h,1000));
  CHECK(result==-1);
  decode_scheduler_release(DECODE_WORK_SOFTWARE);
  decode_scheduler_cpu_sample(0,0);
  decode_scheduler_stats(&active,&queued,&cap,&delay);
  CHECK(active==0 && queued==0 && cap==1 && delay==0);
  for(int i=0;i<30;++i) decode_scheduler_cpu_sample(20,1);
  decode_scheduler_stats(&active,&queued,&cap,&delay);
  CHECK(delay==0);
  printf("CPU gate failures=%d\n",failures);
  return failures?1:0;
}
