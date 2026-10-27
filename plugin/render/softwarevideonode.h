#pragma once

#include <QSGSimpleTextureNode>

#include "player.h"

class QQuickWindow;
class QSGTexture;
class BgraTexture;
/* Upload-only node for BGRA frames already converted and scaled by player
 * core. No FFmpeg conversion or resize is allowed on the render thread.
 *
 * Frames go into one BGRA8 texture kept for the node's lifetime (rebuilt only
 * when the frame size changes). A texture per frame was created and freed
 * ~30 times a second per tile; on an iGPU the driver did not give that memory
 * back fast enough, shared GPU memory grew until the device was reset. */
class SoftwareVideoNode : public QSGSimpleTextureNode {
public:
  explicit SoftwareVideoNode(QQuickWindow *window);
  ~SoftwareVideoNode() override;

  bool setFrame(PlayerFrame *frame, const PlayerFrameInfo &info,
                const QRectF &bounds,
                bool keepAspect);

private:
  /* Fallback when the backend has no BGRA8 textures or creating one failed:
   * a texture per frame from createTextureFromImage, as before. */
  bool setImageFrame(const PlayerFrameInfo &info);

  QQuickWindow *m_window = nullptr;
  BgraTexture  *m_bgra = nullptr;         /* the fixed texture */
  QSGTexture   *m_ownedTexture = nullptr; /* fallback texture of the last frame */
  PlayerFrame  *m_frame = nullptr;        /* pixels the next upload reads */
  bool          m_bgraFailed = false;     /* sticky: this node uses the fallback */
  bool          m_invalidFrameLogged = false;
  bool          m_textureFailureLogged = false;
};
