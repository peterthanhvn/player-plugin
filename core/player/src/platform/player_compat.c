

#include "player_compat.h"
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#endif

/* ============================================================================
 * ERROR HANDLING
 * ============================================================================
 */

#ifdef _WIN32
static __declspec(thread) char s_error_buf[256] = {0};
#else
static __thread char s_error_buf[256] = {0};
#endif

const char *ffp_get_error(void) { return s_error_buf; }

static void set_error(const char *msg) {
  strncpy(s_error_buf, msg, sizeof(s_error_buf) - 1);
  s_error_buf[sizeof(s_error_buf) - 1] = '\0';
}

/* ============================================================================
 * MUTEX IMPLEMENTATION
 * ============================================================================
 */

FFPMutex *ffp_mutex_create(void) {
  FFPMutex *m = (FFPMutex *)calloc(1, sizeof(FFPMutex));
  if (!m) {
    set_error("Failed to allocate mutex");
    return NULL;
  }
#ifdef _WIN32
  InitializeCriticalSection(&m->mutex);
#else
  if (pthread_mutex_init(&m->mutex, NULL) != 0) {
    set_error("pthread_mutex_init failed");
    free(m);
    return NULL;
  }
#endif
  return m;
}

void ffp_mutex_destroy(FFPMutex *mutex) {
  if (!mutex)
    return;
#ifdef _WIN32
  DeleteCriticalSection(&mutex->mutex);
#else
  pthread_mutex_destroy(&mutex->mutex);
#endif
  free(mutex);
}

int ffp_mutex_lock(FFPMutex *mutex) {
  if (!mutex)
    return -1;
#ifdef _WIN32
  EnterCriticalSection(&mutex->mutex);
  return 0;
#else
  return pthread_mutex_lock(&mutex->mutex);
#endif
}

int ffp_mutex_trylock(FFPMutex *mutex) {
  if (!mutex)
    return -1;
#ifdef _WIN32
  return TryEnterCriticalSection(&mutex->mutex) ? 0 : 1;
#else
  int ret = pthread_mutex_trylock(&mutex->mutex);
  return ret == 0 ? 0 : (ret == EBUSY ? 1 : -1);
#endif
}

int ffp_mutex_unlock(FFPMutex *mutex) {
  if (!mutex)
    return -1;
#ifdef _WIN32
  LeaveCriticalSection(&mutex->mutex);
  return 0;
#else
  return pthread_mutex_unlock(&mutex->mutex);
#endif
}

/* ============================================================================
 * CONDITION VARIABLE IMPLEMENTATION
 * ============================================================================
 */

FFPCond *ffp_cond_create(void) {
  FFPCond *c = (FFPCond *)calloc(1, sizeof(FFPCond));
  if (!c) {
    set_error("Failed to allocate cond");
    return NULL;
  }
#ifdef _WIN32
  InitializeConditionVariable(&c->cond);
#else
  if (pthread_cond_init(&c->cond, NULL) != 0) {
    set_error("pthread_cond_init failed");
    free(c);
    return NULL;
  }
#endif
  return c;
}

void ffp_cond_destroy(FFPCond *cond) {
  if (!cond)
    return;
#ifndef _WIN32
  pthread_cond_destroy(&cond->cond);
#endif
  free(cond);
}

int ffp_cond_signal(FFPCond *cond) {
  if (!cond)
    return -1;
#ifdef _WIN32
  WakeConditionVariable(&cond->cond);
  return 0;
#else
  return pthread_cond_signal(&cond->cond);
#endif
}

int ffp_cond_broadcast(FFPCond *cond) {
  if (!cond)
    return -1;
#ifdef _WIN32
  WakeAllConditionVariable(&cond->cond);
  return 0;
#else
  return pthread_cond_broadcast(&cond->cond);
#endif
}

int ffp_cond_wait(FFPCond *cond, FFPMutex *mutex) {
  if (!cond || !mutex)
    return -1;
#ifdef _WIN32
  return SleepConditionVariableCS(&cond->cond, &mutex->mutex, INFINITE) ? 0 : -1;
#else
  return pthread_cond_wait(&cond->cond, &mutex->mutex);
#endif
}

int ffp_cond_wait_timeout(FFPCond *cond, FFPMutex *mutex, uint32_t ms) {
  if (!cond || !mutex)
    return -1;

#ifdef _WIN32
  if (SleepConditionVariableCS(&cond->cond, &mutex->mutex, ms))
    return 0;
  return GetLastError() == ERROR_TIMEOUT ? 1 : -1;
#else
  struct timespec ts;
  struct timeval tv;
  gettimeofday(&tv, NULL);
  ts.tv_sec = tv.tv_sec + ms / 1000;
  ts.tv_nsec = tv.tv_usec * 1000 + (ms % 1000) * 1000000;
  if (ts.tv_nsec >= 1000000000) {
    ts.tv_sec++;
    ts.tv_nsec -= 1000000000;
  }

  int ret = pthread_cond_timedwait(&cond->cond, &mutex->mutex, &ts);
  if (ret == ETIMEDOUT)
    return 1;
  return ret;
#endif
}

/* ============================================================================
 * THREAD IMPLEMENTATION
 * ============================================================================
 */

struct FFPThread {
#ifdef _WIN32
  HANDLE thread;
#else
  pthread_t thread;
#endif
  FFPThreadFunc fn;
  void *data;
  int retval;
};

#ifdef _WIN32
static unsigned __stdcall thread_wrapper(void *arg) {
#else
static void *thread_wrapper(void *arg) {
#endif
  FFPThread *t = (FFPThread *)arg;
  t->retval = t->fn(t->data);
  return 0;
}

FFPThread *ffp_thread_create(FFPThreadFunc fn, const char *name, void *data) {
  FFPThread *t = (FFPThread *)calloc(1, sizeof(FFPThread));
  if (!t) {
    set_error("Failed to allocate thread");
    return NULL;
  }
  t->fn = fn;
  t->data = data;

#ifdef _WIN32
  t->thread = (HANDLE)_beginthreadex(NULL, 0, thread_wrapper, t, 0, NULL);
  if (!t->thread) {
    set_error("_beginthreadex failed");
#else
  if (pthread_create(&t->thread, NULL, thread_wrapper, t) != 0) {
    set_error("pthread_create failed");
#endif
    free(t);
    return NULL;
  }

  (void)name;
  return t;
}

void ffp_thread_wait(FFPThread *thread, int *status) {
  if (!thread)
    return;
#ifdef _WIN32
  WaitForSingleObject(thread->thread, INFINITE);
  CloseHandle(thread->thread);
#else
  pthread_join(thread->thread, NULL);
#endif
  if (status)
    *status = thread->retval;
  free(thread);
}

/* ============================================================================
 * AUDIO MIXING (S16 format with volume)
 * ============================================================================
 */

void ffp_mix_audio(uint8_t *dst, const uint8_t *src, uint32_t len, int volume) {
  if (!dst || !src || len == 0)
    return;
  if (volume <= 0)
    return;
  if (volume > FFP_MIX_MAXVOLUME)
    volume = FFP_MIX_MAXVOLUME;

  /* Mix S16 samples with volume scaling */
  int16_t *dst16 = (int16_t *)dst;
  const int16_t *src16 = (const int16_t *)src;
  uint32_t samples = len / 2;

  for (uint32_t i = 0; i < samples; i++) {
    int32_t s = dst16[i] + (int32_t)(src16[i] * volume / FFP_MIX_MAXVOLUME);
    /* Clamp to S16 range */
    if (s > 32767)
      s = 32767;
    if (s < -32768)
      s = -32768;
    dst16[i] = (int16_t)s;
  }
}

/* ============================================================================
 * UTILITY
 * ============================================================================
 */

const char *ffp_getenv(const char *name) { return getenv(name); }
