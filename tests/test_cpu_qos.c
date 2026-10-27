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
    if(failures) return 1;
    puts("test_cpu_qos OK");
    return 0;
}
