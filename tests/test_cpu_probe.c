#include "cpu_probe.h"
#include "load_control_config.h"
#include <math.h>
#include <stdio.h>
static int failures;
#define CHECK(x) do {if(!(x)){printf("FAIL %d: %s\n",__LINE__,#x);++failures;}}while(0)
static void feed(CpuProbe*p,CpuSample*s,int64_t at,uint64_t total,
                 uint64_t idle,uint64_t process,int valid,int process_valid) {
    CpuCounters c={valid,process_valid,at,idle,total,process};
    cpu_probe_update(p,&c,s);
}
int main(void) {
    CpuProbe p={0}; CpuSample s;
    feed(&p,&s,1000,1000,300,100,1,1);
    CHECK(!s.valid && !s.process_valid);
    feed(&p,&s,2000,2000,500,200,1,1);
    CHECK(s.valid && fabs(s.system_pct-80)<.001);
    CHECK(s.process_valid && fabs(s.process_pct-10)<.001);
    feed(&p,&s,3000,3000,700,0,1,0);
    CHECK(s.valid && !s.process_valid);
    feed(&p,&s,4000,4000,900,600,1,1);
    CHECK(s.valid && !s.process_valid); /* cannot use process baseline from t=2000 */
    feed(&p,&s,5000,5000,1100,700,1,1);
    CHECK(s.process_valid && fabs(s.process_pct-10)<.001);
    feed(&p,&s,6000,0,0,0,0,0);
    CHECK(!s.valid);
    feed(&p,&s,7000,7000,1500,900,1,1);
    CHECK(!s.valid); /* system failure requires a new baseline */
    feed(&p,&s,8000,8000,1700,1000,1,1);
    CHECK(s.valid);
    feed(&p,&s,12000,12000,2500,1400,1,1);
    CHECK(!s.valid); /* sampling gap is not a fresh load estimate */
    feed(&p,&s,13000,13000,2700,1500,1,1);
    CHECK(s.valid);
    feed(&p,&s,14000,100,50,10,1,1);
    CHECK(!s.valid); /* counters regressed */
    feed(&p,&s,15000,200,250,20,1,1);
    CHECK(!s.valid); /* idle delta exceeds total delta */
    p=(CpuProbe){0};
    feed(&p,&s,1000,1000,300,100,1,1);
    feed(&p,&s,1000,2000,500,200,1,1);
    CHECK(!s.valid); /* repeated timestamp */
    /* Performance-core load: busy share of the listed CPUs only. */
    {
        CpuPerfProbe pp={0}; CpuPerfSample ps;
        const uint8_t perf[]={0,2};
        CpuCoreTimes a[4]={{1000,0},{1000,0},{1000,0},{1000,0}}; /* {total, idle} */
        cpu_probe_perf_update(&pp,a,4,perf,2,1000,&ps);
        CHECK(!ps.valid); /* first call: baseline only */
        /* +1000 each: CPU 0 busy 90 %, CPU 2 busy 100 %, CPUs 1,3 idle. */
        CpuCoreTimes b[4]={{2000,100},{2000,1000},{2000,0},{2000,1000}};
        cpu_probe_perf_update(&pp,b,4,perf,2,2000,&ps);
        CHECK(ps.valid && fabs(ps.perf_pct-95)<.001);
        /* No performance subset (one core type): never valid. */
        CpuPerfProbe flat={0};
        cpu_probe_perf_update(&flat,a,4,NULL,0,1000,&ps);
        cpu_probe_perf_update(&flat,b,4,NULL,0,2000,&ps);
        CHECK(!ps.valid);
        /* A listed CPU beyond the table: the sample is refused. */
        CpuPerfProbe out={0}; const uint8_t far[]={0,7};
        cpu_probe_perf_update(&out,a,4,far,2,1000,&ps);
        cpu_probe_perf_update(&out,b,4,far,2,2000,&ps);
        CHECK(!ps.valid);
        /* Counters regressed, idle delta above total, or a gap > max age: refused. */
        CpuCoreTimes back[4]={{1500,100},{2000,1000},{2000,0},{2000,1000}};
        cpu_probe_perf_update(&pp,back,4,perf,2,3000,&ps);
        CHECK(!ps.valid);
        CpuCoreTimes c[4]={{2500,100},{3000,1000},{3000,0},{3000,1000}};
        cpu_probe_perf_update(&pp,c,4,perf,2,4000,&ps);
        CHECK(ps.valid); /* new baseline after the refused one */
        CpuCoreTimes bad[4]={{2600,300},{3100,1100},{3100,0},{3100,1100}};
        cpu_probe_perf_update(&pp,bad,4,perf,2,5000,&ps);
        CHECK(!ps.valid); /* CPU 0: idle +200 over total +100 */
        CpuCoreTimes late[4]={{9000,300},{9000,1100},{9000,0},{9000,1100}};
        cpu_probe_perf_update(&pp,late,4,perf,2,5000+CPU_SAMPLE_MAX_AGE_MS+1,&ps);
        CHECK(!ps.valid);
        /* The gate input: the higher of the system and performance-core load. */
        CHECK(fabs(cpu_probe_gate_pct(68,92,1)-92)<.001);
        CHECK(fabs(cpu_probe_gate_pct(68,40,1)-68)<.001);
        CHECK(fabs(cpu_probe_gate_pct(68,92,0)-68)<.001); /* perf invalid: system only */
    }
    printf("cpu probe failures=%d\n",failures);
    return failures?1:0;
}
