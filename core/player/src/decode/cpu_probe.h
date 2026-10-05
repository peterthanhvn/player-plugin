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
#endif
