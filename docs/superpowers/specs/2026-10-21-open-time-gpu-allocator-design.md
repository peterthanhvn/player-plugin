# Open-time GPU allocator (replaces runtime load measurement + governor)

Branch: `feature/open-time-gpu-allocator`, from `2028d7e` (feature/gpu-multi-adapter).
Status: design for owner review. Nothing is built until this document is approved.

## 1. Why

Measured on the owner's machine (Intel Xe iGPU + GTX 1650, 16 GB) with the
owner's 4K30 HEVC test file:

- VMS opens a whole grid at once. The plugin admits only 4 streams to the GPU
  at open (`GPU_INITIAL_STREAM_LIMIT`), then the governor promotes the rest one
  at a time (one switch per ~5-8 s). For the first minute ~16 4K streams decode
  on the CPU.
- On an iGPU a busy CPU raises the Intel 3D busy % (shared power, thermal and
  memory bandwidth): at the same 14 GPU streams, render3d read 33-46 % on a slow
  ramp (CPU idle) and 71-78 % on a burst open (CPU 46-81 %). With render as a
  promotion condition the governor stalled at 14 GPU streams; the CPU streams
  kept the CPU busy, which kept 3D high (2026-10-20 runs).
- player-sample decides every stream once, at open, from a capacity model and
  never has that CPU phase. Same file, same machine: 21 Intel + 9 NVIDIA + 10 CPU.
- The runtime subsystem also cost a string of fixes on this branch: false
  fps-collapse demotions for cameras that report fps 0, ping-pong, PDH sums
  over 100 %, stale/unknown samples.

The owner wants the plugin to place streams like player-sample: decided when
the stream opens, from known GPU capacities, without measuring load at runtime.

## 2. Goals

1. Every stream is placed **once at open**: Qt's GPU, another GPU, or the CPU.
   A burst of 40 opens is placed immediately, with no CPU warm-up phase.
2. Placement uses a **capacity model** per GPU (MPix/s per codec) from a
   built-in table of common GPUs, overridden by a per-machine calibration file.
   A GPU in neither is "uncalibrated" and gets a conservative capacity.
3. A **calibration tool** measures a new machine's GPUs and writes the
   calibration file; its output is also the source for adding GPUs to the
   built-in table in later releases.
4. Order: **fill Qt's GPU first** (zero-copy), then other GPUs, then the CPU.
5. Qt's GPU also pays a **render cost** per tile, so its 3D engine (shader
   downscale + UI) is not overcommitted by decode-only accounting.
6. Keep the **CPU gate** (software-decode concurrency limit) so the CPU is not
   overloaded.
7. Keep a light runtime guard: the **saturated flag** (as player-sample).
8. Remove the runtime load-measurement and governor subsystem and its tests.

## 3. Non-goals

- No runtime moving of running streams (no promotion, no demotion GPU<->CPU,
  no GPU<->GPU). The one exception is the device-lost fallback (5.7).
- No change to the decode paths themselves (d3d11va-qt zero-copy,
  d3d11va-shared with the secondary scaler, software), the Intel NV12 shader,
  frame_slot, RenderClock, render-adapter selection, or the Python SDK surface.
- No automatic in-app benchmark at VMS startup (calibration is a separate tool).
- No change to RAM usage per stream (pool sizes stay).

## 4. Anti-goals (would be a failure even if it "works")

- Silently over-admitting: a capacity or cost wrong by several times (e.g. a
  camera that reports fps 0 counted as 1080p25) so one GPU gets far too many
  streams and every tile on it stutters.
- A lost secondary GPU (TDR, driver update) leaving cells frozen forever.
- Breaking what VMS reads today: `decodeBackend`, `fallbackReason`, the
  `decode_backend` stat, the `[gpu-probe]` (was `[load-control] PROBE`) and `[render-adapter]`
  log lines.
- Different results on the same machine for the same grid (non-deterministic
  placement).

## 5. Design

### 5.1 What is removed

From the coupling map (all paths under `core/player/src/` unless noted):

| Removed | Notes |
|---|---|
| `decode/load_monitor.c/.h` | PDH thread. Its teardown calls `gpu_device_pool_shutdown()` and `gpu_probe_shutdown()` move to `player_global_try_deinit` (`engine/player.c`). |
| `decode/backend_governor.c/.h` | Claim/pick/finish, cooldown, Qt-adapter marks, stream attach counts. |
| `decode/adapter_health.c/.h` and `FpsHealth`/`fps_health_*` in `engine/player_video.c` (~778-856) | fps-collapse signal. |
| PDH parts of `decode/gpu_probe.c` (`gpu_probe_poll`, `gpu_probe_get`, query/counters, `GpuSample`), `gpu_counters_classify`, `gpu_sample_valid` | Enumeration, D3DKMT engine count, DXGI memory, `gpu_probe_attach`, PROBE log, `gpu_memory_pick`, `gpu_pick_render_adapter` stay. `pdh` link dropped. |
| GPU-slot part of `decode/decode_scheduler.c` (`reserve/release_gpu_slot`, `runtime_gpu_permission`, `pause_gpu_open`, `gpu_slots`) and `GPU_INITIAL_STREAM_LIMIT` | The CPU gate part stays (5.6). |
| Governor block of `video_thread` (`engine/player_video.c` ~888-1042, 1172-1174) and `stream_codec_adapters` | The codec-mask and "depth > 8 stays on Qt's GPU" rules move into the allocator request (5.3). |
| `player_switch_video_decoder` | Kept only in a reduced form for the device-lost fallback (5.7). |
| `decode_switch_request`, `hw_promotion_blocked`, `hw_decoder_unsupported_adapters` use in the claim | |
| Public `player_request_decode_backend` | No user in plugin, SDK or VMS. |
| Public `player_set_display_rate_hint` and the plugin plumbing (`displayratehint.h`, `updateDisplayRateHint`, `PlayerHandle` setter) | Only consumer was fps-collapse. |
| `GPU_*` governor constants in `load_control_config.h` (~14-76) | `LOAD_GPU_MAX_ADAPTERS` and `CPU_GATE_*` stay. |
| Tests: `test_backend_governor`, `test_adapter_health`, `test_load_monitor_wait`, `test_load_runtime`, `test_runtime_backend`, `test_display_rate_hint`; PDH parts of `test_gpu_counters` and `test_gpu_probe`; governor/slot parts of `test_hw_decoder`. `test_device_error` is rewritten (5.7). | |
| Docs: `docs/runtime-gpu-governor.md` replaced by `docs/gpu-allocator.md`; `tools/gpu_bench/bench.py` governor-log parsing removed. | |

### 5.2 Capacity model

Per GPU and codec class (H.264, HEVC, other), a decode capacity in MPix/s,
as player-sample's `allocator.c`:

- **Stream cost** = width x height x fps / 1e6. Width and height come from the
  codec parameters at open (known for every source today). If the source
  declares no frame rate (`av_guess_frame_rate` <= 0, e.g. `ahihi://` client
  streams report fps 0) or a rate above 240 (timebase guess), **fps = 30**.
  If width or height is unknown, use 3840x2160 (conservative) and log it.
- **Load** of a GPU = sum over its streams of cost / capacity[codec].
- **Admission threshold** 0.8 (as player-sample): a stream is admitted to a GPU
  only if load + cost/capacity <= 0.8.

**Capacity sources, in order (first match wins):**

1. **Calibration file** (5.8) entry for this GPU, matched by VendorId +
   DeviceId (+ SubSysId when present). The driver version is recorded in the
   file for information but **not used for matching** (controller's call: DXGI
   driver "major" is meaningless on NVIDIA and too strict on Intel).
2. **Built-in table** in the plugin: a list of common GPUs keyed by
   VendorId + DeviceId (or a DeviceId range for a family), with HEVC/H.264
   MPix/s for 8-bit 4:2:0. Initial entries: the two GPUs measured here
   (Intel Arc/Xe-LPG `0x8086:0x7D67`, GTX 1650 `0x10DE:0x1F82`) plus common
   families whose numbers come from the calibration tool (5.4); entries without
   a measured value are not invented.
3. **Uncalibrated default**: a conservative capacity per vendor class
   (player-sample used 1750 MPix/s for unknown vendors, about 7 4K30 streams).
   Logged once: `[gpu-alloc] adapter=N name=... capacity=uncalibrated`.

The capacity in use and its source (`calibration`, `table`, `uncalibrated`) is
logged at enumeration for each GPU.

### 5.3 Placement at open

One call when a stream's video decoder is configured
(`hw_decoder_configure`, `decode/hw_decoder.c` ~502, replacing the GPU-slot
gate at ~512):

```
request = { codec class, cost, bit depth, size,
            decode mode (AUTO / HARDWARE_ONLY / SOFTWARE_ONLY),
            Qt adapter (from the Qt device, may be none),
            codec support mask per adapter (gpu_device_pool_codec_mask, cached) }
ticket  = gpu_alloc_reserve(request)   -> Qt adapter | other adapter | CPU | refused
```

Rules:

- SOFTWARE_ONLY: CPU, the allocator is not touched.
- Candidates: adapters that decode this codec/profile/depth at this size, are
  not flagged saturated (5.5), pass the memory rule (VRAM for discrete GPUs;
  system RAM for integrated GPUs, as player-sample's `alloc_mem`), and stay
  within the 0.8 threshold after adding this stream.
- **Order:** Qt's adapter if it is a candidate; otherwise the candidate with
  the most headroom (`0.8 - load_after`); ties go to the lower index. This is
  "fill Qt's GPU first, then the others".
- Bit depth > 8 (P010) may only go to Qt's adapter (the secondary scaler is
  NV12-only), else CPU.
- No candidate: AUTO goes to the CPU (reason `fallback cpu (no capacity / vram / ram / saturated)`);
  HARDWARE_ONLY fails the open as it does today when no GPU is available.
- The ticket is released when the session ends (`release_resources`) and when
  `get_format` rejects the hardware format (`select_format` reject path), the
  same two places that release the GPU slot today.
- A source switch (main/sub stream, resolution change, reopen) releases the old
  ticket and reserves again with the new cost.
- `fallbackReason` / the decode-info reason carry the allocator's reason text.

The Qt adapter's GPU path is the existing d3d11va-qt zero-copy; other adapters
use the existing d3d11va-shared + secondary scaler path via
`hw_decoder_set_target_adapter` (same mechanism the governor used).

### 5.4 Render cost on Qt's GPU

Measured: on Intel with 20 tiles in VMS, the NV12 shader downscale was most of
the 3D load (render3d ~80 % with it, ~16 % without). Decode-only accounting
can therefore fill Qt's GPU's decode engine while its 3D engine saturates.

Each stream placed on Qt's adapter adds a second term to that adapter's load:

```
render_load = render_cost / render_capacity
render_cost = source_w x source_h x min(fps, maxRenderFps) / 1e6   (MPix/s read by the shader)
```

The adapter is a candidate only if **both** decode load and render load stay
within 0.8. `render_capacity` (MPix/s of NV12 source the shader path can
downscale) comes from the same sources as the decode capacity (calibration file,
table, uncalibrated default). The plugin passes `maxRenderFps` with the open
request (default 30), because the cell size is not known at open time.

Streams decoded on other GPUs or on the CPU arrive at Qt's GPU already at cell
size; their render cost is small and is not counted.

Builder's call: whether the render term uses source size (above) or a fixed
per-tile cost; source size is the default because cell size is not available
at open.

Scope (controller's call): the render term applies to every stream placed on
Qt's adapter (shader or VideoProcessor path; on NVIDIA the VP also runs on the
3D engine). The render capacity is per adapter. **If an adapter has no render
capacity from the calibration file or the table, the render term is off for
it** (decode-only, as player-sample), so an unmeasured number never becomes the
binding limit. Initial render value for the Intel GPU measured here: see
section 9 (owner decision).

### 5.5 Saturated guard (runtime, light)

As player-sample's `check_health`: about once a second each GPU stream compares
its decoded fps with the source fps (30 when undeclared). If it stays below
0.95 x source for 5 s and the packet queue is not starved, the stream's adapter
is flagged **saturated**: it accepts no new streams. Running streams are not
moved. The flag clears when any stream on that adapter closes. Logged:
`[gpu-alloc] adapter=N saturated (url)`.

### 5.6 CPU gate (kept)

`decode_scheduler_acquire/release` stay. Today its adaptive concurrency
(5..8 by CPU load) is fed only by `load_monitor`; without samples it runs at a
fixed concurrency of 5 (`CPU_GATE_MIN_CONCURRENCY`) with no spacing.
To keep the adaptive behaviour, a small CPU sampler stays: `cpu_probe` plus a
1 s timer that calls `decode_scheduler_cpu_sample` (no GPU work). This sampler
is the only periodic thread left.

`test_cpu_gate` currently expects a concurrency of 1 after a 99 % sample, which
the current clamp (minimum 5) cannot produce; it is fixed to the real rule.

### 5.7 Device lost on another GPU

Today a lost secondary device (TDR, driver reset) is recovered by the
governor's forced demotion. After removal: when `hw_decoder_device_error()`
latches (existing detection in `hw_decoder_resolve_frame` and
`hw_decoder_check_device_lost`), the video thread switches that stream to
software once (reduced `player_switch_video_decoder(is, 0)`), releases its
GPU ticket, and retries the switch at most once a second if it fails. The
stream stays on the CPU until it is reopened. Qt-device sessions keep today's
behaviour (VideoItem reopens on Qt device loss). `test_device_error` is
rewritten around this (its transfer/decode failure hooks stay).

Controller's call: an adapter whose device was lost, or that enumeration
reports removed, is **excluded** from placement (sticky, like saturated but not
cleared by a stream closing). It becomes a candidate again only when
enumeration sees it present again and `gpu_device_pool_acquire` succeeds on it
(the pool already rebuilds a removed device on the next acquire).

### 5.8 Calibration tool `gpu_calibrate`

A small console tool shipped with the SDK (`tools/gpu_calibrate`, C++, built
from the core sources plus `plugin/render/nv12shader.cpp` and the compiled
`nv12_present.hlsl` blob; Nv12Shader uses only D3D11, no Qt runtime). Render
capacity is measured on **every** hardware adapter (Qt's GPU at calibration time
is not necessarily Qt's GPU later), with the shader on adapters where the
shader path is used and with VideoProcessorBlt on the others:

- For each hardware adapter: decode a short bundled clip (HEVC 4K30 and H.264
  4K30, a few seconds each) unpaced with N parallel sessions on that adapter,
  increasing N until total decoded MPix/s stops rising; capacity = that peak.
- For Qt's-GPU render capacity: run the NV12 shader downscale offscreen on that
  adapter at a typical tile size and measure MPix/s of source read.
- Writes `gpu_capacity.json` next to the plugin (path overridable), one entry
  per adapter: VendorId, DeviceId, name, driver version, LUID-free identity,
  decode MPix/s per codec, render MPix/s, date. Prints the same as a table row
  to paste into the built-in table.
- Runs in about 1-2 minutes; refuses to run when free RAM < 4 GB.

The plugin reads `gpu_capacity.json` at enumeration; a malformed file is
ignored with a warning (table/uncalibrated values are used).

### 5.9 Logs and API kept

- Kept: `[gpu-probe] adapter=...` (enumeration; was `[load-control] PROBE`), `[render-adapter]`,
  `decodeBackend`, `fallbackReason`, `decode_backend` stat, `player_get_decode_backend`.
- New: `[gpu-alloc] adapter=N capacity hevc=... h264=... render=... source=table|calibration|uncalibrated`
  at enumeration; `[gpu-alloc] open url=... cost=... -> qt|adapter=N|cpu reason=...`
  per stream; `[gpu-alloc] adapter=N saturated`.
- Removed: `[gpu-governor] ...` and `[load-control] adapter=N probe=... decode=...` lines.

## 6. Constraints

- Global mechanism: behaves sensibly on single-GPU, NVIDIA-only, AMD, two
  discrete GPUs, no Qt D3D11 device (OpenGL/software RHI), RDP/WARP.
  Single GPU: everything that fits goes to it, rest to CPU.
- 4 decisions already fixed by the owner stay: Intel uses the shader; other GPUs
  are used automatically; Qt's GPU is preferred; render adapter chosen by the
  plugin.
- Thread safety: one allocator mutex (leaf lock), as player-sample.
- Scope: one allocator per process. VMS loads the plugin in one process (the
  second `VMS.py` process seen on 2026-10-20 does not load the player DLLs);
  several processes on the same GPUs would each admit to 0.8 independently.
  Not handled in this version.
- Never stage `3rdparty/FFmpeg`. Build with the existing CMake/MSVC setup.

## 7. Left to the builder

- Exact module/file names (suggested `decode/gpu_allocator.c/.h`), and how much
  of player-sample's `allocator.c` is ported verbatim.
- Uncalibrated default values per vendor class and the initial table rows beyond
  the two measured GPUs (only measured values may be entered).
- Calibration clip format and location; JSON schema details.
- Test layout (port player-sample's `test_allocator` cases, add order/render/
  fps-0/saturated/device-lost cases).

## 8. Acceptance (measured on this machine)

1. Burst-open 20 and 40 4K30 HEVC streams (capacity_test `-Count N` and VMS):
   placement is immediate (no CPU warm-up), Intel and NVIDIA counts are within
   the capacity model, every GPU tile >= 27 fps.
2. Same grid twice gives the same placement.
3. `ahihi://` cameras (fps 0) are costed at 30 fps (log shows cost 248.8 for 4K).
4. Disabling the secondary GPU device mid-run moves its streams to CPU within a
   few seconds; no frozen tile.
5. No `[gpu-governor]` or PDH load lines in the log; CPU gate still limits
   software concurrency.
6. `gpu_calibrate` produces a file; deleting the GTX 1650 row from the built-in
   table and running with the file gives the same placement as with the table.

## 9. Owner decision (2026-10-21): option A

Initial **render capacity for the Intel GPU** in the built-in table:
**8,300 MPix/s** (option A, from the demo slow ramp). With decode capacity
6,700 MPix/s, Intel's decode term binds first (~21 4K30 HEVC streams, like
player-sample); the render term only binds on smaller/heavier configurations.
A calibration file on a real machine replaces it. GTX 1650 has no measured
render value yet: its render term is off (decode-only) until calibrated.

The two measured sources considered:

- slow ramp in the demo (CPU idle): 20 tiles at render3d 44-60 % → about
  8,300-11,300 MPix/s → render term admits ~27-36 tiles; Intel decode (6,700,
  ~21 tiles) binds first. Intel ends at ~21, like player-sample.
- VMS with 20 tiles (UI + CPU busy): render3d ~80 % → about 6,200 MPix/s →
  render term admits ~16 tiles on Intel; the rest goes to NVIDIA and CPU.
