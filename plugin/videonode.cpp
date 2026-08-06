#include "videonode.h"

VideoNode::VideoNode(PlayerPixFmt fmt)
    : m_geometry(QSGGeometry::defaultAttributes_TexturedPoint2D(), 4),
      m_material(new YuvMaterial(fmt)) {
  setGeometry(&m_geometry);
  setMaterial(m_material);
  setFlag(OwnsMaterial, true);
}

void VideoNode::setRect(const QRectF &bounds, const QSize &source, bool keepAspect) {
  if (m_hasRect && bounds == m_lastBounds && source == m_lastSource &&
      keepAspect == m_lastKeepAspect)
    return;

  m_lastBounds = bounds;
  m_lastSource = source;
  m_lastKeepAspect = keepAspect;
  m_hasRect = true;

  QRectF target = bounds;

  if (keepAspect && !source.isEmpty() && !bounds.isEmpty()) {
    const qreal srcAspect = qreal(source.width()) / source.height();
    const qreal dstAspect = bounds.width() / bounds.height();

    if (dstAspect > srcAspect) { /* thừa bề ngang → thu hẹp, căn giữa */
      const qreal w = bounds.height() * srcAspect;
      target.setX(bounds.x() + (bounds.width() - w) / 2);
      target.setWidth(w);
    } else { /* thừa chiều cao */
      const qreal h = bounds.width() / srcAspect;
      target.setY(bounds.y() + (bounds.height() - h) / 2);
      target.setHeight(h);
    }
  }

  QSGGeometry::updateTexturedRectGeometry(&m_geometry, target, QRectF(0, 0, 1, 1));
  markDirty(QSGNode::DirtyGeometry);
}

void VideoNode::setFrame(PlayerFrame *frame, const PlayerFrameInfo &info) {
  m_material->setFrame(frame, info);
  markDirty(QSGNode::DirtyMaterial);
}
