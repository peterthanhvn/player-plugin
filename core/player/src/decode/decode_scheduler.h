#ifndef DECODE_SCHEDULER_H
#define DECODE_SCHEDULER_H
typedef enum DecodeWorkClass { DECODE_WORK_HARDWARE, DECODE_WORK_SOFTWARE } DecodeWorkClass;
int decode_scheduler_acquire(DecodeWorkClass kind, const volatile int *abort_request);
void decode_scheduler_release(DecodeWorkClass kind);
/* CPU software-decode gate only; GPU placement is the open-time allocator's
 * (gpu_allocator.h). Fed once a second by cpu_sampler. */
void decode_scheduler_wake_all(void);
void decode_scheduler_cpu_sample(double pct, int valid);
/* fresh (may be NULL): 1 while the last valid CPU sample is younger than
 * CPU_SAMPLE_MAX_AGE_MS; a stale gate runs at CPU_GATE_MIN_CONCURRENCY. */
void decode_scheduler_stats(int *active, int *queued, int *cap, int *delay,
                            int *fresh);
#endif
