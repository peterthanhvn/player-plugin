#include "render/videonode.h"

#include "render/videogeometry.h"

VideoNode::VideoNode(PlayerPixFmt fmt)
    : m_geometry(QSGGeometry::defaultAttributes_TexturedPoint2D(), 4),
      m_material(new YuvMaterial(fmt)) {
  setGeometry(&m_geometry);
  setMaterial(m_material);
  setFlag(OwnsMaterial, true);
}

void VideoNode::setRect(const QRectF &bounds, const QSize &source, bool keepAspect,
                        qreal devicePixelRatio) {
  if (m_hasRect && bounds == m_lastBounds && source == m_lastSource &&
      keepAspect == m_lastKeepAspect &&
      qFuzzyCompare(devicePixelRatio, m_lastDevicePixelRatio))
    return;

  m_lastBounds = bounds;
  m_lastSource = source;
  m_lastKeepAspect = keepAspect;
  m_lastDevicePixelRatio = devicePixelRatio;
  m_hasRect = true;

  const QRectF target = videoTargetRect(bounds, source, keepAspect);

  QSGGeometry::updateTexturedRectGeometry(&m_geometry, target, QRectF(0, 0, 1, 1));
  m_material->setRenderSize(videoRenderSize(target, source, devicePixelRatio));
  markDirty(QSGNode::DirtyGeometry);
}

bool VideoNode::setView(const PlayerViewRect &view) {
  if (!m_material->setView(view))
    return false;
  markDirty(QSGNode::DirtyMaterial);
  return true;
}

QString VideoNode::presentPath() const {
  const PlaneTexture *plane = m_material->plane(0);
  if (m_material->format() != PLAYER_PIX_D3D11_NV12 || !plane || !plane->hasPresented())
    return QString();
  return plane->lastPresentPath() == PresentPath::Shader ? QStringLiteral("shader")
                                                         : QStringLiteral("vp");
}

QString VideoNode::presentFallbackReason() const {
  const PlaneTexture *plane = m_material->plane(0);
  if (m_material->format() != PLAYER_PIX_D3D11_NV12 || !plane)
    return QString();
  return QString::fromUtf8(plane->shaderFallbackReason());
}

void VideoNode::setFrame(PlayerFrame *frame, const PlayerFrameInfo &info) {
  m_material->setFrame(frame, info);
  markDirty(QSGNode::DirtyMaterial);
}
