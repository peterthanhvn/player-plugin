#ifndef CPU_QOS_H
#define CPU_QOS_H
/* Windows scheduling QoS for a background (unfocused) host window.
 *
 * Windows 11 treats a process whose window lost the focus as background
 * work: power throttling / EcoQoS (lower clocks, coalesced timers) and, on a
 * hybrid CPU, a preference for the efficiency cores. Measured with VMS and
 * capacity_test on a Core Ultra (6 P + 12 E cores), 32 streams: the GUI
 * thread, which also renders with QQuickWidget, went from ~8 ms to ~860 ms
 * timer lag and every tile from ~22 to ~6 rendered fps as soon as another
 * application got the focus. Opting out of throttling took it to ~120 ms,
 * keeping the render thread on the performance cores to ~50 ms.
 *
 * No-ops off Windows. */
#include <stdint.h>

typedef struct CpuQosSet {
  uint32_t id;               /* CPU set id (SetThreadSelectedCpuSets) */
  uint8_t efficiency_class;  /* higher = faster core */
} CpuQosSet;

/* Ids of the sets in the highest efficiency class, written to out in input
 * order. 0 when every set has the same class (not a hybrid CPU), on empty
 * input, or when they do not all fit in cap. */
int cpu_qos_pick_performance_sets(const CpuQosSet *sets, int n, uint32_t *out, int cap);

typedef struct CpuQosCpu {
  uint8_t logical;           /* LogicalProcessorIndex within its group */
  uint16_t group;            /* processor group */
  uint8_t efficiency_class;  /* higher = faster core */
} CpuQosCpu;

/* Group-0 logical CPU numbers of the highest efficiency class, in input
 * order, for the per-core load the CPU decode gate watches. 0 when every CPU
 * has the same class (not hybrid), on empty input, or when they do not all
 * fit in cap. */
int cpu_qos_performance_cpus(const CpuQosCpu *cpus, int n, uint8_t *out, int cap);

/* This machine's group-0 performance CPUs (cpu_qos_performance_cpus over
 * GetSystemCpuSetInformation). 0 when not hybrid or unavailable. */
int cpu_qos_query_performance_cpus(uint8_t *out, int cap);

/* Once per process: ask Windows never to power-throttle this process (execution
 * speed and timer resolution). 1 applied, 0 not (unsupported). */
int cpu_qos_process_opt_out(void);

/* Restrict the calling thread to the performance cores. Number of cores it
 * may now run on; 0 when nothing changed (not hybrid, failure). */
int cpu_qos_pin_current_thread(void);

#endif
