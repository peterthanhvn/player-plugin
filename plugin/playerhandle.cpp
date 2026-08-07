#include "playerhandle.h"

#include <QCoreApplication>
#include <QPointer>
#include <QThreadPool>

namespace {

/* Pool riêng cho việc mở/đóng: chúng chặn hàng giây, không được để chúng chiếm
 * chỗ của QThreadPool::globalInstance() vốn dành cho việc ngắn. */
QThreadPool *ioPool() {
  static QThreadPool *pool = [] {
    auto *p = new QThreadPool();
    p->setMaxThreadCount(8);
    p->setExpiryTimeout(30000);
    return p;
  }();
  return pool;
}

/* Deleter dùng chung: đẩy player_close + player_destroy sang pool thay vì hủy
 * tại chỗ. Nhờ vậy tham chiếu cuối cùng rơi ở luồng nào — GUI hay render —
 * cũng không chặn luồng đó vài giây vì network timeout. */
void scheduleDestroy(Player *p) {
  if (!p)
    return;
  ioPool()->start([p] {
    player_close(p);
    player_destroy(p);
  });
}

} // namespace

PlayerHandle::PlayerHandle(QObject *parent) : QObject(parent) {}

PlayerHandle::~PlayerHandle() {
  /* Chỉ thả tham chiếu. Deleter lo phần còn lại trên pool, nên destructor không
   * chặn — quan trọng khi đóng một lưới 40 camera cùng lúc. */
  QMutexLocker lock(&m_mutex);
  m_player.reset();
}

std::shared_ptr<Player> PlayerHandle::player() const {
  QMutexLocker lock(&m_mutex);
  return m_player; /* copy shared_ptr dưới khoá, rồi dùng ngoài khoá */
}

void PlayerHandle::publish(const std::shared_ptr<Player> &p) {
  QMutexLocker lock(&m_mutex);
  m_player = p;
}

void PlayerHandle::setState(PlayerState st, const QString &err) {
  if (m_state == st && m_error == err)
    return;
  m_state = st;
  m_error = err;
  emit stateChanged(st);
}

void PlayerHandle::setUrl(const QString &url) {
  const quint64 gen = ++m_generation;

  /* Thả player cũ trước: deleter đẩy player_close sang pool, không chặn ở đây. */
  publish(nullptr);

  if (url.isEmpty()) {
    setState(PLAYER_STATE_IDLE, QString());
    return;
  }

  setState(PLAYER_STATE_OPENING, QString());

  const QByteArray       urlUtf8 = url.toUtf8();
  const bool             hardwareDecode = m_hardwareDecode;
  void                  *d3d11Device = m_d3d11Device;
  const bool             performanceLog = m_performanceLog;
  QPointer<PlayerHandle> self(this);

  ioPool()->start([self, urlUtf8, gen, hardwareDecode, d3d11Device,
                   performanceLog] {
    Player *raw = player_create();
    if (!raw)
      return;

    player_set_hardware_decode(raw, hardwareDecode ? 1 : 0);
    player_set_d3d11_device(raw, d3d11Device);
    player_set_performance_log(raw, performanceLog ? 1 : 0);
    const int rc = player_open(raw, urlUtf8.constData(), "", 0);

    char err[256] = {0};
    player_get_error(raw, err, sizeof(err));
    const PlayerState st = player_get_state(raw);

    std::shared_ptr<Player> p(raw, scheduleDestroy);
    if (rc < 0)
      p.reset(); /* mở lỗi: bỏ đi, nhưng vẫn qua deleter để dọn đúng cách */

    QMetaObject::invokeMethod(
        qApp,
        [self, p, gen, st, e = QString::fromUtf8(err)] {
          /* Người dùng có thể đã đổi url lần nữa trong lúc ta đang mở; kết quả
           * cũ phải bị bỏ, nếu không nó sẽ ghi đè lên lần mở mới hơn. */
          if (!self || self->m_generation != gen)
            return;
          self->publish(p);
          self->setState(st, e);
        },
        Qt::QueuedConnection);
  });
}

void PlayerHandle::pollState() {
  auto p = player();
  if (!p)
    return;

  const PlayerState st = player_get_state(p.get());
  if (st == m_state)
    return;

  char err[256] = {0};
  if (st == PLAYER_STATE_ERROR)
    player_get_error(p.get(), err, sizeof(err));

  setState(st, QString::fromUtf8(err));
}
