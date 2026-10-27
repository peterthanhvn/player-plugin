#include "playback/playerhandle.h"
#include "runtime/playermanager.h"
#include "runtime/applicationshutdown.h"

#include <QCoreApplication>
#include <QDebug>
#include <QPointer>

namespace {

struct StateCallbackContext {
  QPointer<PlayerHandle> handle;
  std::shared_ptr<std::atomic<quint64>> generation;
  Player *player = nullptr;
  std::shared_ptr<std::atomic<bool>> statsGate;
};

std::atomic<quint64> nextPlayerInstanceId{1};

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
  const quint64 generation = context->generation
      ? context->generation->load(std::memory_order_acquire) : 0;
  QMetaObject::invokeMethod(
      qApp,
      [handle, generation, state, error] {
        if (!PlayerManager::instance()->stopping() && handle && handle->m_generation == generation)
          handle->setState(state, error);
      },
      Qt::QueuedConnection);
}

void PlayerHandle::coreStatsCallback(void *userData,
                                     const PlayerStatsReport *report) {
  auto *context = static_cast<StateCallbackContext *>(userData);
  if (!context || !report)
    return;

  /* Cổng cuối cho report đã bắt đầu trước lúc mask runtime bị tắt: overlay tắt
   * thì không dựng QVariantMap và không post event nào. */
  if (!context->statsGate ||
      !context->statsGate->load(std::memory_order_acquire))
    return;

  QVariantMap map;
  map.insert(QStringLiteral("width"), report->width);
  map.insert(QStringLiteral("height"), report->height);
  map.insert(QStringLiteral("decode_backend"),
             QString::fromLatin1(
                 player_decode_backend_name(report->decode_backend)));
  map.insert(QStringLiteral("video_decode_fps"), report->video_decode_fps);
  map.insert(QStringLiteral("video_display_fps"), report->video_display_fps);
  map.insert(QStringLiteral("bitrate_kbps"), report->bitrate_kbps);
  map.insert(QStringLiteral("vpkt_queue"), report->vpkt_queue);
  map.insert(QStringLiteral("apkt_queue"), report->apkt_queue);
  map.insert(QStringLiteral("vframe_queue"), report->vframe_queue);
  map.insert(QStringLiteral("aframe_queue"), report->aframe_queue);
  map.insert(QStringLiteral("total_bytes"), qlonglong(report->total_bytes));
  map.insert(QStringLiteral("frames_decoded"), report->frames_decoded);
  map.insert(QStringLiteral("frames_displayed"), report->frames_displayed);
  map.insert(QStringLiteral("frames_superseded"), report->frames_superseded);
  map.insert(QStringLiteral("drops_early"), report->drops_early);
  map.insert(QStringLiteral("drops_late"), report->drops_late);
  map.insert(QStringLiteral("drops_queue"), report->drops_queue);
  map.insert(QStringLiteral("packets_per_second"), report->packets_per_second);
  map.insert(QStringLiteral("frames_decoded_per_second"),
             report->frames_decoded_per_second);

  const QPointer<PlayerHandle> handle = context->handle;
  const quint64 generation = context->generation
      ? context->generation->load(std::memory_order_acquire) : 0;
  QMetaObject::invokeMethod(
      qApp,
      [handle, generation, map] {
        if (!PlayerManager::instance()->stopping() && handle && handle->m_generation == generation)
          emit handle->statsUpdated(map);
      },
      Qt::QueuedConnection);
}

void PlayerHandle::setStatsEnabled(bool enabled, int intervalMs) {
  const int boundedInterval = qBound(100, intervalMs, 60000);
  m_statsIntervalMs->store(boundedInterval, std::memory_order_release);
  m_statsGate->store(enabled, std::memory_order_release);
  auto lease = acquirePlayer();
  if (lease) {
    player_configure_stats(lease.get(), boundedInterval,
                           enabled ? PLAYER_STATS_ALL : PLAYER_STATS_NONE);
  }
}

namespace {

/* The manager owns asynchronous destruction; callback context stays alive
 * through the native stop/join and destroy sequence. */
void scheduleDestroy(Player *p, std::shared_ptr<AudioBridge> bridge,
                     std::shared_ptr<StateCallbackContext> stateContext) {
  if (!p)
    return;
  PlayerManager::instance()->destroyPlayer(p,[p, bridge = std::move(bridge),
                   stateContext = std::move(stateContext)] {
    /* Context được giữ sống đến hết player_destroy. Dừng/join các thread trước
     * rồi mới tháo callback để không ghi đồng thời với player_set_state(). */
    bridge->detach();
    player_stop(p);
    player_set_state_callback(p, nullptr, nullptr);
    player_set_audio_callback(p, nullptr, nullptr);
  });
}
} // namespace

PlayerHandle::PlayerHandle(QObject *parent) : QObject(parent) {
  ApplicationShutdown::instance()->installQuitHandler();
  connect(PlayerManager::instance(),&PlayerManager::shutdownRequested,
          this,&PlayerHandle::shutdown);
}
void PlayerHandle::shutdown() {
  ++m_generation;
  m_hasPendingOpen=false;
  m_pendingReopen=false;
  m_statsGate->store(false,std::memory_order_release);
  AudioOutputManager::instance()->deactivate(this);
  QWriteLocker access(m_accessLock.get());
  QMutexLocker pointers(&m_mutex);
  m_player.reset();
  m_ownedPlayer.reset();
  m_audioBridge.reset();
}


PlayerHandle::PlayerLease::PlayerLease(const PlayerHandle *owner)
    : m_lock(owner->m_accessLock) {
  m_lock->lockForRead();
  m_locked = true;
  QMutexLocker guard(&owner->m_mutex);
  m_player = owner->m_player;
}

PlayerHandle::PlayerLease::PlayerLease(PlayerLease &&other) noexcept
    : m_lock(std::move(other.m_lock)), m_player(std::move(other.m_player)),
      m_locked(other.m_locked) {
  other.m_locked = false;
}

PlayerHandle::PlayerLease::~PlayerLease() {
  m_player.reset();
  if (m_locked)
    m_lock->unlock();
}

PlayerHandle::~PlayerHandle() {
  /* Chỉ thả tham chiếu. Deleter lo phần còn lại trên pool, nên destructor không
   * chặn — quan trọng khi đóng một lưới 40 camera cùng lúc. */
  QWriteLocker access(m_accessLock.get());
  QMutexLocker pointers(&m_mutex);
  m_player.reset();
  m_ownedPlayer.reset();
}

PlayerHandle::PlayerLease PlayerHandle::acquirePlayer() const {
  return PlayerLease(this);
}

std::shared_ptr<AudioBridge> PlayerHandle::audioBridge() const {
  QMutexLocker lock(&m_mutex);
  return m_audioBridge;
}

bool PlayerHandle::audioSpec(int *freq, int *channels, int *format,
                             int *bytesPerSecond) const {
  auto lease = acquirePlayer();
  return lease && player_get_audio_spec(lease.get(), freq, channels, format,
                                        bytesPerSecond) == 0;
}

bool PlayerHandle::isRealtime() const {
  auto lease = acquirePlayer();
  return lease && player_is_realtime(lease.get()) != 0;
}

void PlayerHandle::setOutputSize(int width, int height) {
  m_outputWidth = qMax(0, width);
  m_outputHeight = qMax(0, height);
  auto lease = acquirePlayer();
  if (lease)
    player_set_output_size(lease.get(), m_outputWidth, m_outputHeight);
}

void PlayerHandle::setViewRect(const PlayerViewRect &view) {
  m_viewRect = view;
  auto lease = acquirePlayer();
  if (lease)
    player_set_view_rect(lease.get(), &m_viewRect);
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

void PlayerHandle::updateDecodeStatus(Player *player) {
  QString backend = QStringLiteral("software");
  QString reason;
  if (player) {
    backend = QString::fromLatin1(
        player_decode_backend_name(player_get_decode_backend(player)));
    char buf[192] = {0};
    player_get_fallback_reason(player, buf, sizeof(buf));
    reason = QString::fromUtf8(buf);
  }
  if (backend == m_decodeBackend && reason == m_fallbackReason)
    return;
  m_decodeBackend = backend;
  m_fallbackReason = reason;
  emit decodeBackendChanged();
}

void PlayerHandle::refreshStatus() {
  QString backend = QStringLiteral("software");
  QString reason;
  bool hasAudio = false;
  int freq = 0, channels = 0, format = 0, bytesPerSecond = 0;
  {
    auto lease = acquirePlayer();
    if (!lease)
      return;
    backend = QString::fromLatin1(player_decode_backend_name(
        player_get_decode_backend(lease.get())));
    char buf[192] = {0};
    player_get_fallback_reason(lease.get(), buf, sizeof(buf));
    reason = QString::fromUtf8(buf);
    hasAudio = player_get_audio_spec(lease.get(), &freq, &channels, &format,
                                     &bytesPerSecond) == 0 &&
               freq > 0 && channels > 0;
  }

  /* Lease đã thả trước emit: slot QML có thể đổi source và lấy write lock. */
  if (backend != m_decodeBackend || reason != m_fallbackReason) {
    m_decodeBackend = backend;
    m_fallbackReason = reason;
    emit decodeBackendChanged();
  }
  if (hasAudio != m_hasAudio || freq != m_audioSampleRate ||
      channels != m_audioChannels) {
    m_hasAudio = hasAudio;
    m_audioSampleRate = hasAudio ? freq : 0;
    m_audioChannels = hasAudio ? channels : 0;
    emit audioInfoChanged();
  }
}

void PlayerHandle::updateAudioStatus(Player *player) {
  int freq = 0, channels = 0, format = 0, bytesPerSecond = 0;
  const bool hasAudio = player && player_get_audio_spec(
      player, &freq, &channels, &format, &bytesPerSecond) == 0 &&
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
  if(PlayerManager::instance()->stopping())return;
  ++m_generation;
  m_pendingRequest = request;
  m_pendingReopen = false;
  m_hasPendingOpen = true;
  emit diagnosticChanged();

  if (!request.url.isEmpty())
    setState(m_ownedPlayer ? PLAYER_STATE_SWITCHING : PLAYER_STATE_OPENING,
             QString());

  if (!m_openInProgress)
    startPendingOpen();
}

void PlayerHandle::reopen() {
  if(PlayerManager::instance()->stopping())return;
  /* Không gate bằng isRealtime(): cờ đó chỉ có sau lần mở thành công, và lease
   * bị ẩn trong lúc open đang chạy. */
  if (!m_hasAppliedConfig || m_appliedConfig.request.url.isEmpty() ||
      m_appliedConfig.request.urlSource == URL_SOURCE_VIDEOPLAYBACK)
    return;

  ++m_generation;
  m_pendingRequest = m_appliedConfig.request;
  m_pendingReopen = true;
  m_hasPendingOpen = true;
  setState(PLAYER_STATE_OPENING, QString());
  emit diagnosticChanged();
  if (!m_openInProgress)
    startPendingOpen();
}

void PlayerHandle::startPendingOpen() {
  if (PlayerManager::instance()->stopping() || m_openInProgress || !m_hasPendingOpen)
    return;

  const PlayerOpenRequest request = m_pendingRequest;
  const bool reconnect = m_pendingReopen;
  const quint64 gen = m_generation;
  m_hasPendingOpen = false;
  m_pendingReopen = false;
  m_openInProgress = true;

  std::shared_ptr<Player> persistentPlayer;
  std::shared_ptr<AudioBridge> audioBridge;
  std::shared_ptr<std::atomic<quint64>> callbackGeneration;
  quint64 playerInstanceId = 0;
  {
    QWriteLocker access(m_accessLock.get());
    QMutexLocker pointers(&m_mutex);
    persistentPlayer = m_ownedPlayer;
    audioBridge = m_audioBridge;
    callbackGeneration = m_callbackGeneration;
    playerInstanceId = m_playerInstanceId;
    /* Writer đợi mọi PlayerLease hiện tại kết thúc rồi mới ẩn Player. Từ đây
     * reader mới chỉ nhận nullptr cho tới khi operation hoàn tất. */
    m_player.reset();
  }
  updateAudioStatus(nullptr);
  updateDecodeStatus(nullptr);

  RuntimeConfig config;
  config.request = request;
  config.decodeMode = m_decodeMode;
  config.softwareThreads = m_softwareThreads;
  config.d3d11Device = m_d3d11Device;
  config.performanceLog = m_performanceLog;
  config.maxRenderFps = m_maxRenderFps;
  const RuntimeConfig appliedConfig = m_appliedConfig;
  const bool hasAppliedConfig = m_hasAppliedConfig;
  QPointer<PlayerHandle> self(this);

  PlayerManager::instance()->submitOpen([
      self, config, appliedConfig, hasAppliedConfig, reconnect, gen,
      statsGate = m_statsGate, statsIntervalMs = m_statsIntervalMs,
      persistentPlayer = std::move(persistentPlayer),
      audioBridge = std::move(audioBridge),
      callbackGeneration = std::move(callbackGeneration),
      playerInstanceId]() mutable {
    auto p = std::move(persistentPlayer);

    if (!p) {
      Player *raw = PlayerManager::instance()->createPlayer();
      if (raw) {
        audioBridge = std::make_shared<AudioBridge>();
        audioBridge->setUrl(config.request.url.toUtf8());
        callbackGeneration =
            std::make_shared<std::atomic<quint64>>(gen);
        auto stateContext = std::make_shared<StateCallbackContext>();
        stateContext->handle = self;
        stateContext->generation = callbackGeneration;
        stateContext->player = raw;
        player_set_audio_callback(raw, audioCallback, audioBridge.get());
        player_set_state_callback(raw, PlayerHandle::coreStateCallback,
                                  stateContext.get());
        /* Callback pointer/context sống cố định theo Player. Mask và interval
         * có thể đổi an toàn qua player_configure_stats(). */
        stateContext->statsGate = statsGate;
        player_set_stats_callback(raw, PlayerHandle::coreStatsCallback,
                                  stateContext.get(),
                                  statsIntervalMs->load(std::memory_order_acquire),
                                  statsGate->load(std::memory_order_acquire)
                                      ? PLAYER_STATS_ALL
                                      : PLAYER_STATS_NONE);
        p = std::shared_ptr<Player>(
            raw, [audioBridge, stateContext](Player *player) {
              scheduleDestroy(player, audioBridge, stateContext);
            });
        audioBridge->setPlayer(p);
        playerInstanceId = nextPlayerInstanceId.fetch_add(1);
      }
    } else {
      callbackGeneration->store(gen, std::memory_order_release);
    }

    int rc = -1;
    PlayerState state = PLAYER_STATE_ERROR;
    QString error = QStringLiteral("player_create failed");
    const bool emptyRequest = config.request.url.isEmpty();
    quint64 frameSequenceCutoff = 0;

    if (p && !PlayerManager::instance()->stopping()) {
      Player *raw = p.get();
      if (emptyRequest) {
        player_stop(raw);
        frameSequenceCutoff = player_latest_seq(raw);
        rc = 0;
        state = PLAYER_STATE_IDLE;
        error.clear();
      } else if (reconnect) {
        frameSequenceCutoff = player_latest_seq(raw);
        callbackGeneration->store(gen, std::memory_order_release);
        rc = player_reopen(raw, nullptr, config.request.seekTime);
        char buf[256] = {0};
        player_get_error(raw, buf, sizeof(buf));
        error = QString::fromUtf8(buf);
        state = player_get_state(raw);
      } else {
        const bool sameMedia = hasAppliedConfig &&
            appliedConfig.request.url == config.request.url &&
            appliedConfig.request.source == config.request.source &&
            appliedConfig.request.urlSource == config.request.urlSource;
        const bool samePipeline = hasAppliedConfig &&
            appliedConfig.decodeMode == config.decodeMode &&
            appliedConfig.softwareThreads == config.softwareThreads &&
            appliedConfig.d3d11Device == config.d3d11Device &&
            appliedConfig.performanceLog == config.performanceLog;
        const PlayerState previousState = player_get_state(raw);
        const bool activeState = previousState == PLAYER_STATE_PLAYING ||
                                 previousState == PLAYER_STATE_PAUSED ||
                                 previousState == PLAYER_STATE_NODATA;
        const bool playbackEnded = !player_is_realtime(raw) &&
            (previousState == PLAYER_STATE_STOPPED ||
             previousState == PLAYER_STATE_EOF);
        const bool fastPath = sameMedia && samePipeline &&
                              (activeState || playbackEnded);

        // qInfo().nospace()
        //     << "[PLAYER_OPEN_PATH] player=" << playerInstanceId
        //     << " generation=" << gen
        //     << " path=" << (fastPath ? "fast" : "full")
        //     << " url=" << config.request.url;

        if (!fastPath) {
          /* Chỉ teardown khi source/pipeline thực sự đổi hoặc stream cũ không
           * còn đủ điều kiện cho duplicate live/playback fast path. */
          player_stop(raw);
          /* Tất cả producer source cũ đã join; cutoff lấy tại đây bảo đảm
           * không còn frame cũ nào có thể xuất hiện với seq lớn hơn mốc. */
          frameSequenceCutoff = player_latest_seq(raw);
          player_set_decode_mode(raw, config.decodeMode);
          if (config.decodeMode == PLAYER_DECODE_MODE_SOFTWARE_ONLY ||
              config.decodeMode == PLAYER_DECODE_MODE_AUTO) {
            const QByteArray threads =
                QByteArray::number(config.softwareThreads);
            player_set_opt(raw, "decoder_threads", threads.constData());
          }
          player_set_d3d11_device(raw, config.d3d11Device);
          player_set_max_render_fps(raw, config.maxRenderFps);
          player_set_performance_log(raw, config.performanceLog ? 1 : 0);
        }

        const QByteArray url = config.request.url.toUtf8();
        rc = player_open(raw, url.constData(), config.request.seekTime,
                         config.request.source, config.request.urlSource);
        if (fastPath)
          frameSequenceCutoff = player_latest_seq(raw);
        char buf[256] = {0};
        player_get_error(raw, buf, sizeof(buf));
        error = QString::fromUtf8(buf);
        state = player_get_state(raw);
      }
    }

    PlayerManager::instance()->postResult(
        [self, p, audioBridge, callbackGeneration, config, playerInstanceId,
         gen, frameSequenceCutoff, rc, state, error, emptyRequest, reconnect] {
          if (self)
            self->finishOpen(
                p, audioBridge, callbackGeneration, config, playerInstanceId,
                gen, frameSequenceCutoff, rc, state, error, emptyRequest,
                reconnect);
        });
  });
}

void PlayerHandle::finishOpen(
    const std::shared_ptr<Player> &p,
    const std::shared_ptr<AudioBridge> &audioBridge,
    const std::shared_ptr<std::atomic<quint64>> &callbackGeneration,
    const RuntimeConfig &config, quint64 playerInstanceId, quint64 gen,
    quint64 frameSequenceCutoff, int result, PlayerState state,
    const QString &error, bool emptyRequest, bool reconnect) {
  if(PlayerManager::instance()->stopping())return;
  if (p && !m_ownedPlayer) {
    {
      QMutexLocker lock(&m_mutex);
      m_ownedPlayer = p;
      m_audioBridge = audioBridge;
      m_callbackGeneration = callbackGeneration;
      m_playerInstanceId = playerInstanceId;
    }
    emit diagnosticChanged();
  }

  m_openInProgress = false;
  const bool current = gen == m_generation && !m_hasPendingOpen;
  if (current) {
    emit sourceSwitchStarted(frameSequenceCutoff);
    if (reconnect && p) {
      /* Even an immediate reopen failure must keep the persistent Player
       * reachable: the next backoff attempt reuses it. Its process thread and
       * queue primitives are still valid by player_reopen() contract. */
      player_configure_stats(
          p.get(), m_statsIntervalMs->load(std::memory_order_acquire),
          m_statsGate->load(std::memory_order_acquire)
              ? PLAYER_STATS_ALL
              : PLAYER_STATS_NONE);
      player_set_output_size(p.get(), m_outputWidth, m_outputHeight);
      player_set_view_rect(p.get(), &m_viewRect);
      publish(p, audioBridge);
      updateDecodeStatus(p.get());
      updateAudioStatus(p.get());
    } else if (!emptyRequest && result >= 0) {
      player_configure_stats(
          p.get(), m_statsIntervalMs->load(std::memory_order_acquire),
          m_statsGate->load(std::memory_order_acquire)
              ? PLAYER_STATS_ALL
              : PLAYER_STATS_NONE);
      player_set_output_size(p.get(), m_outputWidth, m_outputHeight);
      player_set_view_rect(p.get(), &m_viewRect);
      publish(p, audioBridge);
      m_appliedConfig = config;
      m_hasAppliedConfig = true;
      updateDecodeStatus(p.get());
      updateAudioStatus(p.get());
    } else {
      publish(nullptr, audioBridge);
      updateDecodeStatus(nullptr);
      updateAudioStatus(nullptr);
      if (emptyRequest)
        m_hasAppliedConfig = false;
    }
    setState(emptyRequest ? PLAYER_STATE_IDLE : state, error);
  }

  if (m_hasPendingOpen)
    startPendingOpen();
}
