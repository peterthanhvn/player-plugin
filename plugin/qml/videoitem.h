#pragma once

#include <QQuickItem>
#include <QString>
#include <QVariantMap>
#include <QTimer>

#include <atomic>

#include "playback/playerhandle.h"

class VideoItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QVariantMap sourceConfig READ sourceConfig WRITE setSourceConfig NOTIFY sourceConfigChanged)
  Q_PROPERTY(QString url READ url NOTIFY sourceConfigChanged)
  Q_PROPERTY(bool hardwareDecode READ hardwareDecode WRITE setHardwareDecode NOTIFY hardwareDecodeChanged)
  Q_PROPERTY(bool performanceLog READ performanceLog WRITE setPerformanceLog NOTIFY performanceLogChanged)
  Q_PROPERTY(State state READ state NOTIFY stateChanged)
  /* KHAC HAN `state` o tren. `state` la trang thai PLAYER (Idle/Opening/...),
   * con `cameraState` la trang thai KET NOI do server bao qua WS
   * CAMERA_STATE_UPDATE: CONNECTED / DISCONNECTED / UNKNOWN. Khong the dat ten
   * `state` vi da bi chiem. */
  Q_PROPERTY(QString cameraState READ cameraState WRITE setCameraState NOTIFY cameraStateChanged)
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
  Q_PROPERTY(int aspectRatioMode READ aspectRatioMode WRITE setAspectRatioMode NOTIFY aspectRatioModeChanged)
  Q_PROPERTY(int maxRenderFps READ maxRenderFps WRITE setMaxRenderFps NOTIFY maxRenderFpsChanged)
  Q_PROPERTY(int playerState READ playerState NOTIFY playerStateChanged)
  Q_PROPERTY(bool statsEnabled READ statsEnabled WRITE setStatsEnabled NOTIFY statsEnabledChanged)
  Q_PROPERTY(int statsIntervalMs READ statsIntervalMs WRITE setStatsIntervalMs NOTIFY statsIntervalMsChanged)
  Q_PROPERTY(bool recording READ recording NOTIFY recordingChanged)
  Q_PROPERTY(double speed READ speed WRITE setSpeed NOTIFY speedChanged)
  Q_PROPERTY(bool paused READ paused NOTIFY pausedChanged)
  Q_PROPERTY(QVariantMap networkQuality READ networkQuality NOTIFY networkQualityChanged)
  Q_PROPERTY(qulonglong playerInstanceId READ playerInstanceId NOTIFY diagnosticChanged)
  Q_PROPERTY(qulonglong sourceGeneration READ sourceGeneration NOTIFY diagnosticChanged)
  /* How native D3D11 frames are drawn into the tile's BGRA texture. Auto: the
   * NV12 pixel shader on Intel adapters, the video processor elsewhere. HDR
   * (PQ/HLG) frames and decoder pools without shader-resource bind always use
   * the video processor. */
  Q_PROPERTY(RenderPath renderPath READ renderPath WRITE setRenderPath NOTIFY renderPathChanged)
  /* Effective path of the last frame shown: "shader", "vp", "software" (CPU
   * frame), "" before the first frame. */
  Q_PROPERTY(QString presentPath READ presentPath NOTIFY presentPathChanged)
  /* Why the shader was wanted (renderPath Shader, or Auto on Intel) but the
   * video processor drew the last frame; "" otherwise. */
  Q_PROPERTY(QString presentFallbackReason READ presentFallbackReason NOTIFY presentPathChanged)

public:
  enum State { Idle, Opening, Playing, Ended, Error };
  Q_ENUM(State)

  /* Khớp 1:1 với src/common/model/aspect_ratio_mode.py của iVMS. */
  enum AspectRatioMode { Fit = 0, Auto = 1, Ratio16x9 = 2, Ratio4x3 = 3 };
  Q_ENUM(AspectRatioMode)

  /* Same values as RenderPathSetting (render/nv12shader.h). */
  enum RenderPath { RenderAuto = 0, RenderVideoProcessor = 1, RenderShader = 2 };
  Q_ENUM(RenderPath)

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
  QString cameraState() const { return m_cameraState; }
  void    setCameraState(const QString &state);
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

  int  aspectRatioMode() const { return m_aspectRatioMode; }
  void setAspectRatioMode(int mode);

  int  maxRenderFps() const { return m_maxRenderFps; }
  void setMaxRenderFps(int fps);

  RenderPath renderPath() const { return RenderPath(m_renderPath.load()); }
  void       setRenderPath(int path);
  QString    presentPath() const { return m_presentPath; }
  QString    presentFallbackReason() const { return m_presentFallbackReason; }

  /* Giá trị thô của PlayerState (player.h). Việc map sang CameraState của iVMS là
   * logic nghiệp vụ, nằm ở Python — plugin không nên biết. */
  int playerState() const { return int(m_handle.state()); }

  bool statsEnabled() const { return m_statsEnabled; }
  void setStatsEnabled(bool enabled);
  int  statsIntervalMs() const { return m_statsIntervalMs; }
  void setStatsIntervalMs(int ms);
  bool recording() const { return m_recording; }
  double speed() const { return m_speed; }
  /* Doc thang tu core: trang thai pause thuoc ve Player, khong cache o day. */
  bool paused() const;
  void setSpeed(double speed);
  QVariantMap networkQuality() const { return m_networkQuality; }
  qulonglong playerInstanceId() const { return m_handle.playerInstanceId(); }
  qulonglong sourceGeneration() const { return m_handle.sourceGeneration(); }

  /* Da noi core: remux thuan (player_start_recording/stop). stopRecording tra
   * ve duong dan file, chuoi rong = that bai. */
  Q_INVOKABLE bool startRecording(const QString &path);
  Q_INVOKABLE QString stopRecording();
  /* Đã nối core: player_toggle_pause. Trạng thái đọc qua `paused`. */
  Q_INVOKABLE void togglePlay();
  /* Ngoại lệ: forward thẳng sang setSourceConfig (đổi luồng có chớp hình).
   * Logic seamless để phase sau. */
  Q_INVOKABLE void switchStream(const QVariantMap &config);
  /* Zoom Detail của iVMS. Toạ độ chuẩn hoá 0..1 TRÊN HÌNH ĐANG HIỂN THỊ (đã
   * zoom hay chưa), gốc trên-trái. Mỗi lời gọi tính view mới từ view hiện tại
   * (player_view_* trong player.h) nên vẽ vùng và lăn chuột trộn theo thứ tự nào cũng được.
   * View sống theo VideoItem: đổi URL, reconnect, đổi decoder đều giữ nguyên.
   * Xem docs/zoom-detail-view.md.
   *
   * (cx, cy) là tâm vùng người dùng vẽ, (w, h) là kích thước của nó. */
  Q_INVOKABLE void zoomDetailRegion(double cx, double cy, double w, double h);
  /* (cx, cy) là vị trí con trỏ; notches = angleDelta.y / 120, dương là zoom in,
   * có thể là phân số (touchpad). */
  Q_INVOKABLE void zoomDetailWheel(double cx, double cy, double notches);
  /* Về toàn cảnh. iVMS gọi khi tắt mode Zoom Detail. */
  Q_INVOKABLE void resetZoomDetail();
  /* Đặt thẳng view do nơi khác tính (vd. slave nhận view của master). Tuyệt
   * đối: không phụ thuộc view hiện tại, không áp giới hạn zoom theo kích thước
   * ô này — hai VideoItem nhận cùng giá trị thì hiện cùng một vùng. */
  Q_INVOKABLE void setZoomDetailView(bool active, double cx, double cy,
                                     double size);

  /* RenderClock gọi trên GUI thread. Trả true nếu đã yêu cầu vẽ lại. */
  bool maybeUpdate(qint64 nowMs);

signals:
  void sourceConfigChanged();
  void hardwareDecodeChanged();
  void performanceLogChanged();
  void stateChanged(State state);
  void cameraStateChanged();
  void decodeBackendChanged();
  void frameGeometryChanged();
  void playbackPositionChanged();
  void audioInfoChanged();
  void audioActiveChanged();
  void volumeChanged();
  void mutedChanged();
  void aspectRatioModeChanged();
  void maxRenderFpsChanged();
  void renderPathChanged();
  void presentPathChanged();
  /* Signal THƯỜNG, cố ý không phải NOTIFY của property nào: khi một signal làm
   * NOTIFY, QML chỉ expose handler theo tên PROPERTY (on<Property>Changed), nên
   * onContentBoundsChanged sẽ biến mất. Giữ 4 tham số để khớp chữ ký mà
   * GridItemCamera.qml bên iVMS đang bind. */
  void contentBoundsChanged(int x, int y, int width, int height);
  /* View Zoom Detail vừa đổi, bất kể do thao tác nào (vẽ vùng, lăn chuột,
   * reset, setZoomDetailView). Giá trị là kết quả SAU khi tính, nên bên nghe
   * chuyển tiếp được nguyên vẹn mà không cần biết thuật toán. active = false
   * nghĩa là toàn cảnh. */
  void zoomDetailViewChanged(bool active, double cx, double cy, double size);
  void playerStateChanged(int playerState);
  /* RTMP session URLs carry an expiring VMS streaming token. The native
   * player cannot refresh it, so ask the owning model for a new sourceConfig. */
  void streamingTokenRefreshRequested(const QString &url);
  void statsEnabledChanged();
  void statsIntervalMsChanged();
  void recordingChanged();
  void speedChanged();
  void pausedChanged();
  void networkQualityChanged();
  /* Signal thường, không phải NOTIFY của property nào — iVMS bind onStatsUpdated. */
  void statsUpdated(const QVariantMap &stats);
  void diagnosticChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
  void     geometryChange(const QRectF &newGeom, const QRectF &oldGeom) override;

private:
  void refreshSourceInfo();
  void openCurrentSource();
  void consumePendingPosition();
  void publishFramePosition(const PlayerFrameInfo &info, Player *player);
  void consumePendingContentBounds();
  void publishContentBounds(const QRectF &rect);
  void applyContentBounds(int x, int y, int width, int height);

  qreal  targetAspect() const;
  QRectF contentRect() const;
  void   updateContentBounds();
  void   applySpeed();
  QSize  calculatedOutputSize() const;
  void   markOutputSizeDirty(bool force = false);
  void   updateOutputSize(qint64 nowMs);
  double zoomMinSize() const;
  void   applyZoomView(const PlayerViewRect &view, const char *kind,
                       int logLevel);
  void   reportPresentPath(const QString &path, const QString &reason);
  void   cancelReconnect();
  void   scheduleReconnect(bool resetBackoff);
  void   attemptReconnect();
  bool   reconnectEligible() const;

  int m_contentX = 0, m_contentY = 0, m_contentW = 0, m_contentH = 0;
  /* Chỉ để log mốc frame đầu; render thread ghi, và chỉ ghi một lần mỗi nguồn. */
  bool m_firstFrameLogged = false;
  bool m_unsupportedFrameLogged = false;
  /* Chỉ render thread đụng tới, giống m_firstFrameLogged: kích thước frame đã
   * vẽ và bounds đã áp cho node. Cần để khi ô đổi kích thước mà chưa có frame
   * mới thì vẫn đặt lại rect được. */
  QSize  m_lastFrameSize;
  QRectF m_lastDrawRect;
  bool   m_lastKeepAspect = false;
  bool   m_renderContentBoundsValid = false;
  int    m_renderContentX = 0, m_renderContentY = 0;
  int    m_renderContentW = 0, m_renderContentH = 0;
  /* GUI thread ghi, render thread đọc: giữ hay xoá node khi mất lease. */
  std::atomic<bool> m_keepLastFrame{false};
  QSize m_pendingOutputSize;
  QSize m_appliedOutputSize;
  qint64 m_outputSizeChangedAtMs = 0;
  int m_outputSizeStableTicks = 0;
  bool m_outputSizeDirty = true;
  bool m_forceOutputSizeCommit = true;

  bool m_statsEnabled = false;
  int  m_statsIntervalMs = 1000;
  bool m_recording = false;
  QString m_recordingPath;
  double m_speed = 1.0;
  QVariantMap m_networkQuality;

  PlayerHandle m_handle;
  /* Zoom Detail. GUI thread ghi; render thread chỉ đọc trong updatePaintNode,
   * lúc GUI thread đang bị chặn để sync, nên không cần atomic. Nhánh D3D11 đọc
   * thẳng từ đây; nhánh software nhận bản sao qua PlayerHandle::setViewRect. */
  PlayerViewRect m_view{}; /* zero = chưa zoom */
  QVariantMap       m_sourceConfig;
  PlayerOpenRequest m_openRequest;
  /* Trang thai camera do iVMS cung cap; dung de gate reconnect live stream. */
  QString      m_cameraState = QStringLiteral("UNKNOWN");
  QTimer       m_disconnectDebounce;
  QTimer       m_reconnectTimer;
  int          m_reconnectAttempt = 0;
  bool         m_hardwareDecode = false;
  PlayerDecodeMode m_decodeMode = PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  bool         m_performanceLog = false;
  int          m_volume = 50;
  bool         m_muted = false;
  /* Auto = giữ tỉ lệ nguồn, tương đương PreserveAspectFit cũ -> demo không đổi hành vi. */
  int          m_aspectRatioMode = Auto;
  int          m_maxRenderFps = 30;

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
  std::atomic<quint64> m_pendingContentVersion{0};
  std::atomic<int>     m_pendingContentX{0};
  std::atomic<int>     m_pendingContentY{0};
  std::atomic<int>     m_pendingContentW{0};
  std::atomic<int>     m_pendingContentH{0};
  std::atomic<bool>    m_contentUpdateQueued{false};
  quint64              m_consumedContentVersion = 0;
  std::atomic<void *>  m_d3d11Device{nullptr};
  std::atomic<bool>    m_deviceProbeStarted{false};
  /* GUI thread writes, render thread reads (like m_d3d11Device). */
  std::atomic<int>     m_renderPath{RenderAuto};
  /* GUI thread only. */
  QString m_presentPath;
  QString m_presentFallbackReason;
  /* Render thread only: last values queued to the GUI thread. */
  QString m_reportedPath;
  QString m_reportedReason;

};
