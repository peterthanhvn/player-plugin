#include "pix_fmt_map.h"

/* Họ YUVJ* luôn là full range theo định nghĩa. Vẫn kiểm tra riêng bên cạnh
 * range_in vì đây là tín hiệu độc lập, không phụ thuộc decoder có set
 * color_range hay không. */
static int is_yuvj_format(enum AVPixelFormat fmt) {
  switch (fmt) {
  case AV_PIX_FMT_YUVJ420P:
  case AV_PIX_FMT_YUVJ422P:
  case AV_PIX_FMT_YUVJ444P:
  case AV_PIX_FMT_YUVJ440P:
  case AV_PIX_FMT_YUVJ411P:
    return 1;
  default:
    return 0;
  }
}

PlayerPixFmt pix_fmt_map(enum AVPixelFormat fmt, enum AVColorRange range_in,
                         PlayerColorRange *range_out) {
  *range_out = (range_in == AVCOL_RANGE_JPEG || is_yuvj_format(fmt))
                   ? PLAYER_RANGE_FULL
                   : PLAYER_RANGE_LIMITED;

  switch (fmt) {
  case AV_PIX_FMT_YUV420P:
  case AV_PIX_FMT_YUVJ420P: /* cùng layout, chỉ khác dải màu (đã xử lý ở trên) */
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
  case PLAYER_PIX_BGRA: return 0;
  }
  return 0;
}
