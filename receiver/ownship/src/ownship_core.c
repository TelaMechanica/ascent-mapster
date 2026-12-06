#define _POSIX_C_SOURCE 200809L
#include "ownship_core.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Conservative CoT field alphabet prevents XML injection and bounds the UID. */
static int valid(const char *s, size_t max) {
    size_t n;
    if (!s || !(n = strlen(s)) || n > max) return 0;
    for (size_t i=0; i<n; ++i) {
        unsigned char c=(unsigned char)s[i];
        if (!(c<128 && (isalnum(c) || c==' ' || c=='-' || c=='_' || c=='.'))) return 0;
    }
    return 1;
}
static int stamp(time_t value, char out[21]) {
    struct tm tm;
    return gmtime_r(&value,&tm) && strftime(out,21,"%Y-%m-%dT%H:%M:%SZ",&tm)==20;
}
/* Matches the existing Tracker USB clock handoff's 2026 plausibility floor.
 * A plausible date alone is not proof of synchronization. */
int ownship_clock_plausible(time_t utc) { return utc >= (time_t)1767225600; }
int ownship_init(ownship_state *s, const char *serial, const char *callsign,
                 uint64_t stale, uint64_t now) {
    if (!s || !valid(serial,48) || (callsign && *callsign && !valid(callsign,48)) ||
        stale < 1000 || stale > 86400000) return 0;
    memset(s,0,sizeof *s);
    s->stale_ms=stale; s->started_ms=now; s->last_fix_ms=now;
    snprintf(s->uid,sizeof s->uid,"ascent-ownship-%s",serial);
    snprintf(s->callsign,sizeof s->callsign,"%s",callsign && *callsign ? callsign : serial);
    return 1;
}
int ownship_selection(ownship_state *s, int ready, const char *token) {
    if (!s || (ready && !valid(token,64))) return 0;
    if (!ready) { s->has_fix=0; s->selection_ready=0; return 1; }
    if (!s->selection_set || strcmp(s->selection,token)) {
        s->has_fix=0;
        snprintf(s->selection,sizeof s->selection,"%s",token);
        s->selection_set=1;
    }
    s->selection_ready=1;
    return 1;
}
int ownship_selection_at(ownship_state *s, int ready, const char *token, uint64_t now) {
    if (!s || (ready && (!valid(token,64) || now < s->last_fix_ms))) return 0;
    if (ready && (!s->selection_set || strcmp(s->selection,token))) s->last_fix_ms=now;
    return ownship_selection(s,ready,token);
}
int ownship_position(ownship_state *s, double lat, double lon, uint64_t now) {
    if (!s || !s->selection_ready || now<s->last_fix_ms || !isfinite(lat) || !isfinite(lon) ||
        lat < -90 || lat > 90 || lon < -180 || lon > 180 || (lat==0 && lon==0)) return 0;
    s->lat=lat; s->lon=lon; s->has_fix=1; s->last_fix_ms=now;
    return 1;
}
int ownship_cot(const ownship_state *s, uint64_t now, time_t utc, char *out, size_t cap) {
    char t[21], stale[21];
    if (!s || !out || !cap || now<s->last_fix_ms) return -1;
    if (!ownship_clock_plausible(utc)) return 0;
    if (!s->selection_ready || now-s->last_fix_ms>=s->stale_ms) return 0;
    uint64_t left=s->stale_ms-(now-s->last_fix_ms);
    if (!stamp(utc,t) || !stamp(utc+(time_t)((left+999)/1000),stale)) return -1;
    int n=snprintf(out,cap,
        "<event version=\"2.0\" uid=\"%s\" type=\"a-f-A-M-H-Q\" how=\"%s\" time=\"%s\" start=\"%s\" stale=\"%s\">"
        "<point lat=\"%.7f\" lon=\"%.7f\" hae=\"9999999\" ce=\"9999999\" le=\"9999999\"/>"
        "<detail><contact callsign=\"%s\"/><remarks>%s</remarks></detail></event>",
        s->uid,s->has_fix?"m-g":"h-e",t,t,stale,s->has_fix?s->lat:0.0,s->has_fix?s->lon:0.0,
        s->callsign,s->has_fix?"Aircraft telemetry; accuracy not established":"NO FIX - 0,0 placeholder");
    return n<0 || (size_t)n>=cap ? -1:n;
}
