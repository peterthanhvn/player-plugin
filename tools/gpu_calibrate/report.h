// Pure text report of a gpu_calibrate run (no Win32, no FFmpeg).
#pragma once
#include <ctime>
#include <string>
#include <vector>

namespace gcr {

// One video-budget probe (video_budget.h): the window on one placement.
struct BudgetProbe {
    bool measured = false;
    bool noMonitor = false;  // that placement does not exist on this machine
    int removedAt = 0;       // 0: no removal
    int tested = 0;
};

struct AdapterReport {
    int index = 0;
    std::string name;
    unsigned vendor = 0, device = 0, subsys = 0;
    bool integrated = false;
    int decodeEngines = 0;
    double dedicatedMiB = 0, sharedMiB = 0;
    std::string driver;
    std::vector<std::string> lines;  // printed lines verbatim, no trailing '\n'
    bool entryWritten = false;
    std::string tableRow;            // "" when not written
    // video-object budget when presenting (video_budget.h); report only
    BudgetProbe budgetOwn;    // window on this GPU's own monitor
    BudgetProbe budgetOther;  // window on a monitor of another GPU (cross-adapter)
};

struct Report {
    std::string version, startedAt /* "YYYY-MM-DD HH:MM:SS" */, computer, windows, cpu;
    double totalRamMiB = 0, freeRamMiB = 0;
    std::vector<std::string> options;  // "name value" lines
    std::vector<AdapterReport> adapters;
    bool installRequested = false;
    std::vector<std::string> installLines;
    int exitCode = 0;
};

// "report_<computer>_<YYYYMMDD-HHMMSS>.txt"; bytes outside [A-Za-z0-9_-] -> '_'.
std::string fileName(const std::string &computer, const std::tm &start);
// UTF-8, '\n' line ends.
std::string format(const Report &r);

}  // namespace gcr
