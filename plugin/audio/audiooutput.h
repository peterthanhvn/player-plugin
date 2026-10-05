#pragma once

#include <QByteArray>
#include <QIODevice>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "player.h"

class PlayerHandle;
class QAudioSink;
class QMediaDevices;

class AudioPcmSession {
public:
  AudioPcmSession(int bytesPerSecond, int frameBytes, int capacityBytes,
                  int primeBytes);

  qint64 read(char *data, qint64 maxSize);
  qint64 write(const uint8_t *data, int size);
  void setSinkQueuedBytes(qint64 bytes);
  qint64 queuedLatencyUs() const;

private:
  std::vector<char> m_buffer;
  const uint64_t m_capacity;
  const int m_bytesPerSecond;
  const int m_frameBytes;
  const uint64_t m_primeBytes;
  std::atomic<uint64_t> m_readPos{0};
  std::atomic<uint64_t> m_writePos{0};
  std::atomic<qint64> m_sinkQueuedBytes{0};
  std::atomic<bool> m_primed{false};
};

class AudioBridge {
public:
  void setPlayer(const std::weak_ptr<Player> &player);
  void setUrl(const QByteArray &url) { m_url = url; }
  void attach(const std::shared_ptr<AudioPcmSession> &session);
  void detach();
  void push(const PlayerAudioFrame *frame);

private:
  std::shared_ptr<AudioPcmSession> m_session;
  std::weak_ptr<Player> m_player;
  QByteArray m_url;
  std::atomic<bool> m_loggedFirstFrame{false};
};

class AudioRingDevice : public QIODevice {
public:
  explicit AudioRingDevice(std::shared_ptr<AudioPcmSession> session,
                           QObject *parent = nullptr);

  bool isSequential() const override { return true; }
  qint64 bytesAvailable() const override;

protected:
  qint64 readData(char *data, qint64 maxSize) override;
  qint64 writeData(const char *, qint64) override { return -1; }

private:
  std::shared_ptr<AudioPcmSession> m_session;
};

class AudioOutputManager : public QObject {
  Q_OBJECT

public:
  static AudioOutputManager *instance();

  bool isActive(const PlayerHandle *handle) const;
  void activate(PlayerHandle *handle, int volume, bool muted);
  void deactivate(PlayerHandle *handle);
  void refresh(PlayerHandle *handle);
  void setVolume(PlayerHandle *handle, int volume);
  void setMuted(PlayerHandle *handle, bool muted);

signals:
  void activeHandleChanged();

private:
  explicit AudioOutputManager(QObject *parent = nullptr);
  void closeSink();
  bool openSink(PlayerHandle *handle);
  void updateLatency();

  QPointer<PlayerHandle> m_activeHandle;
  std::shared_ptr<AudioBridge> m_bridge;
  std::shared_ptr<AudioPcmSession> m_session;
  AudioRingDevice *m_device = nullptr;
  QAudioSink *m_sink = nullptr;
  QTimer m_latencyTimer;
  QMediaDevices *m_mediaDevices = nullptr;
  int m_volume = 50;
  bool m_muted = false;
};
