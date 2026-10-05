#include "cpu_probe.h"
#include "load_control_config.h"
#include "player_sync.h"
#ifndef _WIN32
#include <stdio.h>
#include <time.h>
#endif
#include <string.h>

void cpu_probe_update(CpuProbe *probe,const CpuCounters *c,CpuSample *out) {
    const CpuCounters *p=&probe->previous;
    memset(out,0,sizeof(*out));
    out->at_ms=c->at_ms;
    if(c->valid && p->valid && c->at_ms>p->at_ms &&
       c->at_ms-p->at_ms<=CPU_SAMPLE_MAX_AGE_MS &&
       c->total>p->total && c->idle>=p->idle) {
        uint64_t total=c->total-p->total, idle=c->idle-p->idle;
        if(idle<=total) {
            out->valid=1;
            out->system_pct=100.0*(1.0-(double)idle/total);
            /* Both deltas must cover exactly the same sampling interval.
             * A failed process read must not reuse an older baseline. */
            if(c->process_valid && p->process_valid && c->process>=p->process) {
                uint64_t used=c->process-p->process;
                if(used<=total) {
                    out->process_valid=1;
                    out->process_pct=100.0*(double)used/total;
                }
            }
        }
    }
    probe->previous=*c;
}
#ifdef _WIN32
static uint64_t ticks(FILETIME t) {
    return ((uint64_t)t.dwHighDateTime<<32)|t.dwLowDateTime;
}
void cpu_probe_poll(CpuProbe *probe,CpuSample *out) {
    FILETIME idle,kernel,user,created,ended,pk,pu;
    CpuCounters c={0};
    c.at_ms=player_tick_ms();
    c.valid=GetSystemTimes(&idle,&kernel,&user)!=0;
    if(c.valid) {
        c.idle=ticks(idle); c.total=ticks(kernel)+ticks(user);
        c.process_valid=GetProcessTimes(GetCurrentProcess(),&created,&ended,&pk,&pu)!=0;
        if(c.process_valid)c.process=ticks(pk)+ticks(pu);
    }
    cpu_probe_update(probe,&c,out);
}
#else
/* /proc/stat counts jiffies summed over every CPU. Process time is converted
 * to the same unit so both deltas stay comparable, as with FILETIME. */
void cpu_probe_poll(CpuProbe *probe,CpuSample *out) {
    CpuCounters c={0};
    unsigned long long v[8]={0};
    struct timespec used;
    FILE *stat=fopen("/proc/stat","r");
    c.at_ms=player_tick_ms();
    if(stat) {
        /* user nice system idle iowait irq softirq steal */
        int fields=fscanf(stat,"cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                          &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7]);
        fclose(stat);
        c.valid=fields>=4;
    }
    if(c.valid) {
        long hz=sysconf(_SC_CLK_TCK);
        for(int i=0;i<8;++i)c.total+=v[i];
        c.idle=v[3]+v[4];
        c.process_valid=hz>0 && clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&used)==0;
        if(c.process_valid)
            c.process=(uint64_t)used.tv_sec*(uint64_t)hz+
                      (uint64_t)used.tv_nsec*(uint64_t)hz/1000000000ULL;
    }
    cpu_probe_update(probe,&c,out);
}
#endif
