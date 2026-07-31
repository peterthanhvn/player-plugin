/*
 * Simple Player Library — Public API
 *
 * Video-only. Xuất AVFrame dạng YUV qua handle đếm tham chiếu; người dùng tự
 * upload lên GPU. Header này KHÔNG include và KHÔNG lộ bất kỳ kiểu FFmpeg nào.
 */

#ifndef PLAYER_H
#define PLAYER_H

#include <stdint.h>

/* Export macros */
#ifdef PLAYER_STATIC
#define PLAYER_API
#elif defined(_WIN32)
#ifdef PLAYER_EXPORTS
#define PLAYER_API __declspec(dllexport)
#else
#define PLAYER_API __declspec(dllimport)
#endif
#else
#define PLAYER_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handles */
typedef struct Player      Player;
typedef struct PlayerFrame PlayerFrame;

typedef enum {
  PLAYER_PIX_NONE = 0,
  PLAYER_PIX_I420, /* 3 plane: Y, U, V — U/V nửa cỡ mỗi chiều */
  PLAYER_PIX_NV12  /* 2 plane: Y, UV xen kẽ — UV nửa cỡ mỗi chiều */
} PlayerPixFmt;

typedef enum {
  PLAYER_RANGE_LIMITED = 0, /* MPEG, 16-235 */
  PLAYER_RANGE_FULL         /* JPEG, 0-255 (nguồn YUVJ*) */
} PlayerColorRange;

typedef enum {
  PLAYER_STATE_IDLE = 0, /* chưa mở, hoặc đã đóng */
  PLAYER_STATE_OPENING,  /* player_open đang chạy */
  PLAYER_STATE_PLAYING,  /* read/decode thread đang chạy */
  PLAYER_STATE_ENDED,    /* read thread thoát do EOF */
  PLAYER_STATE_ERROR     /* mở thất bại, hoặc read/decode lỗi */
} PlayerState;

typedef struct {
  int              width, height;
  PlayerPixFmt     format;
  PlayerColorRange range;
  const uint8_t   *plane[3];
  int              linesize[3];
  uint64_t         seq; /* số thứ tự frame, tăng dần từ 1 */
} PlayerFrameInfo;

/**
 * Tạo/hủy player. player_destroy tự gọi player_close.
 */
PLAYER_API Player *player_create(void);
PLAYER_API void    player_destroy(Player *p);

/**
 * Mở một URL và bắt đầu decode. Trả 0 nếu thành công, âm nếu lỗi.
 * CHẶN: có thể mất tới 5 giây do timeout kết nối. Gọi từ thread nền.
 * Hai tham số id/index hiện chưa dùng, giữ để tương thích chữ ký cũ.
 */
PLAYER_API int  player_open(Player *p, const char *url, const char *id, int index);

/**
 * Dừng decode và đóng stream.
 * CHẶN: join các thread nội bộ, có thể mất vài giây nếu mạng treo.
 */
PLAYER_API void player_close(Player *p);

/**
 * Lấy frame mới nhất nếu nó mới hơn last_seq.
 * Trả 1 nếu có frame mới (đã giữ ref, người gọi PHẢI gọi player_frame_release),
 * 0 nếu chưa có gì mới (*out được đặt NULL).
 *
 * PlayerFrame sống độc lập với Player: giữ ref rồi gọi player_destroy(p) là
 * hợp lệ, frame vẫn dùng được tới khi release.
 */
PLAYER_API int      player_acquire_frame(Player *p, uint64_t last_seq, PlayerFrame **out);
PLAYER_API void     player_frame_info(const PlayerFrame *f, PlayerFrameInfo *info);
PLAYER_API void     player_frame_release(PlayerFrame *f);

/** Số thứ tự frame mới nhất. Đọc nguyên tử, rất rẻ. 0 nếu chưa có frame nào. */
PLAYER_API uint64_t player_latest_seq(Player *p);

/** Trạng thái hiện tại. Đọc nguyên tử, an toàn từ mọi luồng. */
PLAYER_API PlayerState player_get_state(Player *p);

/**
 * Mô tả lỗi khi state == PLAYER_STATE_ERROR. Chuỗi thuộc về Player, hợp lệ tới
 * lần player_open kế tiếp hoặc player_destroy. Trả chuỗi rỗng nếu không có lỗi.
 */
PLAYER_API const char *player_get_error(Player *p);

/** Kích thước nguồn và fps. Hợp lệ sau khi player_open thành công. */
PLAYER_API int    player_get_width(Player *p);
PLAYER_API int    player_get_height(Player *p);
PLAYER_API double player_get_fps(Player *p);

#ifdef __cplusplus
}
#endif

#endif /* PLAYER_H */
