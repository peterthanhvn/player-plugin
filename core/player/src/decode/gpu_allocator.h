/*
 * Open-time GPU allocator (pure C, thread-safe, one global state).
 *
 * Decides once, when a stream opens, whether it decodes on a GPU adapter or
 * the CPU. Cost is in MPix/s; each adapter has a decode capacity per codec
 * class and an optional render capacity.
 */
#ifndef GPU_ALLOCATOR_H
#define GPU_ALLOCATOR_H

#include <stdint.h>

#define GA_MAX_ADAPTERS 8
#define GA_THRESHOLD 0.8
/* Memory rule (one check per candidate adapter, at reserve):
 * - discrete, or integrated with system RAM unknown (avail_ram UINT64_MAX):
 *   budget >= usage + in-flight(adapter) + estimate + 256 MiB VRAM margin
 *   (+48 MiB for the adapter's first session); unknown memory fails "vram".
 * - integrated with a RAM reading: system RAM only. Its DXGI shared budget
 *   (~half of RAM, blind to other processes) is not checked as well, and the
 *   VRAM margin is not added:
 *   avail_ram >= in-flight(every integrated adapter) + estimate
 *                + GA_RAM_MARGIN (+48 MiB first session).
 * In flight = estimates of tickets not yet settled. A Qt session settles the
 * pool it commits at get_format and the rest at its first frame; a shared
 * session settles at its first frame (ga_settle). So a burst on an integrated
 * GPU is bounded by capacity when sessions settle as they go, and never takes
 * more than avail_ram - margin in flight when none has settled. */
#define GA_RAM_MARGIN ((uint64_t)256 << 20)

enum { GA_CODEC_H264 = 0, GA_CODEC_HEVC = 1, GA_CODEC_OTHER = 2, GA_CODEC_COUNT = 3 };
enum { GA_TARGET_REFUSED = -2, GA_TARGET_CPU = -1 }; /* >= 0: adapter index */

typedef struct GaAdapter {
    double decode_cap[GA_CODEC_COUNT];
    double render_cap; /* 0 = off */
    int integrated, present, saturated, excluded;
} GaAdapter;

typedef struct GaMemory {
    int known; /* usage / budget valid; otherwise the adapter fails "vram" */
    uint64_t usage, budget;
} GaMemory; /* per adapter */

typedef struct GaRequest {
    int codec;
    double cost, render_cost;
    int bit_depth;
    int hardware_only;
    int qt_adapter;      /* adapter index of the Qt render device, <0 = none */
    uint32_t codec_mask; /* bit i = adapter i decodes it */
    uint64_t vram_estimate;
    GaMemory mem[GA_MAX_ADAPTERS];
    uint64_t avail_ram; /* UINT64_MAX = unknown */
} GaRequest;

typedef struct GaTicket {
    int target;
    int codec;
    double cost, render_cost;
    uint64_t vram; /* VRAM still in flight (estimate until settled / released) */
    char reason[160];
} GaTicket;

/* Applies the fps (<=0 or >240 -> 30) and size (unknown -> 3840x2160) defaults. */
double ga_stream_cost(int w, int h, double fps);
/* Equal to AV_CODEC_ID_H264 / AV_CODEC_ID_HEVC in libavcodec (keeps this
 * header FFmpeg-free); hw_decoder.c checks it at compile time. */
#define GA_AV_CODEC_ID_H264 27
#define GA_AV_CODEC_ID_HEVC 173
/* av_codec_id: an AVCodecID value. */
int ga_codec_class(int av_codec_id);
/* Replaces capacities and flags of an adapter; keeps its load. */
void ga_set_adapter(int index, const GaAdapter *a);
/* Returns the previous flag (0 for an invalid index). */
int ga_set_saturated(int index, int on);
void ga_set_excluded(int index, int on);
/* Returns t->target. */
int ga_reserve(const GaRequest *rq, GaTicket *t);
/* The decoder's surfaces exist: they are now in the live memory reading
 * (GaRequest.mem / avail_ram), so the ticket's in-flight VRAM share drops to
 * `keep` (never grows). Idempotent; no effect after release. */
void ga_settle(GaTicket *t, uint64_t keep);
/* Idempotent. Drops what is left in flight, clears the reason and the
 * saturated flag of the ticket's adapter. A CPU ticket leaves the CPU count.
 * Returns 1 when the ticket held a GPU session or a CPU stream, else 0. */
int ga_release(GaTicket *t);
/* The stream now decodes on the CPU (runtime format rejected, device lost,
 * setup failed, software only): a GPU share is released and the stream joins
 * the CPU count once (no-op when the ticket is already a CPU ticket). */
void ga_release_to_cpu(GaTicket *t);
/* A held GPU ticket's cost follows a measured rate: its decode share (and
 * its Qt render share, only where one was charged) is replaced in place, so
 * streams opened later see the freed (or taken) room. The stream is never
 * moved. 1 when updated, 0 when the ticket holds no GPU session or cost <= 0. */
int ga_reprice(GaTicket *t, double cost, double render_cost);
void ga_reset(void);

/* Measured arrival rate of a live stream whose rate is costed at open from a
 * declared or default value (ahihi:// declares none: 30). One sample per ~1 s
 * window. The first GA_RATE_WARMUP windows are skipped (connect burst); then
 * GA_RATE_STABLE consecutive samples in (0, 240] within GA_RATE_SPREAD of
 * their mean settle the rate. Returns 1 once, with *fps the mean, when it
 * differs from costed_fps by more than GA_RATE_MIN_CHANGE; else 0. Zero-init;
 * memset to 0 to measure again (reopen, seek). */
#define GA_RATE_WARMUP 2
#define GA_RATE_STABLE 3
#define GA_RATE_SPREAD 0.15
#define GA_RATE_MIN_CHANGE 0.10
typedef struct GaRateWindow {
    int seen;          /* samples so far (warm-up included) */
    int run;           /* consecutive stable samples */
    double sum;        /* of the current run */
    double ring[GA_RATE_STABLE];
    int done;          /* a verdict was given (settled, or same as costed) */
} GaRateWindow;
int ga_rate_step(GaRateWindow *w, double arrival_fps, double costed_fps, double *fps);

/* Live placement: streams per adapter, streams decoded on the CPU, and the
 * total refused since start (HARDWARE_ONLY with no capacity). */
typedef struct GaSummary {
    int present[GA_MAX_ADAPTERS];
    int sessions[GA_MAX_ADAPTERS];
    double load[GA_MAX_ADAPTERS], render_load[GA_MAX_ADAPTERS];
    int cpu, refused;
} GaSummary;
void ga_summary(GaSummary *out);
/* One log line, one group per present adapter then the CPU:
 *   gpu0 "Intel(R) Graphics" qt-render streams=18 load=0.67 |
 *   gpu1 "NVIDIA GeForce GTX 1650" streams=10 load=0.73 | cpu streams=2 |
 *   refused=0 total=30
 * gpuN = the plugin's adapter index (the one in "[gpu-alloc] adapter=N" and
 * "[gpu-alloc] open ... -> adapter=N"); qt-render marks qt_adapter (< 0 =
 * none); names[i] NULL/empty (or names NULL) prints the index only;
 * load = decode load / capacity (admission threshold GA_THRESHOLD).
 * Returns snprintf's length. */
int ga_format_summary(const GaSummary *s, int qt_adapter, const char *const names[GA_MAX_ADAPTERS],
                      char *buf, int size);

/* Saturated guard (spec 5.5), one sample per ~1 s window of a GPU stream.
 * Zero-initialise; memset to 0 to restart (pause, seek, backend change). */
#define GA_SAT_RATIO 0.95
#define GA_SAT_HOLD_MS 5000
typedef struct GaSatWindow {
    int64_t last_ms;   /* time of the previous sample (0 = none) */
    int64_t low_since; /* start of the current run below the ratio */
    int low;           /* a run below the ratio is in progress */
} GaSatWindow;
typedef struct GaSatSample {
    double decoded_fps; /* frames out of the decoder over the window */
    double source_fps;  /* declared rate x speed; <= 0 or > 240 = undeclared */
    double arrival_fps; /* packets that entered the queue per second; < 0 =
                         * not measured (files: the reader is throttled) */
    int starved;        /* the decoder was not the bottleneck this window: the
                         * packet queue ran empty, the decoder waited for a
                         * packet, or it waited on the output */
} GaSatSample;
/* Reference rate: the declared rate, capped by the arrival rate when that is
 * measured; the arrival rate alone when nothing is declared; none (no
 * verdict, the run restarts) when neither is known. Returns 1 when
 * decoded_fps stayed below GA_SAT_RATIO x reference in every window (none
 * starved) for GA_SAT_HOLD_MS (the run then restarts), else 0. */
int ga_saturation_step(GaSatWindow *w, const GaSatSample *s, int64_t now_ms);
void ga_debug_load(int index, double *decode, double *render, int *sessions);
/* In-flight (reserved, not yet settled) VRAM of an adapter, in bytes. */
uint64_t ga_debug_inflight(int index);

#endif
