#pragma once

#include <QSGSimpleTextureNode>

#include "player.h"

class QQuickWindow;
class QSGTexture;
struct SwsContext;

/* CPU-frame adaptation used by both Qt Quick backends. It converts and scales
 * YUV directly to the displayed tile size. With a GPU backend Qt uploads only
 * this small BGRA image; with the software backend it composites the QImage. */
class SoftwareVideoNode : public QSGSimpleTextureNode {
public:
  explicit SoftwareVideoNode(QQuickWindow *window);
  ~SoftwareVideoNode() override;

  bool setFrame(const PlayerFrameInfo &info, const QRectF &bounds,
                bool keepAspect, qreal devicePixelRatio);

private:
  QQuickWindow *m_window = nullptr;
  QSGTexture   *m_ownedTexture = nullptr;
  SwsContext   *m_swsContext = nullptr;
};
