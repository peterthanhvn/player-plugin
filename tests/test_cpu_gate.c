/* CPU software-decode gate (decode_scheduler) and its 1 s sampler.
 * The concurrency limit stays in [CPU_GATE_MIN_CONCURRENCY, ceiling] with
 * ceiling = clamp(cpus / CPU_GATE_LOGICAL_CPU_DIVISOR, MIN, MAX). */
#include "decode_scheduler.h"
#include "cpu_sampler.h"
#include "load_control_config.h"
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
static int active,queued,cap,delay,fresh;
static void stats(void) { decode_scheduler_stats(&active,&queued,&cap,&delay,&fresh); }
static void hold(int n) {
  static volatile int running;
  for(int i=0;i<n;++i) CHECK(!decode_scheduler_acquire(DECODE_WORK_SOFTWARE,&running));
}
static void unhold(int n) { for(int i=0;i<n;++i) decode_scheduler_release(DECODE_WORK_SOFTWARE); }
static int wait_result(int ms) {
  for(int t=0;t<ms && player_atomic_load(&result)==99;t+=10) player_sleep_ms(10);
  return (int)player_atomic_load(&result);
}
static int wait_fresh(int ms) {
  int64_t t=player_tick_ms();
  do { player_sleep_ms(20); stats(); } while(!fresh && player_tick_ms()-t<ms);
  return fresh;
}
/* The sampler is the gate's only producer: within 3 s of a start the gate
 * holds a non-stale sample; a stop interrupts the 1 s wait and drops it. */
static void sampler_feeds_gate(void) {
  decode_scheduler_cpu_sample(0,0);
  stats();
  CHECK(!fresh);
  cpu_sampler_start();
  cpu_sampler_start(); /* idempotent */
  CHECK(wait_fresh(3000));
  int64_t t=player_tick_ms();
  cpu_sampler_stop();
  CHECK(player_tick_ms()-t<500);
  stats();
  CHECK(!fresh && cap==CPU_GATE_MIN_CONCURRENCY && delay==0);
  cpu_sampler_stop(); /* idempotent */
  cpu_sampler_start(); /* restartable after a stop (player re-init) */
  CHECK(wait_fresh(3000));
  cpu_sampler_stop();
}
int main(void) {
  const int min=CPU_GATE_MIN_CONCURRENCY;
  int ceiling=player_cpu_count()/CPU_GATE_LOGICAL_CPU_DIVISOR;
  if(ceiling<min) ceiling=min;
  if(ceiling>CPU_GATE_MAX_CONCURRENCY) ceiling=CPU_GATE_MAX_CONCURRENCY;

  /* No sample yet: minimum concurrency, no spacing, stale. */
  stats();
  CHECK(!fresh && cap==min && delay==0);

  /* With every slot held, the next software decode queues; abort ends it. */
  decode_scheduler_cpu_sample(20,1); /* healthy sample 1 */
  stats();
  CHECK(fresh && cap==min && delay==0);
  hold(min);
  TestThread h;
  CHECK(test_thread_start(&h,worker,NULL));
  player_sleep_ms(80);
  stats();
  CHECK(active==min && queued==1 && result==99);
  abort_wait=1;
  CHECK(test_thread_join(h,1000));
  CHECK(result==-1);
  stats();
  CHECK(queued==0);
  abort_wait=0;

  /* Growth: every CPU_GATE_RECOVERY_SAMPLES healthy samples with a waiter
   * raise the limit by one, up to the ceiling. Sample 1 was above. */
  int before=min;
  player_atomic_exchange(&result,99);
  CHECK(test_thread_start(&h,worker,NULL));
  player_sleep_ms(80);
  for(int i=0;i<CPU_GATE_RECOVERY_SAMPLES-2;++i) decode_scheduler_cpu_sample(20,1);
  stats();
  CHECK(cap==min && queued==1 && result==99); /* one sample short */
  decode_scheduler_cpu_sample(20,1);
  stats();
  if(ceiling>min) {
    CHECK(cap==min+1);
    CHECK(wait_result(1000)==0); /* the waiter got the new slot */
    before=min+1;
  } else {
    CHECK(cap==min); /* this machine is already at the ceiling */
    abort_wait=1;
  }
  CHECK(test_thread_join(h,1000));
  abort_wait=0;
  unhold(min);

  /* Overload (99 %): the limit halves, rounded up, but never below the
   * minimum; starts get one spacing step. */
  decode_scheduler_cpu_sample(99,1);
  stats();
  int expect=(before+CPU_GATE_REDUCE_DIVISOR-1)/CPU_GATE_REDUCE_DIVISOR;
  if(expect<min) expect=min;
  CHECK(cap==expect && cap==min);
  if(before>min) CHECK(cap<before);
  CHECK(delay==CPU_GATE_SPACING_STEP_MS);
  CHECK(active==0 && queued==0);

  /* Recovery: every CPU_GATE_RECOVERY_SAMPLES healthy samples remove one
   * spacing unit; with no waiter the limit stays put. */
  const int samples=CPU_GATE_RECOVERY_SAMPLES*CPU_GATE_SPACING_STEP_MS/CPU_GATE_SPACING_RECOVERY_MS;
  for(int i=0;i<samples-1;++i) decode_scheduler_cpu_sample(20,1);
  stats();
  CHECK(delay>0);
  decode_scheduler_cpu_sample(20,1);
  stats();
  CHECK(delay==0 && cap==min);
  for(int i=0;i<30;++i) decode_scheduler_cpu_sample(20,1);
  stats();
  CHECK(delay==0 && cap==min);

  /* An invalid sample resets to the minimum with no spacing and goes stale. */
  decode_scheduler_cpu_sample(99,1);
  decode_scheduler_cpu_sample(0,0);
  stats();
  CHECK(active==0 && queued==0 && cap==min && delay==0 && !fresh);

  sampler_feeds_gate();
  printf("CPU gate failures=%d\n",failures);
  return failures?1:0;
}
