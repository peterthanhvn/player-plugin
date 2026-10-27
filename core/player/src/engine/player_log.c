#include "player.h"
#include "player_log.h"
#include "player_compat.h"

#include <libavutil/log.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <sys/time.h>
#include <unistd.h>
#endif

#define PLAYER_LOG_MESSAGE_BYTES 960
#define PLAYER_LOG_COMPONENT_BYTES 24
#define PLAYER_LOG_MIN_RECORDS 256
#define PLAYER_LOG_MAX_RECORDS 16384
#define PLAYER_LOG_DEFAULT_BYTES (4U * 1024U * 1024U)
#define PLAYER_LOG_DEFAULT_FILE_BYTES (200ULL * 1024ULL * 1024ULL)

#if PLAYER_ENABLE_DIAGNOSTIC_LOG

typedef struct PlayerLogRecord {
  uint64_t timestamp_ms;
  int level;
  char component[PLAYER_LOG_COMPONENT_BYTES];
  char message[PLAYER_LOG_MESSAGE_BYTES];
} PlayerLogRecord;

typedef struct PlayerLogContext {
  FFPMutex *mutex;
  FFPCond *cond;
  PlayerLogRecord *history;
  size_t history_capacity;
  size_t history_start;
  size_t history_count;
  PlayerLogRecord *queue;
  size_t queue_capacity;
  size_t queue_read;
  size_t queue_count;
  FFPThread *writer;
  FILE *file;
  uint64_t max_file_bytes;
  uint64_t written_bytes;
  volatile int64_t dropped;
  int capture_level;
  int state;
  int stop_requested;
  int initialized;
} PlayerLogContext;

static PlayerLogContext g_log;
static volatile int32_t g_console_enabled;

static int player_log_console_load(void) {
#ifdef _WIN32
  return (int)InterlockedCompareExchange((volatile LONG *)&g_console_enabled,
                                         0, 0);
#else
  return __atomic_load_n(&g_console_enabled, __ATOMIC_RELAXED);
#endif
}

static void player_log_console_store(int enabled) {
#ifdef _WIN32
  InterlockedExchange((volatile LONG *)&g_console_enabled, enabled ? 1 : 0);
#else
  __atomic_store_n(&g_console_enabled, enabled ? 1 : 0, __ATOMIC_RELAXED);
#endif
}

static void player_log_drop_increment(void) {
#ifdef _WIN32
  InterlockedIncrement64((volatile LONG64 *)&g_log.dropped);
#else
  __atomic_add_fetch(&g_log.dropped, 1, __ATOMIC_RELAXED);
#endif
}

static uint64_t player_log_drop_load(void) {
#ifdef _WIN32
  return (uint64_t)InterlockedCompareExchange64(
      (volatile LONG64 *)&g_log.dropped, 0, 0);
#else
  return (uint64_t)__atomic_load_n(&g_log.dropped, __ATOMIC_RELAXED);
#endif
}

static void player_log_drop_reset(void) {
#ifdef _WIN32
  InterlockedExchange64((volatile LONG64 *)&g_log.dropped, 0);
#else
  __atomic_store_n(&g_log.dropped, 0, __ATOMIC_RELAXED);
#endif
}

static uint64_t player_log_now_ms(void) {
#ifdef _WIN32
  FILETIME ft;
  ULARGE_INTEGER value;
  GetSystemTimeAsFileTime(&ft);
  value.LowPart = ft.dwLowDateTime;
  value.HighPart = ft.dwHighDateTime;
  return (value.QuadPart - 116444736000000000ULL) / 10000ULL;
#else
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)tv.tv_usec / 1000ULL;
#endif
}

static FILE *player_log_open_utf8(const char *path) {
#ifdef _WIN32
  wchar_t wide_path[32768];
  int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                                  wide_path, 32768);
  if (count <= 0)
    return NULL;
  return _wfopen(wide_path, L"wb");
#else
  return fopen(path, "wb");
#endif
}

static int player_log_clear_file(FILE *file) {
  if (!file || fflush(file) != 0)
    return -1;
#ifdef _WIN32
  if (_chsize_s(_fileno(file), 0) != 0)
    return -1;
#else
  if (ftruncate(fileno(file), 0) != 0)
    return -1;
#endif
  if (fseek(file, 0, SEEK_SET) != 0)
    return -1;
  fprintf(file, "IRCS-VMS native player diagnostic log\n"
                "Previous content cleared after reaching the size limit\n"
                "------------------------------------------------------------\n");
  fflush(file);
  return 0;
}

static const char *player_log_level_name(int level) {
  if (level <= AV_LOG_FATAL) return "FATAL";
  if (level <= AV_LOG_ERROR) return "ERROR";
  if (level <= AV_LOG_WARNING) return "WARNING";
  if (level <= AV_LOG_INFO) return "INFO";
  if (level <= AV_LOG_VERBOSE) return "VERBOSE";
  if (level <= AV_LOG_DEBUG) return "DEBUG";
  return "TRACE";
}

static void player_log_format_time(uint64_t timestamp_ms, char *buffer,
                                   size_t size) {
  time_t seconds = (time_t)(timestamp_ms / 1000ULL);
  struct tm value;
#ifdef _WIN32
  localtime_s(&value, &seconds);
#else
  localtime_r(&seconds, &value);
#endif
  snprintf(buffer, size, "%04d-%02d-%02d %02d:%02d:%02d.%03u",
           value.tm_year + 1900, value.tm_mon + 1, value.tm_mday,
           value.tm_hour, value.tm_min, value.tm_sec,
           (unsigned)(timestamp_ms % 1000ULL));
}

static void player_log_write_record(FILE *file, const PlayerLogRecord *record) {
  char timestamp[40];
  player_log_format_time(record->timestamp_ms, timestamp, sizeof(timestamp));
  fprintf(file, "%s - %-7s - [%s] %s", timestamp,
          player_log_level_name(record->level), record->component,
          record->message);
  if (record->message[0] &&
      record->message[strlen(record->message) - 1] != '\n')
    fputc('\n', file);
}

static int player_log_writer(void *unused) {
  (void)unused;
  uint64_t last_flush = player_log_now_ms();
  if (g_log.file)
    fprintf(g_log.file, "IRCS-VMS native player diagnostic log\n"
                        "------------------------------------------------------------\n");
  for (;;) {
    PlayerLogRecord record;
    int have_record = 0;
    int should_stop = 0;

    ffp_mutex_lock(g_log.mutex);
    while (g_log.queue_count == 0 && !g_log.stop_requested)
      ffp_cond_wait_timeout(g_log.cond, g_log.mutex, 500);
    if (g_log.queue_count > 0) {
      record = g_log.queue[g_log.queue_read];
      g_log.queue_read = (g_log.queue_read + 1) % g_log.queue_capacity;
      g_log.queue_count--;
      have_record = 1;
    }
    should_stop = g_log.stop_requested && g_log.queue_count == 0;
    ffp_mutex_unlock(g_log.mutex);

    if (have_record && g_log.file) {
      /* Clear before writing, not after: clearing right after the record
       * that crossed the limit erased that (newest) record. */
      int clear_failed = 0;
      if (g_log.written_bytes >= g_log.max_file_bytes) {
        if (player_log_clear_file(g_log.file) == 0) {
          long reset_position = ftell(g_log.file);
          g_log.written_bytes = reset_position > 0
                                    ? (uint64_t)reset_position
                                    : 0;
        } else {
          clear_failed = 1;
          ffp_mutex_lock(g_log.mutex);
          g_log.state = PLAYER_LOG_EXPORT_ERROR;
          g_log.stop_requested = 1;
          should_stop = 1;
          ffp_mutex_unlock(g_log.mutex);
        }
      }
      if (!clear_failed) {
        long before = ftell(g_log.file);
        player_log_write_record(g_log.file, &record);
        long after = ftell(g_log.file);
        if (before >= 0 && after >= before)
          g_log.written_bytes += (uint64_t)(after - before);
      }
    }

    uint64_t now = player_log_now_ms();
    if (g_log.file && now - last_flush >= 1000) {
      fflush(g_log.file);
      last_flush = now;
    }
    if (should_stop)
      break;
  }

  if (g_log.file) {
    uint64_t dropped = player_log_drop_load();
    if (dropped)
      fprintf(g_log.file, "[PLAYER_LOG] dropped=%llu\n",
              (unsigned long long)dropped);
    fflush(g_log.file);
    fclose(g_log.file);
  }
  ffp_mutex_lock(g_log.mutex);
  g_log.file = NULL;
  g_log.state = PLAYER_LOG_EXPORT_STOPPED;
  ffp_mutex_unlock(g_log.mutex);
  return 0;
}

static void player_ffmpeg_log_callback(void *context, int level,
                                       const char *format, va_list args) {
  va_list buffered_args;
  va_copy(buffered_args, args);
  player_log_vwrite(level, "ffmpeg", format, buffered_args);
  va_end(buffered_args);

  if (player_log_console_load())
    av_log_default_callback(context, level, format, args);
}

int player_log_init(size_t memory_bytes) {
  if (g_log.initialized)
    return 0;
  memset(&g_log, 0, sizeof(g_log));
  if (!memory_bytes)
    memory_bytes = PLAYER_LOG_DEFAULT_BYTES;
  size_t count = memory_bytes / sizeof(PlayerLogRecord);
  if (count < PLAYER_LOG_MIN_RECORDS) count = PLAYER_LOG_MIN_RECORDS;
  if (count > PLAYER_LOG_MAX_RECORDS) count = PLAYER_LOG_MAX_RECORDS;
  g_log.mutex = ffp_mutex_create();
  g_log.cond = ffp_cond_create();
  g_log.history = (PlayerLogRecord *)calloc(count, sizeof(PlayerLogRecord));
  g_log.queue = (PlayerLogRecord *)calloc(count * 2, sizeof(PlayerLogRecord));
  if (!g_log.mutex || !g_log.cond || !g_log.history || !g_log.queue) {
    player_log_shutdown();
    return -1;
  }
  g_log.history_capacity = count;
  g_log.queue_capacity = count * 2;
  g_log.capture_level = AV_LOG_INFO;
  g_log.state = PLAYER_LOG_EXPORT_STOPPED;
  g_log.initialized = 1;
  av_log_set_callback(player_ffmpeg_log_callback);
  return 0;
}

void player_log_vwrite(int level, const char *component, const char *format,
                       va_list args) {
  if (!g_log.initialized || level > g_log.capture_level)
    return;
  PlayerLogRecord record;
  memset(&record, 0, sizeof(record));
  record.timestamp_ms = player_log_now_ms();
  record.level = level;
  snprintf(record.component, sizeof(record.component), "%s",
           component ? component : "player");
  vsnprintf(record.message, sizeof(record.message), format, args);

  if (ffp_mutex_trylock(g_log.mutex) != 0) {
    player_log_drop_increment();
    return;
  }
  size_t history_index =
      (g_log.history_start + g_log.history_count) % g_log.history_capacity;
  if (g_log.history_count == g_log.history_capacity) {
    history_index = g_log.history_start;
    g_log.history_start = (g_log.history_start + 1) % g_log.history_capacity;
  } else {
    g_log.history_count++;
  }
  g_log.history[history_index] = record;

  if (g_log.state == PLAYER_LOG_EXPORTING) {
    if (g_log.queue_count < g_log.queue_capacity) {
      size_t index = (g_log.queue_read + g_log.queue_count) % g_log.queue_capacity;
      g_log.queue[index] = record;
      g_log.queue_count++;
      ffp_cond_signal(g_log.cond);
    } else {
      player_log_drop_increment();
    }
  }
  ffp_mutex_unlock(g_log.mutex);
}

void player_log_write(int level, const char *component, const char *format, ...) {
  va_list args;
  va_list buffered_args;
  va_start(args, format);
  va_copy(buffered_args, args);
  player_log_vwrite(level, component, format, buffered_args);
  va_end(buffered_args);

  if (player_log_console_load() && level <= g_log.capture_level) {
    char message[PLAYER_LOG_MESSAGE_BYTES];
    vsnprintf(message, sizeof(message), format, args);
    fprintf(stderr, "[%s] %s", component ? component : "player", message);
    if (message[0] && message[strlen(message) - 1] != '\n')
      fputc('\n', stderr);
    fflush(stderr);
  }
  va_end(args);
}

void player_log_set_console_enabled(int enabled) {
  player_log_console_store(enabled);
}

int player_log_start_export(const char *path, int level,
                            uint64_t max_file_bytes) {
  if (!path || !path[0] || !g_log.initialized)
    return -1;
  ffp_mutex_lock(g_log.mutex);
  int previous_state = g_log.state;
  if (previous_state == PLAYER_LOG_EXPORT_ERROR)
    g_log.state = PLAYER_LOG_EXPORT_STOPPED;
  ffp_mutex_unlock(g_log.mutex);
  if (previous_state != PLAYER_LOG_EXPORT_STOPPED &&
      previous_state != PLAYER_LOG_EXPORT_ERROR)
    return -2;
  if (g_log.writer) {
    ffp_thread_wait(g_log.writer, NULL);
    g_log.writer = NULL;
  }
  FILE *file = player_log_open_utf8(path);
  if (!file)
    return -3;

  ffp_mutex_lock(g_log.mutex);
  g_log.file = file;
  g_log.max_file_bytes = max_file_bytes ? max_file_bytes : PLAYER_LOG_DEFAULT_FILE_BYTES;
  g_log.written_bytes = 0;
  player_log_drop_reset();
  g_log.capture_level = level;
  av_log_set_level(level);
  g_log.queue_read = 0;
  g_log.queue_count = 0;
  for (size_t i = 0; i < g_log.history_count && i < g_log.queue_capacity; ++i) {
    size_t source = (g_log.history_start + i) % g_log.history_capacity;
    g_log.queue[g_log.queue_count++] = g_log.history[source];
  }
  g_log.stop_requested = 0;
  g_log.state = PLAYER_LOG_EXPORTING;
  g_log.writer = ffp_thread_create(player_log_writer, "player-log-writer", NULL);
  if (!g_log.writer) {
    fclose(g_log.file);
    g_log.file = NULL;
    g_log.state = PLAYER_LOG_EXPORT_ERROR;
    ffp_mutex_unlock(g_log.mutex);
    return -4;
  }
  ffp_mutex_unlock(g_log.mutex);
  return 0;
}

void player_log_stop_export(void) {
  if (!g_log.initialized)
    return;
  ffp_mutex_lock(g_log.mutex);
  if (g_log.state != PLAYER_LOG_EXPORTING) {
    ffp_mutex_unlock(g_log.mutex);
    return;
  }
  g_log.state = PLAYER_LOG_EXPORT_STOPPING;
  g_log.capture_level = AV_LOG_WARNING;
  av_log_set_level(AV_LOG_WARNING);
  g_log.stop_requested = 1;
  ffp_cond_signal(g_log.cond);
  ffp_mutex_unlock(g_log.mutex);
}

int player_log_wait_for_stop(uint32_t timeout_ms) {
  uint32_t waited = 0;
  while (player_log_get_state() != PLAYER_LOG_EXPORT_STOPPED) {
    if (waited >= timeout_ms)
      return -1;
#ifdef _WIN32
    Sleep(10);
#else
    struct timespec delay = {0, 10 * 1000 * 1000};
    nanosleep(&delay, NULL);
#endif
    waited += 10;
  }
  if (g_log.writer) {
    ffp_thread_wait(g_log.writer, NULL);
    g_log.writer = NULL;
  }
  return 0;
}

int player_log_get_state(void) {
  if (!g_log.initialized)
    return PLAYER_LOG_EXPORT_STOPPED;
  ffp_mutex_lock(g_log.mutex);
  int state = g_log.state;
  ffp_mutex_unlock(g_log.mutex);
  return state;
}

uint64_t player_log_dropped_count(void) { return player_log_drop_load(); }
int player_log_is_available(void) { return 1; }

void player_log_shutdown(void) {
  if (!g_log.mutex) {
    free(g_log.history);
    free(g_log.queue);
    memset(&g_log, 0, sizeof(g_log));
    return;
  }
  player_log_stop_export();
  if (g_log.writer) {
    ffp_thread_wait(g_log.writer, NULL);
    g_log.writer = NULL;
  }
  av_log_set_callback(av_log_default_callback);
  ffp_cond_destroy(g_log.cond);
  ffp_mutex_destroy(g_log.mutex);
  free(g_log.history);
  free(g_log.queue);
  memset(&g_log, 0, sizeof(g_log));
}

#else

int player_log_init(size_t memory_bytes) {
  (void)memory_bytes;
  av_log_set_level(AV_LOG_QUIET);
  return 0;
}

void player_log_vwrite(int level, const char *component, const char *format,
                       va_list args) {
  (void)level;
  (void)component;
  (void)format;
  (void)args;
}

void player_log_write(int level, const char *component, const char *format,
                      ...) {
  (void)level;
  (void)component;
  (void)format;
}

int player_log_start_export(const char *path, int level,
                            uint64_t max_file_bytes) {
  (void)path;
  (void)level;
  (void)max_file_bytes;
  return -5;
}

void player_log_stop_export(void) {}
int player_log_wait_for_stop(uint32_t timeout_ms) {
  (void)timeout_ms;
  return 0;
}
int player_log_get_state(void) { return PLAYER_LOG_EXPORT_STOPPED; }
uint64_t player_log_dropped_count(void) { return 0; }
int player_log_is_available(void) { return 0; }
void player_log_set_console_enabled(int enabled) { (void)enabled; }
void player_log_shutdown(void) {}

#endif
