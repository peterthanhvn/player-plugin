/* Non-Windows stand-in for gpu_probe.c, which samples DXGI and PDH counters.
 * No adapter is ever attached, so load_monitor finds nothing to feed the
 * backend governor and every stream stays on software decode. */
#include "gpu_probe.h"

int gpu_probe_attach(void *device) {
  (void)device;
  return -1;
}
void gpu_probe_poll(void) {}
int gpu_probe_get(int adapter, GpuSample *out) {
  (void)adapter;
  (void)out;
  return 0;
}
void gpu_probe_shutdown(void) {}
