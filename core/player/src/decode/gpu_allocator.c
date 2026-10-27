#include "gpu_allocator.h"
#include "player_sync.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define GA_DEFAULT_W 3840
#define GA_DEFAULT_H 2160
#define GA_DEFAULT_FPS 30.0
#define GA_MAX_FPS 240.0
#define GA_VRAM_MARGIN ((uint64_t)256 << 20)
#define GA_FIRST_EXTRA ((uint64_t)48 << 20)

typedef struct State {
    GaAdapter cfg[GA_MAX_ADAPTERS];
    double load[GA_MAX_ADAPTERS], render_load[GA_MAX_ADAPTERS];
    int sessions[GA_MAX_ADAPTERS];
    uint64_t inflight[GA_MAX_ADAPTERS]; /* reserved VRAM of live tickets */
    int cpu, refused; /* live CPU-decoded streams; refused since start */
} State;

static PlayerLock lock = PLAYER_LOCK_INIT;
static State st;

double ga_stream_cost(int w, int h, double fps) {
    if (w <= 0 || h <= 0) { w = GA_DEFAULT_W; h = GA_DEFAULT_H; }
    if (!(fps > 0) || fps > GA_MAX_FPS) fps = GA_DEFAULT_FPS;
    return (double)w * h * fps / 1e6;
}

int ga_codec_class(int av_codec_id) {
    if (av_codec_id == GA_AV_CODEC_ID_H264) return GA_CODEC_H264;
    if (av_codec_id == GA_AV_CODEC_ID_HEVC) return GA_CODEC_HEVC;
    return GA_CODEC_OTHER;
}

static int valid(int i) { return i >= 0 && i < GA_MAX_ADAPTERS; }

void ga_set_adapter(int index, const GaAdapter *a) {
    if (!valid(index) || !a) return;
    player_lock(&lock);
    st.cfg[index] = *a;
    player_unlock(&lock);
}

int ga_set_saturated(int index, int on) {
    if (!valid(index)) return 0;
    player_lock(&lock);
    int was = st.cfg[index].saturated;
    st.cfg[index].saturated = on ? 1 : 0;
    player_unlock(&lock);
    return was;
}

void ga_set_excluded(int index, int on) {
    if (!valid(index)) return;
    player_lock(&lock);
    st.cfg[index].excluded = on ? 1 : 0;
    player_unlock(&lock);
}

/* Lock held. 0 ok, 1 vram, 2 ram. Memory rule in gpu_allocator.h: an
 * integrated adapter with a RAM reading is judged by system RAM only (RAM
 * margin), never by its shared budget as well. */
static int memory_check(const GaRequest *rq, int i) {
    const uint64_t first = st.sessions[i] == 0 ? GA_FIRST_EXTRA : 0;
    const GaMemory *m = &rq->mem[i];
    if (st.cfg[i].integrated && rq->avail_ram != UINT64_MAX) {
        uint64_t infl = 0; /* integrated adapters share the system RAM */
        for (int j = 0; j < GA_MAX_ADAPTERS; ++j)
            if (st.cfg[j].integrated) infl += st.inflight[j];
        return rq->avail_ram < infl + rq->vram_estimate + GA_RAM_MARGIN + first ? 2 : 0;
    }
    if (!m->known) return 1;
    if (m->budget < m->usage + st.inflight[i] + rq->vram_estimate + GA_VRAM_MARGIN + first)
        return 1;
    return 0;
}

typedef struct Counts { int sat, excl, mem, ram, cap; } Counts;

/* Lock held. Returns headroom (>= 0) when adapter i can take the stream,
 * or -1 (and bumps the matching reason counter). */
static double candidate(const GaRequest *rq, int i, Counts *c) {
    const GaAdapter *a = &st.cfg[i];
    if (!a->present || !(rq->codec_mask & (1u << i))) return -1;
    if (a->excluded) { c->excl++; return -1; }
    if (a->saturated) { c->sat++; return -1; }
    int mem = memory_check(rq, i);
    if (mem == 1) { c->mem++; return -1; }
    if (mem == 2) { c->ram++; return -1; }
    double cap = a->decode_cap[rq->codec];
    if (!(cap > 0)) return -1;
    double after = st.load[i] + rq->cost / cap;
    if (after > GA_THRESHOLD) { c->cap++; return -1; }
    /* Render term: Qt's adapter only (spec 5.4); other adapters' frames reach
     * Qt already at cell size. */
    if (i == rq->qt_adapter && a->render_cap > 0 &&
        st.render_load[i] + rq->render_cost / a->render_cap > GA_THRESHOLD) {
        c->cap++;
        return -1;
    }
    return GA_THRESHOLD - after;
}

int ga_reserve(const GaRequest *rq, GaTicket *t) {
    GaRequest r = *rq;
    if (r.codec < 0 || r.codec >= GA_CODEC_COUNT) r.codec = GA_CODEC_OTHER;
    if (!(r.cost > 0)) r.cost = ga_stream_cost(0, 0, 0);

    memset(t, 0, sizeof(*t));
    t->target = GA_TARGET_REFUSED;
    t->codec = r.codec;
    t->cost = r.cost;
    t->render_cost = r.render_cost;
    t->vram = r.vram_estimate;

    player_lock(&lock);
    Counts c = {0};
    int best = -1;
    const char *why = "headroom";
    int qt_ok = valid(r.qt_adapter) && candidate(&r, r.qt_adapter, &c) >= 0;
    if (qt_ok) {
        best = r.qt_adapter;
        why = "qt";
    } else if (r.bit_depth <= 8) { /* deeper surfaces work on the Qt adapter only */
        double best_head = 0;
        for (int i = 0; i < GA_MAX_ADAPTERS; ++i) {
            if (i == r.qt_adapter) continue;
            double head = candidate(&r, i, &c);
            if (head >= 0 && (best < 0 || head > best_head)) { /* tie: lower index */
                best = i;
                best_head = head;
            }
        }
    }

    if (best >= 0) {
        st.load[best] += r.cost / st.cfg[best].decode_cap[r.codec];
        if (best == r.qt_adapter && st.cfg[best].render_cap > 0)
            st.render_load[best] += r.render_cost / st.cfg[best].render_cap;
        else
            t->render_cost = 0; /* not charged: release must not subtract it */
        st.sessions[best]++;
        st.inflight[best] += r.vram_estimate;
        t->target = best;
        snprintf(t->reason, sizeof(t->reason), "%s", why);
    } else {
        char why_not[96];
        snprintf(why_not, sizeof(why_not), "no capacity%s%s%s%s%s%s",
                 r.bit_depth > 8 ? " (bit depth)" : "", c.cap ? " (load)" : "",
                 c.sat ? " (saturated)" : "", c.excl ? " (excluded)" : "",
                 c.mem ? " (vram)" : "", c.ram ? " (ram)" : "");
        if (r.hardware_only) {
            st.refused++;
            snprintf(t->reason, sizeof(t->reason), "%s", why_not);
        } else {
            t->target = GA_TARGET_CPU;
            st.cpu++;
            snprintf(t->reason, sizeof(t->reason), "fallback cpu (%s)", why_not);
        }
    }
    player_unlock(&lock);
    return t->target;
}

/* Lock held. Gives the ticket's share back; 1 when it held one. */
static int release_locked(GaTicket *t) {
    int i = t->target, held = 0;
    if (valid(i)) {
        const GaAdapter *a = &st.cfg[i];
        if (a->decode_cap[t->codec] > 0) st.load[i] -= t->cost / a->decode_cap[t->codec];
        if (a->render_cap > 0) st.render_load[i] -= t->render_cost / a->render_cap;
        st.inflight[i] = st.inflight[i] >= t->vram ? st.inflight[i] - t->vram : 0;
        t->vram = 0;
        if (st.sessions[i] > 0) st.sessions[i]--;
        if (st.sessions[i] == 0) { st.load[i] = 0; st.render_load[i] = 0; } /* fp drift */
        st.cfg[i].saturated = 0;
        held = 1;
    } else if (i == GA_TARGET_CPU) {
        if (st.cpu > 0) st.cpu--;
        held = 1;
    }
    t->target = GA_TARGET_REFUSED;
    t->reason[0] = '\0';
    return held;
}

int ga_release(GaTicket *t) {
    player_lock(&lock);
    const int held = release_locked(t);
    player_unlock(&lock);
    return held;
}

void ga_release_to_cpu(GaTicket *t) {
    player_lock(&lock);
    if (t->target != GA_TARGET_CPU) {
        const int had_gpu = valid(t->target);
        release_locked(t);
        t->target = GA_TARGET_CPU;
        st.cpu++;
        if (had_gpu)
            snprintf(t->reason, sizeof(t->reason), "software after gpu");
    }
    player_unlock(&lock);
}

int ga_reprice(GaTicket *t, double cost, double render_cost) {
    if (!(cost > 0)) return 0;
    player_lock(&lock);
    int i = t->target, ok = 0;
    if (valid(i)) {
        const GaAdapter *a = &st.cfg[i];
        if (a->decode_cap[t->codec] > 0)
            st.load[i] += (cost - t->cost) / a->decode_cap[t->codec];
        t->cost = cost;
        if (t->render_cost > 0 && a->render_cap > 0 && render_cost > 0) { /* charged at reserve */
            st.render_load[i] += (render_cost - t->render_cost) / a->render_cap;
            t->render_cost = render_cost;
        }
        if (st.load[i] < 0) st.load[i] = 0;
        if (st.render_load[i] < 0) st.render_load[i] = 0;
        ok = 1;
    }
    player_unlock(&lock);
    return ok;
}

int ga_rate_step(GaRateWindow *w, double arrival_fps, double costed_fps, double *fps) {
    if (!w || w->done) return 0;
    if (++w->seen <= GA_RATE_WARMUP) return 0;
    if (!(arrival_fps > 0) || arrival_fps > GA_MAX_FPS) { w->run = 0; w->sum = 0; return 0; }
    if (w->run > 0) {
        const double mean = w->sum / w->run;
        if (fabs(arrival_fps - mean) > GA_RATE_SPREAD * mean) { w->run = 0; w->sum = 0; }
    }
    if (w->run == GA_RATE_STABLE) { /* slide: drop the oldest sample */
        w->sum -= w->ring[0];
        memmove(w->ring, w->ring + 1, sizeof(w->ring[0]) * (GA_RATE_STABLE - 1));
        --w->run;
    }
    w->ring[w->run++] = arrival_fps;
    w->sum += arrival_fps;
    if (w->run < GA_RATE_STABLE) return 0;
    const double mean = w->sum / w->run;
    for (int i = 0; i < w->run; ++i)
        if (fabs(w->ring[i] - mean) > GA_RATE_SPREAD * mean) return 0;
    w->done = 1;
    if (costed_fps > 0 && fabs(mean - costed_fps) <= GA_RATE_MIN_CHANGE * costed_fps) return 0;
    if (fps) *fps = mean;
    return 1;
}

void ga_summary(GaSummary *out) {
    memset(out, 0, sizeof(*out));
    player_lock(&lock);
    for (int i = 0; i < GA_MAX_ADAPTERS; ++i) {
        out->present[i] = st.cfg[i].present;
        out->sessions[i] = st.sessions[i];
        out->load[i] = st.load[i];
        out->render_load[i] = st.render_load[i];
    }
    out->cpu = st.cpu;
    out->refused = st.refused;
    player_unlock(&lock);
}

int ga_format_summary(const GaSummary *s, int qt_adapter, const char *const names[GA_MAX_ADAPTERS],
                      char *buf, int size) {
    if (!buf || size <= 0) return 0;
    char gpus[1024] = "";
    int n = 0, total = s->cpu;
    for (int i = 0; i < GA_MAX_ADAPTERS && n < (int)sizeof(gpus); ++i) {
        if (!s->present[i]) continue;
        total += s->sessions[i];
        const char *name = names && names[i] && names[i][0] ? names[i] : NULL;
        char label[160];
        if (name) snprintf(label, sizeof(label), "gpu%d \"%s\"", i, name);
        else snprintf(label, sizeof(label), "gpu%d", i);
        n += snprintf(gpus + n, sizeof(gpus) - n, "%s%s streams=%d load=%.2f | ", label,
                      i == qt_adapter ? " qt-render" : "", s->sessions[i], s->load[i]);
    }
    return snprintf(buf, size, "%scpu streams=%d | refused=%d total=%d", gpus, s->cpu, s->refused,
                    total);
}

/* t->vram is the ticket's share still in flight: the estimate at reserve,
 * lowered by settle, dropped by release. */
void ga_settle(GaTicket *t, uint64_t keep) {
    player_lock(&lock);
    int i = t->target;
    if (valid(i) && keep < t->vram) {
        uint64_t drop = t->vram - keep;
        st.inflight[i] = st.inflight[i] >= drop ? st.inflight[i] - drop : 0;
        t->vram = keep;
    }
    player_unlock(&lock);
}

int ga_saturation_step(GaSatWindow *w, const GaSatSample *s, int64_t now_ms) {
    if (!w || !s) return 0;
    /* The window this sample covers starts at the previous sample (about 1 s
     * before now on the first one). */
    const int64_t window_start = w->last_ms ? w->last_ms : now_ms - 1000;
    w->last_ms = now_ms;
    double reference = s->source_fps > 0 && s->source_fps <= GA_MAX_FPS ? s->source_fps : 0;
    if (s->arrival_fps >= 0 && (reference <= 0 || s->arrival_fps < reference))
        reference = s->arrival_fps;
    if (s->starved || !(reference > 0) || s->decoded_fps >= GA_SAT_RATIO * reference) {
        w->low = 0;
        return 0;
    }
    if (!w->low) {
        w->low = 1;
        w->low_since = window_start;
    }
    if (now_ms - w->low_since < GA_SAT_HOLD_MS) return 0;
    w->low = 0;
    return 1;
}

void ga_reset(void) {
    player_lock(&lock);
    memset(&st, 0, sizeof(st));
    player_unlock(&lock);
}

void ga_debug_load(int index, double *decode, double *render, int *sessions) {
    player_lock(&lock);
    int ok = valid(index);
    if (decode) *decode = ok ? st.load[index] : 0;
    if (render) *render = ok ? st.render_load[index] : 0;
    if (sessions) *sessions = ok ? st.sessions[index] : 0;
    player_unlock(&lock);
}

uint64_t ga_debug_inflight(int index) {
    player_lock(&lock);
    uint64_t v = valid(index) ? st.inflight[index] : 0;
    player_unlock(&lock);
    return v;
}
