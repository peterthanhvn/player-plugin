#include "backend_governor.h"
#include "decode_scheduler.h"
#include "load_control_config.h"
#include <windows.h>
#include <math.h>
#include <string.h>
typedef struct Load {
    GpuSample raw;
    double decode, render;
    int64_t sampled, healthy, decode_hot, memory_hot;
    int up, down, block_open;
} Load;
static SRWLOCK lock = SRWLOCK_INIT;
static Load loads[LOAD_GPU_MAX_ADAPTERS];
static BackendParticipant *owner;
static int stopping;
static int64_t completed, promote_after;

static void admission(void) {
    int paused = stopping || owner != NULL;
    for (int i=0;i<LOAD_GPU_MAX_ADAPTERS;++i) paused |= loads[i].block_open;
    decode_scheduler_pause_gpu_open(paused);
}
void backend_governor_sample(int adapter,const GpuSample *s,int64_t now) {
    if(adapter<0 || adapter>=LOAD_GPU_MAX_ADAPTERS) return;
    AcquireSRWLockExclusive(&lock);
    Load *l=&loads[adapter];
    int valid=s->valid && s->at_ms>0 && s->at_ms<=now && now-s->at_ms<=GPU_SAMPLE_MAX_AGE_MS &&
        isfinite(s->decode_pct) && s->decode_pct>=0 && s->decode_pct<=100 &&
        isfinite(s->render_pct) && s->render_pct>=0 && s->render_pct<=100 &&
        isfinite(s->used_mib) && s->used_mib>=0 &&
        isfinite(s->budget_mib) && s->budget_mib>0;
    if(!valid) {
        memset(l,0,sizeof(*l));
        l->block_open=1; /* Unknown is not idle. */
    } else if(s->at_ms>l->sampled) {
        int fresh=l->sampled && s->at_ms-l->sampled<=GPU_SAMPLE_MAX_AGE_MS;
        double alpha=fresh ? 1.0-exp(-(s->at_ms-l->sampled)/GPU_EMA_TIME_CONSTANT_MS) : 1.0;
        if(!fresh) l->healthy=l->decode_hot=l->memory_hot=0;
        l->decode+=alpha*(s->decode_pct-l->decode);
        l->render+=alpha*(s->render_pct-l->render);
        l->sampled=s->at_ms; l->raw=*s;
        double ratio=s->used_mib/s->budget_mib;
        int healthy=l->decode<GPU_PROMOTE_DECODE_EMA_PCT && s->decode_pct<GPU_PROMOTE_DECODE_INSTANT_PCT &&
            l->render<GPU_PROMOTE_RENDER_EMA_PCT && s->render_pct<GPU_PROMOTE_RENDER_INSTANT_PCT && ratio<GPU_PROMOTE_MEMORY_RATIO &&
            s->budget_mib-s->used_mib>=GPU_MEMORY_RESERVE_MIB;
        if(!healthy) l->healthy=0;
        else if(!l->healthy) l->healthy=now;
        if(l->decode<=GPU_DEMOTE_DECODE_EMA_PCT) l->decode_hot=0;
        else if(!l->decode_hot) l->decode_hot=now;
        if(ratio<=GPU_DEMOTE_MEMORY_RATIO) l->memory_hot=0;
        else if(!l->memory_hot) l->memory_hot=now;
        l->up=l->healthy && now-l->healthy>=GPU_PROMOTE_HEALTHY_MS;
        l->down=ratio>=GPU_EMERGENCY_MEMORY_RATIO ||
            (l->decode_hot && now-l->decode_hot>=GPU_DEMOTE_DECODE_HOLD_MS) ||
            (l->memory_hot && now-l->memory_hot>=GPU_DEMOTE_MEMORY_HOLD_MS);
        l->block_open=l->down || s->decode_pct>=GPU_PROMOTE_DECODE_INSTANT_PCT ||
            s->render_pct>=GPU_PROMOTE_RENDER_INSTANT_PCT || ratio>=GPU_PROMOTE_MEMORY_RATIO;
    }
    admission();
    ReleaseSRWLockExclusive(&lock);
}
int backend_governor_claim(BackendParticipant *p,int adapter,int hardware,
                          int eligible,int blocked,int manual,int64_t now) {
    int target=0;
    AcquireSRWLockExclusive(&lock);
    if(!stopping && !owner && !p->target) {
        if(manual) target=manual;
        else if(eligible && adapter>=0 && adapter<LOAD_GPU_MAX_ADAPTERS) {
            Load *l=&loads[adapter];
            int fresh=l->sampled && now>=l->sampled &&
                now-l->sampled<=GPU_SAMPLE_MAX_AGE_MS && l->sampled>completed;
            if(fresh && now>=p->retry_after) {
                /* No CPU-load veto, including when CPU is saturated. */
                if(hardware && l->down) target=2;
                else if(!hardware && !blocked && l->up && now>=promote_after &&
                        p->last_frame && now-p->last_frame<=GPU_CANDIDATE_FRAME_MAX_AGE_MS &&
                        l->raw.used_mib+p->estimated_mib<l->raw.budget_mib*GPU_PROMOTE_PROJECTED_MEMORY_RATIO &&
                        l->raw.budget_mib-l->raw.used_mib-p->estimated_mib>=GPU_MEMORY_RESERVE_MIB)
                    target=1;
            }
        }
        if(target) {
            owner=p; p->target=target; p->started=now;
            admission();
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return target;
}
void backend_governor_finish(BackendParticipant *p,int hardware,int success,
                            int64_t now) {
    AcquireSRWLockExclusive(&lock);
    if(owner==p) {
        /* Failed attempts back off; successful demotions must not bounce up.
         * Successful promotions remain immediately eligible for protection. */
        p->retry_after=(!success || p->target==2 || !hardware) ? now+GPU_STREAM_RETRY_MS : 0;
        completed=now; promote_after=now+GPU_PROMOTE_OBSERVE_MS;
        owner=NULL; p->target=0;
        admission();
    }
    ReleaseSRWLockExclusive(&lock);
}
void backend_governor_leave(BackendParticipant *p,int64_t now) {
    backend_governor_finish(p,0,0,now);
}
void backend_governor_set_stopping(void) {
    AcquireSRWLockExclusive(&lock);
    stopping=1;
    admission();
    ReleaseSRWLockExclusive(&lock);
}
void backend_governor_reset(void) {
    AcquireSRWLockExclusive(&lock);
    /* Called only after all video owners have been joined. */
    memset(loads,0,sizeof(loads)); stopping=0; owner=NULL; completed=promote_after=0;
    admission();
    ReleaseSRWLockExclusive(&lock);
}
