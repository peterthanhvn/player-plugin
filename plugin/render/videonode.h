#pragma once

#include <QSGGeometryNode>

#include "player.h"
#include "render/yuvmaterial.h"

class VideoNode : public QSGGeometryNode {
public:
  explicit VideoNode(PlayerPixFmt fmt);

  /* Đặt vùng vẽ. keepAspect = true thì thu vào giữa theo tỉ lệ nguồn. */
  void setRect(const QRectF &bounds, const QSize &source, bool keepAspect,
               qreal devicePixelRatio);

  void setFrame(PlayerFrame *frame, const PlayerFrameInfo &info);

  PlayerPixFmt format() const { return m_material->format(); }

private:
  QSGGeometry  m_geometry;
  YuvMaterial *m_material;
  QRectF        m_lastBounds;
  QSize         m_lastSource;
  bool          m_lastKeepAspect = false;
  qreal         m_lastDevicePixelRatio = 0.0;
  bool          m_hasRect = false;
};
