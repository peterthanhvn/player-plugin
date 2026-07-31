#include "test_util.h"
#include "pix_fmt_map.h"

static void test_native_formats(void) {
  PlayerColorRange range;

  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_LIMITED);

  /* YUVJ420P cùng layout nhưng full range */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUVJ420P, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_FULL);

  CHECK(pix_fmt_map(AV_PIX_FMT_NV12, &range) == PLAYER_PIX_NV12);
  CHECK(range == PLAYER_RANGE_LIMITED);
}

static void test_formats_needing_conversion(void) {
  PlayerColorRange range;

  /* Các format này phải trả NONE để decode thread biết cần sws_scale.
   * *range vẫn phải được ghi là LIMITED (giá trị mặc định tài liệu hoá trong
   * pix_fmt_map.h) dù ý nghĩa của nó không áp dụng cho nhánh NONE — xem thảo
   * luận trong báo cáo về việc *range trên nhánh này phản ánh mặc định của
   * hàm chứ không phải dải màu thật của khung hình sau sws_scale. */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV422P, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV444P, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P10LE, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
  CHECK(pix_fmt_map(AV_PIX_FMT_RGB24, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);
  CHECK(pix_fmt_map(AV_PIX_FMT_NONE, &range) == PLAYER_PIX_NONE);
  CHECK(range == PLAYER_RANGE_LIMITED);

  /* Camera RTSP thực tế thỉnh thoảng phát các biến thể full-range/hoán vị
   * kênh sau đây. Sai một trong hai điều này sẽ không gây lỗi biên dịch hay
   * crash — chỉ lặng lẽ làm sai màu hoặc lệch kênh U/V, nên cần khẳng định
   * rõ ràng thay vì để lọt qua nhánh default một cách tình cờ. */

  /* YUVJ422P/YUVJ444P: full-range nhưng KHÔNG cùng layout với I420 (chroma
   * không phải nửa cỡ cả hai chiều) — phải đi qua sws_scale, không được map
   * thẳng sang I420 dù có "YUV" trong tên. */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUVJ422P, &range) == PLAYER_PIX_NONE);
  CHECK(pix_fmt_map(AV_PIX_FMT_YUVJ444P, &range) == PLAYER_PIX_NONE);

  /* NV21: layout giống NV12 (Y rồi 1 plane chroma xen kẽ) nhưng thứ tự
   * V/U bị đảo — map nhầm sang PLAYER_PIX_NV12 sẽ hoán đổi kênh U/V của
   * toàn bộ ảnh. */
  CHECK(pix_fmt_map(AV_PIX_FMT_NV21, &range) == PLAYER_PIX_NONE);
}

static void test_plane_count(void) {
  CHECK(pix_fmt_plane_count(PLAYER_PIX_I420) == 3);
  CHECK(pix_fmt_plane_count(PLAYER_PIX_NV12) == 2);
  CHECK(pix_fmt_plane_count(PLAYER_PIX_NONE) == 0);
}

int main(void) {
  test_native_formats();
  test_formats_needing_conversion();
  test_plane_count();
  TEST_MAIN_END();
}
