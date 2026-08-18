#include "softwarevideonode.h"

#include "videogeometry.h"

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
      info.linesize[0] < info.width * 4 || info.width <= 0 || info.height <= 0)
    return false;

  const QSize source(info.width, info.height);
  const QRectF target = videoTargetRect(bounds, source, keepAspect);
  QImage image(const_cast<uchar *>(info.plane[0]), info.width, info.height,
               info.linesize[0], QImage::Format_ARGB32);

  QSGTexture *next = m_window->createTextureFromImage(image);
  if (!next)
    return false;
  setTexture(next);
  delete m_ownedTexture;
  player_frame_release(m_frame);
  m_ownedTexture = next;
  m_frame = frame;
  setRect(target);
  return true;
}
