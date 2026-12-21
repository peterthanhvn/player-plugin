#include "player_private.h"
#include <libavutil/time.h>

void stats_reset(PlayerStatsCore *sc) {
  atomic_store(&sc->in_bytes_v, 0); atomic_store(&sc->in_bytes_a, 0);
  atomic_store(&sc->in_pkts_v, 0);  atomic_store(&sc->in_pkts_a, 0);
  atomic_store(&sc->dec_v, 0);      atomic_store(&sc->dec_a, 0);
  atomic_store(&sc->displayed, 0);
  atomic_store(&sc->superseded, 0);
  atomic_store(&sc->drop_early, 0); atomic_store(&sc->drop_late, 0); atomic_store(&sc->drop_queue, 0);
  sc->last_us = 0; sc->last_bytes = 0; sc->last_dec_v = 0; sc->last_disp = 0;
  sc->last_pkts_v = 0; sc->last_pkts_a = 0;
  sc->sampled_config_version = -1;
  sc->next_us = 0;
}

void player_set_stats_callback(Player *player, PlayerStatsCallback cb, void *user_data,
                               int interval_ms, uint32_t enable_mask) {
  if (!player) return;
  PlayerStatsCore *sc = &player->stats;
  stats_reset(sc);
  sc->cb = cb;
  sc->cb_data = user_data;
  atomic_store(&sc->interval_ms, interval_ms > 0 ? interval_ms : 1000);
  atomic_store(&sc->enabled, cb ? (int)enable_mask : 0);
  atomic_fetch_add(&sc->config_version, 1);
}

void player_configure_stats(Player *player, int interval_ms,
                            uint32_t enable_mask) {
  if (!player) return;
  PlayerStatsCore *sc = &player->stats;
  atomic_store(&sc->interval_ms, interval_ms > 0 ? interval_ms : 1000);
  atomic_store(&sc->enabled, (int)enable_mask);
  if (!enable_mask) {
    player->stats_video_width = 0;
    player->stats_video_height = 0;
  }
  atomic_fetch_add(&sc->config_version, 1);
}

void stats_tick(Player *is) {
  PlayerStatsCore *sc = &is->stats;
  if (!sc->cb || !atomic_load(&sc->enabled)) return;
  int64_t now = av_gettime_relative();
  const int config_version = atomic_load(&sc->config_version);
  const int interval_ms = atomic_load(&sc->interval_ms);
  if (sc->last_us == 0 || sc->sampled_config_version != config_version) {
    sc->last_us = now;
    sc->last_bytes = atomic_load(&sc->in_bytes_v) + atomic_load(&sc->in_bytes_a);
    sc->last_dec_v = atomic_load(&sc->dec_v);
    sc->last_disp = atomic_load(&sc->displayed);
    sc->last_pkts_v = atomic_load(&sc->in_pkts_v);
    sc->last_pkts_a = atomic_load(&sc->in_pkts_a);
    sc->sampled_config_version = config_version;
    sc->next_us = now + (int64_t)interval_ms * 1000;
    return;
  }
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
  /* Integer rates retained under the legacy *_interval field names. */
  if (dt > 0.1) {
    r.packets_per_second = (int)(((pkts_v + pkts_a) -
                                  (sc->last_pkts_v + sc->last_pkts_a)) / dt + 0.5);
    r.frames_decoded_per_second =
        (int)((dec - sc->last_dec_v) / dt + 0.5);
  }
  r.vpkt_queue = is->videoq.nb_packets;
  r.apkt_queue = is->audioq.nb_packets;
  r.vframe_queue = frame_queue_nb_remaining(&is->pictq);
  r.aframe_queue = frame_queue_nb_remaining(&is->sampq);
  r.width = is->stats_video_width;
  r.height = is->stats_video_height;
  if (r.width <= 0 || r.height <= 0) {
    r.width = is->video_st ? is->video_st->codecpar->width : 0;
    r.height = is->video_st ? is->video_st->codecpar->height : 0;
  }
  r.decode_backend = player_get_decode_backend(is);
  r.total_bytes = bytes;
  r.frames_decoded = dec;
  r.frames_displayed = disp;
  r.frames_superseded = atomic_load(&sc->superseded);
  r.drops_early = atomic_load(&sc->drop_early);
  r.drops_late  = atomic_load(&sc->drop_late);
  r.drops_queue = atomic_load(&sc->drop_queue);

  sc->cb(sc->cb_data, &r);

  sc->last_us = now; sc->last_bytes = bytes; sc->last_dec_v = dec; sc->last_disp = disp;
  sc->last_pkts_v = pkts_v; sc->last_pkts_a = pkts_a;
  sc->next_us = now + (int64_t)interval_ms * 1000;
}
