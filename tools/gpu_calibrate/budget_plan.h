// Which monitor each video-budget probe of gpu_calibrate puts its hidden
// window on (pure: no Win32, no DXGI). See video_budget.h.
#pragma once
#include <vector>

namespace gvb {

struct Monitor {
    int x = 0, y = 0;           // top-left of the desktop rectangle
    unsigned luidLow = 0;       // adapter that scans it out (DXGI output owner)
    int luidHigh = 0;
};

enum class Placement {
    Own,    // the window sits on a monitor of the measured GPU
    Other,  // on a monitor scanned out by another GPU (cross-adapter present)
};

struct Spot {
    bool found = false;  // false: no such monitor on this machine
    int x = 0, y = 0;    // a point inside that monitor, for CreateWindow
};

// First monitor that matches; deterministic (input order).
Spot pickSpot(const std::vector<Monitor> &monitors, unsigned luidLow, int luidHigh, Placement p);

}  // namespace gvb
