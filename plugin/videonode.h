#pragma once

#include <QSGGeometryNode>

#include "player.h"
#include "yuvmaterial.h"

class VideoNode : public QSGGeometryNode {
public:
  explicit VideoNode(PlayerPixFmt fmt);

  /* Đặt vùng vẽ. keepAspect = true thì thu vào giữa theo tỉ lệ nguồn. */
  void setRect(const QRectF &bounds, const QSize &source, bool keepAspect);

  void setFrame(QRhi *rhi, const PlayerFrameInfo &info);

  PlayerPixFmt format() const { return m_material->format(); }

private:
  QSGGeometry  m_geometry;
  YuvMaterial *m_material;
};
