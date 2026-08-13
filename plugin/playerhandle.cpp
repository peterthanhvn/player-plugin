#include "playerhandle.h"

#include <QCoreApplication>
#include <QPointer>
#include <QThreadPool>

namespace {

struct StateCallbackContext {
  QPointer<PlayerHandle> handle;
  quint64 generation = 0;
  Player *player = nullptr;
};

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
void audioCallback(void *userData, const PlayerAudioFrame *frame) {
  if (auto *bridge = static_cast<AudioBridge *>(userData))
    bridge->push(frame);
}
} // namespace

void PlayerHandle::coreStateCallback(void *userData, PlayerState state) {
  auto *context = static_cast<StateCallbackContext *>(userData);
  if (!context)
    return;

  QString error;
  if (state == PLAYER_STATE_ERROR && context->player) {
    char buf[256] = {0};
    player_get_error(context->player, buf, sizeof(buf));
    error = QString::fromUtf8(buf);
  }

  /* Callback chạy trên read/decode thread. Mọi QObject state và signal phải
   * quay về GUI thread; generation loại callback còn xếp hàng của URL cũ. */
  const QPointer<PlayerHandle> handle = context->handle;
  const quint64 generation = context->generation;
  QMetaObject::invokeMethod(
      qApp,
      [handle, generation, state, error] {
        if (handle && handle->m_generation == generation)
          handle->setState(state, error);
      },
      Qt::QueuedConnection);
}

namespace {

void scheduleDestroy(Player *p, std::shared_ptr<AudioBridge> bridge,
                     std::shared_ptr<StateCallbackContext> stateContext) {
  if (!p)
    return;
  ioPool()->start([p, bridge = std::move(bridge),
                   stateContext = std::move(stateContext)] {
    /* Context được giữ sống đến hết player_destroy. Dừng/join các thread trước
     * rồi mới tháo callback để không ghi đồng thời với player_set_state(). */
    bridge->detach();
    player_stop(p);
    player_set_state_callback(p, nullptr, nullptr);
    player_set_audio_callback(p, nullptr, nullptr);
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

std::shared_ptr<AudioBridge> PlayerHandle::audioBridge() const {
  QMutexLocker lock(&m_mutex);
  return m_audioBridge;
}

bool PlayerHandle::audioSpec(int *freq, int *channels, int *format,
                             int *bytesPerSecond) const {
  auto p = player();
  return p && player_get_audio_spec(p.get(), freq, channels, format,
                                    bytesPerSecond) == 0;
}

bool PlayerHandle::isRealtime() const {
  auto p = player();
  return p && player_is_realtime(p.get()) != 0;
}

void PlayerHandle::publish(const std::shared_ptr<Player> &p,
                           const std::shared_ptr<AudioBridge> &audioBridge) {
  QMutexLocker lock(&m_mutex);
  m_player = p;
  m_audioBridge = audioBridge;
}

void PlayerHandle::setState(PlayerState st, const QString &err) {
  if (m_state == st && m_error == err)
    return;
  m_state = st;
  m_error = err;
  emit stateChanged(st);
}

void PlayerHandle::updateDecodeStatus(const std::shared_ptr<Player> &p) {
  QString backend = QStringLiteral("software");
  QString reason;
  if (p) {
    backend = QString::fromLatin1(
        player_decode_backend_name(player_get_decode_backend(p.get())));
    char buf[192] = {0};
    player_get_fallback_reason(p.get(), buf, sizeof(buf));
    reason = QString::fromUtf8(buf);
  }
  if (backend == m_decodeBackend && reason == m_fallbackReason)
    return;
  m_decodeBackend = backend;
  m_fallbackReason = reason;
  emit decodeBackendChanged();
}

void PlayerHandle::refreshStatus() {
  auto p = player();
  if (!p)
    return;
  updateDecodeStatus(p);
  updateAudioStatus(p);
}

void PlayerHandle::updateAudioStatus(const std::shared_ptr<Player> &p) {
  int freq = 0, channels = 0, format = 0, bytesPerSecond = 0;
  const bool hasAudio = p && player_get_audio_spec(
      p.get(), &freq, &channels, &format, &bytesPerSecond) == 0 &&
      freq > 0 && channels > 0;
  if (hasAudio == m_hasAudio && freq == m_audioSampleRate &&
      channels == m_audioChannels)
    return;
  m_hasAudio = hasAudio;
  m_audioSampleRate = hasAudio ? freq : 0;
  m_audioChannels = hasAudio ? channels : 0;
  emit audioInfoChanged();
}

void PlayerHandle::open(const PlayerOpenRequest &request) {
  const quint64 gen = ++m_generation;

  /* Thả player cũ trước: deleter đẩy player_close sang pool, không chặn ở đây. */
  publish(nullptr);
  updateAudioStatus(nullptr);

  if (request.url.isEmpty()) {
    updateDecodeStatus(nullptr);
    setState(PLAYER_STATE_IDLE, QString());
    return;
  }

  setState(PLAYER_STATE_OPENING, QString());

  const QByteArray       urlUtf8 = request.url.toUtf8();
  const double           seekTime = request.seekTime;
  const PlayerSourceType source = request.source;
  const URLSourceType    urlSource = request.urlSource;
  const bool             hardwareDecode = m_hardwareDecode;
  const PlayerDecodeMode decodeMode = m_decodeMode;
  const double swBudget = m_swBudget;
  const int softwareThreads = m_softwareThreads;
  const double hwBudget = m_hwBudget;
  void                  *d3d11Device = m_d3d11Device;
  const bool             performanceLog = m_performanceLog;
  QPointer<PlayerHandle> self(this);

  ioPool()->start([self, urlUtf8, seekTime, source, urlSource, gen,
                   hardwareDecode, decodeMode, swBudget,
                   softwareThreads, hwBudget,
                   d3d11Device, performanceLog] {
    Player *raw = player_create();
    if (!raw) {
      QMetaObject::invokeMethod(
          qApp,
          [self, gen] {
            if (self && self->m_generation == gen)
              self->setState(PLAYER_STATE_ERROR,
                             QStringLiteral("player_create failed"));
          },
          Qt::QueuedConnection);
      return;
    }

    auto audioBridge = std::make_shared<AudioBridge>();
    auto stateContext = std::make_shared<StateCallbackContext>();
    stateContext->handle = self;
    stateContext->generation = gen;
    stateContext->player = raw;
    player_set_audio_callback(raw, audioCallback, audioBridge.get());
    player_set_state_callback(raw, PlayerHandle::coreStateCallback,
                              stateContext.get());

    (void)hardwareDecode;
    player_configure_decode_scheduler(swBudget, hwBudget);
    player_set_decode_mode(raw, decodeMode);
    if (decodeMode == PLAYER_DECODE_MODE_SOFTWARE_ONLY ||
        decodeMode == PLAYER_DECODE_MODE_AUTO) {
      QByteArray threads = QByteArray::number(softwareThreads);
      player_set_opt(raw, "decoder_threads", threads.constData());
    }
    player_set_d3d11_device(raw, d3d11Device);
    player_set_performance_log(raw, performanceLog ? 1 : 0);
    const int rc = player_open(raw, urlUtf8.constData(), seekTime,
                               source, urlSource);

    char err[256] = {0};
    player_get_error(raw, err, sizeof(err));
    const PlayerState st = player_get_state(raw);

    std::shared_ptr<Player> p(
        raw, [audioBridge, stateContext](Player *player) {
          scheduleDestroy(player, audioBridge, stateContext);
        });
    audioBridge->setPlayer(p);
    if (rc < 0)
      p.reset(); /* mở lỗi: bỏ đi, nhưng vẫn qua deleter để dọn đúng cách */

    QMetaObject::invokeMethod(
        qApp,
        [self, p, audioBridge, gen, st, e = QString::fromUtf8(err)] {
          /* Người dùng có thể đã đổi url lần nữa trong lúc ta đang mở; kết quả
           * cũ phải bị bỏ, nếu không nó sẽ ghi đè lên lần mở mới hơn. */
          if (!self || self->m_generation != gen)
            return;
          self->publish(p, p ? audioBridge : nullptr);
          self->updateDecodeStatus(p);
          self->updateAudioStatus(p);
          self->setState(st, e);
        },
        Qt::QueuedConnection);
  });
}
