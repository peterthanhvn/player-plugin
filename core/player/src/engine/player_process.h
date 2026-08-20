#ifndef PLAYER_PROCESS_H
#define PLAYER_PROCESS_H

#include "player.h"
#include <libavfilter/avfilter.h>
#include <libavutil/frame.h>

int player_process_thread(void *arg);
int video_thread(void *arg);
int audio_thread(void *arg);
int subtitle_thread(void *arg);
void video_refresh(Player *player, double *remaining_time);
int audio_decode_frame_internal(Player *player);
int configure_filtergraph(AVFilterGraph *graph, const char *filtergraph,
                          AVFilterContext *source_ctx,
                          AVFilterContext *sink_ctx);
int configure_video_filters(AVFilterGraph *graph, Player *player,
                            const char *filters, AVFrame *frame);
int configure_audio_filters(Player *player, const char *filters,
                            int force_output_format);
double get_rotation(const int32_t *display_matrix);

#endif
