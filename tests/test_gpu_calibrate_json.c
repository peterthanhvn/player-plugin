/* gpu_calibrate's JSON writer (gpu_capacity_write_*) round-trips through the
 * plugin's reader (gpu_capacity_load_file): one schema, one implementation. */
#include "gpu_capacity.h"
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)
#define TMPF GPU_CAPACITY_TEST_TMP "/gpu_calibrate_json.tmp"

static GcSource look(unsigned v, unsigned d, unsigned s, GaAdapter *a) {
    memset(a, 0, sizeof *a);
    return gpu_capacity_lookup(v, d, s, a);
}

int main(void) {
    GaAdapter a;
    GcFileEntry e[2];
    char row[256];
    memset(e, 0, sizeof e);

    /* writer_round_trip */
    e[0].vendor = 0x8086; e[0].device = 0x7D67;
    e[0].hevc = 6000; e[0].h264 = 4000; e[0].other = 4000; e[0].render = 9000;
    snprintf(e[0].name, sizeof e[0].name, "Intel(R) \"Arc\" \\ Graphics\t");
    snprintf(e[0].driver, sizeof e[0].driver, "32.0.101.6913");
    snprintf(e[0].date, sizeof e[0].date, "2026-10-21");
    /* second entry: subsys, no render (render 0 = not written) */
    e[1].vendor = 0x10DE; e[1].device = 0x1F82; e[1].subsys = 0x87341043;
    e[1].hevc = 3123.5; e[1].h264 = 1700; e[1].other = 1700; e[1].render = 0;
    snprintf(e[1].name, sizeof e[1].name, "NVIDIA GeForce GTX 1650");
    CHECK(gpu_capacity_write_file(TMPF, e, 2) == 0);
    CHECK(gpu_capacity_load_file(TMPF) == 0);
    CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_CALIBRATION);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 6000 && a.decode_cap[GA_CODEC_H264] == 4000 &&
          a.decode_cap[GA_CODEC_OTHER] == 4000 && a.render_cap == 9000);
    CHECK(look(0x10DE, 0x1F82, 0x87341043, &a) == GC_SOURCE_CALIBRATION);
    CHECK(a.decode_cap[GA_CODEC_HEVC] == 3123.5 && a.decode_cap[GA_CODEC_H264] == 1700 &&
          a.render_cap == 0);
    /* subsys non-zero in the entry: another board of the same chip is not matched */
    CHECK(look(0x10DE, 0x1F82, 0x11111111, &a) == GC_SOURCE_TABLE);
    CHECK(gpu_capacity_warn_count() == 0);

    /* writer refuses what the reader would reject (no half-valid file) */
    e[0].hevc = 0;
    CHECK(gpu_capacity_write_file(TMPF, e, 1) < 0);
    e[0].hevc = 1e7;
    CHECK(gpu_capacity_write_file(TMPF, e, 1) < 0);
    e[0].hevc = 49; /* below the 50 MPix/s sanity floor */
    CHECK(gpu_capacity_write_file(TMPF, e, 1) < 0);
    e[0].hevc = 6000; e[0].render = 10;
    CHECK(gpu_capacity_write_file(TMPF, e, 1) < 0);
    e[0].render = 9000;
    e[0].hevc = 6000;
    /* the file from the round trip is still the loaded one */
    CHECK(gpu_capacity_load_file(TMPF) == 0);
    CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_CALIBRATION && a.render_cap == 9000);

    /* empty list writes a valid empty document */
    CHECK(gpu_capacity_write_file(TMPF, e, 0) == 0);
    CHECK(gpu_capacity_load_file(TMPF) == 0);
    CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_TABLE);

    /* worst-case strings: every byte of name/driver/date needs a 6-byte escape,
     * arrays full and unterminated -- still written and loaded back */
    {
        GcFileEntry big = e[0];
        memset(big.name, '\x01', sizeof big.name);
        memset(big.driver, '\x02', sizeof big.driver);
        memset(big.date, '\x03', sizeof big.date);
        CHECK(gpu_capacity_write_file(TMPF, &big, 1) == 0);
        CHECK(gpu_capacity_load_file(TMPF) == 0);
        CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_CALIBRATION && a.render_cap == 9000);
    }

    /* table row: same initializer format as the built-in table */
    CHECK(gpu_capacity_format_table_row(&e[0], row, sizeof row) > 0);
    CHECK(strstr(row, "{0x8086, 0x7D67, 0x7D67, 6000, 4000, 4000, 9000},") == row);

    /* table_lookup ignores calibration data */
    {
        double hevc = 0, h264 = 0, other = 0, render = -1;
        CHECK(gpu_capacity_table_lookup(0x10DE, 0x1F82, &hevc, &h264, &other, &render) == 1);
        CHECK(hevc == 3400 && h264 == 1750 && render == 0);
        CHECK(gpu_capacity_table_lookup(0x1002, 0x73FF, &hevc, &h264, &other, &render) == 0);
    }

    /* utf8_paths: the path is UTF-8 (a non-ACP character here, U+1EC5);
     * write and load go through the wide-char file APIs */
#ifdef _WIN32
    {
        const char *dir = GPU_CAPACITY_TEST_TMP "/cap_\xE1\xBB\x85";
        const char *file = GPU_CAPACITY_TEST_TMP "/cap_\xE1\xBB\x85/gpu_capacity.json";
        wchar_t wdir[1024];
        CHECK(MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, 1024) > 0);
        CreateDirectoryW(wdir, NULL);
        CHECK(gpu_capacity_write_file(file, e, 1) == 0);
        CHECK(gpu_capacity_load_file(file) == 0);
        CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_CALIBRATION && a.render_cap == 9000);
        CHECK(gpu_capacity_write_file(file, e, 0) == 0); /* replaces the existing file */
        CHECK(gpu_capacity_load_file(file) == 0);
        CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_TABLE);
        CHECK(MultiByteToWideChar(CP_UTF8, 0, gpu_capacity_default_path(), -1, wdir, 1024) > 0);
    }
#endif

    /* merge_keeps_other_adapters: gpu_calibrate reads the existing file and
     * replaces only the entries it measured (same vendor/device/subsys);
     * entries of adapters not measured this run (or that failed) stay. */
    {
        GcFileEntry old[3], fresh[2], out[8], back[8];
        unsigned char replaced[3];
        memset(old, 0, sizeof old);
        memset(fresh, 0, sizeof fresh);
        old[0] = e[0]; /* Intel, measured again below */
        old[1] = e[1]; /* NVIDIA subsys 0x87341043, not measured this run */
        old[2] = e[1]; old[2].subsys = 0; old[2].hevc = 2000; /* another board entry */
        CHECK(gpu_capacity_write_file(TMPF, old, 3) == 0);
        CHECK(gpu_capacity_read_entries(TMPF, back, 8) == 3);
        CHECK(back[0].vendor == 0x8086 && back[0].render == 9000 &&
              strcmp(back[0].driver, "32.0.101.6913") == 0 && strcmp(back[0].date, "2026-10-21") == 0);
        CHECK(back[1].subsys == 0x87341043 && back[1].hevc == 3123.5 && back[1].render == 0 &&
              strcmp(back[1].name, "NVIDIA GeForce GTX 1650") == 0);
        CHECK(gpu_capacity_read_entries(TMPF ".missing", back, 8) == GC_READ_MISSING);
        fresh[0] = e[0]; fresh[0].hevc = 6500; /* Intel re-measured */
        fresh[1] = e[0]; fresh[1].vendor = 0x1002; fresh[1].device = 0x73FF; /* new GPU */
        int n = gpu_capacity_merge_entries(back, 3, fresh, 2, out, 8, replaced);
        CHECK(n == 4);
        CHECK(replaced[0] == 1 && replaced[1] == 0 && replaced[2] == 0);
        if (n == 4) {
            CHECK(out[0].vendor == 0x10DE && out[0].subsys == 0x87341043); /* kept, in order */
            CHECK(out[1].vendor == 0x10DE && out[1].subsys == 0 && out[1].hevc == 2000);
            CHECK(out[2].vendor == 0x8086 && out[2].hevc == 6500);
            CHECK(out[3].vendor == 0x1002);
        }
        CHECK(gpu_capacity_merge_entries(back, 3, fresh, 2, out, 3, NULL) < 0); /* too small */
        CHECK(gpu_capacity_write_file(TMPF, out, n) == 0);
        CHECK(gpu_capacity_load_file(TMPF) == 0);
        CHECK(look(0x10DE, 0x1F82, 0x87341043, &a) == GC_SOURCE_CALIBRATION &&
              a.decode_cap[GA_CODEC_HEVC] == 3123.5);
        CHECK(look(0x8086, 0x7D67, 0, &a) == GC_SOURCE_CALIBRATION &&
              a.decode_cap[GA_CODEC_HEVC] == 6500);
        /* a malformed existing file is reported (the tool then refuses to
         * overwrite it rather than silently dropping its entries) */
        {
            FILE *f = fopen(TMPF, "wb");
            if (f) { fputs("{\"version\":1,\"adapters\":[{", f); fclose(f); }
            CHECK(gpu_capacity_read_entries(TMPF, back, 8) == GC_READ_MALFORMED);
        }
    }

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("test_gpu_calibrate_json OK\n");
    return 0;
}
