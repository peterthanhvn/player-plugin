#include "videoitem.h"

#include "renderclock.h"
#include "softwarevideonode.h"
#include "videogeometry.h"
#include "videonode.h"

#include <QMetaObject>
#include <QPointer>
#include <QQuickWindow>
#include <QSGRendererInterface>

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

  connect(&m_handle, &PlayerHandle::stateChanged, this,
          [this](PlayerState playerState) {
    if (playerState == PLAYER_STATE_EOF ||
        playerState == PLAYER_STATE_ERROR ||
        playerState == PLAYER_STATE_STOPPED ||
        playerState == PLAYER_STATE_IDLE)
      AudioOutputManager::instance()->deactivate(&m_handle);
    emit stateChanged(state());
    refreshSourceInfo();
  });
  connect(&m_handle, &PlayerHandle::decodeBackendChanged, this,
          &VideoItem::decodeBackendChanged);
  connect(&m_handle, &PlayerHandle::audioInfoChanged, this, [this] {
    emit audioInfoChanged();
    AudioOutputManager::instance()->refresh(&m_handle);
  });
  connect(AudioOutputManager::instance(),
          &AudioOutputManager::activeHandleChanged, this,
          &VideoItem::audioActiveChanged);

  RenderClock::instance()->registerItem(this, m_maxRenderFps);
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

void VideoItem::setSourceConfig(const QVariantMap &config) {
  if (m_sourceConfig == config)
    return;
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
  m_handle.setDecodeScheduler(
      qMax(0.25, config.value(QStringLiteral("softwareDecodeBudgetUnits"), 32.0).toDouble()),
      qMax(0.0, config.value(QStringLiteral("hardwareDecodeBudgetMPixelsPerSecond"), 1000.0).toDouble()),
      qMax(1, config.value(QStringLiteral("softwareCodecThreadCount"), 1).toInt()));
  setSoftwareDecodeBudgetUnits(qMax(
      0.25, config.value(QStringLiteral("softwareDecodeBudgetUnits"), 32.0).toDouble()));
  m_shownSeq.store(0);
  m_positionSeq = 0;
  m_pendingPositionSeq.store(0);
  m_position = 0.0;
  m_duration = -1.0;
  m_seekable = false;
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
    m_shownSeq.store(0);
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

void VideoItem::setSoftwareDecodeBudgetUnits(double units) {
  units = qMax(0.25, units);
  if (qFuzzyCompare(m_softwareDecodeBudgetUnits, units))
    return;
  m_softwareDecodeBudgetUnits = units;
  m_handle.setSoftwareDecodeBudget(units);
  player_set_software_decode_budget(units);
  emit softwareDecodeBudgetUnitsChanged();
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
    const PlayerFrameInfo &info, const std::shared_ptr<Player> &player) {
  m_pendingPositionVersion.fetch_add(1, std::memory_order_acq_rel);
  m_pendingPosition.store(qIsFinite(info.pts) ? info.pts : 0.0,
                          std::memory_order_relaxed);
  m_pendingDuration.store(qIsFinite(info.total_duration)
                              ? info.total_duration
                              : -1.0,
                          std::memory_order_relaxed);
  m_pendingSeekable.store(player_is_seekable(player.get()) != 0,
                          std::memory_order_relaxed);
  m_pendingPositionSeq.store(info.seq, std::memory_order_relaxed);
  m_pendingPositionVersion.fetch_add(1, std::memory_order_release);
}

bool VideoItem::maybeUpdate(qint64) {
  m_handle.pollState();
  consumePendingPosition();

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
  if (m_hardwareDecode && !m_deviceProbeStarted.exchange(true)) {
    void *device = nullptr;
    if (window()) {
      QSGRendererInterface *ri = window()->rendererInterface();
      if (ri && ri->graphicsApi() == QSGRendererInterface::Direct3D11)
        device = ri->getResource(window(), QSGRendererInterface::DeviceResource);
    }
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
  publishFramePosition(info, p);

  const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;

  /* CPU-backed YUV must be reduced before composition. This avoids uploading
   * every full-resolution decode frame merely to shrink it in the fragment
   * shader. createTextureFromImage() uploads only the tile-sized BGRA image
   * when Qt Quick uses a GPU, and remains a CPU image for its software API. */
  const bool cpuYuvFrame = info.format == PLAYER_PIX_I420 ||
                           info.format == PLAYER_PIX_NV12;
  if (cpuYuvFrame) {
    auto *node = dynamic_cast<SoftwareVideoNode *>(old);
    if (!node) {
      delete old;
      node = new SoftwareVideoNode(window());
    }
    if (!node->setFrame(info, boundingRect(),
                        m_fillMode == PreserveAspectFit, dpr)) {
      player_frame_release(frame);
      return node;
    }

    player_frame_release(frame);
    m_shownSeq.store(info.seq);
    return node;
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

  node->setRect(boundingRect(), QSize(info.width, info.height),
                m_fillMode == PreserveAspectFit,
                dpr);
  node->setFrame(frame, info);

  m_shownSeq.store(info.seq);

  return node;
}
