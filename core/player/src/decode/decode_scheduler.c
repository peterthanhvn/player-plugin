#include "decode_scheduler.h"
#include <windows.h>
#include <math.h>
static SRWLOCK g_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_cond = CONDITION_VARIABLE_INIT;
static int used, waiting, limit = 1, healthy, delay_ms, hardware;
static ULONGLONG next_start, sampled;
static double load;
typedef struct Waiter { struct Waiter *next; } Waiter;
static Waiter *head, *tail;
static void remove_waiter(Waiter *w) {
  Waiter **link=&head, *previous=NULL;
  while (*link && *link!=w) { previous=*link; link=&(*link)->next; }
  if (*link) { *link=w->next; if(tail==w) tail=previous; }
}
void decode_scheduler_cpu_sample(double pct, int valid) {
  SYSTEM_INFO si; GetSystemInfo(&si);
  int ceiling = (int)si.dwNumberOfProcessors / 2;
  if (ceiling < 1) ceiling = 1;
  if (ceiling > 8) ceiling = 8;
  AcquireSRWLockExclusive(&g_lock);
  if (!valid || !isfinite(pct) || pct < 0 || pct > 100) {
    limit = 1; delay_ms = 0; healthy = 0; sampled = 0;
  } else {
    load = sampled ? load * .5 + pct * .5 : pct;
    sampled = GetTickCount64();
    if (load > 85 || pct > 95) {
      limit = (limit + 1) / 2;
      delay_ms += 2; if (delay_ms > 20) delay_ms = 20;
      healthy = 0;
    } else if (load < 65) {
      if (++healthy >= 5) {
        if (delay_ms) --delay_ms;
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
    int stale = !sampled || now - sampled > 3000;
    int cap = stale ? 1 : limit;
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
    SleepConditionVariableSRW(&g_cond, &g_lock, 20, 0);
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
  int accepted = hardware < 4;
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
  if (capacity) *capacity = 4;
  ReleaseSRWLockShared(&g_lock);
}
void decode_scheduler_wake_all(void) {
  AcquireSRWLockExclusive(&g_lock);
  WakeAllConditionVariable(&g_cond);
  ReleaseSRWLockExclusive(&g_lock);
}
