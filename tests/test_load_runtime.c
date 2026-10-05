/* Optional local-file/camera integration: continuing output is required.
 * hardware_observed=0 is explicitly not a GPU validation. */
#include "player.h"
#include "player_sync.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    if (argc < 2) { puts("usage: test_load_runtime <file-or-url> [seconds=30]"); return 2; }
    Player *p[6] = {0};
    uint64_t seq[6] = {0}, previous[6] = {0};
    int failures = 0, observed_hw = 0, observed_sw = 0;
    int seconds = argc > 2 ? atoi(argv[2]) : 30;
    if (seconds < 10 || seconds > 3600) return 2;
    player_global_init();
    player_log_set_console_enabled(1);
    for (int i = 0; i < 6; ++i) {
        p[i] = player_create();
        if (!p[i]) { failures++; goto cleanup; }
        player_set_decode_mode(p[i], PLAYER_DECODE_MODE_AUTO);
        player_set_output_size(p[i], 640, 360);
        if (player_open(p[i], argv[1], 0, PLAYER_SOURCE_AUTO, URL_SOURCE_LIVE) < 0) {
            failures++; goto cleanup;
        }
    }
    int64_t start=player_tick_ms(), report=start;
    while (player_tick_ms()-start < (int64_t)seconds*1000) {
        for (int i = 0; i < 6; ++i) {
            PlayerFrame *f = NULL;
            if (player_acquire_frame(p[i], seq[i], &f)) {
                PlayerFrameInfo info;
                player_frame_info(f, &info); seq[i] = info.seq;
                player_frame_release(f);
            }
        }
        if (player_tick_ms()-report >= 5000) {
            report=player_tick_ms();
            int hardware=0;
            for (int i = 0; i < 6; ++i) {
                int hw=player_is_hardware_decode_active(p[i]);
                observed_hw |= hw; observed_sw |= !hw; hardware+=hw;
                printf("t=%ds stream=%d backend=%s frames=%llu\n", (int)((report-start)/1000), i,
                       player_decode_backend_name(player_get_decode_backend(p[i])),
                       (unsigned long long)seq[i]);
                if (report-start > 10000 && seq[i] <= previous[i]) ++failures;
                previous[i] = seq[i];
            }
            if(hardware>4) ++failures;
            fflush(stdout);
        }
        player_sleep_ms(10);
    }
cleanup:
    for (int i = 0; i < 6; ++i) if (p[i]) player_destroy(p[i]);
    player_global_deinit();
    printf("runtime failures=%d hardware_observed=%d software_observed=%d\n", failures, observed_hw, observed_sw);
    return failures ? 1 : 0;
}
