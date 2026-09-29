#include "cpu_probe.h"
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
    printf("cpu probe failures=%d\n",failures);
    return failures?1:0;
}
