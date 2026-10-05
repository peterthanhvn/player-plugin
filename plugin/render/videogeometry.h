#pragma once

#include <QRectF>
#include <QSize>
#include <QtMath>

inline QRectF videoTargetRect(const QRectF &bounds, const QSize &source,
                              bool keepAspect) {
  QRectF target = bounds;
  if (!keepAspect || source.isEmpty() || bounds.isEmpty())
    return target;

  const qreal srcAspect = qreal(source.width()) / source.height();
  const qreal dstAspect = bounds.width() / bounds.height();
  if (dstAspect > srcAspect) {
    const qreal width = bounds.height() * srcAspect;
    target.setX(bounds.x() + (bounds.width() - width) / 2);
    target.setWidth(width);
  } else {
    const qreal height = bounds.width() / srcAspect;
    target.setY(bounds.y() + (bounds.height() - height) / 2);
    target.setHeight(height);
  }
  return target;
}

inline QSize videoRenderSize(const QRectF &target, const QSize &source,
                             qreal devicePixelRatio) {
  QSize size(qMax(1, qCeil(target.width() * devicePixelRatio)),
             qMax(1, qCeil(target.height() * devicePixelRatio)));
  size.setWidth(qMax(2, (size.width() + 1) & ~1));
  size.setHeight(qMax(2, (size.height() + 1) & ~1));
  return size.boundedTo(source);
}
