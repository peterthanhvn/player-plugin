/*
 * Simple Player Library — Public API
 *
 * Video-only. Xuất AVFrame dạng YUV qua handle đếm tham chiếu; người dùng tự
 * upload lên GPU. Header này KHÔNG include và KHÔNG lộ bất kỳ kiểu FFmpeg nào.
 */

#ifndef PLAYER_H
#define PLAYER_H

#include <stddef.h>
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
  PLAYER_PIX_NONE = 0, /* không bao giờ xuất hiện qua player_frame_info; core tự
                          convert các format lạ sang I420 trước khi publish */
  PLAYER_PIX_I420, /* 3 plane: Y, U, V — U/V nửa cỡ mỗi chiều */
  PLAYER_PIX_NV12, /* 2 plane: Y, UV xen kẽ — UV nửa cỡ mỗi chiều */
  PLAYER_PIX_BGRA  /* native D3D11 NV12; renderer converts on GPU */
} PlayerPixFmt;

typedef enum {
  PLAYER_RANGE_LIMITED = 0, /* MPEG, 16-235 */
  PLAYER_RANGE_FULL         /* JPEG, 0-255 */
} PlayerColorRange;

typedef enum {
  PLAYER_STATE_IDLE = 0, /* chưa mở, hoặc đã đóng */
  PLAYER_STATE_OPENING,  /* player_open đang chạy */
  PLAYER_STATE_PLAYING,  /* read/decode thread đang chạy */
  PLAYER_STATE_ENDED,    /* read thread thoát do EOF */
  PLAYER_STATE_ERROR     /* mở thất bại, hoặc read/decode lỗi */
} PlayerState;

typedef enum {
  PLAYER_DECODE_SOFTWARE = 0,
  PLAYER_DECODE_D3D11VA_QT,
  PLAYER_DECODE_D3D11VA_SHARED
} PlayerDecodeBackend;

typedef struct {
  int              width, height;
  PlayerPixFmt     format;
  PlayerColorRange range;
  const uint8_t   *plane[3];
  int              linesize[3];
  void            *native_texture;
  unsigned int     native_slice;
  uint64_t         seq; /* số thứ tự frame, tăng dần từ 1 */
} PlayerFrameInfo;

/**
 * Tạo/hủy player. player_destroy tự gọi player_close.
 *
 * KHÔNG được gọi bất kỳ hàm player_*(p, ...) nào khác — kể cả các hàm chỉ đọc
 * như player_get_state, player_get_error hay player_acquire_frame — đồng thời
 * với hoặc sau player_destroy(p). Khác với PlayerFrame, Player KHÔNG tự đếm
 * tham chiếu. Người gọi phải tự bảo đảm mọi lời gọi khác trên p đã kết thúc
 * trước khi destroy (ví dụ: bọc p trong shared_ptr ở tầng gọi).
 */
PLAYER_API Player *player_create(void);
PLAYER_API void    player_destroy(Player *p);

/**
 * Chọn pipeline decode cho lần player_open kế tiếp. Mặc định là software.
 * enabled != 0 yêu cầu FFmpeg dùng D3D11VA; nếu thiết bị/codec không hỗ trợ,
 * core tự quay về software decode để camera vẫn phát được.
 */
PLAYER_API void player_set_hardware_decode(Player *p, int enabled);
PLAYER_API void player_set_d3d11_device(Player *p, void *device);
PLAYER_API void player_set_performance_log(Player *p, int enabled);
PLAYER_API int  player_is_hardware_decode_active(Player *p);
PLAYER_API PlayerDecodeBackend player_get_decode_backend(Player *p);
PLAYER_API const char *player_decode_backend_name(PlayerDecodeBackend backend);
PLAYER_API size_t player_get_fallback_reason(Player *p, char *buf, size_t bufsize);

/**
 * Mở một URL và bắt đầu decode. Trả 0 nếu thành công, âm nếu lỗi.
 * CHẶN: có thể mất tới 5 giây do timeout kết nối. Gọi từ thread nền.
 * Hai tham số id/index hiện chưa dùng, giữ để tương thích chữ ký cũ.
 * Có thể gọi lại trên cùng một Player để mở URL khác; nếu đang chạy, hàm tự
 * đóng stream cũ (tương đương player_close) trước khi mở URL mới.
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

/**
 * Điền info từ f. Số plane hợp lệ phụ thuộc format (I420: plane[0..2],
 * NV12: plane[0..1]). Các phần tử plane[]/linesize[] còn lại LUÔN được đặt
 * NULL/0, nên tầng gọi có thể lặp theo điều kiện plane[i] != NULL mà không cần
 * bảng tra format → số plane riêng.
 */
PLAYER_API void     player_frame_info(const PlayerFrame *f, PlayerFrameInfo *info);

/** Thả một tham chiếu. player_frame_release(NULL) là no-op hợp lệ. */
PLAYER_API void     player_frame_release(PlayerFrame *f);

/** Số thứ tự frame mới nhất. Đọc nguyên tử, rất rẻ. 0 nếu chưa có frame nào. */
PLAYER_API uint64_t player_latest_seq(Player *p);

/** Trạng thái hiện tại. Đọc nguyên tử, an toàn từ mọi luồng. */
PLAYER_API PlayerState player_get_state(Player *p);

/**
 * Sao chép mô tả lỗi (khi state == PLAYER_STATE_ERROR) vào buf. Luôn kết thúc
 * bằng '\0' nếu bufsize > 0; cắt bớt nếu không đủ chỗ. Trả về độ dài chuỗi đã
 * chép, 0 nếu không có lỗi.
 *
 * An toàn gọi đồng thời từ nhiều luồng, kể cả song song với player_open hoặc
 * với luồng decode đang ghi lỗi — bản cài đặt chép dưới khoá. Đây chính là lý
 * do hàm chép ra buffer của người gọi thay vì trả con trỏ vào bộ đệm nội bộ:
 * con trỏ đó không thể an toàn khi luồng khác ghi đè bộ đệm.
 */
PLAYER_API size_t player_get_error(Player *p, char *buf, size_t bufsize);

/**
 * Kích thước nguồn và fps. Hợp lệ sau khi player_open thành công.
 *
 * Giá trị ban đầu lấy từ header codec và được ghi xong TRƯỚC khi state chuyển
 * sang PLAYER_STATE_PLAYING, nên phép đọc state là điểm đồng bộ. Luồng decode
 * có thể cập nhật lại theo kích thước frame thật nếu khác. Đọc từ luồng khác
 * luôn nhận một giá trị hợp lệ, nhưng có thể là giá trị cũ trong khoảnh khắc
 * ngay sau khi nguồn đổi độ phân giải.
 */
PLAYER_API int    player_get_width(Player *p);
PLAYER_API int    player_get_height(Player *p);
PLAYER_API double player_get_fps(Player *p);

#ifdef __cplusplus
}
#endif

#endif /* PLAYER_H */
