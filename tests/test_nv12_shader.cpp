// Nv12Shader: pure helpers (path choice, taps, constant-buffer packing, uv
// clamp) without a GPU, then real draws on every hardware adapter (WARP when
// there is none). Returns 77 (skipped) when no device can sample NV12.
//
// The hardware part also draws each case with the video processor and
// compares the two paths: the shader must match the CPU reference (±2/255)
// and the video processor within ±6/255.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "render/colormatrix.h"
#include "render/nv12shader.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
      ++failures;                                                            \
    }                                                                        \
  } while (0)

static const PlayerFrameColor kBt709Limited{PLAYER_MATRIX_BT709, PLAYER_RANGE_LIMITED,
                                            PLAYER_TRANSFER_SDR};

/* ---------------------------------------------------------------- pure */

static void choose_path_table() {
  using R = RenderPathSetting;
  using P = PresentPath;
  CHECK(choosePresentPath(R::Auto, 0x8086, true, PLAYER_TRANSFER_SDR) == P::Shader);
  CHECK(choosePresentPath(R::Auto, 0x10DE, true, PLAYER_TRANSFER_SDR) == P::VideoProcessor);
  CHECK(choosePresentPath(R::Auto, 0x8086, false, PLAYER_TRANSFER_SDR) == P::VideoProcessor);
  CHECK(choosePresentPath(R::Auto, 0x8086, true, PLAYER_TRANSFER_PQ) == P::VideoProcessor);
  CHECK(choosePresentPath(R::Shader, 0x10DE, true, PLAYER_TRANSFER_HLG) == P::VideoProcessor);
  CHECK(choosePresentPath(R::VideoProcessor, 0x8086, true, PLAYER_TRANSFER_SDR) ==
        P::VideoProcessor);
  CHECK(choosePresentPath(R::Shader, 0x1002, true, PLAYER_TRANSFER_SDR) == P::Shader);
  CHECK(choosePresentPath(R::Shader, 0x1002, false, PLAYER_TRANSFER_SDR) == P::VideoProcessor);
}

/* Video processor creation retry (PlaneTexture): after a failure, retry when
 * the input pool texture or the device changed, or after 1 s. */
static void vp_retry_rule() {
  VpRetry r;
  CHECK(r.shouldTry(nullptr, nullptr, 0));         /* never tried */
  int a = 0, b = 0, dev = 0, dev2 = 0;
  r.failed(&a, &dev, 1000);
  CHECK(!r.shouldTry(&a, &dev, 1000));
  CHECK(!r.shouldTry(&a, &dev, 1999));
  CHECK(r.shouldTry(&a, &dev, 2000));              /* 1 s backoff */
  r.failed(&a, &dev, 2000);
  CHECK(r.shouldTry(&b, &dev, 2001));              /* new decoder pool */
  CHECK(r.shouldTry(&a, &dev2, 2001));             /* new device */
  r.succeeded();
  CHECK(r.shouldTry(&a, &dev, 2001));              /* no failure pending */
}

static void pick_taps() {
  CHECK(pickTaps(1.0) == 1);
  CHECK(pickTaps(2.0) == 1);
  CHECK(pickTaps(2.01) == 2);
  CHECK(pickTaps(8.0) == 2);
  CHECK(pickTaps(0.25) == 1);
}

static bool closeTo(float a, double b) { return std::fabs(a - b) < 1e-6; }

static void constants_packing() {
  /* 1080p picture in a 1920x1088 decoder texture, drawn at 480x270 (4x). */
  const Nv12Constants cb =
      nv12Constants({1920, 1088}, {1920, 1080}, {}, 480, 270, kBt709Limited);
  CHECK(cb.taps == 2);
  CHECK(closeTo(cb.srcRect[0], 0.0) && closeTo(cb.srcRect[1], 0.0));
  CHECK(closeTo(cb.srcRect[2], 1.0) && closeTo(cb.srcRect[3], 1080.0 / 1088.0));
  CHECK(closeTo(cb.uvClampY[3], 1079.5 / 1088.0));  /* never reaches row 1080 */
  CHECK(closeTo(cb.uvClampC[3], 539.5 / 544.0));    /* chroma rows: 540 real */
  CHECK(closeTo(cb.uvClampY[0], 0.5 / 1920.0));
  CHECK(closeTo(cb.texel[0], 1.0 / 1920.0) && closeTo(cb.texel[1], 1.0 / 1088.0));
  /* column-major: element (row r, col c) at [c*4+r]; row 0 col 3 = R offset */
  float rows[16];
  colorMatrixRows(kBt709Limited, rows);
  CHECK(cb.yuvToRgb[3 * 4 + 0] == rows[0 * 4 + 3]);
  CHECK(cb.yuvToRgb[2 * 4 + 1] == rows[1 * 4 + 2]);
  CHECK(cb.yuvToRgb[0] == rows[0]);

  /* 1:1 → one tap; zoom crop: clamp to the crop, not the picture. */
  const Nv12Constants zoom =
      nv12Constants({64, 48}, {64, 36}, {32, 0, 32, 36}, 64, 36, kBt709Limited);
  CHECK(zoom.taps == 1);
  CHECK(closeTo(zoom.srcRect[0], 0.5) && closeTo(zoom.srcRect[2], 0.5));
  CHECK(closeTo(zoom.uvClampY[0], 32.5 / 64.0));
  CHECK(closeTo(zoom.uvClampC[0], 16.5 / 32.0));
  CHECK(closeTo(zoom.uvClampC[2], 31.5 / 32.0));

  /* Out-of-picture / empty source rects fall back to the whole picture. */
  RectLike r = nv12SourceRegion({64, 36}, {});
  CHECK(r.x == 0 && r.y == 0 && r.w == 64 && r.h == 36);
  r = nv12SourceRegion({64, 36}, {100, 100, 10, 10});
  CHECK(r.w == 64 && r.h == 36);
  r = nv12SourceRegion({64, 36}, {-4, 30, 20, 20});
  CHECK(r.x == 0 && r.y == 30 && r.w == 16 && r.h == 6);
}

/* ---------------------------------------------------------------- GPU */

struct Yuv {
  uint8_t y, u, v;
};

static void cpuRgb(const Yuv &p, const PlayerFrameColor &c, double out[3]) {
  float m[16];
  colorMatrixRows(c, m);
  const double v[4] = {p.y / 255.0, p.u / 255.0, p.v / 255.0, 1.0};
  for (int r = 0; r < 3; ++r) {
    double s = 0;
    for (int k = 0; k < 4; ++k)
      s += m[r * 4 + k] * v[k];
    out[r] = std::clamp(s, 0.0, 1.0) * 255.0;
  }
}

struct Gpu {
  ID3D11Device *dev = nullptr;
  ID3D11DeviceContext *ctx = nullptr;
  char name[128] = {};
  ~Gpu() {
    if (ctx) ctx->Release();
    if (dev) dev->Release();
  }
};

/* NV12 array texture, `slices` slices of w×h; fill(x, y, slice) gives the
 * colour of each luma pixel (chroma from the top-left pixel of each 2×2). */
template <typename F>
static ID3D11Texture2D *makeNv12(Gpu &g, int w, int h, int slices, F fill) {
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = UINT(w);
  td.Height = UINT(h);
  td.MipLevels = 1;
  td.ArraySize = UINT(slices);
  td.Format = DXGI_FORMAT_NV12;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
  ID3D11Texture2D *tex = nullptr;
  if (FAILED(g.dev->CreateTexture2D(&td, nullptr, &tex))) {
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE; /* WARP: no decoder bind */
    if (FAILED(g.dev->CreateTexture2D(&td, nullptr, &tex)))
      return nullptr;
  }
  std::vector<uint8_t> data(size_t(w) * h * 3 / 2);
  for (int s = 0; s < slices; ++s) {
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x)
        data[size_t(y) * w + x] = fill(x, y, s).y;
    uint8_t *uv = data.data() + size_t(w) * h;
    for (int y = 0; y < h / 2; ++y)
      for (int x = 0; x < w / 2; ++x) {
        const Yuv p = fill(2 * x, 2 * y, s);
        uv[size_t(y) * w + 2 * x] = p.u;
        uv[size_t(y) * w + 2 * x + 1] = p.v;
      }
    /* NV12 subresource update: the whole surface (both planes) per slice. */
    g.ctx->UpdateSubresource(tex, D3D11CalcSubresource(0, UINT(s), 1), nullptr,
                             data.data(), UINT(w), 0);
  }
  return tex;
}

struct Target {
  ID3D11Texture2D *tex = nullptr;
  ID3D11RenderTargetView *rtv = nullptr;
  ID3D11Texture2D *staging = nullptr;
  int w = 0, h = 0;
  std::vector<uint8_t> bgra;
  ~Target() {
    if (staging) staging->Release();
    if (rtv) rtv->Release();
    if (tex) tex->Release();
  }
  bool create(Gpu &g, int width, int height) {
    w = width;
    h = height;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = UINT(w);
    td.Height = UINT(h);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g.dev->CreateTexture2D(&td, nullptr, &tex)))
      return false;
    if (FAILED(g.dev->CreateRenderTargetView(tex, nullptr, &rtv)))
      return false;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(g.dev->CreateTexture2D(&td, nullptr, &staging));
  }
  void read(Gpu &g) {
    g.ctx->CopyResource(staging, tex);
    D3D11_MAPPED_SUBRESOURCE m;
    bgra.assign(size_t(w) * h * 4, 0);
    if (FAILED(g.ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m)))
      return;
    for (int y = 0; y < h; ++y)
      std::memcpy(bgra.data() + size_t(y) * w * 4,
                  static_cast<uint8_t *>(m.pData) + size_t(y) * m.RowPitch, size_t(w) * 4);
    g.ctx->Unmap(staging, 0);
  }
  /* r,g,b of pixel (x,y) */
  void rgb(int x, int y, int out[3]) const {
    const uint8_t *p = bgra.data() + (size_t(y) * w + x) * 4;
    out[0] = p[2];
    out[1] = p[1];
    out[2] = p[0];
  }
};

/* Same picture through the video processor (what PlaneTexture does today). */
static bool drawVp(Gpu &g, ID3D11Texture2D *input, unsigned slice, int picW, int picH,
                   RectLike src, Target &t) {
  ID3D11VideoDevice *vdev = nullptr;
  ID3D11VideoContext *vctx = nullptr;
  ID3D11VideoContext1 *vctx1 = nullptr;
  ID3D11VideoProcessorEnumerator *en = nullptr;
  ID3D11VideoProcessor *vp = nullptr;
  ID3D11VideoProcessorOutputView *ov = nullptr;
  ID3D11VideoProcessorInputView *iv = nullptr;
  bool ok = false;
  do {
    if (FAILED(g.dev->QueryInterface(IID_PPV_ARGS(&vdev))) ||
        FAILED(g.ctx->QueryInterface(IID_PPV_ARGS(&vctx))))
      break;
    vctx->QueryInterface(IID_PPV_ARGS(&vctx1));
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {30, 1};
    cd.OutputFrameRate = {30, 1};
    cd.InputWidth = UINT(picW);
    cd.InputHeight = UINT(picH);
    cd.OutputWidth = UINT(t.w);
    cd.OutputHeight = UINT(t.h);
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(vdev->CreateVideoProcessorEnumerator(&cd, &en)) ||
        FAILED(vdev->CreateVideoProcessor(en, 0, &vp)))
      break;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od = {};
    od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id = {};
    id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    id.Texture2D.ArraySlice = slice;
    if (FAILED(vdev->CreateVideoProcessorOutputView(t.tex, en, &od, &ov)) ||
        FAILED(vdev->CreateVideoProcessorInputView(input, en, &id, &iv)))
      break;
    const RectLike r = nv12SourceRegion({picW, picH}, src);
    const RECT sr = {r.x, r.y, r.x + r.w, r.y + r.h};
    const RECT dr = {0, 0, t.w, t.h};
    vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &dr);
    vctx->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &sr);
    vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dr);
    if (vctx1) {
      vctx1->VideoProcessorSetStreamColorSpace1(vp, 0,
                                                DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
      vctx1->VideoProcessorSetOutputColorSpace1(vp, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    } else {
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = {};
      cs.YCbCr_Matrix = 1;
      cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
      vctx->VideoProcessorSetStreamColorSpace(vp, 0, &cs);
      D3D11_VIDEO_PROCESSOR_COLOR_SPACE os = {};
      os.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
      vctx->VideoProcessorSetOutputColorSpace(vp, &os);
    }
    D3D11_VIDEO_PROCESSOR_STREAM st = {};
    st.Enable = TRUE;
    st.pInputSurface = iv;
    ok = SUCCEEDED(vctx->VideoProcessorBlt(vp, ov, 0, 1, &st));
  } while (false);
  if (iv) iv->Release();
  if (ov) ov->Release();
  if (vp) vp->Release();
  if (en) en->Release();
  if (vctx1) vctx1->Release();
  if (vctx) vctx->Release();
  if (vdev) vdev->Release();
  return ok;
}

/* Colour blocks: 4 columns × 3 rows of 16×12 pixels in the 64×36 picture. */
static const Yuv kBlocks[3][4] = {
    {{81, 90, 240}, {145, 54, 34}, {41, 240, 110}, {235, 128, 128}},
    {{16, 128, 128}, {126, 128, 128}, {170, 166, 16}, {106, 202, 222}},
    {{63, 102, 200}, {200, 80, 150}, {90, 180, 60}, {150, 140, 100}}};

static Yuv blockAt(int x, int y, int s) {
  if (s != 1)
    return {200, 60, 60};  /* other slice: a different colour */
  if (y >= 36)
    return {255, 255, 255}; /* decoder padding rows */
  return kBlocks[std::min(y / 12, 2)][std::min(x / 16, 3)];
}

static int maxDiff(const int a[3], const double b[3]) {
  int d = 0;
  for (int i = 0; i < 3; ++i)
    d = std::max(d, int(std::lround(std::fabs(a[i] - b[i]))));
  return d;
}

static void colors_match_cpu_reference(Gpu &g, Nv12Shader &sh) {
  ID3D11Texture2D *tex = makeNv12(g, 64, 48, 2, blockAt);
  CHECK(tex != nullptr);
  if (!tex) return;
  Target t;
  CHECK(t.create(g, 64, 36));
  CHECK(sh.draw(g.ctx, t.rtv, 64, 36, tex, 1, {64, 36}, {}, kBt709Limited));
  CHECK(sh.lastTaps() == 1);
  t.read(g);
  int worst = 0;
  for (int by = 0; by < 3; ++by)
    for (int bx = 0; bx < 4; ++bx) {
      double ref[3];
      cpuRgb(kBlocks[by][bx], kBt709Limited, ref);
      for (int y = by * 12 + 3; y < by * 12 + 9; ++y)
        for (int x = bx * 16 + 4; x < bx * 16 + 12; ++x) {
          int px[3];
          t.rgb(x, y, px);
          worst = std::max(worst, maxDiff(px, ref));
        }
    }
  std::printf("  shader vs CPU reference: max diff %d/255\n", worst);
  CHECK(worst <= 2);

  /* Same blocks through the video processor: the two paths agree. */
  Target v;
  if (v.create(g, 64, 36) && drawVp(g, tex, 1, 64, 36, {}, v)) {
    v.read(g);
    int vpWorst = 0;
    for (int by = 0; by < 3; ++by)
      for (int bx = 0; bx < 4; ++bx) {
        int a[3], b[3];
        t.rgb(bx * 16 + 8, by * 12 + 6, a);
        v.rgb(bx * 16 + 8, by * 12 + 6, b);
        const double bd[3] = {double(b[0]), double(b[1]), double(b[2])};
        vpWorst = std::max(vpWorst, maxDiff(a, bd));
      }
    std::printf("  shader vs video processor: max diff %d/255\n", vpWorst);
    CHECK(vpWorst <= 6);
  } else {
    std::printf("  video processor unavailable on this device: comparison skipped\n");
  }
  tex->Release();
}

static void uv_clamp_ignores_padding(Gpu &g, Nv12Shader &sh) {
  ID3D11Texture2D *tex = makeNv12(g, 64, 48, 2, blockAt);
  if (!tex) { CHECK(false); return; }
  Target t;
  CHECK(t.create(g, 16, 9));
  CHECK(sh.draw(g.ctx, t.rtv, 16, 9, tex, 1, {64, 36}, {}, kBt709Limited));
  CHECK(sh.lastTaps() == 2);
  t.read(g);
  /* The last output row samples the bottom block row only; padding (Y=255,
   * U=V=255) would make it far brighter/pinker. */
  int worst = 0;
  for (int bx = 0; bx < 4; ++bx) {
    double ref[3];
    cpuRgb(kBlocks[2][bx], kBt709Limited, ref);
    int px[3];
    t.rgb(bx * 4 + 2, 8, px);
    for (int i = 0; i < 3; ++i)
      worst = std::max(worst, int(px[i] - std::lround(ref[i])));
  }
  std::printf("  bottom row brighter than real block by at most %d/255\n", worst);
  CHECK(worst <= 2);

  /* Upscaled 2x vertically: the last row's centre is luma row 35.75, so an
   * unclamped bilinear tap would blend 25 % of padding row 36 (and chroma
   * row 18) into it. The 16x9 draw above cannot see that. */
  Target up;
  CHECK(up.create(g, 64, 72));
  CHECK(sh.draw(g.ctx, up.rtv, 64, 72, tex, 1, {64, 36}, {}, kBt709Limited));
  up.read(g);
  int upWorst = 0;
  for (int bx = 0; bx < 4; ++bx) {
    double ref[3];
    cpuRgb(kBlocks[2][bx], kBt709Limited, ref);
    int px[3];
    up.rgb(bx * 16 + 8, 71, px);
    upWorst = std::max(upWorst, maxDiff(px, ref));
  }
  std::printf("  upscaled bottom row within %d/255 of the real block\n", upWorst);
  CHECK(upWorst <= 2);
  tex->Release();
}

static void draw_unbinds_state(Gpu &g, Nv12Shader &sh) {
  ID3D11Texture2D *tex = makeNv12(g, 64, 48, 2, blockAt);
  if (!tex) { CHECK(false); return; }
  Target t;
  CHECK(t.create(g, 32, 18));
  CHECK(sh.draw(g.ctx, t.rtv, 32, 18, tex, 0, {64, 36}, {}, kBt709Limited));
  ID3D11ShaderResourceView *srv[2] = {};
  g.ctx->PSGetShaderResources(0, 2, srv);
  CHECK(srv[0] == nullptr && srv[1] == nullptr);
  ID3D11RenderTargetView *rtv = nullptr;
  ID3D11DepthStencilView *dsv = nullptr;
  g.ctx->OMGetRenderTargets(1, &rtv, &dsv);
  CHECK(rtv == nullptr && dsv == nullptr);
  ID3D11PixelShader *ps = nullptr;
  ID3D11VertexShader *vs = nullptr;
  g.ctx->PSGetShader(&ps, nullptr, nullptr);
  g.ctx->VSGetShader(&vs, nullptr, nullptr);
  CHECK(ps == nullptr && vs == nullptr);
  ID3D11SamplerState *smp = nullptr;
  g.ctx->PSGetSamplers(0, 1, &smp);
  CHECK(smp == nullptr);
  ID3D11Buffer *cb = nullptr;
  g.ctx->PSGetConstantBuffers(0, 1, &cb);
  CHECK(cb == nullptr);
  for (auto *p : srv) if (p) p->Release();
  if (rtv) rtv->Release();
  if (dsv) dsv->Release();
  if (ps) ps->Release();
  if (vs) vs->Release();
  if (smp) smp->Release();
  if (cb) cb->Release();
  tex->Release();
}

static void srv_cache_follows_texture_replacement(Gpu &g, Nv12Shader &sh) {
  const Yuv red{81, 90, 240}, blue{41, 240, 110};
  double refRed[3], refBlue[3];
  cpuRgb(red, kBt709Limited, refRed);
  cpuRgb(blue, kBt709Limited, refBlue);
  Target t;
  CHECK(t.create(g, 16, 16));
  bool allOk = true, noLeak = true;
  for (int i = 0; i < 50; ++i) {
    const Yuv want = (i % 2) ? blue : red;
    ID3D11Texture2D *tex =
        makeNv12(g, 32, 32, 4, [&](int, int, int) { return want; });
    if (!tex) { allOk = false; break; }
    allOk &= sh.draw(g.ctx, t.rtv, 16, 16, tex, unsigned(i % 4), {32, 32}, {}, kBt709Limited);
    t.read(g);
    int px[3];
    t.rgb(8, 8, px);
    allOk &= maxDiff(px, (i % 2) ? refBlue : refRed) <= 2;
    /* The cache holds one reference on the texture it draws from... */
    tex->AddRef();
    noLeak &= tex->Release() == 2;
    tex->Release();
  }
  /* ...and drops it (and its views) on forgetTexture: the last texture dies. */
  ID3D11Texture2D *last = makeNv12(g, 32, 32, 4, [&](int, int, int) { return red; });
  if (last) {
    sh.draw(g.ctx, t.rtv, 16, 16, last, 3, {32, 32}, {}, kBt709Limited);
    sh.forgetTexture();
    noLeak &= last->Release() == 0;
  }
  CHECK(allOk);
  CHECK(noLeak);
}

static void zoom_source_rect(Gpu &g, Nv12Shader &sh) {
  const Yuv red{81, 90, 240}, blue{41, 240, 110};
  ID3D11Texture2D *tex = makeNv12(g, 64, 48, 1, [&](int x, int y, int) {
    return y >= 36 ? Yuv{255, 255, 255} : (x < 32 ? red : blue);
  });
  if (!tex) { CHECK(false); return; }
  Target t;
  CHECK(t.create(g, 64, 36));
  CHECK(sh.draw(g.ctx, t.rtv, 64, 36, tex, 0, {64, 36}, {32, 0, 32, 36}, kBt709Limited));
  t.read(g);
  double ref[3];
  cpuRgb(blue, kBt709Limited, ref);
  int worst = 0;
  for (int y = 0; y < 36; ++y)
    for (int x = 0; x < 64; ++x) {
      int px[3];
      t.rgb(x, y, px);
      worst = std::max(worst, maxDiff(px, ref));
    }
  std::printf("  zoom: every pixel within %d/255 of blue\n", worst);
  CHECK(worst <= 2);
  tex->Release();
}

/* Mean absolute deviation of the green channel from its mean (output code
 * values) for a 1-px luma pattern (Y 16/235, neutral chroma) of 256x256
 * reduced to 63x63 (~4.06x: sample positions drift across the pattern, so
 * one bilinear tap beats between grey and full contrast). */
template <typename P>
static double reducedDeviation(Gpu &g, Nv12Shader &sh, int taps, P pattern) {
  const int n = 256, out = 63;
  ID3D11Texture2D *tex = makeNv12(g, n, n, 1, [&](int x, int y, int) {
    return pattern(x, y) ? Yuv{235, 128, 128} : Yuv{16, 128, 128};
  });
  if (!tex) { CHECK(false); return 0; }
  Target t;
  CHECK(t.create(g, out, out));
  sh.setTapsOverride(taps);
  CHECK(sh.draw(g.ctx, t.rtv, out, out, tex, 0, {n, n}, {}, kBt709Limited));
  CHECK(sh.lastTaps() == taps);
  sh.setTapsOverride(0);
  t.read(g);
  std::vector<int> v;
  double sum = 0;
  for (int y = 0; y < out; ++y)
    for (int x = 0; x < out; ++x) {
      int px[3];
      t.rgb(x, y, px);
      v.push_back(px[1]);
      sum += px[1];
    }
  const double mean = sum / double(v.size());
  double d = 0;
  for (int c : v) d += std::fabs(c - mean);
  tex->Release();
  return d / double(v.size());
}

/* The 2-tap filter places its samples ±1/4 OUTPUT pixel from the centre on
 * the diagonal: at ~4x that is ±1 source texel per axis, 2 texels apart. On
 * 2-px stripes (period 4 texels) of either orientation the pair lands half a
 * period apart and cancels; one tap (2x2 bilinear footprint) aliases at full
 * contrast. With the old ±1/4 SOURCE texel offset the pair was only half a
 * texel apart and barely filtered. Criterion: 2-tap deviation < 0.6 × 1-tap,
 * both orientations.
 * Not asserted, printed only: 1-px stripes and 1-px / 2-px checkerboards. At
 * ~4x the pair is a whole period apart on 1-px stripes, and a diagonal step
 * (±1, ±1) keeps checkerboard parity — blind spots of any 2-sample filter at
 * this ratio (player-sample's measured filter shares them). */
static void two_taps_filter_reduces_aliasing(Gpu &g, Nv12Shader &sh) {
  auto vertical = [](int x, int) { return ((x >> 1) & 1) != 0; };
  auto horizontal = [](int, int y) { return ((y >> 1) & 1) != 0; };
  auto fine = [](int x, int) { return (x & 1) != 0; };
  auto checker = [](int x, int y) { return ((x + y) & 1) != 0; };
  const double v1 = reducedDeviation(g, sh, 1, vertical);
  const double v2 = reducedDeviation(g, sh, 2, vertical);
  const double h1 = reducedDeviation(g, sh, 1, horizontal);
  const double h2 = reducedDeviation(g, sh, 2, horizontal);
  std::printf("  /4 mean |dev| 1 tap -> 2 taps: 2-px vertical stripes %.2f -> %.2f, "
              "2-px horizontal %.2f -> %.2f\n", v1, v2, h1, h2);
  std::printf("    (not asserted) 1-px stripes %.2f -> %.2f, 1-px checkerboard %.2f -> %.2f\n",
              reducedDeviation(g, sh, 1, fine), reducedDeviation(g, sh, 2, fine),
              reducedDeviation(g, sh, 1, checker), reducedDeviation(g, sh, 2, checker));
  CHECK(v1 > 4.0 && h1 > 4.0); /* the patterns really alias with 1 tap */
  CHECK(v2 < 0.6 * v1);
  CHECK(h2 < 0.6 * h1);
}

/* Returns false when the device cannot sample NV12 (WARP on some systems). */
static bool runGpu(Gpu &g) {
  Nv12Shader *sh = Nv12Shader::create(g.dev);
  CHECK(sh != nullptr);
  if (!sh) return true;
  ID3D11Texture2D *probe = makeNv12(g, 64, 48, 2, blockAt);
  ID3D11ShaderResourceView *view = nullptr;
  if (probe) {
    D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    vd.Format = DXGI_FORMAT_R8_UNORM;
    vd.Texture2DArray.MipLevels = 1;
    vd.Texture2DArray.ArraySize = 1;
    g.dev->CreateShaderResourceView(probe, &vd, &view);
  }
  const bool usable = view != nullptr;
  if (view) view->Release();
  if (probe) probe->Release();
  if (!usable) {
    delete sh;
    return false;
  }
  colors_match_cpu_reference(g, *sh);
  uv_clamp_ignores_padding(g, *sh);
  draw_unbinds_state(g, *sh);
  srv_cache_follows_texture_replacement(g, *sh);
  zoom_source_rect(g, *sh);
  two_taps_filter_reduces_aliasing(g, *sh);
  delete sh;
  return true;
}

static bool createOn(IDXGIAdapter1 *adapter, D3D_DRIVER_TYPE type, Gpu &g) {
  return SUCCEEDED(D3D11CreateDevice(adapter, type, nullptr,
                                     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                     D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx)) ||
         SUCCEEDED(D3D11CreateDevice(adapter, type, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &g.dev, nullptr, &g.ctx));
}

int main() {
  choose_path_table();
  pick_taps();
  vp_retry_rule();
  constants_packing();

  int tested = 0;
  IDXGIFactory1 *factory = nullptr;
  if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
      DXGI_ADAPTER_DESC1 desc;
      adapter->GetDesc1(&desc);
      if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
        Gpu g;
        if (createOn(adapter, D3D_DRIVER_TYPE_UNKNOWN, g)) {
          std::printf("adapter %u: %ls (vendor 0x%04x)\n", i, desc.Description,
                      desc.VendorId);
          if (runGpu(g)) ++tested;
          else std::printf("  NV12 views unsupported: skipped\n");
        }
      }
      adapter->Release();
    }
    factory->Release();
  }
  if (!tested) {
    Gpu g;
    if (createOn(nullptr, D3D_DRIVER_TYPE_WARP, g)) {
      std::printf("WARP\n");
      if (runGpu(g)) ++tested;
    }
  }
  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  if (!tested) {
    std::printf("SKIP: no D3D11 device can sample NV12\n");
    return 77;
  }
  std::printf("all checks passed (%d device(s))\n", tested);
  return 0;
}
