#include "gpu_counters.h"
#include <math.h>
#include <stdio.h>
static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)
#define NEAR(a,b) (fabs((a)-(b))<1e-9)
static void igpu_memory(void) {
    const uint64_t G=1024ull*1024*1024;
    GpuMemorySegment local={8*G,1*G}, non_local={6*G,2*G}, zero={0,0};
    double used=-1,budget=-1;
    gpu_memory_pick(1,local,non_local,&used,&budget);
    CHECK(NEAR(budget,6144)); CHECK(NEAR(used,2048));
    gpu_memory_pick(1,local,zero,&used,&budget);
    CHECK(NEAR(budget,8192)); CHECK(NEAR(used,1024));
    gpu_memory_pick(0,local,non_local,&used,&budget);
    CHECK(NEAR(budget,8192)); CHECK(NEAR(used,1024));
}
/* Qt's render adapter: most video-decode engines, ties -> more free memory. */
static void pick_most_decode_engines(void) {
    GpuRenderCandidate c[] = {{1,3000},{2,1500}};
    CHECK(gpu_pick_render_adapter(c,2)==1);
}
static void tie_breaks_on_memory(void) {
    GpuRenderCandidate c[] = {{1,1000},{1,3000}};
    CHECK(gpu_pick_render_adapter(c,2)==1);
}
static void single_gpu(void) {
    GpuRenderCandidate c[] = {{1,2000}};
    CHECK(gpu_pick_render_adapter(c,1)==0);
}
static void zero_engines_info(void) {
    /* D3DKMT failed on both adapters: still a choice, by memory. */
    GpuRenderCandidate c[] = {{0,500},{0,4000}};
    CHECK(gpu_pick_render_adapter(c,2)==1);
}
static void empty(void) {
    CHECK(gpu_pick_render_adapter(NULL,0)==-1);
}
int main(void) {
    igpu_memory();
    pick_most_decode_engines(); tie_breaks_on_memory(); single_gpu();
    zero_engines_info(); empty();
    printf("gpu counters failures=%d\n",failures);
    return failures ? 1 : 0;
}
