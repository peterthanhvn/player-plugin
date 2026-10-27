#ifndef LOAD_CONTROL_CONFIG_H
#define LOAD_CONTROL_CONFIG_H
/*
 * Compile-time tuning of the CPU software-decode gate and its sampler.
 * Percentages use 0..100; durations use milliseconds.
 * Changing these values requires rebuilding player.dll.
 */

/* Sampling cadence (cpu_sampler) and adapter table size (gpu_probe). */
#define LOAD_SAMPLE_INTERVAL_MS              1000ULL
#define LOAD_GPU_MAX_ADAPTERS                 8

/* CPU software-decode gate. EMA alpha and recovery count are per sample at
 * the cadence above. */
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

/* Lost GPU (spec 5.7): a stream whose d3d11va-shared device was lost retries
 * its software fallback at most this often; an adapter excluded after a
 * device loss (or a removal) is re-tried for placement (one pooled device
 * acquire) at most once per GPU_READMIT_INTERVAL_MS. */
#define GPU_DEVICE_ERROR_RETRY_MS          1000
#define GPU_READMIT_INTERVAL_MS           10000

#if LOAD_SAMPLE_INTERVAL_MS == 0
#error The CPU sample interval must be positive
#endif
#if CPU_GATE_RECOVERY_SAMPLES < 1 || CPU_GATE_LOGICAL_CPU_DIVISOR < 1 || CPU_GATE_REDUCE_DIVISOR < 2
#error Invalid CPU gate configuration
#endif
#if CPU_GATE_MIN_CONCURRENCY < 1 || CPU_GATE_MAX_CONCURRENCY < CPU_GATE_MIN_CONCURRENCY
#error Invalid CPU gate concurrency range
#endif
#endif
