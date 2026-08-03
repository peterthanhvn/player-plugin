#pragma once

#include <QSGTexture>
#include <QSize>
#include <rhi/qrhi.h>

#include <vector>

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

  /* Nhận dữ liệu plane cho frame kế tiếp. Chỉ sao chép vào staging buffer —
   * việc upload thật diễn ra trong commitTextureOperations, đúng thời điểm
   * scene graph đưa QRhi và batch vào.
   *
   * stride là linesize của AVFrame, gần như luôn LỚN HƠN width do align 32/64
   * byte. Quên chỗ này là hình bị xé chéo. */
  void setPlane(const uchar *data, int stride, const QSize &size,
                QRhiTexture::Format format);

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
  QRhiTexture::Format m_format = QRhiTexture::R8;
  std::vector<uchar>  m_staging; /* đã gói chặt: stride == width * bpp */
  bool                m_dirty = false;
};
