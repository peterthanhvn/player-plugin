/* Stage one: telemetry only. No automatic backend migration. */
#include "load_monitor.h"
#include "player_private.h"
#include "gpu_probe.h"
#include <windows.h>
static SRWLOCK lock = SRWLOCK_INIT;
static FFPThread *thread;
static volatile LONG stop;
static ULONGLONG ticks(FILETIME t) {
  return ((ULONGLONG)t.dwHighDateTime << 32) | t.dwLowDateTime;
}
static int run(void *arg) {
  (void)arg;
  ULONGLONG last_idle=0, last_total=0, last_process=0;
  unsigned samples=0;
  SYSTEM_INFO si; GetSystemInfo(&si);
  while (!InterlockedCompareExchange(&stop,0,0)) {
    for (int i=0;i<10 && !InterlockedCompareExchange(&stop,0,0);++i)
      av_usleep(100000);
    if (InterlockedCompareExchange(&stop,0,0)) break;
    FILETIME idle,kernel,user,created,ended,pk,pu;
    double cpu=0, process=0; int valid=0;
    if (GetSystemTimes(&idle,&kernel,&user)) {
      ULONGLONG total=ticks(kernel)+ticks(user), id=ticks(idle);
      if (last_total && total>last_total) {
        cpu=100.0*(1.0-(double)(id-last_idle)/(total-last_total)); valid=1;
        if (GetProcessTimes(GetCurrentProcess(),&created,&ended,&pk,&pu)) {
          ULONGLONG current=ticks(pk)+ticks(pu);
          if (last_process) process=100.0*(current-last_process)/(total-last_total);
          last_process=current;
        }
      }
      last_total=total; last_idle=id;
    }
    decode_scheduler_cpu_sample(cpu,valid);
    gpu_probe_poll();
    if (++samples % 5 == 0) {
      int used,waiting,cap,delay;
      int slots,maxslots;
      GpuSample gpu={0};
      decode_scheduler_stats(&used,&waiting,&cap,&delay);
      decode_scheduler_gpu_slots(&slots,&maxslots);
      gpu_probe_get(0,&gpu);
      av_log(NULL,AV_LOG_INFO,
        "[load-control] cpu_valid=%d cpu=%.1f process_cpu=%.1f sw_active=%d waiting=%d concurrency=%d spacing_ms=%d gpu_slots=%d/4 probe=%s decode=%.1f render=%.1f mem=%.0f/%.0f\n",
        valid,cpu,process,used,waiting,cap,delay,slots,
        gpu.valid?"valid":"unknown",gpu.decode_pct,gpu.render_pct,gpu.used_mib,gpu.budget_mib);
    }
  }
  return 0;
}
void load_monitor_start(void) {
  AcquireSRWLockExclusive(&lock);
  if (!thread) {
    InterlockedExchange(&stop,0);
    decode_scheduler_cpu_sample(0,0);
    thread=ffp_thread_create(run,"decode-load",NULL);
  }
  ReleaseSRWLockExclusive(&lock);
}
void load_monitor_stop(void) {
  AcquireSRWLockExclusive(&lock);
  InterlockedExchange(&stop,1);
  FFPThread *old=thread;
  ReleaseSRWLockExclusive(&lock);
  if(old) ffp_thread_wait(old,NULL);
  AcquireSRWLockExclusive(&lock);
  thread=NULL;
  ReleaseSRWLockExclusive(&lock);
  gpu_probe_shutdown();
  decode_scheduler_cpu_sample(0,0);
}
