#ifndef OWNSHIP_LIVE_RING_H
#define OWNSHIP_LIVE_RING_H
#include "ownship_telemetry.h"
#include "ascent_ring.h"

typedef struct { a_ring_reader reader; uint64_t previous_poll_ms; } ownship_live_ring;
void ownship_live_ring_init(ownship_live_ring *, const char *path);
void ownship_live_ring_detach(ownship_live_ring *);
void ownship_live_ring_poll(ownship_live_ring *, ownship_telemetry *, uint64_t now);
#endif
