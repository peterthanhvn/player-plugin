#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QTimer>

class VideoItem;

/*
 * Một QTimer duy nhất cho toàn ứng dụng.
 *
 * 40 camera mà mỗi cái một QTimer là 40 nguồn đánh thức; ở đây chỉ còn một.
 * Chu kỳ timer bằng maxRenderFps LỚN NHẤT trong các item đã đăng ký, còn mỗi
 * item tự bỏ bớt tick để giữ đúng giới hạn riêng của nó — nhờ vậy property
 * per-item vẫn có nghĩa mà vẫn chỉ tồn tại một timer.
 */
class RenderClock : public QObject {
  Q_OBJECT

public:
  static RenderClock *instance();

  void registerItem(VideoItem *item, int maxFps);
  void unregisterItem(VideoItem *item);
  void setMaxFps(VideoItem *item, int maxFps);

private slots:
  void tick();

private:
  RenderClock();
  void retune();

  struct Entry {
    int    maxFps    = 20;
    qint64 nextDueUs = 0; /* hạn chót lần vẽ kế tiếp; 0 = chưa vẽ (renderpacing.h) */
  };

  QTimer                    m_timer;
  QElapsedTimer             m_elapsed;
  QHash<VideoItem *, Entry> m_items;
};
