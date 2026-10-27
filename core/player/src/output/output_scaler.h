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
 * call; a referenced buffer is never rewritten by later calls. */
AVFrame *output_scaler_process(PlayerOutputScaler *scaler, AVFrame *source);

/* Size of the image a secondary-GPU stream downloads (spec 2.4), even.
 * req 0 -> source size. Per axis: min(src, ceil(req / view_size)) with
 * view_size = 1 when the view is NULL or inactive (Zoom Detail crops the
 * downloaded image on the CPU, so the crop keeps the cell's resolution), and
 * never below ceil(src / 8) (the >8x downscale limit of Intel's video
 * processor). */
void output_download_size(int src_w, int src_h, int req_w, int req_h,
                          const PlayerViewRect *view, int *w, int *h);
/* SWS_CS_* of a YUV frame: its colorspace tag (BT.709 / BT.601 / BT.2020),
 * else by height (>= 720 BT.709, else BT.601), as frame_slot's map_matrix. */
int output_scaler_sws_colorspace(const AVFrame *source);

/* output_download_size with the scaler's current UI size and view. */
void output_scaler_download_size(PlayerOutputScaler *scaler, int src_w,
                                 int src_h, int *w, int *h);

#endif
