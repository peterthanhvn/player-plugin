/* Capacity sources for the open-time GPU allocator: built-in table,
 * calibration file, uncalibrated default. The JSON reader is deliberately
 * minimal: it validates the whole document and keeps only what the schema needs. */
#include "gpu_capacity.h"
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define DEFAULT_CAP 1750.0
#define MAX_ENTRIES 64
#define MAX_CAP 1e7 /* MPix/s; anything above is a typo, not a GPU */
#define MAX_PATH_W 1100 /* wide chars of a path (UTF-8 paths are at most 1100 bytes here) */
#define MIN_CAP GC_MIN_CAP /* MPix/s; anything below is a typo (or a failed measurement) */

typedef struct { unsigned vendor, dev_lo, dev_hi; double hevc, h264, other, render; } TableRow;
/* Measured rows: gpu_calibrate on the machine. Estimated rows: not measured
 * (no hardware); scaled from the measured GTX 1650 (Turing, 1 NVDEC, 3400 /
 * 1750) by the NVDEC Application Note's per-engine 1080p rates (Turing HEVC
 * 1316 / H.264 771 fps, Ampere 1415 / 748, Ada 1641 / 903), which scale with
 * the video clock, then rounded down. Every card below has 1 NVDEC (Video
 * Encode and Decode GPU Support Matrix). A calibration file overrides them. */
static const TableRow table[] = {
    {0x8086, 0x7D67, 0x7D67, 6700, 4500, 4500, 8300}, /* Intel Xe (Arrow Lake), measured */
    {0x10DE, 0x1F82, 0x1F82, 3400, 1750, 1750, 0},    /* NVIDIA GTX 1650, measured */
    /* Quadro P400 (GP107, Pascal, subsys 11BE1028): gpu_calibrate on a VMS
     * machine (2026-10-29, driver 32.0.15.5639): hevc 1246, h264 996 MPix/s
     * (peak at N=2; about 5 HEVC / 4 H.264 4K30 streams). A second run gave
     * h264 1076; the lower value is kept. */
    {0x10DE, 0x1CB3, 0x1CB3, 1200, 950, 950, 0},      /* Quadro P400, measured */
    /* RTX 4060 (AD107, subsys 51621028): gpu_calibrate on a VMS machine
     * (2026-10-29, driver 32.0.15.9649): hevc 4657, h264 2064 MPix/s. The
     * estimate (4200 / 2050) had H.264 right and HEVC ~10 % low. */
    {0x10DE, 0x2882, 0x2882, 4650, 2050, 2050, 0},    /* RTX 4060 (AD107), measured */
    /* RTX 3050 desktop, GA106 (2507; 2508 OEM) and GA107 (2582 8 GB, 2583 4 GB,
     * 2584 6 GB): Ampere ratio with clocks near the 1665 MHz reference. */
    {0x10DE, 0x2507, 0x2508, 3600, 1700, 1700, 0},    /* RTX 3050 (GA106), estimated */
    {0x10DE, 0x2582, 0x2584, 3600, 1700, 1700, 0},    /* RTX 3050 (GA107), estimated */
    /* GA107GL workstation cards: low-power (50 W) boards, clocks below the
     * app note's 1665 MHz Ampere reference, so taken under the Ampere ratio. */
    {0x10DE, 0x25B0, 0x25B0, 3200, 1500, 1500, 0},    /* RTX A1000, estimated */
    {0x10DE, 0x25B2, 0x25B2, 3400, 1700, 1700, 0},    /* RTX A400, estimated */
    /* T1000 4 GB (1FB0, subsys 12DB10DE): gpu_calibrate on a VMS machine
     * (2026-10-26, driver 32.0.15.9716): hevc 3215, h264 1599 MPix/s.
     * T1000 8 GB (1FF0, subsys 16121028): gpu_calibrate on another VMS
     * machine (2026-10-29, driver 32.0.15.5639): hevc 2720, h264 1415 MPix/s,
     * ~15 % below the 4 GB board on the same TU117 (older driver, different
     * board). Each row keeps its own measurement. */
    {0x10DE, 0x1FB0, 0x1FB0, 3200, 1600, 1600, 0},    /* T1000 4 GB, measured */
    {0x10DE, 0x1FF0, 0x1FF0, 2700, 1400, 1400, 0},    /* T1000 8 GB, measured */
    /* Intel UHD 770 (Alder Lake-S 4680, subsys D0001458): gpu_calibrate on the
     * same machine (driver 32.0.101.7092): hevc 7330, h264 3351, render 20769
     * MPix/s (Nv12Shader alone, offscreen). Render taken at ~half the shader
     * peak, as the Arrow Lake row (16703 measured, 8300 in the table), since
     * Qt's UI and other tiles share the 3D engine in VMS. 4690 (ADL-S) is
     * the same GT1 media block: same row.
     * UHD 770 (Raptor Lake-S A780, subsys 0C6D1028): gpu_calibrate on a VMS
     * machine with an RTX 4060 (2026-10-29, driver 32.0.101.6881): hevc 6680,
     * h264 3286, render 20976 MPix/s. Render matches the 4680 peak, so the
     * same 10000 applies. */
    {0x8086, 0x4680, 0x4680, 7300, 3350, 3350, 10000}, /* UHD 770 (ADL-S), measured */
    {0x8086, 0x4690, 0x4690, 7300, 3350, 3350, 10000}, /* UHD 770 (ADL-S), as 4680 */
    {0x8086, 0xA780, 0xA780, 6650, 3250, 3250, 10000}, /* UHD 770 (RPL-S), measured */
    /* Intel UHD 730 (Raptor Lake-S A782, subsys 86941043, i5-13400): gpu_calibrate
     * (2026-11-10, driver 32.0.101.7088): hevc 3351, h264 1645 MPix/s, one decode
     * engine (N=2 adds nothing), about half the two-engine UHD 770. Render
     * measured 23779, above the UHD 770 peak on a smaller GPU: not trusted yet,
     * so the UHD 770's 10000 is used. No video-object limit up to 96 on this
     * driver (the Arrow Lake device above is removed at 30). */
    {0x8086, 0xA782, 0xA782, 3350, 1600, 1600, 10000}, /* UHD 730 (RPL-S), measured */
};

typedef GcFileEntry FileEntry; /* name/driver/date kept for gpu_calibrate's merge */
static FileEntry entries[MAX_ENTRIES];
static int entry_count;

/* ---- UTF-8 paths (wide-char APIs on Windows: install and user paths outside
 * the ANSI code page) ------------------------------------------------------ */
#ifdef _WIN32
static int widen(const char *s, wchar_t *w, int cap) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, cap) > 0;
}
#endif
static FILE *utf8_fopen(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t wpath[MAX_PATH_W], wmode[8];
    if (!widen(path, wpath, MAX_PATH_W) || !widen(mode, wmode, 8)) return NULL;
    return _wfopen(wpath, wmode);
#else
    return fopen(path, mode);
#endif
}
/* Moves tmp over path (replacing it); 0 ok. */
static int utf8_replace(const char *tmp, const char *path) {
#ifdef _WIN32
    wchar_t wtmp[MAX_PATH_W], wpath[MAX_PATH_W];
    return widen(tmp, wtmp, MAX_PATH_W) && widen(path, wpath, MAX_PATH_W) &&
                   MoveFileExW(wtmp, wpath, MOVEFILE_REPLACE_EXISTING)
               ? 0
               : -1;
#else
    return rename(tmp, path) == 0 ? 0 : -1;
#endif
}
static void utf8_remove(const char *path) {
#ifdef _WIN32
    wchar_t wpath[MAX_PATH_W];
    if (widen(path, wpath, MAX_PATH_W)) _wremove(wpath);
#else
    remove(path);
#endif
}

/* ---- minimal JSON reader ------------------------------------------------ */
typedef struct { const char *p, *end; } Cur;

static void ws(Cur *c) { while (c->p < c->end && isspace((unsigned char)*c->p)) ++c->p; }
static int eat(Cur *c, char ch) {
    ws(c);
    if (c->p < c->end && *c->p == ch) { ++c->p; return 1; }
    return 0;
}

/* Parses a string into buf (truncated to cap-1). */
static int parse_string(Cur *c, char *buf, size_t cap) {
    size_t n = 0;
    ws(c);
    if (c->p >= c->end || *c->p != '"') return -1;
    for (++c->p; c->p < c->end && *c->p != '"'; ++c->p) {
        char ch = *c->p;
        if (ch == '\\') {
            if (++c->p >= c->end) return -1;
            ch = *c->p;
            if (ch == 'u') {
                if (c->end - c->p < 5) return -1;
                c->p += 4;
                ch = '?';
            }
        }
        if (n + 1 < cap) buf[n++] = ch;
    }
    if (c->p >= c->end) return -1;
    ++c->p;
    buf[n] = 0;
    return 0;
}

static int skip_value(Cur *c, int depth);

static int skip_container(Cur *c, char close, int is_obj, int depth) {
    char tmp[64];
    if (depth > 16) return -1;
    if (eat(c, close)) return 0;
    for (;;) {
        if (is_obj && (parse_string(c, tmp, sizeof tmp) < 0 || !eat(c, ':'))) return -1;
        if (skip_value(c, depth + 1) < 0) return -1;
        if (eat(c, ',')) continue;
        return eat(c, close) ? 0 : -1;
    }
}

static int skip_value(Cur *c, int depth) {
    char tmp[256];
    ws(c);
    if (c->p >= c->end) return -1;
    if (*c->p == '"') return parse_string(c, tmp, sizeof tmp);
    if (*c->p == '{') { ++c->p; return skip_container(c, '}', 1, depth); }
    if (*c->p == '[') { ++c->p; return skip_container(c, ']', 0, depth); }
    {
        const char *s = c->p; /* number / true / false / null */
        while (c->p < c->end && (isalnum((unsigned char)*c->p) || (*c->p && strchr("+-.", *c->p)))) ++c->p;
        return c->p == s ? -1 : 0;
    }
}

/* A scalar as number: JSON number or a string ("0x8086", "6700"). */
static int parse_number(Cur *c, double *v) {
    char buf[64], *e;
    ws(c);
    if (c->p < c->end && *c->p == '"') {
        if (parse_string(c, buf, sizeof buf) < 0) return -1;
    } else {
        size_t n = 0;
        while (c->p < c->end && n + 1 < sizeof buf &&
               (isalnum((unsigned char)*c->p) || (*c->p && strchr("+-.", *c->p))))
            buf[n++] = *c->p++;
        buf[n] = 0;
    }
    if (!*buf) return -1;
    if (buf[0] == '0' && (buf[1] == 'x' || buf[1] == 'X')) *v = (double)strtoull(buf, &e, 16);
    else *v = strtod(buf, &e);
    return (*e || !isfinite(*v)) ? -1 : 0;
}

static int parse_entry(Cur *c, FileEntry *e) {
    char key[32];
    double v;
    int have_vendor = 0, have_device = 0, have_hevc = 0, have_h264 = 0, have_other = 0;
    memset(e, 0, sizeof *e);
    if (!eat(c, '{') || eat(c, '}')) return -1;
    for (;;) {
        if (parse_string(c, key, sizeof key) < 0 || !eat(c, ':')) return -1;
        if (!strcmp(key, "vendor") || !strcmp(key, "device") || !strcmp(key, "subsys") ||
            !strcmp(key, "hevc") || !strcmp(key, "h264") || !strcmp(key, "other") ||
            !strcmp(key, "render")) {
            int is_id = !strcmp(key, "vendor") || !strcmp(key, "device") || !strcmp(key, "subsys");
            if (parse_number(c, &v) < 0) return -1;
            if (is_id ? (v < 0 || v > 4294967295.0 || v != floor(v))
                      : (v < 0 || v >= MAX_CAP || (v < MIN_CAP && (v != 0 || strcmp(key, "render")))))
                return -1;
            if (!strcmp(key, "vendor")) { e->vendor = (unsigned)v; have_vendor = 1; }
            else if (!strcmp(key, "device")) { e->device = (unsigned)v; have_device = 1; }
            else if (!strcmp(key, "subsys")) e->subsys = (unsigned)v;
            else if (!strcmp(key, "hevc")) { e->hevc = v; have_hevc = 1; }
            else if (!strcmp(key, "h264")) { e->h264 = v; have_h264 = 1; }
            else if (!strcmp(key, "other")) { e->other = v; have_other = 1; }
            else e->render = v;
        } else if (!strcmp(key, "name") || !strcmp(key, "driver") || !strcmp(key, "date")) {
            char *dst = key[0] == 'n' ? e->name : key[1] == 'r' ? e->driver : e->date;
            size_t cap = key[0] == 'n' ? sizeof e->name : key[1] == 'r' ? sizeof e->driver : sizeof e->date;
            if (parse_string(c, dst, cap) < 0) return -1;
        } else if (skip_value(c, 1) < 0) {
            return -1;
        }
        if (eat(c, ',')) continue;
        if (!eat(c, '}')) return -1;
        break;
    }
    if (!have_vendor || !have_device || !have_hevc || !have_h264) return -1;
    if (!have_other) e->other = e->h264;
    return 0;
}

static int parse_doc(Cur *c, FileEntry *out, int *count) {
    char key[32];
    int have_adapters = 0;
    *count = 0;
    if (!eat(c, '{')) return -1;
    if (!eat(c, '}')) {
        for (;;) {
            if (parse_string(c, key, sizeof key) < 0 || !eat(c, ':')) return -1;
            if (!strcmp(key, "adapters")) {
                if (!eat(c, '[')) return -1;
                have_adapters = 1;
                if (!eat(c, ']')) {
                    for (;;) {
                        if (*count >= MAX_ENTRIES || parse_entry(c, &out[*count]) < 0) return -1;
                        ++*count;
                        if (eat(c, ',')) continue;
                        if (!eat(c, ']')) return -1;
                        break;
                    }
                }
            } else if (skip_value(c, 1) < 0) {
                return -1;
            }
            if (eat(c, ',')) continue;
            if (!eat(c, '}')) return -1;
            break;
        }
    }
    ws(c);
    return (have_adapters && c->p == c->end) ? 0 : -1;
}

static int warn_count;
int gpu_capacity_warn_count(void) { return warn_count; }

/* Count (>= 0) of the whole valid document at path, or GC_READ_MISSING /
 * GC_READ_MALFORMED. out holds MAX_ENTRIES. */
static int read_doc(const char *path, FileEntry *out) {
    FILE *f = path ? utf8_fopen(path, "rb") : NULL;
    char *buf = NULL;
    long len = 0;
    int count = 0, rc = -1;
    if (!f) return GC_READ_MISSING;
    if (fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) >= 0 && len < (1 << 20) &&
        fseek(f, 0, SEEK_SET) == 0) {
        buf = (char *)malloc((size_t)len + 1);
        if (buf && fread(buf, 1, (size_t)len, f) == (size_t)len) {
            Cur c = {buf, buf + len};
            rc = parse_doc(&c, out, &count);
        }
    }
    fclose(f);
    free(buf);
    return rc < 0 ? GC_READ_MALFORMED : count;
}

int gpu_capacity_read_entries(const char *path, GcFileEntry *out, int max) {
    static FileEntry tmp[MAX_ENTRIES];
    int count = read_doc(path, tmp);
    if (count < 0) return count;
    if (!out || count > max) return GC_READ_MALFORMED;
    memcpy(out, tmp, sizeof(FileEntry) * (size_t)count);
    return count;
}

static int same_gpu(const GcFileEntry *a, const GcFileEntry *b) {
    return a->vendor == b->vendor && a->device == b->device && a->subsys == b->subsys;
}

int gpu_capacity_merge_entries(const GcFileEntry *old, int nold, const GcFileEntry *fresh,
                               int nfresh, GcFileEntry *out, int max, unsigned char *replaced) {
    int n = 0, i, j;
    if (nold < 0 || nfresh < 0 || (nold && !old) || (nfresh && !fresh) || !out) return -1;
    for (i = 0; i < nold; ++i) {
        int hit = 0;
        for (j = 0; j < nfresh && !hit; ++j) hit = same_gpu(&old[i], &fresh[j]);
        if (replaced) replaced[i] = (unsigned char)hit;
        if (hit) continue;
        if (n >= max) return -1;
        out[n++] = old[i];
    }
    for (j = 0; j < nfresh; ++j) {
        if (n >= max) return -1;
        out[n++] = fresh[j];
    }
    return n;
}

int gpu_capacity_load_file(const char *path) {
    static FileEntry tmp[MAX_ENTRIES];
    static char warned_path[1024];
    int count = read_doc(path, tmp);
    if (count < 0) {
        /* A missing file is the normal case: silent. A present but bad file warns once per path. */
        if (count == GC_READ_MALFORMED && strcmp(warned_path, path) != 0) {
            snprintf(warned_path, sizeof warned_path, "%s", path);
            ++warn_count;
        }
        return -1;
    }
    memcpy(entries, tmp, sizeof(FileEntry) * (size_t)count);
    entry_count = count;
    return 0;
}

/* ---- lookup -------------------------------------------------------------- */
static void fill(GaAdapter *o, double h264, double hevc, double other, double render) {
    o->decode_cap[GA_CODEC_H264] = h264;
    o->decode_cap[GA_CODEC_HEVC] = hevc;
    o->decode_cap[GA_CODEC_OTHER] = other;
    o->render_cap = render;
}

int gpu_capacity_table_lookup(unsigned vendor, unsigned device, double *hevc, double *h264,
                              double *other, double *render) {
    int i;
    for (i = 0; i < (int)(sizeof table / sizeof table[0]); ++i)
        if (table[i].vendor == vendor && device >= table[i].dev_lo && device <= table[i].dev_hi) {
            *hevc = table[i].hevc;
            *h264 = table[i].h264;
            *other = table[i].other;
            *render = table[i].render;
            return 1;
        }
    return 0;
}

GcSource gpu_capacity_lookup(unsigned vendor, unsigned device, unsigned subsys, GaAdapter *out) {
    int i, pass;
    for (pass = 0; pass < 2; ++pass) /* exact subsys first, then entries with subsys 0 */
        for (i = 0; i < entry_count; ++i) {
            const FileEntry *e = &entries[i];
            if (e->vendor != vendor || e->device != device) continue;
            if (pass == 0 ? (e->subsys == 0 || e->subsys != subsys) : e->subsys != 0) continue;
            fill(out, e->h264, e->hevc, e->other, e->render);
            return GC_SOURCE_CALIBRATION;
        }
    {
        double hevc, h264, other, render;
        if (gpu_capacity_table_lookup(vendor, device, &hevc, &h264, &other, &render)) {
            fill(out, h264, hevc, other, render);
            return GC_SOURCE_TABLE;
        }
    }
    fill(out, DEFAULT_CAP, DEFAULT_CAP, DEFAULT_CAP, 0);
    return GC_SOURCE_UNCALIBRATED;
}

const char *gpu_capacity_default_path(void) {
    static char path[1024];
    if (path[0]) return path;
#ifdef _WIN32
    {
        /* UTF-16 module path -> UTF-8 (an install path outside the ANSI code
         * page would otherwise come back with '?' in it). */
        HMODULE m = NULL;
        wchar_t wide[MAX_PATH_W];
        DWORD n;
        int len;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCWSTR)(void *)&gpu_capacity_default_path, &m) &&
            (n = GetModuleFileNameW(m, wide, MAX_PATH_W)) > 0 && n < MAX_PATH_W &&
            (len = WideCharToMultiByte(CP_UTF8, 0, wide, -1, path, (int)sizeof path - 20,
                                       NULL, NULL)) > 0) {
            char *s = path + len - 1;
            while (s > path && s[-1] != '\\' && s[-1] != '/') --s;
            strcpy(s, "gpu_capacity.json");
            return path;
        }
        path[0] = 0;
    }
#endif
    strcpy(path, "gpu_capacity.json");
    return path;
}

const char *gc_source_name(GcSource s) {
    return s == GC_SOURCE_CALIBRATION ? "calibration" : s == GC_SOURCE_TABLE ? "table" : "uncalibrated";
}

/* ---- writer ---------------------------------------------------------------- */
/* Same rule as parse_entry: a decode value in [MIN_CAP, MAX_CAP), render 0 or that. */
static int cap_ok(double v, int optional) {
    return isfinite(v) && v < MAX_CAP && (v >= MIN_CAP || (optional && v == 0));
}

typedef struct { char *p; size_t left; int bad; } Out;
static void put(Out *o, const char *fmt, ...) {
    va_list ap;
    int n;
    if (o->bad) return;
    va_start(ap, fmt);
    n = vsnprintf(o->p, o->left, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->left) { o->bad = 1; return; }
    o->p += n;
    o->left -= (size_t)n;
}
/* At most `max` bytes of s (the GcFileEntry arrays need not be terminated). */
static void put_string(Out *o, const char *s, size_t max) {
    const char *end = s + max;
    put(o, "\"");
    for (; s < end && *s; ++s) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') put(o, "\\%c", ch);
        else if (ch < 0x20) put(o, "\\u%04x", ch);
        else put(o, "%c", ch);
    }
    put(o, "\"");
}

int gpu_capacity_write_entry(const GcFileEntry *e, char *buf, size_t cap) {
    Out o = {buf, cap, 0};
    if (!e || !buf || !cap_ok(e->hevc, 0) || !cap_ok(e->h264, 0) || !cap_ok(e->other, 0) ||
        !cap_ok(e->render, 1))
        return -1;
    put(&o, "{\"vendor\":\"0x%X\",\"device\":\"0x%X\",\"subsys\":\"0x%X\",\"name\":",
        e->vendor, e->device, e->subsys);
    put_string(&o, e->name, sizeof e->name);
    put(&o, ",\"driver\":");
    put_string(&o, e->driver, sizeof e->driver);
    put(&o, ",\"date\":");
    put_string(&o, e->date, sizeof e->date);
    put(&o, ",\"hevc\":%.15g,\"h264\":%.15g,\"other\":%.15g", e->hevc, e->h264, e->other);
    if (e->render > 0) put(&o, ",\"render\":%.15g", e->render);
    put(&o, "}");
    return o.bad ? -1 : (int)(o.p - buf);
}

/* Worst case of one entry: every string byte escaped as a 6-byte \u escape,
 * three ids of 10 chars, four %.15g numbers (<= 24 chars each) and the keys. */
#define ENTRY_JSON_MAX                                                                  \
    (6 * (sizeof(((GcFileEntry *)0)->name) + sizeof(((GcFileEntry *)0)->driver) +      \
          sizeof(((GcFileEntry *)0)->date)) + 3 * 10 + 4 * 24 + 256)

int gpu_capacity_write_file(const char *path, const GcFileEntry *e, int count) {
    char tmp[1100], one[ENTRY_JSON_MAX];
    FILE *f;
    int i, ok;
    if (!path || count < 0 || (count > 0 && !e) || count > MAX_ENTRIES) return -1;
    for (i = 0; i < count; ++i) /* validate everything before touching the disk */
        if (gpu_capacity_write_entry(&e[i], one, sizeof one) < 0) return -1;
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -1;
    if (!(f = utf8_fopen(tmp, "wb"))) return -1;
    ok = fprintf(f, "{\"version\":1,\"adapters\":[") > 0;
    for (i = 0; i < count && ok; ++i) {
        gpu_capacity_write_entry(&e[i], one, sizeof one);
        ok = fprintf(f, "%s\n  %s", i ? "," : "", one) > 0;
    }
    ok = ok && fprintf(f, "%s]}\n", count ? "\n" : "") > 0;
    ok = (fclose(f) == 0) && ok;
    ok = ok && utf8_replace(tmp, path) == 0;
    if (!ok) { utf8_remove(tmp); return -1; }
    return 0;
}

int gpu_capacity_format_table_row(const GcFileEntry *e, char *buf, size_t cap) {
    Out o = {buf, cap, 0};
    put(&o, "{0x%04X, 0x%04X, 0x%04X, %.0f, %.0f, %.0f, %.0f}, /* ", e->vendor, e->device,
        e->device, e->hevc, e->h264, e->other, e->render);
    { /* the name inside a C comment: no comment terminator, no control chars */
        const char *s, *end = e->name + sizeof e->name;
        for (s = e->name; s < end && *s; ++s)
            put(&o, "%c", ((unsigned char)*s < 0x20 ||
                           (s[0] == '*' && s + 1 < end && s[1] == '/')) ? ' ' : *s);
    }
    put(&o, " */");
    return o.bad ? -1 : (int)(o.p - buf);
}

int gpu_capacity_choose_render(double measured, int no_render, int keep_table,
                               double table_render, double *out) {
    if (no_render && keep_table) return GC_RENDER_BAD_FLAGS;
    if (no_render) { *out = 0; return GC_RENDER_OK; }
    if (keep_table) {
        if (!cap_ok(table_render, 0)) return GC_RENDER_NO_TABLE_VALUE;
        *out = table_render;
        return GC_RENDER_OK;
    }
    if (!cap_ok(measured, 0)) return GC_RENDER_MEASURE_FAILED;
    *out = measured;
    return GC_RENDER_OK;
}
