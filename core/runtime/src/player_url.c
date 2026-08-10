#include "player_url.h"
#include <stdlib.h>
#include <string.h>

static const char *query_value(const char *q, const char *key, char *buf,
                               size_t bufsz) {
  size_t klen = strlen(key);
  const char *p = q;
  while (p && *p) {
    const char *amp = strchr(p, '&');
    const char *seg_end = amp ? amp : p + strlen(p);
    if ((size_t)(seg_end - p) > klen && strncmp(p, key, klen) == 0 &&
        p[klen] == '=') {
      const char *v = p + klen + 1;
      size_t vlen = (size_t)(seg_end - v);
      if (vlen >= bufsz) vlen = bufsz - 1;
      memcpy(buf, v, vlen);
      buf[vlen] = '\0';
      return buf;
    }
    p = amp ? amp + 1 : NULL;
  }
  return NULL;
}

int player_parse_url(const char *url, char *ip, size_t ip_sz, uint16_t *port,
                  char *id, size_t id_sz, int *index) {
  if (!url || !ip || !port || !id || !index) return -1;
  const char *prefix = "ahihi://";
  if (strncmp(url, prefix, strlen(prefix)) != 0) return -1;

  const char *host = url + strlen(prefix);
  const char *colon = strchr(host, ':');
  if (!colon) return -1;

  size_t iplen = (size_t)(colon - host);
  if (iplen == 0 || iplen >= ip_sz) return -1;
  memcpy(ip, host, iplen);
  ip[iplen] = '\0';

  const char *port_start = colon + 1;
  char *port_end = NULL;
  long p = strtol(port_start, &port_end, 10);
  if (port_end == port_start || p <= 0 || p > 65535) return -1;
  *port = (uint16_t)p;

  id[0] = '\0';
  *index = 0;
  const char *q = strchr(port_start, '?');
  if (q && *(q + 1)) {
    q += 1;
    query_value(q, "id", id, id_sz);
    char idxbuf[32];
    if (query_value(q, "index", idxbuf, sizeof(idxbuf)))
      *index = (int)strtol(idxbuf, NULL, 10);
  }
  return 0;
}

int player_select_is_client(int source_type, const char *url) {
  if (source_type == 2) return 1; /* PLAYER_SOURCE_CLIENT */
  if (source_type == 1) return 0; /* PLAYER_SOURCE_AVFORMAT */
  /* PLAYER_SOURCE_AUTO */
  return (url && strncmp(url, "ahihi://", 6) == 0) ? 1 : 0;
}
