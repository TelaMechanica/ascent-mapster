#include "ownship_telemetry.h"

static void position(void *ctx, double lat, double lon, au16 course, int course_valid,
                     au8 satellites, au8 fix, au32 msgid) {
    ownship_telemetry *t = ctx;
    (void)course; (void)course_valid; (void)satellites; (void)fix; (void)msgid;
    ownship_position(t->state,lat,lon,t->now_ms);
}

void ownship_telemetry_init(ownship_telemetry *t, ownship_state *s) {
    t->state=s; t->now_ms=0; a_crsf_init(&t->crsf); a_mav_init(&t->mav);
}
void ownship_telemetry_reset(ownship_telemetry *t) {
    a_crsf_init(&t->crsf); a_mav_init(&t->mav);
    t->state->has_fix=0;
}
void ownship_telemetry_feed(ownship_telemetry *t, const unsigned char *data, size_t n, uint64_t now) {
    if (!t || !t->state || !data || !t->state->selection_ready) return;
    t->now_ms=now;
    a_mav_sink sink={.position=position,.user=t};
    a_mav_feed(&t->mav,data,n,&sink);
    au64 before=t->crsf.gps_updates;
    a_crsf_feed(&t->crsf,data,n);
    if (t->crsf.gps_updates!=before)
        ownship_position(t->state,t->crsf.gps.lat,t->crsf.gps.lon,now);
}
