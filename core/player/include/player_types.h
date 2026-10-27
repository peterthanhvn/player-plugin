#ifndef PLAYER_TYPES_H
#define PLAYER_TYPES_H

#include <stdint.h>

/* Opaque player handle */
typedef struct Player Player;

/* Zoom Detail view: the part of the source frame a video surface shows.
 * Coordinates are normalized 0..1 on the unrotated source frame, origin
 * top-left, so one view applies to every resolution of the same camera.
 * `size` is the fraction of the frame shown on BOTH axes: the picture keeps
 * its proportions. A zero-initialised value is "not zoomed". Use the
 * player_view_* functions in player.h to change it. */
typedef struct PlayerViewRect {
  int    active; /* 0: the whole frame goes through the normal scale path */
  double cx, cy; /* centre */
  double size;   /* fraction of the frame shown on both axes, (0, 1] */
} PlayerViewRect;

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

/* Colour tags of a frame (player_frame_color). Kept outside PlayerFrameInfo so
 * that struct's layout — and the ABI — does not change. */
typedef enum PlayerColorMatrix {
  PLAYER_MATRIX_BT601 = 0,
  PLAYER_MATRIX_BT709,
  PLAYER_MATRIX_BT2020
} PlayerColorMatrix;

typedef enum PlayerTransfer {
  PLAYER_TRANSFER_SDR = 0,
  PLAYER_TRANSFER_PQ,  /* SMPTE ST 2084 */
  PLAYER_TRANSFER_HLG  /* ARIB STD-B67 */
} PlayerTransfer;

typedef struct PlayerFrameColor {
  PlayerColorMatrix matrix;
  PlayerColorRange range;
  PlayerTransfer transfer;
} PlayerFrameColor;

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
  /* Of frames_displayed (published), how many a newer frame replaced before
   * the renderer took them (latest wins). Cumulative. */
  int frames_superseded;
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

/* Why Qt's render adapter is what it is (player_render_adapter_status). */
typedef enum PlayerRenderAdapterReason {
  PLAYER_RENDER_ADAPTER_NONE = 0,     /* no hardware GPU found */
  PLAYER_RENDER_ADAPTER_PRESET,       /* QT_D3D_ADAPTER_INDEX was already set: kept */
  PLAYER_RENDER_ADAPTER_OFF,          /* PLAYER_RENDER_ADAPTER=off */
  PLAYER_RENDER_ADAPTER_OVERRIDE,     /* PLAYER_RENDER_ADAPTER=0x<high>:0x<low> */
  PLAYER_RENDER_ADAPTER_RECOMMENDED,  /* most video-decode engines */
  PLAYER_RENDER_ADAPTER_SINGLE_GPU,   /* one GPU: nothing to choose */
  PLAYER_RENDER_ADAPTER_ERROR         /* chosen LUID has no DXGI index now */
} PlayerRenderAdapterReason;

typedef struct PlayerRenderAdapterStatus {
  uint32_t luid_low;   /* chosen LUID; 0:0 when nothing was chosen */
  int32_t luid_high;
  int dxgi_index;      /* QT_D3D_ADAPTER_INDEX value (set or preset), -1 if none */
  int reason;          /* PlayerRenderAdapterReason */
  int in_time;         /* 1 no Qt render device yet, 0 Qt already had one, -1 unknown (not checked) */
  int applied;         /* 1: this process set QT_D3D_ADAPTER_INDEX */
} PlayerRenderAdapterStatus;

#endif

