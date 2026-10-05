/* Shared CPU/GPU sampling; backend policy consumes the same GPU snapshots. */
#include "load_monitor.h"
#include "player_private.h"
#include "gpu_probe.h"
#include "backend_governor.h"
#include "cpu_probe.h"
#include "load_control_config.h"
#include "player_sync.h"
/* Lifecycle serialization is separate from the worker's wait predicate. */
static PlayerLock lifecycle_lock = PLAYER_LOCK_INIT;
static PlayerLock wait_lock = PLAYER_LOCK_INIT;
static PlayerCond wake = PLAYER_COND_INIT;
static FFPThread *thread;
static int stop = 1; /* protected by wait_lock */
static int run(void *arg) {
  (void)arg;
  CpuProbe cpu_probe={0};
  int64_t log_deadline=player_tick_ms()+LOAD_LOG_INTERVAL_MS;
  int64_t deadline = player_tick_ms() + LOAD_SAMPLE_INTERVAL_MS;
  player_lock(&wait_lock);
  while (!stop) {
    int64_t now = player_tick_ms();
    while (!stop && now < deadline) {
      player_cond_wait_ms(&wake, &wait_lock, (uint32_t)(deadline - now));
      now = player_tick_ms(); /* recheck after timeout or spurious wake */
    }
    if (stop) break;
    player_unlock(&wait_lock);
    /* Never hold the wait lock across CPU, PDH, DXGI or logging calls. */
    CpuSample cpu={0};
    cpu_probe_poll(&cpu_probe,&cpu);
    decode_scheduler_cpu_sample(cpu.system_pct,cpu.valid);
    gpu_probe_poll();
    int log_due=player_tick_ms()>=log_deadline;
    if (log_due) {
      int used,waiting,cap,delay,slots,maxslots;
      decode_scheduler_stats(&used,&waiting,&cap,&delay);
      decode_scheduler_gpu_slots(&slots,&maxslots);
      av_log(NULL,AV_LOG_INFO,
        "[load-control] cpu_valid=%d cpu=%.1f process_valid=%d process_cpu=%.1f sw_active=%d waiting=%d concurrency=%d spacing_ms=%d gpu_slots=%d initial_cap=%d\n",
        cpu.valid,cpu.system_pct,cpu.process_valid,cpu.process_pct,
        used,waiting,cap,delay,slots,maxslots);
    }
    for (int adapter=0;adapter<LOAD_GPU_MAX_ADAPTERS;++adapter) {
      GpuSample gpu={0};
      if (!gpu_probe_get(adapter,&gpu)) break;
      backend_governor_sample(adapter,&gpu,player_tick_ms());
      if (log_due) av_log(NULL,AV_LOG_INFO,
        "[load-control] adapter=%d probe=%s decode=%.1f render=%.1f mem=%.0f/%.0f\n",
        adapter,gpu.valid?"valid":"unknown",gpu.decode_pct,gpu.render_pct,
        gpu.used_mib,gpu.budget_mib);
    }
    if (log_due) log_deadline=player_tick_ms()+LOAD_LOG_INTERVAL_MS;
    player_lock(&wait_lock);
    now = player_tick_ms();
    /* Advance on the original cadence, skipping every expired deadline. */
    deadline += ((now - deadline) / LOAD_SAMPLE_INTERVAL_MS + 1) * LOAD_SAMPLE_INTERVAL_MS;
  }
  player_unlock(&wait_lock);
  return 0;
}
void load_monitor_start(void) {
  player_lock(&lifecycle_lock);
  if (!thread) {
    player_lock(&wait_lock);
    stop = 0;
    decode_scheduler_cpu_sample(0,0);
    thread = ffp_thread_create(run,"decode-load",NULL);
    if (!thread) stop = 1;
    player_unlock(&wait_lock);
  }
  player_unlock(&lifecycle_lock);
}
void load_monitor_stop(void) {
  av_log(NULL,AV_LOG_INFO,"[load-control] stop requested\n");
  player_lock(&lifecycle_lock);
  player_lock(&wait_lock);
  stop = 1;
  player_cond_wake_all(&wake);
  player_unlock(&wait_lock);
  /* Worker never takes lifecycle_lock; concurrent starts/stops wait here. */
  if (thread) ffp_thread_wait(thread,NULL);
  thread = NULL;
  av_log(NULL,AV_LOG_INFO,"[load-control] worker joined\n");
  backend_governor_reset();
  gpu_probe_shutdown();
  decode_scheduler_cpu_sample(0,0);
  player_unlock(&lifecycle_lock);
}
