/*
 * PlayerFrame: bọc một AVFrame kèm bộ đếm tham chiếu nguyên tử.
 * FrameSlot: giữ đúng MỘT frame mới nhất; frame cũ bị thay thế, không xếp hàng.
 *
 * Quy tắc bất biến: PlayerFrame KHÔNG trỏ ngược về Player hay FrameSlot. Nhờ vậy
 * consumer có thể giữ ref sau khi Player đã bị hủy.
 *
 * Ràng buộc đồng thời: MỘT publisher (decode thread) tại một thời điểm — khớp
 * với kiến trúc thật (mỗi Player có đúng một decode thread ghi vào FrameSlot
 * của nó). frame_slot_acquire/frame_slot_seq có thể gọi từ nhiều consumer
 * thread cùng lúc, và cùng lúc với publisher. frame_slot_destroy giả định
 * không còn publisher nào đang chạy (player_close/player_destroy join decode
 * thread trước khi gọi) — nó chỉ cần an toàn với consumer đã lỡ giữ ref từ
 * trước, không cam kết an toàn nếu consumer khác gọi frame_slot_acquire song
 * song với frame_slot_destroy (điều này khớp với ràng buộc đã nêu trong
 * player.h: không được gọi player_acquire_frame đồng thời với player_destroy).
 */
#ifndef FRAME_SLOT_H
#define FRAME_SLOT_H

#include <stdint.h>

#include <libavutil/frame.h>

#include "player.h"
#include "thread_compat.h"

struct PlayerFrame {
  AVFrame          *frame;
  volatile int32_t  refcount;
  PlayerPixFmt      format;
  PlayerColorRange  range;
  uint64_t          seq;
};

typedef struct {
  struct PlayerFrame *latest; /* slot giữ 1 ref; NULL khi chưa có frame */
  volatile int64_t    seq;    /* = latest->seq, đọc được không cần khoá */
  mutex_t             mutex;
} FrameSlot;

void frame_slot_init(FrameSlot *s);

/* Thả frame đang giữ. An toàn khi consumer vẫn còn ref của frame đó.
 * Sau lời gọi này slot KHÔNG được dùng lại — muốn dùng tiếp phải frame_slot_init
 * lại từ đầu. */
void frame_slot_destroy(FrameSlot *s);

/* Tạo PlayerFrame mới tham chiếu tới src (av_frame_ref, không copy pixel) và
 * đặt làm frame mới nhất. Trả 0 nếu thành công, -1 nếu hết bộ nhớ; khi lỗi thì
 * slot giữ nguyên frame cũ và seq không đổi.
 *
 * fmt PHẢI được suy ra từ chính src->format (qua pix_fmt_map). Hàm không kiểm
 * tra sự khớp: truyền lệch — ví dụ PLAYER_PIX_NV12 cho một frame I420 thật —
 * sẽ khiến player_frame_info báo sai số plane, cho ra ảnh sai màu mà không hề
 * crash, nên rất khó truy. */
int frame_slot_publish(FrameSlot *s, AVFrame *src, PlayerPixFmt fmt,
                       PlayerColorRange range);

/* Trả 1 và giữ ref nếu frame mới nhất có seq > last_seq, ngược lại trả 0. */
int frame_slot_acquire(FrameSlot *s, uint64_t last_seq, struct PlayerFrame **out);

uint64_t frame_slot_seq(FrameSlot *s);

#endif /* FRAME_SLOT_H */
