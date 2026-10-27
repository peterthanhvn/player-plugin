/* Rate a described ahihi:// video stream is costed with at open. */
#include "describe_info.h"
#include "test_util.h"

static double rate(const char *json) {
  DescribeInfo *d = describe_info_parse(json);
  CHECK(d != NULL && d->count == 1);
  double fps = d ? describe_stream_rate(&d->streams[0]) : -1;
  describe_info_free(d);
  return fps;
}

#define STREAM(fields) "{\"streams\":[{\"type\":\"video\",\"codecId\":27" fields "}]}"

int main(void) {
  /* frame_rate wins (26000/2000 = 13, as the server sends it) */
  CHECK(rate(STREAM(",\"fps\":13.0,\"frame_rate\":{\"num\":26000,\"den\":2000}")) == 13.0);
  CHECK(rate(STREAM(",\"fps\":15.0,\"frame_rate\":{\"num\":30,\"den\":2}")) == 15.0);
  /* only fps */
  CHECK(rate(STREAM(",\"fps\":25.0")) == 25.0);
  CHECK(rate(STREAM(",\"fps\":12.5,\"frame_rate\":{\"num\":0,\"den\":0}")) == 12.5);
  /* nothing declared: 0 (the allocator then costs 30) */
  CHECK(rate(STREAM(",\"fps\":0.0,\"frame_rate\":{\"num\":0,\"den\":0}")) == 0.0);
  CHECK(rate(STREAM("")) == 0.0);
  /* out of range or nonsense: ignored, next source tried */
  CHECK(rate(STREAM(",\"fps\":20.0,\"frame_rate\":{\"num\":90000,\"den\":1}")) == 20.0);
  CHECK(rate(STREAM(",\"fps\":-3.0")) == 0.0);
  CHECK(rate(STREAM(",\"fps\":1000.0")) == 0.0);
  /* 50 fps is a real rate (some cameras declare it) */
  CHECK(rate(STREAM(",\"fps\":50.0,\"frame_rate\":{\"num\":100,\"den\":2}")) == 50.0);
  CHECK(describe_stream_rate(NULL) == 0.0);
  TEST_MAIN_END();
}
