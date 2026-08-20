#ifndef PLAYER_CORE_H
#define PLAYER_CORE_H

#include "player.h"
#include <libavformat/avformat.h>
#include <libavutil/samplefmt.h>

typedef struct Clock Clock;
typedef struct PacketQueue PacketQueue;

void player_set_state(Player *player, PlayerState state);
void player_report_error(Player *player, int error_code, const char *fmt, ...);
int get_master_sync_type(Player *player);
double get_master_clock(Player *player);
void check_external_clock_speed(Player *player);
int cmp_audio_fmts(enum AVSampleFormat fmt1, int64_t channel_count1,
                   enum AVSampleFormat fmt2, int64_t channel_count2);
int stream_has_enough_packets(AVStream *stream, int stream_id,
                              PacketQueue *queue);
int is_realtime(AVFormatContext *format);

#endif
