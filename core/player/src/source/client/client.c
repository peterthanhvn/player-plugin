#include "client.h"
#include "player.h"
#ifdef _WIN32
#include <process.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <unistd.h>
#endif
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAGIC 0xA1B2C3D4
#define VERSION 2

/* Max time to wait for a CONTROL response before giving up, so a slow or
   unresponsive server cannot hang the caller forever. */
#define REQUEST_TIMEOUT_MS 5000

static int json_get_int(const char *json, const char *key);
static int json_get_bool(const char *json, const char *key);

#ifdef _WIN32
#define THREAD_RETURN unsigned __stdcall
#else
#define THREAD_RETURN void *
#endif

static int socket_startup(void) {
#ifdef _WIN32
  WSADATA wsaData;
  return WSAStartup(MAKEWORD(2, 2), &wsaData) == 0 ? 0 : -1;
#else
  return 0;
#endif
}

static void socket_cleanup(void) {
#ifdef _WIN32
  WSACleanup();
#endif
}

static void socket_close(SOCKET sock) {
#ifdef _WIN32
  closesocket(sock);
#else
  close(sock);
#endif
}

/* shutdown() acts on the socket itself, so it reliably unblocks a recv()
   pending in another thread. close() only drops the descriptor and does not. */
static void socket_shutdown(SOCKET sock) {
#ifdef _WIN32
  shutdown(sock, SD_BOTH);
#else
  shutdown(sock, SHUT_RDWR);
#endif
}

static void mutex_init_platform(
#ifdef _WIN32
    CRITICAL_SECTION *mtx
#else
    pthread_mutex_t *mtx
#endif
) {
#ifdef _WIN32
  InitializeCriticalSection(mtx);
#else
  pthread_mutex_init(mtx, NULL);
#endif
}

static void mutex_lock_platform(
#ifdef _WIN32
    CRITICAL_SECTION *mtx
#else
    pthread_mutex_t *mtx
#endif
) {
#ifdef _WIN32
  EnterCriticalSection(mtx);
#else
  pthread_mutex_lock(mtx);
#endif
}

static void mutex_unlock_platform(
#ifdef _WIN32
    CRITICAL_SECTION *mtx
#else
    pthread_mutex_t *mtx
#endif
) {
#ifdef _WIN32
  LeaveCriticalSection(mtx);
#else
  pthread_mutex_unlock(mtx);
#endif
}

static void mutex_destroy_platform(
#ifdef _WIN32
    CRITICAL_SECTION *mtx
#else
    pthread_mutex_t *mtx
#endif
) {
#ifdef _WIN32
  DeleteCriticalSection(mtx);
#else
  pthread_mutex_destroy(mtx);
#endif
}

static int pending_request_init(PendingRequest *req) {
#ifdef _WIN32
  req->event = CreateEvent(NULL, FALSE, FALSE, NULL);
  return req->event ? 0 : -1;
#else
  req->completed = 0;
  if (pthread_mutex_init(&req->event_mtx, NULL) != 0)
    return -1;
  if (pthread_cond_init(&req->event_cond, NULL) != 0) {
    pthread_mutex_destroy(&req->event_mtx);
    return -1;
  }
  return 0;
#endif
}

static void pending_request_signal(PendingRequest *req) {
#ifdef _WIN32
  SetEvent(req->event);
#else
  pthread_mutex_lock(&req->event_mtx);
  req->completed = 1;
  pthread_cond_signal(&req->event_cond);
  pthread_mutex_unlock(&req->event_mtx);
#endif
}

/* Wait for the response, up to timeout_ms. Returns 0 if signaled, -1 on
   timeout. */
static int pending_request_wait(PendingRequest *req, int timeout_ms) {
#ifdef _WIN32
  return WaitForSingleObject(req->event, (DWORD)timeout_ms) == WAIT_OBJECT_0
             ? 0
             : -1;
#else
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += timeout_ms / 1000;
  ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
  if (ts.tv_nsec >= 1000000000L) {
    ts.tv_sec += 1;
    ts.tv_nsec -= 1000000000L;
  }

  int rc = 0;
  pthread_mutex_lock(&req->event_mtx);
  while (!req->completed) {
    if (pthread_cond_timedwait(&req->event_cond, &req->event_mtx, &ts) ==
        ETIMEDOUT) {
      rc = req->completed ? 0 : -1;
      break;
    }
  }
  pthread_mutex_unlock(&req->event_mtx);
  return rc;
#endif
}

static void pending_request_destroy(PendingRequest *req) {
#ifdef _WIN32
  CloseHandle(req->event);
#else
  pthread_cond_destroy(&req->event_cond);
  pthread_mutex_destroy(&req->event_mtx);
#endif
}

#ifdef _WIN32
typedef unsigned (__stdcall *ClientThreadFn)(void *);
#else
typedef void *(*ClientThreadFn)(void *);
#endif

static int thread_start(Client *c, ClientThreadFn fn) {
#ifdef _WIN32
  c->read_thread = (HANDLE)_beginthreadex(NULL, 0, fn, c, 0, NULL);
  c->read_thread_started = c->read_thread != NULL;
#else
  c->read_thread_started = pthread_create(&c->read_thread, NULL, fn, c) == 0;
#endif
  return c->read_thread_started ? 0 : -1;
}

static void thread_join(Client *c) {
  if (!c->read_thread_started)
    return;
#ifdef _WIN32
  WaitForSingleObject(c->read_thread, INFINITE);
  CloseHandle(c->read_thread);
  c->read_thread = NULL;
#else
  pthread_join(c->read_thread, NULL);
#endif
  c->read_thread_started = 0;
}

static inline uint64_t GetTickCount64CrossPlatform(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);

    return (uint64_t)ts.tv_sec * 1000ULL +
           (uint64_t)ts.tv_nsec / 1000000ULL;
#endif
}

// Helper to read exactly N bytes
int read_exact(SOCKET s, void *buf, int len) {
  char *p = (char *)buf;
  while (len > 0) {
    int n = recv(s, p, len, 0);
    if (n <= 0)
      return -1;
    p += n;
    len -= n;
  }
  return 0;
}

// Helper to write exactly N bytes
int write_exact(SOCKET s, const void *buf, int len) {
  const char *p = (const char *)buf;
  while (len > 0) {
    int n = send(s, p, len, 0);
    if (n <= 0)
      return -1;
    p += n;
    len -= n;
  }
  return 0;
}

void handle_packet(Client *c, PacketHeader *hdr, uint8_t *payload) {
  if (hdr->type == PACKET_DATA) {
    if (hdr->length < sizeof(DataHeader)) {
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "client",
                       "[DATA] invalid payload size=%u url=%s", hdr->length,
                       c->url ? c->url : "(none)");
      return;
    }
    /* ---- packet-per-second stats ---- */
    uint64_t now = GetTickCount64CrossPlatform();
    if (c->pkt_last_tick == 0)
      c->pkt_last_tick = now;

    DataHeader dataHdr;
    memcpy(&dataHdr, payload, sizeof(dataHdr));

    uint8_t *media = payload + sizeof(dataHdr);
    size_t mediaSize = hdr->length - sizeof(dataHdr);
    /* Stats tracked for stream 0 (video) only; all streams forwarded. */
    if (dataHdr.stream_index == 0) {
      c->pkt_count++;
      c->pkt_bytes += mediaSize;
      if (now - c->pkt_last_tick >= 1000) {
        c->pkt_count = 0;
        c->pkt_bytes = 0;
        c->pkt_last_tick = now;
      }
    }

    if (c->data_cb) {
      c->data_cb(c->user_data, dataHdr.stream_index, dataHdr.pts,
                 dataHdr.dts, dataHdr.duration, dataHdr.flags, dataHdr.recv_ts, media,
                 mediaSize);
    }

  } else if (hdr->type == PACKET_CONTROL) {
    char *json = (char *)malloc(hdr->length + 1);
    memcpy(json, payload, hdr->length);
    json[hdr->length] = '\0';

    mutex_lock_platform(&c->pending_mtx);
    PendingRequest **curr = &c->pending_list;
    int found_req = 0;
    while (*curr) {
      if ((*curr)->request_id == hdr->request_id) {
        PendingRequest *found = *curr;
        found->response_json = json;
        pending_request_signal(found);
        found_req = 1;
        break;
      }
      curr = &((*curr)->next);
    }
    mutex_unlock_platform(&c->pending_mtx);

    if (!found_req) {
      free(json);
    }
  } else if (hdr->type == PACKET_STATE) {
    char *json = (char *)malloc(hdr->length + 1);
    memcpy(json, payload, hdr->length);
    json[hdr->length] = '\0';
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "client",
                          "url=%s [STATE] %s", c->url ? c->url : "(none)", json);

    /* readerConnected=false means camera is down — nothing to do. */
    int reader_connected = json_get_bool(json, "readerConnected");
    if (reader_connected == 0) {
      free(json);
      return;
    }

    /* readerConnected=true: check if video codec changed.
       json_get_int scans the full JSON string and finds "codecId"
       even when nested inside the streams array. */
    int state_codec = json_get_int(json, "codecId");
    if (state_codec > 0 && state_codec != c->codec_id) {
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_INFO, "client",
                       "[STATE] codec changed: %d -> %d url=%s",
                       c->codec_id, state_codec,
                       c->url ? c->url : "(none)");
      c->codec_id = state_codec;
      if (c->codec_change_cb)
        c->codec_change_cb(c->user_data, state_codec);
    }
    free(json);
  }
}

static THREAD_RETURN read_loop(void *arg) {
  Client *c = (Client *)arg;
  while (c->running) {
    PacketHeader hdr;
    if (read_exact(c->sock, &hdr, sizeof(hdr)) != 0) {
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "client",
                            "Disconnected url=%s",
                            c->url ? c->url : "(none)");
      break;
    }

    if (hdr.magic != MAGIC) {
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "client",
                            "Bad magic url=%s",
                            c->url ? c->url : "(none)");
      break;
    }

    uint8_t *payload = (uint8_t *)malloc(hdr.length);
    if (read_exact(c->sock, payload, hdr.length) != 0) {
      free(payload);
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "client",
                       "Disconnected during payload url=%s",
                       c->url ? c->url : "(none)");
      break;
    }

    handle_packet(c, &hdr, payload);
    free(payload);
  }
  c->running = 0;
#ifdef _WIN32
  return 0;
#else
  return NULL;
#endif
}

char *client_send_request(Client *c, const char *json_body) {
  uint32_t req_id;
  mutex_lock_platform(&c->pending_mtx);
  req_id = c->next_request_id++;
  PendingRequest *req = (PendingRequest *)malloc(sizeof(PendingRequest));
  if (!req) {
    mutex_unlock_platform(&c->pending_mtx);
    return NULL;
  }
  req->request_id = req_id;
  req->response_json = NULL;
  if (pending_request_init(req) != 0) {
    free(req);
    mutex_unlock_platform(&c->pending_mtx);
    return NULL;
  }
  req->next = c->pending_list;
  c->pending_list = req;
  mutex_unlock_platform(&c->pending_mtx);

  PacketHeader hdr;
  hdr.magic = MAGIC;
  hdr.version = VERSION;
  hdr.type = PACKET_CONTROL;
  hdr.request_id = req_id;
  hdr.length = (uint32_t)strlen(json_body);

  mutex_lock_platform(&c->write_mtx);
  write_exact(c->sock, &hdr, sizeof(hdr));
  write_exact(c->sock, json_body, hdr.length);
  mutex_unlock_platform(&c->write_mtx);

  if (pending_request_wait(req, REQUEST_TIMEOUT_MS) != 0)
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "client",
                     "request %u timed out url=%s", req_id,
                     c->url ? c->url : "(none)");

  /* Remove from the pending list first: once it is unlinked, the read thread
     can no longer reference req, so reading its fields and freeing it is
     safe even if the response arrived late. */
  mutex_lock_platform(&c->pending_mtx);
  PendingRequest **curr = &c->pending_list;
  while (*curr) {
    if (*curr == req) {
      *curr = req->next;
      break;
    }
    curr = &((*curr)->next);
  }
  mutex_unlock_platform(&c->pending_mtx);

  char *res = req->response_json; /* NULL on timeout */
  pending_request_destroy(req);
  free(req);

  return res;
}

static int json_get_int(const char *json, const char *key) {
  char pattern[128];
  snprintf(pattern, sizeof(pattern), "\"%s\":", key);
  const char *p = strstr(json, pattern);
  if (!p)
    return -1;
  p += strlen(pattern);
  return atoi(p);
}

static int json_get_bool(const char *json, const char *key) {
  char pattern[128];
  snprintf(pattern, sizeof(pattern), "\"%s\":", key);
  const char *p = strstr(json, pattern);
  if (!p) return -1;
  p += strlen(pattern);
  while (*p == ' ') p++;
  if (strncmp(p, "true",  4) == 0) return 1;
  if (strncmp(p, "false", 5) == 0) return 0;
  return -1;
}


int client_connect(Client *c, const char *ip, uint16_t port, const char *id,
                   int index) {
  c->sock = INVALID_SOCKET;

  if (socket_startup() != 0)
    return -1;

  c->sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (c->sock == INVALID_SOCKET) {
    socket_cleanup();
    return -1;
  }

  struct sockaddr_in addr;
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, ip, &addr.sin_addr);

  if (connect(c->sock, (struct sockaddr *)&addr, sizeof(addr)) ==
      SOCKET_ERROR) {
    socket_close(c->sock);
    socket_cleanup();
    return -1;
  }

  c->running = 1;
  c->read_thread_started = 0;
  c->next_request_id = 1;
  c->pending_list = NULL;
  mutex_init_platform(&c->write_mtx);
  mutex_init_platform(&c->pending_mtx);

  if (thread_start(c, read_loop) != 0) {
    c->running = 0;
    socket_close(c->sock);
    mutex_destroy_platform(&c->write_mtx);
    mutex_destroy_platform(&c->pending_mtx);
    socket_cleanup();
    return -1;
  }

  char req[256];
  snprintf(req, sizeof(req), "{\"cmd\":\"connect\",\"id\":\"%s\",\"index\":%d}",
           id, index);
  char *res = client_send_request(c, req);
  if (!res) {
    PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "client",
                     "connect handshake failed (no response) url=%s",
                     c->url ? c->url : "(none)");
    client_disconnect(c);
    return -1;
  }
  // printf("CONNECT RESPONSE: %s\n", res);
  free(res);

  snprintf(req, sizeof(req), "{\"cmd\":\"describe\"}");
  res = client_send_request(c, req);
  if (res) {
    // printf("DESCRIBE RESPONSE: %s\n", res);
    c->describe = describe_info_parse(res);
    if (c->describe) {
      for (int i = 0; i < c->describe->count; ++i) {
        DescribeStreamInfo *s = &c->describe->streams[i];
        if (s->media_type == DESC_MEDIA_VIDEO) {
          c->codec_id = s->codec_id;
          // printf("[client] video stream %d: codec_id=%d %dx%d "
          //        "extradata=%dB tb=%d/%d\n",
          //        s->index, s->codec_id, s->width, s->height,
          //        s->extradata_size,
          //        s->tb_num, s->tb_den);
        } else if (s->media_type == DESC_MEDIA_AUDIO) {
          // printf("[client] audio stream %d: codec_id=%d sr=%d ch=%d "
          //        "extradata=%dB\n",
          //        s->index, s->codec_id, s->sample_rate, s->channels,
          //        s->extradata_size);
        }
      }
    } else {
      PLAYER_DIAGNOSTIC_LOG(PLAYER_LOG_LEVEL_WARNING, "client",
                       "failed to parse describe response url=%s",
                       c->url ? c->url : "(none)");
      c->codec_id = json_get_int(res, "codecId");
    }
    free(res);
  }

  return 0;
}

void client_disconnect(Client *c) {
  if (!c->running && !c->read_thread_started)
    return;
  c->running = 0;
  /* Shut the socket down (not just close) so the read thread's recv()
     returns; then join it, then close the descriptor. */
  if (c->sock != INVALID_SOCKET)
    socket_shutdown(c->sock);
  thread_join(c);
  if (c->sock != INVALID_SOCKET) {
    socket_close(c->sock);
    c->sock = INVALID_SOCKET;
  }
  mutex_destroy_platform(&c->write_mtx);
  mutex_destroy_platform(&c->pending_mtx);
  socket_cleanup();

  // Clear pending list
  PendingRequest *req = c->pending_list;
  while (req) {
    PendingRequest *next = req->next;
    if (req->response_json)
      free(req->response_json);
    pending_request_destroy(req);
    free(req);
    req = next;
  }
  c->pending_list = NULL;

  if (c->describe) {
    describe_info_free(c->describe);
    c->describe = NULL;
  }
}

char *client_play(Client *c) {
  return client_send_request(c, "{\"cmd\":\"play\"}");
}

char *client_stop(Client *c) {
  return client_send_request(c, "{\"cmd\":\"stop\"}");
}

char *client_describe(Client *c) {
  return client_send_request(c, "{\"cmd\":\"describe\"}");
}

char *client_hello(Client *c) {
  return client_send_request(c, "{\"cmd\":\"hello\"}");
}
