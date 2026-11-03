#include "install.h"

#include "gpu_capacity.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)

namespace fs = std::filesystem;

static fs::path u8path(const std::string &s) {
    return fs::u8path(s);
}
static std::string root(const char *name) {
    return std::string(GPU_CAPACITY_TEST_TMP) + "/install_" + name;
}
static void clean(const std::string &r) {
    std::error_code ec;
    for (auto &p : fs::recursive_directory_iterator(u8path(r), ec))
        SetFileAttributesW(p.path().c_str(), FILE_ATTRIBUTE_NORMAL);
    fs::remove_all(u8path(r), ec);
}
static void touch(const std::string &dir, const char *file) {
    fs::create_directories(u8path(dir));
    std::ofstream(u8path(dir) / file, std::ios::binary) << "x";
}
static void put(const std::string &path, const std::string &text) {
    std::ofstream(u8path(path), std::ios::binary) << text;
}
static std::string slurp(const std::string &path) {
    std::ifstream f(u8path(path), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}
static GcFileEntry mk(unsigned v, unsigned d, double hevc) {
    GcFileEntry e;
    std::memset(&e, 0, sizeof e);
    e.vendor = v; e.device = d; e.subsys = 0;
    e.hevc = hevc; e.h264 = 2000; e.other = 1500; e.render = 5000;
    std::snprintf(e.name, sizeof e.name, "gpu %04X", d);
    std::snprintf(e.driver, sizeof e.driver, "1.0");
    std::snprintf(e.date, sizeof e.date, "2026-10-29");
    return e;
}

int main() {
    const char *VMS = "\\_internal\\lib_3rdparty\\player-plugin\\windows\\qml\\Player";

    { /* trim */
        CHECK(gci::trimInstallDir("C:\\x\\") == "C:\\x");
        CHECK(gci::trimInstallDir("C:\\x\"") == "C:\\x");
        CHECK(gci::trimInstallDir("C:\\x\\\"") == "C:\\x");
        CHECK(gci::trimInstallDir("C:\\x") == "C:\\x");
    }

    { /* candidate_order */
        auto c = gci::candidateDirs("R");
        CHECK(c.size() == 4);
        if (c.size() == 4) {
            CHECK(c[0] == std::string("R") + VMS);
            CHECK(c[1] == "R\\_internal");
            CHECK(c[2] == "R\\qml\\Player");
            CHECK(c[3] == "R");
        }
    }
    { /* vms_release_both_copies */
        std::string r = root("both"); clean(r);
        auto c = gci::candidateDirs(r);
        touch(c[0], "player.dll"); touch(c[1], "player.dll");
        auto t = gci::targetDirs(r);
        CHECK(t.size() == 2);
        if (t.size() == 2) { CHECK(t[0] == c[0]); CHECK(t[1] == c[1]); }
    }
    { /* sdk_layout */
        std::string r = root("sdk"); clean(r);
        auto c = gci::candidateDirs(r);
        touch(c[2], "player.dll");
        auto t = gci::targetDirs(r);
        CHECK(t.size() == 1);
        if (t.size() == 1) CHECK(t[0] == c[2]);
    }
    { /* none_found */
        std::string r = root("none"); clean(r);
        fs::create_directories(u8path(r));
        CHECK(gci::targetDirs(r).empty());
        CHECK(!fs::exists(u8path(r + "/_internal")));
    }
    { /* merge_keeps_other_entries */
        std::string r = root("merge"); clean(r);
        touch(r, "player.dll");
        GcFileEntry two[2] = { mk(0x8086, 0x7D67, 6700), mk(0x10DE, 0x1F82, 1000) };
        CHECK(gpu_capacity_write_file((r + "\\gpu_capacity.json").c_str(), two, 2) == 0);
        GcFileEntry nb = mk(0x10DE, 0x1F82, 3000);
        std::string why;
        CHECK(gci::mergeInto(r, &nb, 1, why) == 0);
        GcFileEntry out[8];
        int n = gpu_capacity_read_entries((r + "\\gpu_capacity.json").c_str(), out, 8);
        CHECK(n == 2);
        if (n == 2) {
            CHECK(out[0].vendor == 0x8086 && out[0].device == 0x7D67 && out[0].hevc == 6700);
            CHECK(out[1].vendor == 0x10DE && out[1].device == 0x1F82 && out[1].hevc == 3000);
        }
        CHECK(gpu_capacity_load_file((r + "\\gpu_capacity.json").c_str()) == 0);
    }
    { /* merge_refuses_malformed */
        std::string r = root("bad"); clean(r);
        touch(r, "player.dll");
        std::string f = r + "\\gpu_capacity.json";
        put(f, "{\"version\":1,");
        GcFileEntry nb = mk(0x10DE, 0x1F82, 3000);
        std::string why;
        CHECK(gci::mergeInto(r, &nb, 1, why) < 0);
        CHECK(why.find("malformed") != std::string::npos);
        CHECK(slurp(f) == "{\"version\":1,");
    }
    { /* install_read_only_target */
        std::string r = root("ro"); clean(r);
        touch(r, "player.dll");
        std::string f = r + "\\gpu_capacity.json";
        GcFileEntry a = mk(0x8086, 0x7D67, 6700);
        CHECK(gpu_capacity_write_file(f.c_str(), &a, 1) == 0);
        std::wstring wf = fs::path(u8path(f)).wstring();
        SetFileAttributesW(wf.c_str(), FILE_ATTRIBUTE_READONLY);
        GcFileEntry nb = mk(0x10DE, 0x1F82, 3000);
        std::string why;
        CHECK(gci::mergeInto(r, &nb, 1, why) < 0);
        CHECK(why.find(r) != std::string::npos);
        CHECK(why.find("administrator") != std::string::npos);
        SetFileAttributesW(wf.c_str(), FILE_ATTRIBUTE_NORMAL);
    }
    { /* install_write_fails_without_existing_file */
        std::string r = root("nowrite"); clean(r);
        touch(r, "player.dll");
        fs::create_directories(u8path(r + "/gpu_capacity.json.tmp"));
        GcFileEntry nb = mk(0x10DE, 0x1F82, 3000);
        std::string why;
        CHECK(gci::mergeInto(r, &nb, 1, why) < 0);
        CHECK(why.find(r) != std::string::npos);
        CHECK(why.find("administrator") != std::string::npos);
        CHECK(!fs::exists(u8path(r + "/gpu_capacity.json")));
    }
    { /* install_non_ascii_dir */
        std::string r = root("Nguy\xE1\xBB\x85n V\xC4\x83n"); clean(r);
        auto c = gci::candidateDirs(r);
        touch(c[2], "player.dll");
        auto t = gci::targetDirs(r);
        CHECK(t.size() == 1);
        if (t.size() == 1) {
            GcFileEntry nb = mk(0x10DE, 0x1F82, 3000);
            std::string why;
            CHECK(gci::mergeInto(t[0], &nb, 1, why) == 0);
            CHECK(gpu_capacity_load_file((t[0] + "\\gpu_capacity.json").c_str()) == 0);
        }
    }
    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("ok\n");
    return 0;
}
