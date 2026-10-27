#ifndef PLAYER_CORE_HW_DECODER_H
#define PLAYER_CORE_HW_DECODER_H

#include <stddef.h>
#include <stdint.h>

#include <libavcodec/avcodec.h>

#include "player.h"

typedef struct HwDecoder HwDecoder;

HwDecoder *hw_decoder_create(void);
void hw_decoder_destroy(HwDecoder *hw);

void hw_decoder_set_enabled(HwDecoder *hw, int enabled);
void hw_decoder_set_mode(HwDecoder *hw, PlayerDecodeMode mode);
/* Qt's D3D11 device (NULL = none); its adapter is the allocator's first
 * choice (hw_decoder_qt_adapter). */
void hw_decoder_set_d3d11_device(HwDecoder *hw, void *device);
/* Adapter of Qt's device, -1 when there is none. */
int hw_decoder_qt_adapter(HwDecoder *hw);

/* Secondary readback ring (frames come out one call late):
 * - hw_decoder_flush: the decoder was flushed (seek, GOP jump); the queued
 *   frame is discarded. Called wherever decoder.c flushes the codec, except
 *   at EOF (see hw_decoder_drain).
 * - hw_decoder_set_serial: packet serial of the frame about to be resolved;
 *   a change discards the queued frame (never emitted with another serial).
 * - hw_decoder_drain: end of stream; *resolved = the queued frame, once.
 *   Returns 1, 0 when nothing is queued, or a negative AVERROR. */
void hw_decoder_flush(HwDecoder *hw);
void hw_decoder_set_serial(HwDecoder *hw, int serial);
int hw_decoder_drain(HwDecoder *hw, AVFrame **resolved);

/* Attach the best available D3D11VA device to a codec context that was
 * prepared by player_stream.c. The production core remains responsible for
 * codec options and avcodec_open2(). */
/* Placement (open-time GPU allocator, gpu_allocator.h): the session is
 * costed from the context size and the stream rate, then placed on Qt's
 * adapter (Qt's device), another adapter (its pooled device,
 * d3d11va-shared) or the CPU (returns 0 with no device; the fallback reason
 * is the allocator's). HARDWARE_ONLY with no candidate: AVERROR(ENOSPC).
 * The placement is released by hw_decoder_close / the next configure / a
 * get_format rejection. */
int hw_decoder_configure(HwDecoder *hw, AVCodecContext *avctx,
                         const AVCodec *codec);
/* Source rate for the next configure: fps <= 0 or > 240 is costed at 30;
 * max_render_fps caps the render term on Qt's adapter (<= 0 -> 30). */
void hw_decoder_set_stream_rate(HwDecoder *hw, double fps, int max_render_fps);
/* Source URL for the next configure's placement line (copied; NULL = none). */
void hw_decoder_set_url(HwDecoder *hw, const char *url);
/* Test hook (PLAYER_STATIC only; "" elsewhere): reason text of the current
 * placement ("qt", "headroom", "fallback cpu (...)"). fallbackReason /
 * hw_decoder_fallback_reason carry it to the host. */
const char *hw_decoder_debug_alloc_reason(HwDecoder *hw);
/* Hands the enumerated adapters to the allocator (capacity file loaded once,
 * one "[gpu-alloc] adapter=N ..." line each). Idempotent; adapters that
 * appear later are added at the next configure. */
void hw_decoder_alloc_init(void);
/* Full runtime deinit (no player left): clears the allocator. Adapter
 * indexes may change after gpu_probe_shutdown, so the next configure adds
 * every adapter again. */
void hw_decoder_alloc_shutdown(void);
/* Test hooks (PLAYER_STATIC only; no-ops elsewhere): reset the allocator and
 * re-add every adapter; the cost of hw's current ticket. */
void hw_decoder_debug_alloc_reinit(void);
double hw_decoder_debug_ticket_cost(HwDecoder *hw);
/* Test hook (PLAYER_STATIC only): the codec mask the next configures get from
 * the device pool (bit i = adapter i decodes the stream); < 0 restores the
 * real query. */
void hw_decoder_debug_pool_mask(long long mask);
/* A session whose shared device was lost (hw_decoder_device_error) keeps the
 * reason "d3d11va-shared device lost on adapter N; software decode". */
void hw_decoder_close(HwDecoder *hw);
/* Saturated guard (spec 5.5): the running GPU session's adapter accepts no
 * new stream until a stream on it closes. Logs
 * "[gpu-alloc] adapter=N saturated (url)" and returns 1 on the transition;
 * 0 when already flagged or there is no GPU placement. The stream is not
 * moved. */
int hw_decoder_mark_saturated(HwDecoder *hw, const char *url);
/* Measured source rate of the running GPU session (live stream, arrival
 * rate): its allocator cost becomes width x height x fps, the render cost
 * min(fps, max render fps). Logs "[gpu-alloc] reprice ..." and the summary.
 * 1 when repriced; 0 when there is no GPU placement or fps is invalid. The
 * stream is not moved. */
int hw_decoder_reprice(HwDecoder *hw, double fps, int width, int height, const char *url);
/* Rate the session was costed with at open (declared, or 30 by default). */
double hw_decoder_costed_fps(HwDecoder *hw);
/* Test hook (PLAYER_STATIC only): interval between re-admission attempts of
 * an excluded adapter (spec 5.7); < 0 restores GPU_READMIT_INTERVAL_MS. Also
 * reschedules the pending attempts from now. */
void hw_decoder_debug_readmit_interval(int ms);
/* Test hook (PLAYER_STATIC only): called by the re-admission probe right
 * after its pooled acquire succeeded or failed, outside every lock. */
void hw_decoder_debug_readmit_probe_hook(void (*hook)(int adapter));
/* Adapter of the running GPU session, -1 when software. */
int hw_decoder_adapter(HwDecoder *hw);

/* GPU frame -> what the output path consumes. Qt-device NV12: unchanged
 * (*native_nv12 = 1, zero copy), only when the frame really is on Qt's
 * device (else AVERROR(EINVAL), logged once). Secondary-GPU (d3d11va-shared)
 * frames are scaled on that GPU to download_w x download_h
 * (output_scaler_download_size) and downloaded as NV12, one frame late:
 * AVERROR(EAGAIN) = nothing to show for this frame (first frame of the
 * readback ring). Download size 0 or >= the source, a P010 pool or a video
 * processor failure: full-size download. */
int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame,
                             AVFrame **resolved, int *native_nv12,
                             int download_w, int download_h);

/* 1 when this d3d11va-shared session failed a download outright (scaler and
 * full transfer both failed: device lost / removed). Sticky until the session
 * ends; resolve keeps failing meanwhile. The latch excludes the adapter from
 * placement ("[gpu-alloc] adapter=N excluded (device lost)") until it is
 * re-admitted; the video thread drops such frames and moves the stream to
 * software (player_fallback_to_software). Always 0 for Qt-device sessions.
 * Video thread only. */
int hw_decoder_device_error(HwDecoder *hw);
/* Decode step failed (avcodec_send_packet / avcodec_receive_frame error other
 * than EAGAIN/EOF): on a d3d11va-shared session, ask the device whether it
 * was removed (GetDeviceRemovedReason; called only on failures). Removed ->
 * latch device_error (logged once) and return 1; the caller drops the packet
 * and returns "no frame" (the thread keeps running). Returns
 * the latched state otherwise; always 0 for Qt-device and software sessions.
 * Video thread only. */
int hw_decoder_check_device_lost(HwDecoder *hw);

PlayerDecodeBackend hw_decoder_backend(HwDecoder *hw);
const char *hw_decoder_backend_name(PlayerDecodeBackend backend);
size_t hw_decoder_fallback_reason(HwDecoder *hw, char *buffer,
                                  size_t buffer_size);

/* 1 when the current Qt-device decoder pool carries D3D11_BIND_SHADER_RESOURCE
 * (the plugin can sample its slices with Nv12Shader), else 0. For logs and
 * diagnostics; the render side reads the texture's BindFlags itself. */
int hw_decoder_pool_has_srv(HwDecoder *hw);

/* Test hook (not exported): make the shader-resource pool creation fail as a
 * driver refusal would, to exercise the decoder-only retry. */
void hw_decoder_debug_refuse_srv_pool(int refuse);

/* Test hook: make Qt-device setup fail. Compiled into every build (not
 * declared in player.h, so not part of the public API); only tests call it. */
void hw_decoder_debug_fail_qt_device(int fail);

/* Test hook: every d3d11va-shared download fails (the secondary scaler with
 * AVERROR_EXTERNAL, then the full transfer), as on a removed device (TDR).
 * Qt-device sessions are not affected. Not part of the public API.
 * Effective only in PLAYER_STATIC (test) builds; a no-op in the library. */
void hw_decoder_debug_fail_shared_transfer(int fail);

/* Test hook (PLAYER_STATIC builds only; a no-op elsewhere): on d3d11va-shared
 * sessions the decode step fails (send_packet errors, no frame comes out) and
 * the device reports itself removed, as on a TDR before any frame. Qt-device
 * sessions are not affected. hw_decoder_debug_decode_failing: 1 while armed
 * and hw is a d3d11va-shared session (decoder.c, PLAYER_STATIC only). */
void hw_decoder_debug_fail_shared_decode(int fail);
int hw_decoder_debug_decode_failing(HwDecoder *hw);

#endif
