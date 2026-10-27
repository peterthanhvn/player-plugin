#ifndef CPU_SAMPLER_H
#define CPU_SAMPLER_H
/* The CPU gate's only producer: one thread polls cpu_probe every
 * LOAD_SAMPLE_INTERVAL_MS and feeds decode_scheduler_cpu_sample. No GPU work.
 * Start is idempotent (player_create); stop joins the thread and drops the
 * sample so the gate runs at CPU_GATE_MIN_CONCURRENCY (player_global_try_deinit).
 * A later start works again. */
void cpu_sampler_start(void);
void cpu_sampler_stop(void);
#endif
