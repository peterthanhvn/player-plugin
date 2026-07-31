/*
 * Ánh xạ AVPixelFormat của FFmpeg sang tập format hẹp mà GPU shader hiểu.
 * Tách riêng để unit-test được mà không cần decoder.
 */
#ifndef PIX_FMT_MAP_H
#define PIX_FMT_MAP_H

#include <libavutil/pixfmt.h>

#include "player.h"

/* Trả PLAYER_PIX_NONE nếu format cần sws_scale sang I420 trước.
 * *range luôn được ghi (mặc định LIMITED). */
PlayerPixFmt pix_fmt_map(enum AVPixelFormat fmt, PlayerColorRange *range);

/* Số plane hợp lệ của một PlayerPixFmt: I420 = 3, NV12 = 2, NONE = 0. */
int pix_fmt_plane_count(PlayerPixFmt fmt);

#endif /* PIX_FMT_MAP_H */
