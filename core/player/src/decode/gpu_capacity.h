#ifndef GPU_CAPACITY_H
#define GPU_CAPACITY_H
#include "gpu_allocator.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Decode/render capacity of one adapter, in MPix/s. Sources, strongest first:
 * calibration file (gpu_capacity.json), built-in table, uncalibrated default. */
/* Sanity floor of every capacity in a calibration file (MPix/s; render 0 =
 * off stays allowed). A value below it rejects the whole file, as any other
 * invalid value; the writer refuses it too. */
#define GC_MIN_CAP 50.0
typedef enum { GC_SOURCE_UNCALIBRATED, GC_SOURCE_TABLE, GC_SOURCE_CALIBRATION } GcSource;

/* Fills out->decode_cap[] and out->render_cap only; returns the source used.
 * A file entry matches vendor + device (+ subsys when the entry's is non-zero). */
GcSource gpu_capacity_lookup(unsigned vendor, unsigned device, unsigned subsys, GaAdapter *out);
/* path is UTF-8 (wide-char file APIs on Windows). 0 ok, <0 ignored (one
 * warning on stderr, previous file data kept). On success replaces the data
 * of any earlier file. */
int gpu_capacity_load_file(const char *path);
/* "<dir of player.dll>/gpu_capacity.json" in UTF-8 (any install path);
 * relative name off Windows. */
const char *gpu_capacity_default_path(void);
/* Test hook: number of malformed-file warnings emitted so far. */
int gpu_capacity_warn_count(void);
const char *gc_source_name(GcSource s);

/* ---- writer (gpu_calibrate) ---------------------------------------------
 * One adapter entry of gpu_capacity.json. The writer emits exactly the schema
 * gpu_capacity_load_file reads:
 *   {"version":1,"adapters":[{"vendor":"0x8086","device":"0x7D67","subsys":"0x0",
 *     "name":"...","driver":"...","date":"YYYY-MM-DD",
 *     "hevc":6700,"h264":4500,"other":4500,"render":8300}]}
 * render 0 = not measured: the key is omitted. name/driver/date are information
 * only (the reader skips them; the driver is never used for matching). */
typedef struct GcFileEntry {
    unsigned vendor, device, subsys;
    double hevc, h264, other, render; /* MPix/s; decode values in [GC_MIN_CAP, 1e7) */
    char name[128], driver[64], date[16]; /* UTF-8 */
} GcFileEntry;
/* JSON object of one entry into buf. Returns its length, or <0 when a value
 * would be rejected by the reader or buf is too small. */
int gpu_capacity_write_entry(const GcFileEntry *e, char *buf, size_t cap);
/* Whole document (count may be 0), written to path.tmp then moved over path
 * (path UTF-8).
 * 0 ok; <0 = an entry is invalid (nothing written) or an I/O error. */
int gpu_capacity_write_file(const char *path, const GcFileEntry *e, int count);
/* Every entry of the file at path (UTF-8), name/driver/date included, without
 * loading it for lookups. Returns the count (<= max), GC_READ_MISSING when
 * the file cannot be opened, GC_READ_MALFORMED when the reader would reject
 * it (or it holds more than max entries). */
enum { GC_READ_MISSING = -1, GC_READ_MALFORMED = -2 };
int gpu_capacity_read_entries(const char *path, GcFileEntry *out, int max);
/* gpu_calibrate's merge: out = the old entries not measured this run (same
 * vendor + device + subsys as a fresh one), in file order, then the fresh
 * ones. replaced[i] (optional, nold bytes) = 1 when old[i] was replaced.
 * Returns the count, <0 when out (max entries) is too small. */
int gpu_capacity_merge_entries(const GcFileEntry *old, int nold, const GcFileEntry *fresh,
                               int nfresh, GcFileEntry *out, int max, unsigned char *replaced);
/* The entry as a row of the built-in table in gpu_capacity.c, ready to paste:
 *   {0x8086, 0x7D67, 0x7D67, 6700, 4500, 4500, 8300}, / * name * /
 * Returns its length, <0 when buf is too small. */
int gpu_capacity_format_table_row(const GcFileEntry *e, char *buf, size_t cap);
/* Built-in table only (no calibration file): 1 and the values when vendor:device
 * has a row, 0 otherwise. render 0 = none. */
int gpu_capacity_table_lookup(unsigned vendor, unsigned device, double *hevc, double *h264,
                              double *other, double *render);
/* gpu_calibrate's render value for one entry. A file entry overrides the
 * table completely, so a failed measurement (measured outside (0, 1e7)) must
 * never become "render term off" by accident:
 *   default      the measured value, or GC_RENDER_MEASURE_FAILED (entry refused)
 *   no_render    0 = render term off, chosen explicitly (--no-render)
 *   keep_table   table_render (--keep-table-render), GC_RENDER_NO_TABLE_VALUE when 0
 *   both flags   GC_RENDER_BAD_FLAGS
 * *out is written only on GC_RENDER_OK. */
enum { GC_RENDER_OK = 0, GC_RENDER_MEASURE_FAILED = -1, GC_RENDER_NO_TABLE_VALUE = -2,
       GC_RENDER_BAD_FLAGS = -3 };
int gpu_capacity_choose_render(double measured, int no_render, int keep_table,
                               double table_render, double *out);
#ifdef __cplusplus
}
#endif
#endif
