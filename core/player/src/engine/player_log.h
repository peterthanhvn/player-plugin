#ifndef PLAYER_LOG_INTERNAL_H
#define PLAYER_LOG_INTERNAL_H

#include <stdarg.h>
#include <stddef.h>

void player_log_vwrite(int level, const char *component, const char *format,
                       va_list args);
int player_log_init(size_t memory_bytes);
void player_log_shutdown(void);

#endif
