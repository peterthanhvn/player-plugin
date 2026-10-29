#ifndef GPU_PROBE_H
#define GPU_PROBE_H
#include <stdint.h>
/* Adapter enumeration (DXGI + D3DKMT decode-engine count) and one-shot DXGI
 * memory reads. No periodic sampling. */
typedef struct GpuAdapterInfo {
  uint32_t luid_low; int32_t luid_high; unsigned vendor_id, device_id, subsys_id;
  double dedicated_mib, shared_mib; int integrated, decode_engines, outputs;
  char name[128];                        /* UTF-8 */
} GpuAdapterInfo;
/* Index = order in which this process first saw a LUID (append-only), never the
 * DXGI enumeration index. Software adapters and Microsoft Basic Render are skipped. */
int  gpu_probe_enumerate(void);                     /* idempotent, thread-safe; returns adapter count */
int  gpu_probe_adapter_info(int adapter, GpuAdapterInfo *out);
/* 1 while the last enumeration still lists the adapter, 0 when it was
 * removed or the index is out of range. */
int  gpu_probe_adapter_present(int adapter);
int  gpu_probe_adapter_dxgi(int adapter, void **dxgi_adapter1);   /* AddRef */
int  gpu_probe_find_luid(uint32_t luid_low, int32_t luid_high);    /* -1 if absent */
int  gpu_probe_attach(void *device);   /* maps device -> enumerated index, -1 if none */
void gpu_probe_shutdown(void);
/* Print the PROBE line of every live adapter again. Adapters enumerated before
 * the log capture existed (render adapter chosen before player_global_init)
 * only reached stderr; player init calls this once the capture is installed. */
void gpu_probe_log_adapters(void);
/* One DXGI memory read: budget - used of the segment gpu_memory_pick
 * selects for this adapter, in MiB. 0 when absent or the query failed. */
int  gpu_probe_available_mib(int adapter, double *mib);
/* Raw IDXGIFactory1::EnumAdapters1 index of a LUID, software adapters
 * included -- the numbering QT_D3D_ADAPTER_INDEX uses. -1 if absent. The
 * order follows the primary display and changes between sessions: resolve
 * right before use. */
int  gpu_probe_dxgi_index(uint32_t luid_low, int32_t luid_high);
#endif
