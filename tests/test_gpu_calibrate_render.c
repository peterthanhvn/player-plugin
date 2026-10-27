/* gpu_calibrate's render-capacity decision (gpu_capacity_choose_render): a
 * failed measurement never becomes "render term off" silently. */
#include "gpu_capacity.h"
#include <stdio.h>

static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)

int main(void) {
    double out;
    /* default: measured value kept */
    out = -1;
    CHECK(gpu_capacity_choose_render(8123, 0, 0, 8300, &out) == GC_RENDER_OK && out == 8123);
    /* default: failed measurement (0) refuses the entry, table or not */
    out = -1;
    CHECK(gpu_capacity_choose_render(0, 0, 0, 8300, &out) == GC_RENDER_MEASURE_FAILED && out == -1); /* untouched */
    CHECK(gpu_capacity_choose_render(0, 0, 0, 0, &out) == GC_RENDER_MEASURE_FAILED);
    CHECK(gpu_capacity_choose_render(-5, 0, 0, 8300, &out) == GC_RENDER_MEASURE_FAILED);
    CHECK(gpu_capacity_choose_render(1e7, 0, 0, 8300, &out) == GC_RENDER_MEASURE_FAILED);
    /* --no-render: entry without render, whatever was measured */
    out = -1;
    CHECK(gpu_capacity_choose_render(0, 1, 0, 8300, &out) == GC_RENDER_OK && out == 0);
    CHECK(gpu_capacity_choose_render(9000, 1, 0, 8300, &out) == GC_RENDER_OK && out == 0);
    /* --keep-table-render: table value, or refused when the table has none */
    out = -1;
    CHECK(gpu_capacity_choose_render(0, 0, 1, 8300, &out) == GC_RENDER_OK && out == 8300);
    CHECK(gpu_capacity_choose_render(9000, 0, 1, 8300, &out) == GC_RENDER_OK && out == 8300);
    CHECK(gpu_capacity_choose_render(9000, 0, 1, 0, &out) == GC_RENDER_NO_TABLE_VALUE);
    /* both flags: contradictory, refused */
    CHECK(gpu_capacity_choose_render(9000, 1, 1, 8300, &out) == GC_RENDER_BAD_FLAGS);
    /* what ends in the file always loads (render 0 or a valid value) */
    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("test_gpu_calibrate_render OK\n");
    return 0;
}
