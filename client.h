#ifndef CLIENT_H
#define CLIENT_H

#include <stdint.h>
#include <winsock2.h>

#include <windows.h>

typedef enum { PACKET_CONTROL = 1, PACKET_DATA = 2 } PacketType;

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
} DataHeader;
#pragma pack(pop)

typedef struct PendingRequest {
  uint32_t request_id;
  HANDLE event;
  char *response_json;
  struct PendingRequest *next;
} PendingRequest;

typedef void (*ClientDataCallback)(void *user_data, int32_t stream_index,
                                   int64_t pts, uint8_t *data, size_t size);

typedef struct {
  SOCKET sock;
  HANDLE read_thread;
  int running;
  uint32_t next_request_id;
  CRITICAL_SECTION write_mtx;
  CRITICAL_SECTION pending_mtx;
  PendingRequest *pending_list;
  int codec_id;
  char *id;
  void *user_data;
  ClientDataCallback data_cb;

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
