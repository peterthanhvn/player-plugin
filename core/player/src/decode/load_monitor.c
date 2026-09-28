/* Stage one: telemetry only. No automatic backend migration. */
#include "load_monitor.h"
#include "player_private.h"
#include "gpu_probe.h"
#include <windows.h>
/* Lifecycle serialization is separate from the worker's wait predicate. */
static SRWLOCK lifecycle_lock = SRWLOCK_INIT;
static SRWLOCK wait_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE wake = CONDITION_VARIABLE_INIT;
static FFPThread *thread;
static int stop = 1; /* protected by wait_lock */
#define SAMPLE_INTERVAL_MS 1000ULL
static ULONGLONG ticks(FILETIME t) {
  return ((ULONGLONG)t.dwHighDateTime << 32) | t.dwLowDateTime;
}
static int run(void *arg) {
  (void)arg;
  ULONGLONG last_idle=0, last_total=0, last_process=0;
  unsigned samples=0;
  ULONGLONG deadline = GetTickCount64() + SAMPLE_INTERVAL_MS;
  AcquireSRWLockExclusive(&wait_lock);
  while (!stop) {
    ULONGLONG now = GetTickCount64();
    while (!stop && now < deadline) {
      SleepConditionVariableSRW(&wake, &wait_lock, (DWORD)(deadline - now), 0);
      now = GetTickCount64(); /* recheck after timeout or spurious wake */
    }
    if (stop) break;
    ReleaseSRWLockExclusive(&wait_lock);
    /* Never hold the wait lock across CPU, PDH, DXGI or logging calls. */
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
    AcquireSRWLockExclusive(&wait_lock);
    now = GetTickCount64();
    /* Advance on the original cadence, skipping every expired deadline. */
    deadline += ((now - deadline) / SAMPLE_INTERVAL_MS + 1) * SAMPLE_INTERVAL_MS;
  }
  ReleaseSRWLockExclusive(&wait_lock);
  return 0;
}
void load_monitor_start(void) {
  AcquireSRWLockExclusive(&lifecycle_lock);
  if (!thread) {
    AcquireSRWLockExclusive(&wait_lock);
    stop = 0;
    decode_scheduler_cpu_sample(0,0);
    thread = ffp_thread_create(run,"decode-load",NULL);
    if (!thread) stop = 1;
    ReleaseSRWLockExclusive(&wait_lock);
  }
  ReleaseSRWLockExclusive(&lifecycle_lock);
}
void load_monitor_stop(void) {
  AcquireSRWLockExclusive(&lifecycle_lock);
  AcquireSRWLockExclusive(&wait_lock);
  stop = 1;
  WakeAllConditionVariable(&wake);
  ReleaseSRWLockExclusive(&wait_lock);
  /* Worker never takes lifecycle_lock; concurrent starts/stops wait here. */
  if (thread) ffp_thread_wait(thread,NULL);
  thread = NULL;
  gpu_probe_shutdown();
  decode_scheduler_cpu_sample(0,0);
  ReleaseSRWLockExclusive(&lifecycle_lock);
}
