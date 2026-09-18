/*
 * Player Platform Compatibility Layer
 *
 * Provides threading/sync primitives using POSIX pthreads.
 * This works on Linux, macOS, and Windows (via MinGW-w64 winpthreads).
 */

#ifndef PLAYER_COMPAT_H
#define PLAYER_COMPAT_H

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sys/time.h>
#endif


/* ============================================================================
 * CONSTANTS
 * ============================================================================
 */

#define FFP_MIX_MAXVOLUME 128
#define FFP_AUDIO_MIN_BUFFER_SIZE 512
#define FFP_AUDIO_MAX_CALLBACKS_PER_SEC 30
#define FFP_VOLUME_STEP (0.75)

/* Audio format constant (S16 native endian) */
#define FFP_AUDIO_S16SYS 0x8010

/* ============================================================================
 * MUTEX
 * ============================================================================
 */

typedef struct FFPMutex {
#ifdef _WIN32
  CRITICAL_SECTION mutex;
#else
  pthread_mutex_t mutex;
#endif
} FFPMutex;

FFPMutex *ffp_mutex_create(void);
void ffp_mutex_destroy(FFPMutex *mutex);
int ffp_mutex_lock(FFPMutex *mutex);
int ffp_mutex_trylock(FFPMutex *mutex);
int ffp_mutex_unlock(FFPMutex *mutex);

/* ============================================================================
 * CONDITION VARIABLE
 * ============================================================================
 */

typedef struct FFPCond {
#ifdef _WIN32
  CONDITION_VARIABLE cond;
#else
  pthread_cond_t cond;
#endif
} FFPCond;

FFPCond *ffp_cond_create(void);
void ffp_cond_destroy(FFPCond *cond);
int ffp_cond_signal(FFPCond *cond);
int ffp_cond_broadcast(FFPCond *cond);
int ffp_cond_wait(FFPCond *cond, FFPMutex *mutex);
int ffp_cond_wait_timeout(FFPCond *cond, FFPMutex *mutex, uint32_t ms);

/* ============================================================================
 * THREAD
 * ============================================================================
 */

typedef struct FFPThread FFPThread;

/* Thread function signature: int (*fn)(void *data) */
typedef int (*FFPThreadFunc)(void *);

FFPThread *ffp_thread_create(FFPThreadFunc fn, const char *name, void *data);
void ffp_thread_wait(FFPThread *thread, int *status);

/* ============================================================================
 * AUDIO MIXING UTILITY
 * ============================================================================
 */

void ffp_mix_audio(uint8_t *dst, const uint8_t *src, uint32_t len, int volume);

/* ============================================================================
 * UTILITY
 * ============================================================================
 */

const char *ffp_getenv(const char *name);
const char *ffp_get_error(void);

#endif /* PLAYER_COMPAT_H */
