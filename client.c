#include "client.h"
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ws2tcpip.h>

#pragma comment(lib, "ws2_32.lib")

#define MAGIC 0xA1B2C3D4
#define VERSION 1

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

void hex_dump(const uint8_t *data, size_t size, char *out, size_t out_size) {
  size_t pos = 0;
  for (size_t i = 0; i < size && pos + 3 < out_size; ++i) {
    pos += snprintf(out + pos, out_size - pos, "%02x ", data[i]);
    if ((i + 1) % 32 == 0) {
      pos += snprintf(out + pos, out_size - pos, "\n");
    }
  }
}

void handle_packet(Client *c, PacketHeader *hdr, uint8_t *payload) {
  if (hdr->type == PACKET_DATA) {
    if (hdr->length < sizeof(DataHeader)) {
      printf("[DATA] invalid payload size=%u\n", hdr->length);
      return;
    }

    DataHeader dataHdr;
    memcpy(&dataHdr, payload, sizeof(dataHdr));

    uint8_t *media = payload + sizeof(dataHdr);
    size_t mediaSize = hdr->length - sizeof(dataHdr);

    // char hex[1024];
    // hex_dump(media, mediaSize > 32 ? 32 : mediaSize, hex, sizeof(hex));

    uint8_t *media_start = media;
    size_t temp_size = mediaSize;
    if (temp_size >= 4 && media_start[0] == 0 && media_start[1] == 0 &&
        media_start[2] == 0 && media_start[3] == 1) {
      media_start += 4;
      temp_size -= 4;
    }
    uint8_t nalType = 0;
    if (temp_size > 0) {
      nalType = media_start[0] & 0x1F;
    }

    printf("[DATA] stream_index=%d pts=%lld size=%zu nal_type=%d\n",
           dataHdr.stream_index, (long long)dataHdr.pts, mediaSize,
           (int)nalType);

    if (c->data_cb) {
      c->data_cb(c->user_data, dataHdr.stream_index, dataHdr.pts, media,
                 mediaSize);
    }

  } else if (hdr->type == PACKET_CONTROL) {
    char *json = (char *)malloc(hdr->length + 1);
    memcpy(json, payload, hdr->length);
    json[hdr->length] = '\0';

    EnterCriticalSection(&c->pending_mtx);
    PendingRequest **curr = &c->pending_list;
    int found_req = 0;
    while (*curr) {
      if ((*curr)->request_id == hdr->request_id) {
        PendingRequest *found = *curr;
        found->response_json = json;
        SetEvent(found->event);
        found_req = 1;
        break;
      }
      curr = &((*curr)->next);
    }
    LeaveCriticalSection(&c->pending_mtx);

    if (!found_req) {
      free(json);
    }
  }
}

unsigned __stdcall read_loop(void *arg) {
  Client *c = (Client *)arg;
  while (c->running) {
    PacketHeader hdr;
    if (read_exact(c->sock, &hdr, sizeof(hdr)) != 0) {
      printf("Disconnected\n");
      break;
    }

    if (hdr.magic != MAGIC) {
      printf("Bad magic\n");
      break;
    }

    uint8_t *payload = (uint8_t *)malloc(hdr.length);
    if (read_exact(c->sock, payload, hdr.length) != 0) {
      free(payload);
      printf("Disconnected during payload\n");
      break;
    }

    handle_packet(c, &hdr, payload);
    free(payload);
  }
  c->running = 0;
  return 0;
}

char *client_send_request(Client *c, const char *json_body) {
  uint32_t req_id;
  EnterCriticalSection(&c->pending_mtx);
  req_id = c->next_request_id++;
  PendingRequest *req = (PendingRequest *)malloc(sizeof(PendingRequest));
  req->request_id = req_id;
  req->event = CreateEvent(NULL, FALSE, FALSE, NULL);
  req->response_json = NULL;
  req->next = c->pending_list;
  c->pending_list = req;
  LeaveCriticalSection(&c->pending_mtx);

  PacketHeader hdr;
  hdr.magic = MAGIC;
  hdr.version = VERSION;
  hdr.type = PACKET_CONTROL;
  hdr.request_id = req_id;
  hdr.length = (uint32_t)strlen(json_body);

  EnterCriticalSection(&c->write_mtx);
  write_exact(c->sock, &hdr, sizeof(hdr));
  write_exact(c->sock, json_body, hdr.length);
  LeaveCriticalSection(&c->write_mtx);

  WaitForSingleObject(req->event, INFINITE);

  char *res = req->response_json;

  // Remove from list
  EnterCriticalSection(&c->pending_mtx);
  PendingRequest **curr = &c->pending_list;
  while (*curr) {
    if (*curr == req) {
      *curr = req->next;
      break;
    }
    curr = &((*curr)->next);
  }
  LeaveCriticalSection(&c->pending_mtx);

  CloseHandle(req->event);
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

int client_connect(Client *c, const char *ip, uint16_t port, const char *id,
                   int index) {
  WSADATA wsaData;
  if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
    return -1;

  c->sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (c->sock == INVALID_SOCKET)
    return -1;

  struct sockaddr_in addr;
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, ip, &addr.sin_addr);

  if (connect(c->sock, (struct sockaddr *)&addr, sizeof(addr)) ==
      SOCKET_ERROR) {
    closesocket(c->sock);
    return -1;
  }

  c->running = 1;
  c->next_request_id = 1;
  c->pending_list = NULL;
  InitializeCriticalSection(&c->write_mtx);
  InitializeCriticalSection(&c->pending_mtx);

  c->read_thread = (HANDLE)_beginthreadex(NULL, 0, read_loop, c, 0, NULL);

  char req[256];
  snprintf(req, sizeof(req), "{\"cmd\":\"connect\",\"id\":\"%s\",\"index\":%d}",
           id, index);
  char *res = client_send_request(c, req);
  if (res) {
    printf("CONNECT RESPONSE: %s\n", res);
    free(res);
  }

  snprintf(req, sizeof(req), "{\"cmd\":\"describe\"}");
  res = client_send_request(c, req);
  if (res) {
    c->codec_id = json_get_int(res, "codecId");
    printf("DESCRIBE RESPONSE: %s\n", res);
    printf("[client] detected codec_id: %d\n", c->codec_id);
    free(res);
  }

  return 0;
}

void client_disconnect(Client *c) {
  if (!c->running)
    return;
  c->running = 0;
  closesocket(c->sock);
  if (c->read_thread) {
    WaitForSingleObject(c->read_thread, INFINITE);
    CloseHandle(c->read_thread);
    c->read_thread = NULL;
  }
  DeleteCriticalSection(&c->write_mtx);
  DeleteCriticalSection(&c->pending_mtx);

  // Clear pending list
  PendingRequest *req = c->pending_list;
  while (req) {
    PendingRequest *next = req->next;
    if (req->response_json)
      free(req->response_json);
    CloseHandle(req->event);
    free(req);
    req = next;
  }
  c->pending_list = NULL;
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
