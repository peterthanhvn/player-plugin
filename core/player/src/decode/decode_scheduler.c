#include "decode_scheduler.h"
#include "load_control_config.h"
#include "player_sync.h"
#include <math.h>
static PlayerLock g_lock = PLAYER_LOCK_INIT;
static PlayerCond g_cond = PLAYER_COND_INIT;
static int used, waiting, limit = CPU_GATE_MIN_CONCURRENCY, healthy, delay_ms;
static int64_t next_start, sampled;
static double load;
typedef struct Waiter { struct Waiter *next; } Waiter;
static Waiter *head, *tail;
static void remove_waiter(Waiter *w) {
  Waiter **link=&head, *previous=NULL;
  while (*link && *link!=w) { previous=*link; link=&(*link)->next; }
  if (*link) { *link=w->next; if(tail==w) tail=previous; }
}
void decode_scheduler_cpu_sample(double pct, int valid) {
  int ceiling = player_cpu_count() / CPU_GATE_LOGICAL_CPU_DIVISOR;
  if (ceiling < CPU_GATE_MIN_CONCURRENCY) ceiling = CPU_GATE_MIN_CONCURRENCY;
  if (ceiling > CPU_GATE_MAX_CONCURRENCY) ceiling = CPU_GATE_MAX_CONCURRENCY;
  player_lock(&g_lock);
  if (!valid || !isfinite(pct) || pct < 0 || pct > 100) {
    limit = CPU_GATE_MIN_CONCURRENCY; delay_ms = 0; healthy = 0; sampled = 0;
  } else {
    load = sampled ? load * (1.0-CPU_GATE_EMA_ALPHA) + pct * CPU_GATE_EMA_ALPHA : pct;
    sampled = player_tick_ms();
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
  player_cond_wake_all(&g_cond);
  player_unlock(&g_lock);
}
void decode_scheduler_stats(int *active, int *queued, int *cap, int *delay,
                            int *fresh) {
  player_lock_shared(&g_lock);
  *active = used; *queued = waiting; *cap = limit; *delay = delay_ms;
  if (fresh)
    *fresh = sampled && player_tick_ms() - sampled <= CPU_SAMPLE_MAX_AGE_MS;
  player_unlock_shared(&g_lock);
}
int decode_scheduler_acquire(DecodeWorkClass kind,
                             const volatile int *abort_request) {
  if (kind == DECODE_WORK_HARDWARE) return *abort_request ? -1 : 0;
  player_lock(&g_lock);
  Waiter mine={0};
  if(tail) tail->next=&mine; else head=&mine;
  tail=&mine;
  ++waiting;
  for (;;) {
    int64_t now = player_tick_ms();
    int stale = !sampled || now - sampled > CPU_SAMPLE_MAX_AGE_MS;
    int cap = stale ? CPU_GATE_MIN_CONCURRENCY : limit;
    if (*abort_request) {
      remove_waiter(&mine); --waiting; player_cond_wake_all(&g_cond);
      player_unlock(&g_lock); return -1;
    }
    if (head == &mine && used < cap && now >= next_start) {
      remove_waiter(&mine); ++used; --waiting;
      next_start = now + (stale ? 0 : delay_ms);
      player_cond_wake_all(&g_cond);
      player_unlock(&g_lock); return 0;
    }
    /* Timed waits also handle abort and telemetry loss without a producer. */
    player_cond_wait_ms(&g_cond, &g_lock, CPU_GATE_ABORT_POLL_MS);
  }
}
void decode_scheduler_release(DecodeWorkClass kind) {
  if (kind == DECODE_WORK_HARDWARE) return;
  player_lock(&g_lock);
  if (used > 0) --used;
  player_cond_wake_all(&g_cond);
  player_unlock(&g_lock);
}
void decode_scheduler_wake_all(void) {
  player_lock(&g_lock);
  player_cond_wake_all(&g_cond);
  player_unlock(&g_lock);
}
