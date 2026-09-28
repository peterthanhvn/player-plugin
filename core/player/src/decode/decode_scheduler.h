#ifndef DECODE_SCHEDULER_H
#define DECODE_SCHEDULER_H
typedef enum DecodeWorkClass { DECODE_WORK_HARDWARE, DECODE_WORK_SOFTWARE } DecodeWorkClass;
int decode_scheduler_acquire(DecodeWorkClass kind, const volatile int *abort_request);
void decode_scheduler_release(DecodeWorkClass kind);
int decode_scheduler_reserve_gpu_slot(void);
void decode_scheduler_release_gpu_slot(void);
void decode_scheduler_gpu_slots(int *reserved, int *capacity);
void decode_scheduler_wake_all(void);
void decode_scheduler_cpu_sample(double pct, int valid);
void decode_scheduler_stats(int *active, int *queued, int *cap, int *delay);
#endif
