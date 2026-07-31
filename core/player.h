/*
 * Simple Player Library — Public API
 *
 * Minimal video player using FFmpeg.
 * Only video (no audio), designed for learning FFmpeg pipeline.
 */

#ifndef PLAYER_H
#define PLAYER_H

#include <stdint.h>

/* Export macros */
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

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handle */
typedef struct Player Player;

/**
 * Callback function type for new frames.
 * @param user_data Opaque pointer passed to player_set_frame_callback
 * @param data      Pointer to RGB24 frame data (valid only during callback)
 * @param size      Size of data in bytes
 * @param width     Frame width
 * @param height    Frame height
 */
typedef void (*player_frame_callback)(void *user_data, uint8_t *data, int size,
                                      int width, int height);

/**
 * Create a new player instance.
 * Returns NULL on failure.
 */
PLAYER_API Player *player_create(void);

/**
 * Destroy player and free all resources.
 */
PLAYER_API void player_destroy(Player *p);

/**
 * Open a media file or stream URL and start decoding.
 * Returns 0 on success, negative on error.
 */
PLAYER_API int player_open(Player *p, const char *url, const char *id, int index);

/**
 * Stop decoding and close the stream.
 */
PLAYER_API void player_close(Player *p);

/**
 * Copy the latest decoded frame into caller's buffer (RGB24 format).
 *
 * Returns 1 if a new frame was copied, 0 if no new frame.
 * The copy happens under lock, so the buffer is safe to use after return.
 *
 * @param out_buf  [in]  caller-allocated buffer (at least width*height*3 bytes)
 * @param buf_size [in]  size of out_buf in bytes
 * @param width    [out] frame width
 * @param height   [out] frame height
 */
PLAYER_API int player_get_frame(Player *p, uint8_t *out_buf, int buf_size,
                                int *width, int *height);

/**
 * Get required buffer size for player_get_frame (width * height * 3).
 * Returns 0 if no stream is open.
 */
PLAYER_API int player_get_frame_size(Player *p);

/**
 * Get video dimensions and frame rate.
 * Valid after player_open() succeeds.
 */
PLAYER_API int player_get_width(Player *p);
PLAYER_API int player_get_height(Player *p);
PLAYER_API double player_get_fps(Player *p);

/**
 * Check if player is currently running (open and decoding).
 */
PLAYER_API int player_is_running(Player *p);

/**
 * Register a callback to be called whenever a new frame is decoded.
 */
PLAYER_API void player_set_frame_callback(Player *p, player_frame_callback cb,
                                          void *user_data);

/**
 * Set the display output size.
 * sws_scale will scale to exactly (w, h) before calling the frame callback,
 * so the callback delivers pre-scaled data and Python never needs to scale.
 * Pass (0, 0) to revert to full source resolution.
 * Takes effect on the next decoded frame.
 */
PLAYER_API void player_set_display_size(Player *p, int w, int h);

/**
 * Get the original source frame dimensions (before any display scaling).
 * Returns 0 until the first frame has been decoded.
 */
PLAYER_API int player_get_src_width(Player *p);
PLAYER_API int player_get_src_height(Player *p);

#ifdef __cplusplus
}
#endif

#endif /* PLAYER_H */
