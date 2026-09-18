#ifndef CLIENT_H
#define CLIENT_H

#include <stdint.h>
#include <stddef.h>

#include "describe_info.h"

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <pthread.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>


typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#endif

typedef enum { PACKET_CONTROL = 1, PACKET_DATA = 2, PACKET_STATE = 3 } PacketType;

/* DataHeader.flags */
#define DATA_FLAG_KEYFRAME 0x1u
/* First realtime packet after the startup-cache backlog: the cache->live edge. */
#define DATA_FLAG_LIVE_EDGE 0x2u
#pragma pack(push, 1)
typedef struct {
  uint32_t magic;
  uint16_t version;
  uint16_t type;
  uint32_t request_id;
  uint32_t length;
} PacketHeader;

typedef struct {
  int32_t stream_index;
  int64_t pts;
  int64_t dts;
  int64_t duration;
  uint32_t flags;
  int64_t recv_ts;  /* wall-clock (epoch us) when received into the server ring */
} DataHeader;
#pragma pack(pop)

typedef struct PendingRequest {
  uint32_t request_id;
#ifdef _WIN32
  HANDLE event;
#else
  pthread_mutex_t event_mtx;
  pthread_cond_t event_cond;
  int completed;
#endif
  char *response_json;
  struct PendingRequest *next;
} PendingRequest;

typedef void (*ClientDataCallback)(void *user_data, int32_t stream_index,
                                   int64_t pts, int64_t dts, int64_t duration,
                                   uint32_t flags, int64_t recv_ts, uint8_t *data, size_t size);

/* Invoked from the read thread when a STATE packet reports a codec id that
   differs from the one captured at DESCRIBE time. */
typedef void (*ClientCodecChangeCallback)(void *user_data, int new_codec_id);

typedef struct {
  SOCKET sock;
#ifdef _WIN32
  HANDLE read_thread;
#else
  pthread_t read_thread;
#endif
  int read_thread_started;
  int running;
  uint32_t next_request_id;
#ifdef _WIN32
  CRITICAL_SECTION write_mtx;
  CRITICAL_SECTION pending_mtx;
#else
  pthread_mutex_t write_mtx;
  pthread_mutex_t pending_mtx;
#endif
  PendingRequest *pending_list;
  int codec_id;
  char *id;
  const char *url; /* borrowed from Player::filename while connected */
  void *user_data;
  ClientDataCallback data_cb;
  ClientCodecChangeCallback codec_change_cb;

  /* Parsed describe response. Owned by the client; freed in
     client_disconnect. NULL until describe completes successfully. */
  DescribeInfo *describe;

  /* packet-per-second stats */
  uint32_t pkt_count;
  uint64_t pkt_bytes;
  uint64_t pkt_last_tick;  /* GetTickCount64 of last report */
} Client;

int client_connect(Client *c, const char *ip, uint16_t port, const char *id,
                   int index);
void client_disconnect(Client *c);
char *client_send_request(Client *c, const char *json_body);
char *client_play(Client *c);
char *client_stop(Client *c);
char *client_describe(Client *c);
char *client_hello(Client *c);

#endif // CLIENT_H
