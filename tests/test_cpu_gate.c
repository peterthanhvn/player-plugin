#include "decode_scheduler.h"
#include <windows.h>
#include <stdio.h>
static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL line %d: %s\n",__LINE__,#x); ++failures; } } while(0)
static volatile int abort_wait;
static volatile LONG result=99;
static DWORD WINAPI worker(void *unused) {
  (void)unused;
  int r=decode_scheduler_acquire(DECODE_WORK_SOFTWARE,&abort_wait);
  InterlockedExchange(&result,r);
  if(!r) decode_scheduler_release(DECODE_WORK_SOFTWARE);
  return 0;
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
  HANDLE h=CreateThread(NULL,0,worker,NULL,0,NULL);
  CHECK(h!=NULL);
  Sleep(80);
  decode_scheduler_stats(&active,&queued,&cap,&delay);
  CHECK(active==1 && queued==1 && result==99);
  abort_wait=1;
  CHECK(WaitForSingleObject(h,1000)==WAIT_OBJECT_0);
  CHECK(result==-1); CloseHandle(h);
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
