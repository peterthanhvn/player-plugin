# Load-based decode: cleanup audit and stage-one behavior

> **Đã cũ (2026-10-27):** tài liệu này mô tả runtime governor / load monitor, đã bị gỡ ở commit 90f17bb và thay bằng allocator chọn GPU lúc mở luồng — xem `docs/superpowers/specs/2026-10-21-open-time-gpu-allocator-design.md`. Dòng log `[load-control] PROBE` nay là `[gpu-probe]`. Giữ lại làm lịch sử.

## History traced
- 8139639b4e14576794890acfe6ce34e23d9c6ce9 (2026-08-12): introduced weighted
  software admission, MPix/s hardware reservations, public budget setters,
  QML/sourceConfig wiring and scheduler tests.
- 8bfe065: propagated settings into packaged SDK examples.
- iVMS 4341d54bc / 12d23507a: introduced app Config flags, resolver forwarding
  and the debug-log access that later raised KeyError.
- fae53f8: moved core files into architectural subdirectories.
- bb17343: ported scheduler locking for the multi-platform branch.
- 43e2ca6: lifecycle cancellation/wake changes.
- 44b0866: added runtime bypass accounting; absent on current base a7fd038.

## Removal decisions
Removed weighted arithmetic, software_weight fields and FPS calculations,
MPix/s costs/reservations, budget setters, QML budget properties, PlayerHandle
budget snapshots/comparisons, resolver keys/log access, demo and SDK settings.
Tests now cover slot counts and measured CPU control instead of fake MPix costs.
Kept decode modes, codec thread configuration, hardware/software classification,
abort wakeups, queue allocation cleanup and lifecycle fixes from the same commits.
These remain necessary independently of the removed policy.

No old adaptive promoter/policy, disabled switches or compatibility no-op setters
were restored. Historical Git/stash/backup and old build artifacts are not the
active source. Existing installed SDK copies are deployment artifacts; this
change builds an isolated matching package, not an in-place DLL replacement.

## New implementation
load_monitor: total CPU via GetSystemTimes, process CPU via GetProcessTimes,
about once per second. This is the sole CPU sampling path; gpu_probe and
GpuSample contain only GPU telemetry. GPU PDH engine counters plus DXGI process memory budget.
GPU engine measurement spans processes on the adapter; memory usage is process
local. Invalid GPU counters are reported unknown, never treated as proof of idle.

decode_scheduler: at most four pending/live GPU sessions per process. AUTO falls
back to software when full, HARDWARE_ONLY fails, SOFTWARE_ONLY stays software.
No automatic migration of existing software streams. GPU telemetry is diagnostic
at this stage; the four-slot cap does not guarantee a VRAM ceiling.

CPU admission is FIFO around codec send/receive calls. Start with one concurrent
call. CPU EMA is 0.5; above 85% EMA or 95% instantaneous load, halve concurrency
and add 2ms between admissions (maximum 20ms). Below 65% for five samples, reduce
spacing by 1ms, then increase concurrency if queued, capped at half logical CPUs
and at most eight. Missing/stale samples (>3s) fall back to one concurrent call.
Cancellation uses timed waits and wakeups. Pacing is subject to OS granularity.
Scaling, rendering, filters and audio are outside this gate; it cannot impose a
hard CPU percentage limit on the whole app. Lower throughput can lower video FPS.

## Build and evaluate
    cmake --build build/windows --config Release --parallel 6
    ctest --test-dir build/windows -C Release --output-on-failure
    cmake --install build/windows --config Release --prefix build/load-control-package
    .\scripts\run_load_trial.ps1

Use AUTO sources. Log tag [load-control] includes total/process CPU, active and
waiting CPU calls, concurrency, spacing, GPU slots and adapter-zero telemetry.
Restart after deploying the matching player.dll and playerqml.dll together;
the removed native APIs require old native clients to be rebuilt.
The regression resolver test runs with workspace env/Scripts/python.exe.
Production camera-grid overload and long-duration stability remain to be measured.

Validation: Release build, 8 native tests, 2 resolver tests and packaged QML
smoke passed. Six local streams showed four GPU/two CPU backends and roughly
25 fps output each. CPU/GPU telemetry was valid. Runtime harness reported zero
failures; the input log also contains packet/NAL warnings near shutdown, so
this run is not evidence of error-free input or long-duration stability.

Monitor scheduling uses a dedicated condition variable with monotonic one-second
deadlines shared by CPU/GPU. Spurious wakes recheck the deadline; slow probes skip
missed ticks rather than catching up. Shutdown signals the condition and joins
outside the wait lock. In-progress driver calls must still finish. Lifecycle
calls are serialized separately from the sampling/wait predicate.

## Explicit runtime backend ABI
player_request_decode_backend(Player*, int) is restored from 44b0866.
Nonzero requests GPU; zero requests CPU. Return 0 means queued, not completed.
The video thread rebuilds the codec, resynchronizes packets to a keyframe and
confirms hardware on the first decoded frame. Inspect player_get_decode_backend
and [hwdecode] logs for the result. Requests use an atomic latest-request mailbox.
A full GPU cap leaves the old software decoder running; retry only when a slot
is available. Hardware rejection blocks further promotions for that source.
SOFTWARE_ONLY rejects promotion. Caller owns Player lifetime and serializes
open/close/config changes. A switch can hold the last image until a keyframe.
No automatic promoter, old budgets or GPU-cap bypass are restored.
