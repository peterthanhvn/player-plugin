#pragma once

/*
 * Nv12Shader — draws one slice of a D3D11 NV12 decoder array into a BGRA
 * render target with a pixel shader (plugin/shaders/nv12_present.hlsl,
 * compiled at build time). Replaces VideoProcessorBlt where that is the
 * expensive path (Intel: the video-processing engine saturates long before
 * the 3D engine). No Qt dependency: the pure helpers below are unit-tested
 * without a GPU, the class with any D3D11 device.
 *
 * Threading / locking (plan "Quy tắc khoá"): draw() runs only on the scene
 * graph render thread, inside PlaneTexture::commitTextureOperations — where
 * VideoProcessorBlt ran — on Qt's immediate context. It takes no FFmpeg lock,
 * never Flush()es and never Map()s; it sets every pipeline state it uses and
 * unbinds every slot it bound before returning.
 */

#include "player_types.h"

#include <cstddef>
#include <cstdint>

enum class PresentPath { VideoProcessor, Shader };
enum class RenderPathSetting { Auto = 0, VideoProcessor = 1, Shader = 2 };

/* HDR transfers (PQ/HLG) → video processor (it tone maps; the shader does
 * not). A pool without D3D11_BIND_SHADER_RESOURCE → video processor. Auto →
 * shader only on Intel (0x8086), whose video-processing engine is the limit. */
PresentPath choosePresentPath(RenderPathSetting s, unsigned vendorId,
                              bool inputHasSrv, PlayerTransfer t);

/* Adaptive filter: reduction ≤ 2× → 1 bilinear tap, > 2× → 2 taps. */
int pickTaps(double scale);

/* When PlaneTexture may try to create the video processor again after a
 * failure: a different input pool texture or device, or 1 s later — so a
 * transient failure does not freeze a tile, without retrying every frame.
 * Pointers are identity only. */
class VpRetry {
public:
  static constexpr long long kBackoffMs = 1000;
  bool shouldTry(const void *input, const void *device, long long nowMs) const {
    return !m_failed || input != m_input || device != m_device ||
           nowMs - m_failedAtMs >= kBackoffMs;
  }
  void failed(const void *input, const void *device, long long nowMs) {
    m_failed = true;
    m_input = input;
    m_device = device;
    m_failedAtMs = nowMs;
  }
  void succeeded() { m_failed = false; }

private:
  bool m_failed = false;
  const void *m_input = nullptr;
  const void *m_device = nullptr;
  long long m_failedAtMs = 0;
};

struct QSizeLike {
  int w = 0, h = 0;
};
struct RectLike {
  int x = 0, y = 0, w = 0, h = 0;
};

/* Constant buffer b0 of nv12_present.hlsl, byte for byte. */
struct Nv12Constants {
  float yuvToRgb[16]; /* column-major (HLSL default packing): mul(M, (Y,U,V,1)) */
  float srcRect[4];   /* uv x, y, w, h */
  float uvClampY[4];  /* min.x, min.y, max.x, max.y */
  float uvClampC[4];
  float texel[2];     /* 1/width, 1/height of the luma texture */
  int32_t taps;
  int32_t pad;
};
static_assert(offsetof(Nv12Constants, yuvToRgb) == 0, "cbuffer layout");
static_assert(offsetof(Nv12Constants, srcRect) == 64, "cbuffer layout");
static_assert(offsetof(Nv12Constants, uvClampY) == 80, "cbuffer layout");
static_assert(offsetof(Nv12Constants, uvClampC) == 96, "cbuffer layout");
static_assert(offsetof(Nv12Constants, texel) == 112, "cbuffer layout");
static_assert(offsetof(Nv12Constants, taps) == 120, "cbuffer layout");
static_assert(sizeof(Nv12Constants) == 128, "cbuffer size (multiple of 16)");

/* The region actually sampled: `src` clipped to the picture; empty `src` or
 * an empty intersection → the whole picture. */
RectLike nv12SourceRegion(QSizeLike picture, RectLike src);

/* Fills the constant buffer for drawing `src` of `picture` (both in luma
 * pixels; the picture lies at the texture origin, the rest of the texture is
 * decoder padding) into an out_w×out_h target. Every sample is clamped half a
 * texel inside the sampled region, luma and chroma separately, so the linear
 * filter never reads padding or pixels outside a zoom crop. */
Nv12Constants nv12Constants(QSizeLike texture, QSizeLike picture, RectLike src,
                            int outW, int outH, const PlayerFrameColor &color);

#ifdef _WIN32
/* Forward declarations only: this header reaches Qt translation units through
 * planetexture.h, which must not see <windows.h> (min/max macros). */
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11Texture2D;
struct ID3D11VertexShader;
struct ID3D11PixelShader;
struct ID3D11SamplerState;
struct ID3D11Buffer;
struct ID3D11ShaderResourceView;

class Nv12Shader {
public:
  static constexpr unsigned kMaxSlices = 64; /* decoder arrays are smaller */

  /* nullptr (and a log line) when a device object cannot be created. */
  static Nv12Shader *create(ID3D11Device *dev);
  ~Nv12Shader();
  Nv12Shader(const Nv12Shader &) = delete;
  Nv12Shader &operator=(const Nv12Shader &) = delete;

  /* Draws slice `slice` of `input` (NV12 Texture2DArray with
   * D3D11_BIND_SHADER_RESOURCE) into `rtv` (w×h). `src`: source region in
   * pixels (empty = whole picture); `picture`: real picture size (≤ texture).
   * false → nothing was drawn and lastError() says why; the caller falls back
   * to the video processor. */
  bool draw(ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv, int w, int h,
            ID3D11Texture2D *input, unsigned slice, QSizeLike picture,
            RectLike src, const PlayerFrameColor &color);
  int lastTaps() const { return m_lastTaps; }
  /* 0 = adaptive (pickTaps), 1 or 2 = forced. Diagnostics and tests. */
  void setTapsOverride(int taps) { m_tapsOverride = (taps == 1 || taps == 2) ? taps : 0; }
  const char *lastError() const { return m_error; }
  ID3D11Device *device() const { return m_device; }

  /* Releases every cached view and the reference on the cached texture. */
  void forgetTexture();

private:
  Nv12Shader() = default;
  bool fail(const char *what, long hr);

  ID3D11Device *m_device = nullptr; /* referenced */
  ID3D11VertexShader *m_vs = nullptr;
  ID3D11PixelShader *m_ps = nullptr;
  ID3D11SamplerState *m_sampler = nullptr;
  ID3D11Buffer *m_cb = nullptr;
  /* Per-slice views of one texture. The texture itself is AddRef'd while
   * cached, so its address cannot be reused by a new decoder pool (no ABA). */
  ID3D11Texture2D *m_texture = nullptr;
  ID3D11ShaderResourceView *m_srvY[kMaxSlices] = {};
  ID3D11ShaderResourceView *m_srvC[kMaxSlices] = {};
  int m_lastTaps = 0;
  int m_tapsOverride = 0;
  char m_error[160] = {};
};
#endif
