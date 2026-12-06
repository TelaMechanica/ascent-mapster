/* Receiver-local Ownship state machine. No UART, socket, files, or process owner. */
#ifndef ASCENT_OWNSHIP_CORE_H
#define ASCENT_OWNSHIP_CORE_H
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    uint64_t stale_ms, last_fix_ms, started_ms;
    int has_fix, selection_ready, selection_set;
    double lat, lon;
    char callsign[49], uid[97], selection[65];
} ownship_state;

int ownship_init(ownship_state *, const char *receiver_serial, const char *callsign,
                 uint64_t stale_ms, uint64_t now_ms);
/* Caller supplies a verified selection token; no raw aircraft identifier is logged. */
int ownship_selection(ownship_state *, int ready, const char *token);
int ownship_selection_at(ownship_state *, int ready, const char *token, uint64_t now);
int ownship_clock_plausible(time_t utc);
int ownship_position(ownship_state *, double lat, double lon, uint64_t now_ms);
/* Returns bytes written, 0 when stale/not ready, -1 for invalid input or capacity. */
int ownship_cot(const ownship_state *, uint64_t now_ms, time_t utc, char *out, size_t cap);
#endif
