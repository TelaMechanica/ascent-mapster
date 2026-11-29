/* test_msp.c — MSP v1 / MSP_RAW_GPS parser. Links the PRODUCTION module. */
#include "atest.h"
#include "frames.h"

static au8 F[4096];

int main(void)
{
    SUITE("MSP MSP_RAW_GPS byte-stream parser");
    a_msp_parser p;

    /* ---- valid GPS frame (response direction) ----------------------- */
    a_msp_init(&p);
    /* course 900 deci-deg = 90.0 deg -> 9000 centideg; alt 500 m; speed 1234 cm/s */
    int n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 12, 380340000, 1285390000, 500, 1234, 900);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "valid MSP_RAW_GPS frame accepted");
    CHECK_NEAR(p.gps.lat, 38.0340000, 1e-7, "latitude");
    CHECK_NEAR(p.gps.lon, 128.5390000, 1e-7, "longitude");
    CHECK_EQI(p.gps.course_cd, 9000, "course deci-deg -> centideg");
    CHECK_EQI(p.gps.altitude_m, 500, "altitude metres (no offset)");
    CHECK_EQI(p.gps.speed_cms, 1234, "speed cm/s");
    CHECK_EQI(p.gps.satellites, 12, "satellites");
    CHECK_EQI(p.gps.fix, 3, "fix type");

    /* request direction is also accepted (mirrored stream) */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_REQ, 2, 8, 380340000, 1285390000, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "request-direction frame accepted");

    /* a non-direction third byte must be rejected */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, 0x21 /* '!' */, 2, 8, 380340000, 1285390000, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "invalid direction byte rejected");

    /* ---- signed negative lat/lon ------------------------------------ */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 9, -338600000, -583700000, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "negative lat/lon accepted");
    CHECK_NEAR(p.gps.lat, -33.8600000, 1e-7, "southern latitude");
    CHECK_NEAR(p.gps.lon, -58.3700000, 1e-7, "western longitude");

    /* course wraps at 36000 centideg: 3599 deci-deg = 35990 */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 9, 380340000, 1285390000, 0, 0, 3599);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps.course_cd, 35990, "max course deci-deg -> centideg, no wrap");

    /* ---- 0/0 invalid position --------------------------------------- */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 0, 0, 0, 0, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "0/0 rejected (GPS-less airframe)");
    CHECK_EQI(p.pos_rejected, 1, "0/0 counted as a rejection, not dropped silently");
    CHECK_EQI(p.gps_frames, 1, "the frame itself was still decoded");

    /* lat=0 with a real lon is legitimate and must be kept */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 9, 0, 1285390000, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "lat=0 with non-zero lon accepted");

    /* ---- partial frame across EVERY possible split ------------------ */
    {
        int ok = 1;
        n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 11, 380340000, 1285390000, 0, 0, 1800);
        for (int cut = 1; cut < n; cut++) {
            a_msp_init(&p);
            a_msp_feed(&p, F, (ausize)cut);
            a_msp_feed(&p, F + cut, (ausize)(n - cut));
            if (p.gps_updates != 1) { ok = 0; printf("    split at %d failed\n", cut); }
        }
        CHECK(ok, "frame reassembled across all %d split points", n - 1);
    }
    /* three-way split */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 11, 380340000, 1285390000, 0, 0, 100);
    a_msp_feed(&p, F, 3); a_msp_feed(&p, F+3, 5); a_msp_feed(&p, F+8, (ausize)(n-8));
    CHECK_EQI(p.gps_updates, 1, "frame reassembled across three reads");

    /* ---- multiple frames in one read -------------------------------- */
    a_msp_init(&p);
    {
        int t = 0;
        t += mk_msp_raw_gps(F+t, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
        t += mk_msp_other(F+t, A_MSP_DIR_RSP, 101 /* MSP_STATUS */, 11);
        t += mk_msp_raw_gps(F+t, A_MSP_DIR_RSP, 3, 8, 380350000, 1285400000, 0, 0, 0);
        t += mk_msp_raw_gps(F+t, A_MSP_DIR_RSP, 3, 8, 380360000, 1285410000, 0, 0, 0);
        a_msp_feed(&p, F, (ausize)t);
        CHECK_EQI(p.gps_updates, 3, "three GPS frames in one read");
        CHECK_EQI(p.frames_crc_ok, 4, "all four frames validated");
        CHECK_NEAR(p.gps.lat, 38.0360000, 1e-7, "last frame wins");
    }

    /* ---- junk before a valid frame ---------------------------------- */
    a_msp_init(&p);
    {
        au8 buf[512]; int t = 0;
        for (int i = 0; i < 37; i++) buf[t++] = (au8)(i * 7 + 3);
        t += mk_msp_raw_gps(buf+t, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
        a_msp_feed(&p, buf, (ausize)t);
        CHECK_EQI(p.gps_updates, 1, "valid frame found after 37 junk bytes");
        CHECK(p.resync_bytes > 0, "junk bytes counted as resync (%llu)",
              (unsigned long long)p.resync_bytes);
    }

    /* a lone "$M" prefix that resembles a start must not swallow a later frame */
    a_msp_init(&p);
    {
        au8 buf[64]; int t = 0;
        buf[t++] = A_MSP_DOLLAR; buf[t++] = A_MSP_M;   /* dangling prefix */
        t += mk_msp_raw_gps(buf+t, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
        a_msp_feed(&p, buf, (ausize)t);
        CHECK_EQI(p.gps_updates, 1, "valid frame found after a dangling $M prefix");
    }

    /* ---- bad checksum ----------------------------------------------- */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
    F[n-1] ^= 0xFF;
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "bad checksum rejected");
    CHECK(p.frames_crc_fail >= 1, "checksum failure counted (%llu)",
          (unsigned long long)p.frames_crc_fail);

    /* one flipped payload bit must also fail */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
    F[7] ^= 0x01;
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "single flipped payload bit rejected");

    /* ---- implausible size ------------------------------------------- */
    a_msp_init(&p);
    { au8 b[8] = {A_MSP_DOLLAR, A_MSP_M, A_MSP_DIR_RSP, 0xFF, 106, 0, 0, 0};
      a_msp_feed(&p, b, sizeof(b));
      CHECK(p.len_rejected > 0, "size=255 (> max payload) rejected (%llu)",
            (unsigned long long)p.len_rejected); }

    /* ---- truncated frame, then completed ---------------------------- */
    a_msp_init(&p);
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)(n - 1));
    CHECK_EQI(p.gps_updates, 0, "truncated frame not acted on");
    CHECK_EQI(p.frames_crc_fail, 0, "truncated frame is not a line error");
    a_msp_feed(&p, F + n - 1, 1);
    CHECK_EQI(p.gps_updates, 1, "frame completes when the last byte arrives");

    /* a frame that never completes must not wedge the parser */
    a_msp_init(&p);
    a_msp_feed(&p, F, 10);
    for (int i = 0; i < 100; i++) { au8 z = 0; a_msp_feed(&p, &z, 1); }
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "parser recovers after an abandoned partial frame");

    /* ---- stream restart --------------------------------------------- */
    a_msp_init(&p);
    a_msp_feed(&p, F, 9);                         /* half a frame in flight */
    a_msp_resync(&p);                             /* writer restarted */
    n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
    a_msp_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "resync discards the partial frame cleanly");

    /* ---- long-running fragmented stream ----------------------------- */
    a_msp_init(&p);
    {
        au64 want = 0;
        for (int i = 0; i < 20000; i++) {
            as32 la = 380340000 + (i % 1000);
            n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 9, la, 1285390000, 0, 0,
                               (au16)(i % 3600));
            for (int o = 0; o < n; o += 7) {
                int c = (n - o) < 7 ? (n - o) : 7;
                a_msp_feed(&p, F + o, (ausize)c);
            }
            want++;
            if ((i % 97) == 0) { au8 j[5] = {1,2,3,4,5}; a_msp_feed(&p, j, 5); }
        }
        CHECK_EQI(p.gps_updates, want, "20000 frames over a fragmented stream");
        CHECK_EQI(p.overflow_drops, 0, "no buffer overflow over a long run");
        CHECK(p.n < A_MSP_BUF, "assembly buffer bounded at end (%u < %u)",
              p.n, A_MSP_BUF);
    }

    /* ---- oversized single feed -------------------------------------- */
    a_msp_init(&p);
    {
        static au8 big[70000];
        for (unsigned i = 0; i < sizeof(big); i++) big[i] = (au8)(i * 31);
        a_msp_feed(&p, big, sizeof(big));
        CHECK(p.n < A_MSP_BUF, "70 KB single feed leaves a bounded buffer");
        n = mk_msp_raw_gps(F, A_MSP_DIR_RSP, 3, 8, 380340000, 1285390000, 0, 0, 0);
        a_msp_feed(&p, F, (ausize)n);
        CHECK_EQI(p.gps_updates, 1, "parser still works after a 70 KB junk feed");
    }

    /* ---- interleaved with CRSF on one stream (shared ttyS2 ring) ----- */
    /* Both are self-synchronising; an MSP parser must ignore CRSF frames. */
    a_msp_init(&p);
    {
        au8 buf[256]; int t = 0;
        t += mk_crsf_gps(buf+t, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
        t += mk_msp_raw_gps(buf+t, A_MSP_DIR_RSP, 3, 8, 380350000, 1285400000, 0, 0, 0);
        t += mk_crsf_gps(buf+t, 0xC8, 380360000, 1285410000, 0, 0, 1000, 8);
        a_msp_feed(&p, buf, (ausize)t);
        CHECK_EQI(p.gps_updates, 1, "MSP parser picks its one frame out of a CRSF-interleaved stream");
        CHECK_NEAR(p.gps.lat, 38.0350000, 1e-7, "the MSP frame, not a CRSF one");
    }

    return atest_report();
}
