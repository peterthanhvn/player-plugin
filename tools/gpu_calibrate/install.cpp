#include "install.h"

#include <windows.h>

#include <cstdio>

namespace gci {

std::string trimInstallDir(std::string s) {
    while (!s.empty() && (s.back() == '\\' || s.back() == '/' || s.back() == '"')) s.pop_back();
    return s;
}

static std::wstring widen(const std::string &s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}

static bool fileExists(const std::string &path) {
    DWORD a = GetFileAttributesW(widen(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::vector<std::string> candidateDirs(const std::string &root) {
    return {root + "\\_internal\\lib_3rdparty\\player-plugin\\windows\\qml\\Player",
            root + "\\_internal", root + "\\qml\\Player", root};
}

std::vector<std::string> targetDirs(const std::string &root) {
    std::vector<std::string> out;
    for (const auto &d : candidateDirs(root))
        if (fileExists(d + "\\player.dll")) out.push_back(d);
    return out;
}

int mergeInto(const std::string &dir, const GcFileEntry *fresh, int n, std::string &why) {
    const std::string path = dir + "\\gpu_capacity.json";
    const int maxEntries = 64;
    std::vector<GcFileEntry> old(maxEntries), merged(maxEntries);
    int nold = gpu_capacity_read_entries(path.c_str(), old.data(), maxEntries);
    if (nold == GC_READ_MALFORMED) {
        why = path + " exists but is malformed: not overwritten (its entries would be lost); "
                     "fix or delete it first";
        return -1;
    }
    if (nold < 0) nold = 0;
    std::vector<unsigned char> replaced(size_t(nold) + 1, 0);
    const int nmerged = gpu_capacity_merge_entries(old.data(), nold, fresh, n, merged.data(),
                                                   maxEntries, replaced.data());
    if (nmerged < 0) {
        why = "too many entries for " + path + " (max 64)";
        return -2;
    }
    if (gpu_capacity_write_file(path.c_str(), merged.data(), nmerged) != 0) {
        /* GetLastError() is not reliable here (the writer cleans up its temp file after
         * failing), so every write failure carries the administrator hint. */
        why = "cannot write " + path +
              "; if the folder is under Program Files, run from an administrator prompt";
        return -3;
    }
    if (gpu_capacity_load_file(path.c_str()) < 0) {
        why = "cannot read back " + path + " after writing";
        return -4;
    }
    return 0;
}

}  // namespace gci
