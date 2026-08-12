#pragma once

#include <QQuickItem>
#include <QString>
#include <QVariantMap>

#include <atomic>

#include "playerhandle.h"

class VideoItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QVariantMap sourceConfig READ sourceConfig WRITE setSourceConfig NOTIFY sourceConfigChanged)
  Q_PROPERTY(QString url READ url NOTIFY sourceConfigChanged)
  Q_PROPERTY(bool hardwareDecode READ hardwareDecode WRITE setHardwareDecode NOTIFY hardwareDecodeChanged)
  Q_PROPERTY(bool performanceLog READ performanceLog WRITE setPerformanceLog NOTIFY performanceLogChanged)
  Q_PROPERTY(State state READ state NOTIFY stateChanged)
  Q_PROPERTY(QString errorString READ errorString)
  Q_PROPERTY(QString decodeBackend READ decodeBackend NOTIFY decodeBackendChanged)
  Q_PROPERTY(QString fallbackReason READ fallbackReason NOTIFY decodeBackendChanged)
  Q_PROPERTY(int sourceWidth READ sourceWidth NOTIFY frameGeometryChanged)
  Q_PROPERTY(int sourceHeight READ sourceHeight NOTIFY frameGeometryChanged)
  Q_PROPERTY(double fps READ fps NOTIFY frameGeometryChanged)
  Q_PROPERTY(double position READ position NOTIFY playbackPositionChanged)
  Q_PROPERTY(double duration READ duration NOTIFY playbackPositionChanged)
  Q_PROPERTY(bool seekable READ seekable NOTIFY playbackPositionChanged)
  Q_PROPERTY(bool hasAudio READ hasAudio NOTIFY audioInfoChanged)
  Q_PROPERTY(int audioSampleRate READ audioSampleRate NOTIFY audioInfoChanged)
  Q_PROPERTY(int audioChannels READ audioChannels NOTIFY audioInfoChanged)
  Q_PROPERTY(bool audioActive READ audioActive WRITE setAudioActive NOTIFY audioActiveChanged)
  Q_PROPERTY(int volume READ volume WRITE setVolume NOTIFY volumeChanged)
  Q_PROPERTY(bool muted READ muted WRITE setMuted NOTIFY mutedChanged)
  Q_PROPERTY(FillMode fillMode READ fillMode WRITE setFillMode NOTIFY fillModeChanged)
  Q_PROPERTY(int maxRenderFps READ maxRenderFps WRITE setMaxRenderFps NOTIFY maxRenderFpsChanged)
  Q_PROPERTY(double softwareDecodeBudgetUnits READ softwareDecodeBudgetUnits
             WRITE setSoftwareDecodeBudgetUnits NOTIFY softwareDecodeBudgetUnitsChanged)

public:
  enum State { Idle, Opening, Playing, Ended, Error };
  Q_ENUM(State)

  enum FillMode { PreserveAspectFit, Stretch };
  Q_ENUM(FillMode)

  explicit VideoItem(QQuickItem *parent = nullptr);
  ~VideoItem() override;

  QVariantMap sourceConfig() const { return m_sourceConfig; }
  void        setSourceConfig(const QVariantMap &config);
  QString     url() const { return m_openRequest.url; }
  bool    hardwareDecode() const { return m_hardwareDecode; }
  void    setHardwareDecode(bool enabled);
  bool    performanceLog() const { return m_performanceLog; }
  void    setPerformanceLog(bool enabled);

  State   state() const;
  QString errorString() const { return m_handle.errorString(); }
  QString decodeBackend() const { return m_handle.decodeBackend(); }
  QString fallbackReason() const { return m_handle.fallbackReason(); }

  int    sourceWidth() const { return m_sourceWidth; }
  int    sourceHeight() const { return m_sourceHeight; }
  double fps() const { return m_fps; }
  double position() const { return m_position; }
  double duration() const { return m_duration; }
  bool seekable() const { return m_seekable; }
  bool hasAudio() const { return m_handle.hasAudio(); }
  int audioSampleRate() const { return m_handle.audioSampleRate(); }
  int audioChannels() const { return m_handle.audioChannels(); }
  bool audioActive() const;
  void setAudioActive(bool active);
  int volume() const { return m_volume; }
  void setVolume(int volume);
  bool muted() const { return m_muted; }
  void setMuted(bool muted);

  FillMode fillMode() const { return m_fillMode; }
  void     setFillMode(FillMode m);

  int  maxRenderFps() const { return m_maxRenderFps; }
  void setMaxRenderFps(int fps);
  double softwareDecodeBudgetUnits() const { return m_softwareDecodeBudgetUnits; }
  void setSoftwareDecodeBudgetUnits(double units);

  /* RenderClock gọi trên GUI thread. Trả true nếu đã yêu cầu vẽ lại. */
  bool maybeUpdate(qint64 nowMs);

signals:
  void sourceConfigChanged();
  void hardwareDecodeChanged();
  void performanceLogChanged();
  void stateChanged(State state);
  void decodeBackendChanged();
  void frameGeometryChanged();
  void playbackPositionChanged();
  void audioInfoChanged();
  void audioActiveChanged();
  void volumeChanged();
  void mutedChanged();
  void fillModeChanged();
  void maxRenderFpsChanged();
  void softwareDecodeBudgetUnitsChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
  void     geometryChange(const QRectF &newGeom, const QRectF &oldGeom) override;

private:
  void refreshSourceInfo();
  void openCurrentSource();
  void consumePendingPosition();
  void publishFramePosition(const PlayerFrameInfo &info,
                            const std::shared_ptr<Player> &player);

  PlayerHandle m_handle;
  QVariantMap       m_sourceConfig;
  PlayerOpenRequest m_openRequest;
  bool         m_hardwareDecode = false;
  PlayerDecodeMode m_decodeMode = PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  bool         m_performanceLog = false;
  int          m_volume = 50;
  bool         m_muted = false;
  FillMode     m_fillMode     = PreserveAspectFit;
  int          m_maxRenderFps = 30;
  double       m_softwareDecodeBudgetUnits = 32.0;

  int    m_sourceWidth = 0, m_sourceHeight = 0;
  double m_fps = 0.0;
  double m_position = 0.0;
  double m_duration = -1.0;
  bool m_seekable = false;
  quint64 m_positionSeq = 0;

  /* Render thread ghi, GUI thread đọc → phải nguyên tử. */
  std::atomic<quint64> m_shownSeq{0};
  std::atomic<quint64> m_pendingPositionVersion{0};
  std::atomic<quint64> m_pendingPositionSeq{0};
  std::atomic<double>  m_pendingPosition{0.0};
  std::atomic<double>  m_pendingDuration{-1.0};
  std::atomic<bool>    m_pendingSeekable{false};
  std::atomic<void *>  m_d3d11Device{nullptr};
  std::atomic<bool>    m_deviceProbeStarted{false};

};
