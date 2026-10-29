/* Non-Windows stand-in for gpu_probe.c (DXGI enumeration). No adapter is
 * ever enumerated, so the allocator has no GPU and every stream stays on
 * software decode. */
#include "gpu_probe.h"

int gpu_probe_enumerate(void) { return 0; }
int gpu_probe_adapter_info(int adapter, GpuAdapterInfo *out) {
  (void)adapter;
  (void)out;
  return 0;
}
int gpu_probe_adapter_present(int adapter) {
  (void)adapter;
  return 0;
}
int gpu_probe_adapter_dxgi(int adapter, void **dxgi_adapter1) {
  (void)adapter;
  if (dxgi_adapter1) *dxgi_adapter1 = 0;
  return 0;
}
int gpu_probe_find_luid(uint32_t luid_low, int32_t luid_high) {
  (void)luid_low;
  (void)luid_high;
  return -1;
}
int gpu_probe_attach(void *device) {
  (void)device;
  return -1;
}
void gpu_probe_shutdown(void) {}
void gpu_probe_log_adapters(void) {}
int gpu_probe_available_mib(int adapter, double *mib) {
  (void)adapter;
  if (mib) *mib = 0;
  return 0;
}
int gpu_probe_dxgi_index(uint32_t luid_low, int32_t luid_high) {
  (void)luid_low;
  (void)luid_high;
  return -1;
}

/* gpu_device_pool.h stand-ins: no adapter, so no device and no codec support. */
#include "gpu_device_pool.h"
int gpu_device_pool_acquire(int adapter, AVBufferRef **device_ctx) {
  (void)adapter;
  if (device_ctx) *device_ctx = 0;
  return -1;
}
uint32_t gpu_device_pool_codec_mask(enum AVCodecID codec, int profile, int bit_depth,
                                    int width, int height) {
  (void)codec; (void)profile; (void)bit_depth; (void)width; (void)height;
  return 0;
}
long gpu_device_pool_debug_device_creations(void) { return 0; }
int gpu_device_pool_supports(AVBufferRef *device_ctx, enum AVCodecID codec, int profile,
                             int bit_depth, int width, int height) {
  (void)device_ctx; (void)codec; (void)profile; (void)bit_depth; (void)width; (void)height;
  return 0;
}
void gpu_device_pool_shutdown(void) {}
