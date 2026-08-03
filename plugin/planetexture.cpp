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

  const int bpp          = bytesPerPixel(m_format);
  const int packedStride = m_size.width() * bpp;

  if (stride < packedStride)
    return; /* nguồn hỏng: một dòng không đủ dữ liệu */

  m_staging.resize(size_t(packedStride) * m_size.height());

  /* Gói chặt từng dòng, bỏ phần padding của linesize. QRhi có setDataStride,
   * nhưng gói ở đây khiến staging buffer nhỏ hơn và độc lập với align của
   * FFmpeg, đổi lại một memcpy mỗi dòng — rẻ hơn nhiều so với việc giữ tham
   * chiếu vào AVFrame qua nhiều frame render. */
  for (int y = 0; y < m_size.height(); ++y)
    std::memcpy(m_staging.data() + size_t(y) * packedStride,
                data + size_t(y) * stride, size_t(packedStride));

  m_dirty = true;
}

void PlaneTexture::commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) {
  if (m_size.isEmpty() || m_staging.empty())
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

  QRhiTextureSubresourceUploadDescription sub(m_staging.data(),
                                              int(m_staging.size()));
  sub.setDataStride(quint32(m_size.width() * bytesPerPixel(m_format)));

  QRhiTextureUploadDescription desc({0, 0, sub});
  batch->uploadTexture(m_texture, desc);

  m_dirty = false;
}
