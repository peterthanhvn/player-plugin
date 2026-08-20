
#ifndef PLAYER_INTERNAL_H
#define PLAYER_INTERNAL_H

#include "player.h"
#include "player_compat.h"

/* FFmpeg headers */
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/bprint.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/fifo.h>
#include <libavutil/imgutils.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include "player_stats.h"
#include "frame_slot.h"
#include "output_scaler.h"
#include "hw_decoder.h"
#include "decode_scheduler.h"


#define MAX_QUEUE_SIZE (15 * 1024 * 1024)
#define MIN_FRAMES 25
#define EXTERNAL_CLOCK_MIN_FRAMES 2
#define EXTERNAL_CLOCK_MAX_FRAMES 10

/* A/V sync thresholds */
#define AV_SYNC_THRESHOLD_MIN 0.04
#define AV_SYNC_THRESHOLD_MAX 0.1
#define AV_SYNC_FRAMEDUP_THRESHOLD 0.1
#define AV_NOSYNC_THRESHOLD 10.0

/* Audio speed correction */
#define SAMPLE_CORRECTION_PERCENT_MAX 10

/* External clock speed limits */
#define EXTERNAL_CLOCK_SPEED_MIN 0.900
#define EXTERNAL_CLOCK_SPEED_MAX 1.010
#define EXTERNAL_CLOCK_SPEED_STEP 0.001

/* Audio difference average samples */
#define AUDIO_DIFF_AVG_NB 20

/* Refresh rate */
#define REFRESH_RATE 0.01

/* Audio sample buffer */
#define SAMPLE_ARRAY_SIZE (8 * 65536)

/* Frame queue sizes */
#define VIDEO_PICTURE_QUEUE_SIZE 3
#define SUBPICTURE_QUEUE_SIZE 16
#define SAMPLE_QUEUE_SIZE 9
#define FRAME_QUEUE_SIZE                                                       \
  FFMAX(SAMPLE_QUEUE_SIZE,                                                     \
        FFMAX(VIDEO_PICTURE_QUEUE_SIZE, SUBPICTURE_QUEUE_SIZE))

/* TRAN DO TRE cua videoq, tinh bang GIAY. Day la con so dieu khien duy nhat.
 *
 * cap thuc te = fps x hang so nay, tinh mot lan trong stream_component_open().
 *
 * Vi sao khong chan bang so packet: do tre = so packet / fps, nen mot hang so
 * packet khong giu duoc loi hua "duoi X giay" khi doi camera —
 *     64 packet = 1.07s o 60fps, 2.13s o 30fps, 2.56s o 25fps.
 * Quy ve thoi gian thi moi camera deu duoc cung mot tran.
 *
 * Do duoc o 20 luong 4K60: cap 64 (1.07s) cho fps trung binh 18.4 — Y HET cap
 * 139 (2.3s) — nen siet xuong khong mat thong luong, chi doi lai nhung lan
 * nhay GOP day hon. Va nhay GOP day KHONG dong nghia dung hinh: do duoc 230
 * lan nhay ma khong lan nao dung hinh, vi chu ky nhay tu khoa pha voi nhip GOP
 * (queue phinh 42 pkt/s nen tu rong toi cap mat ~1.5s, trong khi keyframe ve
 * moi 2s).
 *
 * Ghi chu: truoc do toi cho rang cap PHAI >= GOP, neu khong se luon roi vao
 * nhanh xoa-sach-va-doi va dung hinh ca mot GOP. Do liem log13 bac bo lap luan
 * do — no dung cho truong hop xau nhat nhung bo qua chuyen chu ky tu khoa pha. */
#define VIDEOQ_MAX_LATENCY_S 0.9

/* San: duoi muc nay queue qua nong, mot cum packet ve don la flush. */
#define VIDEOQ_MIN_PACKETS 20

/* Tran bo nho tuyet doi, phong khi fps bao sai (vd 1000fps). */
#define VIDEOQ_MAX_PACKETS 300

/* Framedrop chi duoc phep vut khi vidclk vua duoc set trong khoang nay.
 *
 * vidclk ngoai suy theo gio thuc nhung chi duoc set lai khi mot frame that su
 * hien ra. Qua nguong nay ma chua co frame nao thi no da chay truoc noi dung
 * va khong con la moc dang tin — xem get_video_frame().
 *
 * 300ms: o 60fps mot luong khoe hien frame moi ~16ms, nen 300ms tuong duong
 * bo lo ~18 frame lien tiep. Du rong de tut hau nhat thoi khong bi cham vao,
 * du hep de vong xoay chet bi cat trong vong mot phan ba giay. */
#define FRAMEDROP_CLOCK_STALE_US 300000

/* ============================================================================
 * INTERNAL PLAYER CONFIG
 * ============================================================================
 */

typedef struct PlayerConfig {
  /* Stream selection */
  int video_disable;
  int audio_disable;
  int output_format; /* PlayerPixelFormat: 0=auto 1=NV12 2=RGB24 3=RGBA 4=BGRA */

  /* Audio */
  int audio_volume; /* 0-100 */

  /* A/V sync */
  int sync_mode; /* PlayerSyncMode */

  /* Network */
  int timeout_ms; /* Read-stall timeout for realtime streams (ms, 0=off) */

  /* Buffering */
  int max_queue_size; /* Max packet queue bytes (0 = MAX_QUEUE_SIZE default) */

  /* Decoding */
  int lowres;          /* Decoder lowres level 0-3 */
  int fast;            /* Allow non-spec-compliant optimizations */
  int decoder_threads; /* 0 = FFmpeg auto */
  PlayerDecodeMode decode_mode;
  char *hwaccel;       /* av_strdup'd, NULL = disabled */

  /* Playback */
  int framedrop; /* 1=always, 0=never, -1=auto */

  /* Filters */
  char *vfilters;      /* av_strdup'd, NULL = none */
  char *afilters;      /* av_strdup'd, NULL = none */
  int autorotate;
  int filter_nbthreads; /* 0 = auto */
} PlayerConfig;

/* ============================================================================
 * PACKET QUEUE
 * ============================================================================
 */

typedef struct MyAVPacketList {
  AVPacket *pkt;
  int serial;
} MyAVPacketList;

typedef struct PacketQueue {
  AVFifo *pkt_list;
  int nb_packets;
  int size;
  int64_t duration;
  int abort_request;
  int serial;
  /* Overflow policy — 0 (default) disables it and the queue grows unbounded.
   * When > 0, packet_queue_put() never blocks the producer; it discards a GOP
   * at a time instead. Enable on video queues only: audio packets are all
   * flagged AV_PKT_FLAG_KEY, so every packet would look like a resync point. */
  int max_packets;
  int need_key;    /* queue was emptied: skip packets until the stream resyncs */
  /* Bat khi vua nhay GOP: decoder phai avcodec_flush_buffers() truoc khi giai
   * ma tiep. TACH RIENG khoi q->serial co chu y — doi serial se keo theo viec
   * video_thread dung lai toan bo filter graph (1.2-1.4 giay moi lan), trong
   * khi o day ta chi can don DPB. Xem packet_queue_take_flush(). */
  int pending_flush;
  /* Do toc do packet ve de quy tran do tre (giay) thanh so packet. Khong tin
   * duoc metadata: server client-source bao fps=0 va frame_rate=0/0 nen
   * av_guess_frame_rate() vo dung. Xem packet_queue_overflow_locked(). */
  int64_t rate_t0;   /* moc cua so do hien tai */
  int rate_count;    /* so packet da ve trong cua so */
  double pkt_rate;   /* packet/giay do duoc; 0 = chua do xong */
  PlayerStatsCore *stats; /* optional owner used for overflow-drop accounting */
  FFPMutex *mutex;
  FFPCond *cond;
} PacketQueue;

/* Packet Queue functions */
int packet_queue_init(PacketQueue *q, PlayerStatsCore *stats);
void packet_queue_destroy(PacketQueue *q);
void packet_queue_flush(PacketQueue *q);
void packet_queue_abort(PacketQueue *q);
void packet_queue_start(PacketQueue *q);
int packet_queue_put(PacketQueue *q, AVPacket *pkt);
int packet_queue_put_nullpacket(PacketQueue *q, AVPacket *pkt,
                                int stream_index);
int packet_queue_get(PacketQueue *q, AVPacket *pkt, int block, int *serial);
int packet_queue_take_flush(PacketQueue *q);

/* ============================================================================
 * AUDIO PARAMS
 * ============================================================================
 */

typedef struct AudioParams {
  int freq;
  AVChannelLayout ch_layout;
  enum AVSampleFormat fmt;
  int frame_size;
  int bytes_per_sec;
} AudioParams;

/* ============================================================================
 * CLOCK
 * ============================================================================
 */

typedef struct Clock {
  double pts;       /* clock base */
  double pts_drift; /* clock base minus time at which we updated the clock */
  double last_updated;
  double speed;
  int serial; /* clock is based on a packet with this serial */
  int paused;
  int *queue_serial; /* pointer to the current packet queue serial */
} Clock;

/* Clock functions */
void init_clock(Clock *c, int *queue_serial);
double get_clock(Clock *c);
void set_clock(Clock *c, double pts, int serial);
void set_clock_at(Clock *c, double pts, int serial, double time);
void set_clock_speed(Clock *c, double speed);
void sync_clock_to_slave(Clock *c, Clock *slave);

/* ============================================================================
 * FRAME
 * ============================================================================
 */

typedef struct FrameData {
  int64_t pkt_pos;
  int live_edge;      /* 1 only on the one-shot cache->live boundary packet */
  int64_t enqueue_ts; /* av_gettime_relative() when packet entered videoq */
} FrameData;

typedef struct Frame {
  AVFrame *frame;
  AVSubtitle sub;
  int serial;
  double pts;         /* presentation timestamp for the frame */
  double duration;    /* estimated duration of the frame */
  int64_t pos;        /* byte position of the frame in the input file */
  int width;
  int height;
  int format;
  AVRational sar;
  int uploaded;
  int flip_v;
  int live_edge;      /* propagated from FrameData.live_edge: 1 on the boundary frame */
  int64_t enqueue_ts; /* propagated from FrameData.enqueue_ts */
} Frame;

/* ============================================================================
 * FRAME QUEUE
 * ============================================================================
 */

typedef struct FrameQueue {
  Frame queue[FRAME_QUEUE_SIZE];
  int rindex; /* read index */
  int windex; /* write index */
  int size;
  int max_size;
  int keep_last;
  int rindex_shown;
  FFPMutex *mutex;
  FFPCond *cond;
  PacketQueue *pktq;
} FrameQueue;

/* Frame Queue functions */
int frame_queue_init(FrameQueue *f, PacketQueue *pktq, int max_size,
                     int keep_last);
void frame_queue_destroy(FrameQueue *f);
void frame_queue_signal(FrameQueue *f);
void frame_queue_unref_item(Frame *vp);
Frame *frame_queue_peek(FrameQueue *f);
Frame *frame_queue_peek_next(FrameQueue *f);
Frame *frame_queue_peek_last(FrameQueue *f);
Frame *frame_queue_peek_writable(FrameQueue *f);
Frame *frame_queue_peek_readable(FrameQueue *f);
void frame_queue_push(FrameQueue *f);
void frame_queue_next(FrameQueue *f);
int frame_queue_nb_remaining(FrameQueue *f);
int64_t frame_queue_last_pos(FrameQueue *f);

/* ============================================================================
 * DECODER
 * ============================================================================
 */

typedef struct Decoder {
  AVPacket *pkt;
  PacketQueue *queue;
  AVCodecContext *avctx;
  int pkt_serial;
  int finished;
  int packet_pending;
  FFPCond *empty_queue_cond;
  int64_t start_pts;
  AVRational start_pts_tb;
  int64_t next_pts;
  AVRational next_pts_tb;
  FFPThread *decoder_tid;
  HwDecoder *hw_decoder;
  double software_weight;
} Decoder;

/* Decoder functions */
int decoder_init(Decoder *d, AVCodecContext *avctx, PacketQueue *queue,
                 FFPCond *empty_queue_cond);
int decoder_decode_frame(Decoder *d, AVFrame *frame, AVSubtitle *sub);
void decoder_destroy(Decoder *d);
void decoder_abort(Decoder *d, FrameQueue *fq);
int decoder_start(Decoder *d, int (*fn)(void *), const char *thread_name,
                  void *arg);

/* ============================================================================
 * SYNC MODES
 * ============================================================================
 */

enum {
  AV_SYNC_AUDIO_MASTER, /* default choice */
  AV_SYNC_VIDEO_MASTER,
  AV_SYNC_EXTERNAL_CLOCK, /* synchronize to an external clock */
};

/* ============================================================================
 * SHOW MODES
 * ============================================================================
 */

enum ShowMode {
  SHOW_MODE_NONE = -1,
  SHOW_MODE_VIDEO = 0,
  SHOW_MODE_WAVES,
  SHOW_MODE_RDFT,
  SHOW_MODE_NB
};

/* ============================================================================
 * VIDEO STATE (MAIN PLAYER STATE)
 * ============================================================================
 */

struct Player {
  /* Thread management */
  FFPThread *read_tid;
  FFPThread *process_tid;
  FrameSlot frame_slot;

  HwDecoder *hw_decoder;
  FFPMutex *state_mutex; /* protects last_error fields */
  int performance_log;

  /* Input format */
  const AVInputFormat *iformat;
  AVFormatContext *ic;

  /* Source selection (player_open). */
  PlayerSourceType source_type; /* chosen mechanism, remembered for reopen */
  URLSourceType url_source;     /* content nature: auto / live / video-playback */
  int is_client_source;            /* derived: 1 => use player:// TCP client */
  void *client_source;             /* ClientSource*, owned by player_source_client.c */
  int live_edge;                   /* player client: latched 1 once the live-edge frame is
                                    * displayed; before it, backlog is fast-forwarded */
  int softcatch_active;            /* 1 while soft live-catchup speedup is in effect */

  /* Control flags */
  int abort_request;
  int read_abort_request; /* set by player_reopen() to stop only read_thread,
                           * without stopping process_thread */
  int force_refresh;
  int paused;
  int last_paused;
  int queue_attachments_req;
  int seek_req;
  int seek_flags;
  int64_t seek_pos;
  int64_t seek_rel;

  double seek_target_time;
  int accurate_seek_v_active;
  int accurate_seek_a_active;
  int read_pause_return;
  int realtime;
  int eof;
  double seek_time;
  int64_t last_read_time; /* Time of last successful av_read_frame() in us */
  int64_t open_start_time; /* Wall-clock when avformat_open_input was called; 0 when not opening */
  int64_t vpkt_count;      /* running 1-based count of video packets read/enqueued (I-frame diagnostics) */

  /* Moc: lan cuoi vidclk duoc set boi mot frame THAT SU hien ra. Framedrop
   * doc no de biet vidclk con dang tin hay dang ngoai suy chay khong — xem
   * get_video_frame() va FRAMEDROP_CLOCK_STALE_US. */
  int64_t vidclk_set_us;

  /* Clocks */
  Clock audclk;
  Clock vidclk;
  Clock extclk;

  /* Frame queues */
  FrameQueue pictq;
  FrameQueue subpq;
  FrameQueue sampq;

  /* Decoders */
  Decoder auddec;
  Decoder viddec;
  Decoder subdec;

  /* Audio */
  int audio_stream;
  AVStream *audio_st;
  PacketQueue audioq;
  int audio_hw_buf_size;
  uint8_t *audio_buf;
  uint8_t *audio_buf1;
  unsigned int audio_buf_size;
  unsigned int audio_buf1_size;
  int audio_buf_index;
  int audio_write_buf_size;
  int audio_volume;
  int muted;
  AudioParams audio_src;
  AudioParams audio_filter_src;
  AudioParams audio_tgt;
  SwrContext *swr_ctx;

  /* Audio Filters */
  AVFilterContext *in_audio_filter;  /* first filter in audio chain */
  AVFilterContext *out_audio_filter; /* last filter in audio chain */
  AVFilterGraph *agraph;             /* audio filter graph */
  double audio_clock;
  int audio_clock_serial;
  double audio_diff_cum;
  double audio_diff_avg_coef;
  double audio_diff_threshold;
  int audio_diff_avg_count;
  int64_t audio_render_latency_us; /* real sink latency reported by consumer; <=0 => use ffplay hw-buf fallback */
  int64_t aclk_log_last_us; /* per-player throttle for [ACLK] diagnostic log */
  int64_t audio_pace_start; /* wall-clock origin (us) for cumulative audio pacing */
  int64_t audio_pace_bytes; /* bytes delivered since the pace origin */
  int64_t audio_pace_last;  /* wall-clock (us) of the last delivery */

  /* Video */
  int video_stream;
  AVStream *video_st;
  PacketQueue videoq;
  double max_frame_duration;
  PlayerOutputScaler output_scaler;
  double frame_timer;
  double frame_last_returned_time;
  double frame_last_filter_delay;

  /* Video Filters */
  AVFilterContext *in_video_filter;  /* first filter in video chain */
  AVFilterContext *out_video_filter; /* last filter in video chain */
  int vfilter_idx;                   /* current video filter index */

  /* Subtitle */
  int subtitle_stream;
  AVStream *subtitle_st;
  PacketQueue subtitleq;
  struct SwsContext *sub_convert_ctx;

  /* Display */
  enum ShowMode show_mode;
  int16_t sample_array[SAMPLE_ARRAY_SIZE];
  int sample_array_index;
  int last_i_start;
  int width, height, xleft, ytop;
  int step;

  /* Sync */
  int av_sync_type;

  /* Filename */
  char *filename;

  /* State */
  PlayerState state;

  /* Last stream indices */
  int last_video_stream;
  int last_audio_stream;
  int last_subtitle_stream;

  /* Thread synchronization */
  FFPCond *continue_read_thread;
  FFPMutex *wait_mutex;
  /* Protected by wait_mutex. player_reopen() gates process_thread before it
   * tears down decoder/queue state that player_process() reads. */
  int reopening;
  int process_active;

  /* Callbacks */
  PlayerVideoCallback video_callback;
  void *video_callback_data;
  PlayerAudioCallback audio_callback;
  void *audio_callback_data;
  PlayerStateCallback state_callback;
  void *state_callback_data;
  PlayerErrorCallback error_callback;
  void *error_callback_data;
  int last_error_code;
  char last_error[256];
  PlayerPositionCallback position_callback;
  void *position_callback_data;
  int position_interval_ms;

  /* Configuration */
  PlayerConfig config;
  FFPMutex *vfilter_mutex; /* protects config.vfilters read/write */

  /* Pending AVDictionary options accumulated via player_set_opt().
   * Applied at avformat_open_input / avcodec_open2 time. */
  AVDictionary *pending_format_opts;
  AVDictionary *pending_codec_opts;

  /* Statistics */
  PlayerStatsCore stats;   /* streaming stats subsystem (atomic, gated) */

  /* Audio output thread */
  FFPThread *audio_tid;
  int audio_output_running;

  /* Playback speed */
  double playback_speed;

  /* Position callback timing */
  int64_t last_position_update;

  /* Recording (remux — no re-encode). All fields guarded by rec_mutex. */
  FFPMutex *rec_mutex;
  AVFormatContext *rec_oc;    /* output container, NULL = not recording */
  int rec_video_in_idx;       /* input video stream index being recorded (-1) */
  int rec_audio_in_idx;       /* input audio stream index being recorded (-1) */
  int rec_video_out_idx;      /* output video stream index (-1 = none) */
  int rec_audio_out_idx;      /* output audio stream index (-1 = none) */
  int rec_started;            /* 0 until first video keyframe is muxed */
  int64_t rec_start_time_us;  /* common A/V origin (AV_TIME_BASE), NOPTS until set */
};

/* ============================================================================
 * INTERNAL UTILITY FUNCTIONS
 * ============================================================================
 */

/* Option routing (internal) */
int player_set_opt(Player *player, const char *key, const char *value);

/* State management */
void player_set_state(Player *player, PlayerState state);

/* Error reporting */
void player_report_error(Player *player, int error_code, const char *fmt,
                            ...);

/* Stream functions */
int stream_component_open(Player *is, int stream_index);
void stream_component_close(Player *is, int stream_index);

/* Recording (internal) — tap called from read_thread per demuxed packet.
 * Clones and remuxes the packet to the recording container if active; the
 * original packet is left untouched for the decode path. */
void player_record_write_packet(Player *is, AVPacket *pkt);

/* Thread functions */
int read_thread(void *arg);
/* Client source (ahihi://) — implemented in player_source_client.c */
int client_source_read_thread(void *arg);
void client_source_close(Player *is);
int video_thread(void *arg);
int audio_thread(void *arg);
int subtitle_thread(void *arg);

/* Refresh function */
void video_refresh(Player *is, double *remaining_time);

/* Audio decode (used by audio output thread) */
int audio_decode_frame_internal(Player *is);

/* Clock functions */
double get_clock(Clock *c);
void set_clock_at(Clock *c, double pts, int serial, double time);
void set_clock(Clock *c, double pts, int serial);
void set_clock_speed(Clock *c, double speed);
void init_clock(Clock *c, int *queue_serial);
void sync_clock_to_slave(Clock *c, Clock *slave);

/* Sync functions */
int get_master_sync_type(Player *is);
double get_master_clock(Player *is);
void check_external_clock_speed(Player *is);

/* Comparison functions */
int cmp_audio_fmts(enum AVSampleFormat fmt1, int64_t channel_count1,
                   enum AVSampleFormat fmt2, int64_t channel_count2);

/* Stream check */
int stream_has_enough_packets(AVStream *st, int stream_id, PacketQueue *queue);
int is_realtime(AVFormatContext *s);

/* Hardware Acceleration */

/* Stream functions */
void stream_cycle_channel(Player *is, int codec_type);

/* Filter functions */
int configure_filtergraph(AVFilterGraph *graph, const char *filtergraph,
                          AVFilterContext *source_ctx,
                          AVFilterContext *sink_ctx);
int configure_video_filters(AVFilterGraph *graph, Player *is,
                            const char *vfilters, AVFrame *frame);
int configure_audio_filters(Player *is, const char *afilters,
                            int force_output_format);
double get_rotation(const int32_t *displaymatrix);

#endif /* PLAYER_INTERNAL_H */
