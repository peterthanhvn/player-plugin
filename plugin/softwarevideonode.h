#pragma once

#include <QSGSimpleTextureNode>

#include "player.h"

class QQuickWindow;
class QSGTexture;
/* Upload-only node for BGRA frames already converted and scaled by player
 * core. No FFmpeg conversion or resize is allowed on the render thread. */
class SoftwareVideoNode : public QSGSimpleTextureNode {
public:
  explicit SoftwareVideoNode(QQuickWindow *window);
  ~SoftwareVideoNode() override;

  bool setFrame(PlayerFrame *frame, const PlayerFrameInfo &info,
                const QRectF &bounds,
                bool keepAspect);

private:
  QQuickWindow *m_window = nullptr;
  QSGTexture   *m_ownedTexture = nullptr;
  PlayerFrame  *m_frame = nullptr;
  bool          m_invalidFrameLogged = false;
  bool          m_textureFailureLogged = false;
};
