#include "backend_governor.h"
#include "decode_scheduler.h"
#include <windows.h>
#include <stdio.h>
#include <math.h>
static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)
static void sample(int a,int64_t t,double decode,double render,double used) {
    GpuSample s={1,t,decode,render,used,4096};
    backend_governor_sample(a,&s,t);
}
static void healthy(int64_t start) {
    for(int i=0;i<=5;++i)sample(0,start+i*1000,20,10,1024);
}
static int claim(BackendParticipant*p,int hw,int64_t now) {
    p->last_frame=now;
    return backend_governor_claim(p,0,hw,1,0,0,now);
}
static BackendParticipant contenders[16];
static volatile LONG winners;
static DWORD WINAPI race(void *arg) {
    BackendParticipant*p=(BackendParticipant*)arg;
    if(claim(p,0,6000)) InterlockedIncrement(&winners);
    return 0;
}
int main(void) {
    BackendParticipant a={0},b={0};
    backend_governor_reset();
    sample(0,1000,20,10,1024);
    CHECK(claim(&a,0,1000)==0);
    healthy(1000);
    CHECK(claim(&a,0,6000)==1);
    CHECK(claim(&b,0,6000)==0);
    /* Emergency pressure never creates a second in-flight switch. */
    sample(0,7000,99,10,4000);
    CHECK(claim(&b,1,7000)==0);
    backend_governor_finish(&a,1,1,7100);
    CHECK(claim(&b,1,7100)==0); /* sample predates completion */
    sample(0,8000,99,10,4000);
    decode_scheduler_cpu_sample(99,1); /* must not veto GPU demotion */
    CHECK(claim(&a,1,8000)==2); /* immediate protection of promoted stream */
    CHECK(claim(&b,1,8000)==0);
    backend_governor_finish(&a,0,1,8100);
    sample(0,9000,99,10,4000);
    CHECK(claim(&b,1,9000)==2); /* sequential demotion, independent of CPU */
    backend_governor_leave(&b,9100);

    backend_governor_reset(); a=(BackendParticipant){0};
    healthy(1000);
    CHECK(claim(&a,0,10000)==0); /* stale */
    sample(0,11000,20,10,1024);
    CHECK(claim(&a,0,11000)==0); /* stale gap resets sustained-health timer */
    healthy(12000);
    a.estimated_mib=3000;
    CHECK(claim(&a,0,17000)==0); /* predicted memory headroom */
    a.estimated_mib=0;
    CHECK(backend_governor_claim(&a,0,0,0,0,0,17000)==0); /* forced mode */
    CHECK(backend_governor_claim(&a,0,0,1,1,0,17000)==0); /* unsupported */
    CHECK(claim(&a,0,17000)==1);
    backend_governor_finish(&a,0,0,17100);
    healthy(18000);
    CHECK(claim(&a,0,23000)==0); /* failure cooldown */
    GpuSample bad={1,24000,NAN,0,0,4096};
    backend_governor_sample(0,&bad,24000);
    b=(BackendParticipant){0};
    CHECK(claim(&b,0,24000)==0);

    backend_governor_reset(); a=(BackendParticipant){0};
    for(int i=1;i<=6;++i)sample(0,i*1000,20,95,1024);
    CHECK(claim(&a,0,6000)==0); /* render blocks promotion */
    CHECK(claim(&a,1,6000)==0); /* render alone does not force demotion */
    for(int i=7;i<=20;++i)sample(0,i*1000,99,10,1024);
    CHECK(claim(&a,1,20000)==2);
    backend_governor_leave(&a,20100);

    backend_governor_reset(); a=(BackendParticipant){0};
    healthy(1000);
    sample(1,6000,99,10,4000);
    a.last_frame=6000;
    CHECK(backend_governor_claim(&a,1,0,1,0,0,6000)==0);
    CHECK(backend_governor_claim(&a,1,1,1,0,0,6000)==2);
    CHECK(claim(&b,0,6000)==0); /* token also serializes across adapters */
    backend_governor_leave(&a,6100);
    backend_governor_reset(); a=(BackendParticipant){0};
    sample(0,1000,20,10,3800); /* >90%, but below emergency */
    CHECK(claim(&a,1,1000)==0);
    sample(0,2000,20,10,3800);
    CHECK(claim(&a,1,2000)==0);
    sample(0,3000,20,10,3800);
    CHECK(claim(&a,1,3000)==2);
    backend_governor_leave(&a,3100);

    backend_governor_reset(); healthy(1000);
    HANDLE threads[16];
    for(int i=0;i<16;++i)threads[i]=CreateThread(NULL,0,race,&contenders[i],0,NULL);
    WaitForMultipleObjects(16,threads,TRUE,INFINITE);
    CHECK(winners==1);
    for(int i=0;i<16;++i){CloseHandle(threads[i]);backend_governor_leave(&contenders[i],6100);}

    backend_governor_reset();
    for(int i=0;i<4;++i)CHECK(decode_scheduler_reserve_gpu_slot());
    CHECK(!decode_scheduler_reserve_gpu_slot());
    decode_scheduler_runtime_gpu_permission(1);
    CHECK(decode_scheduler_reserve_gpu_slot());
    CHECK(!decode_scheduler_reserve_gpu_slot()); /* one-shot permission */
    for(int i=0;i<5;++i)decode_scheduler_release_gpu_slot();
    decode_scheduler_pause_gpu_open(1);
    CHECK(!decode_scheduler_reserve_gpu_slot());
    decode_scheduler_runtime_gpu_permission(2); /* explicit ABI keeps initial cap */
    CHECK(decode_scheduler_reserve_gpu_slot());
    decode_scheduler_release_gpu_slot();
    backend_governor_reset();
    healthy(1000);
    a=(BackendParticipant){0}; b=(BackendParticipant){0};
    CHECK(claim(&a,0,6000)==1);
    backend_governor_set_stopping();
    CHECK(backend_governor_claim(&b,0,1,1,0,2,6000)==0);
    backend_governor_finish(&a,1,1,6100);
    sample(0,7000,99,10,4000);
    CHECK(claim(&b,1,7000)==0);
    backend_governor_reset();
    printf("backend governor failures=%d\n",failures);
    return failures ? 1 : 0;
}
