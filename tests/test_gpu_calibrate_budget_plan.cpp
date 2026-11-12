#include "budget_plan.h"

#include <cstdio>

static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)

using gvb::Monitor;
using gvb::Placement;

static Monitor mon(int x, int y, unsigned lo, int hi) {
    Monitor m;
    m.x = x; m.y = y; m.luidLow = lo; m.luidHigh = hi;
    return m;
}

int main() {
    /* The measured machine: DISPLAY1 (0,0) on NVIDIA 0x97de, DISPLAY5 (-1920,0) on Intel 0xb2eb. */
    const std::vector<Monitor> two = {mon(0, 0, 0x97de, 0), mon(-1920, 0, 0xb2eb, 0)};

    /* own_monitor_of_each_gpu */
    gvb::Spot s = gvb::pickSpot(two, 0xb2eb, 0, Placement::Own);
    CHECK(s.found && s.x == -1920 && s.y == 0);
    s = gvb::pickSpot(two, 0x97de, 0, Placement::Own);
    CHECK(s.found && s.x == 0 && s.y == 0);

    /* other_gpu_monitor: the cross-adapter case */
    s = gvb::pickSpot(two, 0xb2eb, 0, Placement::Other);
    CHECK(s.found && s.x == 0);
    s = gvb::pickSpot(two, 0x97de, 0, Placement::Other);
    CHECK(s.found && s.x == -1920);

    /* luid_high_is_part_of_the_identity */
    const std::vector<Monitor> hi = {mon(0, 0, 0x1234, 1)};
    CHECK(!gvb::pickSpot(hi, 0x1234, 0, Placement::Own).found);
    CHECK(gvb::pickSpot(hi, 0x1234, 1, Placement::Own).found);
    CHECK(gvb::pickSpot(hi, 0x1234, 0, Placement::Other).found);

    /* single_gpu_machine: no other-GPU monitor; a GPU without outputs has no own monitor */
    const std::vector<Monitor> one = {mon(0, 0, 0xa782, 0), mon(1920, 0, 0xa782, 0)};
    CHECK(gvb::pickSpot(one, 0xa782, 0, Placement::Own).found);
    CHECK(!gvb::pickSpot(one, 0xa782, 0, Placement::Other).found);
    CHECK(!gvb::pickSpot(one, 0x97de, 0, Placement::Own).found);
    CHECK(gvb::pickSpot(one, 0x97de, 0, Placement::Other).found);

    /* first_match_in_input_order */
    s = gvb::pickSpot(one, 0xa782, 0, Placement::Own);
    CHECK(s.x == 0);

    /* no_monitor_at_all */
    CHECK(!gvb::pickSpot({}, 0xa782, 0, Placement::Own).found);
    CHECK(!gvb::pickSpot({}, 0xa782, 0, Placement::Other).found);

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("test_gpu_calibrate_budget_plan OK\n");
    return 0;
}
