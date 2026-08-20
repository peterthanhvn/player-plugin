#include "decode_scheduler.h"

#include <windows.h>

static SRWLOCK g_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_cond = CONDITION_VARIABLE_INIT;
static double g_software_budget = 32.0;
static double g_software_used;
static double g_hw_budget = 1000.0;
static double g_hw_reserved;

int decode_scheduler_acquire(DecodeWorkClass kind, double weight,
                             const volatile int *abort_request) {
  if (kind == DECODE_WORK_HARDWARE)
    return *abort_request ? -1 : 0;
  AcquireSRWLockExclusive(&g_lock);
  if (weight <= 0.0) weight = 1.0;
  /* Always let one oversized decoder make progress when the gate is empty. */
  while (!*abort_request && g_software_budget > 0.0 &&
         g_software_used > 0.0 &&
         g_software_used + weight > g_software_budget + 0.0001)
    SleepConditionVariableSRW(&g_cond, &g_lock, INFINITE, 0);
  if (*abort_request) {
    ReleaseSRWLockExclusive(&g_lock);
    return -1;
  }
  g_software_used += weight;
  ReleaseSRWLockExclusive(&g_lock);
  return 0;
}

void decode_scheduler_release(DecodeWorkClass kind, double weight) {
  if (kind == DECODE_WORK_HARDWARE)
    return;
  AcquireSRWLockExclusive(&g_lock);
  if (weight <= 0.0) weight = 1.0;
  g_software_used -= weight;
  if (g_software_used < 0.0) g_software_used = 0.0;
  WakeAllConditionVariable(&g_cond);
  ReleaseSRWLockExclusive(&g_lock);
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
  AcquireSRWLockExclusive(&g_lock);
  if (software_budget_units > 0.0)
    g_software_budget = software_budget_units;
  if (hardware_mpixels_per_second >= 0.0)
    g_hw_budget = hardware_mpixels_per_second;
  WakeAllConditionVariable(&g_cond);
  ReleaseSRWLockExclusive(&g_lock);
}

int decode_scheduler_reserve_hardware(double cost) {
  int accepted = 0;
  AcquireSRWLockExclusive(&g_lock);
  if (cost > 0.0 && (g_hw_budget <= 0.0 ||
      g_hw_reserved + cost <= g_hw_budget + 0.001)) {
    g_hw_reserved += cost;
    accepted = 1;
  }
  ReleaseSRWLockExclusive(&g_lock);
  return accepted;
}

void decode_scheduler_release_hardware(double cost) {
  if (cost <= 0.0)
    return;
  AcquireSRWLockExclusive(&g_lock);
  g_hw_reserved -= cost;
  if (g_hw_reserved < 0.0)
    g_hw_reserved = 0.0;
  ReleaseSRWLockExclusive(&g_lock);
}

void decode_scheduler_wake_all(void) {
  AcquireSRWLockExclusive(&g_lock);
  WakeAllConditionVariable(&g_cond);
  ReleaseSRWLockExclusive(&g_lock);
}
