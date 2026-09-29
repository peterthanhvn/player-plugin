/* Include the implementation to inject a spurious condition-variable wake.
 * GPU/scheduler stubs isolate monitor timing from driver behavior. */
#include "../core/player/src/decode/load_monitor.c"
#include <stdio.h>
static HANDLE tick_event;
static volatile LONG polls;
static ULONGLONG first_tick, second_tick;
void decode_scheduler_cpu_sample(double pct,int valid) {(void)pct;(void)valid;}
void decode_scheduler_stats(int*a,int*b,int*c,int*d){*a=*b=*c=*d=0;}
void decode_scheduler_gpu_slots(int*a,int*b){*a=0;*b=4;}
int gpu_probe_get(int adapter,GpuSample*out){(void)adapter;memset(out,0,sizeof(*out));return 0;}
void gpu_probe_shutdown(void){}
void backend_governor_sample(int a,const GpuSample*s,int64_t n){(void)a;(void)s;(void)n;}
void backend_governor_reset(void){}
void gpu_probe_poll(void) {
  LONG n=InterlockedIncrement(&polls);
  if(n==1) {first_tick=GetTickCount64();Sleep(1200);}
  if(n==2) {second_tick=GetTickCount64();SetEvent(tick_event);}
}
int main(void) {
  tick_event=CreateEventW(NULL,FALSE,FALSE,NULL);
  if(!tick_event)return 1;
  load_monitor_start();
  Sleep(100);
  AcquireSRWLockExclusive(&wait_lock);
  WakeAllConditionVariable(&wake);
  ReleaseSRWLockExclusive(&wait_lock);
  Sleep(100);
  if(polls!=0){puts("spurious wake sampled early");return 1;}
  ULONGLONG t=GetTickCount64();
  load_monitor_stop();
  if(GetTickCount64()-t>500){puts("stop did not interrupt wait");return 1;}
  load_monitor_stop(); /* idempotent */
  load_monitor_start();
  if(WaitForSingleObject(tick_event,6000)!=WAIT_OBJECT_0){puts("sampling timeout");return 1;}
  load_monitor_stop();
  ULONGLONG gap=second_tick-first_tick;
  printf("slow-probe tick gap=%llu ms (expected about 2000)\n",gap);
  CloseHandle(tick_event);
  if(gap<1800 || gap>2600){puts("deadline cadence/skip failed");return 1;}
  puts("monitor wait tests PASS");
  return 0;
}
