/* Non-Windows stand-in for hw_decoder.c.
 *
 * D3D11VA hardware decode is a Windows-only FFmpeg hwaccel (see hw_decoder.c,
 * which links libavutil/hwcontext_d3d11va.h and the D3D11/D3D10.1 COM APIs
 * directly — none of which exist on Linux/macOS). This implementation keeps
 * the exact hw_decoder.h contract so player_stream.c/player_video.c/player.c
 * need no platform branching, but every call reports "not supported" and the
 * engine falls back to software decode — the same path Windows itself takes
 * whenever a codec/GPU lacks D3D11VA support (see player_stream.c: a
 * hw_decoder_configure() failure in AUTO mode logs a warning and continues
 * without hwaccel; only HARDWARE_ONLY mode surfaces it as a real failure,
 * which is correct here too since hardware decode genuinely isn't available).
 *
 * No adapter is ever reported, so the allocator never places a stream on a
 * GPU. */

#include "hw_decoder.h"
#include "player_private.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <libavutil/error.h>

#define HW_REASON_SIZE 192

struct HwDecoder {
  PlayerDecodeMode mode;
  char reason[HW_REASON_SIZE]; /* empty unless configure() actually ran and rejected */
};

HwDecoder *hw_decoder_create(void) {
  return calloc(1, sizeof(HwDecoder));
}

void hw_decoder_destroy(HwDecoder *hw) {
  free(hw);
}

void hw_decoder_set_enabled(HwDecoder *hw, int enabled) {
  if (hw)
    hw->mode = enabled ? PLAYER_DECODE_MODE_AUTO : PLAYER_DECODE_MODE_SOFTWARE_ONLY;
}

void hw_decoder_set_mode(HwDecoder *hw, PlayerDecodeMode mode) {
  if (hw) hw->mode = mode;
}

void hw_decoder_set_d3d11_device(HwDecoder *hw, void *device) {
  (void)hw;
  (void)device;
}

int hw_decoder_configure(HwDecoder *hw, AVCodecContext *avctx,
                         const AVCodec *codec) {
  (void)avctx;
  (void)codec;
  if (!hw)
    return AVERROR(EINVAL);
  hw->reason[0] = '\0';
  if (hw->mode == PLAYER_DECODE_MODE_HARDWARE_ONLY) {
    strncpy(hw->reason, "hardware decode not available on this platform",
            sizeof(hw->reason) - 1);
    return AVERROR(ENOTSUP);
  }
  return 0; /* AUTO / SOFTWARE_ONLY: caller proceeds with software decode. */
}

void hw_decoder_close(HwDecoder *hw) {
  (void)hw;
}

void hw_decoder_set_stream_rate(HwDecoder *hw, double fps, int max_render_fps) {
  (void)hw; (void)fps; (void)max_render_fps;
}
const char *hw_decoder_debug_alloc_reason(HwDecoder *hw) {
  (void)hw;
  return "";
}
void hw_decoder_alloc_init(void) {}
void hw_decoder_alloc_shutdown(void) {}
void hw_decoder_debug_alloc_reinit(void) {}
double hw_decoder_debug_ticket_cost(HwDecoder *hw) { (void)hw; return 0; }
void hw_decoder_debug_pool_mask(long long mask) { (void)mask; }
void hw_decoder_set_url(HwDecoder *hw, const char *url) { (void)hw; (void)url; }

int hw_decoder_qt_adapter(HwDecoder *hw) {
  (void)hw;
  return -1;
}

void hw_decoder_debug_fail_qt_device(int fail) { (void)fail; }
void hw_decoder_debug_fail_shared_transfer(int fail) { (void)fail; }
int hw_decoder_device_error(HwDecoder *hw) { (void)hw; return 0; }
int hw_decoder_mark_saturated(HwDecoder *hw, const char *url) { (void)hw; (void)url; return 0; }
int hw_decoder_reprice(HwDecoder *hw, double fps, int width, int height, const char *url) {
  (void)hw; (void)fps; (void)width; (void)height; (void)url; return 0;
}
double hw_decoder_costed_fps(HwDecoder *hw) { (void)hw; return 0; }
void hw_decoder_debug_readmit_interval(int ms) { (void)ms; }
void hw_decoder_debug_readmit_probe_hook(void (*hook)(int adapter)) { (void)hook; }
int hw_decoder_check_device_lost(HwDecoder *hw) { (void)hw; return 0; }
void hw_decoder_debug_fail_shared_decode(int fail) { (void)fail; }
int hw_decoder_debug_decode_failing(HwDecoder *hw) { (void)hw; return 0; }

void hw_decoder_flush(HwDecoder *hw) { (void)hw; }
void hw_decoder_set_serial(HwDecoder *hw, int serial) { (void)hw; (void)serial; }
int hw_decoder_drain(HwDecoder *hw, AVFrame **resolved) {
  (void)hw; (void)resolved;
  return 0;
}

int hw_decoder_adapter(HwDecoder *hw) {
  (void)hw;
  return -1;
}

int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame,
                             AVFrame **resolved, int *native_nv12,
                             int download_w, int download_h) {
  (void)hw;
  (void)download_w;
  (void)download_h;
  if (!frame || !resolved || !native_nv12)
    return AVERROR(EINVAL);
  *resolved = frame;
  *native_nv12 = 0;
  return 0;
}

PlayerDecodeBackend hw_decoder_backend(HwDecoder *hw) {
  (void)hw;
  return PLAYER_DECODE_SOFTWARE;
}

const char *hw_decoder_backend_name(PlayerDecodeBackend backend) {
  (void)backend;
  return "software";
}

int hw_decoder_pool_has_srv(HwDecoder *hw) {
  (void)hw;
  return 0;
}

void hw_decoder_debug_refuse_srv_pool(int refuse) { (void)refuse; }

size_t hw_decoder_fallback_reason(HwDecoder *hw, char *buffer,
                                  size_t buffer_size) {
  if (!buffer || buffer_size == 0)
    return 0;
  buffer[0] = '\0';
  if (!hw)
    return 0;
  size_t length = strlen(hw->reason);
  if (length >= buffer_size)
    length = buffer_size - 1;
  memcpy(buffer, hw->reason, length);
  buffer[length] = '\0';
  return length;
}

/* config.hwaccel stays unset: "d3d11va" is the only value hw_decoder.c
 * stores there, and it has no meaning on this platform. */
void player_set_hardware_decode(Player *player, int enabled) {
  if (!player)
    return;
  player->config.decode_mode = enabled ? PLAYER_DECODE_MODE_AUTO
                                       : PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  hw_decoder_set_enabled(player->hw_decoder, enabled);
}

void player_set_decode_mode(Player *player, PlayerDecodeMode mode) {
  if (!player || mode < PLAYER_DECODE_MODE_AUTO ||
      mode > PLAYER_DECODE_MODE_SOFTWARE_ONLY) return;
  player->config.decode_mode = mode;
  hw_decoder_set_mode(player->hw_decoder, mode);
}

void player_set_max_render_fps(Player *player, int fps) {
  if (player)
    player->config.max_render_fps = fps > 0 ? (fps > 240 ? 240 : fps) : 30;
}

void player_set_d3d11_device(Player *player, void *device) {
  (void)player;
  (void)device;
}

void player_set_performance_log(Player *player, int enabled) {
  if (player)
    player->performance_log = enabled != 0;
}

PlayerDecodeBackend player_get_decode_backend(Player *player) {
  return player ? hw_decoder_backend(player->hw_decoder)
                : PLAYER_DECODE_SOFTWARE;
}

int player_is_hardware_decode_active(Player *player) {
  return player_get_decode_backend(player) != PLAYER_DECODE_SOFTWARE;
}

const char *player_decode_backend_name(PlayerDecodeBackend backend) {
  return hw_decoder_backend_name(backend);
}

size_t player_get_fallback_reason(Player *player, char *buffer,
                                  size_t buffer_size) {
  return hw_decoder_fallback_reason(player ? player->hw_decoder : NULL,
                                    buffer, buffer_size);
}
