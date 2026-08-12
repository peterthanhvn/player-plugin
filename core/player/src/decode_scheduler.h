#ifndef DECODE_SCHEDULER_H
#define DECODE_SCHEDULER_H

typedef enum DecodeWorkClass { DECODE_WORK_HARDWARE, DECODE_WORK_SOFTWARE } DecodeWorkClass;
int decode_scheduler_acquire(DecodeWorkClass kind, double software_weight,
                             const volatile int *abort_request);
void decode_scheduler_release(DecodeWorkClass kind, double software_weight);
double decode_scheduler_software_weight(int width, int height, double fps);
int decode_scheduler_reserve_hardware(double mpixels_per_second);
void decode_scheduler_release_hardware(double mpixels_per_second);
void decode_scheduler_configure(double software_budget_units,
                                double hw_mpixels_per_second);
void decode_scheduler_wake_all(void);

#endif
