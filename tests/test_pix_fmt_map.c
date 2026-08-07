#include "test_util.h"
#include "pix_fmt_map.h"

static void test_native_formats(void) {
  PlayerColorRange range;

  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P, AVCOL_RANGE_MPEG, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_LIMITED);

  /* Camera thông thường không set color_range — phải mặc định LIMITED, không
   * phải để hàm đoán là full-range. */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P, AVCOL_RANGE_UNSPECIFIED, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_LIMITED);

  /* Trường hợp signature cũ (chỉ nhận AVPixelFormat) không thể biểu diễn được:
   * HEVC Main10 8-bit hoặc plain yuv420p full-range vẫn ra fmt=yuv420p, tín
   * hiệu full-range chỉ nằm ở color_range = AVCOL_RANGE_JPEG. */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P, AVCOL_RANGE_JPEG, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_FULL);

  /* YUVJ420P cùng layout nhưng full range theo ĐỊNH NGHĨA của format — phải
   * đúng ngay cả khi decoder không set color_range (một số decoder cũ chỉ
   * dựa vào enum YUVJ*, không set color_range = JPEG). */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUVJ420P, AVCOL_RANGE_UNSPECIFIED, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_FULL);

  CHECK(pix_fmt_map(AV_PIX_FMT_NV12, AVCOL_RANGE_MPEG, &range) == PLAYER_PIX_NV12);
  CHECK(range == PLAYER_RANGE_LIMITED);
}

static void test_formats_needing_conversion(void) {
  PlayerColorRange range;

  /* Các format này phải trả NONE để decode thread biết cần sws_scale.
   * *range_out vẫn phải được ghi đúng dải màu thật của nguồn dù hàm trả
   * NONE — người gọi cần giá trị này để truyền vào sws_setColorspaceDetails
   * khi convert, nên coverage phải đầy đủ cho mọi nhánh NONE, không chỉ các
   * nhánh map thẳng. */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV422P, AVCOL_RANGE_MPEG, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV444P, AVCOL_RANGE_MPEG, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
  CHECK(pix_fmt_map(AV_PIX_FMT_RGB24, AVCOL_RANGE_MPEG, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
  CHECK(pix_fmt_map(AV_PIX_FMT_NONE, AVCOL_RANGE_UNSPECIFIED, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);

  /* 10-bit bình thường, không full-range: NONE + LIMITED như mong đợi. */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P10LE, AVCOL_RANGE_UNSPECIFIED, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);

  /* HEVC Main10 full-range: đây chính là ca thực tế đã khiến signature cũ
   * (chỉ nhận AVPixelFormat) không đủ thông tin — không tồn tại "YUVJ420P10",
   * tín hiệu full-range CHỈ nằm ở color_range. Map sai chỗ này nghĩa là toàn
   * bộ khung hình 10-bit full-range từ camera HEVC Main10 bị đưa vào đường
   * limited-range, làm sai thang giá trị mẫu sau sws_scale. */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P10LE, AVCOL_RANGE_JPEG, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_FULL);

  /* Camera RTSP thực tế thỉnh thoảng phát các biến thể full-range/hoán vị
   * kênh sau đây. Sai một trong hai điều này sẽ không gây lỗi biên dịch hay
   * crash — chỉ lặng lẽ làm sai màu hoặc lệch kênh U/V, nên cần khẳng định
   * rõ ràng thay vì để lọt qua nhánh default một cách tình cờ. */

  /* YUVJ422P/YUVJ444P: full-range nhưng KHÔNG cùng layout với I420 (chroma
   * không phải nửa cỡ cả hai chiều) — phải đi qua sws_scale, không được map
   * thẳng sang I420 dù có "YUV" trong tên. *range_out phải là FULL ngay cả
   * khi color_range không được decoder set (định nghĩa format là đủ). */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUVJ422P, AVCOL_RANGE_UNSPECIFIED, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_FULL);
  CHECK(pix_fmt_map(AV_PIX_FMT_YUVJ444P, AVCOL_RANGE_UNSPECIFIED, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_FULL);

  /* NV21: layout giống NV12 (Y rồi 1 plane chroma xen kẽ) nhưng thứ tự
   * V/U bị đảo — map nhầm sang PLAYER_PIX_NV12 sẽ hoán đổi kênh U/V của
   * toàn bộ ảnh. */
  CHECK(pix_fmt_map(AV_PIX_FMT_NV21, AVCOL_RANGE_MPEG, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
}

static void test_plane_count(void) {
  CHECK(pix_fmt_plane_count(PLAYER_PIX_I420) == 3);
  CHECK(pix_fmt_plane_count(PLAYER_PIX_NV12) == 2);
  CHECK(pix_fmt_plane_count(PLAYER_PIX_BGRA) == 0);
  CHECK(pix_fmt_plane_count(PLAYER_PIX_NONE) == 0);
}

int main(void) {
  test_native_formats();
  test_formats_needing_conversion();
  test_plane_count();
  TEST_MAIN_END();
}
