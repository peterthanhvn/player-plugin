#include "test_util.h"

#include "hw_decoder.h"
#include "decode_scheduler.h"

#include <string.h>

/* Exercises context->get_format, the callback the real D3D11VA hw_decoder.c
 * installs on the AVCodecContext to negotiate/reject the hardware pixel
 * format at runtime. hw_decoder_none.c (non-Windows) never touches
 * get_format — hw_decoder_configure() just reports "not supported" and lets
 * the engine's existing AUTO-mode fallback go straight to software decode
 * (see hw_decoder_none.c) — so this scenario is Windows-only by construction. */
#ifdef _WIN32
static void test_sticky_runtime_fallback(void) {
  const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
  CHECK(codec != NULL);

  AVCodecContext *context = avcodec_alloc_context3(codec);
  CHECK(context != NULL);
  context->width = 640;
  context->height = 360;

  HwDecoder *hw = hw_decoder_create();
  CHECK(hw != NULL);
  hw_decoder_set_mode(hw, PLAYER_DECODE_MODE_AUTO);

  const double cost = 640.0 * 360.0 * 30.0 / 1000000.0;
  decode_scheduler_configure(32.0, cost);
  CHECK(hw_decoder_configure(hw, context, codec, 30.0) == 0);
  CHECK(context->get_format != NULL);

  const enum AVPixelFormat first_choices[] = {
      AV_PIX_FMT_D3D11, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  CHECK(context->get_format(context, first_choices) == AV_PIX_FMT_D3D11);

  /* This is how FFmpeg calls get_format again after hwaccel_init() rejects
   * D3D11: the failed format is absent from this invocation's local list. */
  const enum AVPixelFormat fallback_choices[] = {
      AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  CHECK(context->get_format(context, fallback_choices) == AV_PIX_FMT_YUV420P);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);

  /* A later codec reconfiguration restores the full format list. The session
   * must remain software instead of retrying D3D11 without a reservation. */
  CHECK(context->get_format(context, first_choices) == AV_PIX_FMT_YUV420P);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);

  /* Runtime fallback released the hardware admission exactly once. */
  CHECK(decode_scheduler_reserve_hardware(cost) == 1);
  decode_scheduler_release_hardware(cost);

  hw_decoder_destroy(hw);
  avcodec_free_context(&context);
}
#endif

int main(void) {
  decode_scheduler_configure(32.0, 1000.0);
  CHECK(decode_scheduler_software_weight(3840, 2160, 30.0) > 7.99);
  CHECK(decode_scheduler_software_weight(1920, 1080, 30.0) > 1.99);
  CHECK(decode_scheduler_software_weight(640, 360, 15.0) == 0.25);
  const double four_k_30 = 3840.0 * 2160.0 * 30.0 / 1000000.0;
  CHECK(decode_scheduler_reserve_hardware(four_k_30) == 1);
  CHECK(decode_scheduler_reserve_hardware(four_k_30) == 1);
  CHECK(decode_scheduler_reserve_hardware(four_k_30) == 1);
  CHECK(decode_scheduler_reserve_hardware(four_k_30) == 1);
  CHECK(decode_scheduler_reserve_hardware(four_k_30) == 0);
  decode_scheduler_release_hardware(four_k_30);
  CHECK(decode_scheduler_reserve_hardware(four_k_30) == 1);
  for (int i = 0; i < 4; ++i)
    decode_scheduler_release_hardware(four_k_30);

  HwDecoder *hw = hw_decoder_create();
  CHECK(hw != NULL);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);
  CHECK(strcmp(hw_decoder_backend_name(PLAYER_DECODE_SOFTWARE),
               "software") == 0);

  hw_decoder_set_enabled(hw, 1);
  hw_decoder_set_d3d11_device(hw, NULL);
  hw_decoder_close(hw);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);

  char reason[192];
  CHECK(hw_decoder_fallback_reason(hw, reason, sizeof(reason)) == 0);
  hw_decoder_destroy(hw);

#ifdef _WIN32
  test_sticky_runtime_fallback();
#endif
  TEST_MAIN_END();
}
