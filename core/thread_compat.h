/*
 * Nguyên thủy đồng bộ trên Win32 — thay cho pthread.
 * SRWLOCK và CONDITION_VARIABLE không cần destroy tường minh.
 */
#ifndef THREAD_COMPAT_H
#define THREAD_COMPAT_H

#include <stdint.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>

typedef SRWLOCK            mutex_t;
typedef CONDITION_VARIABLE cond_t;
typedef HANDLE             thread_t;

#define MUTEX_INIT(m)    InitializeSRWLock(m)
#define MUTEX_LOCK(m)    AcquireSRWLockExclusive(m)
#define MUTEX_UNLOCK(m)  ReleaseSRWLockExclusive(m)
#define MUTEX_DESTROY(m) ((void)(m))

#define COND_INIT(c)      InitializeConditionVariable(c)
#define COND_WAIT(c, m)   SleepConditionVariableSRW((c), (m), INFINITE, 0)
#define COND_SIGNAL(c)    WakeConditionVariable(c)
#define COND_BROADCAST(c) WakeAllConditionVariable(c)
#define COND_DESTROY(c)   ((void)(c))

/* Thread func trả unsigned và dùng __stdcall (yêu cầu của _beginthreadex). */
typedef unsigned(__stdcall *thread_func_t)(void *);

static __inline int thread_create(thread_t *t, thread_func_t fn, void *arg) {
  uintptr_t h = _beginthreadex(NULL, 0, fn, arg, 0, NULL);
  if (!h)
    return -1;
  *t = (thread_t)h;
  return 0;
}

static __inline void thread_join(thread_t t) {
  if (!t)
    return;
  WaitForSingleObject(t, INFINITE);
  CloseHandle(t);
}

/* ---- Atomic ----
 * MSVC chưa hỗ trợ <stdatomic.h> ổn định ở chế độ C, nên dùng Interlocked.
 * atom_load64 dùng CompareExchange với giá trị so sánh 0: nếu *p == 0 thì ghi 0
 * (không đổi gì), và trong mọi trường hợp nó trả về giá trị cũ — tức là một
 * phép đọc 64-bit nguyên tử.
 */
static __inline int32_t atom_inc32(volatile int32_t *p) {
  return (int32_t)InterlockedIncrement((volatile LONG *)p);
}
static __inline int32_t atom_dec32(volatile int32_t *p) {
  return (int32_t)InterlockedDecrement((volatile LONG *)p);
}
static __inline int32_t atom_load32(volatile int32_t *p) {
  return (int32_t)InterlockedCompareExchange((volatile LONG *)p, 0, 0);
}
static __inline void atom_store32(volatile int32_t *p, int32_t v) {
  InterlockedExchange((volatile LONG *)p, (LONG)v);
}
static __inline int64_t atom_load64(volatile int64_t *p) {
  return (int64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
}
static __inline void atom_store64(volatile int64_t *p, int64_t v) {
  InterlockedExchange64((volatile LONG64 *)p, (LONG64)v);
}

#endif /* THREAD_COMPAT_H */
