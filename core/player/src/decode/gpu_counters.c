#include "gpu_counters.h"
#include <math.h>

void gpu_memory_pick(int integrated, GpuMemorySegment local, GpuMemorySegment non_local,
                     double *used_mib, double *budget_mib) {
    GpuMemorySegment s = (integrated && non_local.budget > 0) ? non_local : local;
    *used_mib = (double)s.usage / 1048576.0;
    *budget_mib = (double)s.budget / 1048576.0;
}

int gpu_pick_render_adapter(const GpuRenderCandidate *c, int n) {
    int best = -1;
    for (int i = 0; c && i < n; ++i) {
        double mib = isfinite(c[i].available_mib) ? c[i].available_mib : 0.0;
        double best_mib = best < 0 ? 0.0 :
            (isfinite(c[best].available_mib) ? c[best].available_mib : 0.0);
        if (best < 0 || c[i].decode_engines > c[best].decode_engines ||
            (c[i].decode_engines == c[best].decode_engines && mib > best_mib))
            best = i;
    }
    return best;
}
