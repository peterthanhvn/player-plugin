#ifndef PLAYER_OUTPUT_SCALER_H
#define PLAYER_OUTPUT_SCALER_H

#include "player_compat.h"

#include <libavutil/frame.h>

typedef struct PlayerOutputScaler {
  FFPMutex *config_mutex;
  int requested_width;
  int requested_height;
  struct SwsContext *sws;
  AVFrame *frames[3];
  int next_frame;
  int source_width;
  int source_height;
  int source_format;
  int output_width;
  int output_height;
  int scale_flags;
} PlayerOutputScaler;

int output_scaler_init(PlayerOutputScaler *scaler);
void output_scaler_destroy(PlayerOutputScaler *scaler);
void output_scaler_set_size(PlayerOutputScaler *scaler, int width, int height);

/* Returns source unchanged for hardware frames. For CPU frames, returns a
 * scaler-owned BGRA frame valid until the next three calls. The caller must
 * take an AVFrame reference before returning from the current call. */
AVFrame *output_scaler_process(PlayerOutputScaler *scaler, AVFrame *source);

#endif
