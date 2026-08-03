#pragma once

#include <QQuickItem>

#include <cstdint>
#include <vector>

class VideoItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(bool testPattern READ testPattern WRITE setTestPattern NOTIFY testPatternChanged)

public:
  explicit VideoItem(QQuickItem *parent = nullptr);

  bool testPattern() const { return m_testPattern; }
  void setTestPattern(bool on);

signals:
  void testPatternChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;

private:
  void buildTestPattern();

  bool                 m_testPattern = false;
  std::vector<uint8_t> m_y, m_u, m_v; /* frame I420 tổng hợp */
  int                  m_w = 0, m_h = 0;
};
