# gpu_calibrate

Measures, on every hardware GPU of this machine, the capacities the open-time
GPU allocator uses (spec `docs/superpowers/specs/2026-10-21-open-time-gpu-allocator-design.md`
sections 5.2 and 5.8), writes them to `gpu_capacity.json` and prints them as
rows of the built-in table in `core/player/src/decode/gpu_capacity.c`.

```
gpu_calibrate [--clip-hevc FILE] [--clip-h264 FILE] [--out FILE]
              [--seconds 4] [--max-sessions 32] [--hevc-only]
              [--no-render | --keep-table-render] [--report] [--install DIR]
```

It runs in about 1-2 minutes. Close VMS and other GPU-heavy applications first,
because they lower the measured numbers.

## Portable package

`cmake --build build/windows --config Release --target package_gpu_calibrate`
makes `build/windows/dist/gpu_calibrate_<version>.zip`: `gpu_calibrate.exe`, the
FFmpeg runtime DLLs, `calibrate.cmd`, a short `README.txt` and the two 4K clips
in `clips/`. The package target generates the clips (needs `PLAYER_CLIP_FFMPEG`
or ffmpeg on PATH). Nothing else is needed on the target machine.

On the target machine:

1. Extract the whole zip (not from inside the zip; the path may contain
   spaces or non-ASCII characters).
2. Run `calibrate.cmd` (double-click). Do not run the exe directly: the script
   checks the FFmpeg DLLs first and reports a missing one, where the exe alone
   would just fail to start.
3. Send back `result\report_<PC>_<time>.txt`. `result\gpu_capacity.json` is the
   file the plugin reads.

`calibrate.cmd` passes `--report` and any extra arguments (for example
`calibrate.cmd --no-render`) to the tool, prints `exit=<code>` and pauses.

### `--report`

Writes `result\gpu_capacity.json` and `result\report_<PC>_<time>.txt` next to
the tool (a `--out` given explicitly decides the folder instead). The report
holds the same text as the console, the table rows and `== exit code N`.

### `--install DIR`

After the measurement, merges the result into every one of these folders under `DIR` that
contains a `player.dll` (in this order):

1. `DIR\_internal\lib_3rdparty\player-plugin\windows\qml\Player`
2. `DIR\_internal`
3. `DIR\qml\Player`
4. `DIR`

It prints `installed: <path>` for each file written. When none has a
`player.dll` it prints `not installed: no player.dll in any of these folders`,
one `tried:` line per folder, and exits 1. Writing under `Program Files` needs
an administrator prompt.

## What it measures

- **Decode (HEVC, H.264), MPix/s.** On each adapter's pooled D3D11VA device
  (the same device the plugin decodes on), N = 1, 2, 4, 8 ... sessions each
  decode the clip in a loop with no pacing for `--seconds`. A step's result is
  the total `sum(frames x width x height) / elapsed / 1e6`. The ramp stops when
  a step gains less than 5 %, or when the next step would not fit in GPU memory
  or, on integrated GPUs, in free RAM. The capacity is the peak. `other` (VP9,
  AV1, ...) is set to the H.264 value, as in the built-in table.
- **Render, MPix/s of NV12 source read.** It measures the path the plugin
  presents with on that adapter: `Nv12Shader` on Intel (vendor 0x8086, SDR
  NV12) and `VideoProcessorBlt` on the others. A 4K NV12 texture array (4
  slices) is downscaled offscreen into 480x270 BGRA targets, in batches of 32
  draws closed by a `D3D11_QUERY_EVENT`, for `--seconds`. Render capacity is
  measured on **every** adapter, because Qt's GPU at calibration time is not
  necessarily Qt's GPU later.

### Render value: three explicit choices

A file entry overrides the built-in table completely, including its render
value. Intel's table render value is 8300, so an entry without `render` would
switch the render admission term off. The tool therefore never drops a failed
render measurement silently:

| option | render written | when it cannot be done |
|--------|----------------|------------------------|
| (default) | the measured value | measurement failed: **that adapter's entry is not written**, the reason is printed, exit 1 |
| `--no-render` | none (render term off for that GPU), chosen explicitly; render is not measured | always possible |
| `--keep-table-render` | the built-in table's render value; render is not measured | no table render value for that GPU: entry refused, exit 2 |

The two options are mutually exclusive.

## Clips

Both clips must be **8-bit 4:2:0**, ideally 3840x2160 at 30 fps, and a few
seconds or longer (they loop). Clips are looked up in this order:

1. `--clip-hevc` / `--clip-h264`
2. `clips/hevc_4k30.mp4`, `clips/h264_4k30.mp4` next to the executable
   (`tools/clips/` in the SDK package), or `tools/gpu_calibrate/clips/` in the
   source tree

There is no other default: without these files, pass the clips on the command
line.

The clips are not in the repository. `package_gpu_calibrate` generates them
(needs `PLAYER_CLIP_FFMPEG` or ffmpeg on PATH). To generate them by hand, on a
machine with an ffmpeg build that has libx265/libx264:

```
ffmpeg -f lavfi -i testsrc2=size=3840x2160:rate=30 -t 10 -pix_fmt yuv420p -c:v libx265 -preset fast -b:v 20M clips/hevc_4k30.mp4
ffmpeg -f lavfi -i testsrc2=size=3840x2160:rate=30 -t 10 -pix_fmt yuv420p -c:v libx264 -preset fast -b:v 25M clips/h264_4k30.mp4
```

Camera footage gives more realistic numbers than testsrc2, because testsrc2
compresses very well. Use a camera recording when you have one.

**Missing clip rule (no invented numbers).** If a clip is missing or
unsuitable (wrong codec, not 8-bit 4:2:0), the tool writes nothing, names the
clip it needs, and exits with code 2. The one exception is `--hevc-only`: H.264
is then not measured, and each adapter's `h264`/`other` come from the built-in
table row for that GPU. An adapter with no table row is refused (no entry,
exit 2), and the other adapters are still written.

## Output

`--out` defaults to `gpu_capacity.json` next to the plugin's `player.dll`. That
is `../qml/Player/` from `tools/` in the SDK package, and the same relation in
the build tree. If `player.dll` is not found there, the file goes next to the
tool. The file is written to `<out>.tmp` and then moved over `<out>`, so a
failed run never leaves a half-written file. The tool reads the file back
through the plugin's own parser (`gpu_capacity_load_file`) before it reports
success.

```json
{"version":1,"adapters":[
  {"vendor":"0x8086","device":"0x7D67","subsys":"0x0","name":"Intel(R) Graphics","driver":"32.0.101.6913","date":"2026-10-21","hevc":6700,"h264":4500,"other":4500,"render":8300}
]}
```

The plugin matches entries by VendorId + DeviceId (+ SubSysId when it is
non-zero). `driver`, `name` and `date` are for information only and are not
used for matching. The tool writes the adapter's real SubSysId, so a file only
matches the same board model. To make an entry apply to every board with that
chip, set `"subsys":"0x0"`.

The table rows are printed in the initializer format of `table[]` in
`gpu_capacity.c` (`{vendor, dev_lo, dev_hi, hevc, h264, other, render}`, where
render 0 = none), so they can be pasted as is.

## Exit codes

| code | meaning |
|------|---------|
| 0 | every adapter measured and the file was written |
| 1 | bad arguments, no adapter, a decode or render measurement failed (that adapter's entry is not written; the others are), or the file could not be written |
| 2 | a clip is missing or unsuitable, or an entry was refused (`--hevc-only` or `--keep-table-render` without a table value) |
| 3 | free RAM < 4 GiB: refused (the tool prints the free RAM) |

## Build and install

The `gpu_calibrate` target (option `PLAYER_BUILD_GPU_CALIBRATE`, ON by default,
Windows only) compiles the core sources statically (`PLAYER_STATIC`),
`plugin/render/nv12shader.cpp`, and the fxc-compiled `nv12_present.hlsl`
headers (`player_nv12_shader_headers()` in the root `CMakeLists.txt`). Without
fxc the target is skipped, and the core build is unaffected. `cmake --install`
puts the tool, the FFmpeg runtime and this file (as `gpu_calibrate.md`) in
`tools/`.
