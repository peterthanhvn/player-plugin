#include "test_util.h"
#include "hw_decoder.h"

#include <string.h>

static void test_default_state(void) {
  HwDecoder *hw = hw_decoder_create();
  CHECK(hw != NULL);
  CHECK(hw_decoder_backend(hw) == PLAYER_DECODE_SOFTWARE);

  char reason[16] = "dirty";
  CHECK(hw_decoder_fallback_reason(hw, reason, sizeof(reason)) == 0);
  CHECK(reason[0] == '\0');
  hw_decoder_destroy(hw);
}

static void test_backend_names(void) {
  CHECK(strcmp(hw_decoder_backend_name(PLAYER_DECODE_SOFTWARE),
               "software") == 0);
  CHECK(strcmp(hw_decoder_backend_name(PLAYER_DECODE_D3D11VA_QT),
               "d3d11va-qt") == 0);
  CHECK(strcmp(hw_decoder_backend_name(PLAYER_DECODE_D3D11VA_SHARED),
               "d3d11va-shared") == 0);
  CHECK(strcmp(hw_decoder_backend_name((PlayerDecodeBackend)999),
               "software") == 0);
}

int main(void) {
  test_default_state();
  test_backend_names();
  TEST_MAIN_END();
}
