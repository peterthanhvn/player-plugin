#include "planetexture.h"

#include <cstring>

PlaneTexture::PlaneTexture() {
  /* Linear để chroma nửa cỡ được nội suy mượt khi phóng to. */
  setFiltering(QSGTexture::Linear);
  setMipmapFiltering(QSGTexture::None);
  setHorizontalWrapMode(QSGTexture::ClampToEdge);
  setVerticalWrapMode(QSGTexture::ClampToEdge);
}

PlaneTexture::~PlaneTexture() {
  delete m_texture;
}

qint64 PlaneTexture::comparisonKey() const {
  /* Mỗi PlaneTexture là một tài nguyên riêng; dùng chính địa chỉ làm khoá. */
  return qint64(reinterpret_cast<quintptr>(this));
}

void PlaneTexture::setPlane(const uchar *data, int stride, const QSize &size,
                            QRhiTexture::Format format) {
  if (!data || size.isEmpty() || stride <= 0)
    return;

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

void PlaneTexture::commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) {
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
