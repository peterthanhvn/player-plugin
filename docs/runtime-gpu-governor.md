# Runtime GPU-first backend governor

This working-tree change extends the uncommitted explicit backend-switch ABI.
It does not restore MPPS or weighted software budgets.

## Measurement and control boundaries

All tuning values live in core/player/src/decode/load_control_config.h.
These are compile-time constants; rebuild the DLL after changing them.
Percentages, memory ratios, milliseconds and MiB have separate named constants.
GPU sample expiry, EMA duration, hot-load hold time and candidate frame expiry
are distinct controls even when their defaults are all 3000 ms.

    load_monitor: one condition-variable worker, one-second sampling deadline
        |
        +-- cpu_probe: system + process counter deltas, validity, timestamp
        |      +--> decode_scheduler: CPU EMA, concurrency, spacing, FIFO gate
        |
        +-- gpu_probe: per-adapter engine counters + DXGI memory
               +--> backend_governor: GPU policy, one migration token
                        +--> video owner: codec transition and frame confirmation

Probes do not make admission decisions. The monitor does not calculate CPU
counter deltas, decode thresholds or perform codec transitions. GPU probe never
samples CPU. The scheduler and governor consume the same measurements used by
monitor logs; GPU logs now identify every attached adapter instead of only 0.

CPU process utilization has its own validity bit. Both counter baselines must
cover the same interval; failed reads, regressing counters and stale intervals
are not interpreted as zero utilization. CPU probe state is local to each
monitor run, so stop/start begins with a fresh baseline.

Defaults preserve the existing GPU policy and CPU gate. CPU EMA alpha and
recovery count are still sample-based; changing the sampling interval requires
reviewing CPU_GATE_EMA_ALPHA and CPU_GATE_RECOVERY_SAMPLES. GPU EMA/hold times
and log cadence are time-based. Probe calls remain sequential on the shared
worker; a slow GPU driver call can still delay the next CPU sample.

## Policy

- AUTO starts with at most four reserved GPU decoders process-wide.
- Runtime AUTO promotions may exceed four using a one-shot owner-thread
  permission. Normal stream opens cannot consume that permission.
- CPU utilization only controls the existing software decode gate. It never
  vetoes GPU demotion and is not a prerequisite for promotion.
- CPU/GPU sampling remains on the existing one-second condition-variable worker.
  GPU probe timestamps and policy deadlines use GetTickCount64 milliseconds.
- Policy is maintained per DXGI adapter. Unknown adapters cannot auto-promote.
  Software streams use their external adapter or the known shared-device adapter.
- Decode/render EMA uses alpha = 1 - exp(-elapsed_ms / 3000).
- Promote after five continuous healthy seconds: decode/render EMA <70%,
  latest decode/render <85%, memory usage <80% of process DXGI budget.
  Predicted usage must stay below 85% and leave at least 256 MiB.
- The provisional allocation estimate is width * height * 128 bytes (32
  four-byte surfaces). It is a conservative admission heuristic, not a
  measurement or guarantee of actual decoder/render allocation.
- Demote when decode EMA >90% for three seconds, memory >90% for two
  seconds, or memory >=95% immediately. Render pressure alone blocks promotion.
- Invalid/nonfinite samples or gaps over three seconds reset healthy timers;
  stale snapshots cannot authorize a transition.
- Samples also pause ordinary GPU opens under pressure or invalid telemetry.
  This initial-open pause is conservative and process-wide across adapters.

## Serialization and lifetime

Video threads compete for ONE process-wide token, across both directions,
adapters, and explicit ABI requests. First eligible owner wins; this version
does not rank streams by measured CPU cost. No monitor registry retains Player
pointers. Decoder rebuilding happens only on its video owner thread.

The token survives codec opening until the first frame confirms the backend.
Another request cannot begin merely because an ABI call returned zero.
Codec-open failure releases the token, preserving the previous decoder.
Hardware first-frame fallback blocks further promotion for that source.

After completion a subsequent AUTO decision requires a GPU sample timestamp
strictly newer than completion. Promotions additionally wait five seconds.
Demotion can continue on the next post-completion sample if still overloaded,
independent of CPU utilization. A successfully promoted stream may immediately
be demoted under pressure. Successful demotion or failure gives that stream a
30-second promotion/retry backoff.

A stalled confirmation does NOT release the token on a timer: the old owner
might still complete later. Other migrations stay blocked until the owner
confirms, errors, or exits during close/reconnect. There is a diagnostic after
15 seconds when the video loop is running; a driver or packet wait can delay it.
This is a deliberate fail-closed limitation: it preserves strict serialization,
but is not a driver-hang recovery mechanism.

Explicit ABI requests remain bounded by the initial four-slot admission, and
are serialized with AUTO. A queued request retains the existing latest-wins
mailbox semantics. AUTO may subsequently change its result after cooldown.

## Scope and validation

No UI heartbeat, substream selection, frame-rate reduction, or forced stream
restart is added. CPU saturation after demotion is handled by the existing
decode_scheduler_acquire gate; frame rate may fall.

- test_backend_governor: synthetic utilization, memory pressure, stale data,
  EMA persistence, per-adapter decisions, mode exclusions, backoff, predicted
  memory admission, high-CPU demotion, and 16 concurrent token contenders.
- Existing CTest suite checks CPU gate, monitor timing and decoder/lifecycle.
- test_runtime_backend <local-h264-file>: real five-stream initial admission,
  automatic promotion to five GPU decoders, explicit demotion with continuing
  software frames and cooldown. Requires a healthy D3D11 GPU.
- Real GPU overload is not synthesized by this native smoke test; automatic
  demotion policy is tested deterministically, and backend rebuilding on real
  hardware is exercised through the explicit request.

Logs: [gpu-governor] begin/confirmed and [load-control] telemetry.
Build: cmake --build build/windows --config Release --parallel 4
Tests: ctest --test-dir build/windows -C Release --output-on-failure
