#include "videoitem.h"

#include "videonode.h"

#include <QQuickWindow>

VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
}

void VideoItem::setTestPattern(bool on) {
  if (m_testPattern == on)
    return;
  m_testPattern = on;
  if (on)
    buildTestPattern();
  emit testPatternChanged();
  update();
}

/*
 * Tám dải màu dọc theo thứ tự SMPTE, dựng thẳng trong không gian YUV.
 *
 * Dùng để kiểm chứng đường texture -> shader mà không cần decoder: nếu ảnh này
 * đúng thì lỗi màu về sau chắc chắn nằm ở phía core, không phải ở shader.
 * Chiều rộng cố ý KHÔNG chia hết cho 8 để phần dư lộ ra lỗi lấy chỉ số dải.
 */
void VideoItem::buildTestPattern() {
  m_w = 640;
  m_h = 360;

  /* Y, U, V (limited range) của 8 dải chuẩn. */
  static const uint8_t bars[8][3] = {
      {235, 128, 128}, /* trắng */
      {210, 16,  146}, /* vàng  */
      {170, 166, 16 }, /* cyan  */
      {145, 54,  34 }, /* lục   */
      {106, 202, 222}, /* tím   */
      {81,  90,  240}, /* đỏ    */
      {41,  240, 110}, /* lam   */
      {16,  128, 128}, /* đen   */
  };

  m_y.assign(size_t(m_w) * m_h, 0);
  const int cw = m_w / 2, ch = m_h / 2;
  m_u.assign(size_t(cw) * ch, 0);
  m_v.assign(size_t(cw) * ch, 0);

  for (int y = 0; y < m_h; ++y)
    for (int x = 0; x < m_w; ++x)
      m_y[size_t(y) * m_w + x] = bars[x * 8 / m_w][0];

  for (int y = 0; y < ch; ++y)
    for (int x = 0; x < cw; ++x) {
      const int bar = (x * 2) * 8 / m_w;
      m_u[size_t(y) * cw + x] = bars[bar][1];
      m_v[size_t(y) * cw + x] = bars[bar][2];
    }
}

QSGNode *VideoItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
  if (!m_testPattern || m_w == 0) {
    delete old;
    return nullptr;
  }

  auto *node = static_cast<VideoNode *>(old);
  if (!node)
    node = new VideoNode(PLAYER_PIX_I420);

  PlayerFrameInfo info{};
  info.width       = m_w;
  info.height      = m_h;
  info.format      = PLAYER_PIX_I420;
  info.range       = PLAYER_RANGE_LIMITED;
  info.plane[0]    = m_y.data();
  info.plane[1]    = m_u.data();
  info.plane[2]    = m_v.data();
  info.linesize[0] = m_w;
  info.linesize[1] = m_w / 2;
  info.linesize[2] = m_w / 2;

  node->setFrame(window() ? window()->rhi() : nullptr, info);
  node->setRect(boundingRect(), QSize(m_w, m_h), true);
  return node;
}
