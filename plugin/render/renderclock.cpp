#include "render/renderclock.h"

#include "qml/videoitem.h"

RenderClock::RenderClock() {
  m_elapsed.start();
  connect(&m_timer, &QTimer::timeout, this, &RenderClock::tick);
}

RenderClock *RenderClock::instance() {
  static RenderClock clock;
  return &clock;
}

void RenderClock::registerItem(VideoItem *item, int maxFps) {
  Entry e;
  e.maxFps = qBound(1, maxFps, 240);
  m_items.insert(item, e);
  retune();
}

void RenderClock::unregisterItem(VideoItem *item) {
  m_items.remove(item);
  retune();
}

void RenderClock::setMaxFps(VideoItem *item, int maxFps) {
  auto it = m_items.find(item);
  if (it == m_items.end())
    return;
  it->maxFps = qBound(1, maxFps, 240);
  retune();
}

void RenderClock::retune() {
  if (m_items.isEmpty()) {
    m_timer.stop();
    return;
  }

  int fastest = 1;
  for (const Entry &e : std::as_const(m_items))
    fastest = qMax(fastest, e.maxFps);

  const int interval = qMax(1, 1000 / fastest);
  if (m_timer.interval() != interval)
    m_timer.setInterval(interval);
  if (!m_timer.isActive())
    m_timer.start();
}

void RenderClock::tick() {
  const qint64 now = m_elapsed.elapsed();

  for (auto it = m_items.begin(); it != m_items.end(); ++it) {
    VideoItem *item = it.key();
    Entry     &e    = it.value();

    const qint64 minGap = 1000 / e.maxFps;
    if (now - e.lastUpdMs < minGap)
      continue;

    if (!item->maybeUpdate(now))
      continue; /* item tự quyết: không hiển thị, hoặc chưa có frame mới */

    e.lastUpdMs = now;
  }
}
