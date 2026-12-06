#ifndef ASCENT_OWNSHIP_TELEMETRY_H
#define ASCENT_OWNSHIP_TELEMETRY_H
#include "ownship_core.h"
#include "ascent_crsf.h"
#include "ascent_mavlink.h"

typedef struct {
    ownship_state *state;
    a_crsf_parser crsf;
    a_mav_parser mav;
    uint64_t now_ms;
} ownship_telemetry;

void ownship_telemetry_init(ownship_telemetry *, ownship_state *);
/* Call before accepting data after ring restart/lap or Picker transition. */
void ownship_telemetry_reset(ownship_telemetry *);
void ownship_telemetry_feed(ownship_telemetry *, const unsigned char *, size_t, uint64_t now_ms);
#endif
