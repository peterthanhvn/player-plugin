#ifndef CPU_PROBE_H
#define CPU_PROBE_H
#include <stdint.h>
/* Pure measurement. No scheduler policy or background thread here. */
typedef struct CpuSample {
    int valid, process_valid;
    int64_t at_ms;
    double system_pct, process_pct; /* normalized to total machine CPU */
} CpuSample;
typedef struct CpuCounters {
    int valid, process_valid;
    int64_t at_ms;
    uint64_t idle, total, process; /* FILETIME units on Windows, jiffies on Linux */
} CpuCounters;
typedef struct CpuProbe {
    CpuCounters previous;
} CpuProbe;
void cpu_probe_update(CpuProbe *probe,const CpuCounters *c,CpuSample *out);
void cpu_probe_poll(CpuProbe *probe,CpuSample *out);

/* Performance-core load on a hybrid CPU. The system load averages every
 * logical CPU, so with 6 P-cores saturated and 12 E-cores half idle it reads
 * ~68 % and the gate never closes while the P-cores (where decode, scaling
 * and Qt's render thread compete) are full. */
#define CPU_PROBE_MAX_CPUS 64 /* processor group 0 */
typedef struct CpuCoreTimes {
    uint64_t total, idle; /* per logical CPU, same units as CpuCounters */
} CpuCoreTimes;
typedef struct CpuPerfSample {
    int valid;
    double perf_pct; /* busy share of the performance CPUs only */
} CpuPerfSample;
typedef struct CpuPerfProbe {
    CpuCoreTimes previous[CPU_PROBE_MAX_CPUS];
    int count;      /* CPUs in previous; 0 = no baseline */
    int64_t at_ms;
} CpuPerfProbe;
/* times: n logical CPUs of group 0; perf: logical numbers to sum (k of them;
 * k == 0: not hybrid, never valid). A sample needs a baseline no older than
 * CPU_SAMPLE_MAX_AGE_MS, every listed CPU inside the table, and per CPU no
 * regression and idle delta <= total delta; otherwise it is refused and the
 * call becomes the new baseline. */
void cpu_probe_perf_update(CpuPerfProbe *probe,const CpuCoreTimes *times,int n,
                           const uint8_t *perf,int k,int64_t at_ms,CpuPerfSample *out);
/* Load fed to the decode gate: the higher of the two, the system load alone
 * when the performance-core one is not valid. */
double cpu_probe_gate_pct(double system_pct,double perf_pct,int perf_valid);
/* Reads per-CPU times of group 0 into times (cap entries). Count, 0 on failure. */
int cpu_probe_read_core_times(CpuCoreTimes *times,int cap);
#endif
