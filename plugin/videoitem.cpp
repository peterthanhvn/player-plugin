#include "videoitem.h"

#include "renderclock.h"
#include "videonode.h"

VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);

  connect(&m_handle, &PlayerHandle::stateChanged, this, [this] {
    emit stateChanged();
    refreshSourceInfo();
  });

  RenderClock::instance()->registerItem(this, m_maxRenderFps);
}

VideoItem::~VideoItem() {
  RenderClock::instance()->unregisterItem(this);
}

VideoItem::State VideoItem::state() const {
  switch (m_handle.state()) {
  case PLAYER_STATE_OPENING: return Opening;
  case PLAYER_STATE_PLAYING: return Playing;
  case PLAYER_STATE_ENDED:   return Ended;
  case PLAYER_STATE_ERROR:   return Error;
  default:                   return Idle;
  }
}

void VideoItem::refreshSourceInfo() {
  auto p = m_handle.player();
  if (!p)
    return;

  const int    w = player_get_width(p.get());
  const int    h = player_get_height(p.get());
  const double f = player_get_fps(p.get());

  if (w == m_sourceWidth && h == m_sourceHeight &&
      qFuzzyCompare(f + 1.0, m_fps + 1.0))
    return;

  m_sourceWidth  = w;
  m_sourceHeight = h;
  m_fps          = f;
  emit frameGeometryChanged();
}

void VideoItem::setUrl(const QString &url) {
  if (m_url == url)
    return;
  m_url = url;
  m_shownSeq.store(0);
  m_handle.setUrl(url);
  emit urlChanged();
  update();
}

void VideoItem::setFillMode(FillMode m) {
  if (m_fillMode == m)
    return;
  m_fillMode = m;
  emit fillModeChanged();
  update();
}

void VideoItem::setMaxRenderFps(int fps) {
  fps = qBound(1, fps, 240);
  if (m_maxRenderFps == fps)
    return;
  m_maxRenderFps = fps;
  RenderClock::instance()->setMaxFps(this, fps);
  emit maxRenderFpsChanged();
}

/*
 * Ba điều kiện, theo thứ tự từ rẻ tới đắt: item có đang hiển thị không, có
 * player không, và đã có frame mới hơn cái đang hiện chưa. Item bị che hoặc
 * ngoài viewport không tốn một byte upload nào.
 */
bool VideoItem::maybeUpdate(qint64) {
  m_handle.pollState();

  if (!isVisible() || width() <= 0 || height() <= 0)
    return false;

  auto p = m_handle.player();
  if (!p)
    return false;

  if (player_latest_seq(p.get()) == m_shownSeq.load())
    return false;

  update();
  return true;
}

void VideoItem::geometryChange(const QRectF &newGeom, const QRectF &oldGeom) {
  QQuickItem::geometryChange(newGeom, oldGeom);
  if (newGeom.size() != oldGeom.size())
    update();
}

QSGNode *VideoItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
  auto p = m_handle.player();
  if (!p) {
    delete old;
    return nullptr;
  }

  PlayerFrame *frame = nullptr;
  if (!player_acquire_frame(p.get(), m_shownSeq.load(), &frame)) {
    /* Chưa có frame mới. Giữ nguyên node cũ để không nháy hình. */
    return old;
  }

  PlayerFrameInfo info;
  player_frame_info(frame, &info);

  auto *node = static_cast<VideoNode *>(old);
  if (node && node->format() != info.format) {
    /* Nguồn đổi layout giữa chừng — pipeline khác hẳn, phải dựng lại node. */
    delete node;
    node = nullptr;
  }
  if (!node)
    node = new VideoNode(info.format);

  node->setFrame(info);
  node->setRect(boundingRect(), QSize(info.width, info.height),
                m_fillMode == PreserveAspectFit);

  m_shownSeq.store(info.seq);

  /* Thả ngay trong cùng lời gọi — không giữ AVFrame qua nhiều frame render. */
  player_frame_release(frame);
  return node;
}
