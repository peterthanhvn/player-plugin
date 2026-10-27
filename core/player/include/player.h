
#ifndef PLAYER_H
#define PLAYER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>
#include "player_types.h"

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
/* Phase one: reject new creation and backend migrations; existing owners must
 * stop/destroy their Players. Does not join threads or free live Players. */
PLAYER_API void player_global_request_shutdown(void);
/* Phase two: 0 after teardown, negative EBUSY while native Players (including
 * create/destroy in flight) remain. May block on monitor/driver joins: use a
 * worker. The legacy void deinit also refuses teardown when Players remain. */
PLAYER_API int player_global_try_deinit(void);

/* GPU the host should create its Qt/D3D11 render device on: the hardware
 * adapter with the most video-decode engines, ties broken by more available
 * memory. Measured values only. Does not need player_global_init.
 * Returns 0 with the LUID in luid_low/luid_high, negative when no hardware
 * GPU exists. */
PLAYER_API int player_recommended_render_adapter(uint32_t *luid_low, int32_t *luid_high);
/* Number of hardware GPUs (software/Basic Render excluded). Does not need
 * player_global_init. */
PLAYER_API int player_gpu_adapter_count(void);
/* Qt's render adapter is chosen once per process by the first
 * player_global_init, whichever path reaches it first:
 *  - the QML plugin's process startup: a QCoreApplication pre-routine when
 *    playerqml.dll loads before the application, or the exported
 *    player_plugin_process_startup (called by the Python SDK's prepare(),
 *    queued by the plugin otherwise). This path checks whether Qt already has
 *    a render device (in_time 0/1);
 *  - player_create, or a direct player_global_init by a host without the
 *    plugin: nobody checked, in_time = -1 (unknown).
 * On 2+ GPUs it sets QT_D3D_ADAPTER_INDEX to the recommended adapter unless
 * the env already has it or PLAYER_RENDER_ADAPTER says otherwise; with an
 * unknown in_time it still sets it (best effort), so applied=1 is then no
 * guarantee that Qt uses it. 0 with *out filled, negative before that
 * selection ran. */
PLAYER_API int player_render_adapter_status(PlayerRenderAdapterStatus *out);
/* INTERNAL (QML plugin only, not part of the host API): report whether Qt
 * already created its render device, before player_global_init runs. */
PLAYER_API void player_render_adapter_set_in_time(int in_time);
/* INTERNAL (QML plugin only): keep the calling thread (the Qt scene-graph
 * render thread) on the performance cores of a hybrid CPU, so it does not
 * end up on the efficiency cores when the host window loses the focus.
 * Number of cores it may now run on, 0 when nothing changed (not hybrid,
 * non-Windows). Logged once per process. */
PLAYER_API int player_render_thread_qos(void);

/**
 * Set FFmpeg log verbosity level.
 * Values: 0=quiet, 8=panic, 16=fatal, 24=error, 32=warning, 40=info, 48=verbose, 56=debug
 * Default is AV_LOG_ERROR (24) — suppresses HEVC/swscaler warnings.
 */
PLAYER_API void player_set_log_level(int level);

typedef enum PlayerLogExportState {
  PLAYER_LOG_EXPORT_STOPPED = 0,
  PLAYER_LOG_EXPORTING = 1,
  PLAYER_LOG_EXPORT_STOPPING = 2,
  PLAYER_LOG_EXPORT_ERROR = 3
} PlayerLogExportState;

typedef enum PlayerLogLevel {
  PLAYER_LOG_LEVEL_ERROR = 16,
  PLAYER_LOG_LEVEL_WARNING = 24,
  PLAYER_LOG_LEVEL_INFO = 32,
  PLAYER_LOG_LEVEL_DEBUG = 48
} PlayerLogLevel;

/* Native diagnostics. Log messages never cross into the host language.
 * init() keeps a bounded in-memory history and performs no disk I/O.
 * start_export() dumps that history, then writes new records asynchronously. */
PLAYER_API int player_log_start_export(const char *utf8_path, int level,
                                       uint64_t max_file_bytes);
PLAYER_API void player_log_stop_export(void);
PLAYER_API int player_log_wait_for_stop(uint32_t timeout_ms);
PLAYER_API int player_log_get_state(void);
PLAYER_API uint64_t player_log_dropped_count(void);
PLAYER_API int player_log_is_available(void);
/* Mirror native player/FFmpeg diagnostics to the process terminal. This is
 * independent from file export and performs no Python callbacks. */
PLAYER_API void player_log_set_console_enabled(int enabled);
PLAYER_API void player_log_write(int level, const char *component,
                                 const char *format, ...);

/* Internal/native call sites use this macro so benchmark builds remove the
 * call and argument evaluation completely. Exported functions remain present
 * for ABI compatibility when diagnostics are disabled. */
#ifndef PLAYER_ENABLE_DIAGNOSTIC_LOG
#define PLAYER_ENABLE_DIAGNOSTIC_LOG 1
#endif
#if PLAYER_ENABLE_DIAGNOSTIC_LOG
#define PLAYER_DIAGNOSTIC_LOG(...) player_log_write(__VA_ARGS__)
#else
#define PLAYER_DIAGNOSTIC_LOG(...) ((void)0)
#endif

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
PLAYER_API void player_set_d3d11_device(Player *player, void *device);
/* Render rate cap of the cell showing this player (VideoItem.maxRenderFps;
 * default 30, clamped to 1..240). Costs the render term of the open-time GPU
 * placement; set before player_open. */
PLAYER_API void player_set_max_render_fps(Player *player, int fps);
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
/* Matrix: the stream's tag; untagged → height >= 720 ? BT.709 : BT.601. */
PLAYER_API void player_frame_color(const PlayerFrame *frame,
                                   PlayerFrameColor *out);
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
 * ZOOM DETAIL VIEW
 * ============================================================================
 * A PlayerViewRect (player_types.h) selects the part of the source frame that
 * is shown. The player_view_* functions are pure: they only read and write the
 * value passed in, take no lock and may be called from any thread.
 *
 * Gesture coordinates are normalized 0..1 on the picture CURRENTLY SHOWN
 * (zoomed or not), origin top-left; each call maps them through the current
 * view, so region and wheel gestures can be mixed in any order.
 * `min_size` limits zoom-in (smallest allowed `size`); it is never taken
 * below 1/32. Invalid arguments leave the view unchanged.
 */

/* Show the whole frame again. */
PLAYER_API void player_view_reset(PlayerViewRect *view);

/* The user drew a rectangle with centre (cx, cy) and size (w, h). The larger
 * side decides the zoom, so the whole rectangle stays visible. */
PLAYER_API void player_view_zoom_region(PlayerViewRect *view, double cx,
                                        double cy, double w, double h,
                                        double min_size);

/* The user scrolled `notches` wheel notches (angleDelta / 120; positive zooms
 * in, fractions allowed) with the cursor at (cx, cy). The source point under
 * the cursor stays under the cursor. Zooming out to the whole frame
 * deactivates the view. */
PLAYER_API void player_view_zoom_wheel(PlayerViewRect *view, double cx,
                                       double cy, double notches,
                                       double min_size);

/* Take over a view computed elsewhere (another surface showing the same
 * camera). Unlike the zoom functions this is absolute: the result does not
 * depend on the view's previous value, and no caller-specific zoom limit is
 * applied, so two surfaces given the same values show the same picture.
 * active == 0, or values that do not describe part of the frame, give the
 * whole frame; the centre is moved so the view stays inside it. */
PLAYER_API void player_view_set(PlayerViewRect *view, int active, double cx,
                                double cy, double size);

/* Non-zero when both views show the same part of the frame. NULL and inactive
 * views are all "the whole frame". */
PLAYER_API int player_view_equal(const PlayerViewRect *a,
                                 const PlayerViewRect *b);

/* Pixel rectangle of the view inside a frame of the given size: even-aligned
 * for 4:2:0 chroma, at least 2x2, always inside the frame. The whole frame
 * for a NULL or inactive view. Output pointers may be NULL. */
PLAYER_API void player_view_source_rect(const PlayerViewRect *view,
                                        int frame_width, int frame_height,
                                        int *x, int *y, int *width,
                                        int *height);

/* Set the view the Player applies. NULL or an inactive view shows the whole
 * frame. The Player keeps it across player_open/stop/reopen and decoder
 * switches. Software frames are cropped by process_thread before they are
 * scaled; native D3D11 frames are left whole for the renderer to crop with
 * player_view_source_rect(). The last shown frame is delivered again, so the
 * change is visible while paused or while no new frame is arriving. */
PLAYER_API void player_set_view_rect(Player *player, const PlayerViewRect *view);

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
