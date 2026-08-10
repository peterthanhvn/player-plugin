#include "test_util.h"

#include "hw_decoder.h"

#include <string.h>

int main(void) {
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
