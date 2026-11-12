#include "gpu_capacity.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)
#define DATA(n) (GPU_CAPACITY_TEST_DATA "/" n)

static GcSource look(unsigned v, unsigned d, unsigned s, GaAdapter *a) {
    memset(a, 0, sizeof *a);
    return gpu_capacity_lookup(v, d, s, a);
}
#define TMPF GPU_CAPACITY_TEST_TMP "/gpu_capacity_case.tmp"
static int write_tmp(const char *text, size_t len) {
    FILE *f = fopen(TMPF, "wb");
    if (!f) return -1;
    fwrite(text, 1, len, f);
    fclose(f);
    return 0;
}
static int load_text(const char *text) {
    if (write_tmp(text, strlen(text)) < 0) { CHECK(!"tmp write"); return 1; }
    return gpu_capacity_load_file(TMPF);
}
static void load_empty(void) { /* reset file data with a valid empty doc */
    CHECK(load_text("{\"version\":1,\"adapters\":[]}") == 0);
}
static char entry_buf[512];
static const char *entry(const char *vendor, const char *hevc, const char *h264, const char *render) {
    snprintf(entry_buf, sizeof entry_buf,
             "{\"version\":1,\"adapters\":[{\"vendor\":%s,\"device\":\"0x1F82\",\"hevc\":%s,\"h264\":%s%s%s}]}",
             vendor, hevc, h264, render ? ",\"render\":" : "", render ? render : "");
    return entry_buf;
}
static void expect_rejected(const char *doc) {
    GaAdapter a;
    int rc = load_text(doc);
    if (rc >= 0) printf("accepted unexpectedly: %s\n", doc);
    CHECK(rc < 0);
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_TABLE && a.decode_cap[GA_CODEC_HEVC] == 3400);
}

int main(void) {
    GaAdapter a;
    /* table_intel_xe */
    CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_TABLE);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 6700 && a.decode_cap[GA_CODEC_H264] == 4500 && a.render_cap == 8300);
    /* table_gtx1650 */
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_TABLE);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 3400 && a.decode_cap[GA_CODEC_H264] == 1750 && a.render_cap == 0);
    /* Quadro P400 (GP107): measured */
    CHECK(look(0x10DE, 0x1CB3, 0, &a) == GC_SOURCE_TABLE);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 1200 && a.decode_cap[GA_CODEC_H264] == 950 && a.render_cap == 0);
    /* RTX 4060 (AD107): measured */
    CHECK(look(0x10DE, 0x2882, 0, &a) == GC_SOURCE_TABLE);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 4650 && a.decode_cap[GA_CODEC_H264] == 2050 && a.render_cap == 0);
    /* estimated rows (NVDEC app note scaling from the measured GTX 1650) */
    CHECK(look(0x10DE, 0x25B0, 0, &a) == GC_SOURCE_TABLE); /* RTX A1000 */
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 3200 && a.decode_cap[GA_CODEC_H264] == 1500 && a.render_cap == 0);
    CHECK(look(0x10DE, 0x25B2, 0, &a) == GC_SOURCE_TABLE); /* RTX A400 */
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 3400 && a.decode_cap[GA_CODEC_H264] == 1700 && a.render_cap == 0);
    /* RTX 3050 desktop: GA106 (2507, 2508 OEM) and GA107 (2582 8GB, 2583 4GB, 2584 6GB) */
    {
        static const unsigned rtx3050[] = {0x2507, 0x2508, 0x2582, 0x2583, 0x2584};
        for (int i = 0; i < 5; ++i) {
            CHECK(look(0x10DE, rtx3050[i], 0, &a) == GC_SOURCE_TABLE);
            CHECK(a.decode_cap[GA_CODEC_HEVC] == 3600 && a.decode_cap[GA_CODEC_H264] == 1700 &&
                  a.render_cap == 0);
        }
        CHECK(look(0x10DE, 0x2509, 0, &a) == GC_SOURCE_UNCALIBRATED); /* gap: not a 3050 */
    }
    /* NVIDIA T1000 4GB (1FB0) / 8GB (1FF0): TU117, Turing, 1 NVDEC, GTX 1650's chip */
    CHECK(look(0x10DE, 0x1FB0, 0, &a) == GC_SOURCE_TABLE);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 3200 && a.decode_cap[GA_CODEC_H264] == 1600 && a.render_cap == 0);
    CHECK(look(0x10DE, 0x1FF0, 0, &a) == GC_SOURCE_TABLE); /* 8 GB measured on its own */
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 2700 && a.decode_cap[GA_CODEC_H264] == 1400 && a.render_cap == 0);
    /* Intel UHD 770: Alder Lake-S GT1 (4680, 4690) and Raptor Lake-S GT1 (A780) */
    {
        static const unsigned uhd770[] = {0x4680, 0x4690};
        for (int i = 0; i < 2; ++i) {
            CHECK(look(0x8086, uhd770[i], 0, &a) == GC_SOURCE_TABLE);
            CHECK(a.decode_cap[GA_CODEC_HEVC] == 7300 && a.decode_cap[GA_CODEC_H264] == 3350 &&
                  a.render_cap == 10000);
        }
        CHECK(look(0x8086, 0xA780, 0, &a) == GC_SOURCE_TABLE); /* RPL-S measured on its own */
        CHECK(a.decode_cap[GA_CODEC_HEVC] == 6650 && a.decode_cap[GA_CODEC_H264] == 3250 &&
              a.render_cap == 10000);
    }
    /* Intel UHD 730 (Raptor Lake-S A782, 1 decode engine): measured */
    CHECK(look(0x8086, 0xA782, 0, &a) == GC_SOURCE_TABLE);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 3350 && a.decode_cap[GA_CODEC_H264] == 1600 &&
          a.render_cap == 10000);
    CHECK(look(0x8086, 0xA781, 0, &a) == GC_SOURCE_UNCALIBRATED); /* neighbours not covered */
    /* unknown_gpu */
    CHECK(look(0x1002, 0x73FF, 0, &a) == GC_SOURCE_UNCALIBRATED);
    CHECK(a.decode_cap[0] == 1750 && a.decode_cap[1] == 1750 && a.decode_cap[2] == 1750 && a.render_cap == 0);
    /* lookup leaves the state flags alone */
    memset(&a, 0, sizeof a);
    a.integrated = 1; a.present = 1; a.saturated = 1; a.excluded = 1;
    gpu_capacity_lookup(0x8086, 0x7D67, 0, &a);
    CHECK(a.integrated == 1 && a.present == 1 && a.saturated == 1 && a.excluded == 1);
    /* file_overrides_table */
    CHECK(gpu_capacity_load_file(DATA("gpu_capacity_override.json")) == 0);
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_CALIBRATION);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 3000 && a.render_cap == 5000);
    /* malformed / missing file: ignored, previous file data kept */
    CHECK(gpu_capacity_load_file(DATA("gpu_capacity_malformed.json")) < 0);
    CHECK(gpu_capacity_load_file(DATA("gpu_capacity_missing.json")) < 0);
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_CALIBRATION);
    /* malformed_file_ignored: lookups return table values */
    load_empty();
    CHECK(gpu_capacity_load_file(DATA("gpu_capacity_malformed.json")) < 0);
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_TABLE && a.decode_cap[GA_CODEC_HEVC] == 3400);
    /* range / finiteness validation: whole file rejected, table values stay */
    load_empty();
    expect_rejected(entry("\"0x10DE\"", "nan", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "inf", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "1e999", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "\"nan\"", "1000", NULL));
    expect_rejected(entry("-1", "1000", "1000", NULL));
    expect_rejected(entry("\"0x100000000\"", "1000", "1000", NULL));
    expect_rejected(entry("1.5", "1000", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "0", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "1000", "0", NULL));
    expect_rejected(entry("\"0x10DE\"", "-5", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "1e7", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "1000", "1000", "-1"));
    expect_rejected(entry("\"0x10DE\"", "1000", "1000", "nan"));
    /* sanity floor: a capacity below GC_MIN_CAP (50 MPix/s) is a typo */
    expect_rejected(entry("\"0x10DE\"", "49", "1000", NULL));
    expect_rejected(entry("\"0x10DE\"", "1000", "10", NULL));
    expect_rejected(entry("\"0x10DE\"", "1000", "1000", "1"));
    CHECK(load_text(entry("\"0x10DE\"", "50", "50", "50")) == 0);
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_CALIBRATION && a.render_cap == 50);
    load_empty();
    CHECK(load_text(entry("\"0x10DE\"", "1000", "1000", NULL)) == 0); /* render absent = off */
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_CALIBRATION && a.render_cap == 0);
    load_empty();
    /* warn once per path; a missing file is silent */
    {
        int w = gpu_capacity_warn_count();
        CHECK(gpu_capacity_load_file(DATA("gpu_capacity_malformed.json")) < 0);
        CHECK(gpu_capacity_load_file(DATA("gpu_capacity_malformed.json")) < 0);
        CHECK(gpu_capacity_warn_count() == w + 1);
        CHECK(gpu_capacity_load_file(TMPF ".missing") < 0);
        CHECK(gpu_capacity_load_file(TMPF ".missing") < 0);
        CHECK(gpu_capacity_warn_count() == w + 1);
    }
    /* every prefix of a valid document: no crash, no partial acceptance */
    {
        const char *doc = "{\"version\":1,\"adapters\":[{\"vendor\":\"0x10DE\",\"device\":\"0x1F82\",\"name\":\"x\\\"y\",\"hevc\":3000,\"h264\":2000,\"render\":500}]}";
        size_t n, len = strlen(doc);
        for (n = 0; n <= len; ++n) {
            int rc;
            CHECK(write_tmp(doc, n) == 0);
            rc = gpu_capacity_load_file(TMPF);
            CHECK(n == len ? rc == 0 : rc < 0);
        }
        load_empty();
    }
    /* subsys_match */
    CHECK(gpu_capacity_load_file(DATA("gpu_capacity_subsys.json")) == 0);
    CHECK(look(0x10DE, 0x1F82, 0, &a) == GC_SOURCE_TABLE);
    CHECK(look(0x10DE, 0x1F82, 0x1234, &a) == GC_SOURCE_CALIBRATION);
    /* foreign_gpu_entry_ignored */
    CHECK(gpu_capacity_load_file(DATA("gpu_capacity_foreign.json")) == 0);
    CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_TABLE && a.decode_cap[GA_CODEC_HEVC] == 6700);
    /* names / default path */
    CHECK(!strcmp(gc_source_name(GC_SOURCE_TABLE), "table"));
    CHECK(!strcmp(gc_source_name(GC_SOURCE_CALIBRATION), "calibration"));
    CHECK(!strcmp(gc_source_name(GC_SOURCE_UNCALIBRATED), "uncalibrated"));
    CHECK(strstr(gpu_capacity_default_path(), "gpu_capacity.json") != NULL);
    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("test_gpu_capacity OK\n");
    return 0;
}
