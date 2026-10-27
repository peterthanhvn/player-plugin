#include "render/softwarevideonode.h"

#include "render/videogeometry.h"

#include <QByteArray>
#include <QImage>
#include <QQuickWindow>
#include <QSGTexture>
#include <rhi/qrhi.h>

#include <cstring>
#include <vector>

/* One BGRA8 QRhiTexture, filled by uploadTexture on the render thread when the
 * scene graph commits the node's material. Created in setFrame (render thread,
 * updatePaintNode) so a failure falls back in the same frame. */
class BgraTexture : public QSGTexture {
public:
  ~BgraTexture() override { delete m_texture; }

  /* false: the texture could not be created; nothing changed. */
  bool setFrame(QRhi *rhi, const uchar *data, int stride, const QSize &size) {
    if (!m_texture || size != m_size) {
      QRhiTexture *texture = rhi->newTexture(QRhiTexture::BGRA8, size, 1);
      if (!texture || !texture->create()) {
        delete texture;
        return false;
      }
      delete m_texture;
      m_texture = texture;
      m_size = size;
    }
    m_data = data;
    m_stride = stride;
    m_dirty = true;
    return true;
  }

  QSize        textureSize() const override { return m_size; }
  /* player core writes alpha 255 (sws BGRA): the video is opaque. */
  bool         hasAlphaChannel() const override { return false; }
  bool         hasMipmaps() const override { return false; }
  qint64       comparisonKey() const override {
    return qint64(reinterpret_cast<quintptr>(this));
  }
  QRhiTexture *rhiTexture() const override { return m_texture; }

  void commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) override {
    if (!m_dirty || !m_texture || !m_data || !batch)
      return;
    const int packedStride = m_size.width() * 4;
    QRhiTextureSubresourceUploadDescription sub;
    if (rhi->isFeatureSupported(QRhi::ImageDataStride)) {
      /* Raw view, no pixel copy: the node keeps the PlayerFrame alive until
       * its next frame, i.e. past this render frame. */
      sub = QRhiTextureSubresourceUploadDescription(QByteArray::fromRawData(
          reinterpret_cast<const char *>(m_data),
          qsizetype(m_stride) * qsizetype(m_size.height())));
      sub.setDataStride(quint32(m_stride));
    } else {
      m_staging.resize(size_t(packedStride) * size_t(m_size.height()));
      for (int y = 0; y < m_size.height(); ++y)
        std::memcpy(m_staging.data() + size_t(y) * size_t(packedStride),
                    m_data + size_t(y) * size_t(m_stride), size_t(packedStride));
      sub = QRhiTextureSubresourceUploadDescription(QByteArray::fromRawData(
          reinterpret_cast<const char *>(m_staging.data()),
          qsizetype(m_staging.size())));
      sub.setDataStride(quint32(packedStride));
    }
    sub.setSourceSize(m_size);
    batch->uploadTexture(m_texture, QRhiTextureUploadDescription({0, 0, sub}));
    m_dirty = false;
  }

private:
  QRhiTexture       *m_texture = nullptr;
  QSize              m_size;
  const uchar       *m_data = nullptr; /* the node's PlayerFrame */
  int                m_stride = 0;
  bool               m_dirty = false;
  std::vector<uchar> m_staging; /* backends without ImageDataStride */
};

SoftwareVideoNode::SoftwareVideoNode(QQuickWindow *window) : m_window(window) {
  setOwnsTexture(false);
  setFiltering(QSGTexture::Linear);
}

SoftwareVideoNode::~SoftwareVideoNode() {
  delete m_bgra;
  delete m_ownedTexture;
  player_frame_release(m_frame);
}

bool SoftwareVideoNode::setFrame(PlayerFrame *frame,
                                 const PlayerFrameInfo &info,
                                 const QRectF &bounds, bool keepAspect) {
  if (!frame || !m_window || info.format != PLAYER_PIX_BGRA || !info.plane[0] ||
      info.linesize[0] < info.width * 4 || info.width <= 0 || info.height <= 0) {
    if (!m_invalidFrameLogged) {
      m_invalidFrameLogged = true;
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] invalid BGRA frame frame=%p window=%p seq=%llu size=%dx%d format=%d plane=%p stride=%d",
          frame, m_window, (unsigned long long)info.seq, info.width, info.height,
          int(info.format), info.plane[0], info.linesize[0]);
    }
    return false;
  }

  const QSize source(info.width, info.height);
  const QRectF target = videoTargetRect(bounds, source, keepAspect);

  QRhi *rhi = m_window->rhi();
  if (!m_bgraFailed && (!rhi || !rhi->isTextureFormatSupported(QRhiTexture::BGRA8)))
    m_bgraFailed = true;
  if (!m_bgraFailed) {
    if (!m_bgra)
      m_bgra = new BgraTexture();
    if (m_bgra->setFrame(rhi, info.plane[0], info.linesize[0], source)) {
      if (texture() != m_bgra)
        setTexture(m_bgra);
      delete m_ownedTexture;
      m_ownedTexture = nullptr;
      player_frame_release(m_frame);
      m_frame = frame;
      setRect(target);
      /* Same texture object every frame: the material must still re-commit. */
      markDirty(QSGNode::DirtyMaterial);
      return true;
    }
    m_bgraFailed = true;
    PLAYER_DIAGNOSTIC_LOG(
        PLAYER_LOG_LEVEL_ERROR, "render",
        "[RENDER_ERROR] BGRA8 texture creation failed size=%dx%d; per-frame textures for this tile",
        info.width, info.height);
  }

  if (!setImageFrame(info))
    return false;
  player_frame_release(m_frame);
  m_frame = frame;
  setRect(target);
  return true;
}

bool SoftwareVideoNode::setImageFrame(const PlayerFrameInfo &info) {
  QImage image(const_cast<uchar *>(info.plane[0]), info.width, info.height,
               info.linesize[0], QImage::Format_ARGB32);

  QSGTexture *next = m_window->createTextureFromImage(image);
  if (!next) {
    if (!m_textureFailureLogged) {
      m_textureFailureLogged = true;
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] QQuickWindow::createTextureFromImage failed seq=%llu size=%dx%d stride=%d",
          (unsigned long long)info.seq, info.width, info.height,
          info.linesize[0]);
    }
    return false;
  }
  setTexture(next);
  delete m_ownedTexture;
  m_ownedTexture = next;
  /* The fixed texture is no longer drawn by this node. */
  delete m_bgra;
  m_bgra = nullptr;
  return true;
}
