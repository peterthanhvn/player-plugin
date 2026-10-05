/* Include the implementation to inject a spurious condition-variable wake.
 * GPU/scheduler stubs isolate monitor timing from driver behavior. */
#include "../core/player/src/decode/load_monitor.c"
#include <stdio.h>
static volatile long polls;
static int64_t first_tick, second_tick;
void decode_scheduler_cpu_sample(double pct,int valid) {(void)pct;(void)valid;}
void decode_scheduler_stats(int*a,int*b,int*c,int*d){*a=*b=*c=*d=0;}
void decode_scheduler_gpu_slots(int*a,int*b){*a=0;*b=4;}
int gpu_probe_get(int adapter,GpuSample*out){(void)adapter;memset(out,0,sizeof(*out));return 0;}
void gpu_probe_shutdown(void){}
void backend_governor_sample(int a,const GpuSample*s,int64_t n){(void)a;(void)s;(void)n;}
void backend_governor_reset(void){}
void gpu_probe_poll(void) {
  long n=player_atomic_increment(&polls);
  if(n==1) {first_tick=player_tick_ms();player_sleep_ms(1200);}
  if(n==2) second_tick=player_tick_ms();
}
int main(void) {
  load_monitor_start();
  player_sleep_ms(100);
  player_lock(&wait_lock);
  player_cond_wake_all(&wake);
  player_unlock(&wait_lock);
  player_sleep_ms(100);
  if(polls!=0){puts("spurious wake sampled early");return 1;}
  int64_t t=player_tick_ms();
  load_monitor_stop();
  if(player_tick_ms()-t>500){puts("stop did not interrupt wait");return 1;}
  load_monitor_stop(); /* idempotent */
  load_monitor_start();
  t=player_tick_ms();
  while(player_atomic_load(&polls)<2 && player_tick_ms()-t<6000)player_sleep_ms(10);
  if(player_atomic_load(&polls)<2){puts("sampling timeout");return 1;}
  load_monitor_stop();
  int64_t gap=second_tick-first_tick;
  printf("slow-probe tick gap=%lld ms (expected about 2000)\n",(long long)gap);
  if(gap<1800 || gap>2600){puts("deadline cadence/skip failed");return 1;}
  puts("monitor wait tests PASS");
  return 0;
}
