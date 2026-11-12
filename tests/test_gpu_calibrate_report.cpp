#include "report.h"

#include "gpu_capacity.h"

#include <cstdio>
#include <cstring>
#include <string>

static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)

static std::tm mk(int sec) {
    std::tm t{};
    t.tm_year = 126; t.tm_mon = 9; t.tm_mday = 29; t.tm_hour = 14; t.tm_min = 5; t.tm_sec = sec;
    return t;
}

static gcr::AdapterReport adapter(int i, bool written, const char *row) {
    gcr::AdapterReport a;
    a.index = i; a.name = i ? "Second GPU" : "NVIDIA GeForce GTX 1650";
    a.vendor = 0x10DE; a.device = 0x1F82; a.subsys = 0;
    a.integrated = false; a.decodeEngines = 1;
    a.dedicatedMiB = 4096; a.sharedMiB = 8000; a.driver = "32.0.15.9716";
    a.lines.push_back("  line of adapter");
    a.entryWritten = written; a.tableRow = row;
    return a;
}

static size_t pos(const std::string &s, const char *n, size_t from = 0) {
    return s.find(n, from);
}

int main() {
    /* file_name_sanitised, file_name_has_seconds */
    CHECK(gcr::fileName("DESKTOP-I6422GV", mk(9)) == "report_DESKTOP-I6422GV_20261029-140509.txt");
    CHECK(gcr::fileName("Máy Lab 1", mk(9)) == "report_M__y_Lab_1_20261029-140509.txt");
    CHECK(gcr::fileName("a.b", mk(9)) == "report_a_b_20261029-140509.txt");
    CHECK(gcr::fileName("", mk(9)) == "report_unknown_20261029-140509.txt");
    CHECK(gcr::fileName("a", mk(9)) != gcr::fileName("a", mk(10)));

    GcFileEntry e{};
    e.vendor = 0x10DE; e.device = 0x1F82; e.hevc = 3400; e.h264 = 1750; e.other = 1750;
    std::snprintf(e.name, sizeof e.name, "NVIDIA GeForce GTX 1650");
    char row[256];
    CHECK(gpu_capacity_format_table_row(&e, row, sizeof row) > 0);

    /* sections_in_order, table_rows_verbatim, adapter_header_fields */
    gcr::Report r;
    r.version = "1.0"; r.startedAt = "2026-10-29 14:05:09"; r.computer = "PC";
    r.adapters.push_back(adapter(0, true, row));
    r.adapters.push_back(adapter(1, true, "SECOND_ROW"));
    r.installRequested = true; r.installLines.push_back("installed");
    std::string s = gcr::format(r);
    const char *order[] = {"== gpu_calibrate ", "== options", "== adapter 0", "== adapter 1",
                           "== table rows", "== install", "== exit code 0"};
    size_t p = 0; bool ordered = true;
    for (const char *n : order) {
        size_t q = pos(s, n, p);
        if (q == std::string::npos) { ordered = false; break; }
        p = q;
    }
    CHECK(ordered);
    r.installRequested = false;
    CHECK(pos(gcr::format(r), "== install") == std::string::npos);

    CHECK(pos(s, (std::string("\n") + row + "\n").c_str(), pos(s, "== table rows")) != std::string::npos);
    /* the written adapter 1 of report s contributes its row, inside the table-rows section */
    {
        size_t sr = pos(s, "SECOND_ROW", pos(s, "== table rows"));
        CHECK(sr != std::string::npos && sr < pos(s, "== exit code"));
    }

    CHECK(pos(s, "0x10DE:0x1F82 subsys 0x0") != std::string::npos);
    CHECK(pos(s, "discrete") != std::string::npos);
    CHECK(pos(s, "decode engines 1") != std::string::npos);
    CHECK(pos(s, "driver 32.0.15.9716") != std::string::npos);

    /* partial_run_lists_all */
    gcr::Report q;
    q.adapters.push_back(adapter(0, true, row));
    q.adapters.push_back(adapter(1, false, "SHOULD_NOT_APPEAR"));
    q.adapters[1].lines.push_back("  render measurement failed (x): entry not written");
    q.exitCode = 1;
    std::string t = gcr::format(q);
    CHECK(pos(t, "== adapter 0") != std::string::npos);
    CHECK(pos(t, "== adapter 1") != std::string::npos);
    CHECK(pos(t, "  render measurement failed (x): entry not written") != std::string::npos);
    CHECK(pos(t, "entry written: no", pos(t, "== adapter 1")) != std::string::npos);
    CHECK(pos(t, "== exit code 1") != std::string::npos);
    size_t tr = pos(t, "== table rows");
    CHECK(pos(t, row, tr) != std::string::npos);
    CHECK(pos(t, "SHOULD_NOT_APPEAR") == std::string::npos);

    /* video_budget_section: absent unless measured; per measured adapter one
     * line with both placements: own monitor, other GPU's monitor (cross-
     * adapter); "max N" from a removal, "no limit up to N", "no monitor" */
    CHECK(pos(t, "== video budget") == std::string::npos);
    {
        gcr::Report b;
        b.adapters.push_back(adapter(0, false, ""));
        b.adapters[0].vendor = 0x8086; b.adapters[0].device = 0x7D67;
        b.adapters[0].name = "Intel(R) Graphics"; b.adapters[0].driver = "32.0.101.8860";
        b.adapters[0].budgetOwn = {true, false, 0, 96};
        b.adapters[0].budgetOther = {true, false, 30, 29};
        b.adapters.push_back(adapter(1, false, ""));
        b.adapters[1].budgetOwn = {true, false, 0, 64};
        b.adapters[1].budgetOther = {true, false, 0, 64};
        b.adapters.push_back(adapter(2, false, ""));  /* one monitor only: no other-GPU monitor */
        b.adapters[2].name = "Single GPU";
        b.adapters[2].budgetOwn = {true, false, 0, 96};
        b.adapters[2].budgetOther = {false, true, 0, 0};
        b.adapters.push_back(adapter(3, false, ""));  /* not measured: no line */
        b.adapters[3].name = "NOT_MEASURED_GPU";
        std::string u = gcr::format(b);
        size_t vb = pos(u, "== video budget");
        CHECK(vb != std::string::npos);
        CHECK(vb > pos(u, "== table rows") && vb < pos(u, "== exit code"));
        CHECK(pos(u, "0x8086:0x7D67 Intel(R) Graphics driver 32.0.101.8860: own monitor no limit up "
                     "to 96; other GPU's monitor max 29 (removed at 30)", vb) != std::string::npos);
        CHECK(pos(u, "Second GPU driver 32.0.15.9716: own monitor no limit up to 64; other GPU's "
                     "monitor no limit up to 64", vb) != std::string::npos);
        CHECK(pos(u, "Single GPU driver 32.0.15.9716: own monitor no limit up to 96; other GPU's "
                     "monitor none on this machine", vb) != std::string::npos);
        CHECK(pos(u, "NOT_MEASURED_GPU driver", vb) == std::string::npos);
    }

    return failures ? 1 : 0;
}
