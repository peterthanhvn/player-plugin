/* Minimal thread start/join for tests that race the load-control code. */
#ifndef TEST_THREAD_H
#define TEST_THREAD_H

#include "player_sync.h"

#ifdef _WIN32
typedef HANDLE TestThread;
#define TEST_THREAD_FN(name) static DWORD WINAPI name(void *arg)
#define TEST_THREAD_RETURN return 0
#define test_thread_start(thread, fn, arg) \
  ((*(thread) = CreateThread(NULL, 0, fn, arg, 0, NULL)) != NULL)
static inline int test_thread_join(TestThread thread, unsigned timeout_ms) {
  int joined = WaitForSingleObject(thread, timeout_ms) == WAIT_OBJECT_0;
  CloseHandle(thread);
  return joined;
}
#else
typedef pthread_t TestThread;
#define TEST_THREAD_FN(name) static void *name(void *arg)
#define TEST_THREAD_RETURN return NULL
#define test_thread_start(thread, fn, arg) \
  (pthread_create(thread, NULL, fn, arg) == 0)
/* pthreads has no portable timed join; the ctest TIMEOUT bounds a hang. */
static inline int test_thread_join(TestThread thread, unsigned timeout_ms) {
  (void)timeout_ms;
  return pthread_join(thread, NULL) == 0;
}
#endif

#endif
