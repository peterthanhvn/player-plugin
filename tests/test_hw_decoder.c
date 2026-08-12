#include "test_util.h"

#include "hw_decoder.h"
#include "decode_scheduler.h"

#include <string.h>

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
  TEST_MAIN_END();
}
