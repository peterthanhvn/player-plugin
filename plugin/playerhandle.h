#pragma once

#include <QMutex>
#include <QObject>
#include <QString>

#include <memory>

#include "player.h"
#include "audiooutput.h"

struct PlayerOpenRequest {
  QString          url;
  double           seekTime = 0.0;
  PlayerSourceType source = PLAYER_SOURCE_AVFORMAT;
  URLSourceType    urlSource = URL_SOURCE_AUTO;
};

/*
 * Bọc vòng đời một Player của core.
 *
 * player_open có thể mất tới 5 giây, player_close phải join thread — cả hai đều
 * CHẶN, nên không bao giờ được gọi trên GUI thread. Lớp này đẩy chúng sang một
 * QThreadPool dùng chung.
 *
 * Điểm mấu chốt: shared_ptr<Player> có deleter KHÔNG hủy tại chỗ mà đẩy việc
 * hủy sang pool. Nhờ vậy tham chiếu cuối cùng rơi ở luồng nào cũng không chặn
 * luồng đó — kể cả render thread.
 */
class PlayerHandle : public QObject {
  Q_OBJECT

public:
  explicit PlayerHandle(QObject *parent = nullptr);
  ~PlayerHandle() override;

  /* Mở url mới (rỗng = đóng). Trả về ngay; kết quả báo qua stateChanged. */
  void open(const PlayerOpenRequest &request);
  void setHardwareDecode(bool enabled) { m_hardwareDecode = enabled; }
  void setDecodeMode(PlayerDecodeMode mode) { m_decodeMode = mode; }
  void setDecodeScheduler(double swBudget, double budget, int softwareThreads) {
    m_swBudget = swBudget; m_hwBudget = budget;
    m_softwareThreads = softwareThreads;
  }
  void setSoftwareDecodeBudget(double units) { m_swBudget = units; }
  void setD3D11Device(void *device) { m_d3d11Device = device; }
  void setPerformanceLog(bool enabled) { m_performanceLog = enabled; }

  /* Lấy con trỏ dùng được trên render thread. Có thể là nullptr. */
  std::shared_ptr<Player> player() const;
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

private:
  static void coreStateCallback(void *userData, PlayerState state);
  void publish(const std::shared_ptr<Player> &p,
               const std::shared_ptr<AudioBridge> &audioBridge = {});
  void setState(PlayerState st, const QString &err);
  void updateDecodeStatus(const std::shared_ptr<Player> &p);
  void updateAudioStatus(const std::shared_ptr<Player> &p);

  mutable QMutex          m_mutex; /* chỉ bảo vệ chính con trỏ */
  std::shared_ptr<Player> m_player;
  std::shared_ptr<AudioBridge> m_audioBridge;

  quint64     m_generation = 0; /* bỏ qua kết quả của lần mở đã cũ */
  PlayerState m_state      = PLAYER_STATE_IDLE;
  QString     m_error;
  QString     m_decodeBackend = QStringLiteral("software");
  QString     m_fallbackReason;
  bool        m_hardwareDecode = false;
  PlayerDecodeMode m_decodeMode = PLAYER_DECODE_MODE_SOFTWARE_ONLY;
  double m_swBudget = 32.0;
  int m_softwareThreads = 1;
  double m_hwBudget = 1000.0;
  void       *m_d3d11Device = nullptr;
  bool        m_performanceLog = false;
  bool        m_hasAudio = false;
  int         m_audioSampleRate = 0;
  int         m_audioChannels = 0;
};
