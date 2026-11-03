// Finds the folders of a VMS/SDK installation holding player.dll and merges
// measured capacity entries into their gpu_capacity.json (no FFmpeg, no D3D).
#pragma once
#include <string>
#include <vector>

#include "gpu_capacity.h"

namespace gci {

// Strips trailing backslash, slash and quote (a quoted path ending in \" swallows the quote).
std::string trimInstallDir(std::string s);

// The 4 folders that may hold player.dll, in spec order, '\'-joined.
std::vector<std::string> candidateDirs(const std::string &root);
// The candidates that hold player.dll (nothing is created).
std::vector<std::string> targetDirs(const std::string &root);
// Merges fresh into <dir>\gpu_capacity.json; 0 ok, <0 with why set.
int mergeInto(const std::string &dir, const GcFileEntry *fresh, int n, std::string &why);

}  // namespace gci
