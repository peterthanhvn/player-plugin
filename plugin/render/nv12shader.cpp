#include "render/nv12shader.h"

#include "render/colormatrix.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

PresentPath choosePresentPath(RenderPathSetting s, unsigned vendorId,
                              bool inputHasSrv, PlayerTransfer t) {
  if (t == PLAYER_TRANSFER_PQ || t == PLAYER_TRANSFER_HLG)
    return PresentPath::VideoProcessor;
  if (!inputHasSrv)
    return PresentPath::VideoProcessor;
  switch (s) {
  case RenderPathSetting::Shader:
    return PresentPath::Shader;
  case RenderPathSetting::VideoProcessor:
    return PresentPath::VideoProcessor;
  default:
    return vendorId == 0x8086 ? PresentPath::Shader : PresentPath::VideoProcessor;
  }
}

int pickTaps(double scale) { return scale > 2.0 ? 2 : 1; }

RectLike nv12SourceRegion(QSizeLike picture, RectLike src) {
  const RectLike whole{0, 0, picture.w, picture.h};
  if (src.w <= 0 || src.h <= 0)
    return whole;
  const int x0 = (std::max)(src.x, 0), y0 = (std::max)(src.y, 0);
  const int x1 = (std::min)(src.x + src.w, picture.w);
  const int y1 = (std::min)(src.y + src.h, picture.h);
  if (x1 <= x0 || y1 <= y0)
    return whole;
  return RectLike{x0, y0, x1 - x0, y1 - y0};
}

Nv12Constants nv12Constants(QSizeLike texture, QSizeLike picture, RectLike src,
                            int outW, int outH, const PlayerFrameColor &color) {
  Nv12Constants cb;
  std::memset(&cb, 0, sizeof(cb));

  /* colorMatrixRows is row-major; HLSL's default column_major packing stores
   * the matrix column by column, i.e. the transpose. */
  float rows[16];
  colorMatrixRows(color, rows);
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c)
      cb.yuvToRgb[c * 4 + r] = rows[r * 4 + c];

  const RectLike region = nv12SourceRegion(picture, src);
  const double tw = texture.w, th = texture.h;
  cb.srcRect[0] = float(region.x / tw);
  cb.srcRect[1] = float(region.y / th);
  cb.srcRect[2] = float(region.w / tw);
  cb.srcRect[3] = float(region.h / th);

  /* Texel centres of the first and last sampled pixel: the bilinear
   * footprint then never leaves the region. */
  cb.uvClampY[0] = float((region.x + 0.5) / tw);
  cb.uvClampY[1] = float((region.y + 0.5) / th);
  cb.uvClampY[2] = float((region.x + region.w - 0.5) / tw);
  cb.uvClampY[3] = float((region.y + region.h - 0.5) / th);
  /* Chroma is half size (NV12 textures have even dimensions); a region with
   * an odd edge still owns the chroma sample that covers it. */
  const double cw = tw / 2.0, ch = th / 2.0;
  const int cx0 = region.x / 2, cy0 = region.y / 2;
  const int cx1 = (region.x + region.w + 1) / 2, cy1 = (region.y + region.h + 1) / 2;
  cb.uvClampC[0] = float((cx0 + 0.5) / cw);
  cb.uvClampC[1] = float((cy0 + 0.5) / ch);
  cb.uvClampC[2] = float((cx1 - 0.5) / cw);
  cb.uvClampC[3] = float((cy1 - 0.5) / ch);

  cb.texel[0] = float(1.0 / tw);
  cb.texel[1] = float(1.0 / th);
  const double sx = outW > 0 ? double(region.w) / outW : 1.0;
  const double sy = outH > 0 ? double(region.h) / outH : 1.0;
  cb.taps = pickTaps((std::max)(sx, sy));
  return cb;
}

#ifdef _WIN32
#include <d3d11.h>

#include "nv12_present_ps.h"
#include "nv12_present_vs.h"

#include "player.h"

namespace {
template <typename T> void releaseAndNull(T *&p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}
} // namespace

bool Nv12Shader::fail(const char *what, long hr) {
  std::snprintf(m_error, sizeof(m_error), "%s (hr=0x%08lx)", what,
                (unsigned long)hr);
  return false;
}

Nv12Shader *Nv12Shader::create(ID3D11Device *dev) {
  if (!dev)
    return nullptr;
  Nv12Shader *s = new Nv12Shader();
  s->m_device = dev;
  dev->AddRef();
  const char *what = "vertex shader";
  HRESULT hr = dev->CreateVertexShader(g_nv12_present_vs, sizeof(g_nv12_present_vs),
                                       nullptr, &s->m_vs);
  if (SUCCEEDED(hr)) {
    what = "pixel shader";
    hr = dev->CreatePixelShader(g_nv12_present_ps, sizeof(g_nv12_present_ps),
                                nullptr, &s->m_ps);
  }
  if (SUCCEEDED(hr)) {
    what = "sampler";
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    hr = dev->CreateSamplerState(&sd, &s->m_sampler);
  }
  if (SUCCEEDED(hr)) {
    /* DEFAULT + UpdateSubresource: no Map on Qt's immediate context. */
    what = "constant buffer";
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(Nv12Constants);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    hr = dev->CreateBuffer(&bd, nullptr, &s->m_cb);
  }
  if (FAILED(hr)) {
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "render",
                          "[RENDER] NV12 shader unavailable: %s failed hr=0x%08lx",
                          what, (unsigned long)hr);
    delete s;
    return nullptr;
  }
  return s;
}

Nv12Shader::~Nv12Shader() {
  forgetTexture();
  releaseAndNull(m_cb);
  releaseAndNull(m_sampler);
  releaseAndNull(m_ps);
  releaseAndNull(m_vs);
  releaseAndNull(m_device);
}

void Nv12Shader::forgetTexture() {
  for (unsigned i = 0; i < kMaxSlices; ++i) {
    releaseAndNull(m_srvY[i]);
    releaseAndNull(m_srvC[i]);
  }
  releaseAndNull(m_texture);
}

bool Nv12Shader::draw(ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv,
                      int w, int h, ID3D11Texture2D *input, unsigned slice,
                      QSizeLike picture, RectLike src,
                      const PlayerFrameColor &color) {
  if (!ctx || !rtv || !input || w <= 0 || h <= 0)
    return fail("invalid draw arguments", E_INVALIDARG);

  D3D11_TEXTURE2D_DESC td;
  input->GetDesc(&td);
  if (td.Format != DXGI_FORMAT_NV12)
    return fail("input is not NV12", E_INVALIDARG);
  if (!(td.BindFlags & D3D11_BIND_SHADER_RESOURCE))
    return fail("input lacks D3D11_BIND_SHADER_RESOURCE", E_INVALIDARG);
  if (slice >= td.ArraySize || slice >= kMaxSlices)
    return fail("slice outside the view cache", E_INVALIDARG);
  ID3D11Device *inputDevice = nullptr;
  input->GetDevice(&inputDevice);
  const bool sameDevice = inputDevice == m_device;
  if (inputDevice)
    inputDevice->Release();
  if (!sameDevice)
    return fail("input belongs to another device", E_INVALIDARG);
  if (picture.w <= 0 || picture.h <= 0 || picture.w > int(td.Width) ||
      picture.h > int(td.Height))
    picture = QSizeLike{int(td.Width), int(td.Height)};

  /* A different texture (new decoder pool after renegotiation): every cached
   * view belongs to the old one. The cached texture is referenced, so a new
   * pool can never reuse its address while views of it are cached. */
  if (input != m_texture) {
    forgetTexture();
    m_texture = input;
    m_texture->AddRef();
  }
  if (!m_srvY[slice]) {
    /* One view per slice: a view over the whole NV12 decoder array is refused
     * (E_INVALIDARG) on both measured GPUs; ArraySize 1 works. */
    D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    vd.Texture2DArray.MipLevels = 1;
    vd.Texture2DArray.FirstArraySlice = slice;
    vd.Texture2DArray.ArraySize = 1;
    vd.Format = DXGI_FORMAT_R8_UNORM;
    HRESULT hr = m_device->CreateShaderResourceView(input, &vd, &m_srvY[slice]);
    if (FAILED(hr))
      return fail("luma shader resource view", hr);
    vd.Format = DXGI_FORMAT_R8G8_UNORM;
    hr = m_device->CreateShaderResourceView(input, &vd, &m_srvC[slice]);
    if (FAILED(hr)) {
      releaseAndNull(m_srvY[slice]);
      return fail("chroma shader resource view", hr);
    }
  }

  Nv12Constants cb =
      nv12Constants(QSizeLike{int(td.Width), int(td.Height)}, picture, src, w, h, color);
  if (m_tapsOverride)
    cb.taps = m_tapsOverride;
  ctx->UpdateSubresource(m_cb, 0, nullptr, &cb, 0, 0);

  /* Every state the draw depends on is set here: nothing QRhi left behind is
   * assumed (plan rule 3). NULL rasterizer/blend/depth = D3D11 defaults:
   * solid, cull back (the full-screen triangle is clockwise = front), no
   * scissor, no blending; no depth buffer is bound. */
  const D3D11_VIEWPORT viewport = {0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
  ctx->OMSetRenderTargets(1, &rtv, nullptr);
  ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  ctx->OMSetDepthStencilState(nullptr, 0);
  ctx->RSSetState(nullptr);
  ctx->RSSetViewports(1, &viewport);
  ctx->IASetInputLayout(nullptr);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->VSSetShader(m_vs, nullptr, 0);
  ctx->HSSetShader(nullptr, nullptr, 0);
  ctx->DSSetShader(nullptr, nullptr, 0);
  ctx->GSSetShader(nullptr, nullptr, 0);
  ctx->PSSetShader(m_ps, nullptr, 0);
  ID3D11ShaderResourceView *srvs[2] = {m_srvY[slice], m_srvC[slice]};
  ctx->PSSetShaderResources(0, 2, srvs);
  ctx->PSSetSamplers(0, 1, &m_sampler);
  ctx->PSSetConstantBuffers(0, 1, &m_cb);
  ctx->Draw(3, 0);

  /* Unbind everything bound above: the decoder writes the slice next, QRhi
   * samples the render target as a texture. QRhi re-binds its whole pipeline
   * (shaders, IA, OM, RS, viewport, SRB) when it executes its command buffer,
   * so no save/restore is needed. */
  ID3D11ShaderResourceView *noSrv[2] = {nullptr, nullptr};
  ID3D11SamplerState *noSampler = nullptr;
  ID3D11Buffer *noBuffer = nullptr;
  ctx->PSSetShaderResources(0, 2, noSrv);
  ctx->PSSetSamplers(0, 1, &noSampler);
  ctx->PSSetConstantBuffers(0, 1, &noBuffer);
  ctx->VSSetShader(nullptr, nullptr, 0);
  ctx->PSSetShader(nullptr, nullptr, 0);
  ctx->OMSetRenderTargets(0, nullptr, nullptr);

  m_lastTaps = cb.taps;
  m_error[0] = '\0';
  return true;
}
#endif
