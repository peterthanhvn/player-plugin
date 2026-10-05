/*
 * Statically initializable locks, timed condition waits, a monotonic tick and
 * long-sized atomics for the load-control code.
 *
 * FFPMutex/FFPCond (player_compat.h) are heap objects with no static
 * initializer, so process-global state that must work before any init call
 * uses these instead. On Windows every function maps 1:1 onto the SRWLOCK /
 * CONDITION_VARIABLE / Interlocked call it replaced; elsewhere it is pthreads.
 */

#ifndef PLAYER_SYNC_H
#define PLAYER_SYNC_H

#include <stdint.h>

#ifdef _WIN32

#include <windows.h>

typedef SRWLOCK PlayerLock;
typedef CONDITION_VARIABLE PlayerCond;
#define PLAYER_LOCK_INIT SRWLOCK_INIT
#define PLAYER_COND_INIT CONDITION_VARIABLE_INIT
#define PLAYER_THREAD_LOCAL __declspec(thread)

static inline void player_lock(PlayerLock *lock) { AcquireSRWLockExclusive(lock); }
static inline void player_unlock(PlayerLock *lock) { ReleaseSRWLockExclusive(lock); }
static inline void player_lock_shared(PlayerLock *lock) { AcquireSRWLockShared(lock); }
static inline void player_unlock_shared(PlayerLock *lock) { ReleaseSRWLockShared(lock); }

/* The lock must be held exclusively. Returns on wake, timeout or spuriously. */
static inline void player_cond_wait_ms(PlayerCond *cond, PlayerLock *lock,
                                       uint32_t ms) {
  SleepConditionVariableSRW(cond, lock, ms, 0);
}
static inline void player_cond_wake_all(PlayerCond *cond) {
  WakeAllConditionVariable(cond);
}

static inline int64_t player_tick_ms(void) { return (int64_t)GetTickCount64(); }
static inline void player_sleep_ms(uint32_t ms) { Sleep(ms); }

static inline int player_cpu_count(void) {
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  return (int)info.dwNumberOfProcessors;
}

static inline long player_atomic_exchange(volatile long *value, long desired) {
  return InterlockedExchange(value, desired);
}
static inline long player_atomic_load(volatile long *value) {
  return InterlockedCompareExchange(value, 0, 0);
}
/* Stores desired only when *value == expected; returns the previous value. */
static inline long player_atomic_cas(volatile long *value, long desired,
                                     long expected) {
  return InterlockedCompareExchange(value, desired, expected);
}
static inline long player_atomic_increment(volatile long *value) {
  return InterlockedIncrement(value);
}

#else /* POSIX */

#include <pthread.h>
#include <time.h>
#include <unistd.h>

typedef pthread_mutex_t PlayerLock;
typedef pthread_cond_t PlayerCond;
#define PLAYER_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define PLAYER_COND_INIT PTHREAD_COND_INITIALIZER
#define PLAYER_THREAD_LOCAL __thread

static inline void player_lock(PlayerLock *lock) { pthread_mutex_lock(lock); }
static inline void player_unlock(PlayerLock *lock) { pthread_mutex_unlock(lock); }
/* A condition variable needs a mutex, so readers take it exclusively here.
 * Every shared section in this code base is a few field reads. */
static inline void player_lock_shared(PlayerLock *lock) { pthread_mutex_lock(lock); }
static inline void player_unlock_shared(PlayerLock *lock) { pthread_mutex_unlock(lock); }

/* The lock must be held. Returns on wake, timeout or spuriously. A statically
 * initialized condition variable waits on CLOCK_REALTIME; callers only pass
 * short intervals and recheck their own monotonic deadline afterwards. */
static inline void player_cond_wait_ms(PlayerCond *cond, PlayerLock *lock,
                                       uint32_t ms) {
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec += ms / 1000;
  until.tv_nsec += (long)(ms % 1000) * 1000000L;
  if (until.tv_nsec >= 1000000000L) {
    until.tv_sec += 1;
    until.tv_nsec -= 1000000000L;
  }
  pthread_cond_timedwait(cond, lock, &until);
}
static inline void player_cond_wake_all(PlayerCond *cond) {
  pthread_cond_broadcast(cond);
}

static inline int64_t player_tick_ms(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
static inline void player_sleep_ms(uint32_t ms) {
  struct timespec delay = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
  nanosleep(&delay, NULL);
}

static inline int player_cpu_count(void) {
  long count = sysconf(_SC_NPROCESSORS_ONLN);
  return count > 0 ? (int)count : 1;
}

static inline long player_atomic_exchange(volatile long *value, long desired) {
  return __atomic_exchange_n(value, desired, __ATOMIC_SEQ_CST);
}
static inline long player_atomic_load(volatile long *value) {
  return __atomic_load_n(value, __ATOMIC_SEQ_CST);
}
/* Stores desired only when *value == expected; returns the previous value. */
static inline long player_atomic_cas(volatile long *value, long desired,
                                     long expected) {
  return __sync_val_compare_and_swap(value, expected, desired);
}
static inline long player_atomic_increment(volatile long *value) {
  return __atomic_add_fetch(value, 1, __ATOMIC_SEQ_CST);
}

#endif

#endif /* PLAYER_SYNC_H */
