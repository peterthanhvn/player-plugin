#include "decode_scheduler.h"

#include "player_compat.h"

static FFPMutex *g_lock = NULL;
static FFPCond *g_cond = NULL;
static double g_software_budget = 32.0;
static double g_software_used;
static double g_hw_budget = 1000.0;
static double g_hw_reserved;

/* FFPMutex/FFPCond have no static initializer form, unlike the
 * SRWLOCK_INIT/CONDITION_VARIABLE_INIT this replaces, so the pair is
 * created on first use. Same run-once pattern as player_init_libxml2()
 * in player.c: g_lock/g_cond being non-NULL is not itself thread-safe to
 * check-and-set concurrently. */
#ifdef _WIN32
static INIT_ONCE g_scheduler_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK scheduler_lock_init_once(PINIT_ONCE once, PVOID parameter,
                                               PVOID *context) {
  (void)once;
  (void)parameter;
  (void)context;
  g_lock = ffp_mutex_create();
  g_cond = ffp_cond_create();
  return TRUE;
}
#else
static pthread_once_t g_scheduler_once = PTHREAD_ONCE_INIT;

static void scheduler_lock_init_once(void) {
  g_lock = ffp_mutex_create();
  g_cond = ffp_cond_create();
}
#endif

static FFPMutex *scheduler_lock(void) {
#ifdef _WIN32
  InitOnceExecuteOnce(&g_scheduler_once, scheduler_lock_init_once, NULL, NULL);
#else
  pthread_once(&g_scheduler_once, scheduler_lock_init_once);
#endif
  return g_lock;
}

int decode_scheduler_acquire(DecodeWorkClass kind, double weight,
                             const volatile int *abort_request) {
  if (kind == DECODE_WORK_HARDWARE)
    return *abort_request ? -1 : 0;
  FFPMutex *lock = scheduler_lock();
  ffp_mutex_lock(lock);
  if (weight <= 0.0) weight = 1.0;
  /* Always let one oversized decoder make progress when the gate is empty. */
  while (!*abort_request && g_software_budget > 0.0 &&
         g_software_used > 0.0 &&
         g_software_used + weight > g_software_budget + 0.0001)
    ffp_cond_wait(g_cond, lock);
  if (*abort_request) {
    ffp_mutex_unlock(lock);
    return -1;
  }
  g_software_used += weight;
  ffp_mutex_unlock(lock);
  return 0;
}

void decode_scheduler_release(DecodeWorkClass kind, double weight) {
  if (kind == DECODE_WORK_HARDWARE)
    return;
  FFPMutex *lock = scheduler_lock();
  ffp_mutex_lock(lock);
  if (weight <= 0.0) weight = 1.0;
  g_software_used -= weight;
  if (g_software_used < 0.0) g_software_used = 0.0;
  ffp_cond_broadcast(g_cond);
  ffp_mutex_unlock(lock);
}

double decode_scheduler_software_weight(int width, int height, double fps) {
  if (width <= 0 || height <= 0) return 1.0;
  if (fps <= 0.0) fps = 30.0;
  /* 1080p30 = 2 units, therefore 4K30 = 8 units. */
  double weight = (double)width * height * fps / 31104000.0;
  return weight < 0.25 ? 0.25 : weight;
}

void decode_scheduler_configure(double software_budget_units,
                                double hardware_mpixels_per_second) {
  FFPMutex *lock = scheduler_lock();
  ffp_mutex_lock(lock);
  if (software_budget_units > 0.0)
    g_software_budget = software_budget_units;
  if (hardware_mpixels_per_second >= 0.0)
    g_hw_budget = hardware_mpixels_per_second;
  ffp_cond_broadcast(g_cond);
  ffp_mutex_unlock(lock);
}

int decode_scheduler_reserve_hardware(double cost) {
  int accepted = 0;
  FFPMutex *lock = scheduler_lock();
  ffp_mutex_lock(lock);
  if (cost > 0.0 && (g_hw_budget <= 0.0 ||
      g_hw_reserved + cost <= g_hw_budget + 0.001)) {
    g_hw_reserved += cost;
    accepted = 1;
  }
  ffp_mutex_unlock(lock);
  return accepted;
}

void decode_scheduler_release_hardware(double cost) {
  if (cost <= 0.0)
    return;
  FFPMutex *lock = scheduler_lock();
  ffp_mutex_lock(lock);
  g_hw_reserved -= cost;
  if (g_hw_reserved < 0.0)
    g_hw_reserved = 0.0;
  ffp_mutex_unlock(lock);
}

void decode_scheduler_wake_all(void) {
  FFPMutex *lock = scheduler_lock();
  ffp_mutex_lock(lock);
  ffp_cond_broadcast(g_cond);
  ffp_mutex_unlock(lock);
}
