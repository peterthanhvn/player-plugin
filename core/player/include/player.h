
#ifndef PLAYER_H
#define PLAYER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* ============================================================================
 * EXPORT MACROS
 * ============================================================================
 */
#ifdef PLAYER_STATIC
#define PLAYER_API
#elif defined(_WIN32)
#ifdef PLAYER_EXPORTS
#define PLAYER_API __declspec(dllexport)
#else
#define PLAYER_API __declspec(dllimport)
#endif
#else
#define PLAYER_API __attribute__((visibility("default")))
#endif

/* ============================================================================
 * TYPES
 * ============================================================================
 */

/* Opaque player handle */
typedef struct Player Player;

/* Player state */
typedef enum PlayerState {
  PLAYER_STATE_IDLE = 0,
  PLAYER_STATE_OPENING,
  PLAYER_STATE_SWITCHING,
  PLAYER_STATE_PLAYING,
  PLAYER_STATE_PAUSED,
  PLAYER_STATE_STOPPED,
  PLAYER_STATE_NODATA,
  PLAYER_STATE_ERROR,
  PLAYER_STATE_EOF
} PlayerState;

/* Sync mode */
typedef enum PlayerSyncMode {
  PLAYER_SYNC_AUDIO_MASTER = 0, /* Default: sync video to audio */
  PLAYER_SYNC_VIDEO_MASTER,
  PLAYER_SYNC_EXTERNAL_CLOCK
} PlayerSyncMode;

/* Source mechanism for player_open() */
typedef enum PlayerSourceType {
  PLAYER_SOURCE_AUTO     = 0, /* infer by URL scheme: ahihi:// -> client, else avformat */
  PLAYER_SOURCE_AVFORMAT = 1, /* force FFmpeg demuxer */
  PLAYER_SOURCE_CLIENT   = 2, /* force ahihi:// TCP client */
} PlayerSourceType;

/* Nature of the URL content: live stream vs recorded playback */
typedef enum URLSourceType {
  URL_SOURCE_AUTO          = 0,
  URL_SOURCE_LIVE          = 1,
  URL_SOURCE_VIDEOPLAYBACK = 2,
} URLSourceType;

/* Pixel format hint for frame callback */
typedef enum PlayerPixelFormat {
  PLAYER_PIX_FMT_YUV420P = 0, /* I420, most common */
  PLAYER_PIX_FMT_NV12,
  PLAYER_PIX_FMT_RGB24,
  PLAYER_PIX_FMT_RGBA,
  PLAYER_PIX_FMT_BGRA
} PlayerPixelFormat;

/* Render-facing formats published by the latest-frame slot. */
typedef enum PlayerPixFmt {
  PLAYER_PIX_NONE = 0,
  PLAYER_PIX_I420,
  PLAYER_PIX_NV12,
  PLAYER_PIX_D3D11_NV12,
  PLAYER_PIX_BGRA
} PlayerPixFmt;

typedef enum PlayerColorRange {
  PLAYER_RANGE_LIMITED = 0,
  PLAYER_RANGE_FULL
} PlayerColorRange;

typedef enum PlayerDecodeBackend {
  PLAYER_DECODE_SOFTWARE = 0,
  PLAYER_DECODE_D3D11VA_QT,
  PLAYER_DECODE_D3D11VA_SHARED
} PlayerDecodeBackend;
typedef enum PlayerDecodeMode {
  PLAYER_DECODE_MODE_AUTO = 0,
  PLAYER_DECODE_MODE_HARDWARE_ONLY,
  PLAYER_DECODE_MODE_SOFTWARE_ONLY
} PlayerDecodeMode;

typedef struct PlayerFrame PlayerFrame;

typedef struct PlayerFrameInfo {
  int width, height;
  PlayerPixFmt format;
  PlayerColorRange range;
  const uint8_t *plane[3];
  int linesize[3];
  void *native_texture;
  unsigned int native_slice;
  uint64_t seq;
  double pts;
  double duration;
  double total_duration;
} PlayerFrameInfo;

typedef struct PlayerFrameRef {
  uint8_t
      *data[4];    /* Plane pointers (zero-copy, points into internal buffer) */
  int linesize[4]; /* Line sizes per plane */
  int width, height;
  int format; /* AVPixelFormat value */
  double pts;            /* presentation timestamp = current playback time (s) */
  double duration;
  double total_duration; /* total media duration in seconds (0/neg if live/unknown) */
  int valid; /* 1 = frame available, 0 = no frame */
} PlayerFrameRef;

/* Video frame data passed to callback */
typedef struct PlayerVideoFrame {
  uint8_t *data[4]; /* Plane pointers (Y, U, V, A or R, G, B, A) */
  int linesize[4];  /* Line sizes per plane */
  int width;        /* Frame width */
  int height;       /* Frame height */
  int format;       /* AVPixelFormat value */
  double pts;       /* Presentation timestamp in seconds */
  double duration;  /* Frame duration in seconds */
  int64_t pos;      /* Byte position in file (-1 if unknown) */
} PlayerVideoFrame;

/* Audio frame data passed to callback */
typedef struct PlayerAudioFrame {
  uint8_t *data;   /* Audio samples (interleaved) */
  int size;        /* Size in bytes */
  int sample_rate; /* Sample rate (Hz) */
  int channels;    /* Number of channels */
  int format;      /* AVSampleFormat value */
  double pts;      /* Presentation timestamp in seconds */
} PlayerAudioFrame;


/* ============================================================================
 * CALLBACKS
 * ============================================================================
 */

/* Video frame callback - called from decoder thread */
typedef void (*PlayerVideoCallback)(void *user_data,
                                       const PlayerFrameRef *frame);

/* Audio frame callback - called from audio thread */
typedef void (*PlayerAudioCallback)(void *user_data,
                                       const PlayerAudioFrame *frame);

/* State change callback */
typedef void (*PlayerStateCallback)(void *user_data, PlayerState state);

/* Error callback */
typedef void (*PlayerErrorCallback)(void *user_data, int error_code,
                                       const char *message);

/* Position update callback */
typedef void (*PlayerPositionCallback)(void *user_data, double current_time,
                                          double duration);

/* Streaming stats report (pushed to PlayerStatsCallback every interval_ms). */
typedef struct PlayerStatsReport {
  double video_decode_fps, video_display_fps, bitrate_kbps; /* rate over window */
  int vpkt_queue, apkt_queue, vframe_queue, aframe_queue;   /* instantaneous */
  long long total_bytes;
  int frames_decoded, frames_displayed;
  int drops_early, drops_late, drops_queue;
  int packets_per_second;        /* packets received per second (rounded) */
  int frames_decoded_per_second; /* video frames decoded per second (rounded) */
  int width, height;           /* current video resolution in pixels (0 if no video) */
  PlayerDecodeBackend decode_backend; /* actual backend, including fallback */
} PlayerStatsReport;

typedef void (*PlayerStatsCallback)(void *user_data, const PlayerStatsReport *report);

/* Categories to enable (bitmask). Disabled categories skip counting entirely. */
typedef enum {
  PLAYER_STATS_NONE   = 0,
  PLAYER_STATS_INPUT  = 1 << 0,
  PLAYER_STATS_DECODE = 1 << 1,
  PLAYER_STATS_RENDER = 1 << 2,
  PLAYER_STATS_DROP   = 1 << 3,
  PLAYER_STATS_ALL    = 0x0F,
} PlayerStatsCategory;

/* Register a periodic stats callback. cb=NULL or enable_mask=0 disables.
 * The callback fires on the internal process thread — marshal to your UI thread. */
PLAYER_API void player_set_stats_callback(Player *player, PlayerStatsCallback cb,
                                          void *user_data, int interval_ms,
                                          uint32_t enable_mask);

/* Change stats collection at runtime without replacing the callback pointer.
 * This is safe while player threads are running. A zero mask disables the
 * hot-path counters; re-enabling starts a fresh sampling window. */
PLAYER_API void player_configure_stats(Player *player, int interval_ms,
                                       uint32_t enable_mask);

/* ============================================================================
 * LIBRARY FUNCTIONS
 * ============================================================================
 */

/**
 * Get library version string
 */
PLAYER_API const char *player_version(void);

/**
 * Get FFmpeg version string
 */
PLAYER_API const char *player_ffmpeg_version(void);

/**
 * Initialize the library (call once at startup)
 * Returns 0 on success, negative on error
 */
PLAYER_API int player_global_init(void);

/**
 * Cleanup library resources (call once at shutdown)
 */
PLAYER_API void player_global_deinit(void);

/**
 * Set FFmpeg log verbosity level.
 * Values: 0=quiet, 8=panic, 16=fatal, 24=error, 32=warning, 40=info, 48=verbose, 56=debug
 * Default is AV_LOG_ERROR (24) — suppresses HEVC/swscaler warnings.
 */
PLAYER_API void player_set_log_level(int level);

/* ============================================================================
 * PLAYER LIFECYCLE
 * ============================================================================
 */

/**
 * Create a new player instance with default settings.
 * Returns NULL on error.
 */
PLAYER_API Player *player_create(void);

/**
 * Set a player option by name before calling player_open().
 *
 * Player-level options (applied to internal config):
 *   "video_disable"    "0" | "1"
 *   "audio_disable"    "0" | "1"
 *   "output_format"    "0"=auto "1"=NV12 "2"=RGB24 "3"=RGBA "4"=BGRA
 *   "audio_volume"     "0".."100"
 *   "sync_mode"        "0"=audio_master "1"=video_master "2"=ext_clock
 *   "timeout_ms"       milliseconds, "0"=off  (realtime streams only)
 *   "max_queue_size"   bytes, "0"=default (15MB)
 *   "lowres"           "0".."3"
 *   "fast"             "0" | "1"
 *   "decoder_threads"  "0"=auto
 *   "hwaccel"          "cuda" | "dxva2" | "videotoolbox" | ...
 *   "framedrop"        "1"=always "0"=never "-1"=auto
 *   "vfilters"         e.g. "scale=1280:720"
 *   "afilters"         e.g. "volume=0.5"
 *   "autorotate"       "0" | "1"
 *   "filter_nbthreads" "0"=auto
 *
 * All other keys are auto-routed to format_opts or codec_opts using
 * AVOption introspection (same as ffplay's opt_default mechanism):
 *   "rtsp_transport"   "tcp" | "udp"
 *   "probesize"        "500000"
 *   "analyzeduration"  "0"
 *   "low_delay"        "1"
 *   etc.
 *
 * Returns 0 on success, negative on error.
 */
PLAYER_API int player_set_opt(Player *player, const char *key,
                                    const char *value);

/**
 * Destroy player and free all resources.
 */
PLAYER_API void player_destroy(Player *player);

PLAYER_API void player_set_hardware_decode(Player *player, int enabled);
PLAYER_API void player_set_decode_mode(Player *player, PlayerDecodeMode mode);
PLAYER_API void player_configure_decode_scheduler(
    double software_budget_units, double hardware_mpixels_per_second);
PLAYER_API void player_set_software_decode_budget(double budget_units);
PLAYER_API void player_set_d3d11_device(Player *player, void *device);
PLAYER_API void player_set_performance_log(Player *player, int enabled);
PLAYER_API int player_is_hardware_decode_active(Player *player);
PLAYER_API PlayerDecodeBackend player_get_decode_backend(Player *player);
PLAYER_API const char *player_decode_backend_name(PlayerDecodeBackend backend);
PLAYER_API size_t player_get_fallback_reason(Player *player, char *buffer,
                                             size_t buffer_size);

/* Acquire the newest frame selected by process_thread after PTS scheduling. */
PLAYER_API int player_acquire_frame(Player *player, uint64_t last_seq,
                                    PlayerFrame **out);
PLAYER_API uint64_t player_latest_seq(Player *player);
PLAYER_API void player_frame_info(const PlayerFrame *frame,
                                  PlayerFrameInfo *info);
PLAYER_API void player_frame_release(PlayerFrame *frame);

/* ============================================================================
 * PLAYBACK CONTROL
 * ============================================================================
 */

/**
 * Open a media file or stream URL
 * @param player     Player instance.
 * @param url        URL or file path to open.
 * @param seek_time  Initial seek position in seconds (0 = start).
 * @param source     AUTO=by scheme, AVFORMAT=force ffmpeg, CLIENT=force ahihi:// client.
 * @param url_source Content nature: AUTO / LIVE / VIDEOPLAYBACK (default URL_SOURCE_AUTO).
 * Returns 0 on success, negative error code on failure
 */
PLAYER_API int player_open(Player *player, const char *url,
                                 double seek_time, PlayerSourceType source,
                                 URLSourceType url_source);

/**
 * Start or resume playback
 */
PLAYER_API void player_play(Player *player);

/**
 * Pause playback
 */
PLAYER_API void player_pause(Player *player);

/**
 * Toggle play/pause
 */
PLAYER_API void player_toggle_pause(Player *player);

/**
 * Stop playback and close stream
 */
PLAYER_API void player_stop(Player *player);

/**
 * Reconnect to the same (or a new) URL without stopping process_thread.
 *
 * Designed for seamless reconnect after PLAYER_STATE_EOF or
 * PLAYER_STATE_ERROR on live/RTSP streams.
 *
 * IMPORTANT: Must be called from a thread OTHER than the state callback
 * thread (i.e. not from within read_thread). Calling from a dedicated
 * reconnect thread or the Python worker thread is safe.
 *
 * What it does:
 *   - Stops read_thread and decode threads (video/audio/subtitle).
 *   - Closes the network connection (AVFormatContext).
 *   - Flushes packet queues and resets A/V clocks.
 *   - Starts a new read_thread that re-opens the stream and restarts
 *     all decode threads automatically.
 *   - process_thread is kept alive throughout (display loop uninterrupted).
 *
 * @param player     Player instance.
 * @param url        New URL, or NULL to reconnect to the same URL.
 * @param seek_time  Initial seek position in seconds (0 = start).
 * @return 0 on success, negative error code on failure.
 */
PLAYER_API int player_reopen(Player *player, const char *url,
                                   double seek_time);

/**
 * Seek to position in seconds
 * Returns 0 on success
 */
PLAYER_API int player_seek(Player *player, double seconds);

/**
 * Seek relative to current position
 */
PLAYER_API int player_seek_relative(Player *player, double offset);

/**
 * Process video frames (call from main loop)
 * Returns remaining time until next frame in seconds
 */
PLAYER_API double player_process(Player *player);

/**
 * Set volume (0-100)
 */
PLAYER_API void player_set_volume(Player *player, int volume);

/**
 * Get current volume
 */
PLAYER_API int player_get_volume(Player *player);

/**
 * Set mute state
 */
PLAYER_API void player_set_muted(Player *player, int muted);

/**
 * Get mute state
 */
PLAYER_API int player_is_muted(Player *player);

/**
 * Set playback speed (0.5 - 2.0)
 */
PLAYER_API void player_set_speed(Player *player, double speed);

/**
 * Get playback speed
 */
PLAYER_API double player_get_speed(Player *player);

/* ============================================================================
 * STATE QUERY
 * ============================================================================
 */

/**
 * Get current player state
 */
PLAYER_API PlayerState player_get_state(Player *player);
PLAYER_API size_t player_get_error(Player *player, char *buffer,
                                   size_t buffer_size);

/**
 * Check if currently playing
 */
PLAYER_API int player_is_playing(Player *player);

/**
 * Check if paused
 */
PLAYER_API int player_is_paused(Player *player);

/**
 * Get current playback time in seconds
 */
PLAYER_API double player_get_current_time(Player *player);

/**
 * Get total duration in seconds (-1 if unknown/live)
 */
PLAYER_API double player_get_duration(Player *player);

/**
 * Check if stream is seekable
 */
PLAYER_API int player_is_seekable(Player *player);

/**
 * Check if stream is realtime (RTSP, HLS, etc.)
 */
PLAYER_API int player_is_realtime(Player *player);

PLAYER_API int player_get_frame(Player *player,
                                      PlayerFrameRef *frame);

PLAYER_API void player_frame_ref_release(Player *player,
                                         PlayerFrameRef *frame);
/* ============================================================================
 * STREAM INFO
 * ============================================================================
 */

/**
 * Get video width (0 if no video)
 */
PLAYER_API int player_get_video_width(Player *player);

/**
 * Get video height (0 if no video)
 */
PLAYER_API int player_get_video_height(Player *player);

/**
 * Get video frame rate
 */
PLAYER_API double player_get_video_fps(Player *player);
PLAYER_API int player_get_width(Player *player);
PLAYER_API int player_get_height(Player *player);
PLAYER_API double player_get_fps(Player *player);

/**
 * Get audio sample rate
 */
PLAYER_API int player_get_audio_sample_rate(Player *player);

/**
 * Get audio channel count
 */
PLAYER_API int player_get_audio_channels(Player *player);

/**
 * Get video codec name
 */
PLAYER_API const char *player_get_video_codec(Player *player);

/**
 * Get audio codec name
 */
PLAYER_API const char *player_get_audio_codec(Player *player);

/* ============================================================================
 * RECORDING (remux — no re-encode)
 * ============================================================================
 */

/**
 * Start recording the live stream to a container file using remux (raw packet
 * copy, NO re-encode — preserves original quality). Recording begins at the
 * next video keyframe so the resulting file is independently decodable.
 * The container format is inferred from the file extension (use ".mp4").
 *
 * Must be called after player_open() has succeeded (an input must be open).
 * Thread-safe; packets are muxed from the internal read thread.
 *
 * @param player       Player instance.
 * @param output_path  Destination file path (e.g. ".../cam_20260615.mp4").
 * @return 0 on success, negative on error (already recording / not opened /
 *         no recordable stream / I/O error).
 */
PLAYER_API int player_start_recording(Player *player,
                                            const char *output_path);

/**
 * Stop the current recording and finalize the file (writes the trailer).
 * @return 0 on success, negative if no recording was active.
 */
PLAYER_API int player_stop_recording(Player *player);

/**
 * @return 1 if a recording is currently active, 0 otherwise.
 */
PLAYER_API int player_is_recording(Player *player);

/* ============================================================================
 * AUDIO SYNC
 * ============================================================================
 */

/**
 * Report the consumer audio sink's real buffered latency (microseconds).
 * Anchors the audio master clock to actual playback (ffplay/VLC model).
 * Pass <=0 to fall back to the internal hw-buffer estimate.
 * Read lock-free by the audio thread; set it before/early in playback for a stable value.
 */
PLAYER_API void player_set_audio_render_latency_us(Player *player,
                                                         int64_t latency_us);

/**
 * Get the OUTPUT audio spec (post-resample target the delivered PCM uses).
 * Writes freq, channels, AVSampleFormat, bytes/sec via out-pointers (any may
 * be NULL). Returns 0 on success, -1 if there is no audio stream (and sets
 * *freq = 0 so callers can skip audio setup).
 */
PLAYER_API int player_get_audio_spec(Player *player, int *freq,
                                           int *channels, int *sample_fmt,
                                           int *bytes_per_sec);

/** Current audio clock (seconds). NAN if unavailable.
 *  While paused, returns the last-set PTS (not NAN). */
PLAYER_API double player_get_audio_clock(Player *player);

/** Current video clock (seconds). NAN if unavailable.
 *  While paused, returns the last-set PTS (not NAN). */
PLAYER_API double player_get_video_clock(Player *player);

/* ============================================================================
 * CALLBACKS
 * ============================================================================
 */

/**
 * Set video frame callback
 * Called for each decoded video frame (from decoder thread)
 */
PLAYER_API void player_set_video_callback(Player *player,
                                                PlayerVideoCallback callback,
                                                void *user_data);

/**
 * Set audio frame callback
 * If set, audio data is passed to callback instead of SDL output
 */
PLAYER_API void player_set_audio_callback(Player *player,
                                                PlayerAudioCallback callback,
                                                void *user_data);

/**
 * Set state change callback
 */
PLAYER_API void player_set_state_callback(Player *player,
                                                PlayerStateCallback callback,
                                                void *user_data);

/**
 * Set error callback
 */
PLAYER_API void player_set_error_callback(Player *player,
                                                PlayerErrorCallback callback,
                                                void *user_data);

/**
 * Set position update callback (called periodically during playback)
 */
PLAYER_API void player_set_position_callback(
    Player *player, PlayerPositionCallback callback, void *user_data,
    int interval_ms /* Update interval, 0 = default (500ms) */
);

/**
 * Dynamically change video filters (e.g. scale)
 * Triggers re-configuration of the filter graph gracefully.
 * Thread-safe: protected by vfilter_mutex.
 */
PLAYER_API void player_set_video_filter(Player *player,
                                              const char *vfilters);

/**
 * Get a copy of the current video filter string.
 * Returns av_strdup'd copy — caller must av_free() it.
 * Returns NULL if no filter is set.
 * Thread-safe: protected by vfilter_mutex.
 */
PLAYER_API char *player_get_video_filter(Player *player);

/* Set the desired software-frame output size in physical pixels. The value is
 * applied by process_thread to the next selected frame; it never scales on the
 * caller thread and never affects native D3D11 frames. Zero selects source
 * size. The output never upscales beyond the decoded source. */
PLAYER_API void player_set_output_size(Player *player, int width, int height);

/* ============================================================================
 * STATISTICS
 * ============================================================================
 */

typedef struct PlayerStats {
  /* Video */
  int video_frames_decoded;
  int video_frames_displayed;
  int video_frames_dropped;
  double video_decode_fps;
  double video_display_fps;

  /* Audio */
  int audio_frames_decoded;

  /* Buffers */
  int video_queue_size;       /* Packets in video queue */
  int audio_queue_size;       /* Packets in audio queue */
  int video_frame_queue_size; /* Decoded frames waiting */
  int audio_frame_queue_size;

  /* Network */
  int64_t bytes_read;
  double bitrate_kbps;
} PlayerStats;

/**
 * Get current statistics
 */
PLAYER_API void player_get_stats(Player *player,
                                       PlayerStats *stats);

/**
 * Cycle through available streams of a specific type
 * codec_type: 0 = Video, 1 = Audio, 2 = Subtitle (AVMEDIA_TYPE values)
 */
PLAYER_API void player_cycle_stream(Player *player, int codec_type);

/**
 * Seek to chapter
 * incr: +1 for next chapter, -1 for previous chapter
 * Returns 0 on success, < 0 on error
 */
PLAYER_API int player_seek_chapter(Player *player, int incr);

#ifdef __cplusplus
}
#endif

#endif /* PLAYER_H */
