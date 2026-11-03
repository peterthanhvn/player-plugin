/* 1 s CPU sampler: cpu_probe -> decode_scheduler_cpu_sample (spec 5.6). */
#include "cpu_sampler.h"
#include "cpu_probe.h"
#include "cpu_qos.h"
#include "decode_scheduler.h"
#include "load_control_config.h"
#include "player_compat.h"
#include "player_sync.h"
/* Lifecycle serialization is separate from the worker's wait predicate. */
static PlayerLock lifecycle_lock = PLAYER_LOCK_INIT;
static PlayerLock wait_lock = PLAYER_LOCK_INIT;
static PlayerCond wake = PLAYER_COND_INIT;
static FFPThread *thread;
static int stop = 1; /* protected by wait_lock */
static int run(void *arg) {
  (void)arg;
  CpuProbe probe = {0};
  CpuSample sample;
  /* Performance cores of a hybrid CPU (none on one core type): the gate also
   * watches their load, which the machine-wide average hides. */
  static CpuPerfProbe perf_probe;
  uint8_t perf[CPU_PROBE_MAX_CPUS];
  const int nperf = cpu_qos_query_performance_cpus(perf, CPU_PROBE_MAX_CPUS);
  CpuCoreTimes times[CPU_PROBE_MAX_CPUS];
  CpuPerfSample perf_sample;
  /* Baseline now: the first delta (first valid sample) is one interval later. */
  cpu_probe_poll(&probe, &sample);
  if (nperf > 0)
    cpu_probe_perf_update(&perf_probe, times, cpu_probe_read_core_times(times, CPU_PROBE_MAX_CPUS),
                          perf, nperf, sample.at_ms, &perf_sample);
  int64_t deadline = player_tick_ms() + LOAD_SAMPLE_INTERVAL_MS;
  player_lock(&wait_lock);
  while (!stop) {
    int64_t now = player_tick_ms();
    while (!stop && now < deadline) {
      player_cond_wait_ms(&wake, &wait_lock, (uint32_t)(deadline - now));
      now = player_tick_ms(); /* recheck after a timeout or a spurious wake */
    }
    if (stop) break;
    player_unlock(&wait_lock);
    cpu_probe_poll(&probe, &sample);
    perf_sample.valid = 0;
    if (nperf > 0)
      cpu_probe_perf_update(&perf_probe, times,
                            cpu_probe_read_core_times(times, CPU_PROBE_MAX_CPUS), perf, nperf,
                            sample.at_ms, &perf_sample);
    const double fed =
        cpu_probe_gate_pct(sample.system_pct, perf_sample.perf_pct, perf_sample.valid);
    decode_scheduler_cpu_sample(fed, sample.valid);
    player_lock(&wait_lock);
    now = player_tick_ms();
    /* Keep the original cadence, skipping every expired deadline. */
    deadline += ((now - deadline) / (int64_t)LOAD_SAMPLE_INTERVAL_MS + 1) *
                (int64_t)LOAD_SAMPLE_INTERVAL_MS;
  }
  player_unlock(&wait_lock);
  return 0;
}
void cpu_sampler_start(void) {
  player_lock(&lifecycle_lock);
  if (!thread) {
    player_lock(&wait_lock);
    stop = 0;
    player_unlock(&wait_lock);
    decode_scheduler_cpu_sample(0, 0);
    thread = ffp_thread_create(run, "cpu-sampler", NULL);
    if (!thread) {
      player_lock(&wait_lock);
      stop = 1;
      player_unlock(&wait_lock);
    }
  }
  player_unlock(&lifecycle_lock);
}
void cpu_sampler_stop(void) {
  player_lock(&lifecycle_lock);
  player_lock(&wait_lock);
  stop = 1;
  player_cond_wake_all(&wake);
  player_unlock(&wait_lock);
  /* The worker never takes lifecycle_lock; concurrent start/stop wait here. */
  if (thread) ffp_thread_wait(thread, NULL);
  thread = NULL;
  /* After the join: no late sample can make the gate fresh again. */
  decode_scheduler_cpu_sample(0, 0);
  player_unlock(&lifecycle_lock);
}
