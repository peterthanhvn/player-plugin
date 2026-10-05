#include "render/softwarevideonode.h"

#include "render/videogeometry.h"

#include <QImage>
#include <QQuickWindow>
#include <QSGTexture>

SoftwareVideoNode::SoftwareVideoNode(QQuickWindow *window) : m_window(window) {
  setOwnsTexture(false);
  setFiltering(QSGTexture::Linear);
}

SoftwareVideoNode::~SoftwareVideoNode() {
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
  player_frame_release(m_frame);
  m_ownedTexture = next;
  m_frame = frame;
  setRect(target);
  return true;
}
