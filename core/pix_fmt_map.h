/*
 * Ánh xạ AVPixelFormat của FFmpeg sang tập format hẹp mà GPU shader hiểu.
 * Tách riêng để unit-test được mà không cần decoder.
 */
#ifndef PIX_FMT_MAP_H
#define PIX_FMT_MAP_H

#include <libavutil/pixfmt.h>

#include "player.h"

/* Ánh xạ format của FFmpeg sang tập format GPU hiểu, đồng thời xác định dải màu.
 *
 * range_in là frame->color_range của AVFrame nguồn. Cần tham số này vì không
 * phải nguồn full-range nào cũng có format YUVJ tương ứng: HEVC Main10 full
 * range ra yuv420p10le + color_range = AVCOL_RANGE_JPEG, không có "YUVJ420P10".
 *
 * *range_out LUÔN phản ánh dải màu thật của NGUỒN, kể cả khi hàm trả
 * PLAYER_PIX_NONE. Người gọi phải truyền giá trị đó vào sws_setColorspaceDetails
 * khi convert, nếu không swscale sẽ không hề đổi thang giá trị mẫu. */
PlayerPixFmt pix_fmt_map(enum AVPixelFormat fmt, enum AVColorRange range_in,
                         PlayerColorRange *range_out);

/* Số plane hợp lệ của một PlayerPixFmt: I420 = 3, NV12 = 2, NONE = 0. */
int pix_fmt_plane_count(PlayerPixFmt fmt);

#endif /* PIX_FMT_MAP_H */
