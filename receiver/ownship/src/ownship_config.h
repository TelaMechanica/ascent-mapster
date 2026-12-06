#ifndef ASCENT_OWNSHIP_CONFIG_H
#define ASCENT_OWNSHIP_CONFIG_H
#include <stddef.h>
#include <stdint.h>
typedef struct { char serial[49], callsign[49]; uint64_t stale_ms; int enabled, ring_rx; } ownship_config;
int ownship_parse_config(const char *, size_t, ownship_config *);
#endif
