#include "gpu_allocator.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

static int failures;
#define CHECK(x) do { if(!(x)) { printf("FAIL %d: %s\n",__LINE__,#x); ++failures; } } while(0)

#define MiB ((uint64_t)1 << 20)
#define BIG ((uint64_t)1 << 40)
static const double COST = 3840.0 * 2160 * 30 / 1e6;
static const uint64_t EST = (uint64_t)(3840.0 * 2160 * 1.5 * 29); /* 4K, 29 frames */

static void adapter(int i, double h264, double hevc, double render, int integrated) {
    GaAdapter a = {{h264, hevc, h264}, render, integrated, 1, 0, 0};
    ga_set_adapter(i, &a);
}

static GaRequest request(int codec, uint64_t est) {
    GaRequest r;
    memset(&r, 0, sizeof(r));
    r.codec = codec;
    r.cost = COST;
    r.render_cost = COST;
    r.bit_depth = 8;
    r.qt_adapter = 0;
    r.codec_mask = 0xFF;
    r.vram_estimate = est;
    r.avail_ram = UINT64_MAX;
    for (int i = 0; i < GA_MAX_ADAPTERS; ++i) { r.mem[i].known = 1; r.mem[i].budget = BIG; }
    return r;
}

static void cost_defaults(void) {
    CHECK(fabs(ga_stream_cost(3840, 2160, 30) - 248.832) < 1e-9);
    CHECK(fabs(ga_stream_cost(3840, 2160, 0) - 248.832) < 1e-9);
    CHECK(fabs(ga_stream_cost(3840, 2160, 300) - 248.832) < 1e-9);
    CHECK(ga_stream_cost(0, 0, 25) == ga_stream_cost(3840, 2160, 25));
    CHECK(ga_codec_class(27) == GA_CODEC_H264 && ga_codec_class(173) == GA_CODEC_HEVC);
    CHECK(ga_codec_class(1) == GA_CODEC_OTHER);
}

static void qt_first_then_headroom(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    adapter(1, 1750, 3400, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, EST);
    r.mem[1].budget = 9 * EST + 256 * MiB + MiB; /* nine sessions fit, a tenth does not */
    GaTicket t[64];
    int n = 0;
    for (int i = 0; i < 21; ++i, ++n) CHECK(ga_reserve(&r, &t[n]) == 0);
    CHECK(strcmp(t[0].reason, "qt") == 0);
    CHECK(ga_reserve(&r, &t[n]) == 1); /* Qt adapter at 0.8 */
    CHECK(strcmp(t[n].reason, "headroom") == 0);
    ++n;
    for (int i = 1; i < 9; ++i, ++n) CHECK(ga_reserve(&r, &t[n]) == 1);
    CHECK(ga_reserve(&r, &t[n]) == GA_TARGET_CPU);
    CHECK(strstr(t[n].reason, "no capacity") != NULL);
    CHECK(strstr(t[n].reason, "fallback cpu") != NULL);
}

static void headroom_picks_least_loaded(void) {
    ga_reset();
    adapter(0, 50000, 50000, 0, 0);
    adapter(1, 100000, 200000, 0, 0);
    adapter(2, 100000, 200000, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    r.qt_adapter = -1;
    GaTicket a, b, c;
    CHECK(ga_reserve(&r, &a) == 1); /* most headroom, lowest index on tie */
    CHECK(strcmp(a.reason, "headroom") == 0);
    CHECK(ga_reserve(&r, &b) == 2);
    CHECK(ga_reserve(&r, &c) == 1);
}

static void render_term_binds_qt(void) {
    ga_reset();
    adapter(0, 100000, 100000, 2000, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket t[10];
    for (int i = 0; i < 6; ++i) CHECK(ga_reserve(&r, &t[i]) == 0);
    CHECK(ga_reserve(&r, &t[6]) == GA_TARGET_CPU);
    adapter(1, 100000, 100000, 0, 0);
    CHECK(ga_reserve(&r, &t[7]) == 1);
}

static void render_off_when_zero(void) {
    ga_reset();
    adapter(0, 100000, 100000, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    r.render_cost = 1e9;
    GaTicket t;
    CHECK(ga_reserve(&r, &t) == 0);
}

static void bit_depth_10_qt_only(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    adapter(1, 1750, 3400, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    r.bit_depth = 10;
    GaTicket t[24];
    for (int i = 0; i < 21; ++i) CHECK(ga_reserve(&r, &t[i]) == 0);
    CHECK(ga_reserve(&r, &t[21]) == GA_TARGET_CPU);
    r.hardware_only = 1;
    CHECK(ga_reserve(&r, &t[22]) == GA_TARGET_REFUSED);
}

static void hardware_only_refused(void) {
    ga_reset();
    GaRequest r = request(GA_CODEC_H264, 0);
    GaTicket t;
    CHECK(ga_reserve(&r, &t) == GA_TARGET_CPU);
    r.hardware_only = 1;
    CHECK(ga_reserve(&r, &t) == GA_TARGET_REFUSED);
}

static void saturated_and_excluded_skip(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    adapter(1, 1750, 3400, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket t;
    ga_set_saturated(0, 1);
    CHECK(ga_reserve(&r, &t) == 1);
    ga_release(&t);
    ga_set_saturated(0, 0);
    ga_set_excluded(0, 1);
    CHECK(ga_reserve(&r, &t) == 1);
    ga_release(&t);
    ga_set_excluded(1, 1);
    CHECK(ga_reserve(&r, &t) == GA_TARGET_CPU);
    CHECK(strstr(t.reason, "excluded") != NULL);
    ga_set_excluded(0, 0);
    ga_set_excluded(1, 0);
    r.codec_mask = 0x2;
    CHECK(ga_reserve(&r, &t) == 1); /* adapter 0 does not decode it */
}

static void release_clears_saturated(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket t, u;
    CHECK(ga_reserve(&r, &t) == 0);
    ga_set_saturated(0, 1);
    CHECK(ga_reserve(&r, &u) == GA_TARGET_CPU);
    ga_release(&t);
    ga_release(&t); /* idempotent */
    double load;
    int s;
    ga_debug_load(0, &load, NULL, &s);
    CHECK(s == 0 && load == 0);
    CHECK(ga_reserve(&r, &u) == 0);
}

static void excluded_survives_release(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket t, u;
    CHECK(ga_reserve(&r, &t) == 0);
    ga_set_excluded(0, 1);
    ga_release(&t);
    CHECK(ga_reserve(&r, &u) == GA_TARGET_CPU);
}

static void vram_rule(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, EST);
    GaTicket t, u;
    /* first session: estimate + 256 MiB margin + 48 MiB first-session extra */
    r.mem[0].usage = 1000 * MiB;
    r.mem[0].budget = r.mem[0].usage + EST + 304 * MiB - 1;
    CHECK(ga_reserve(&r, &t) == GA_TARGET_CPU);
    CHECK(strstr(t.reason, "vram") != NULL);
    r.mem[0].budget += 1;
    CHECK(ga_reserve(&r, &t) == 0);
    /* second session: no first-session extra, the first one is still in flight */
    r.mem[0].budget = r.mem[0].usage + 2 * EST + 256 * MiB - 1;
    CHECK(ga_reserve(&r, &u) == GA_TARGET_CPU);
    r.mem[0].budget += 1;
    CHECK(ga_reserve(&r, &u) == 0);
    /* unknown memory fails */
    ga_release(&u);
    r.mem[0].known = 0;
    CHECK(ga_reserve(&r, &u) == GA_TARGET_CPU);
}

static void integrated_ram_rule(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 1);
    GaRequest r = request(GA_CODEC_HEVC, EST);
    GaTicket t, u;
    r.avail_ram = EST + 304 * MiB - 1;
    CHECK(ga_reserve(&r, &t) == GA_TARGET_CPU);
    CHECK(strstr(t.reason, "ram") != NULL);
    r.avail_ram += 1;
    CHECK(ga_reserve(&r, &t) == 0);
    /* a discrete adapter ignores system RAM */
    adapter(1, 1750, 3400, 0, 0);
    r.qt_adapter = 1;
    r.avail_ram = 0;
    CHECK(ga_reserve(&r, &u) == 1);
}

/* integrated_ram_only: an integrated adapter with a known system RAM reading
 * is judged by the RAM rule alone (its shared budget is not checked as well),
 * with the RAM margin (GA_RAM_MARGIN), not the VRAM margin. */
static void integrated_ram_only(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 1);
    GaRequest r = request(GA_CODEC_HEVC, EST);
    GaTicket t;
    r.mem[0].budget = EST; /* the shared budget alone would refuse (vram) */
    r.avail_ram = 3072 * MiB;
    CHECK(ga_reserve(&r, &t) == 0);
    ga_release(&t);
    /* first session: estimate + RAM margin + first-session extra */
    r.avail_ram = EST + GA_RAM_MARGIN + 48 * MiB - 1;
    CHECK(ga_reserve(&r, &t) == GA_TARGET_CPU);
    CHECK(strstr(t.reason, "(ram)") != NULL && strstr(t.reason, "(vram)") == NULL);
    r.avail_ram += 1;
    CHECK(ga_reserve(&r, &t) == 0);
    ga_release(&t);
    /* RAM unknown: the shared budget decides */
    r.avail_ram = UINT64_MAX;
    CHECK(ga_reserve(&r, &t) == GA_TARGET_CPU);
    CHECK(strstr(t.reason, "(vram)") != NULL);
}

/* integrated_burst_ram: 3 GB free RAM, large budget. Settling as they go (the
 * pool is committed, the live RAM reading takes it over) the burst is bounded
 * by capacity (21 4K30 HEVC on 6700 MPix/s), not by RAM; with nothing settled
 * the in-flight estimates never exceed avail_ram - margin. */
static void integrated_burst_ram(void) {
    const uint64_t avail = 3072 * MiB;
    GaTicket t[64];
    int settled = 0, unsettled = 0;
    ga_reset();
    adapter(0, 4500, 6700, 0, 1);
    GaRequest r = request(GA_CODEC_HEVC, EST);
    r.avail_ram = avail;
    while (settled < 64 && ga_reserve(&r, &t[settled]) == 0) ga_settle(&t[settled++], 0);
    printf("integrated burst, settling: %d admitted\n", settled);
    CHECK(settled >= 8);
    CHECK(settled == 21); /* capacity: 21 x 248.8 / 6700 = 0.78 */
    ga_reset();
    adapter(0, 4500, 6700, 0, 1);
    while (unsettled < 64 && ga_reserve(&r, &t[unsettled]) == 0) ++unsettled;
    printf("integrated burst, nothing settled: %d admitted\n", unsettled);
    CHECK(unsettled >= 1);
    CHECK((uint64_t)unsettled * EST + GA_RAM_MARGIN <= avail);
    CHECK((uint64_t)(unsettled + 1) * EST + GA_RAM_MARGIN > avail);
    CHECK(ga_debug_inflight(0) == (uint64_t)unsettled * EST);
}

/* settle: reserve -> settle -> in-flight 0 (memory now counted by the live
 * reading) -> release keeps load/sessions correct and never goes negative. */
static void settle_drops_inflight(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 100 * MiB);
    GaTicket t, u;
    CHECK(ga_reserve(&r, &t) == 0 && ga_reserve(&r, &u) == 0);
    CHECK(ga_debug_inflight(0) == 200 * MiB);
    ga_settle(&t, 0);
    CHECK(ga_debug_inflight(0) == 100 * MiB);
    ga_settle(&t, 0); /* idempotent */
    CHECK(ga_debug_inflight(0) == 100 * MiB);
    double load = 0;
    int sessions = 0;
    ga_debug_load(0, &load, NULL, &sessions);
    CHECK(sessions == 2 && fabs(load - 2 * COST / 6700) < 1e-9);
    ga_release(&t); /* drops only what remains (nothing) */
    CHECK(ga_debug_inflight(0) == 100 * MiB);
    ga_debug_load(0, &load, NULL, &sessions);
    CHECK(sessions == 1 && fabs(load - COST / 6700) < 1e-9);
    ga_release(&u);
    CHECK(ga_debug_inflight(0) == 0);
    ga_settle(&u, 0); /* after release: no effect */
    CHECK(ga_debug_inflight(0) == 0);
}

/* settle_keep: the pool covers part of the estimate; the rest stays in
 * flight until the final settle (or release). keep never grows it. */
static void settle_keep_partial(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 100 * MiB);
    GaTicket t;
    CHECK(ga_reserve(&r, &t) == 0);
    ga_settle(&t, 30 * MiB);
    CHECK(ga_debug_inflight(0) == 30 * MiB);
    ga_settle(&t, 80 * MiB); /* never grows */
    CHECK(ga_debug_inflight(0) == 30 * MiB);
    ga_release(&t);
    CHECK(ga_debug_inflight(0) == 0);
    /* settled sessions free the VRAM rule for the next reserve */
    r.mem[0].budget = 100 * MiB + 304 * MiB; /* exactly one first session fits */
    GaTicket a, b;
    CHECK(ga_reserve(&r, &a) == 0);
    r.mem[0].budget = 2 * 100 * MiB + 256 * MiB; /* live usage 0 in this test */
    CHECK(ga_reserve(&r, &b) == 0); /* a still in flight: fits exactly */
    ga_release(&b);
    r.mem[0].budget -= 1;
    CHECK(ga_reserve(&r, &b) == GA_TARGET_CPU);
    ga_settle(&a, 0); /* a's surfaces now in the live reading: in-flight gone */
    r.mem[0].budget = 100 * MiB + 256 * MiB;
    CHECK(ga_reserve(&r, &b) == 0);
}

/* render term only on Qt's adapter (spec 5.4): a secondary adapter with a
 * render capacity is never limited by render. */
static void render_term_only_on_qt(void) {
    ga_reset();
    adapter(0, 100000, 100000, 2000, 0); /* render capacity, but not Qt's */
    adapter(1, 0, 0, 0, 0);               /* Qt's adapter, decodes nothing */
    GaRequest r = request(GA_CODEC_HEVC, 0);
    r.qt_adapter = 1;
    GaTicket t[10];
    for (int i = 0; i < 10; ++i) CHECK(ga_reserve(&r, &t[i]) == 0);
    double render = 1;
    ga_debug_load(0, NULL, &render, NULL);
    CHECK(render == 0);
    for (int i = 0; i < 10; ++i) ga_release(&t[i]);
}

/* release clears the reason (no stale "qt"/"headroom" after a reject). */
static void release_clears_reason(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket t;
    CHECK(ga_reserve(&r, &t) == 0 && strcmp(t.reason, "qt") == 0);
    ga_release(&t);
    CHECK(t.reason[0] == '\0');
}

#define THREADS 40
static GaRequest g_req;
static GaTicket g_t[THREADS];
#ifdef _WIN32
static DWORD WINAPI worker(LPVOID p) { ga_reserve(&g_req, &g_t[(intptr_t)p]); return 0; }
#else
static void *worker(void *p) { ga_reserve(&g_req, &g_t[(intptr_t)p]); return NULL; }
#endif

static void concurrent_reserve_respects_threshold(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    g_req = request(GA_CODEC_HEVC, 0);
#ifdef _WIN32
    HANDLE h[THREADS];
    for (intptr_t i = 0; i < THREADS; ++i) h[i] = CreateThread(NULL, 0, worker, (LPVOID)i, 0, NULL);
    WaitForMultipleObjects(THREADS, h, TRUE, INFINITE);
    for (int i = 0; i < THREADS; ++i) CloseHandle(h[i]);
#else
    pthread_t h[THREADS];
    for (intptr_t i = 0; i < THREADS; ++i) pthread_create(&h[i], NULL, worker, (void *)i);
    for (int i = 0; i < THREADS; ++i) pthread_join(h[i], NULL);
#endif
    int gpu = 0;
    for (int i = 0; i < THREADS; ++i) gpu += g_t[i].target == 0;
    CHECK(gpu == 21);
}

/* Saturated guard decision (spec 5.5): one sample per 1 s window. arrival
 * < 0: not measured (a file: the reader is throttled by the queue). */
static int sat(GaSatWindow *w, double decoded, double declared, double arrival, int starved,
               int64_t t) {
    GaSatSample s;
    s.decoded_fps = decoded;
    s.source_fps = declared;
    s.arrival_fps = arrival;
    s.starved = starved;
    return ga_saturation_step(w, &s, t);
}

/* `seconds` samples of the same input; returns the second of the first flag,
 * 0 when never flagged. */
static int sat_run(double decoded, double declared, double arrival, int starved, int seconds) {
    GaSatWindow w;
    memset(&w, 0, sizeof(w));
    for (int s = 1; s <= seconds; ++s)
        if (sat(&w, decoded, declared, arrival, starved, s * 1000)) return s;
    return 0;
}

static void saturation_step_rule(void) {
    GaSatWindow w;
    /* 50 % of a declared 30 fps file: flagged after 5 s of samples, not before. */
    CHECK(sat_run(15, 30, -1, 0, 20) == 5);
    /* the run restarts after a flag */
    memset(&w, 0, sizeof(w));
    for (int s = 1; s <= 4; ++s) CHECK(sat(&w, 15, 30, -1, 0, s * 1000) == 0);
    CHECK(sat(&w, 15, 30, -1, 0, 5000) == 1);
    CHECK(sat(&w, 15, 30, -1, 0, 6000) == 0);
    /* a starved window (queue ran empty / decoder waited) restarts the run */
    memset(&w, 0, sizeof(w));
    for (int s = 1; s <= 3; ++s) CHECK(sat(&w, 15, 30, -1, 0, s * 1000) == 0);
    CHECK(sat(&w, 15, 30, -1, 1, 4000) == 0);
    for (int s = 5; s <= 8; ++s) CHECK(sat(&w, 15, 30, -1, 0, s * 1000) == 0);
    CHECK(sat(&w, 15, 30, -1, 0, 9000) == 1);
    /* starved every window: never, however slow */
    CHECK(sat_run(5, 30, -1, 1, 20) == 0);
    /* at or above 0.95 x: never; one good window breaks the run */
    CHECK(sat_run(29, 30, -1, 0, 20) == 0);
    memset(&w, 0, sizeof(w));
    for (int s = 1; s <= 4; ++s) CHECK(sat(&w, 20, 30, -1, 0, s * 1000) == 0);
    CHECK(sat(&w, 30, 30, -1, 0, 5000) == 0);
    for (int s = 6; s <= 9; ++s) CHECK(sat(&w, 20, 30, -1, 0, s * 1000) == 0);
    CHECK(sat(&w, 20, 30, -1, 0, 10000) == 1);
    /* a declared 60 fps file decoding at 40 */
    CHECK(sat_run(40, 60, -1, 0, 20) == 5);
    /* timebase-like declared rate (> 240) counts as undeclared */
    CHECK(sat_run(29, 90000, -1, 0, 20) == 0);
}

/* Live sources: the arrival rate is the reference when the declared rate is
 * missing, and caps a declared rate the source does not deliver. */
static void saturation_uses_arrival_rate(void) {
    /* ahihi:// camera: fps 0, really 25 fps, decoded 25 -> never */
    CHECK(sat_run(25, 0, 25, 0, 30) == 0);
    /* a 15 fps camera with fps 0, decoded 15 -> never (no 30 fps default) */
    CHECK(sat_run(15, 0, 15, 0, 30) == 0);
    /* declared 60, arrives at 30, decoded 30 -> never */
    CHECK(sat_run(30, 60, 30, 0, 30) == 0);
    /* truly slow decoder: arrives at 30, decoded 20, queue never empty */
    CHECK(sat_run(20, 0, 30, 0, 30) == 5);
    CHECK(sat_run(20, 30, 30, 0, 30) == 5);
    /* declared 60 arriving at 30, decoded 20: behind the arrival rate */
    CHECK(sat_run(20, 60, 30, 0, 30) == 5);
    /* no declared rate and no arrival measurement: no reference, never */
    CHECK(sat_run(5, 0, -1, 0, 30) == 0);
    CHECK(sat_run(5, 0, 0, 0, 30) == 0);
}

static void set_saturated_returns_previous(void) {
    ga_reset();
    adapter(0, 4500, 6700, 0, 0);
    CHECK(ga_set_saturated(0, 1) == 0);
    CHECK(ga_set_saturated(0, 1) == 1);
    CHECK(ga_set_saturated(0, 0) == 1);
    CHECK(ga_set_saturated(9, 1) == 0); /* out of range */
}

/* Live counts per target: GPU sessions, CPU-decoded streams, refused total. */
static void summary_counts_targets(void) {
    ga_reset();
    adapter(0, 1000, 1000, 0, 0);
    adapter(1, 1000, 1000, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket q1, q2, q3, a1, a2, a3, c1;
    CHECK(ga_reserve(&r, &q1) == 0);
    CHECK(ga_reserve(&r, &q2) == 0);
    CHECK(ga_reserve(&r, &q3) == 0);  /* 3 x 0.249 = 0.75 on adapter 0 */
    CHECK(ga_reserve(&r, &a1) == 1);
    CHECK(ga_reserve(&r, &a2) == 1);
    CHECK(ga_reserve(&r, &a3) == 1);
    CHECK(ga_reserve(&r, &c1) == GA_TARGET_CPU);
    GaSummary s;
    ga_summary(&s);
    CHECK(s.present[0] && s.present[1] && !s.present[2]);
    CHECK(s.sessions[0] == 3 && s.sessions[1] == 3 && s.cpu == 1 && s.refused == 0);
    GaRequest hw = r;
    hw.hardware_only = 1;
    GaTicket rf;
    CHECK(ga_reserve(&hw, &rf) == GA_TARGET_REFUSED);
    ga_summary(&s);
    CHECK(s.refused == 1);
    /* Release: a CPU ticket leaves the CPU count; releasing twice is a no-op. */
    CHECK(ga_release(&c1) == 1);
    CHECK(ga_release(&c1) == 0);
    CHECK(ga_release(&q1) == 1);
    ga_summary(&s);
    CHECK(s.sessions[0] == 2 && s.cpu == 0);
    /* A GPU session that falls back to software is counted on the CPU. */
    ga_release_to_cpu(&a1);
    ga_summary(&s);
    CHECK(s.sessions[1] == 2 && s.cpu == 1 && a1.target == GA_TARGET_CPU);
    CHECK(ga_release(&a1) == 1);
    ga_summary(&s);
    CHECK(s.cpu == 0);
    /* A stream holding nothing (software only, setup failed, GPU lost) joins
     * the CPU count once; a second call does not count it twice. */
    GaTicket sw;
    memset(&sw, 0, sizeof(sw));
    sw.target = GA_TARGET_REFUSED;
    ga_release_to_cpu(&sw);
    ga_release_to_cpu(&sw);
    ga_summary(&s);
    CHECK(s.cpu == 1 && sw.target == GA_TARGET_CPU);
    CHECK(ga_release(&sw) == 1);
    ga_summary(&s);
    CHECK(s.cpu == 0);
}

static void summary_format_line(void) {
    ga_reset();
    adapter(0, 1000, 1000, 0, 0);
    adapter(1, 1000, 1000, 0, 0);
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket t[3];
    ga_reserve(&r, &t[0]);
    ga_reserve(&r, &t[1]);
    r.qt_adapter = 1;
    ga_reserve(&r, &t[2]);
    GaSummary s;
    ga_summary(&s);
    s.cpu = 1;
    const char *names[GA_MAX_ADAPTERS] = {"Intel(R) Graphics", "NVIDIA GeForce RTX 4060"};
    char line[384];
    ga_format_summary(&s, 0, names, line, sizeof(line));
    /* One group per adapter: index, name, Qt's mark, streams, decode load. */
    CHECK(strstr(line, "gpu0 \"Intel(R) Graphics\" qt-render streams=2 load=0.50") != NULL);
    CHECK(strstr(line, "gpu1 \"NVIDIA GeForce RTX 4060\" streams=1 load=0.25") != NULL);
    CHECK(strstr(line, "cpu streams=1") != NULL);
    CHECK(strstr(line, "refused=0") != NULL);
    CHECK(strstr(line, "total=4") != NULL);
    /* No name known: index only. */
    const char *none[GA_MAX_ADAPTERS] = {0};
    ga_format_summary(&s, -1, none, line, sizeof(line));
    CHECK(strstr(line, "gpu0 streams=2") != NULL && strstr(line, "qt-render") == NULL);
    ga_format_summary(&s, -1, NULL, line, sizeof(line));
    CHECK(strstr(line, "gpu1 streams=1") != NULL);
    char tiny[8];
    CHECK(ga_format_summary(&s, 0, names, tiny, sizeof(tiny)) > 0 && strlen(tiny) < sizeof(tiny));
}

/* Reprice: a held ticket's decode (and Qt render) share follows a measured
 * rate; the freed share is admissible for later streams. */
static void reprice_updates_load(void) {
    ga_reset();
    adapter(0, 1000, 1000, 1000, 0); /* Qt's adapter, render term on */
    GaRequest r = request(GA_CODEC_HEVC, 0);
    GaTicket t[4];
    for (int i = 0; i < 3; ++i) CHECK(ga_reserve(&r, &t[i]) == 0); /* 3 x 0.249 */
    CHECK(ga_reserve(&r, &t[3]) == GA_TARGET_CPU);                 /* 4th: > 0.8 */
    double load = 0, render = 0;
    CHECK(ga_reprice(&t[0], COST / 2, COST / 2) == 1); /* 30 -> 15 fps */
    CHECK(fabs(t[0].cost - COST / 2) < 1e-9 && fabs(t[0].render_cost - COST / 2) < 1e-9);
    ga_debug_load(0, &load, &render, NULL);
    CHECK(fabs(load - 2.5 * COST / 1000) < 1e-9 && fabs(render - 2.5 * COST / 1000) < 1e-9);
    CHECK(ga_release(&t[3]) == 1);
    CHECK(ga_reserve(&r, &t[3]) == GA_TARGET_CPU); /* 0.62 + 0.25 > 0.8: still full */
    CHECK(ga_release(&t[3]) == 1);
    CHECK(ga_reprice(&t[1], COST / 2, COST / 2) == 1);
    CHECK(ga_reserve(&r, &t[3]) == 0); /* freed share admits it: 0.50 + 0.25 <= 0.8 */
    ga_release(&t[0]); /* release subtracts the repriced share */
    ga_release(&t[1]);
    ga_release(&t[2]);
    ga_debug_load(0, &load, &render, NULL);
    CHECK(fabs(load - COST / 1000) < 1e-9);
    /* Not held (CPU / refused / released): nothing to reprice. */
    GaTicket cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.target = GA_TARGET_CPU;
    CHECK(ga_reprice(&cpu, 10, 10) == 0);
    CHECK(ga_reprice(&t[0], 10, 10) == 0);
    CHECK(ga_reprice(&t[3], 0, 0) == 0); /* invalid cost */
    /* Render term only where it was charged (not Qt's adapter): stays 0. */
    ga_reset();
    adapter(0, 1000, 1000, 1000, 0);
    adapter(1, 1000, 1000, 1000, 0);
    r.qt_adapter = 1;
    GaTicket other;
    r.codec_mask = 0x1;
    CHECK(ga_reserve(&r, &other) == 0);
    CHECK(other.render_cost == 0);
    CHECK(ga_reprice(&other, COST / 2, COST / 2) == 1);
    CHECK(other.render_cost == 0);
    ga_debug_load(0, &load, &render, NULL);
    CHECK(fabs(load - COST / 2000) < 1e-9 && render == 0);
}

/* Arrival-rate estimator: one sample per ~1 s window of a live stream. */
static void rate_step_settles(void) {
    GaRateWindow w;
    memset(&w, 0, sizeof(w));
    double fps = -1;
    /* Warm-up: the first windows are skipped (burst after connect). */
    CHECK(ga_rate_step(&w, 40, 30, &fps) == 0);
    CHECK(ga_rate_step(&w, 15, 30, &fps) == 0);
    /* Stable 15 fps: settles once GA_RATE_STABLE windows agree within 15 %. */
    int settled = 0;
    for (int i = 0; i < 10 && !settled; ++i) settled = ga_rate_step(&w, 15.0 + (i % 2), 30, &fps);
    CHECK(settled == 1 && fabs(fps - 15.5) < 1.0);
    /* After settling: no further verdict for the same rate. */
    CHECK(ga_rate_step(&w, 15, 15.5, &fps) == 0);

    /* Unstable arrivals never settle. */
    memset(&w, 0, sizeof(w));
    settled = 0;
    const double noisy[] = {30, 30, 5, 40, 8, 35, 6, 33, 7, 31, 9, 38};
    for (int i = 0; i < 12; ++i) settled |= ga_rate_step(&w, noisy[i], 30, &fps);
    CHECK(settled == 0);

    /* Measured rate equal to the costed one (within 10 %): no reprice. */
    memset(&w, 0, sizeof(w));
    settled = 0;
    for (int i = 0; i < 10; ++i) settled |= ga_rate_step(&w, 29, 30, &fps);
    CHECK(settled == 0);

    /* Out of range samples (stall, junk) restart the run. */
    memset(&w, 0, sizeof(w));
    settled = 0;
    const double junk[] = {15, 15, 15, 0, 15, 15, 500, 15, 15};
    for (int i = 0; i < 9; ++i) settled |= ga_rate_step(&w, junk[i], 30, &fps);
    CHECK(settled == 0);
}

int main(void) {
    reprice_updates_load();
    rate_step_settles();
    summary_counts_targets();
    summary_format_line();
    cost_defaults();
    qt_first_then_headroom();
    headroom_picks_least_loaded();
    render_term_binds_qt();
    render_off_when_zero();
    bit_depth_10_qt_only();
    hardware_only_refused();
    saturated_and_excluded_skip();
    release_clears_saturated();
    excluded_survives_release();
    vram_rule();
    integrated_ram_rule();
    integrated_ram_only();
    integrated_burst_ram();
    concurrent_reserve_respects_threshold();
    settle_drops_inflight();
    settle_keep_partial();
    render_term_only_on_qt();
    release_clears_reason();
    saturation_step_rule();
    saturation_uses_arrival_rate();
    set_saturated_returns_previous();
    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("ok\n");
    return 0;
}
