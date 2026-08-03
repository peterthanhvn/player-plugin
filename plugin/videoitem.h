#pragma once

#include <QColor>
#include <QQuickItem>

/*
 * Task 1 chỉ là spike kiểm chứng ABI: vẽ một ô màu đặc.
 * Toàn bộ phần video được thêm ở các task sau.
 */
class VideoItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QColor fillColor READ fillColor WRITE setFillColor NOTIFY fillColorChanged)

public:
  explicit VideoItem(QQuickItem *parent = nullptr);

  QColor fillColor() const { return m_fillColor; }
  void   setFillColor(const QColor &c);

signals:
  void fillColorChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;

private:
  QColor m_fillColor = QColor(32, 96, 160);
};
