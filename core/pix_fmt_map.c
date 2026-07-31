#include "pix_fmt_map.h"

PlayerPixFmt pix_fmt_map(enum AVPixelFormat fmt, PlayerColorRange *range) {
  *range = PLAYER_RANGE_LIMITED;

  switch (fmt) {
  case AV_PIX_FMT_YUV420P:
    return PLAYER_PIX_I420;

  /* YUVJ* cùng layout với YUV* nhưng dải màu đầy đủ (0-255). */
  case AV_PIX_FMT_YUVJ420P:
    *range = PLAYER_RANGE_FULL;
    return PLAYER_PIX_I420;

  case AV_PIX_FMT_NV12:
    return PLAYER_PIX_NV12;

  default:
    return PLAYER_PIX_NONE;
  }
}

int pix_fmt_plane_count(PlayerPixFmt fmt) {
  switch (fmt) {
  case PLAYER_PIX_I420: return 3;
  case PLAYER_PIX_NV12: return 2;
  default:              return 0;
  }
}
