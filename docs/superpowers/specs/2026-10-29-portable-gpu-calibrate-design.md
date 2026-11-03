# Portable gpu_calibrate package

**Date:** 2026-10-29 · **Status:** draft for review

## Intent

New VMS machines come with GPUs that the built-in capacity table in
`core/player/src/decode/gpu_capacity.c` does not know. On those GPUs the
allocator uses the uncalibrated default (1750 MPix/s), so it places streams
on a guess. We want to measure such a GPU in the field with one command and
bring the numbers back into `table[]`.

`tools/gpu_calibrate` already measures exactly what the allocator needs, with
the plugin's own decode and present code. What it lacks is portability:
- On another machine it exited silently because `MSVCP140.dll` (VC++
  runtime) was missing.
- The two test clips are not shipped.
- The default output path assumes the SDK layout (`../qml/Player/`).
- The results exist only in terminal output.

This project packages the existing tool so that it runs on any Windows
machine from a zip, and writes a report to send back. It does not change how
the tool measures.

## Goals

1. One zip, `gpu_calibrate_<version>.zip`. Unzip it anywhere (a USB stick
   too), run `calibrate.cmd` or `gpu_calibrate.exe --report`, and it works:
   - VMS does not have to be installed;
   - no VC++ Redistributable;
   - no clips to fetch.
2. Results land in `result\` next to the exe:
   - `gpu_capacity.json`, in the format the plugin reads unchanged;
   - `report_<COMPUTERNAME>_<YYYYMMDD-HHMMSS>.txt`, the file to send back.
     It holds what is needed to add a table row.
3. `--install <VMS dir>` copies the measured file next to that installation's
   `player.dll`, so the machine uses the measured values at the next VMS
   start.
4. Every failure prints a clear reason before it exits (no more silent exit).

## Non-goals

- Integrating calibration into VMS: no run at startup, no Settings button,
  no installer step.
- Re-reading the capacity file at runtime (the plugin still reads it once per
  process).
- Statically linking FFmpeg. Its DLLs ship in the zip.
- Changing the measurement, the ramp, the render choice, or the JSON schema.

## Anti-goals

- A second measuring code path that drifts from what the plugin really does.
  The packaged exe is the same `gpu_calibrate` target.
- Clips committed to git. The user chose to generate them at build time.
- A package that "succeeds" with invented numbers when a clip or a
  measurement is missing. The existing refusal rules stay.

## Decided by the user

- Executable name stays `gpu_calibrate.exe`.
- Clips are synthetic `testsrc2`, **generated with ffmpeg at build time**,
  never stored in the repository.
- Delivery is a standalone command-line package for field machines.

## Design

### 1. Static CRT

`gpu_calibrate` is built with the static MSVC runtime
(`MSVC_RUNTIME_LIBRARY MultiThreaded`, i.e. `/MT`; `cmake_minimum_required` is
3.21, so the `CMAKE_MSVC_RUNTIME_LIBRARY`/target property is available). This
applies to that target only. `player.dll`, `playerqml.dll` and the tests keep
their current runtime.

The tool compiles the core statically (`PLAYER_CORE_SOURCES`, `PLAYER_STATIC`)
and links FFmpeg through import libraries, so `/MT` on this target is enough.
FFmpeg DLLs are MinGW builds and use their own runtime (`libwinpthread-1.dll`
etc., already in `PLAYER_RUNTIME_FILES`).

**Acceptance:** `dumpbin /dependents gpu_calibrate.exe` lists no
`MSVCP140*.dll`, `VCRUNTIME140*.dll` or `api-ms-win-crt-*`. A check script
asserts this in the package step (see 5).

### 2. Clips generated at build time

Two clips, written to `${CMAKE_BINARY_DIR}/gpu_calibrate_clips/`:

| file | encoder | settings |
|------|---------|----------|
| `hevc_4k30.mp4` | libx265 | `testsrc2=size=3840x2160:rate=30`, 10 s, `-pix_fmt yuv420p`, `-preset fast -b:v 20M` |
| `h264_4k30.mp4` | libx264 | same source, 10 s, `-preset fast -b:v 25M` |

These are the exact commands in `tools/gpu_calibrate/README.md`, which
produced the clips behind the measured table rows. The measuring window comes
from `--seconds`. The clip, however, loops by seeking at EOF, so its length is
part of the measurement. It stays at 10 s (about 25 + 33 MB) so that packaged
numbers stay comparable with the existing rows. *(My call: a 4 s clip was
considered for size and rejected for this reason.)*

ffmpeg lookup, first match wins:
1. the CMake cache variable `PLAYER_CLIP_FFMPEG` (FILEPATH);
2. `ffmpeg` on PATH (`find_program`);
3. `C:/ffmpeg/bin/ffmpeg.exe`.

The bundled `3rdparty/FFmpeg` build is not used: it has no libx264/libx265.

The clips are a custom command with the ffmpeg path and the encode settings
as inputs, so they rebuild only when those change. They are a dependency of
the package target only. A normal build (`cmake --build`, ctest) neither runs
ffmpeg nor needs it.

If no ffmpeg is found, or the one found lacks `libx265`/`libx264` (checked
with `ffmpeg -hide_banner -encoders`), the **package target** fails with a
message naming the variable to set, for example:

```
package_gpu_calibrate: ffmpeg with libx264 and libx265 is needed to generate
the clips; set -DPLAYER_CLIP_FFMPEG=<path to ffmpeg.exe>
```

The rest of the build is unaffected. Configure prints only a STATUS line when
ffmpeg is missing.

Existing developer lookup (`tools/gpu_calibrate/clips/`,
`GPU_CALIBRATE_SOURCE_DIR`) stays as is, so running from the build tree still
works with hand-made clips.

### 3. `--report`

New option. With `--report`:
- `--out` defaults to `<exe dir>\result\gpu_capacity.json`. `result\` is
  created; an explicit `--out` still wins. Without `--report` the current
  default (next to the SDK's `player.dll`) is unchanged.
- Once measuring has started, the tool always writes
  `<dir of --out>\report_<COMPUTERNAME>_<YYYYMMDD-HHMMSS>.txt`. That includes
  runs where no entry could be written (every adapter failed or was refused,
  exit 1 or 2), because those are the runs the field most needs to send
  back. The local time
  is the run's start time. COMPUTERNAME characters outside `[A-Za-z0-9_-]`
  become `_`.
- Report contents, plain UTF-8 text, in this order:
  1. a header: tool version (project `VERSION`), date and time, computer
     name, Windows version (build number from `RtlGetVersion`), CPU name
     (registry `HARDWARE\DESCRIPTION\System\CentralProcessor\0\ProcessorNameString`),
     total and free RAM;
  2. the options used (clip paths, `--seconds`, `--max-sessions`, the render
     choice);
  3. per adapter: index, name, vendor/device/subsys (hex), integrated, decode
     engines, dedicated/shared memory, driver version, every decode ramp step
     (`N`, MPix/s), the HEVC/H.264 result, the render result or the reason it
     was skipped or refused, and whether an entry was written;
  4. the `table[]` rows of the measured adapters, exactly as the tool already
     prints them (`gpu_capacity_format_table_row`);
  5. the `--install` result when it was requested: each folder written, or
     the paths tried and why it failed;
  6. the final exit code.

  The report is written **last**, after `--install`, so its exit code is the
  process's exit code.
- The report is not written for argument errors,
  missing clips (exit 2 before measuring), or the free-RAM refusal (exit 3).
  Those print their reason only.

Terminal output stays as it is today. The report repeats it in a stable,
file-friendly form.

### 4. `--install <dir>`

New option, valid with or without `--report`. After a successful write, the
tool checks these folders under `<dir>` for a `player.dll`:
1. `<dir>\_internal\lib_3rdparty\player-plugin\windows\qml\Player\` (VMS
   release: the copy next to `playerqml.dll`);
2. `<dir>\_internal\` (VMS release: PyInstaller places a second `player.dll`
   here, see `build.sh`);
3. `<dir>\qml\Player\` (SDK layout);
4. `<dir>\` (a plain folder).

A VMS release ships two identical `player.dll` copies (1 and 2). The plugin
reads `gpu_capacity.json` from the folder of whichever copy the process
loaded (`gpu_capacity_default_path`), and that can depend on load order. So
the tool installs into **every** listed folder that holds a `player.dll`,
instead of guessing one. *(My call: writing both is cheap and cannot pick the
wrong one.)*

Install is a **merge into each target's own file**, not a file copy:
- The target's existing `gpu_capacity.json`, if any, is read.
- The entries measured **in this run** replace the matching
  vendor/device/subsys entries. Every other target entry is kept. This is the
  `gpu_capacity_merge_entries` the tool already uses.
- Leftover entries of earlier runs in `result\` are not carried into the
  target.
- A malformed target file is not overwritten (same rule as today).
- Each written file is read back with `gpu_capacity_load_file`.

If no listed folder holds a `player.dll`, or any write fails (for example no
write access under Program Files), the tool prints the paths it tried and the
reason, and exits 1. The `result\` file is kept. `--install` never creates a
plugin folder.

### 5. Package target `package_gpu_calibrate`

Not part of `ALL`. Builds `gpu_calibrate` and the clips, then produces
`${CMAKE_BINARY_DIR}/dist/gpu_calibrate_<PROJECT_VERSION>.zip`:

```
gpu_calibrate_<version>/
  gpu_calibrate.exe
  <PLAYER_RUNTIME_FILES>          every DLL in FFMPEG_ROOT/bin, as installed today
                                  (a few the tool does not link; harmless)
  clips/hevc_4k30.mp4
  clips/h264_4k30.mp4
  calibrate.cmd
  README.txt
```

- `calibrate.cmd`: `cd /d "%~dp0"`, run `gpu_calibrate.exe --report %*`,
  print `exit=%ERRORLEVEL%`, then `pause` so a double-click shows the result.
  The batch file returns the tool's exit code.
- `README.txt`: short field instructions, plain text. It covers:
  - close VMS and GPU-heavy apps;
  - 4 GiB free RAM;
  - double-click `calibrate.cmd`, or run it from cmd with options;
  - send back `result\report_*.txt`;
  - optionally run `gpu_calibrate.exe --report --install "C:\Program Files\<VMS>"`
    from an administrator prompt.
- Before zipping, the step checks with `dumpbin` (from the MSVC toolchain in
  use) that the exe has no VC++ runtime dependency, and fails otherwise.
  When `dumpbin` is not found, the check is skipped with a warning.
- Zip is made with `cmake -E tar cf ... --format=zip`.

The existing `install()` rules for `tools/` stay. The SDK package keeps
shipping the tool as today, and it now benefits from the static CRT too.

### 6. Error visibility

> Note (2026-10-29): delay-load was dropped because the FFmpeg import libs are
> MinGW dlltool-style (MSVC LNK4199). `calibrate.cmd` checks the FFmpeg DLLs
> before launch and maps exit -1073741515; running the exe directly from a
> partial copy shows the Windows loader error. The text below is the original
> design (delay-load, `__HrLoadAllImportsForDll`).

- An unhandled C++ exception, or a failure to load an FFmpeg DLL, must not end
  the process silently. `main` catches `std::exception` and `...`, prints
  `gpu_calibrate: fatal: <what>`, and exits 1.
- A missing FFmpeg DLL is a loader error before `main` runs, so the tool
  cannot report it. FFmpeg is therefore linked with delay-load. The
  `/DELAYLOAD:<name>` list is **derived at configure time** from the FFmpeg
  DLL names in `FFMPEG_ROOT/bin` (the `-NN` suffixes), so it never hardcodes
  a major version. `main` first calls a probe
  (`__HrLoadAllImportsForDll` for each FFmpeg DLL) and, on failure, prints
  which DLL is missing and that it must sit next to the exe. Then it exits 1.
- `calibrate.cmd` always prints the exit code and pauses.

## Tests

- `test_gpu_calibrate_report` (new, ctest, no GPU needed): covers the report
  writer, which is pure functions moved out of `main.cpp` into
  `tools/gpu_calibrate/report.{h,cpp}`:
  - sanitising the file name;
  - section order;
  - table rows identical to `gpu_capacity_format_table_row`;
  - a partial run (one adapter refused) still lists both adapters.
- `test_gpu_calibrate_install` (new, ctest): covers `player.dll` discovery
  against temporary directory trees for the three layouts, with layout 1
  taking priority, plus "not found" (paths listed, no file created).
- The existing `test_gpu_calibrate_json` and `test_gpu_calibrate_render`
  stay unchanged.
- Manual acceptance on this machine:
  1. `cmake --build build/windows --config Release --target package_gpu_calibrate`
     produces the zip;
  2. unzip it to a folder outside the build tree, with PATH reduced to
     `C:\Windows\System32`;
  3. run `calibrate.cmd`. It gives exit 0, `result\gpu_capacity.json`, and a
     report listing both GPUs;
  4. run `--install` against a copy of the VMS release `dist` tree, then
     start that VMS. Its plugin log must show `capacity file <path> loaded`
     and `source=calibration`. The printed path also shows which `player.dll`
     copy was loaded; record it in the plan's results.

## Left to the builder

- Exact wording of messages and of `README.txt`.
- How ramp steps are collected for the report (for example a small struct
  filled where the tool already prints them).
- Whether the clip custom command is a CMake script (`-P`) or inline
  `COMMAND`s.
