#pragma once

#include <QByteArray>
#include <QRect>
#include <QSGTexture>
#include <QSize>
#include <rhi/qrhi.h>

#include <vector>
#include <cstdint>

/*
 * Một plane của frame YUV, nằm trong một QRhiTexture tái sử dụng.
 *
 * Đây là chỗ DUY NHẤT trong codebase đụng tới QRhi. Nếu về sau cần đổi sang
 * đường khác (ví dụ QQuickWindow::createTextureFromImage) thì chỉ thay ruột
 * file này, không lan ra ngoài.
 *
 * Vòng đời: đối tượng do YuvMaterial sở hữu, mọi phương thức chỉ được gọi trên
 * render thread của scene graph.
 */
class PlaneTexture : public QSGTexture {
public:
  PlaneTexture();
  ~PlaneTexture() override;

  /* Nhận con trỏ plane cho frame kế tiếp, chưa sao chép tại đây. YuvMaterial
   * giữ PlayerFrame sống tới commitTextureOperations, nơi QRhi sao chép dữ liệu.
   *
   *
   * stride là linesize của AVFrame, gần như luôn LỚN HƠN width do align 32/64
   * byte. Quên chỗ này là hình bị xé chéo. */
  void setPlane(const uchar *data, int stride, const QSize &size,
                QRhiTexture::Format format);
  void setNativeNv12(void *texture, unsigned int slice, const QSize &sourceSize,
                     const QSize &outputSize);
  /* Part of the native frame the video processor reads, in source pixels.
   * An empty rect means the whole frame. */
  void setNativeSourceRect(const QRect &rect);

  /* QSGTexture */
  QSize        textureSize() const override { return m_size; }
  bool         hasAlphaChannel() const override { return false; }
  bool         hasMipmaps() const override { return false; }
  qint64       comparisonKey() const override;
  QRhiTexture *rhiTexture() const override { return m_texture; }
  void commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) override;

private:
  static int bytesPerPixel(QRhiTexture::Format f) {
    return f == QRhiTexture::RG8 ? 2 : 1;
  }

  QRhiTexture        *m_texture = nullptr;
  QSize               m_size;
  QSize               m_nativeSourceSize;
  QRect               m_nativeSourceRect;
  QRhiTexture::Format m_format = QRhiTexture::R8;
  const uchar        *m_data = nullptr; /* thuộc PlayerFrame do material giữ */
  int                 m_stride = 0;
  std::vector<uchar>  m_staging; /* fallback nếu backend không hỗ trợ stride */
  bool                m_dirty = false;
  uint32_t            m_loggedErrors = 0;
  struct NativeVideo;
  NativeVideo         *m_native = nullptr;
};
