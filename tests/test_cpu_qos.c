#include "cpu_qos.h"
#include <stdio.h>
static int failures;
#define CHECK(x) do {if(!(x)){printf("FAIL %d: %s\n",__LINE__,#x);++failures;}}while(0)
int main(void) {
    uint32_t out[8];
    /* Hybrid (Core Ultra 5 250K Plus layout, shortened): class 1 = P-cores. */
    CpuQosSet hybrid[]={{256,1},{257,1},{258,0},{259,0},{266,1},{270,0}};
    int n=cpu_qos_pick_performance_sets(hybrid,6,out,8);
    CHECK(n==3 && out[0]==256 && out[1]==257 && out[2]==266);
    /* Not hybrid (i5-12400F, Ryzen desktop): one class, nothing to pin. */
    CpuQosSet uniform[]={{256,0},{257,0},{258,0}};
    CHECK(cpu_qos_pick_performance_sets(uniform,3,out,8)==0);
    /* Higher class wins whatever its value or position. */
    CpuQosSet three[]={{1,2},{2,0},{3,1},{4,2}};
    n=cpu_qos_pick_performance_sets(three,4,out,8);
    CHECK(n==2 && out[0]==1 && out[1]==4);
    /* Output buffer too small: nothing rather than a partial core list. */
    CHECK(cpu_qos_pick_performance_sets(hybrid,6,out,2)==0);
    CHECK(cpu_qos_pick_performance_sets(NULL,0,out,8)==0);
    CHECK(cpu_qos_pick_performance_sets(hybrid,6,NULL,0)==0);
    /* Logical CPU numbers of the performance cores (group 0 only), for the
     * per-core load the CPU gate watches. */
    {
        uint8_t cpus[32];
        /* Core Ultra 5 250K Plus: P = 0 1 10 11 12 13 (class 1), E = class 0. */
        CpuQosCpu ultra[]={{0,0,1},{1,0,1},{2,0,0},{3,0,0},{4,0,0},{5,0,0},{6,0,0},{7,0,0},
                           {8,0,0},{9,0,0},{10,0,1},{11,0,1},{12,0,1},{13,0,1},{14,0,0},
                           {15,0,0},{16,0,0},{17,0,0}};
        int k=cpu_qos_performance_cpus(ultra,18,cpus,32);
        CHECK(k==6 && cpus[0]==0 && cpus[1]==1 && cpus[2]==10 && cpus[3]==11 &&
              cpus[4]==12 && cpus[5]==13);
        /* One core type: no performance subset. */
        CpuQosCpu flat[]={{0,0,0},{1,0,0},{2,0,0}};
        CHECK(cpu_qos_performance_cpus(flat,3,cpus,32)==0);
        /* Group 1 CPUs are not in the group-0 load table: left out. */
        CpuQosCpu groups[]={{0,0,1},{1,0,0},{0,1,1},{2,0,1}};
        k=cpu_qos_performance_cpus(groups,4,cpus,32);
        CHECK(k==2 && cpus[0]==0 && cpus[1]==2);
        /* Too small an output: nothing, as for the set ids. */
        CHECK(cpu_qos_performance_cpus(ultra,18,cpus,3)==0);
        CHECK(cpu_qos_performance_cpus(NULL,0,cpus,32)==0);
    }
    if(failures) return 1;
    puts("test_cpu_qos OK");
    return 0;
}
