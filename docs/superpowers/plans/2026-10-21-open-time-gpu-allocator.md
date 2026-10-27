# Open-time GPU Allocator Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Place every stream once at open (Qt's GPU → other GPU → CPU) from a capacity model, and remove the runtime load-measurement + governor subsystem.

**Architecture:** A pure-C allocator (`gpu_allocator`, ported from player-sample `allocator.c`) holds per-adapter decode/render capacity and load; `hw_decoder_configure` reserves a ticket instead of a GPU slot and opens on Qt's device or a pooled secondary device accordingly. Capacities come from a calibration JSON, then a built-in table, then a conservative default. A light saturated guard and a device-lost fallback replace the governor's runtime role; the CPU gate keeps a small CPU sampler.

**Tech Stack:** C11 (core, MSVC 2022), C++17 (plugin, calibration tool), FFmpeg (d3d11va), D3D11/DXGI, CMake/CTest, Qt 6.11.1.

**Spec:** `docs/superpowers/specs/2026-10-21-open-time-gpu-allocator-design.md` (commit dd59861). Read it before any task.

## Global Constraints

- Branch `feature/open-time-gpu-allocator`. Never stage `3rdparty/FFmpeg`; `git add` explicit paths only.
- Build `cmake --build build/windows --config Release --parallel 4`; test `ctest --test-dir build/windows -C Release --output-on-failure`. Freshly linked test exes can be blocked by Windows Application Control (event 3077): relink (`touch` the test source, rebuild that target) and rerun before calling it a failure. `test_nv12_shader` fails on the Microsoft Basic Render adapter when NVIDIA is disabled (pre-existing).
- Python: `C:\source\video-management-system\env\Scripts\python.exe`; never put `C:\Qt` on PATH.
- Stream cost = width × height × fps / 1e6 MPix/s; fps ≤ 0 or > 240 → **30**; unknown width/height → 3840×2160.
- Admission threshold **0.8** for decode load and (when the adapter has a render capacity) render load.
- Order: Qt's adapter if candidate; else most headroom (`0.8 − load_after`); tie → lower index.
- Bit depth > 8 → Qt's adapter only, else CPU.
- Built-in table values: Intel `0x8086:0x7D67` HEVC **6700**, H.264 **4500**, render **8300**; NVIDIA `0x10DE:0x1F82` HEVC **3400**, H.264 **1750**, render **none**. Uncalibrated default: decode **1750** MPix/s all codecs, render none. Calibration file matches VendorId + DeviceId (+ SubSysId when non-zero); driver version ignored for matching.
- Memory rule (from player-sample `allocator.c`/`gpu_manager.c`): VRAM need = 4K 29 frames × w × h × 1.5 bytes (min 64 MiB) + 256 MiB margin (+48 MiB for the first session on an adapter); integrated GPUs also need system RAM ≥ estimate + margin.
- Saturated: decoded fps < **0.95** × source fps for **5 s**, packet queue not starved → adapter flagged, cleared when any stream on it closes.
- Device lost / removed adapter → excluded until enumeration sees it present again and a pooled device acquire succeeds.
- Keep public: `decodeBackend`, `fallbackReason`, `decode_backend` stat, `player_get_decode_backend`, `[gpu-probe]` (was `[load-control] PROBE`), `[render-adapter]` lines. New log prefix `[gpu-alloc]`.
- Commit trailer: blank line + `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Review Focus

1. **Source reopen / main↔sub switch on the same Player** must release the old ticket before reserving the new one; otherwise load leaks and a grid that switches streams fills up. → Task 3 test `reopen_releases_previous_ticket`.
2. **get_format rejects hardware after a ticket was granted** (driver refuses the size/profile): the ticket must be released and the stream must not count. → Task 3 test `format_reject_releases_ticket`.
3. **No Qt D3D11 device** (OpenGL/software RHI, WARP): allocator must still place on real GPUs via the pooled path, never call Qt's device. → Task 3 test `no_qt_device_uses_pooled_adapter`.
4. **Calibration JSON malformed or for another GPU**: ignored with one warning, table/default used; never crashes the plugin load. → Task 2 tests `malformed_file_ignored`, `foreign_gpu_entry_ignored`.
5. **Concurrent burst of opens** (40 threads reserving at once): totals never exceed 0.8 per adapter. → Task 1 test `concurrent_reserve_respects_threshold`.

---

### Task 1: Pure allocator module

**Files:**
- Create: `core/player/src/decode/gpu_allocator.c`, `core/player/src/decode/gpu_allocator.h`
- Test: `tests/test_gpu_allocator.c`; Modify: `CMakeLists.txt` (add test), `core/player/CMakeLists.txt` (add source to `PLAYER_CORE_SOURCES` and the non-Windows set)

**Interfaces:**
- Produces:
```c
enum { GA_CODEC_H264 = 0, GA_CODEC_HEVC = 1, GA_CODEC_OTHER = 2, GA_CODEC_COUNT = 3 };
enum { GA_TARGET_REFUSED = -2, GA_TARGET_CPU = -1 };            /* >= 0: adapter index */
typedef struct GaAdapter { double decode_cap[GA_CODEC_COUNT]; double render_cap; /* 0 = off */
                           int integrated, present, saturated, excluded; } GaAdapter;
typedef struct GaMemory { int known; uint64_t usage, budget; } GaMemory;   /* per adapter */
typedef struct GaRequest {
  int codec; double cost; double render_cost; int bit_depth;
  int hardware_only; int qt_adapter; uint32_t codec_mask;               /* bit i = adapter i decodes it */
  uint64_t vram_estimate; GaMemory mem[GA_MAX_ADAPTERS]; uint64_t avail_ram; /* UINT64_MAX = unknown */
} GaRequest;
typedef struct GaTicket { int target; int codec; double cost, render_cost; uint64_t vram; char reason[160]; } GaTicket;
#define GA_MAX_ADAPTERS 8
#define GA_THRESHOLD 0.8
double ga_stream_cost(int w, int h, double fps);     /* applies fps/size defaults */
int    ga_codec_class(int av_codec_id);
void   ga_set_adapter(int index, const GaAdapter *a);  /* replaces capacities/flags; keeps load */
void   ga_set_saturated(int index, int on);
void   ga_set_excluded(int index, int on);
int    ga_reserve(const GaRequest *rq, GaTicket *t);  /* returns t->target */
void   ga_release(GaTicket *t);                       /* idempotent; clears saturated of that adapter */
void   ga_reset(void);
void   ga_debug_load(int index, double *decode, double *render, int *sessions);
```

- [ ] **Step 1: Write failing tests** in `tests/test_gpu_allocator.c` (port player-sample `tests/test_allocator.c` cases, adapted):
  - `cost_defaults`: `ga_stream_cost(3840,2160,30)==248.832`; `ga_stream_cost(3840,2160,0)==248.832`; `fps 300 → 248.832`; `ga_stream_cost(0,0,25)==ga_stream_cost(3840,2160,25)`.
  - `qt_first_then_headroom`: adapter 0 Qt (HEVC 6700), adapter 1 (HEVC 3400); 21 HEVC 4K30 reserves → all 21 on 0; 22nd → 1; then 1 fills to 9 (vram/threshold), next → CPU with reason containing `"no capacity"`.
  - `render_term_binds_qt`: adapter 0 HEVC 100000, render 2000 → only `floor(0.8*2000/248.832)=6` reserves on 0, 7th → other/CPU.
  - `render_off_when_zero`: render_cap 0 → render never limits.
  - `bit_depth_10_qt_only`: depth 10, Qt adapter full → CPU (not adapter 1).
  - `software_only_untouched` is handled by caller (no test here); `hardware_only_refused`: no candidate + hardware_only → `GA_TARGET_REFUSED`.
  - `saturated_and_excluded_skip`, `release_clears_saturated`, `excluded_survives_release`.
  - `vram_rule` and `integrated_ram_rule` (values from Global Constraints).
  - `concurrent_reserve_respects_threshold`: 40 threads reserve 4K30 HEVC on a single 6700 adapter → exactly 21 GPU tickets.
- [ ] **Step 2: Run** `ctest -R test_gpu_allocator` → FAIL (not built).
- [ ] **Step 3: Implement** `gpu_allocator.c` from player-sample `allocator.c` (one global state, one mutex, `player_lock`), adding: Qt-first order, render term, depth rule, saturated/excluded flags, reason strings `headroom`, `qt`, `fallback cpu (...)`.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `feat(decode): open-time GPU allocator (pure, ported from player-sample)`.

### Task 2: Capacity sources (table + calibration file + default)

**Files:**
- Create: `core/player/src/decode/gpu_capacity.c`, `core/player/src/decode/gpu_capacity.h`
- Test: `tests/test_gpu_capacity.c`, `tests/data/gpu_capacity_*.json`; Modify: CMake files

**Interfaces:**
- Consumes: `GaAdapter` (Task 1), `GpuAdapterInfo` (`gpu_probe.h`).
- Produces:
```c
typedef enum { GC_SOURCE_UNCALIBRATED, GC_SOURCE_TABLE, GC_SOURCE_CALIBRATION } GcSource;
/* Fills decode_cap/render_cap for one adapter; returns the source. vendor/device/subsys from DXGI. */
GcSource gpu_capacity_lookup(unsigned vendor, unsigned device, unsigned subsys, GaAdapter *out);
int  gpu_capacity_load_file(const char *path);  /* 0 ok, <0 ignored (logged once); replaces previous file data */
const char *gpu_capacity_default_path(void);      /* "<dir of player.dll>/gpu_capacity.json" */
const char *gc_source_name(GcSource s);           /* "uncalibrated" | "table" | "calibration" */
```
- JSON schema (one object): `{"version":1,"adapters":[{"vendor":"0x8086","device":"0x7D67","subsys":"0x0","name":"...","driver":"...","date":"YYYY-MM-DD","hevc":6700,"h264":4500,"other":4500,"render":8300}]}`. `render` optional (absent = off). Minimal hand-written parser (no new dependency).

- [ ] **Step 1: Failing tests:** `table_intel_xe`: `0x8086:0x7D67` → TABLE, hevc 6700, h264 4500, render 8300. `table_gtx1650`: → TABLE, hevc 3400, render 0. `unknown_gpu`: `0x1002:0x73FF` → UNCALIBRATED, all codecs 1750, render 0. `file_overrides_table`: file with gtx1650 hevc 3000 render 5000 → CALIBRATION, 3000/5000. `subsys_match`: entry with subsys 0x1234 does not match subsys 0. `malformed_file_ignored`: truncated JSON → `<0`, lookups return table values. `foreign_gpu_entry_ignored`: file entry for another device leaves Intel at TABLE.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** table (array of `{vendor, device_lo, device_hi, hevc, h264, other, render}`), parser, lookup. Add `subsys_id` to `GpuAdapterInfo` and fill it in `gpu_probe.c` enumeration (`DXGI_ADAPTER_DESC1.SubSysId`).
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `feat(decode): GPU capacity table and calibration file`.

### Task 3: Wire allocator into open path; remove GPU slots

**Files:**
- Modify: `core/player/src/decode/hw_decoder.c` (configure ~502, select_format reject ~339, release_resources ~376, set_d3d11_device ~442), `hw_decoder.h`, `hw_decoder_none.c`, `core/player/src/engine/player_stream.c` (pass fps/cost before configure, ~343-424), `core/player/src/engine/player.c` (enumeration init: build `GaAdapter` per probe adapter + `[gpu-alloc] adapter=N ... source=` log), `decode_scheduler.c/.h` (remove GPU-slot API), `load_control_config.h` (remove `GPU_INITIAL_STREAM_LIMIT`)
- Test: `tests/test_hw_decoder.c` (rewrite slot parts), new cases below

**Interfaces:**
- Consumes: Task 1, Task 2, `gpu_device_pool_codec_mask`, `gpu_probe_available_mib`.
- Produces:
```c
void hw_decoder_set_stream_rate(HwDecoder *hw, double fps, int max_render_fps); /* before configure */
const char *hw_decoder_alloc_reason(HwDecoder *hw);   /* last ticket reason, for fallbackReason */
void hw_decoder_mark_saturated(HwDecoder *hw);         /* Task 5 */
```
- `max_render_fps` comes from `VideoItem.maxRenderFps` through a new `player_set_max_render_fps(Player*, int)` (PlayerHandle sets it in the open job next to `player_set_d3d11_device`); default 30.

- [ ] **Step 1: Failing tests** (`test_hw_decoder.c`, real GPUs, return 77 when absent): `burst_places_beyond_four` (8 configures with Qt device on Intel → all 8 `d3d11va-qt`, no CPU); `qt_full_goes_secondary` (fake capacity Intel HEVC 1000 via `ga_set_adapter` → 4th stream `d3d11va-shared` on the other adapter); `fps_zero_costs_30` (`hw_decoder_set_stream_rate(hw,0,30)` → ticket cost 248.832); `reopen_releases_previous_ticket`; `format_reject_releases_ticket` (use `hw_decoder_debug_refuse_srv_pool`/a forced reject hook); `no_qt_device_uses_pooled_adapter`; `software_only_never_reserves`.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement:** in `hw_decoder_configure` replace `decode_scheduler_reserve_gpu_slot` with `ga_reserve` (request from context size/codec/depth, stored fps/max_render_fps, Qt adapter, `gpu_device_pool_codec_mask`, memory snapshot); target ≥ 0 and == Qt adapter → existing Qt-device path; other adapter → existing pooled path (`hw->target_adapter`); CPU → software with `set_status(reason)`; REFUSED → `AVERROR(ENOSPC)`. Release ticket in `release_resources` and the `select_format` reject path. Log `[gpu-alloc] open url=... cost=... -> qt|adapter=N|cpu reason=...`. Remove GPU-slot functions from `decode_scheduler`.
- [ ] **Step 4: Run** `test_hw_decoder`, `test_gpu_allocator`, `test_cpu_gate` → PASS.
- [ ] **Step 5: Commit** `feat(decode): place streams at open with the GPU allocator`.

### Task 4: Remove the runtime governor and load monitor

**Files:**
- Delete: `core/player/src/decode/load_monitor.c/.h`, `backend_governor.c/.h`, `adapter_health.c/.h`; tests `test_backend_governor.c`, `test_adapter_health.c`, `test_load_monitor_wait.c`, `test_load_runtime.c`, `test_runtime_backend.c`, `tests/test_display_rate_hint.cpp`; `plugin/render/displayratehint.h`; `docs/runtime-gpu-governor.md`
- Modify: `engine/player_video.c` (remove governor block ~888-1042, 1172-1174, FpsHealth 778-856, `stream_codec_adapters`), `engine/player.c` (remove `load_monitor_start/stop`, `backend_governor_set_stopping`; move `gpu_device_pool_shutdown()` + `gpu_probe_shutdown()` to `player_global_try_deinit`), `decode/gpu_probe.c/.h` + `gpu_probe_none.c` (remove PDH: poll/get/GpuSample/pdh includes), `decode/gpu_counters.c/.h` (remove classify/sample_valid), `player_private.h` (`decode_switch_request`, `hw_promotion_blocked`, display rate fields), `include/player.h` + `hw_decoder.c` + `hw_decoder_none.c` (`player_request_decode_backend`, `player_set_display_rate_hint`), `player_control.c`, plugin `videoitem.cpp/.h` + `playerhandle.cpp/.h` (display-rate plumbing), `load_control_config.h` (drop `GPU_*` governor constants, keep `LOAD_GPU_MAX_ADAPTERS`, `CPU_GATE_*`, `CPU_SAMPLE_MAX_AGE_MS`), CMake (sources, `pdh` link, removed tests), `tests/test_gpu_counters.c`, `tests/test_gpu_probe.c`, `tests/test_hw_decoder.c`, `tools/gpu_bench/bench.py` (drop governor-log parsing), `sdk/README.md`.
- Create: `core/player/src/decode/cpu_sampler.c/.h` (1 s thread: `cpu_probe_poll` → `decode_scheduler_cpu_sample`; start in `player_create_internal`, stop in `player_global_try_deinit`).

**Interfaces:**
- Produces: `void cpu_sampler_start(void); void cpu_sampler_stop(void);`

- [ ] **Step 1: Test change first:** fix `tests/test_cpu_gate.c` to the real clamp (`cap` after a 99 % sample == `CPU_GATE_MIN_CONCURRENCY` (5), not 1) and add `sampler_feeds_gate` (start sampler, wait ≤ 3 s, `decode_scheduler_stats` reports a non-stale sample). Run → `sampler_feeds_gate` FAIL.
- [ ] **Step 2: Remove** the listed code; implement `cpu_sampler`.
- [ ] **Step 3: Verify** `grep -rn "backend_governor\|load_monitor\|adapter_health\|fps_health\|gpu_probe_poll\|gpu_probe_get\|PdhOpenQuery\|request_decode_backend\|display_rate_hint" core plugin tests python sdk tools CMakeLists.txt` → no matches (except this plan/spec/history docs).
- [ ] **Step 4: Build + full ctest** → all pass except known `test_nv12_shader` (Basic Render) and App-Control reruns.
- [ ] **Step 5: Commit** `refactor(decode): remove runtime GPU load monitor and governor`.

### Task 5: Saturated guard and device-lost fallback

**Files:**
- Modify: `engine/player_video.c` (once-per-second health check in `video_thread`), `engine/player_stream.c` (reduce `player_switch_video_decoder` to software-only fallback: `player_fallback_to_software(Player*)`), `decode/hw_decoder.c` (`hw_decoder_mark_saturated`, exclude adapter on device error via `ga_set_excluded`), `engine/player.c` / enumeration refresh (re-admit adapter when present again and `gpu_device_pool_acquire` succeeds)
- Test: rewrite `tests/test_device_error.c` (modes transfer/decode), add saturated test to `tests/test_gpu_allocator.c` integration or `tests/test_hw_decoder.c`

**Interfaces:**
- Produces: `int player_fallback_to_software(Player *is); /* 0 ok, <0 retry later (1 s) */`

- [ ] **Step 1: Failing tests:** `test_device_error transfer|decode`: hook fails the shared session → within 3 s backend == software, frames keep arriving (≥ 50 in 3 s), adapter excluded (`ga_reserve` for a new stream does not pick it), `[gpu-alloc] adapter=N excluded (device lost)` logged. `saturated_flags_adapter`: feed a GPU stream decoding at 50 % of source fps for 5 s (test hook on decoded-fps input) → adapter saturated, next reserve skips it; closing that stream clears it.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** health check (decoded fps over 1 s windows vs source fps or 30; starved = empty packet queue), fallback with 1 s retry, exclusion and re-admission.
- [ ] **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `feat(decode): saturated guard and lost-GPU fallback for allocator placement`.

### Task 6: Calibration tool `gpu_calibrate`

**Files:**
- Create: `tools/gpu_calibrate/main.cpp`, `tools/gpu_calibrate/README.md`; Modify: `CMakeLists.txt` (target links core static sources + `plugin/render/nv12shader.cpp` + compiled shader header; install into SDK `tools/`)
- Test: `tests/test_gpu_calibrate_json.c` (writer round-trips through `gpu_capacity_load_file`)

**Interfaces:**
- Consumes: Task 2 JSON schema and `gpu_capacity_load_file`; `gpu_probe_*`; `gpu_device_pool_acquire`; `Nv12Shader`.
- CLI: `gpu_calibrate [--clip-hevc FILE] [--clip-h264 FILE] [--out FILE] [--seconds 4]`. Default clips: `tools/gpu_calibrate/clips/hevc_4k30.mp4`, `h264_4k30.mp4` (generate with ffmpeg testsrc2 in the README if absent). Refuses when free RAM < 4 GB.

- [ ] **Step 1: Failing test:** `writer_round_trip`: tool's JSON writer (factored into `gpu_capacity_write_entry`) output for `{0x8086,0x7D67,hevc 6000,h264 4000,render 9000}` loads back as CALIBRATION with those values.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement:** per adapter, decode unpaced with N = 1,2,4,8… sessions on the pooled device until total MPix/s gain < 5 %, capacity = peak; render: Nv12Shader (Intel) or VideoProcessorBlt (others) downscaling 4K NV12 to 480×270 offscreen for `--seconds`, MPix/s of source read. Print a table row and write the JSON.
- [ ] **Step 4: Run test → PASS; manual run** on this machine: file written, Intel HEVC within ±20 % of 6700.
- [ ] **Step 5: Commit** `feat(tools): gpu_calibrate measures decode and render capacity per GPU`.

### Task 7: Acceptance gate and docs

**Files:**
- Create: `docs/gpu-allocator.md` (rules, capacity sources, logs, calibration how-to); Modify: `docs/core-flow.html` (sections 3, 6, 7, 8), `sdk/README.md`, `docs/gpu-multi-adapter-results.md` (new section with results)

- [ ] **Step 1:** Install into VMS package (close VMS first; verify hashes after `cmake --install`).
- [ ] **Step 2:** `capacity_test` burst 20 and 40 (`-Count N`, `C:\tmp\tg4k\long_10min.mp4`): record placement per backend at t=10 s and t=120 s, every GPU tile ≥ 27 fps, CPU %. Pass: placement complete at t=10 s (no later promotions), Intel ≤ 21, NVIDIA ≤ 9.
- [ ] **Step 3:** Same grid twice → identical per-backend counts.
- [ ] **Step 4:** Log check: `[gpu-alloc] open ... cost=248.8` for `ahihi://`-like fps-0 source (owner run in VMS), no `[gpu-governor]`/PDH load lines.
- [ ] **Step 5:** Device-lost check via `test_device_error` + owner disables NVIDIA mid-run in Device Manager (owner action) → its tiles move to CPU, none frozen.
- [ ] **Step 6:** `gpu_calibrate` run, then remove the GTX 1650 table row in a scratch build: placement with the file equals placement with the table.
- [ ] **Step 7:** Write results; commit `docs: open-time GPU allocator results and guide`.
