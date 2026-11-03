#include "cpu_qos.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

int cpu_qos_pick_performance_sets(const CpuQosSet *sets, int n, uint32_t *out, int cap) {
  if (!sets || n <= 0 || !out || cap <= 0)
    return 0;
  uint8_t top = sets[0].efficiency_class, low = top;
  for (int i = 1; i < n; ++i) {
    if (sets[i].efficiency_class > top) top = sets[i].efficiency_class;
    if (sets[i].efficiency_class < low) low = sets[i].efficiency_class;
  }
  if (top == low)
    return 0; /* one core type: nothing to prefer */
  int count = 0;
  for (int i = 0; i < n; ++i)
    if (sets[i].efficiency_class == top)
      ++count;
  if (count > cap)
    return 0;
  int k = 0;
  for (int i = 0; i < n; ++i)
    if (sets[i].efficiency_class == top)
      out[k++] = sets[i].id;
  return k;
}

int cpu_qos_performance_cpus(const CpuQosCpu *cpus, int n, uint8_t *out, int cap) {
  if (!cpus || n <= 0 || !out || cap <= 0)
    return 0;
  uint8_t top = cpus[0].efficiency_class, low = top;
  for (int i = 1; i < n; ++i) {
    if (cpus[i].efficiency_class > top) top = cpus[i].efficiency_class;
    if (cpus[i].efficiency_class < low) low = cpus[i].efficiency_class;
  }
  if (top == low)
    return 0; /* one core type: the system load already says it all */
  int k = 0;
  for (int i = 0; i < n; ++i) {
    if (cpus[i].efficiency_class != top || cpus[i].group != 0)
      continue; /* the per-core load table covers group 0 only */
    if (k == cap)
      return 0;
    out[k++] = cpus[i].logical;
  }
  return k;
}

#ifdef _WIN32
/* Declared here: the SDK headers expose them only for _WIN32_WINNT >= Win8 /
 * Win10, and both are looked up at run time anyway (older Windows: no-op). */
typedef BOOL(WINAPI *SetProcessInformationFn)(HANDLE, int, LPVOID, DWORD);
typedef BOOL(WINAPI *GetSystemCpuSetInformationFn)(void *, ULONG, PULONG, HANDLE, ULONG);
typedef BOOL(WINAPI *SetThreadSelectedCpuSetsFn)(HANDLE, const ULONG *, ULONG);

static FARPROC kernel32_proc(const char *name) {
  HMODULE k = GetModuleHandleW(L"kernel32.dll");
  return k ? GetProcAddress(k, name) : NULL;
}

int cpu_qos_process_opt_out(void) {
  static LONG done; /* 0 not yet, 1 applied, 2 not applied */
  if (done)
    return done == 1;
  SetProcessInformationFn set =
      (SetProcessInformationFn)(void (*)(void))kernel32_proc("SetProcessInformation");
  /* PROCESS_POWER_THROTTLING_STATE v1: control EXECUTION_SPEED (0x1) and
   * IGNORE_TIMER_RESOLUTION (0x4), state 0 = never throttle them.
   * ProcessPowerThrottling = 4 in PROCESS_INFORMATION_CLASS. */
  struct { ULONG version, control, state; } s = {1, 0x1 | 0x4, 0};
  const int ok = set && set(GetCurrentProcess(), 4, &s, sizeof(s));
  InterlockedExchange(&done, ok ? 1 : 2);
  return ok;
}

/* SYSTEM_CPU_SET_INFORMATION: Size, Type, then (Type 0) the CpuSet union:
 * Id at +8, Group +12, LogicalProcessorIndex +14, CoreIndex +15,
 * LastLevelCacheIndex +16, NumaNodeIndex +17, EfficiencyClass +18. */
#define CPU_SET_MAX 256

int cpu_qos_query_performance_cpus(uint8_t *out, int cap) {
  GetSystemCpuSetInformationFn info =
      (GetSystemCpuSetInformationFn)(void (*)(void))kernel32_proc("GetSystemCpuSetInformation");
  if (!info)
    return 0;
  ULONG bytes = 0;
  info(NULL, 0, &bytes, NULL, 0);
  if (!bytes)
    return 0;
  unsigned char *buf = (unsigned char *)malloc(bytes);
  if (!buf)
    return 0;
  int k = 0;
  if (info(buf, bytes, &bytes, NULL, 0)) {
    CpuQosCpu cpus[CPU_SET_MAX];
    int n = 0;
    for (ULONG off = 0; off + 19 <= bytes && n < CPU_SET_MAX;) {
      ULONG size;
      memcpy(&size, buf + off, sizeof(size));
      if (size < 19 || off + size > bytes)
        break;
      ULONG type;
      memcpy(&type, buf + off + 4, sizeof(type));
      if (type == 0) { /* CpuSetInformation */
        memcpy(&cpus[n].group, buf + off + 12, sizeof(cpus[n].group));
        cpus[n].logical = buf[off + 14];
        cpus[n].efficiency_class = buf[off + 18];
        ++n;
      }
      off += size;
    }
    k = cpu_qos_performance_cpus(cpus, n, out, cap);
  }
  free(buf);
  return k;
}

int cpu_qos_pin_current_thread(void) {
  GetSystemCpuSetInformationFn info =
      (GetSystemCpuSetInformationFn)(void (*)(void))kernel32_proc("GetSystemCpuSetInformation");
  SetThreadSelectedCpuSetsFn select =
      (SetThreadSelectedCpuSetsFn)(void (*)(void))kernel32_proc("SetThreadSelectedCpuSets");
  if (!info || !select)
    return 0;
  ULONG bytes = 0;
  info(NULL, 0, &bytes, NULL, 0);
  if (!bytes)
    return 0;
  unsigned char *buf = (unsigned char *)malloc(bytes);
  if (!buf)
    return 0;
  int pinned = 0;
  if (info(buf, bytes, &bytes, NULL, 0)) {
    CpuQosSet sets[CPU_SET_MAX];
    int n = 0;
    for (ULONG off = 0; off + 19 <= bytes && n < CPU_SET_MAX;) {
      ULONG size;
      memcpy(&size, buf + off, sizeof(size));
      if (size < 19 || off + size > bytes)
        break;
      ULONG type;
      memcpy(&type, buf + off + 4, sizeof(type));
      if (type == 0) { /* CpuSetInformation */
        memcpy(&sets[n].id, buf + off + 8, sizeof(sets[n].id));
        sets[n].efficiency_class = buf[off + 18];
        ++n;
      }
      off += size;
    }
    ULONG ids[CPU_SET_MAX];
    const int k = cpu_qos_pick_performance_sets(sets, n, (uint32_t *)ids, CPU_SET_MAX);
    if (k > 0 && select(GetCurrentThread(), ids, (ULONG)k))
      pinned = k;
  }
  free(buf);
  return pinned;
}
#else
int cpu_qos_process_opt_out(void) { return 0; }
int cpu_qos_pin_current_thread(void) { return 0; }
int cpu_qos_query_performance_cpus(uint8_t *out, int cap) {
  (void)out;
  (void)cap;
  return 0;
}
#endif
