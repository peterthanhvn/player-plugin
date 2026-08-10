#ifndef PLAYER_URL_H
#define PLAYER_URL_H

#include <stdint.h>
#include <stddef.h>

/* Parse "ahihi://<ip>:<port>?id=<id>&index=<n>".
 * Writes ip (NUL-terminated, <= ip_sz), port, id (<= id_sz), index.
 * Missing id -> empty string; missing index -> 0; missing port -> error.
 * Returns 0 on success, -1 on malformed input. */
int player_parse_url(const char *url, char *ip, size_t ip_sz, uint16_t *port,
                  char *id, size_t id_sz, int *index);

/* Decide whether to use the ahihi:// TCP client for (source_type, url).
 * source_type: 0=AUTO, 1=AVFORMAT, 2=CLIENT (matches PlayerSourceType).
 *   AUTO     -> 1 iff url starts with "ahihi://"
 *   AVFORMAT -> always 0
 *   CLIENT   -> always 1
 * Returns 1 to use the client source, 0 to use avformat. */
int player_select_is_client(int source_type, const char *url);

#endif /* PLAYER_URL_H */
