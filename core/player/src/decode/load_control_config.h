#ifndef LOAD_CONTROL_CONFIG_H
#define LOAD_CONTROL_CONFIG_H
/*
 * Compile-time tuning, shared by telemetry and both control policies.
 * Percentages use 0..100; memory ratios use 0..1; durations use milliseconds.
 * Changing these values requires rebuilding player.dll.
 */

/* Measurement cadence and diagnostics. */
#define LOAD_SAMPLE_INTERVAL_MS              1000ULL
#define LOAD_LOG_INTERVAL_MS                 5000ULL
#define LOAD_GPU_MAX_ADAPTERS                 8

/* GPU policy: validity and time-based smoothing are separate parameters. */
#define GPU_SAMPLE_MAX_AGE_MS                 3000
#define GPU_EMA_TIME_CONSTANT_MS              3000.0
#define GPU_INITIAL_STREAM_LIMIT             4

/* Promotion: all conditions must hold. */
#define GPU_PROMOTE_DECODE_EMA_PCT            70.0
#define GPU_PROMOTE_DECODE_INSTANT_PCT        85.0
#define GPU_PROMOTE_RENDER_EMA_PCT            70.0
#define GPU_PROMOTE_RENDER_INSTANT_PCT        85.0
#define GPU_PROMOTE_MEMORY_RATIO              0.80
#define GPU_PROMOTE_PROJECTED_MEMORY_RATIO    0.85
#define GPU_MEMORY_RESERVE_MIB                256.0
#define GPU_PROMOTE_HEALTHY_MS                5000
#define GPU_PROMOTE_OBSERVE_MS                5000
#define GPU_CANDIDATE_FRAME_MAX_AGE_MS        3000

/* Demotion: either sustained decode pressure OR memory pressure. */
#define GPU_DEMOTE_DECODE_EMA_PCT             90.0
#define GPU_DEMOTE_DECODE_HOLD_MS             3000
#define GPU_DEMOTE_MEMORY_RATIO               0.90
#define GPU_DEMOTE_MEMORY_HOLD_MS             2000
#define GPU_EMERGENCY_MEMORY_RATIO            0.95
#define GPU_STREAM_RETRY_MS                   30000

/* Transition diagnostics and conservative allocation estimate.
 * Warning is NOT cancellation; a pending transition retains its token. */
#define GPU_SWITCH_WARNING_MS                15000
#define GPU_ESTIMATED_SURFACE_COUNT           32
#define GPU_ESTIMATED_BYTES_PER_PIXEL         4

/* CPU software-decode gate. This never vetoes a backend migration.
 * EMA alpha and recovery count are per sample at the cadence above. */
#define CPU_SAMPLE_MAX_AGE_MS                 3000
#define CPU_GATE_EMA_ALPHA                   0.5
#define CPU_GATE_HIGH_EMA_PCT                85.0
#define CPU_GATE_HIGH_INSTANT_PCT            95.0
#define CPU_GATE_LOW_EMA_PCT                 75.0
#define CPU_GATE_RECOVERY_SAMPLES            5
#define CPU_GATE_LOGICAL_CPU_DIVISOR         2
#define CPU_GATE_MAX_CONCURRENCY             8
#define CPU_GATE_MIN_CONCURRENCY             5
#define CPU_GATE_REDUCE_DIVISOR              2
#define CPU_GATE_SPACING_STEP_MS             2
#define CPU_GATE_SPACING_MAX_MS              20
#define CPU_GATE_SPACING_RECOVERY_MS         1
#define CPU_GATE_ABORT_POLL_MS               20

#if LOAD_SAMPLE_INTERVAL_MS == 0 || LOAD_LOG_INTERVAL_MS == 0
#error Load monitor intervals must be positive
#endif
#if CPU_GATE_RECOVERY_SAMPLES < 1 || CPU_GATE_LOGICAL_CPU_DIVISOR < 1 || CPU_GATE_REDUCE_DIVISOR < 2
#error Invalid CPU gate configuration
#endif
#if CPU_GATE_MIN_CONCURRENCY < 1 || CPU_GATE_MAX_CONCURRENCY < CPU_GATE_MIN_CONCURRENCY
#error Invalid CPU gate concurrency range
#endif
#endif
