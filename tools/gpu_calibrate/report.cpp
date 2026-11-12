#include "report.h"

#include <cstdio>

namespace gcr {

std::string fileName(const std::string &computer, const std::tm &t) {
    std::string c;
    for (unsigned char ch : computer) {
        bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        c += ok ? static_cast<char>(ch) : '_';
    }
    if (c.empty()) c = "unknown";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d%02d%02d-%02d%02d%02d", t.tm_year + 1900,
                  t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    return "report_" + c + "_" + buf + ".txt";
}

std::string format(const Report &r) {
    std::string o;
    char buf[256];
    o += "== gpu_calibrate " + r.version + "\n";
    o += "started: " + r.startedAt + "\n";
    o += "computer: " + r.computer + "\n";
    o += "windows: " + r.windows + "\n";
    o += "cpu: " + r.cpu + "\n";
    std::snprintf(buf, sizeof buf, "ram: %.0f MiB total, %.0f MiB free\n\n", r.totalRamMiB,
                  r.freeRamMiB);
    o += buf;

    o += "== options\n";
    for (const auto &s : r.options) o += s + "\n";
    o += "\n";

    for (const auto &a : r.adapters) {
        o += "== adapter " + std::to_string(a.index) + ": " + a.name + "\n";
        std::snprintf(buf, sizeof buf,
                      "id 0x%04X:0x%04X subsys 0x%X, %s, decode engines %d, "
                      "dedicated %.0f MiB, shared %.0f MiB, driver ",
                      a.vendor, a.device, a.subsys, a.integrated ? "integrated" : "discrete",
                      a.decodeEngines, a.dedicatedMiB, a.sharedMiB);
        o += buf + a.driver + "\n";
        for (const auto &l : a.lines) o += l + "\n";
        o += std::string("entry written: ") + (a.entryWritten ? "yes" : "no") + "\n\n";
    }

    o += "== table rows (core/player/src/decode/gpu_capacity.c)\n";
    for (const auto &a : r.adapters)
        if (a.entryWritten && !a.tableRow.empty()) o += a.tableRow + "\n";
    o += "\n";

    auto probeText = [&](const BudgetProbe &p) -> std::string {
        if (p.noMonitor) return "none on this machine";
        if (!p.measured) return "not measured";
        char b[64];
        if (p.removedAt > 0)
            std::snprintf(b, sizeof b, "max %d (removed at %d)", p.removedAt - 1, p.removedAt);
        else
            std::snprintf(b, sizeof b, "no limit up to %d", p.tested);
        return b;
    };
    bool anyBudget = false;
    for (const auto &a : r.adapters)
        anyBudget = anyBudget || a.budgetOwn.measured || a.budgetOther.measured;
    if (anyBudget) {
        o += "== video budget (video objects a presenting device holds; report only)\n";
        for (const auto &a : r.adapters) {
            if (!a.budgetOwn.measured && !a.budgetOther.measured) continue;
            std::snprintf(buf, sizeof buf, "0x%04X:0x%04X ", a.vendor, a.device);
            o += buf + a.name + " driver " + a.driver + ": own monitor " + probeText(a.budgetOwn) +
                 "; other GPU's monitor " + probeText(a.budgetOther) + "\n";
        }
        o += "\n";
    }

    if (r.installRequested) {
        o += "== install\n";
        for (const auto &s : r.installLines) o += s + "\n";
        o += "\n";
    }
    o += "== exit code " + std::to_string(r.exitCode) + "\n";
    return o;
}

}  // namespace gcr
