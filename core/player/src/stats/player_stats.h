#ifndef PLAYER_STATS_H
#define PLAYER_STATS_H

#include <stdint.h>
#ifdef _MSC_VER
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

typedef struct { volatile LONG value; } atomic_int;
typedef struct { volatile LONG64 value; } atomic_llong;

static inline int player_atomic_int_load(atomic_int *value) {
  return (int)InterlockedCompareExchange(&value->value, 0, 0);
}

static inline long long player_atomic_llong_load(atomic_llong *value) {
  return (long long)InterlockedCompareExchange64(&value->value, 0, 0);
}

static inline void player_atomic_int_store(atomic_int *value, int desired) {
  InterlockedExchange(&value->value, (LONG)desired);
}

static inline void player_atomic_llong_store(atomic_llong *value, long long desired) {
  InterlockedExchange64(&value->value, (LONG64)desired);
}

static inline int player_atomic_int_fetch_add(atomic_int *value, int operand) {
  return (int)InterlockedExchangeAdd(&value->value, (LONG)operand);
}

static inline long long player_atomic_llong_fetch_add(atomic_llong *value,
                                                       long long operand) {
  return (long long)InterlockedExchangeAdd64(&value->value, (LONG64)operand);
}

#define atomic_load(value) _Generic((value), \
  atomic_int *: player_atomic_int_load, \
  atomic_llong *: player_atomic_llong_load)(value)
#define atomic_store(value, desired) _Generic((value), \
  atomic_int *: player_atomic_int_store, \
  atomic_llong *: player_atomic_llong_store)(value, desired)
#define atomic_fetch_add(value, operand) _Generic((value), \
  atomic_int *: player_atomic_int_fetch_add, \
  atomic_llong *: player_atomic_llong_fetch_add)(value, operand)
#else
#include <stdatomic.h>
#endif
#include "player.h"   /* PlayerStatsCallback, PlayerStatsReport, PlayerStatsCategory */

typedef enum { STATS_DROP_EARLY, STATS_DROP_LATE, STATS_DROP_QUEUE } StatsDropKind;

typedef struct PlayerStatsCore {
  /* Which categories are counted. Bitmask of PlayerStatsCategory. A hook whose
   * category bit is clear returns immediately (no atomic) -> ~zero cost. Set by
   * player_set_stats_callback; 0 = fully disabled. */
  atomic_int enabled;
  atomic_int interval_ms;
  atomic_int config_version;

  /* ---- Monotonic counters (cumulative since the last stats_reset) ----
   * Each is written lock-free from ONE producer thread and read by the tick
   * thread. They only ever grow; per-interval values are derived as deltas in
   * stats_tick. */

  /* INPUT category — bytes/packets that entered the packet queues.
   * Writer: read_thread (avformat) or the client socket thread (on_client_data). */
  atomic_llong in_bytes_v;   /* total video payload bytes enqueued */
  atomic_llong in_bytes_a;   /* total audio payload bytes enqueued */
  atomic_int   in_pkts_v;    /* total video packets enqueued */
  atomic_int   in_pkts_a;    /* total audio packets enqueued */

  /* DECODE category — frames produced by the decoders.
   * Writer: video_thread (dec_v), audio_output_thread (dec_a). */
  atomic_int   dec_v;        /* total video frames decoded (pushed to pictq) */
  atomic_int   dec_a;        /* total audio frames decoded (consumed from sampq) */

  /* RENDER category — frames handed to the consumer.
   * Writer: process thread (deliver_video_frame). Single writer by design. */
  atomic_int   displayed;    /* total video frames published to the frame slot */
  atomic_int   superseded;   /* published frames replaced before the renderer took them */

  /* DROP category — frames/packets discarded, by reason.
   * Writers: video_thread (early), process thread (late), socket thread (queue). */
  atomic_int   drop_early;   /* video frames dropped pre-display (A/V sync / live backlog) */
  atomic_int   drop_late;    /* video frames dropped in video_refresh (past their due time) */
  atomic_int   drop_queue;   /* client audio packets dropped on a full queue */

  /* ---- Sampler baseline: snapshot of the counters at the previous tick ----
   * Touched only by the tick (process) thread. stats_tick derives per-interval
   * rates/counts as (current - last), then stores current back here. */
  int64_t   last_us;         /* av_gettime_relative() at the previous fire (0 = not sampled yet) */
  long long last_bytes;      /* in_bytes_v + in_bytes_a at the previous fire (bitrate delta) */
  int       last_dec_v;      /* dec_v at the previous fire (decode fps / frames-per-interval) */
  int       last_disp;       /* displayed at the previous fire (display fps) */
  int       last_pkts_v;     /* in_pkts_v at the previous fire (packets-per-interval) */
  int       last_pkts_a;     /* in_pkts_a at the previous fire (packets-per-interval) */

  /* ---- Push-callback config (set by player_set_stats_callback) ---- */
  PlayerStatsCallback cb;    /* fired every interval with a PlayerStatsReport; NULL = disabled */
  void     *cb_data;         /* opaque user_data passed back to cb */
  int       sampled_config_version; /* process-thread copy of config_version */
  int64_t   next_us;         /* av_gettime_relative() deadline for the next fire */
} PlayerStatsCore;

static inline void stats_input(PlayerStatsCore *sc, int vid, int size) {
  if (!(atomic_load(&sc->enabled) & PLAYER_STATS_INPUT)) return;
  if (vid) { atomic_fetch_add(&sc->in_bytes_v, size); atomic_fetch_add(&sc->in_pkts_v, 1); }
  else     { atomic_fetch_add(&sc->in_bytes_a, size); atomic_fetch_add(&sc->in_pkts_a, 1); }
}
static inline void stats_decoded(PlayerStatsCore *sc, int vid) {
  if (!(atomic_load(&sc->enabled) & PLAYER_STATS_DECODE)) return;
  atomic_fetch_add(vid ? &sc->dec_v : &sc->dec_a, 1);
}
static inline void stats_displayed(PlayerStatsCore *sc) {
  if (!(atomic_load(&sc->enabled) & PLAYER_STATS_RENDER)) return;
  atomic_fetch_add(&sc->displayed, 1);
}
static inline void stats_superseded(PlayerStatsCore *sc) {
  if (!(atomic_load(&sc->enabled) & PLAYER_STATS_RENDER)) return;
  atomic_fetch_add(&sc->superseded, 1);
}
static inline void stats_drop(PlayerStatsCore *sc, StatsDropKind k) {
  if (!(atomic_load(&sc->enabled) & PLAYER_STATS_DROP)) return;
  if (k == STATS_DROP_EARLY) atomic_fetch_add(&sc->drop_early, 1);
  else if (k == STATS_DROP_LATE) atomic_fetch_add(&sc->drop_late, 1);
  else atomic_fetch_add(&sc->drop_queue, 1);
}
static inline void stats_drop_n(PlayerStatsCore *sc, StatsDropKind k, int count) {
  if (count <= 0 || !(atomic_load(&sc->enabled) & PLAYER_STATS_DROP)) return;
  if (k == STATS_DROP_EARLY) atomic_fetch_add(&sc->drop_early, count);
  else if (k == STATS_DROP_LATE) atomic_fetch_add(&sc->drop_late, count);
  else atomic_fetch_add(&sc->drop_queue, count);
}

/* Forward declaration; the private Player definition lives in player_private.h. */
typedef struct Player Player;
void stats_reset(PlayerStatsCore *sc);   /* zero counters + baseline, keep cb/config */
void stats_tick(Player *is);             /* compute + fire callback if interval elapsed */

#endif
