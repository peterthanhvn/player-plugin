#include "softwarevideonode.h"

#include "videogeometry.h"

#include <QImage>
#include <QQuickWindow>
#include <QSGTexture>

namespace {

inline int clampByte(int value) {
  return value < 0 ? 0 : (value > 255 ? 255 : value);
}

QRgb yuvToRgb(int y, int u, int v, PlayerColorRange range, bool hd) {
  const int d = u - 128;
  const int e = v - 128;
  int r, g, b;
  if (range == PLAYER_RANGE_FULL) {
    if (hd) {
      r = y + ((403 * e) >> 8);
      g = y - ((48 * d + 120 * e) >> 8);
      b = y + ((475 * d) >> 8);
    } else {
      r = y + ((359 * e) >> 8);
      g = y - ((88 * d + 183 * e) >> 8);
      b = y + ((454 * d) >> 8);
    }
  } else {
    const int c = qMax(0, y - 16);
    if (hd) {
      r = (298 * c + 459 * e + 128) >> 8;
      g = (298 * c - 55 * d - 136 * e + 128) >> 8;
      b = (298 * c + 541 * d + 128) >> 8;
    } else {
      r = (298 * c + 409 * e + 128) >> 8;
      g = (298 * c - 100 * d - 208 * e + 128) >> 8;
      b = (298 * c + 516 * d + 128) >> 8;
    }
  }
  return qRgb(clampByte(r), clampByte(g), clampByte(b));
}

bool convertScaled(const PlayerFrameInfo &info, QImage *image) {
  if (!image || image->isNull() || !info.plane[0] || info.linesize[0] <= 0)
    return false;
  if (info.format != PLAYER_PIX_I420 && info.format != PLAYER_PIX_NV12)
    return false;
  if (!info.plane[1] || info.linesize[1] <= 0)
    return false;
  if (info.format == PLAYER_PIX_I420 &&
      (!info.plane[2] || info.linesize[2] <= 0))
    return false;

  const bool hd = info.height >= 720;
  for (int dy = 0; dy < image->height(); ++dy) {
    const int sy = int((qint64(dy) * info.height) / image->height());
    const uchar *yRow = info.plane[0] + qint64(sy) * info.linesize[0];
    QRgb *dst = reinterpret_cast<QRgb *>(image->scanLine(dy));
    for (int dx = 0; dx < image->width(); ++dx) {
      const int sx = int((qint64(dx) * info.width) / image->width());
      int u, v;
      if (info.format == PLAYER_PIX_NV12) {
        const uchar *uv = info.plane[1] + qint64(sy / 2) * info.linesize[1]
                          + (sx / 2) * 2;
        u = uv[0];
        v = uv[1];
      } else {
        u = info.plane[1][qint64(sy / 2) * info.linesize[1] + sx / 2];
        v = info.plane[2][qint64(sy / 2) * info.linesize[2] + sx / 2];
      }
      dst[dx] = yuvToRgb(yRow[sx], u, v, info.range, hd);
    }
  }
  return true;
}

} // namespace

SoftwareVideoNode::SoftwareVideoNode(QQuickWindow *window) : m_window(window) {
  setOwnsTexture(false);
  setFiltering(QSGTexture::Linear);
}

SoftwareVideoNode::~SoftwareVideoNode() {
  delete m_ownedTexture;
}

bool SoftwareVideoNode::setFrame(const PlayerFrameInfo &info,
                                 const QRectF &bounds, bool keepAspect,
                                 qreal devicePixelRatio) {
  if (!m_window || info.width <= 0 || info.height <= 0)
    return false;

  const QSize source(info.width, info.height);
  const QRectF target = videoTargetRect(bounds, source, keepAspect);
  const QSize output = videoRenderSize(target, source, devicePixelRatio);
  QImage image(output, QImage::Format_ARGB32);
  if (!convertScaled(info, &image))
    return false;

  QSGTexture *next = m_window->createTextureFromImage(image);
  if (!next)
    return false;
  setTexture(next);
  delete m_ownedTexture;
  m_ownedTexture = next;
  setRect(target);
  return true;
}
