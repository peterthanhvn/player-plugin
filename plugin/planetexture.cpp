#include "planetexture.h"

#include <cstring>
#ifdef _WIN32
#include <d3d11.h>
#endif

struct PlaneTexture::NativeVideo {
#ifdef _WIN32
  ID3D11Texture2D *input = nullptr;
  unsigned int slice = 0;
  ID3D11Device *device = nullptr;
  ID3D11VideoDevice *videoDevice = nullptr;
  ID3D11VideoContext *videoContext = nullptr;
  ID3D11VideoProcessorEnumerator *enumerator = nullptr;
  ID3D11VideoProcessor *processor = nullptr;
  ID3D11Texture2D *output = nullptr;
  ID3D11VideoProcessorOutputView *outputView = nullptr;

  ~NativeVideo() {
    if (outputView) outputView->Release();
    if (output) output->Release();
    if (processor) processor->Release();
    if (enumerator) enumerator->Release();
    if (videoContext) videoContext->Release();
    if (videoDevice) videoDevice->Release();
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
}

qint64 PlaneTexture::comparisonKey() const {
  /* Mỗi PlaneTexture là một tài nguyên riêng; dùng chính địa chỉ làm khoá. */
  return qint64(reinterpret_cast<quintptr>(this));
}

void PlaneTexture::setPlane(const uchar *data, int stride, const QSize &size,
                            QRhiTexture::Format format) {
  if (!data || size.isEmpty() || stride <= 0)
    return;
  if (m_native) {
    delete m_native;
    m_native = nullptr;
    delete m_texture;
    m_texture = nullptr;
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

  if (stride < packedStride)
    return; /* nguồn hỏng: một dòng không đủ dữ liệu */

  m_data   = data;
  m_stride = stride;
  m_dirty = true;
}

void PlaneTexture::setNativeNv12(void *texture, unsigned int slice,
                                 const QSize &sourceSize,
                                 const QSize &outputSize) {
#ifdef _WIN32
  if (!texture || sourceSize.isEmpty() || outputSize.isEmpty())
    return;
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
#endif
}

void PlaneTexture::commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) {
#ifdef _WIN32
  if (m_native && m_native->input) {
    if (!m_native->output) {
      m_native->input->GetDevice(&m_native->device);
      if (FAILED(m_native->device->QueryInterface(IID_PPV_ARGS(&m_native->videoDevice))))
        return;
      ID3D11DeviceContext *context = nullptr;
      m_native->device->GetImmediateContext(&context);
      if (FAILED(context->QueryInterface(IID_PPV_ARGS(&m_native->videoContext)))) {
        context->Release();
        return;
      }
      context->Release();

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
      if (FAILED(m_native->videoDevice->CreateVideoProcessorEnumerator(
              &content, &m_native->enumerator)) ||
          FAILED(m_native->videoDevice->CreateVideoProcessor(
              m_native->enumerator, 0, &m_native->processor)))
        return;

      D3D11_TEXTURE2D_DESC outputDesc = {};
      outputDesc.Width = UINT(m_size.width());
      outputDesc.Height = UINT(m_size.height());
      outputDesc.MipLevels = 1;
      outputDesc.ArraySize = 1;
      outputDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      outputDesc.SampleDesc.Count = 1;
      outputDesc.Usage = D3D11_USAGE_DEFAULT;
      outputDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(m_native->device->CreateTexture2D(
              &outputDesc, nullptr, &m_native->output)))
        return;

      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC viewDesc = {};
      viewDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
      if (FAILED(m_native->videoDevice->CreateVideoProcessorOutputView(
              m_native->output, m_native->enumerator, &viewDesc,
              &m_native->outputView)))
        return;

      m_texture = rhi->newTexture(QRhiTexture::BGRA8, m_size);
      if (!m_texture->createFrom(
              {quint64(reinterpret_cast<quintptr>(m_native->output)), 0})) {
        delete m_texture;
        m_texture = nullptr;
        return;
      }
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc = {};
    inputDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    inputDesc.Texture2D.ArraySlice = m_native->slice;
    ID3D11VideoProcessorInputView *inputView = nullptr;
    if (FAILED(m_native->videoDevice->CreateVideoProcessorInputView(
            m_native->input, m_native->enumerator, &inputDesc, &inputView)))
      return;

    const RECT sourceRect = {0, 0, m_nativeSourceSize.width(),
                             m_nativeSourceSize.height()};
    const RECT outputRect = {0, 0, m_size.width(), m_size.height()};
    m_native->videoContext->VideoProcessorSetOutputTargetRect(
        m_native->processor, TRUE, &outputRect);
    m_native->videoContext->VideoProcessorSetStreamSourceRect(
        m_native->processor, 0, TRUE, &sourceRect);
    m_native->videoContext->VideoProcessorSetStreamDestRect(
        m_native->processor, 0, TRUE, &outputRect);
    D3D11_VIDEO_PROCESSOR_STREAM stream = {};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView;
    m_native->videoContext->VideoProcessorBlt(
        m_native->processor, m_native->outputView, 0, 1, &stream);
    inputView->Release();
    m_dirty = false;
    return;
  }
#endif

  if (m_size.isEmpty() || !m_data || m_stride <= 0)
    return;

  if (!m_texture) {
    m_texture = rhi->newTexture(m_format, m_size, 1);
    if (!m_texture || !m_texture->create()) {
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
