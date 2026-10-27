#ifndef GPU_COUNTERS_H
#define GPU_COUNTERS_H
/* Pure memory-segment choice and render-adapter pick. No Windows
 * dependency, so it is unit-testable without a GPU. */
#include <stdint.h>
typedef struct GpuMemorySegment { uint64_t budget, usage; } GpuMemorySegment;
/* Discrete: LOCAL. Integrated: NON_LOCAL, falling back to LOCAL when the
 * NON_LOCAL budget is 0 (Intel UMA). Results in MiB. */
void gpu_memory_pick(int integrated, GpuMemorySegment local, GpuMemorySegment non_local,
                     double *used_mib, double *budget_mib);
/* Qt's render adapter candidate. decode_engines = D3DKMT VIDEO_DECODE nodes
 * (0 when the query failed); available_mib = budget - used of the segment
 * gpu_memory_pick chose. */
typedef struct GpuRenderCandidate { int decode_engines; double available_mib; } GpuRenderCandidate;
/* Most video-decode engines wins, ties go to more available memory, remaining
 * ties to the lower index. Measured figures only, no vendor table.
 * Returns the index, -1 when n <= 0. */
int gpu_pick_render_adapter(const GpuRenderCandidate *c, int n);
#endif
