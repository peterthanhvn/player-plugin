#pragma once

#include <QMutex>
#include <QObject>
#include <QReadWriteLock>
#include <QString>
#include <QVariantMap>
#include <atomic>
#include <memory>

#include "player.h"
#include "audio/audiooutput.h"

struct PlayerOpenRequest {
  QString          url;
  double           seekTime = 0.0;
  PlayerSourceType source = PLAYER_SOURCE_AVFORMAT;
  URLSourceType    urlSource = URL_SOURCE_AUTO;
};

/* Per-item Player ownership and read leases. PlayerManager owns asynchronous
 * open/destroy jobs, completion delivery and application shutdown. The last
 * shared_ptr release schedules native teardown without joining on GUI/render. */
class PlayerHandle : public QObject {
  Q_OBJECT

public:
  class PlayerLease {
  public:
    PlayerLease(PlayerLease &&other) noexcept;
    ~PlayerLease();
    PlayerLease(const PlayerLease &) = delete;
    PlayerLease &operator=(const PlayerLease &) = delete;
    Player *get() const { return m_player.get(); }
    explicit operator bool() const { return m_player != nullptr; }

  private:
    friend class PlayerHandle;
    explicit PlayerLease(const PlayerHandle *owner);
    std::shared_ptr<QReadWriteLock> m_lock;
    std::shared_ptr<Player> m_player;
    bool m_locked = false;
  };

  explicit PlayerHandle(QObject *parent = nullptr);
  ~PlayerHandle() override;

  /* Mở url mới (rỗng = đóng). Trả về ngay; kết quả báo qua stateChanged. */
  void open(const PlayerOpenRequest &request);
  void reopen();
  void shutdown(); // GUI thread: release ownership, worker performs destruction
  void setHardwareDecode(bool enabled) { m_hardwareDecode = enabled; }
  void setDecodeMode(PlayerDecodeMode mode) { m_decodeMode = mode; }
  void setSoftwareCodecThreads(int threads) { m_softwareThreads=threads; }
  void setD3D11Device(void *device) { m_d3d11Device = device; }
  void setPerformanceLog(bool enabled) { m_performanceLog = enabled; }
  /* VideoItem.maxRenderFps: costs the render term of the GPU placement at
   * open (player_set_max_render_fps). Applied at the next open. */
  void setMaxRenderFps(int fps) { m_maxRenderFps = fps; }
  /* Bật/tắt cả báo cáo lẫn bộ đếm hot-path; interval được áp dụng runtime. */
  void setStatsEnabled(bool enabled, int intervalMs);
  void setOutputSize(int width, int height);
  /* Zoom Detail view cho frame software (core crop trước khi scale). Nhớ lại
   * để áp sau khi mở nguồn xong: trong lúc mở, lease bị ẩn nên lời gọi không
   * tới được Player. */
  void setViewRect(const PlayerViewRect &view);

  /* Read lease giữ Player ổn định cho tới khi call site dùng core xong. */
  PlayerLease acquirePlayer() const;
  std::shared_ptr<AudioBridge> audioBridge() const;
  bool audioSpec(int *freq, int *channels, int *format,
                 int *bytesPerSecond) const;
  bool isRealtime() const;
  bool hasAudio() const { return m_hasAudio; }
  int audioSampleRate() const { return m_audioSampleRate; }
  int audioChannels() const { return m_audioChannels; }

  PlayerState state() const { return m_state; }
  QString     errorString() const { return m_error; }
  QString     decodeBackend() const { return m_decodeBackend; }
  QString     fallbackReason() const { return m_fallbackReason; }
  quint64 playerInstanceId() const { return m_playerInstanceId; }
  quint64 sourceGeneration() const { return m_generation; }
  QString sourceUrl() const {
    return m_hasAppliedConfig ? m_appliedConfig.request.url
                              : m_pendingRequest.url;
  }

  /* Làm mới decodeBackend/fallbackReason và thông tin audio. RenderClock gọi mỗi
   * tick, trên GUI thread.
   *
   * Trạng thái player đã đi bằng push (coreStateCallback), nhưng HAI thứ này thì
   * không: player_open tạo read_thread rồi return ngay, còn audio_st/audio_tgt
   * chỉ được điền khi read_thread chạy tới stream_component_open, và backend
   * decode chỉ chốt sau vài frame đầu (d3d11va-qt -> d3d11va-shared -> software).
   * Cập nhật một lần lúc mở xong là quá sớm — hasAudio sẽ kẹt ở false vĩnh viễn.
   * Cả hai hàm bên dưới đều có chống phát thừa nên chỉ emit khi thực sự đổi. */
  void refreshStatus();

signals:
  void stateChanged(PlayerState state);
  void decodeBackendChanged();
  void audioInfoChanged();
  void diagnosticChanged();
  void sourceSwitchStarted(quint64 frameSequenceCutoff);
  void statsUpdated(const QVariantMap &stats);

private:
  struct RuntimeConfig {
    PlayerOpenRequest request;
    PlayerDecodeMode decodeMode = PLAYER_DECODE_MODE_SOFTWARE_ONLY;
    int softwareThreads = 1;
    void *d3d11Device = nullptr;
    bool performanceLog = false;
    int maxRenderFps = 30;
  };

  static void coreStateCallback(void *userData, PlayerState state);
  static void coreStatsCallback(void *userData, const PlayerStatsReport *report);
  void startPendingOpen();
  void finishOpen(const std::shared_ptr<Player> &player,
                  const std::shared_ptr<AudioBridge> &audioBridge,
                  const std::shared_ptr<std::atomic<quint64>> &callbackGeneration,
                  const RuntimeConfig &config, quint64 playerInstanceId,
                  quint64 generation, quint64 frameSequenceCutoff,
                  int result, PlayerState state, const QString &error,
                  bool emptyRequest, bool reconnect);
  void publish(const std::shared_ptr<Player> &p,
               const std::shared_ptr<AudioBridge> &audioBridge = {});
  void setState(PlayerState st, const QString &err);
  void updateDecodeStatus(Player *player);
  void updateAudioStatus(Player *player);

  mutable QMutex          m_mutex; /* chỉ bảo vệ chính con trỏ */
  std::shared_ptr<QReadWriteLock> m_accessLock =
      std::make_shared<QReadWriteLock>();
  std::shared_ptr<Player> m_ownedPlayer;
  std::shared_ptr<Player> m_player;
  std::shared_ptr<AudioBridge> m_audioBridge;
  std::shared_ptr<std::atomic<quint64>> m_callbackGeneration;

  quint64     m_generation = 0; /* bỏ qua kết quả của lần mở đã cũ */
  quint64     m_playerInstanceId = 0;
  PlayerOpenRequest m_pendingRequest;
  bool        m_hasPendingOpen = false;
  bool        m_pendingReopen = false;
  bool        m_openInProgress = false;
  RuntimeConfig m_appliedConfig;
  bool        m_hasAppliedConfig = false;
  PlayerState m_state      = PLAYER_STATE_IDLE;
  QString     m_error;
  QString     m_decodeBackend = QStringLiteral("software");
  QString     m_fallbackReason;
  bool        m_hardwareDecode = false;
  PlayerDecodeMode m_decodeMode = PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  int m_softwareThreads = 1;
  void       *m_d3d11Device = nullptr;
  bool        m_performanceLog = false;
  int         m_maxRenderFps = 30;
  /* Cổng bật/tắt stats, process thread đọc còn GUI thread ghi -> shared_ptr
   * atomic, cùng kiểu vòng đời với m_callbackGeneration. */
  std::shared_ptr<std::atomic<bool>> m_statsGate =
      std::make_shared<std::atomic<bool>>(false);
  std::shared_ptr<std::atomic<int>> m_statsIntervalMs =
      std::make_shared<std::atomic<int>>(1000);
  int         m_outputWidth = 0;
  int         m_outputHeight = 0;
  PlayerViewRect m_viewRect{}; /* zero = not zoomed */
  bool        m_hasAudio = false;
  int         m_audioSampleRate = 0;
  int         m_audioChannels = 0;
};
