#ifndef ASCENT_OWNSHIP_FANOUT_H
#define ASCENT_OWNSHIP_FANOUT_H
#include <stddef.h>
#include <stdint.h>

/* Input comes from OS interface inventory, not a remote caller. */
typedef struct { unsigned index; uint32_t address; int up, multicast, loopback; } ownship_interface;
typedef int (*ownship_emit)(void *, unsigned, uint32_t, const void *, size_t);
typedef struct { unsigned eligible, sent, failed; } ownship_fanout_result;
ownship_fanout_result ownship_fanout(const ownship_interface *, size_t,
                                     const void *, size_t, ownship_emit, void *);
#endif
