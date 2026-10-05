#ifndef GPU_PROBE_H
#define GPU_PROBE_H
#include <stdint.h>
/* GPU telemetry only. CPU sampling belongs exclusively to cpu_probe, called by load_monitor. */
typedef struct GpuSample {
  int valid;
  int64_t at_ms;
  double decode_pct, render_pct, used_mib, budget_mib;
} GpuSample;
int gpu_probe_attach(void *device);
void gpu_probe_poll(void);
int gpu_probe_get(int adapter, GpuSample *out);
void gpu_probe_shutdown(void);
#endif
