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

void cpu_probe_perf_update(CpuPerfProbe *probe,const CpuCoreTimes *times,int n,
                           const uint8_t *perf,int k,int64_t at_ms,CpuPerfSample *out) {
    memset(out,0,sizeof(*out));
    if(n>CPU_PROBE_MAX_CPUS) n=CPU_PROBE_MAX_CPUS;
    if(times && n>0 && perf && k>0 && probe->count==n && at_ms>probe->at_ms &&
       at_ms-probe->at_ms<=CPU_SAMPLE_MAX_AGE_MS) {
        uint64_t total=0, busy=0;
        int ok=1;
        for(int i=0;i<k && ok;++i) {
            const int c=perf[i];
            if(c>=n) { ok=0; break; }
            const CpuCoreTimes *a=&probe->previous[c], *b=&times[c];
            if(b->total<a->total || b->idle<a->idle) { ok=0; break; }
            const uint64_t dt=b->total-a->total, di=b->idle-a->idle;
            if(di>dt) { ok=0; break; }
            total+=dt; busy+=dt-di;
        }
        if(ok && total>0) {
            out->valid=1;
            out->perf_pct=100.0*(double)busy/(double)total;
        }
    }
    if(times && n>0) {
        memcpy(probe->previous,times,sizeof(times[0])*(size_t)n);
        probe->count=n;
    } else {
        probe->count=0;
    }
    probe->at_ms=at_ms;
}

double cpu_probe_gate_pct(double system_pct,double perf_pct,int perf_valid) {
    return perf_valid && perf_pct>system_pct ? perf_pct : system_pct;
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
/* SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION (class 8): one entry per logical
 * CPU of the calling thread's group. KernelTime includes IdleTime, as with
 * GetSystemTimes. ntdll is looked up at run time (no import library). */
typedef struct {
    LARGE_INTEGER idle, kernel, user, dpc, interrupt;
    ULONG interrupt_count;
} CpuPerfInfo;
typedef LONG(WINAPI *NtQuerySystemInformationFn)(int, void *, ULONG, ULONG *);
int cpu_probe_read_core_times(CpuCoreTimes *times,int cap) {
    static NtQuerySystemInformationFn query;
    static LONG looked_up;
    if(!InterlockedCompareExchange(&looked_up,1,0)) {
        HMODULE ntdll=GetModuleHandleW(L"ntdll.dll");
        query=ntdll?(NtQuerySystemInformationFn)(void(*)(void))GetProcAddress(ntdll,"NtQuerySystemInformation"):NULL;
    }
    if(!query || !times || cap<=0) return 0;
    CpuPerfInfo info[CPU_PROBE_MAX_CPUS];
    ULONG bytes=0;
    if(query(8,info,(ULONG)sizeof(info),&bytes)!=0) return 0; /* STATUS_SUCCESS */
    int n=(int)(bytes/sizeof(info[0]));
    if(n>cap) n=cap;
    for(int i=0;i<n;++i) {
        times[i].idle=(uint64_t)info[i].idle.QuadPart;
        times[i].total=(uint64_t)info[i].kernel.QuadPart+(uint64_t)info[i].user.QuadPart;
    }
    return n;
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
/* No core-type information here: the gate uses the system load. */
int cpu_probe_read_core_times(CpuCoreTimes *times,int cap) {
    (void)times; (void)cap;
    return 0;
}
#endif
