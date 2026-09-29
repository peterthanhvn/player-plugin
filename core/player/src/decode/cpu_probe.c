#include "cpu_probe.h"
#include "load_control_config.h"
#include <windows.h>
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
static uint64_t ticks(FILETIME t) {
    return ((uint64_t)t.dwHighDateTime<<32)|t.dwLowDateTime;
}
void cpu_probe_poll(CpuProbe *probe,CpuSample *out) {
    FILETIME idle,kernel,user,created,ended,pk,pu;
    CpuCounters c={0};
    c.at_ms=(int64_t)GetTickCount64();
    c.valid=GetSystemTimes(&idle,&kernel,&user)!=0;
    if(c.valid) {
        c.idle=ticks(idle); c.total=ticks(kernel)+ticks(user);
        c.process_valid=GetProcessTimes(GetCurrentProcess(),&created,&ended,&pk,&pu)!=0;
        if(c.process_valid)c.process=ticks(pk)+ticks(pu);
    }
    cpu_probe_update(probe,&c,out);
}
