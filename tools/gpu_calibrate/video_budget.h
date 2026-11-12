// Video-object budget of a GPU driver when presenting (gpu_calibrate).
//
// Seen on Intel Arrow Lake (0x7D67, driver 32.0.101.8860) with a second GPU:
// a D3D11 device whose window sits on a monitor scanned out by ANOTHER GPU
// (cross-adapter present) is removed (DXGI_ERROR_DRIVER_INTERNAL_ERROR) at the
// next Present once it holds 30 video objects; every ID3D11VideoProcessor and
// every FFmpeg D3D11VA decoder counts one, whatever the codec or resolution,
// and every Create call succeeds. With the window on the GPU's own monitor
// there is no such limit (128 measured). No D3D11 or DXGI cap reports it, so it
// is measured: video processors are created one at a time on a device with a
// hidden window and a flip swap chain, presenting after each, until removal.
// A hidden window counts as the monitor it is placed on (measured), so each
// probe places it on the monitor it tests.
#pragma once
#include <string>

#include "budget_plan.h"

struct IDXGIAdapter1;

namespace gvb {

struct Result {
    bool ran = false;      // false: could not set up (see error), or no such monitor
    bool noMonitor = false;  // the placement does not exist on this machine
    int removedAt = 0;     // video processor count at which the device was removed; 0 = none
    int tested = 0;        // video processors held without removal
    std::string stop;      // why the probe ended without a removal ("" when removed or max reached)
    std::string error;     // setup failure
    unsigned long hr = 0;  // removal reason (DXGI error) when removedAt > 0
};

// Every monitor of the desktop with the adapter that scans it out.
std::vector<Monitor> monitors();

// Runs on its own device (never the plugin's pooled ones), its hidden window
// on a monitor chosen by `placement` among `mons`. maxObjects >= 1.
Result measure(IDXGIAdapter1 *adapter, Placement placement, const std::vector<Monitor> &mons,
               int maxObjects);

}  // namespace gvb
