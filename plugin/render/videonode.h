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

  /* Zoom Detail view for native D3D11 frames. The material remembers what it
   * applied, so a node created after a decoder switch always takes the current
   * view, and an unchanged view costs nothing. Works without a new frame: the
   * material still holds the last one. Returns true when the view changed. */
  bool setView(const PlayerViewRect &view);

  PlayerPixFmt format() const { return m_material->format(); }

  void setRenderPath(RenderPathSetting setting) { m_material->setRenderPath(setting); }
  /* Path the last committed native frame took ("shader"/"vp"), "" before the
   * first one; reason: why the shader was wanted but not used (else ""). */
  QString presentPath() const;
  QString presentFallbackReason() const;

private:
  QSGGeometry  m_geometry;
  YuvMaterial *m_material;
  QRectF        m_lastBounds;
  QSize         m_lastSource;
  bool          m_lastKeepAspect = false;
  qreal         m_lastDevicePixelRatio = 0.0;
  bool          m_hasRect = false;
};
