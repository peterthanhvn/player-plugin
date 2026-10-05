#include "audio/audiooutput.h"

#include "playback/playerhandle.h"

#include <QAudioFormat>
#include <QAudioSink>
#include <QCoreApplication>
#include <QDebug>
#include <QMediaDevices>

#include <algorithm>
#include <cstring>

extern "C" {
#include <libavutil/samplefmt.h>
}

AudioPcmSession::AudioPcmSession(int bytesPerSecond, int frameBytes,
                                 int capacityBytes, int primeBytes)
    : m_buffer(std::max(capacityBytes, frameBytes)),
      m_capacity(m_buffer.size()),
      m_bytesPerSecond(bytesPerSecond),
      m_frameBytes(std::max(frameBytes, 1)),
      m_primeBytes(std::max(primeBytes, frameBytes)) {}

qint64 AudioPcmSession::write(const uint8_t *data, int size) {
  if (!data || size <= 0)
    return queuedLatencyUs();

  size -= size % m_frameBytes;
  if (size <= 0)
    return queuedLatencyUs();

  const uint64_t read = m_readPos.load(std::memory_order_acquire);
  const uint64_t write = m_writePos.load(std::memory_order_relaxed);
  const uint64_t used = write - read;
  const uint64_t free = used < m_capacity ? m_capacity - used : 0;
  if (static_cast<uint64_t>(size) > free)
    return queuedLatencyUs(); // bounded: drop this block instead of blocking audio

  const uint64_t offset = write % m_capacity;
  const uint64_t first = std::min<uint64_t>(size, m_capacity - offset);
  std::memcpy(m_buffer.data() + offset, data, first);
  if (first < static_cast<uint64_t>(size))
    std::memcpy(m_buffer.data(), data + first, size - first);
  m_writePos.store(write + size, std::memory_order_release);
  return queuedLatencyUs();
}

qint64 AudioPcmSession::read(char *data, qint64 maxSize) {
  if (!data || maxSize <= 0)
    return 0;
  std::memset(data, 0, static_cast<size_t>(maxSize));

  const uint64_t write = m_writePos.load(std::memory_order_acquire);
  const uint64_t read = m_readPos.load(std::memory_order_relaxed);
  const uint64_t available = write - read;
  if (!m_primed.load(std::memory_order_acquire)) {
    if (available < m_primeBytes)
      return maxSize; // keep QAudioSink running while the real PCM is primed
    m_primed.store(true, std::memory_order_release);
  }

  uint64_t count = std::min<uint64_t>(available, maxSize);
  count -= count % m_frameBytes;
  if (!count)
    return maxSize;

  const uint64_t offset = read % m_capacity;
  const uint64_t first = std::min<uint64_t>(count, m_capacity - offset);
  std::memcpy(data, m_buffer.data() + offset, first);
  if (first < count)
    std::memcpy(data + first, m_buffer.data(), count - first);
  m_readPos.store(read + count, std::memory_order_release);
  return maxSize; // any shortfall remains silence from the memset above
}

void AudioPcmSession::setSinkQueuedBytes(qint64 bytes) {
  m_sinkQueuedBytes.store(std::max<qint64>(bytes, 0),
                          std::memory_order_relaxed);
}

qint64 AudioPcmSession::queuedLatencyUs() const {
  if (m_bytesPerSecond <= 0)
    return 0;
  const uint64_t read = m_readPos.load(std::memory_order_acquire);
  const uint64_t write = m_writePos.load(std::memory_order_acquire);
  const qint64 bytes = static_cast<qint64>(write - read) +
                       m_sinkQueuedBytes.load(std::memory_order_relaxed);
  return bytes * 1000000LL / m_bytesPerSecond;
}

void AudioBridge::setPlayer(const std::weak_ptr<Player> &player) {
  m_player = player;
}

void AudioBridge::attach(const std::shared_ptr<AudioPcmSession> &session) {
  std::atomic_store_explicit(&m_session, session, std::memory_order_release);
}

void AudioBridge::detach() {
  std::atomic_store_explicit(&m_session, std::shared_ptr<AudioPcmSession>{},
                             std::memory_order_release);
  if (auto player = m_player.lock())
    player_set_audio_render_latency_us(player.get(), 0);
}

void AudioBridge::push(const PlayerAudioFrame *frame) {
  auto session = std::atomic_load_explicit(&m_session,
                                           std::memory_order_acquire);
  if (!session || !frame || !frame->data || frame->size <= 0)
    return;
  if (!m_loggedFirstFrame.exchange(true, std::memory_order_relaxed))
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "audio",
                     "[AUDIO-PCM] first frame size=%d rate=%d channels=%d format=%d url=%s",
                     frame->size, frame->sample_rate, frame->channels,
                     frame->format, m_url.constData());
  const qint64 latency = session->write(frame->data, frame->size);
  if (auto player = m_player.lock())
    player_set_audio_render_latency_us(player.get(), latency);
}

AudioRingDevice::AudioRingDevice(std::shared_ptr<AudioPcmSession> session,
                                 QObject *parent)
    : QIODevice(parent), m_session(std::move(session)) {
  open(QIODevice::ReadOnly | QIODevice::Unbuffered);
}

qint64 AudioRingDevice::readData(char *data, qint64 maxSize) {
  return m_session ? m_session->read(data, maxSize) : 0;
}

qint64 AudioRingDevice::bytesAvailable() const {
  /* QAudioSink is a pull consumer.  Returning QIODevice's default value (zero)
     can make some Windows backends wait for readyRead and never call readData.
     This device deliberately always has data: real PCM when the ring is ready,
     otherwise silence, so advertise at least one normal audio block. */
  return 4096 + QIODevice::bytesAvailable();
}

AudioOutputManager *AudioOutputManager::instance() {
  static AudioOutputManager *manager = new AudioOutputManager(qApp);
  return manager;
}

AudioOutputManager::AudioOutputManager(QObject *parent) : QObject(parent) {
  m_mediaDevices = new QMediaDevices(this);
  connect(m_mediaDevices, &QMediaDevices::audioOutputsChanged, this, [this] {
    if (m_activeHandle)
      refresh(m_activeHandle);
  });
  m_latencyTimer.setInterval(20);
  connect(&m_latencyTimer, &QTimer::timeout, this,
          &AudioOutputManager::updateLatency);
}

bool AudioOutputManager::isActive(const PlayerHandle *handle) const {
  return m_activeHandle == handle;
}

void AudioOutputManager::activate(PlayerHandle *handle, int volume,
                                  bool muted) {
  if (!handle)
    return;
  const bool changed = m_activeHandle != handle;
  if (changed)
    closeSink();
  m_activeHandle = handle;
  m_volume = std::clamp(volume, 0, 100);
  m_muted = muted;
  openSink(handle);
  if (changed)
    emit activeHandleChanged();
}

void AudioOutputManager::deactivate(PlayerHandle *handle) {
  if (m_activeHandle != handle)
    return;
  closeSink();
  m_activeHandle = nullptr;
  emit activeHandleChanged();
}

void AudioOutputManager::refresh(PlayerHandle *handle) {
  if (m_activeHandle != handle)
    return;
  closeSink();
  openSink(handle);
}

void AudioOutputManager::setVolume(PlayerHandle *handle, int volume) {
  if (m_activeHandle != handle)
    return;
  m_volume = std::clamp(volume, 0, 100);
  if (m_sink)
    m_sink->setVolume(m_muted ? 0.0 : m_volume / 100.0);
}

void AudioOutputManager::setMuted(PlayerHandle *handle, bool muted) {
  if (m_activeHandle != handle)
    return;
  m_muted = muted;
  if (m_sink)
    m_sink->setVolume(m_muted ? 0.0 : m_volume / 100.0);
}

bool AudioOutputManager::openSink(PlayerHandle *handle) {
  if (!handle || m_sink)
    return m_sink != nullptr;

  int freq = 0, channels = 0, format = 0, bytesPerSecond = 0;
  if (!handle->audioSpec(&freq, &channels, &format, &bytesPerSecond) ||
      freq <= 0 || channels <= 0 || bytesPerSecond <= 0 ||
      format != AV_SAMPLE_FMT_S16)
    return false;

  QAudioFormat audioFormat;
  audioFormat.setSampleRate(freq);
  audioFormat.setChannelCount(channels);
  audioFormat.setSampleFormat(QAudioFormat::Int16);
  const QAudioDevice output = QMediaDevices::defaultAudioOutput();
  if (output.isNull())
    return false;

  const bool realtime = handle->isRealtime();
  const QByteArray url = handle->sourceUrl().toUtf8();
  const int frameBytes = channels * 2;
  const int capacity = bytesPerSecond * (realtime ? 150 : 300) / 1000;
  const int prime = bytesPerSecond * (realtime ? 80 : 150) / 1000;
  m_session = std::make_shared<AudioPcmSession>(
      bytesPerSecond, frameBytes, capacity, prime);
  m_device = new AudioRingDevice(m_session, this);
  m_sink = new QAudioSink(output, audioFormat, this);
  connect(m_sink, &QAudioSink::stateChanged, this,
          [this, freq, channels, url](QAudio::State state) {
            PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "audio",
                             "[AUDIO-SINK] state=%d error=%d rate=%d channels=%d url=%s",
                             int(state),
                             int(m_sink ? m_sink->error() : QAudio::NoError),
                             freq, channels, url.constData());
          });
  m_sink->setBufferSize(capacity);
  m_sink->setVolume(m_muted ? 0.0 : m_volume / 100.0);
  m_bridge = handle->audioBridge();
  if (m_bridge)
    m_bridge->attach(m_session);
  m_sink->start(m_device);
  const QByteArray deviceName = output.description().toUtf8();
  PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "audio",
                   "[AUDIO-SINK] started device=%s rate=%d channels=%d buffer=%d url=%s",
                   deviceName.constData(), freq, channels, m_sink->bufferSize(),
                   url.constData());
  m_latencyTimer.start();
  return true;
}

void AudioOutputManager::closeSink() {
  m_latencyTimer.stop();
  if (m_bridge)
    m_bridge->detach();
  m_bridge.reset();
  if (m_sink) {
    m_sink->reset();
    delete m_sink;
    m_sink = nullptr;
  }
  delete m_device;
  m_device = nullptr;
  m_session.reset();
}

void AudioOutputManager::updateLatency() {
  if (!m_sink || !m_session)
    return;
  m_session->setSinkQueuedBytes(m_sink->bufferSize() - m_sink->bytesFree());
}
