#ifndef PLAYER_OUTPUT_SCALER_H
#define PLAYER_OUTPUT_SCALER_H

#include "player_compat.h"
#include "player_types.h"

#include <libavutil/frame.h>

typedef struct PlayerOutputScaler {
  FFPMutex *config_mutex;
  int requested_width;
  int requested_height;
  PlayerViewRect view;
  struct SwsContext *sws;
  AVFrame *frames[3];
  int next_frame;
  int source_width;
  int source_height;
  int source_format;
  int crop_width;
  int crop_height;
  int output_width;
  int output_height;
  int scale_flags;
} PlayerOutputScaler;

int output_scaler_init(PlayerOutputScaler *scaler);
void output_scaler_destroy(PlayerOutputScaler *scaler);
void output_scaler_set_size(PlayerOutputScaler *scaler, int width, int height);
/* Zoom Detail view for CPU frames; NULL or an inactive view selects the whole
 * frame. Kept for the scaler's lifetime, so it survives every source change. */
void output_scaler_set_view(PlayerOutputScaler *scaler,
                            const PlayerViewRect *view);

/* Returns source unchanged for hardware frames (the renderer crops those).
 * For CPU frames, returns a scaler-owned BGRA frame valid until the next three
 * calls: the active view is cropped out of the full-size source BEFORE
 * scaling, and the output never upscales beyond the cropped region. The
 * caller must take an AVFrame reference before returning from the current
 * call. */
AVFrame *output_scaler_process(PlayerOutputScaler *scaler, AVFrame *source);

#endif
