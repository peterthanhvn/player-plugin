#include "videoitem.h"

#include <QSGSimpleRectNode>

VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
}

void VideoItem::setFillColor(const QColor &c) {
  if (m_fillColor == c)
    return;
  m_fillColor = c;
  emit fillColorChanged();
  update();
}

QSGNode *VideoItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
  auto *node = static_cast<QSGSimpleRectNode *>(old);
  if (!node)
    node = new QSGSimpleRectNode();
  node->setRect(boundingRect());
  node->setColor(m_fillColor);
  return node;
}
