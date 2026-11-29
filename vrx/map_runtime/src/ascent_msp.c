#include "ascent_msp.h"
#include "ascent_geo.h"

au8 a_msp_crc(const au8 *p, ausize n)
{
    au8 c = 0;
    for (ausize i = 0; i < n; i++) c ^= p[i];
    return c;
}

void a_msp_init(a_msp_parser *p) { a_memset(p, 0, sizeof(*p)); }

void a_msp_resync(a_msp_parser *p) { p->n = 0; }

static void gps_from_payload(a_msp_parser *p, const au8 *pl)
{
    /* MSP_RAW_GPS, little-endian (see header for the full layout). */
    double lat = (double)a_sle32(pl + 2) / 1e7;
    double lon = (double)a_sle32(pl + 6) / 1e7;

    p->gps_frames++;
    if (!a_sane_ll(lat, lon)) { p->pos_rejected++; return; }

    p->gps.fix        = pl[0];
    p->gps.satellites = pl[1];
    p->gps.lat        = lat;
    p->gps.lon        = lon;
    p->gps.altitude_m = (as32)a_le16(pl + 10);               /* metres, no offset */
    p->gps.speed_cms  = a_le16(pl + 12);
    /* MSP ground course is deci-degrees (0.1 deg); the engine wants centidegrees. */
    p->gps.course_cd  = (au16)(((au32)a_le16(pl + 14) * 10u) % 36000u);
    p->gps_updates++;
}

/* Scan for complete, checksum-valid MSP frames. Mirrors the CRSF scanner's
 * discipline: an incomplete candidate does not stop the scan, a complete frame
 * found later is stronger evidence, and on acceptance everything before it is
 * discarded. Retention on return is bounded to a frame prefix.
 *
 * A frame is $ M dir size cmd payload[size] crc -> total length 6 + size, with
 * crc = XOR(size, cmd, payload...) at offset 5 + size. */
static void parse_buffered(a_msp_parser *p)
{
    au32 i = 0, consumed = 0, keep = 0;
    int  have_keep = 0;

    while (i + 5 <= p->n) {                       /* need $ M dir size cmd */
        if (p->buf[i] != A_MSP_DOLLAR) { p->resync_bytes++; i++; continue; }
        if (p->buf[i + 1] != A_MSP_M) { p->resync_bytes++; i++; continue; }
        au8 dir = p->buf[i + 2];
        if (dir != A_MSP_DIR_REQ && dir != A_MSP_DIR_RSP) {
            p->resync_bytes++; i++; continue;
        }
        au32 size = p->buf[i + 3];
        au8  cmd  = p->buf[i + 4];
        if (size > A_MSP_MAX_PAYLOAD) {           /* implausible: cannot be a frame */
            p->len_rejected++; p->resync_bytes++; i++; continue;
        }
        if (i + 6 + size > p->n) {                /* incomplete: remember, keep going */
            if (!have_keep) { keep = i; have_keep = 1; }
            i++; continue;
        }
        /* crc covers size, cmd and the payload: (size + 2) bytes from offset i+3. */
        if (a_msp_crc(p->buf + i + 3, size + 2) != p->buf[i + 5 + size]) {
            if (i == consumed) p->frames_crc_fail++;   /* aligned: real error */
            else               p->probe_mismatch++;    /* hunting in junk     */
            p->resync_bytes++; i++; continue;
        }

        p->frames_crc_ok++;
        if (cmd == A_MSP_RAW_GPS && size >= A_MSP_RAW_GPS_MIN)
            gps_from_payload(p, p->buf + i + 5);

        i += 6 + size;
        consumed = i;
        have_keep = 0;                            /* everything before here is junk */
    }

    au32 start;
    if (have_keep && keep >= consumed) {
        start = keep;
    } else {
        /* No pending candidate. Fewer than 5 bytes cannot be judged, so keep at
         * most the last 4 as a possible frame prefix ("$ M dir size"). */
        start = (p->n >= 4) ? p->n - 4 : 0;
        if (start < consumed) start = consumed;
    }
    if (start > p->n) start = p->n;
    if (start) {
        au32 left = p->n - start;
        for (au32 k = 0; k < left; k++) p->buf[k] = p->buf[start + k];
        p->n = left;
    }
}

void a_msp_feed(a_msp_parser *p, const au8 *data, ausize n)
{
    if (!p || !data) return;
    p->bytes_in += n;

    while (n) {
        if (p->n >= A_MSP_BUF) {
            /* Unreachable while A_MSP_BUF > max frame, because parse_buffered
             * leaves at most a short prefix. Kept as a hard forward-progress
             * guarantee rather than an assertion that could wedge the engine. */
            for (au32 k = 1; k < p->n; k++) p->buf[k - 1] = p->buf[k];
            p->n--; p->overflow_drops++; p->resync_bytes++;
        }
        ausize space = A_MSP_BUF - p->n;
        ausize take  = n < space ? n : space;
        a_memcpy(p->buf + p->n, data, take);
        p->n += (au32)take;
        data += take;
        n    -= take;
        parse_buffered(p);
    }
}
