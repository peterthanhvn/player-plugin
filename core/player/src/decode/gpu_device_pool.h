#ifndef GPU_DEVICE_POOL_H
#define GPU_DEVICE_POOL_H
/* One D3D11 decode device per adapter (gpu_probe index = LUID), owned by the
 * plugin and shared by every player decoding on that adapter. Each device is
 * wrapped in ONE AVHWDeviceContext, so FFmpeg's default lock is a single mutex
 * per adapter: every immediate-context command of the download path runs
 * inside hwctx->lock/unlock of that context.
 *
 * Lock order: pool lock -> gpu_probe SRWLOCK. gpu_probe never calls into the
 * pool; never call the pool with the allocator lock held. */
#include <stdint.h>
#include <libavcodec/codec_id.h>
#include <libavcodec/defs.h>   /* AV_PROFILE_* */
#include <libavutil/buffer.h>

/* *device_ctx = av_buffer_ref of the cached context (created on first use).
 * Returns 0, or a negative AVERROR with *device_ctx = NULL (absent adapter,
 * device creation failed). A removed device (driver reset) is replaced. */
int gpu_device_pool_acquire(int adapter, AVBufferRef **device_ctx);

/* Bit a = adapter a has a DXVA decoder profile for codec/profile/bit depth,
 * an NV12 (8-bit) or P010 (10-bit) output format, and at least one decoder
 * config for this exact size. Profiles follow FFmpeg's dxva_modes table:
 * H.264 VLD_NOFGT (Constrained Baseline/Main/High), HEVC Main/Main10, VP9
 * profile 0/2, AV1 profile 0. AV_PROFILE_UNKNOWN is checked as the codec's
 * base profile for the bit depth (FFmpeg decides at get_format). Results are
 * cached per (codec, GUID class, bit depth, size class, adapter count): every
 * accepted H.264 profile shares a key, HEVC/VP9 key on the bit depth; size
 * classes are <= 1920x1088 and <= 4096x2304 (checked at the class's upper
 * bound) and larger (exact size). A miss creates at most one temporary device
 * per adapter without a pooled device: call it once per stream open, never
 * per frame. */
uint32_t gpu_device_pool_codec_mask(enum AVCodecID codec, int profile, int bit_depth,
                                    int width, int height);

/* Fills the cache for the usual camera keys (H.264 High, HEVC Main and
 * Main10, both common size classes) with one device per adapter. Returns
 * the number of keys computed (0 when all were cached). Called once by
 * hw_decoder_alloc_init. */
int gpu_device_pool_warm(void);

/* Test hook: number of D3D11 devices this module has created (pooled and
 * temporary). Not part of the public API. */
long gpu_device_pool_debug_device_creations(void);

/* Exact-size check on one device (no device creation): 1 when that device
 * decodes codec/profile/bit depth at width x height. Used when a decoder
 * opens on a pooled device chosen from the size-class mask. */
int gpu_device_pool_supports(AVBufferRef *device_ctx, enum AVCodecID codec, int profile,
                             int bit_depth, int width, int height);

/* Drops the pool's references and the codec cache. Decoders that still hold a
 * reference keep their device alive. Called by player_global_try_deinit. */
void gpu_device_pool_shutdown(void);
#endif
