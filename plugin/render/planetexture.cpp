#include "render/planetexture.h"

#include <QDateTime>

#include "player.h"
#include "render/nv12shader.h"

#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <d3d11_1.h>
#include <dxgi.h>
#endif

namespace {
enum RenderError : uint32_t {
  InvalidPlane       = 1u << 0,
  InvalidNativeFrame = 1u << 1,
  MissingDevice      = 1u << 2,
  VideoDeviceQuery   = 1u << 3,
  VideoContextQuery  = 1u << 4,
  EnumeratorCreate   = 1u << 5,
  ProcessorCreate    = 1u << 6,
  OutputCreate       = 1u << 7,
  OutputViewCreate   = 1u << 8,
  RhiWrapCreate      = 1u << 9,
  InputViewCreate    = 1u << 10,
  ProcessorBlt       = 1u << 11,
  RhiTextureCreate   = 1u << 12,
};

bool logOnce(uint32_t &mask, uint32_t bit) {
  if (mask & bit)
    return false;
  mask |= bit;
  return true;
}

#ifdef _WIN32
/* Without a stream colour space the video processor assumes BT.601, so a
 * BT.709 source came out with shifted colours. Output is always RGB full range
 * BT.709/sRGB: bgra.frag samples the texture as-is. HDR (PQ/HLG) frames get the
 * G22 space of their primaries — only matrix and range are described here. */
void applyVideoColorSpace(ID3D11VideoContext *context,
                          ID3D11VideoContext1 *context1,
                          ID3D11VideoProcessor *processor,
                          const PlayerFrameColor &color) {
  const bool full = color.range == PLAYER_RANGE_FULL;
  if (context1) {
    DXGI_COLOR_SPACE_TYPE stream;
    switch (color.matrix) {
    case PLAYER_MATRIX_BT2020:
      stream = full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020
                    : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020;
      break;
    case PLAYER_MATRIX_BT709:
      stream = full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709
                    : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
      break;
    default:
      stream = full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601
                    : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
      break;
    }
    context1->VideoProcessorSetStreamColorSpace1(processor, 0, stream);
    context1->VideoProcessorSetOutputColorSpace1(
        processor, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    return;
  }
  /* The D3D11.0 descriptor only knows BT.601/BT.709; BT.2020 maps to BT.709,
   * the nearer of the two. */
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE stream = {};
  stream.YCbCr_Matrix = color.matrix == PLAYER_MATRIX_BT601 ? 0 : 1;
  stream.Nominal_Range = full ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                              : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  context->VideoProcessorSetStreamColorSpace(processor, 0, &stream);
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE output = {};
  output.RGB_Range = 0; /* 0-255 */
  output.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
  context->VideoProcessorSetOutputColorSpace(processor, &output);
}
#endif
} // namespace

struct PlaneTexture::NativeVideo {
#ifdef _WIN32
  ID3D11Texture2D *input = nullptr; /* not referenced: PlayerFrame keeps it alive */
  unsigned int slice = 0;
  ID3D11Device *device = nullptr;
  ID3D11DeviceContext *context = nullptr; /* Qt's immediate context */
  unsigned vendorId = 0;
  /* BGRA output both paths draw into; QRhi wraps it (createFrom). */
  ID3D11Texture2D *output = nullptr;
  /* Video processor objects: created only when a frame takes that path, so
   * an Intel tile on the shader never creates an ID3D11VideoProcessor. */
  ID3D11VideoDevice *videoDevice = nullptr;
  ID3D11VideoContext *videoContext = nullptr;
  ID3D11VideoContext1 *videoContext1 = nullptr; /* null before Windows 8.1 */
  ID3D11VideoProcessorEnumerator *enumerator = nullptr;
  ID3D11VideoProcessor *processor = nullptr;
  ID3D11VideoProcessorOutputView *outputView = nullptr;
  bool colorApplied = false;
  PlayerFrameColor appliedColor{};
  /* RTV on `output` for the shader path (size-dependent like output); the
   * Nv12Shader itself is size-independent and lives on PlaneTexture. */
  ID3D11RenderTargetView *rtv = nullptr;

  void releaseVideoProcessor() {
    if (outputView) { outputView->Release(); outputView = nullptr; }
    if (processor) { processor->Release(); processor = nullptr; }
    if (enumerator) { enumerator->Release(); enumerator = nullptr; }
    if (videoContext1) { videoContext1->Release(); videoContext1 = nullptr; }
    if (videoContext) { videoContext->Release(); videoContext = nullptr; }
    if (videoDevice) { videoDevice->Release(); videoDevice = nullptr; }
    colorApplied = false;
  }

  ~NativeVideo() {
    if (rtv) rtv->Release();
    releaseVideoProcessor();
    if (output) output->Release();
    if (context) context->Release();
    if (device) device->Release();
  }
#endif
  /* Non-Windows: empty. D3D11VA-QT zero-copy is a Windows-only decode
   * backend (see hw_decoder.c vs hw_decoder_none.c) — the format that
   * would route frames through setNativeNv12()/this struct never occurs
   * off Windows, so PlaneTexture never actually allocates one there. */
};

PlaneTexture::PlaneTexture() {
  /* Linear để chroma nửa cỡ được nội suy mượt khi phóng to. */
  setFiltering(QSGTexture::Linear);
  setMipmapFiltering(QSGTexture::None);
  setHorizontalWrapMode(QSGTexture::ClampToEdge);
  setVerticalWrapMode(QSGTexture::ClampToEdge);
}

PlaneTexture::~PlaneTexture() {
  delete m_texture;
  delete m_native;
#ifdef _WIN32
  delete m_shader;
#endif
}

qint64 PlaneTexture::comparisonKey() const {
  /* Mỗi PlaneTexture là một tài nguyên riêng; dùng chính địa chỉ làm khoá. */
  return qint64(reinterpret_cast<quintptr>(this));
}

void PlaneTexture::setPlane(const uchar *data, int stride, const QSize &size,
                            QRhiTexture::Format format) {
  if (!data || size.isEmpty() || stride <= 0) {
    if (logOnce(m_loggedErrors, InvalidPlane))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] invalid software plane data=%p stride=%d size=%dx%d format=%d",
          data, stride, size.width(), size.height(), int(format));
    return;
  }
  if (m_native) {
    delete m_native;
    m_native = nullptr;
    delete m_texture;
    m_texture = nullptr;
#ifdef _WIN32
    /* Software frames from now on: drop the decoder pool reference. */
    delete m_shader;
    m_shader = nullptr;
#endif
  }

  if (size != m_size || format != m_format) {
    /* Kích thước hoặc định dạng đổi → texture cũ vô dụng. Xoá con trỏ để
     * commitTextureOperations tạo lại; QRhiTexture chỉ tạo được khi đã có QRhi,
     * mà ở đây ta chưa có. */
    delete m_texture;
    m_texture = nullptr;
    m_size    = size;
    m_format  = format;
  }

  const int packedStride = m_size.width() * bytesPerPixel(m_format);

  if (stride < packedStride) {
    if (logOnce(m_loggedErrors, InvalidPlane))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] software plane stride too small stride=%d required=%d size=%dx%d format=%d",
          stride, packedStride, size.width(), size.height(), int(format));
    return;
  }

  m_data   = data;
  m_stride = stride;
  m_dirty = true;
}

void PlaneTexture::setNativeNv12(void *texture, unsigned int slice,
                                 const QSize &sourceSize,
                                 const QSize &outputSize,
                                 const PlayerFrameColor &color,
                                 RenderPathSetting setting) {
#ifdef _WIN32
  m_renderPath = setting;
  if (!texture || sourceSize.isEmpty() || outputSize.isEmpty()) {
    if (logOnce(m_loggedErrors, InvalidNativeFrame))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] invalid D3D11 frame texture=%p slice=%u source=%dx%d output=%dx%d",
          texture, slice, sourceSize.width(), sourceSize.height(),
          outputSize.width(), outputSize.height());
    return;
  }
  if (m_native && (m_nativeSourceSize != sourceSize || m_size != outputSize)) {
    delete m_native;
    m_native = nullptr;
    delete m_texture;
    m_texture = nullptr;
  }
  if (!m_native)
    m_native = new NativeVideo();
  m_native->input = static_cast<ID3D11Texture2D *>(texture);
  m_native->slice = slice;
  m_nativeSourceSize = sourceSize;
  m_nativeColor = color;
  if (m_size != outputSize || m_format != QRhiTexture::BGRA8) {
    delete m_texture;
    m_texture = nullptr;
    m_size = outputSize;
    m_format = QRhiTexture::BGRA8;
  }
  m_data = nullptr;
  m_stride = 0;
  m_dirty = true;
#else
  /* D3D11VA-QT zero-copy is Windows-only; hw_decoder_none.c never reports
   * PLAYER_PIX_D3D11_NV12, so YuvMaterial never calls this off Windows. */
  (void)texture;
  (void)slice;
  (void)sourceSize;
  (void)outputSize;
  (void)color;
  (void)setting;
#endif
}

void PlaneTexture::setNativeSourceRect(const QRect &rect) {
  if (rect == m_nativeSourceRect)
    return;
  m_nativeSourceRect = rect;
  m_dirty = true;
}

void PlaneTexture::commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) {
  /* Applies to both the D3D11 zero-copy path below and the generic QRhi
   * upload path further down (rhi->newTexture/isFeatureSupported) — not
   * Windows-specific, so it stays outside the #ifdef _WIN32 block. */
  if (!rhi) {
    if (logOnce(m_loggedErrors, RhiTextureCreate))
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_ERROR, "render",
                            "[RENDER_ERROR] QRhi is null during texture commit");
    return;
  }
#ifdef _WIN32
  if (m_native && m_native->input) {
    commitNative(rhi);
    return;
  }
#endif

  if (m_size.isEmpty() || !m_data || m_stride <= 0)
    return;

  if (!m_texture) {
    m_texture = rhi->newTexture(m_format, m_size, 1);
    if (!m_texture || !m_texture->create()) {
      if (logOnce(m_loggedErrors, RhiTextureCreate))
        PLAYER_DIAGNOSTIC_LOG(
            PLAYER_LOG_LEVEL_ERROR, "render",
            "[RENDER_ERROR] QRhi software texture creation failed size=%dx%d format=%d",
            m_size.width(), m_size.height(), int(m_format));
      delete m_texture;
      m_texture = nullptr;
      return;
    }
    m_dirty = true; /* texture mới thì phải nạp lại dữ liệu */
  }

  if (!m_dirty)
    return;

  const int packedStride = m_size.width() * bytesPerPixel(m_format);
  QRhiTextureSubresourceUploadDescription sub;

  if (rhi->isFeatureSupported(QRhi::ImageDataStride)) {
    /* QByteArray raw view không sao chép pixel. QRhi giữ một QByteArray implicit-
     * shared trong upload description; YuvMaterial giữ PlayerFrame nguồn sống
     * qua render frame này, tới lần setFrame kế tiếp mới nhả. */
    const qsizetype byteCount = qsizetype(m_stride) * qsizetype(m_size.height());
    const QByteArray view = QByteArray::fromRawData(
        reinterpret_cast<const char *>(m_data), byteCount);
    sub = QRhiTextureSubresourceUploadDescription(view);
    sub.setDataStride(quint32(m_stride));
  } else {
    m_staging.resize(size_t(packedStride) * size_t(m_size.height()));
    for (int y = 0; y < m_size.height(); ++y)
      std::memcpy(m_staging.data() + size_t(y) * size_t(packedStride),
                  m_data + size_t(y) * size_t(m_stride), size_t(packedStride));
    /* Staging là member và không đổi tới render frame kế tiếp; dùng raw view để
     * fallback chỉ còn lượt copy đóng gói stride, không thêm lượt copy QRhi. */
    const QByteArray view = QByteArray::fromRawData(
        reinterpret_cast<const char *>(m_staging.data()),
        qsizetype(m_staging.size()));
    sub = QRhiTextureSubresourceUploadDescription(view);
    sub.setDataStride(quint32(packedStride));
  }
  sub.setSourceSize(m_size);

  QRhiTextureUploadDescription desc({0, 0, sub});
  batch->uploadTexture(m_texture, desc);

  m_dirty = false;
}

#ifdef _WIN32
namespace {
unsigned adapterVendor(ID3D11Device *device) {
  unsigned vendor = 0;
  IDXGIDevice *dxgi = nullptr;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))) {
    IDXGIAdapter *adapter = nullptr;
    if (SUCCEEDED(dxgi->GetAdapter(&adapter))) {
      DXGI_ADAPTER_DESC desc;
      if (SUCCEEDED(adapter->GetDesc(&desc)))
        vendor = desc.VendorId;
      adapter->Release();
    }
    dxgi->Release();
  }
  return vendor;
}
} // namespace

/* Device, vendor and the BGRA output QRhi wraps. Shared by both paths: the
 * output (and so the QRhiTexture and bgra.frag) does not change with the path. */
bool PlaneTexture::ensureNativeOutput(QRhi *rhi) {
  ID3D11Device *inputDevice = nullptr;
  m_native->input->GetDevice(&inputDevice);
  if (!inputDevice) {
    if (logOnce(m_loggedErrors, MissingDevice))
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_ERROR, "render",
                            "[RENDER_ERROR] D3D11 input texture has no device");
    return false;
  }
  if (m_native->device && m_native->device != inputDevice) {
    /* Device changed under the same tile: every object below belongs to the
     * old device. */
    ID3D11Texture2D *input = m_native->input;
    const unsigned slice = m_native->slice;
    delete m_native;
    m_native = new NativeVideo();
    m_native->input = input;
    m_native->slice = slice;
    delete m_texture;
    m_texture = nullptr;
    delete m_shader; /* objects of the old device */
    m_shader = nullptr;
  }
  NativeVideo &v = *m_native;
  if (!v.device) {
    v.device = inputDevice; /* keeps GetDevice's reference */
    v.device->GetImmediateContext(&v.context);
    v.vendorId = adapterVendor(v.device);
  } else {
    inputDevice->Release();
  }
  if (v.output && m_texture)
    return true;

  if (!v.output) {
    D3D11_TEXTURE2D_DESC outputDesc = {};
    outputDesc.Width = UINT(m_size.width());
    outputDesc.Height = UINT(m_size.height());
    outputDesc.MipLevels = 1;
    outputDesc.ArraySize = 1;
    outputDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    outputDesc.SampleDesc.Count = 1;
    outputDesc.Usage = D3D11_USAGE_DEFAULT;
    outputDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = v.device->CreateTexture2D(&outputDesc, nullptr, &v.output);
    if (FAILED(hr)) {
      if (logOnce(m_loggedErrors, OutputCreate))
        PLAYER_DIAGNOSTIC_LOG(
            PLAYER_LOG_LEVEL_ERROR, "render",
            "[RENDER_ERROR] CreateTexture2D(render output) failed hr=0x%08lx removed=0x%08lx size=%ux%u",
            (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason(),
            outputDesc.Width, outputDesc.Height);
      return false;
    }
  }
  delete m_texture;
  m_texture = rhi->newTexture(QRhiTexture::BGRA8, m_size);
  if (!m_texture->createFrom({quint64(reinterpret_cast<quintptr>(v.output)), 0})) {
    if (logOnce(m_loggedErrors, RhiWrapCreate))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] QRhi createFrom(D3D11 texture) failed removed=0x%08lx size=%dx%d",
          (unsigned long)v.device->GetDeviceRemovedReason(), m_size.width(),
          m_size.height());
    delete m_texture;
    m_texture = nullptr;
    return false;
  }
  return true;
}

bool PlaneTexture::ensureVideoProcessor() {
  NativeVideo &v = *m_native;
  if (v.processor && v.outputView)
    return true;
  /* After a failure: retry on a new pool texture / device, or after 1 s.
   * Every attempt starts from released objects, so a retry leaks nothing. */
  const long long nowMs = QDateTime::currentMSecsSinceEpoch();
  if (!m_vpRetry.shouldTry(v.input, v.device, nowMs))
    return false;
  v.releaseVideoProcessor();
  m_vpRetry.failed(v.input, v.device, nowMs); /* cleared on success below */
  HRESULT hr = v.device->QueryInterface(IID_PPV_ARGS(&v.videoDevice));
  if (FAILED(hr)) {
    if (logOnce(m_loggedErrors, VideoDeviceQuery))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] QueryInterface(ID3D11VideoDevice) failed hr=0x%08lx removed=0x%08lx",
          (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason());
    return false;
  }
  hr = v.context->QueryInterface(IID_PPV_ARGS(&v.videoContext));
  if (FAILED(hr)) {
    if (logOnce(m_loggedErrors, VideoContextQuery))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] QueryInterface(ID3D11VideoContext) failed hr=0x%08lx removed=0x%08lx",
          (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason());
    return false;
  }
  /* Optional: absent before Windows 8.1, then the D3D11.0 colour space. */
  v.videoContext->QueryInterface(IID_PPV_ARGS(&v.videoContext1));

  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content = {};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputFrameRate.Numerator = 30;
  content.InputFrameRate.Denominator = 1;
  content.InputWidth = UINT(m_nativeSourceSize.width());
  content.InputHeight = UINT(m_nativeSourceSize.height());
  content.OutputFrameRate = content.InputFrameRate;
  content.OutputWidth = UINT(m_size.width());
  content.OutputHeight = UINT(m_size.height());
  content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  hr = v.videoDevice->CreateVideoProcessorEnumerator(&content, &v.enumerator);
  if (FAILED(hr)) {
    if (logOnce(m_loggedErrors, EnumeratorCreate))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] CreateVideoProcessorEnumerator failed hr=0x%08lx removed=0x%08lx source=%dx%d output=%dx%d",
          (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason(),
          m_nativeSourceSize.width(), m_nativeSourceSize.height(), m_size.width(),
          m_size.height());
    return false;
  }
  hr = v.videoDevice->CreateVideoProcessor(v.enumerator, 0, &v.processor);
  if (FAILED(hr)) {
    if (logOnce(m_loggedErrors, ProcessorCreate))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] CreateVideoProcessor failed hr=0x%08lx removed=0x%08lx",
          (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason());
    return false;
  }
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC viewDesc = {};
  viewDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  hr = v.videoDevice->CreateVideoProcessorOutputView(v.output, v.enumerator,
                                                     &viewDesc, &v.outputView);
  if (FAILED(hr)) {
    if (logOnce(m_loggedErrors, OutputViewCreate))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] CreateVideoProcessorOutputView failed hr=0x%08lx removed=0x%08lx",
          (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason());
    return false;
  }
  m_vpRetry.succeeded();
  return true;
}

bool PlaneTexture::drawVideoProcessor() {
  if (!ensureVideoProcessor())
    return false;
  NativeVideo &v = *m_native;
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc = {};
  inputDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  inputDesc.Texture2D.ArraySlice = v.slice;
  ID3D11VideoProcessorInputView *inputView = nullptr;
  HRESULT hr = v.videoDevice->CreateVideoProcessorInputView(v.input, v.enumerator,
                                                            &inputDesc, &inputView);
  if (FAILED(hr)) {
    if (logOnce(m_loggedErrors, InputViewCreate))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] CreateVideoProcessorInputView failed hr=0x%08lx removed=0x%08lx slice=%u",
          (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason(), v.slice);
    return false;
  }
  /* Zoom Detail off (empty rect): the whole frame, exactly as before.
   * On: only the viewed part. YuvMaterial derives that rect from this same
   * frame's size, so it always lies inside the texture. */
  const RECT sourceRect =
      m_nativeSourceRect.isEmpty()
          ? RECT{0, 0, m_nativeSourceSize.width(), m_nativeSourceSize.height()}
          : RECT{m_nativeSourceRect.left(), m_nativeSourceRect.top(),
                 m_nativeSourceRect.left() + m_nativeSourceRect.width(),
                 m_nativeSourceRect.top() + m_nativeSourceRect.height()};
  const RECT outputRect = {0, 0, m_size.width(), m_size.height()};
  v.videoContext->VideoProcessorSetOutputTargetRect(v.processor, TRUE, &outputRect);
  v.videoContext->VideoProcessorSetStreamSourceRect(v.processor, 0, TRUE, &sourceRect);
  v.videoContext->VideoProcessorSetStreamDestRect(v.processor, 0, TRUE, &outputRect);
  if (!v.colorApplied || v.appliedColor.matrix != m_nativeColor.matrix ||
      v.appliedColor.range != m_nativeColor.range) {
    applyVideoColorSpace(v.videoContext, v.videoContext1, v.processor, m_nativeColor);
    v.appliedColor = m_nativeColor;
    v.colorApplied = true;
  }
  D3D11_VIDEO_PROCESSOR_STREAM stream = {};
  stream.Enable = TRUE;
  stream.pInputSurface = inputView;
  hr = v.videoContext->VideoProcessorBlt(v.processor, v.outputView, 0, 1, &stream);
  inputView->Release();
  if (FAILED(hr)) {
    if (logOnce(m_loggedErrors, ProcessorBlt))
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] VideoProcessorBlt failed hr=0x%08lx removed=0x%08lx slice=%u",
          (unsigned long)hr, (unsigned long)v.device->GetDeviceRemovedReason(), v.slice);
    return false;
  }
  return true;
}

/* Runs on the render thread inside commitTextureOperations, exactly where
 * VideoProcessorBlt runs (plan "Quy tac khoa"): no FFmpeg lock, no Flush/Map
 * on Qt's context; Nv12Shader::draw sets and then unbinds all its state. */
bool PlaneTexture::drawShader() {
  NativeVideo &v = *m_native;
  const char *stage = nullptr;
  long hr = 0;
  if (m_shader && m_shader->device() != v.device) {
    delete m_shader;
    m_shader = nullptr;
  }
  if (!m_shader) {
    m_shader = Nv12Shader::create(v.device);
    if (!m_shader)
      stage = "shader/constant buffer/sampler creation failed";
  }
  if (!stage && !v.rtv) {
    hr = v.device->CreateRenderTargetView(v.output, nullptr, &v.rtv);
    if (FAILED(hr))
      stage = "render target view creation failed";
  }
  const RectLike src =
      m_nativeSourceRect.isEmpty()
          ? RectLike{}
          : RectLike{m_nativeSourceRect.x(), m_nativeSourceRect.y(),
                     m_nativeSourceRect.width(), m_nativeSourceRect.height()};
  if (!stage &&
      m_shader->draw(v.context, v.rtv, m_size.width(), m_size.height(), v.input,
                     v.slice,
                     QSizeLike{m_nativeSourceSize.width(), m_nativeSourceSize.height()},
                     src, m_nativeColor))
    return true;
  char reason[200];
  if (stage)
    std::snprintf(reason, sizeof(reason), "%s (hr=0x%08lx)", stage, (unsigned long)hr);
  else
    std::snprintf(reason, sizeof(reason), "%s", m_shader->lastError());
  m_shaderFailed = true;
  m_shaderFailure = QByteArray("shader unavailable: ") + reason;
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "render",
                        "[RENDER] NV12 shader present failed, tile falls back to the "
                        "video processor: %s",
                        reason);
  /* This texture never uses the shader again: free its objects now. */
  delete m_shader;
  m_shader = nullptr;
  if (v.rtv) {
    v.rtv->Release();
    v.rtv = nullptr;
  }
  return false;
}

void PlaneTexture::commitNative(QRhi *rhi) {
  if (!ensureNativeOutput(rhi))
    return;
  /* Clean: no new frame, same view, same size (a size change rebuilds
   * NativeVideo and m_texture, a view change and every frame set m_dirty).
   * The output still holds the last draw; QRhi samples it again. A failed
   * draw leaves m_dirty set, so the next commit retries. */
  if (!m_dirty && m_presented)
    return;
  NativeVideo &v = *m_native;
  D3D11_TEXTURE2D_DESC inputDesc;
  v.input->GetDesc(&inputDesc);
  const bool inputHasSrv = (inputDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0;

  /* Would the shader draw an SDR frame from a pool with the SRV bind? That
   * separates "not wanted" (NVIDIA on Auto, renderPath VideoProcessor) from
   * "wanted but unavailable", the only case with a fallback reason. */
  const bool shaderWanted =
      choosePresentPath(m_renderPath, v.vendorId, true, PLAYER_TRANSFER_SDR) ==
      PresentPath::Shader;
  PresentPath path = m_shaderFailed
                         ? PresentPath::VideoProcessor
                         : choosePresentPath(m_renderPath, v.vendorId, inputHasSrv,
                                             m_nativeColor.transfer);
  if (path == PresentPath::Shader && !drawShader())
    path = PresentPath::VideoProcessor;
  if (path == PresentPath::VideoProcessor && !drawVideoProcessor())
    return;

  if (!shaderWanted || path == PresentPath::Shader)
    m_shaderFallback.clear();
  else if (m_shaderFailed)
    m_shaderFallback = m_shaderFailure;
  else if (!inputHasSrv)
    m_shaderFallback = "decoder pool lacks D3D11_BIND_SHADER_RESOURCE";
  else if (m_nativeColor.transfer == PLAYER_TRANSFER_PQ)
    m_shaderFallback = "HDR (PQ) frame: video processor";
  else
    m_shaderFallback = "HDR (HLG) frame: video processor";
  m_lastPath = path;
  m_presented = true;
  m_dirty = false;
}
#endif
