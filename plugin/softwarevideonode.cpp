#include "softwarevideonode.h"

#include "videogeometry.h"

#include <QImage>
#include <QQuickWindow>
#include <QSGTexture>

extern "C" {
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

namespace {

bool convertScaled(SwsContext **context, const PlayerFrameInfo &info,
                   QImage *image) {
  if (!image || image->isNull() || !info.plane[0] || info.linesize[0] <= 0)
    return false;
  if (info.format != PLAYER_PIX_I420 && info.format != PLAYER_PIX_NV12)
    return false;
  if (!info.plane[1] || info.linesize[1] <= 0)
    return false;
  if (info.format == PLAYER_PIX_I420 &&
      (!info.plane[2] || info.linesize[2] <= 0))
    return false;

  const AVPixelFormat sourceFormat = info.format == PLAYER_PIX_NV12
                                         ? AV_PIX_FMT_NV12
                                         : AV_PIX_FMT_YUV420P;
  /* Bilinear only samples a small neighbourhood and still aliases badly when
   * a 4K frame is reduced to a small grid tile. AREA integrates the source
   * region represented by each destination pixel, which is the appropriate
   * low-pass filter for strong downscaling. */
  const bool strongDownscale = info.width >= image->width() * 2 ||
                               info.height >= image->height() * 2;
  const int scaleFlags = strongDownscale
                             ? (SWS_AREA | SWS_ACCURATE_RND)
                             : (SWS_BILINEAR | SWS_ACCURATE_RND);
  *context = sws_getCachedContext(
      *context, info.width, info.height, sourceFormat,
      image->width(), image->height(), AV_PIX_FMT_BGRA,
      scaleFlags, nullptr, nullptr, nullptr);
  if (!*context)
    return false;

  /* Preserve the matrix/range behavior of the old converter: HD uses BT.709,
   * SD uses BT.601, and JPEG range means full-range input. */
  const int colorSpace = info.height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601;
  const int *coefficients = sws_getCoefficients(colorSpace);
  const int sourceFullRange = info.range == PLAYER_RANGE_FULL ? 1 : 0;
  if (sws_setColorspaceDetails(*context, coefficients, sourceFullRange,
                               coefficients, 1, 0, 1 << 16, 1 << 16) < 0)
    return false;

  const uint8_t *sourceData[4] = {
      info.plane[0], info.plane[1], info.plane[2], nullptr};
  const int sourceStride[4] = {
      info.linesize[0], info.linesize[1], info.linesize[2], 0};
  uint8_t *destinationData[4] = {image->bits(), nullptr, nullptr, nullptr};
  const int destinationStride[4] = {int(image->bytesPerLine()), 0, 0, 0};

  return sws_scale(*context, sourceData, sourceStride, 0, info.height,
                   destinationData, destinationStride) == image->height();
}

} // namespace

SoftwareVideoNode::SoftwareVideoNode(QQuickWindow *window) : m_window(window) {
  setOwnsTexture(false);
  setFiltering(QSGTexture::Linear);
}

SoftwareVideoNode::~SoftwareVideoNode() {
  delete m_ownedTexture;
  sws_freeContext(m_swsContext);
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
  if (!convertScaled(&m_swsContext, info, &image))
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
