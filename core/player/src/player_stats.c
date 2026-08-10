#include "player_internal.h"
#include <libavutil/time.h>

void stats_reset(PlayerStatsCore *sc) {
  atomic_store(&sc->in_bytes_v, 0); atomic_store(&sc->in_bytes_a, 0);
  atomic_store(&sc->in_pkts_v, 0);  atomic_store(&sc->in_pkts_a, 0);
  atomic_store(&sc->dec_v, 0);      atomic_store(&sc->dec_a, 0);
  atomic_store(&sc->displayed, 0);
  atomic_store(&sc->drop_early, 0); atomic_store(&sc->drop_late, 0); atomic_store(&sc->drop_queue, 0);
  sc->last_us = 0; sc->last_bytes = 0; sc->last_dec_v = 0; sc->last_disp = 0;
  sc->last_pkts_v = 0; sc->last_pkts_a = 0;
  sc->next_us = 0;
}

void player_set_stats_callback(Player *player, PlayerStatsCallback cb, void *user_data,
                               int interval_ms, uint32_t enable_mask) {
  if (!player) return;
  PlayerStatsCore *sc = &player->stats;
  stats_reset(sc);
  sc->cb = cb;
  sc->cb_data = user_data;
  sc->interval_ms = interval_ms > 0 ? interval_ms : 1000;
  sc->enabled = cb ? enable_mask : 0;
}

void stats_tick(Player *is) {
  PlayerStatsCore *sc = &is->stats;
  if (!sc->cb || !sc->enabled) return;
  int64_t now = av_gettime_relative();
  if (sc->last_us == 0) { sc->last_us = now; sc->next_us = now + (int64_t)sc->interval_ms * 1000; return; }
  if (now < sc->next_us) return;
  double dt = (now - sc->last_us) / 1e6;
  long long bytes = atomic_load(&sc->in_bytes_v) + atomic_load(&sc->in_bytes_a);
  int dec = atomic_load(&sc->dec_v);
  int disp = atomic_load(&sc->displayed);
  int pkts_v = atomic_load(&sc->in_pkts_v);
  int pkts_a = atomic_load(&sc->in_pkts_a);

  PlayerStatsReport r;
  memset(&r, 0, sizeof(r));
  if (dt > 0.1) {
    r.video_decode_fps  = (dec - sc->last_dec_v) / dt;
    r.video_display_fps = (disp - sc->last_disp) / dt;
    r.bitrate_kbps      = (bytes - sc->last_bytes) * 8.0 / 1000.0 / dt;
  }
  /* raw counts over the last interval (not divided by dt) */
  r.packets_interval        = (pkts_v + pkts_a) - (sc->last_pkts_v + sc->last_pkts_a);
  r.frames_decoded_interval = dec - sc->last_dec_v;
  r.vpkt_queue = is->videoq.nb_packets;
  r.apkt_queue = is->audioq.nb_packets;
  r.vframe_queue = frame_queue_nb_remaining(&is->pictq);
  r.aframe_queue = frame_queue_nb_remaining(&is->sampq);
  r.width  = is->video_st ? is->video_st->codecpar->width  : 0;
  r.height = is->video_st ? is->video_st->codecpar->height : 0;
  r.total_bytes = bytes;
  r.frames_decoded = dec;
  r.frames_displayed = disp;
  r.drops_early = atomic_load(&sc->drop_early);
  r.drops_late  = atomic_load(&sc->drop_late);
  r.drops_queue = atomic_load(&sc->drop_queue);

  sc->cb(sc->cb_data, &r);

  sc->last_us = now; sc->last_bytes = bytes; sc->last_dec_v = dec; sc->last_disp = disp;
  sc->last_pkts_v = pkts_v; sc->last_pkts_a = pkts_a;
  sc->next_us = now + (int64_t)sc->interval_ms * 1000;
}
