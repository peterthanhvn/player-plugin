#include "decode_scheduler.h"
#include "load_control_config.h"
#include <windows.h>
#include <math.h>
static SRWLOCK g_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_cond = CONDITION_VARIABLE_INIT;
static int used, waiting, limit = CPU_GATE_MIN_CONCURRENCY, healthy, delay_ms, hardware;
static ULONGLONG next_start, sampled;
static double load;
static int gpu_open_paused;
static __declspec(thread) int runtime_gpu_permission;
void decode_scheduler_runtime_gpu_permission(int enabled) {
  runtime_gpu_permission = enabled;
}
void decode_scheduler_pause_gpu_open(int paused) {
  AcquireSRWLockExclusive(&g_lock);
  gpu_open_paused = paused;
  ReleaseSRWLockExclusive(&g_lock);
}
typedef struct Waiter { struct Waiter *next; } Waiter;
static Waiter *head, *tail;
static void remove_waiter(Waiter *w) {
  Waiter **link=&head, *previous=NULL;
  while (*link && *link!=w) { previous=*link; link=&(*link)->next; }
  if (*link) { *link=w->next; if(tail==w) tail=previous; }
}
void decode_scheduler_cpu_sample(double pct, int valid) {
  SYSTEM_INFO si; GetSystemInfo(&si);
  int ceiling = (int)si.dwNumberOfProcessors / CPU_GATE_LOGICAL_CPU_DIVISOR;
  if (ceiling < CPU_GATE_MIN_CONCURRENCY) ceiling = CPU_GATE_MIN_CONCURRENCY;
  if (ceiling > CPU_GATE_MAX_CONCURRENCY) ceiling = CPU_GATE_MAX_CONCURRENCY;
  AcquireSRWLockExclusive(&g_lock);
  if (!valid || !isfinite(pct) || pct < 0 || pct > 100) {
    limit = CPU_GATE_MIN_CONCURRENCY; delay_ms = 0; healthy = 0; sampled = 0;
  } else {
    load = sampled ? load * (1.0-CPU_GATE_EMA_ALPHA) + pct * CPU_GATE_EMA_ALPHA : pct;
    sampled = GetTickCount64();
    if (load > CPU_GATE_HIGH_EMA_PCT || pct > CPU_GATE_HIGH_INSTANT_PCT) {
      limit = (limit + CPU_GATE_REDUCE_DIVISOR - 1) / CPU_GATE_REDUCE_DIVISOR;
      if (limit < CPU_GATE_MIN_CONCURRENCY) limit = CPU_GATE_MIN_CONCURRENCY;
      delay_ms += CPU_GATE_SPACING_STEP_MS;
      if (delay_ms > CPU_GATE_SPACING_MAX_MS) delay_ms = CPU_GATE_SPACING_MAX_MS;
      healthy = 0;
    } else if (load < CPU_GATE_LOW_EMA_PCT) {
      if (++healthy >= CPU_GATE_RECOVERY_SAMPLES) {
        if (delay_ms) {
          delay_ms -= CPU_GATE_SPACING_RECOVERY_MS;
          if (delay_ms < 0) delay_ms = 0;
        }
        else if (waiting && limit < ceiling) ++limit;
        healthy = 0;
      }
    } else healthy = 0;
  }
  WakeAllConditionVariable(&g_cond);
  ReleaseSRWLockExclusive(&g_lock);
}
void decode_scheduler_stats(int *active, int *queued, int *cap, int *delay) {
  AcquireSRWLockShared(&g_lock);
  *active = used; *queued = waiting; *cap = limit; *delay = delay_ms;
  ReleaseSRWLockShared(&g_lock);
}
int decode_scheduler_acquire(DecodeWorkClass kind,
                             const volatile int *abort_request) {
  if (kind == DECODE_WORK_HARDWARE) return *abort_request ? -1 : 0;
  AcquireSRWLockExclusive(&g_lock);
  Waiter mine={0};
  if(tail) tail->next=&mine; else head=&mine;
  tail=&mine;
  ++waiting;
  for (;;) {
    ULONGLONG now = GetTickCount64();
    int stale = !sampled || now - sampled > CPU_SAMPLE_MAX_AGE_MS;
    int cap = stale ? CPU_GATE_MIN_CONCURRENCY : limit;
    if (*abort_request) {
      remove_waiter(&mine); --waiting; WakeAllConditionVariable(&g_cond);
      ReleaseSRWLockExclusive(&g_lock); return -1;
    }
    if (head == &mine && used < cap && now >= next_start) {
      remove_waiter(&mine); ++used; --waiting;
      next_start = now + (stale ? 0 : delay_ms);
      WakeAllConditionVariable(&g_cond);
      ReleaseSRWLockExclusive(&g_lock); return 0;
    }
    /* Timed waits also handle abort and telemetry loss without a producer. */
    SleepConditionVariableSRW(&g_cond, &g_lock, CPU_GATE_ABORT_POLL_MS, 0);
  }
}
void decode_scheduler_release(DecodeWorkClass kind) {
  if (kind == DECODE_WORK_HARDWARE) return;
  AcquireSRWLockExclusive(&g_lock);
  if (used > 0) --used;
  WakeAllConditionVariable(&g_cond);
  ReleaseSRWLockExclusive(&g_lock);
}
int decode_scheduler_reserve_gpu_slot(void) {
  AcquireSRWLockExclusive(&g_lock);
  int accepted = runtime_gpu_permission == 1 ||
      (hardware < GPU_INITIAL_STREAM_LIMIT && (runtime_gpu_permission == 2 || !gpu_open_paused));
  runtime_gpu_permission = 0;
  if (accepted) ++hardware;
  ReleaseSRWLockExclusive(&g_lock);
  return accepted;
}
void decode_scheduler_release_gpu_slot(void) {
  AcquireSRWLockExclusive(&g_lock);
  if (hardware > 0) --hardware;
  ReleaseSRWLockExclusive(&g_lock);
}
void decode_scheduler_gpu_slots(int *reserved, int *capacity) {
  AcquireSRWLockShared(&g_lock);
  if (reserved) *reserved = hardware;
  if (capacity) *capacity = GPU_INITIAL_STREAM_LIMIT;
  ReleaseSRWLockShared(&g_lock);
}
void decode_scheduler_wake_all(void) {
  AcquireSRWLockExclusive(&g_lock);
  WakeAllConditionVariable(&g_cond);
  ReleaseSRWLockExclusive(&g_lock);
}
