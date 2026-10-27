#ifndef RENDER_ADAPTER_H
#define RENDER_ADAPTER_H
/* Qt's render GPU, chosen once per process during player_global_init (like
 * player_log_init): on 2+ GPUs QT_D3D_ADAPTER_INDEX is set to the adapter with
 * the most video-decode engines before Qt creates its QRhi (qrhid3d11.cpp
 * reads the variable in QRhiD3D11::create, i.e. when the first Qt Quick
 * window/QQuickWidget initialises, not at QApplication construction). */
#include <stdint.h>
#include "player.h"

typedef struct RenderAdapterCandidate {
  uint32_t luid_low; int32_t luid_high;
  int decode_engines; double available_mib;
  char name[128];                        /* UTF-8 */
} RenderAdapterCandidate;

typedef enum RenderAdapterWarning {
  RENDER_ADAPTER_WARN_NONE = 0,
  RENDER_ADAPTER_WARN_GARBAGE,           /* PLAYER_RENDER_ADAPTER unparsable */
  RENDER_ADAPTER_WARN_STALE,             /* well formed, LUID absent this boot */
  RENDER_ADAPTER_WARN_SINGLE_GPU_OVERRIDE /* override set on a one-GPU machine: ignored */
} RenderAdapterWarning;

typedef struct RenderAdapterDecision {
  int pick;                              /* candidate index, -1 = set nothing */
  int reason;                            /* PlayerRenderAdapterReason */
  int warning;                           /* RenderAdapterWarning */
} RenderAdapterDecision;

/* Pure. qt_env = QT_D3D_ADAPTER_INDEX (NULL when unset), override =
 * PLAYER_RENDER_ADAPTER (NULL/blank, "off" any case, or strict
 * "0x<high>:0x<low>"). Order: preset, off, none, single GPU, override,
 * recommended (gpu_pick_render_adapter). */
RenderAdapterDecision render_adapter_decide(const RenderAdapterCandidate *c, int n,
                                            const char *qt_env, const char *override);
/* Strict "0x<1-8 hex>:0x<1-8 hex>" (the PROBE log format); 0:0 rejected. */
int render_adapter_parse_luid(const char *text, uint32_t *luid_low, int32_t *luid_high);

/* Once per process, thread-safe, never fails the caller (returns 0). Probes
 * the adapters, decides, sets QT_D3D_ADAPTER_INDEX in the CRT and the OS
 * environment block and logs one "[render-adapter] chosen=" line. */
int render_adapter_init(void);
/* Plugin side, before init: 0 = Qt already created its render device. */
void render_adapter_set_in_time(int in_time);

/* Test seams. NULL restores the real probe (gpu_probe_*). */
typedef int (*RenderAdapterEnumerateFn)(RenderAdapterCandidate *out, int max);
typedef int (*RenderAdapterIndexFn)(uint32_t luid_low, int32_t luid_high);
void render_adapter_debug_set_source(RenderAdapterEnumerateFn enumerate,
                                     RenderAdapterIndexFn dxgi_index);
void render_adapter_debug_reset(void);
#endif
