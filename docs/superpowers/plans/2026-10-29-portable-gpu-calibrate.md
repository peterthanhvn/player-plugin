# Portable gpu_calibrate Package Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Ship `gpu_calibrate` as a zip that runs on any Windows machine with one command and writes `result\gpu_capacity.json` plus a report to send back.

**Architecture:** The measuring code in `tools/gpu_calibrate/main.cpp` is untouched. Two pure modules are split out so they can be unit-tested without a GPU:
- `report.{h,cpp}` formats the report and its file name;
- `install.{h,cpp}` finds `player.dll` folders and merges into their `gpu_capacity.json`.

`main.cpp` wires them in behind `--report` / `--install`. CMake adds a static CRT and delay-loaded FFmpeg to the existing target, a clip-generation step, and a `package_gpu_calibrate` target that zips everything.

**Tech Stack:** C++17 (MSVC), CMake ≥ 3.21, FFmpeg 7 import libs (bundled `3rdparty/FFmpeg/install`), an external ffmpeg with libx264/libx265 for the clips only, Win32 (`RtlGetVersion`, registry, `__HrLoadAllImportsForDll`).

**Spec:** `docs/superpowers/specs/2026-10-29-portable-gpu-calibrate-design.md`

## Global Constraints

- Executable name stays `gpu_calibrate.exe`. The measurement, ramp, render choice and JSON schema do not change.
- Static CRT (`MSVC_RUNTIME_LIBRARY` `MultiThreaded`) on the `gpu_calibrate` target **only**. `player.dll`, `playerqml.dll` and the tests are unchanged.
- Clips are never committed. They are generated at build time with the README's exact commands: `testsrc2=size=3840x2160:rate=30`, `-t 10`, `-pix_fmt yuv420p`. HEVC uses `-c:v libx265 -preset fast -b:v 20M`, H.264 uses `-c:v libx264 -preset fast -b:v 25M`.
- ffmpeg lookup: `PLAYER_CLIP_FFMPEG` cache var, then `find_program(ffmpeg)`, then `C:/ffmpeg/bin/ffmpeg.exe`. The bundled `3rdparty/FFmpeg` is never used for clips.
- A normal build and ctest neither run nor need the external ffmpeg. Only `package_gpu_calibrate` does.
- `--report` defaults `--out` to `<exe dir>\result\gpu_capacity.json`. Without `--report`, the current default is unchanged.
- Report name: `report_<COMPUTERNAME>_<YYYYMMDD-HHMMSS>.txt`. Characters outside `[A-Za-z0-9_-]` become `_`. The time is the run's start time, local.
- The report is written last (after `--install`) whenever measuring has started. It is not written for argument errors, exit 2 before measuring, or exit 3.
- `--install` checks, in order, `<dir>\_internal\lib_3rdparty\player-plugin\windows\qml\Player\`, `<dir>\_internal\`, `<dir>\qml\Player\` and `<dir>\`. It writes into **every** one that holds `player.dll`. The write merges this run's entries only (`gpu_capacity_merge_entries`), never overwrites a malformed target, never creates folders, and exits 1 with the paths tried when there is none or a write fails.
- Zip: `${CMAKE_BINARY_DIR}/dist/gpu_calibrate_${PROJECT_VERSION}.zip` with top folder `gpu_calibrate_${PROJECT_VERSION}/`.
- Commit trailer: `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Never stage `3rdparty/FFmpeg`.

## Review Focus

1. **The zip is unzipped under a path with spaces or Vietnamese characters** (for example `C:\Users\Nguyễn Văn\Desktop\gpu calib`). Everything must still work: `exeDir()` currently uses `GetModuleFileNameA`, which mangles non-ANSI characters. Pinned by `install_non_ascii_dir` in Task 3 and the UTF-8 `exeDir` in Task 2.
2. **`--install` into `Program Files` from a non-admin prompt.** The write must fail with a message naming the folder and suggesting an administrator prompt, and the `result\` file must be kept. Pinned by `install_read_only_target` in Task 3.
3. **The computer name has non-ASCII characters or spaces.** The report file name must stay valid ASCII. Pinned by `file_name_sanitised` in Task 2.
4. **Two runs in the same folder.** The second report must not overwrite the first, and `result\gpu_capacity.json` merges as today. Pinned by `file_name_has_seconds` in Task 2.
5. **An FFmpeg DLL is missing next to the exe** (a partial copy). The tool must print which DLL is missing instead of exiting silently. Pinned by the manual check in Task 1, Step 5, because a missing DLL cannot be simulated inside ctest.

---

### Task 1: Static CRT, delay-loaded FFmpeg, no silent exit

**Files:**
- Modify: `CMakeLists.txt` (the `gpu_calibrate` block, about lines 486-512)
- Modify: `tools/gpu_calibrate/main.cpp` (`main`, plus a new `checkFfmpegDlls()` in the anonymous namespace)

**Interfaces:**
- Produces: compile definition `GPU_CALIBRATE_DELAYLOAD="avcodec-61.dll;avformat-61.dll;..."` (semicolon list, derived at configure); `bool checkFfmpegDlls(std::string &missing)` in `main.cpp`.

- [ ] **Step 1: Baseline the current dependency**

Run: `dumpbin /dependents build\windows\Release\gpu_calibrate.exe` from a VS x64 prompt.
Expected: lists `MSVCP140.dll` and `VCRUNTIME140.dll`. This is the failure being fixed.

- [ ] **Step 2: CMake: static CRT and delay-load list**

In the `gpu_calibrate` block:
- `set_property(TARGET gpu_calibrate PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")`.
- Derive the delay-load names: for each of `avcodec avformat avfilter avutil swscale swresample`, `file(GLOB _d "${FFMPEG_ROOT}/bin/${lib}-*.dll")`. Exactly one match is required, else `FATAL_ERROR` naming the lib. Take `get_filename_component(NAME)`.
- Add `/DELAYLOAD:<name>` for each to `target_link_options`, link `delayimp.lib`, and define `GPU_CALIBRATE_DELAYLOAD="<names joined by ;>"`.
- If the link fails with `LNK1194` (data import cannot be delay-loaded), drop that one DLL from the list, leave a comment saying why, and keep the rest.

- [ ] **Step 3: `main.cpp`: probe the DLLs, catch everything**

`bool checkFfmpegDlls(std::string &missing)` splits `GPU_CALIBRATE_DELAYLOAD`. For each name it calls `__HrLoadAllImportsForDll(name)` (header `<delayimp.h>`) inside `__try/__except(EXCEPTION_EXECUTE_HANDLER)`. On the first failure it sets `missing` and returns false. The SEH must sit in a helper with no C++ objects: MSVC forbids `__try` in a function that needs unwinding.

At the very top of `main`, before argument parsing:
- if `checkFfmpegDlls` fails, print `gpu_calibrate: fatal: <name> not found next to gpu_calibrate.exe; copy the whole folder` to stderr and return 1;
- wrap the existing body in `try { ... } catch (const std::exception &e) { fprintf(stderr, "gpu_calibrate: fatal: %s\n", e.what()); return 1; } catch (...) { fprintf(stderr, "gpu_calibrate: fatal: unknown error\n"); return 1; }`.

Also make `exeDir()` Unicode-safe: `GetModuleFileNameW` → `WideCharToMultiByte(CP_UTF8)`. `fileExists` becomes `GetFileAttributesW` on the widened path. Everything downstream (`gpu_capacity_*`, FFmpeg's `avformat_open_input`) already takes UTF-8.

- [ ] **Step 4: Build and check dependencies**

Run: `cmake -S . -B build/windows` then `cmake --build build/windows --config Release --target gpu_calibrate`, then `dumpbin /dependents build\windows\Release\gpu_calibrate.exe`.
Expected: no `MSVCP140`, `VCRUNTIME140` or `api-ms-win-crt-*` entries. The FFmpeg DLLs appear under "delay load imports".

- [ ] **Step 5: Manual failure check**

Copy `build\windows\Release\gpu_calibrate.exe` alone into an empty temp folder and run it.
Expected: exit 1 and `gpu_calibrate: fatal: avcodec-61.dll not found next to gpu_calibrate.exe; copy the whole folder` (or the first missing DLL).

Then run the build-tree exe with `--help`. Expected: usage text, exit 0.

- [ ] **Step 6: Full suite and commit**

Run: `cmake --build build/windows --config Release` and `ctest -C Release` in `build/windows`.
Expected: 100% pass (34 tests).

```bash
git add CMakeLists.txt tools/gpu_calibrate/main.cpp
git commit -m "build(calibrate): static CRT, delay-loaded FFmpeg, report missing DLLs"
```

---

### Task 2: Report module

**Files:**
- Create: `tools/gpu_calibrate/report.h`, `tools/gpu_calibrate/report.cpp`
- Create: `tests/test_gpu_calibrate_report.cpp`
- Modify: `CMakeLists.txt` (new test target next to `test_gpu_calibrate_json`)

**Interfaces:**
- Produces (namespace `gcr`, header `report.h`):
  ```cpp
  struct AdapterReport {
    int index; std::string name; unsigned vendor, device, subsys;
    bool integrated; int decodeEngines; double dedicatedMiB, sharedMiB;
    std::string driver;
    std::vector<std::string> lines;  // the adapter's printed lines, verbatim, no trailing '\n'
    bool entryWritten;
    std::string tableRow;            // gpu_capacity_format_table_row output, "" when not written
  };
  struct Report {
    std::string version, startedAt /* "YYYY-MM-DD HH:MM:SS" */, computer, windows, cpu;
    double totalRamMiB, freeRamMiB;
    std::vector<std::string> options;      // "name value" lines
    std::vector<AdapterReport> adapters;
    bool installRequested;
    std::vector<std::string> installLines;
    int exitCode;
  };
  std::string fileName(const std::string &computer, const std::tm &start);
  std::string format(const Report &r);   // UTF-8, '\n' line ends
  ```

- [ ] **Step 1: Write the failing tests**

`tests/test_gpu_calibrate_report.cpp`, using the same `CHECK` macro style as `test_gpu_calibrate_json.c`:
- `file_name_sanitised`: `fileName("DESKTOP-I6422GV", tm{2026-10-29 14:05:09})` gives `"report_DESKTOP-I6422GV_20261029-140509.txt"`. `fileName("Máy Lab 1", same tm)` gives `"report_M__y_Lab_1_20261029-140509.txt"` (each UTF-8 byte outside the set becomes one `_`). `fileName("", tm)` gives `"report_unknown_20261029-140509.txt"`.
- `file_name_has_seconds`: two `tm` one second apart give different names.
- `sections_in_order`: in `format(r)`, the substrings `"== gpu_calibrate "`, `"== options"`, `"== adapter 0"`, `"== adapter 1"`, `"== table rows"`, `"== install"` and `"== exit code 0"` appear in that order. The `"== install"` header appears only when `installRequested`.
- `table_rows_verbatim`: for an adapter whose `tableRow` comes from `gpu_capacity_format_table_row` on a `GcFileEntry {0x10DE,0x1F82,0, 3400,1750,1750,0,"NVIDIA GeForce GTX 1650"}`, the `== table rows` section contains that exact string on its own line, and adapters with `entryWritten=false` contribute no row.
- `partial_run_lists_all`: two adapters, the second with `entryWritten=false` and a line `"  render measurement failed (x): entry not written"`. Both `== adapter` blocks are present, the failure line appears verbatim, `"entry written: no"` is in adapter 1, and `exitCode=1` gives `"== exit code 1"`.
- `adapter_header_fields`: adapter 0 shows `0x10DE:0x1F82 subsys 0x0`, `discrete`, `decode engines 1` and `driver 32.0.15.9716`.

CMake: `add_executable(test_gpu_calibrate_report tests/test_gpu_calibrate_report.cpp tools/gpu_calibrate/report.cpp core/player/src/decode/gpu_capacity.c)`, includes `tools/gpu_calibrate core/player/src/decode core/player/src/platform`, `add_test`, `TIMEOUT 15`.

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build build/windows --config Release --target test_gpu_calibrate_report`
Expected: compile error, `report.h` not found / `gcr::format` undefined.

- [ ] **Step 3: Implement `gcr::fileName` and `gcr::format` in `report.cpp`**

Layout of `format`, one section after another:
- `== gpu_calibrate <version>` with started, computer, windows, cpu and RAM lines;
- `== options`;
- per adapter, `== adapter N: <name>`, then the id, kind, engines, memory and driver line, then `lines` verbatim, then `entry written: yes|no`;
- `== table rows (core/player/src/decode/gpu_capacity.c)`;
- `== install`, only when requested;
- `== exit code N`.

Wording inside the sections is the builder's choice, as long as the tests' substrings hold.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest -C Release -R test_gpu_calibrate_report --output-on-failure` in `build/windows`.
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/gpu_calibrate/report.h tools/gpu_calibrate/report.cpp tests/test_gpu_calibrate_report.cpp CMakeLists.txt
git commit -m "feat(calibrate): report formatter and file name"
```

---

### Task 3: Install module

**Files:**
- Create: `tools/gpu_calibrate/install.h`, `tools/gpu_calibrate/install.cpp`
- Create: `tests/test_gpu_calibrate_install.cpp`
- Modify: `CMakeLists.txt` (new test target)

**Interfaces:**
- Consumes: `gpu_capacity_read_entries`, `gpu_capacity_merge_entries`, `gpu_capacity_write_file` and `gpu_capacity_load_file` (`gpu_capacity.h`; all take UTF-8 paths).
- Produces (namespace `gci`, header `install.h`):
  ```cpp
  std::vector<std::string> candidateDirs(const std::string &root);   // 4 dirs, spec order, '\\'-joined
  std::vector<std::string> targetDirs(const std::string &root);      // candidates holding player.dll
  /* Merges fresh into <dir>\gpu_capacity.json; 0 ok, <0 with why set. */
  int mergeInto(const std::string &dir, const GcFileEntry *fresh, int n, std::string &why);
  ```

- [ ] **Step 1: Write the failing tests**

`tests/test_gpu_calibrate_install.cpp` builds temporary trees under `GPU_CAPACITY_TEST_TMP "/install_<case>"`, creating empty files named `player.dll`:
- `candidate_order`: `candidateDirs("R")` equals `{"R\\_internal\\lib_3rdparty\\player-plugin\\windows\\qml\\Player", "R\\_internal", "R\\qml\\Player", "R"}`.
- `vms_release_both_copies`: `player.dll` in candidates 1 and 2 makes `targetDirs` return exactly those two, in that order.
- `sdk_layout`: `player.dll` only in `qml\Player` makes `targetDirs` return one entry.
- `none_found`: no `player.dll` anywhere makes `targetDirs` empty and creates no folder (check that `R\_internal` still does not exist).
- `merge_keeps_other_entries`: the target holds entries A (`0x8086:0x7D67`) and B (`0x10DE:0x1F82`). After `mergeInto(dir, {B'}, 1)` with B' `hevc=3000`, the file holds A unchanged and B with `hevc 3000`, and `gpu_capacity_load_file` returns 0 on it.
- `merge_refuses_malformed`: a target file containing `{"version":1,` gives a negative result, `why` containing `"malformed"`, and unchanged bytes.
- `install_read_only_target`: a target `gpu_capacity.json` with `FILE_ATTRIBUTE_READONLY` gives a negative result, and `why` names the folder and contains `"administrator"`.
- `install_non_ascii_dir`: root `GPU_CAPACITY_TEST_TMP "/install_Nguyễn Văn"` (UTF-8 literal) with an SDK layout. `targetDirs` finds it, and `mergeInto` writes a file that `gpu_capacity_load_file` reads back.

CMake: as Task 2, with `install.cpp`, plus `target_compile_definitions(... GPU_CAPACITY_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}")` and `/utf-8` for the source literal.

- [ ] **Step 2: Run to verify it fails**

Run: `cmake --build build/windows --config Release --target test_gpu_calibrate_install`
Expected: compile error, `install.h` not found.

- [ ] **Step 3: Implement `gci::candidateDirs`, `targetDirs`, `mergeInto` in `install.cpp`**

- File checks use `GetFileAttributesW` on UTF-8 → UTF-16 paths.
- `mergeInto` follows the same read → merge → write → load sequence as the tail of `main.cpp` (max 64 entries).
- When the write fails, `GetLastError()` is `ERROR_ACCESS_DENIED` or the target is read-only: `why` = `"cannot write <dir>\\gpu_capacity.json (access denied); run from an administrator prompt"`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest -C Release -R test_gpu_calibrate_install --output-on-failure`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/gpu_calibrate/install.h tools/gpu_calibrate/install.cpp tests/test_gpu_calibrate_install.cpp CMakeLists.txt
git commit -m "feat(calibrate): find VMS player.dll folders and merge capacity into them"
```

---

### Task 4: Wire `--report` and `--install` into `main.cpp`

**Files:**
- Modify: `tools/gpu_calibrate/main.cpp`: `Options`, `usage()`, `measureDecode`, `measureRender`, the per-adapter loop, the tail of `main`
- Modify: `CMakeLists.txt`: add `report.cpp install.cpp` to the `gpu_calibrate` sources; define `GPU_CALIBRATE_VERSION="${PROJECT_VERSION}"`

**Interfaces:**
- Consumes: `gcr::Report`, `gcr::AdapterReport`, `gcr::fileName` and `gcr::format` (Task 2); `gci::targetDirs`, `gci::candidateDirs` and `gci::mergeInto` (Task 3).

- [ ] **Step 1: Options and usage**

`Options` gains `bool report = false; std::string installDir;`. Parse `--report` and `--install DIR`. In `usage()`, add:
```
  --report           write result\gpu_capacity.json and result\report_<PC>_<time>.txt next to the tool
  --install DIR      also merge the result into the VMS (or SDK) folder DIR, next to every player.dll found
```
When `--report` is set and `--out` is empty, `o.out = exeDir() + "\\result\\gpu_capacity.json"`, and `result` is created with `CreateDirectoryW`. Both happen **before** the clip checks, so exit-2 runs create nothing else.

- [ ] **Step 2: Capture the per-adapter lines**

Add a helper `void say(gcr::AdapterReport *a, const char *fmt, ...)`. It does `vprintf` exactly as today, splits on `'\n'`, and appends non-empty lines to `a->lines` when `a` is not null. Replace the `std::printf` calls inside `measureDecode`, `measureRender` and the per-adapter loop with `say(cur, ...)`, passing the current `AdapterReport*` (null when `!o.report`). Terminal output must stay byte-identical.

- [ ] **Step 3: Fill and write the report**

- At the start of measuring (just before the adapter loop), capture `std::tm` start time, computer name (`GetComputerNameExW(ComputerNameDnsHostname)` → UTF-8), Windows (`RtlGetVersion` via `GetProcAddress(ntdll)` as `"Windows <major>.<minor> build <n>"`), CPU (`RegGetValueW` `HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0` `ProcessorNameString`), total and free RAM (`GlobalMemoryStatusEx`), and the options.
- Per adapter: fill the header fields from `GpuAdapterInfo`, plus `driver`, `entryWritten` and `tableRow` (`gpu_capacity_format_table_row`).
- After the existing write (or the "no entry measured" path), and when `--install` was given, run `gci::targetDirs`:
  - if it is empty, record each `gci::candidateDirs` path as `tried: <dir>` and set rc = 1;
  - otherwise call `mergeInto(dir, entries)` for each, with **only this run's `entries`**, recording `installed: <dir>\gpu_capacity.json` or `failed: <why>`, and set rc = 1 on any failure.
  - Print the same lines to the terminal.
- Last: when `o.report` and measuring started, set `exitCode = rc`. Write `gcr::format` to `<dir of o.out>\<gcr::fileName>` with `_wfopen(L"wb")`, and print `report: <path>`. If the report cannot be written, print `cannot write report <path>` and set rc = 1 when it was 0.
- Restructure the early `return` statements after measuring starts (`no entry measured`, malformed file, merge overflow, write failure) into `rc = …; goto finish;` or a small lambda, so that install (skipped when nothing was written) and the report still run.

- [ ] **Step 4: Manual run on this machine (2 GPUs)**

Run from `build\windows\Release`: `gpu_calibrate.exe --report --clip-hevc C:\tmp\clips\hevc_4k30.mp4 --clip-h264 C:\tmp\clips\h264_4k30.mp4`
Expected:
- exit 0;
- `result\gpu_capacity.json` with 2 entries;
- `result\report_<PC>_<time>.txt` with `== adapter 0`, `== adapter 1`, 2 table rows and `== exit code 0`;
- terminal output identical to a run without `--report`, apart from the final `report:` line.

Then run: `gpu_calibrate.exe --report --no-render --seconds 1 --max-sessions 2 --install C:\tmp\vms_copy`, where `C:\tmp\vms_copy` is a copy of `C:\source\video-management-system\dist\IRCS-VMS`.
Expected: `installed:` lines for both `_internal\lib_3rdparty\...\qml\Player` and `_internal`, and the report ends with `== install` then `== exit code 0`.

Then run with `--install C:\tmp\empty_dir`. Expected: 4 `tried:` lines, exit 1, and a report with `== exit code 1`.

- [ ] **Step 5: Full suite and commit**

Run: `ctest -C Release` → 100% pass (36 tests).

```bash
git add tools/gpu_calibrate/main.cpp CMakeLists.txt
git commit -m "feat(calibrate): --report and --install"
```

---

### Task 5: Clips, package target, field files

**Files:**
- Create: `tools/gpu_calibrate/make_clips.cmake` (`-P` script: checks encoders, runs the two encodes)
- Create: `tools/gpu_calibrate/package.cmake` (`-P` script: dumpbin check, stage, zip)
- Create: `tools/gpu_calibrate/calibrate.cmd`, `tools/gpu_calibrate/README.txt`
- Modify: `CMakeLists.txt` (inside the `gpu_calibrate` block)
- Modify: `.gitignore` if `tools/gpu_calibrate/clips/` is not ignored yet

**Interfaces:**
- Produces: target `package_gpu_calibrate` (not in `ALL`) → `${CMAKE_BINARY_DIR}/dist/gpu_calibrate_${PROJECT_VERSION}.zip`.

- [ ] **Step 1: ffmpeg lookup at configure**

`set(PLAYER_CLIP_FFMPEG "" CACHE FILEPATH "ffmpeg with libx264/libx265, used only to generate gpu_calibrate clips")`. If it is empty, use `find_program(... NAMES ffmpeg)`, then fall back to `C:/ffmpeg/bin/ffmpeg.exe` if that exists. If none is found, print `message(STATUS "gpu_calibrate: no ffmpeg for clips; package_gpu_calibrate will fail (set PLAYER_CLIP_FFMPEG)")`. This is never fatal at configure.

- [ ] **Step 2: `make_clips.cmake`**

Inputs: `-DFFMPEG=<path> -DOUT=<dir>`. If `FFMPEG` is empty or the file is missing, `message(FATAL_ERROR "package_gpu_calibrate: ffmpeg with libx264 and libx265 is needed to generate the clips; set -DPLAYER_CLIP_FFMPEG=<path to ffmpeg.exe>")`. Run `ffmpeg -hide_banner -encoders`; if `libx265` or `libx264` is missing from the output, raise the same error with `(found <path> without <enc>)`. Then run the two Global Constraints encode commands with `-y -loglevel error` into `${OUT}/hevc_4k30.mp4` and `${OUT}/h264_4k30.mp4`.

In CMake: `add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/gpu_calibrate_clips/hevc_4k30.mp4 .../h264_4k30.mp4 COMMAND ${CMAKE_COMMAND} -DFFMPEG=${PLAYER_CLIP_FFMPEG_RESOLVED} -DOUT=... -P make_clips.cmake DEPENDS make_clips.cmake)`.

- [ ] **Step 3: `calibrate.cmd` and `README.txt`**

`calibrate.cmd`, CRLF line endings:
```bat
@echo off
cd /d "%~dp0"
gpu_calibrate.exe --report %*
set rc=%ERRORLEVEL%
echo exit=%rc%
pause
exit /b %rc%
```

`README.txt` is plain ASCII, 20–30 lines. It covers:
- what the tool measures;
- the prerequisites: close VMS and GPU-heavy apps, ≥ 4 GiB free RAM;
- **extract the zip first** (do not run it from inside the zip);
- double-click `calibrate.cmd`, or run `calibrate.cmd --no-render` from cmd;
- send back `result\report_*.txt`;
- optional, from an administrator prompt: `gpu_calibrate.exe --report --install "C:\Program Files\<VMS folder>"`;
- the exit code table from `tools/gpu_calibrate/README.md`.

- [ ] **Step 4: `package.cmake` and the target**

Inputs: `-DEXE= -DRUNTIME="<;-list>" -DCLIPS= -DSRC=tools/gpu_calibrate -DSTAGE= -DZIP= -DDUMPBIN=`.

The script:
- **checks dependencies:** if `DUMPBIN` is set, runs `dumpbin /dependents EXE` and fails on `MSVCP140`, `VCRUNTIME140` or `api-ms-win-crt-`. Otherwise it warns `dumpbin not found: VC++ runtime check skipped`;
- **stages:** removes `STAGE`, then copies the exe, the runtime DLLs, `clips/*.mp4`, `calibrate.cmd` and `README.txt`;
- **zips:** `cmake -E tar cf ZIP --format=zip <stage folder name>`, run from the stage parent so the zip has one top folder.

`DUMPBIN` is found with `find_program(dumpbin HINTS ${CMAKE_LINKER} directory)`. Then add `add_custom_target(package_gpu_calibrate COMMAND ${CMAKE_COMMAND} ... -P package.cmake DEPENDS gpu_calibrate <clip outputs>)`.

- [ ] **Step 5: Build the package**

Run: `cmake -S . -B build/windows` then `cmake --build build/windows --config Release --target package_gpu_calibrate`
Expected:
- `build/windows/dist/gpu_calibrate_2.0.0.zip` exists, about 60–75 MB;
- `cmake -E tar tf` lists `gpu_calibrate_2.0.0/gpu_calibrate.exe`, the `av*`/`sw*` DLLs, `clips/hevc_4k30.mp4`, `clips/h264_4k30.mp4`, `calibrate.cmd` and `README.txt`.

Run: configure a scratch build dir with `-DPLAYER_CLIP_FFMPEG=C:/nonexistent/ffmpeg.exe`, then build `package_gpu_calibrate` in it.
Expected: fails with the `set -DPLAYER_CLIP_FFMPEG` message. Then `cmake --build <scratch> --config Release` (ALL) succeeds.

- [ ] **Step 6: Commit**

```bash
git add tools/gpu_calibrate/make_clips.cmake tools/gpu_calibrate/package.cmake tools/gpu_calibrate/calibrate.cmd tools/gpu_calibrate/README.txt CMakeLists.txt .gitignore
git commit -m "build(calibrate): package_gpu_calibrate zip with generated clips"
```

---

### Task 6: Field acceptance and docs

**Files:**
- Modify: `tools/gpu_calibrate/README.md` (sections: "Portable package", `--report`, `--install`, the clips are generated by `package_gpu_calibrate`)

- [ ] **Step 1: Clean-machine simulation**

Extract the zip to `C:\tmp\Nguyễn calib\`. In a new `cmd` with `set PATH=C:\Windows\System32;C:\Windows`, run `calibrate.cmd` and press a key at the pause.
Expected: exit 0, `result\gpu_capacity.json`, and `result\report_*.txt` listing both GPUs with 2 table rows.

- [ ] **Step 2: Install into a VMS copy and start it**

Make a fresh copy of `dist\IRCS-VMS` at `C:\tmp\vms_accept`. From the extracted folder, run `gpu_calibrate.exe --report --no-render --seconds 1 --install C:\tmp\vms_accept`. Then start `C:\tmp\vms_accept\IRCS-VMS.exe` and close it after the grid opens.
Expected: `%APPDATA%\IRCS-VMS\logs\current\IRCS-VMS_player-plugin_log.log` contains `[gpu-alloc] capacity file <path> loaded`, and both `[gpu-alloc] adapter=` lines show `source=calibration`. **Record `<path>`**, which shows the `player.dll` copy VMS loads, in the commit message.

- [ ] **Step 3: Update `tools/gpu_calibrate/README.md`**

Add the portable package workflow, the `--report`/`--install` options with the folder order, and replace "The clips are not in the repository. Generate them..." with "`package_gpu_calibrate` generates them (needs `PLAYER_CLIP_FFMPEG` or ffmpeg on PATH)". Keep the manual commands for developers.

- [ ] **Step 4: Commit**

```bash
git add tools/gpu_calibrate/README.md
git commit -m "docs(calibrate): portable package, --report and --install

Acceptance: VMS release copy loaded <path from Step 2>."
```
