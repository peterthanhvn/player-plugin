#include "qml/videoitem.h"
#include "runtime/playermanager.h"

#include "render/renderclock.h"
#include "render/softwarevideonode.h"
#include "render/videogeometry.h"
#include "render/videonode.h"

#include <QMetaObject>
#include <QPointer>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QSGRendererInterface>
#include <QUrl>
#include <QUrlQuery>
#include <QtMath>

namespace {

PlayerSourceType parsePlayerSource(const QVariant &value) {
  const int source = value.toInt();
  if (source >= PLAYER_SOURCE_AUTO && source <= PLAYER_SOURCE_CLIENT)
    return static_cast<PlayerSourceType>(source);
  return PLAYER_SOURCE_AVFORMAT;
}

URLSourceType parseUrlSource(const QVariant &value) {
  const int source = value.toInt();
  if (source >= URL_SOURCE_AUTO && source <= URL_SOURCE_VIDEOPLAYBACK)
    return static_cast<URLSourceType>(source);
  return URL_SOURCE_AUTO;
}

} // namespace


VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  connect(PlayerManager::instance(),&PlayerManager::shutdownRequested,this,[this] {
    cancelReconnect();
    AudioOutputManager::instance()->deactivate(&m_handle);
    RenderClock::instance()->unregisterItem(this);
    m_keepLastFrame.store(false);
    update();
  });

  m_disconnectDebounce.setSingleShot(true);
  m_reconnectTimer.setSingleShot(true);
  connect(&m_disconnectDebounce, &QTimer::timeout, this, [this] {
    if (m_cameraState != QStringLiteral("DISCONNECTED"))
      return;
    const QByteArray url = m_openRequest.url.toUtf8();
    PLAYER_DIAGNOSTIC_LOG(
        PLAYER_LOG_LEVEL_WARNING, "lifecycle",
        "camera disconnect confirmed; reconnect suspended url=%s",
        url.constData());
    m_reconnectTimer.stop();
    AudioOutputManager::instance()->deactivate(&m_handle);
    m_keepLastFrame.store(true);
  });
  connect(&m_reconnectTimer, &QTimer::timeout, this,
          &VideoItem::attemptReconnect);

  connect(&m_handle, &PlayerHandle::stateChanged, this,
          [this](PlayerState playerState) {
    const QByteArray url = m_openRequest.url.toUtf8();
    PLAYER_DIAGNOSTIC_LOG(
        PLAYER_LOG_LEVEL_INFO, "lifecycle",
        "stateChanged=%d url=%s",
        int(playerState), url.constData());
    if (playerState == PLAYER_STATE_EOF ||
        playerState == PLAYER_STATE_ERROR ||
        playerState == PLAYER_STATE_STOPPED ||
        playerState == PLAYER_STATE_IDLE)
      AudioOutputManager::instance()->deactivate(&m_handle);
    /* PlayerState is an engine fact: forward it unchanged. cameraState only
     * gates reconnect policy and never manufactures a Player transition. */
    emit stateChanged(state());
    emit playerStateChanged(int(playerState));
    if (playerState == PLAYER_STATE_PLAYING) {
      cancelReconnect();
      applySpeed();          /* player mới -> đặt lại tốc độ người dùng đã chọn */
      emit pausedChanged();
    }
    if (playerState == PLAYER_STATE_IDLE ||
        playerState == PLAYER_STATE_STOPPED ||
        playerState == PLAYER_STATE_ERROR ||
        playerState == PLAYER_STATE_EOF) {
      /* Hết video: thôi giữ hình cuối, và ép vẽ lại — maybeUpdate đã tắt vì
       * không còn lease nên không còn nhịp nào khác để xoá node. */
      const bool waitingForCamera =
          !m_openRequest.url.isEmpty() &&
          (m_cameraState == QStringLiteral("CONNECTED") ||
           m_cameraState == QStringLiteral("DISCONNECTED"));
      m_keepLastFrame.store(waitingForCamera);
      update();
    }
    if ((playerState == PLAYER_STATE_ERROR ||
         playerState == PLAYER_STATE_EOF ||
         playerState == PLAYER_STATE_STOPPED ||
         playerState == PLAYER_STATE_NODATA) &&
        m_cameraState == QStringLiteral("CONNECTED"))
      scheduleReconnect(false);
    refreshSourceInfo();
  });
  connect(&m_handle, &PlayerHandle::decodeBackendChanged, this,
          &VideoItem::decodeBackendChanged);
  connect(&m_handle, &PlayerHandle::audioInfoChanged, this, [this] {
    emit audioInfoChanged();
    AudioOutputManager::instance()->refresh(&m_handle);
  });
  connect(&m_handle, &PlayerHandle::diagnosticChanged, this,
          &VideoItem::diagnosticChanged);
  connect(&m_handle, &PlayerHandle::statsUpdated, this,
          &VideoItem::statsUpdated);
  connect(&m_handle, &PlayerHandle::sourceSwitchStarted, this,
          [this](quint64 cutoff) { m_shownSeq.store(cutoff); });
  connect(AudioOutputManager::instance(),
          &AudioOutputManager::activeHandleChanged, this,
          &VideoItem::audioActiveChanged);

  RenderClock::instance()->registerItem(this, m_maxRenderFps);
  m_handle.setMaxRenderFps(m_maxRenderFps);
}

VideoItem::~VideoItem() {
  AudioOutputManager::instance()->deactivate(&m_handle);
  RenderClock::instance()->unregisterItem(this);
}

bool VideoItem::audioActive() const {
  return AudioOutputManager::instance()->isActive(&m_handle);
}

void VideoItem::setAudioActive(bool active) {
  if (active == audioActive())
    return;
  if (active)
    AudioOutputManager::instance()->activate(&m_handle, m_volume, m_muted);
  else
    AudioOutputManager::instance()->deactivate(&m_handle);
}

void VideoItem::setVolume(int volume) {
  volume = qBound(0, volume, 100);
  if (m_volume == volume)
    return;
  m_volume = volume;
  AudioOutputManager::instance()->setVolume(&m_handle, volume);
  emit volumeChanged();
}

void VideoItem::setMuted(bool muted) {
  if (m_muted == muted)
    return;
  m_muted = muted;
  AudioOutputManager::instance()->setMuted(&m_handle, muted);
  emit mutedChanged();
}

VideoItem::State VideoItem::state() const {
  switch (m_handle.state()) {
  case PLAYER_STATE_OPENING: return Opening;
  case PLAYER_STATE_PLAYING:
  case PLAYER_STATE_PAUSED:
  case PLAYER_STATE_NODATA:  return Playing;
  case PLAYER_STATE_EOF:     return Ended;
  case PLAYER_STATE_ERROR:   return Error;
  default:                   return Idle;
  }
}

void VideoItem::refreshSourceInfo() {
  int w = 0, h = 0;
  double f = 0.0;
  {
    auto lease = m_handle.acquirePlayer();
    if (!lease)
      return;
    w = player_get_width(lease.get());
    h = player_get_height(lease.get());
    f = player_get_fps(lease.get());
  }

  if (w == m_sourceWidth && h == m_sourceHeight &&
      qFuzzyCompare(f + 1.0, m_fps + 1.0))
    return;

  m_sourceWidth  = w;
  m_sourceHeight = h;
  m_fps          = f;
  markOutputSizeDirty(true);
  updateContentBounds();   /* Auto phụ thuộc kích thước nguồn */
  emit frameGeometryChanged();
}

void VideoItem::setSourceConfig(const QVariantMap &config) {
  if (m_sourceConfig == config)
    return;
  cancelReconnect();
  m_sourceConfig = config;
  m_openRequest.url = config.value(QStringLiteral("url")).toString().trimmed();
  m_openRequest.seekTime = qMax(
      0.0, config.value(QStringLiteral("seekTime"), 0.0).toDouble());
  m_openRequest.source = parsePlayerSource(config.value(
      QStringLiteral("source"), PLAYER_SOURCE_AVFORMAT));
  m_openRequest.urlSource = parseUrlSource(config.value(
      QStringLiteral("urlSource"), URL_SOURCE_AUTO));
  const QString mode = config.value(QStringLiteral("decodeMode"),
                                    QStringLiteral("SOFTWARE_ONLY"))
                           .toString().trimmed().toUpper();
  m_decodeMode = mode == QStringLiteral("HARDWARE_ONLY")
                     ? PLAYER_DECODE_MODE_HARDWARE_ONLY
                     : mode == QStringLiteral("AUTO")
                           ? PLAYER_DECODE_MODE_AUTO
                           : PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  m_hardwareDecode = m_decodeMode != PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  m_handle.setDecodeMode(m_decodeMode);
  m_handle.setSoftwareCodecThreads(
      qMax(1, config.value(QStringLiteral("softwareCodecThreadCount"), 1).toInt()));
  /* Còn url nghĩa là đang ĐỔI nguồn chứ không phải đóng -> giữ hình cuối cho
   * tới khi luồng mới có frame đầu, thay vì chớp trắng. */
  m_keepLastFrame.store(!m_openRequest.url.isEmpty());
  m_firstFrameLogged = false;
  m_unsupportedFrameLogged = false;
  m_positionSeq = 0;
  m_pendingPositionSeq.store(0);
  m_position = 0.0;
  m_duration = -1.0;
  m_seekable = false;
  if (m_recording) {
    /* Player cu bi thay -> ban ghi dang do khong con chu. Bao UI biet thay vi
     * de co treo va nguoi dung tuong van dang ghi. */
    m_recording = false;
    m_recordingPath.clear();
    emit recordingChanged();
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "videoitem",
                     "recording dropped: source changed mid-recording url=%s",
                     m_openRequest.url.toUtf8().constData());
  }
  emit playbackPositionChanged();
  openCurrentSource();
  emit sourceConfigChanged();
  update();
}

void VideoItem::openCurrentSource() {
  if (!m_hardwareDecode || m_deviceProbeStarted.load())
    m_handle.open(m_openRequest);
}

void VideoItem::setHardwareDecode(bool enabled) {
  if (m_hardwareDecode == enabled)
    return;
  m_hardwareDecode = enabled;
  m_handle.setHardwareDecode(enabled);
  emit hardwareDecodeChanged();

  /* Changing pipeline requires reopening the decoder; opening stays off-GUI. */
  if (!m_openRequest.url.isEmpty()) {
    m_keepLastFrame.store(true);
    m_firstFrameLogged = false;
    m_unsupportedFrameLogged = false;
    m_positionSeq = 0;
    m_pendingPositionSeq.store(0);
    m_position = 0.0;
    m_duration = -1.0;
    m_seekable = false;
    emit playbackPositionChanged();
    if (!enabled || m_deviceProbeStarted.load())
      m_handle.open(m_openRequest);
    else
      m_handle.open(PlayerOpenRequest{});
    update();
  }
}

void VideoItem::setPerformanceLog(bool enabled) {
  if (m_performanceLog == enabled)
    return;
  m_performanceLog = enabled;
  m_handle.setPerformanceLog(enabled);
  emit performanceLogChanged();
}

qreal VideoItem::targetAspect() const {
  switch (m_aspectRatioMode) {
  case Auto:
    /* Chưa có frame thì chưa biết tỉ lệ nguồn. Dùng 16:9 để khớp giá trị khởi tạo
     * _original_frame_aspect của FrameModel bên iVMS — nếu không, ô sẽ nhảy tỉ lệ
     * một nhịp ngay khi frame đầu về. */
    if (m_sourceWidth > 0 && m_sourceHeight > 0)
      return qreal(m_sourceWidth) / m_sourceHeight;
    return 16.0 / 9.0;
  case Ratio16x9: return 16.0 / 9.0;
  case Ratio4x3:  return 4.0 / 3.0;
  default:        return -1.0; /* Fit: kéo đầy ô */
  }
}

QRectF VideoItem::contentRect() const {
  const qreal w = width(), h = height();
  if (w <= 0 || h <= 0)
    return QRectF();

  const qreal aspect = targetAspect();
  if (aspect <= 0)
    return QRectF(0, 0, w, h);

  if (w / h > aspect) {
    const qreal cw = h * aspect;
    return QRectF((w - cw) / 2, 0, cw, h);
  }
  const qreal ch = w / aspect;
  return QRectF(0, (h - ch) / 2, w, ch);
}

void VideoItem::setAspectRatioMode(int mode) {
  if (mode < Fit || mode > Ratio4x3)
    mode = Fit;
  if (m_aspectRatioMode == mode)
    return;
  m_aspectRatioMode = mode;
  markOutputSizeDirty();
  emit aspectRatioModeChanged();
  updateContentBounds();
  update();
}

void VideoItem::setCameraState(const QString &state) {
  const QString next =
      state.trimmed().isEmpty() ? QStringLiteral("UNKNOWN")
                                : state.trimmed().toUpper();
  if (m_cameraState == next)
    return;

  const QString previous = m_cameraState;
  m_cameraState = next;
  const QByteArray previousUtf8 = previous.toUtf8();
  const QByteArray nextUtf8 = next.toUtf8();
  const QByteArray url = m_openRequest.url.toUtf8();
  PLAYER_DIAGNOSTIC_LOG(
      PLAYER_LOG_LEVEL_INFO, "lifecycle",
      "camera state=%s->%s player_state=%d url=%s",
      previousUtf8.constData(), nextUtf8.constData(),
      int(m_handle.state()), url.constData());
  emit cameraStateChanged();

  if (next == QStringLiteral("DISCONNECTED")) {
    m_reconnectTimer.stop();
    m_disconnectDebounce.start(750);
  } else if (next == QStringLiteral("CONNECTED")) {
    m_disconnectDebounce.stop();
    scheduleReconnect(true);
  }
}

void VideoItem::cancelReconnect() {
  m_disconnectDebounce.stop();
  m_reconnectTimer.stop();
  m_reconnectAttempt = 0;
}

bool VideoItem::reconnectEligible() const {
  if(PlayerManager::instance()->stopping())return false;
  if (m_cameraState != QStringLiteral("CONNECTED") ||
      m_openRequest.url.isEmpty())
    return false;
  /* Gate theo ý định của request, không theo player_is_realtime(): core chỉ
   * gán realtime SAU khi mở nguồn thành công, nên luồng live lỗi ngay lần mở
   * đầu sẽ không bao giờ đủ điều kiện reconnect. */
  if (m_openRequest.urlSource == URL_SOURCE_VIDEOPLAYBACK)
    return false;
  const PlayerState st = m_handle.state();
  return st == PLAYER_STATE_ERROR || st == PLAYER_STATE_EOF ||
         st == PLAYER_STATE_STOPPED || st == PLAYER_STATE_NODATA;
}

void VideoItem::scheduleReconnect(bool resetBackoff) {
  if (resetBackoff)
    m_reconnectAttempt = 0;
  if (!reconnectEligible() || m_reconnectTimer.isActive())
    return;

  static const int delays[] = {1000, 2000, 5000, 10000, 15000, 30000};
  const int count = int(sizeof(delays) / sizeof(delays[0]));
  const int index = qMin(m_reconnectAttempt, count - 1);
  const int jitter = int(QRandomGenerator::global()->bounded(501u));
  const int delay = delays[index] + jitter;
  const QByteArray url = m_openRequest.url.toUtf8();
  PLAYER_DIAGNOSTIC_LOG(
      PLAYER_LOG_LEVEL_WARNING, "lifecycle",
      "reconnect scheduled attempt=%d delay_ms=%d player_state=%d url=%s",
      m_reconnectAttempt + 1, delay, int(m_handle.state()), url.constData());
  m_reconnectTimer.start(delay);
}

void VideoItem::attemptReconnect() {
  if (!reconnectEligible())
    return;

  ++m_reconnectAttempt;
  const QByteArray url = m_openRequest.url.toUtf8();
  PLAYER_DIAGNOSTIC_LOG(
      PLAYER_LOG_LEVEL_WARNING, "lifecycle",
      "reconnect attempt=%d player_state=%d url=%s",
      m_reconnectAttempt, int(m_handle.state()), url.constData());
  m_keepLastFrame.store(true);
  /* Core finalizes the old remux segment inside player_reopen(); reflect that
   * transition immediately so QML never claims recording survived reconnect. */
  if (m_recording) {
    m_recording = false;
    m_recordingPath.clear();
    emit recordingChanged();
  }

  const QUrl reconnectUrl(m_openRequest.url);
  const QUrlQuery reconnectQuery(reconnectUrl);
  if (reconnectUrl.scheme().compare(QStringLiteral("rtmp"),
                                    Qt::CaseInsensitive) == 0 &&
      reconnectQuery.hasQueryItem(QStringLiteral("session"))) {
    PLAYER_DIAGNOSTIC_LOG(
        PLAYER_LOG_LEVEL_WARNING, "lifecycle",
        "RTMP session expired; requesting fresh streaming token url=%s",
        url.constData());
    emit streamingTokenRefreshRequested(m_openRequest.url);
    /* A changed sourceConfig cancels this timer. If token refresh fails, the
     * normal bounded backoff provides another attempt. */
    scheduleReconnect(false);
    return;
  }
  m_handle.reopen();
}

void VideoItem::setStatsEnabled(bool enabled) {
  if (m_statsEnabled == enabled)
    return;
  m_statsEnabled = enabled;
  m_handle.setStatsEnabled(enabled, m_statsIntervalMs);
  emit statsEnabledChanged();
}

void VideoItem::setStatsIntervalMs(int ms) {
  ms = qBound(100, ms, 60000);
  if (m_statsIntervalMs == ms)
    return;
  m_statsIntervalMs = ms;
  m_handle.setStatsEnabled(m_statsEnabled, m_statsIntervalMs);
  emit statsIntervalMsChanged();
}

void VideoItem::setSpeed(double speed) {
  /* Dai hop le lay theo core (player_set_speed -> av_clipd 0.25..4.0).
   * Kep hep hon core o day chi lam nut 4X cua NavPanel chay o 2x. */
  speed = qBound(0.25, speed, 4.0);
  if (qFuzzyCompare(m_speed, speed))
    return;
  m_speed = speed;
  emit speedChanged();
  applySpeed();
}

void VideoItem::applySpeed() {
  /* Codec/clock được dựng lại khi full reopen dù instance Player được giữ.
   * Áp lại lựa chọn của người dùng khi đổi luồng hoặc seek sang clip khác. */
  auto lease = m_handle.acquirePlayer();
  if (lease)
    player_set_speed(lease.get(), m_speed);
}

bool VideoItem::startRecording(const QString &path) {
  if (path.isEmpty())
    return false;

  /* Remux thuan, khong encode lai — core bat dau o keyframe tiep theo de file
   * doc doc lap duoc. Duong dan phai la UTF-8 vi core nhan const char*. */
  const QByteArray utf8 = path.toUtf8();
  int result = -1;
  {
    auto lease = m_handle.acquirePlayer();
    if (lease)
      result = player_start_recording(lease.get(), utf8.constData());
  }
  if (result != 0) {
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "videoitem",
                     "startRecording failed path=%s url=%s", utf8.constData(),
                     m_openRequest.url.toUtf8().constData());
    return false;
  }
  m_recordingPath = path;
  m_recording = true;
  emit recordingChanged();
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "videoitem",
                   "recording started path=%s url=%s", utf8.constData(),
                   m_openRequest.url.toUtf8().constData());
  return true;
}

QString VideoItem::stopRecording() {
  if (!m_recording)
    return QString();

  const QString path = m_recordingPath;
  bool ok = false;
  {
    auto lease = m_handle.acquirePlayer();
    ok = lease && player_stop_recording(lease.get()) == 0;
  }
  m_recordingPath.clear();
  m_recording = false;
  emit recordingChanged();
  const QByteArray utf8 = path.toUtf8();
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "videoitem",
                   "recording stopped path=%s ok=%d url=%s",
                   utf8.constData(), int(ok),
                   m_openRequest.url.toUtf8().constData());
  /* Tra ve duong dan de UI hien ten file; rong = that bai. */
  return ok ? path : QString();
}

void VideoItem::togglePlay() {
  {
    auto lease = m_handle.acquirePlayer();
    if (!lease)
      return;
    player_toggle_pause(lease.get());
  }
  emit pausedChanged();
}

bool VideoItem::paused() const {
  auto lease = m_handle.acquirePlayer();
  return lease && player_is_paused(lease.get()) != 0;
}

void VideoItem::switchStream(const QVariantMap &config) {
  /* Không phải stub thuần: forward thẳng để phase 1 đổi được luồng main/sub. */
  setSourceConfig(config);
}

/* Giới hạn zoom in, tính lúc nhận thao tác: vùng crop không nhỏ hơn 1/4 số
 * pixel của ô theo chiều rộng — quá đó chỉ còn nội suy. Chặn trên ở 0.5 để
 * nguồn rất nhỏ so với ô vẫn zoom được 2 lần. Core tự áp sàn tuyệt đối 1/32. */
double VideoItem::zoomMinSize() const {
  if (m_sourceWidth <= 0 || m_sourceHeight <= 0)
    return 0.0;
  const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
  const QRectF bounds =
      (m_aspectRatioMode == Ratio16x9 || m_aspectRatioMode == Ratio4x3)
          ? contentRect()
          : boundingRect();
  const QRectF target = videoTargetRect(
      bounds, QSize(m_sourceWidth, m_sourceHeight), m_aspectRatioMode == Auto);
  const double tilePixels = target.width() * dpr;
  return qMin(tilePixels / (4.0 * m_sourceWidth), 0.5);
}

void VideoItem::applyZoomView(const PlayerViewRect &view, const char *kind,
                              int logLevel) {
  const bool changed = !player_view_equal(&view, &m_view);
  m_view = view;
  PLAYER_DIAGNOSTIC_LOG(
      logLevel, "videoitem",
      "zoomDetail kind=%s changed=%d active=%d cx=%.3f cy=%.3f size=%.3f url=%s",
      kind, int(changed), m_view.active, m_view.cx, m_view.cy, m_view.size,
      m_openRequest.url.toUtf8().constData());
  if (!changed)
    return;
  /* Software: core crop trước khi scale và phát lại frame cuối. D3D11: render
   * thread đọc m_view ở lần updatePaintNode kế tiếp. */
  m_handle.setViewRect(m_view);
  update();
  emit zoomDetailViewChanged(m_view.active != 0, m_view.cx, m_view.cy,
                             m_view.size);
}

void VideoItem::zoomDetailRegion(double cx, double cy, double w, double h) {
  PlayerViewRect view = m_view;
  player_view_zoom_region(&view, cx, cy, w, h, zoomMinSize());
  applyZoomView(view, "region", PLAYER_LOG_LEVEL_INFO);
}

void VideoItem::zoomDetailWheel(double cx, double cy, double notches) {
  /* Một cú vuốt touchpad là hàng chục sự kiện: không ghi ở mức INFO. */
  PlayerViewRect view = m_view;
  player_view_zoom_wheel(&view, cx, cy, notches, zoomMinSize());
  applyZoomView(view, "wheel", PLAYER_LOG_LEVEL_DEBUG);
}

void VideoItem::setZoomDetailView(bool active, double cx, double cy,
                                  double size) {
  PlayerViewRect view = m_view;
  player_view_set(&view, active ? 1 : 0, cx, cy, size);
  applyZoomView(view, "set", PLAYER_LOG_LEVEL_INFO);
}

void VideoItem::resetZoomDetail() {
  PlayerViewRect view = m_view;
  player_view_reset(&view);
  applyZoomView(view, "reset", PLAYER_LOG_LEVEL_INFO);
}

void VideoItem::setRenderPath(int path) {
  if (path < RenderAuto || path > RenderShader || path == m_renderPath.load())
    return;
  m_renderPath.store(path);
  emit renderPathChanged();
  update();
}

/* Render thread → GUI thread, only when the value changed. */
void VideoItem::reportPresentPath(const QString &path, const QString &reason) {
  if (path == m_reportedPath && reason == m_reportedReason)
    return;
  m_reportedPath = path;
  m_reportedReason = reason;
  QPointer<VideoItem> self(this);
  QMetaObject::invokeMethod(this, [self, path, reason] {
    if (!self || (self->m_presentPath == path && self->m_presentFallbackReason == reason))
      return;
    self->m_presentPath = path;
    self->m_presentFallbackReason = reason;
    emit self->presentPathChanged();
  }, Qt::QueuedConnection);
}

void VideoItem::setMaxRenderFps(int fps) {
  fps = qBound(1, fps, 240);
  if (m_maxRenderFps == fps)
    return;
  m_maxRenderFps = fps;
  m_handle.setMaxRenderFps(fps);
  RenderClock::instance()->setMaxFps(this, fps);
  emit maxRenderFpsChanged();
}


/*
 * Ba điều kiện, theo thứ tự từ rẻ tới đắt: item có đang hiển thị không, có
 * player không, và đã có frame mới hơn cái đang hiện chưa. Item bị che hoặc
 * ngoài viewport không tốn một byte upload nào.
 */
void VideoItem::consumePendingPosition() {
  const quint64 versionBefore =
      m_pendingPositionVersion.load(std::memory_order_acquire);
  if (versionBefore & 1U)
    return; // render thread is publishing a new snapshot

  const quint64 seq = m_pendingPositionSeq.load(std::memory_order_acquire);
  if (seq == 0 || seq == m_positionSeq)
    return;

  const double position = m_pendingPosition.load(std::memory_order_relaxed);
  const double duration = m_pendingDuration.load(std::memory_order_relaxed);
  const bool seekable = m_pendingSeekable.load(std::memory_order_relaxed);
  const quint64 versionAfter =
      m_pendingPositionVersion.load(std::memory_order_acquire);
  if (versionBefore != versionAfter || (versionAfter & 1U))
    return;

  m_positionSeq = seq;
  m_position = position;
  m_duration = duration;
  m_seekable = seekable;
  emit playbackPositionChanged();
}

void VideoItem::publishFramePosition(
    const PlayerFrameInfo &info, Player *player) {
  m_pendingPositionVersion.fetch_add(1, std::memory_order_acq_rel);
  m_pendingPosition.store(qIsFinite(info.pts) ? info.pts : 0.0,
                          std::memory_order_relaxed);
  m_pendingDuration.store(qIsFinite(info.total_duration)
                              ? info.total_duration
                              : -1.0,
                          std::memory_order_relaxed);
  m_pendingSeekable.store(player_is_seekable(player) != 0,
                          std::memory_order_relaxed);
  m_pendingPositionSeq.store(info.seq, std::memory_order_relaxed);
  m_pendingPositionVersion.fetch_add(1, std::memory_order_release);
}

void VideoItem::updateContentBounds() {
  /* Once a frame has supplied its actual render rectangle, that rectangle is
   * authoritative. Aspect/geometry changes call update(), and the render
   * thread will publish the replacement rectangle when it applies the node. */
  if (m_pendingContentVersion.load(std::memory_order_acquire) != 0)
    return;

  const QRectF r = contentRect();
  if (r.isEmpty())
    return;

  /* floor cho gốc, ceil cho kích thước — y hệt FrameModel.paint bên iVMS, nếu
   * không overlay sẽ lệch 1px so với bản cũ. */
  const int x = int(qFloor(r.x()));
  const int y = int(qFloor(r.y()));
  const int w = int(qCeil(r.width()));
  const int h = int(qCeil(r.height()));

  applyContentBounds(x, y, w, h);
}

void VideoItem::applyContentBounds(int x, int y, int width, int height) {
  if (width <= 0 || height <= 0)
    return;

  if (x == m_contentX && y == m_contentY &&
      width == m_contentW && height == m_contentH)
    return;

  m_contentX = x;
  m_contentY = y;
  m_contentW = width;
  m_contentH = height;
  emit contentBoundsChanged(x, y, width, height);
}

void VideoItem::publishContentBounds(const QRectF &rect) {
  if (rect.isEmpty())
    return;

  const int x = int(qFloor(rect.x()));
  const int y = int(qFloor(rect.y()));
  const int w = int(qCeil(rect.width()));
  const int h = int(qCeil(rect.height()));
  if (m_renderContentBoundsValid && x == m_renderContentX &&
      y == m_renderContentY && w == m_renderContentW &&
      h == m_renderContentH)
    return;

  m_renderContentBoundsValid = true;
  m_renderContentX = x;
  m_renderContentY = y;
  m_renderContentW = w;
  m_renderContentH = h;

  /* Seqlock: render thread is the single writer, GUI thread consumes a
   * coherent rectangle without posting one queued event per video frame. */
  m_pendingContentVersion.fetch_add(1, std::memory_order_acq_rel);
  m_pendingContentX.store(x, std::memory_order_relaxed);
  m_pendingContentY.store(y, std::memory_order_relaxed);
  m_pendingContentW.store(w, std::memory_order_relaxed);
  m_pendingContentH.store(h, std::memory_order_relaxed);
  m_pendingContentVersion.fetch_add(1, std::memory_order_release);

  /* Geometry changes are rare. Queue at most one GUI delivery and let it
   * consume the newest rectangle if several render updates arrive together. */
  if (!m_contentUpdateQueued.exchange(true, std::memory_order_acq_rel)) {
    QMetaObject::invokeMethod(
        this,
        [this] {
          m_contentUpdateQueued.store(false, std::memory_order_release);
          consumePendingContentBounds();
        },
        Qt::QueuedConnection);
  }
}

void VideoItem::consumePendingContentBounds() {
  quint64 before;
  quint64 after;
  int x, y, w, h;
  do {
    before = m_pendingContentVersion.load(std::memory_order_acquire);
    if (!before || (before & 1U))
      return;
    x = m_pendingContentX.load(std::memory_order_relaxed);
    y = m_pendingContentY.load(std::memory_order_relaxed);
    w = m_pendingContentW.load(std::memory_order_relaxed);
    h = m_pendingContentH.load(std::memory_order_relaxed);
    after = m_pendingContentVersion.load(std::memory_order_acquire);
  } while (before != after || (after & 1U));

  if (after == m_consumedContentVersion)
    return;

  m_consumedContentVersion = after;
  applyContentBounds(x, y, w, h);
}

QSize VideoItem::calculatedOutputSize() const {
  const QSize source(m_sourceWidth, m_sourceHeight);
  if (source.isEmpty() || width() <= 0 || height() <= 0)
    return {};
  const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
  const bool keepAspect = m_aspectRatioMode == Auto;
  const QRectF bounds =
      (m_aspectRatioMode == Ratio16x9 || m_aspectRatioMode == Ratio4x3)
          ? contentRect()
          : boundingRect();
  return videoRenderSize(videoTargetRect(bounds, source, keepAspect), source,
                         dpr);
}

void VideoItem::markOutputSizeDirty(bool force) {
  m_outputSizeDirty = true;
  m_outputSizeStableTicks = 0;
  if (force)
    m_forceOutputSizeCommit = true;
}

void VideoItem::updateOutputSize(qint64 nowMs) {
  const QSize calculated = calculatedOutputSize();
  if (calculated.isEmpty())
    return;
  if (calculated != m_pendingOutputSize) {
    m_pendingOutputSize = calculated;
    m_outputSizeChangedAtMs = nowMs;
    m_outputSizeStableTicks = 0;
    m_outputSizeDirty = true;
  } else if (m_outputSizeDirty) {
    ++m_outputSizeStableTicks;
  }

  const bool stable = m_outputSizeStableTicks >= 2 &&
                      nowMs - m_outputSizeChangedAtMs >= 75;
  if (!m_outputSizeDirty || (!m_forceOutputSizeCommit && !stable))
    return;
  if (m_pendingOutputSize != m_appliedOutputSize) {
    m_handle.setOutputSize(m_pendingOutputSize.width(),
                           m_pendingOutputSize.height());
    m_appliedOutputSize = m_pendingOutputSize;
  }
  m_outputSizeDirty = false;
  m_forceOutputSizeCommit = false;
}

bool VideoItem::maybeUpdate(qint64 nowMs) {
  m_handle.refreshStatus();
  consumePendingPosition();
  updateOutputSize(nowMs);

  if (!isVisible() || width() <= 0 || height() <= 0)
    return false;

  {
    auto lease = m_handle.acquirePlayer();
    if (!lease || player_latest_seq(lease.get()) == m_shownSeq.load())
      return false;
  }

  update();
  return true;
}

void VideoItem::geometryChange(const QRectF &newGeom, const QRectF &oldGeom) {
  QQuickItem::geometryChange(newGeom, oldGeom);
  if (newGeom.size() != oldGeom.size()) {
    markOutputSizeDirty();
    updateContentBounds();
    update();
  }
}

QSGNode *VideoItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
  /* Once per render thread (QQuickWidget: the GUI thread; each threaded
   * QQuickWindow: its own): keep it on the performance cores of a hybrid
   * CPU, where Windows would move it while the host window is unfocused. */
  static thread_local bool renderThreadQos = (player_render_thread_qos(), true);
  (void)renderThreadQos;
  if (m_hardwareDecode && !m_deviceProbeStarted.exchange(true)) {
    void *device = nullptr;
    if (window()) {
      QSGRendererInterface *ri = window()->rendererInterface();
      if (ri && ri->graphicsApi() == QSGRendererInterface::Direct3D11)
        device = ri->getResource(window(), QSGRendererInterface::DeviceResource);
    }
    m_d3d11Device.store(device);
    if (!device) {
      const QByteArray url = m_openRequest.url.toUtf8();
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] Qt scene graph did not provide a D3D11 device graphicsApi=%d url=%s",
          window() && window()->rendererInterface()
              ? int(window()->rendererInterface()->graphicsApi()) : -1,
          url.constData());
    }
    QPointer<VideoItem> self(this);
    QMetaObject::invokeMethod(this, [self, device] {
      if (!self)
        return;
      self->m_handle.setD3D11Device(device);
      if (!self->m_openRequest.url.isEmpty())
        self->m_handle.open(self->m_openRequest);
    }, Qt::QueuedConnection);
  } else if (m_hardwareDecode && window()) {
    /* The item moved to a window whose scene graph runs on another D3D11
     * device (e.g. on another adapter): decode must follow Qt's device, and
     * the allocator then places on the new Qt adapter first
     * (hw_decoder_set_d3d11_device). Reopen once with the new device. */
    QSGRendererInterface *ri = window()->rendererInterface();
    void *device = ri && ri->graphicsApi() == QSGRendererInterface::Direct3D11
                       ? ri->getResource(window(), QSGRendererInterface::DeviceResource)
                       : nullptr;
    if (device && device != m_d3d11Device.load()) {
      m_d3d11Device.store(device);
      QPointer<VideoItem> self(this);
      QMetaObject::invokeMethod(this, [self, device] {
        if (!self)
          return;
        self->m_handle.setD3D11Device(device);
        if (!self->m_openRequest.url.isEmpty())
          self->m_handle.open(self->m_openRequest);
      }, Qt::QueuedConnection);
    }
  }

  auto lease = m_handle.acquirePlayer();
  if (!lease) {
    /* Không có lease gộp hai tình huống rất khác nhau:
     *
     *  - ĐANG ĐỔI NGUỒN: startPendingOpen() ẩn Player ngay trên GUI thread để
     *    chặn reader, rồi setSourceConfig gọi update(). Xoá node ở đây làm ô
     *    chớp trắng suốt từ lúc bấm đổi luồng tới khi frame đầu của luồng mới
     *    về. Giữ node để đóng băng hình cuối.
     *  - ĐÃ ĐÓNG hoặc LỖI: phải xoá, nếu không hình của camera đã tắt vẫn nằm đó.
     *
     * m_keepLastFrame do GUI thread đặt, render thread đọc -> atomic. */
    if (m_keepLastFrame.load())
      return old;
    publishContentBounds(contentRect());
    delete old;
    return nullptr;
  }

  /* Fit  -> kéo đầy ô (có thể méo)
   * Auto -> letterbox theo tỉ lệ nguồn
   * 16:9 / 4:3 -> nhét khung hình vào hình chữ nhật đã ép tỉ lệ, không giữ tỉ lệ nguồn
   *               (đúng hành vi FrameModel.paint bên iVMS: scale x và y độc lập)
   *
   * Phải tính TRƯỚC khi hỏi frame mới: nhánh "chưa có frame" bên dưới cũng cần. */
  const bool    keepAspect = (m_aspectRatioMode == Auto);
  const QRectF  drawRect =
      (m_aspectRatioMode == Ratio16x9 || m_aspectRatioMode == Ratio4x3)
          ? contentRect()
          : boundingRect();

  PlayerFrame *frame = nullptr;
  if (!player_acquire_frame(lease.get(), m_shownSeq.load(), &frame)) {
    /* Chưa có frame mới -> giữ node cũ để không nháy hình.
     *
     * NHƯNG ô có thể vừa đổi kích thước: animation fullscreen, kéo splitter,
     * đổi layout lưới. geometryChange gọi update() nên ta vào tới đây, mà trả
     * về `old` nguyên xi thì node vẫn mang kích thước của frame TRƯỚC — phần ô
     * vừa nở ra lộ nền cho tới khi frame kế tiếp về. Ở 30fps là ~33ms mỗi bước
     * animation, đủ để thấy một dải trắng bám theo cạnh phải và cạnh dưới. */
    /* Zoom Detail đổi khi không có frame mới (pause, chờ keyframe sau khi đổi
     * decoder, nguồn đứng): node D3D11 vẫn giữ frame cuối nên blit lại được
     * với vùng nguồn mới. Frame software được core crop và phát lại. */
    if (auto *hardware = dynamic_cast<VideoNode *>(old)) {
      hardware->setView(m_view);
      /* A paused tile still reports the path its last frame took. */
      reportPresentPath(hardware->presentPath(), hardware->presentFallbackReason());
    }
    if (old && !m_lastFrameSize.isEmpty() &&
        (drawRect != m_lastDrawRect || keepAspect != m_lastKeepAspect)) {
      m_lastDrawRect = drawRect;
      m_lastKeepAspect = keepAspect;
      const QRectF target =
          videoTargetRect(drawRect, m_lastFrameSize, keepAspect);
      publishContentBounds(target);
      if (auto *software = dynamic_cast<SoftwareVideoNode *>(old)) {
        software->setRect(target);
      } else if (auto *hardware = dynamic_cast<VideoNode *>(old)) {
        const qreal dpr =
            window() ? window()->effectiveDevicePixelRatio() : 1.0;
        hardware->setRect(drawRect, m_lastFrameSize, keepAspect, dpr);
      }
    }
    return old;
  }

  PlayerFrameInfo info;
  player_frame_info(frame, &info);
  publishFramePosition(info, lease.get());

  /* Mốc chẩn đoán quan trọng nhất: chứng minh frame_slot publish được, tức pixel
   * format KHÔNG rơi vào PLAYER_PIX_NONE. Không có dòng này thì ca "state=PLAYING
   * nhưng màn hình đen" không phân biệt được với "chưa có frame nào về". */
  if (!m_firstFrameLogged) {
    m_firstFrameLogged = true;
    const QByteArray url = m_openRequest.url.toUtf8();
    const QByteArray backend = m_handle.decodeBackend().toUtf8();
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "render",
                         "[VI_FIRST_FRAME] url=%s seq=%llu size=%dx%d fmt=%d backend=%s",
                         url.constData(), (unsigned long long)info.seq,
                         info.width, info.height, int(info.format), backend.constData());
  }

  if (info.format == PLAYER_PIX_BGRA) {
    auto *node = dynamic_cast<SoftwareVideoNode *>(old);
    if (!node) {
      delete old;
      node = new SoftwareVideoNode(window());
    }
    if (!node->setFrame(frame, info, drawRect, keepAspect)) {
      player_frame_release(frame);
      return node;
    }

    publishContentBounds(
        videoTargetRect(drawRect, QSize(info.width, info.height), keepAspect));
    m_lastFrameSize = QSize(info.width, info.height);
    m_lastDrawRect  = drawRect;
    m_lastKeepAspect = keepAspect;
    m_shownSeq.store(info.seq);
    reportPresentPath(QStringLiteral("software"), QString());
    return node;
  }

  if (info.format != PLAYER_PIX_D3D11_NV12) {
    if (!m_unsupportedFrameLogged) {
      m_unsupportedFrameLogged = true;
      const QByteArray url = m_openRequest.url.toUtf8();
      PLAYER_DIAGNOSTIC_LOG(
          PLAYER_LOG_LEVEL_ERROR, "render",
          "[RENDER_ERROR] unsupported acquired frame format seq=%llu format=%d size=%dx%d url=%s",
          (unsigned long long)info.seq, int(info.format), info.width, info.height,
          url.constData());
    }
    player_frame_release(frame);
    return old;
  }

  auto *node = dynamic_cast<VideoNode *>(old);
  if (!node && old) {
    delete old;
    old = nullptr;
  }
  if (node && node->format() != info.format) {
    /* Nguồn đổi layout giữa chừng — pipeline khác hẳn, phải dựng lại node. */
    delete node;
    node = nullptr;
  }
  if (!node)
    node = new VideoNode(info.format);
  /* The path a frame took is known only after commitTextureOperations, i.e.
   * after this function: report the previous frame's (same tile, same node). */
  reportPresentPath(node->presentPath(), node->presentFallbackReason());
  node->setRenderPath(RenderPathSetting(m_renderPath.load()));

  const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
  node->setRect(drawRect, QSize(info.width, info.height), keepAspect, dpr);
  /* Trước setFrame: frame này phải được blit với đúng view hiện tại. Node mới
   * (vd. sau khi đổi decoder CPU -> GPU) cũng nhận view ngay tại đây. */
  node->setView(m_view);
  node->setFrame(frame, info);

  publishContentBounds(
      videoTargetRect(drawRect, QSize(info.width, info.height), keepAspect));
  m_lastFrameSize = QSize(info.width, info.height);
  m_lastDrawRect  = drawRect;
  m_lastKeepAspect = keepAspect;
  m_shownSeq.store(info.seq);

  return node;
}
