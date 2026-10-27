#ifndef SECONDARY_SCALER_H
#define SECONDARY_SCALER_H
/* Secondary-GPU download path (spec 2.4). A stream decoding on a GPU that is
 * not Qt's never hands its D3D11 textures to Qt: its video processor scales
 * the decoded NV12 surface down to the cell size on that GPU, and only the
 * cell-sized NV12 image is copied to RAM, then follows the software path.
 *
 * Owned by one HwDecoder, used only on its decode (video) thread. Holds, per
 * stream, one NV12 output texture and TWO staging textures of the download
 * size (rebuilt when the size, the source size or the device changes).
 *
 * Locking (plan rule 5): the device is the plugin's pooled device, shared by
 * every player on that adapter through ONE AVHWDeviceContext. Under that
 * context's lock: VideoProcessorBlt, CopyResource into staging[cur], Flush.
 * Outside it: Map(staging[prev], READ, DO_NOT_WAIT) polled (SwitchToThread,
 * then Sleep(1); 100 ms bound), row copy, Unmap. No call waits for the GPU
 * while the lock is held, so streams on one GPU do not serialise on readback.
 * Qt's device is never used.
 *
 * Latency: each call returns the frame copied by the PREVIOUS call (its
 * pixels and properties, pts included), i.e. one frame of latency. The first
 * call after creation or a ring rebuild (size/source/device change) returns
 * AVERROR(EAGAIN) with no output: the caller skips that frame. */
#include <libavutil/frame.h>

typedef struct SecondaryScaler SecondaryScaler;

SecondaryScaler *secondary_scaler_create(void);
void secondary_scaler_destroy(SecondaryScaler *s);

/* frame: AV_PIX_FMT_D3D11 (sw_format NV12) on a pooled device. out (empty on
 * entry): NV12 in RAM, w x h (even), the previous frame's pixels and
 * properties; an untagged source gets its implied matrix (height >= 720 ->
 * BT.709, else BT.601) in out->colorspace. Returns 0, or with out empty:
 * AVERROR(EAGAIN) first frame of the ring; AVERROR(ETIMEDOUT) readback not
 * ready within 100 ms (this frame only); AVERROR(ENOSYS) not NV12;
 * AVERROR(ENOMEM); AVERROR_EXTERNAL video processor / D3D failure. */
int secondary_scaler_download(SecondaryScaler *s, const AVFrame *frame, int w, int h,
                              AVFrame *out);

/* Forget the queued frame (pending = -1, its properties released); the
 * textures stay. Call it whenever a frame of the stream does not go through
 * the scaler (full download, fallback) and on every decoder flush / packet
 * serial change, so a frame from before never comes out after a later one.
 * The next download returns AVERROR(EAGAIN) again. */
void secondary_scaler_reset(SecondaryScaler *s);

/* End of stream: emit the queued frame once (out: NV12 RAM, its properties)
 * and reset. Returns 1 with out filled, 0 when nothing is queued, or a
 * negative AVERROR with out empty (the queued frame is dropped). */
int secondary_scaler_drain(SecondaryScaler *s, AVFrame *out);

/* Test hook: the next `count` downloads fail with AVERROR(ENOMEM) before the
 * ring advances (as a real allocation failure would). Effective only in
 * PLAYER_STATIC (test) builds; a no-op in the shared library. */
void secondary_scaler_debug_fail_alloc(int count);

#endif
