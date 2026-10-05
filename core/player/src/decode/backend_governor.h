#ifndef BACKEND_GOVERNOR_H
#define BACKEND_GOVERNOR_H
#include <stdint.h>
#include "gpu_probe.h"
/* Owner-thread participant: never stored after finish/leave. 1 GPU, 2 CPU. */
typedef struct BackendParticipant {
    int target;
    int64_t last_frame, retry_after, started;
    double estimated_mib;
} BackendParticipant;
void backend_governor_sample(int adapter, const GpuSample *sample, int64_t now);
int backend_governor_claim(BackendParticipant *p, int adapter, int hardware,
                          int eligible, int blocked, int manual, int64_t now);
void backend_governor_finish(BackendParticipant *p, int hardware, int success,
                            int64_t now);
void backend_governor_leave(BackendParticipant *p, int64_t now);
void backend_governor_reset(void);
void backend_governor_set_stopping(void);
#endif
