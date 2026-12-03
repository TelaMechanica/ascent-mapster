/* test_crsf.c — CRSF byte-stream parser. Links the PRODUCTION module. */
#include "atest.h"
#include "frames.h"

static au8 F[4096];

int main(void)
{
    SUITE("CRSF byte-stream parser");
    a_crsf_parser p;

    /* ---- valid GPS frame -------------------------------------------- */
    a_crsf_init(&p);
    int n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 123, 9000, 1500, 12);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "valid GPS frame accepted");
    CHECK_NEAR(p.gps.lat, 38.0340000, 1e-7, "latitude");
    CHECK_NEAR(p.gps.lon, 128.5390000, 1e-7, "longitude");
    CHECK_EQI(p.gps.course_cd, 9000, "course centidegrees");
    CHECK_EQI(p.gps.groundspeed_dkmh, 123, "groundspeed (km/h*10)");
    CHECK_EQI(p.gps.altitude_m, 500, "altitude m (1500 - 1000 offset)");
    CHECK_EQI(p.gps.satellites, 12, "satellites");

    /* ---- ATTITUDE (0x1E) decode + integer heading derivation -------- */
    a_crsf_init(&p);
    n = mk_crsf_attitude(F, 0xC8, 3142, -1571, 15708); /* pitch +0.3142, roll -0.1571, yaw +pi/2 rad */
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.att_updates, 1, "valid ATTITUDE frame accepted");
    CHECK_EQI(p.att_frames, 1, "attitude frame counted");
    CHECK_EQI(p.att.pitch_rad_e4, 3142, "raw pitch (rad*1e4) stored");
    CHECK_EQI(p.att.roll_rad_e4, -1571, "raw roll (rad*1e4) stored, signed");
    CHECK_EQI(p.att.yaw_rad_e4, 15708, "raw yaw (rad*1e4) stored");
    CHECK_EQI(p.att.yaw_cd, 9000, "yaw pi/2 rad -> 9000 centidegrees (90 deg)");

    /* ---- negative yaw wraps into 0..35999 --------------------------- */
    a_crsf_init(&p);
    n = mk_crsf_attitude(F, 0xC8, 0, 0, -15708); /* yaw -pi/2 -> 270 deg */
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.att.yaw_cd, 27000, "yaw -pi/2 wraps to 27000 centidegrees (270 deg)");

    /* ---- signed negative lat/lon ------------------------------------ */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, -338600000, -583700000, 0, 0, 1000, 9); /* Buenos Aires */
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "negative lat/lon accepted");
    CHECK_NEAR(p.gps.lat, -33.8600000, 1e-7, "southern latitude");
    CHECK_NEAR(p.gps.lon, -58.3700000, 1e-7, "western longitude");
    CHECK_EQI(p.gps.altitude_m, 0, "altitude at exactly the 1000 offset");

    /* altitude below the offset must go negative, not wrap */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 0, 400, 9);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps.altitude_m, -600, "altitude below sea-level offset");

    /* ---- 0/0 invalid position --------------------------------------- */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, 0, 0, 0, 0, 1000, 0);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "0/0 rejected (GPS-less airframe)");
    CHECK_EQI(p.pos_rejected, 1, "0/0 counted as a rejection, not dropped silently");
    CHECK_EQI(p.gps_frames, 1, "the frame itself was still decoded");

    /* lat=0 with a real lon is a legitimate position and must be kept */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, 0, 1285390000, 0, 0, 1000, 9);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "lat=0 with non-zero lon is accepted");

    /* ---- partial frame across EVERY possible split ------------------ */
    {
        int ok = 1;
        n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 18000, 1000, 11);
        for (int cut = 1; cut < n; cut++) {
            a_crsf_init(&p);
            a_crsf_feed(&p, F, (ausize)cut);
            a_crsf_feed(&p, F + cut, (ausize)(n - cut));
            if (p.gps_updates != 1) { ok = 0; printf("    split at %d failed\n", cut); }
        }
        CHECK(ok, "frame reassembled across all %d split points", n - 1);
    }
    /* three-way split */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 100, 1000, 11);
    a_crsf_feed(&p, F, 3); a_crsf_feed(&p, F+3, 5); a_crsf_feed(&p, F+8, (ausize)(n-8));
    CHECK_EQI(p.gps_updates, 1, "frame reassembled across three reads");

    /* ---- multiple frames in one read -------------------------------- */
    a_crsf_init(&p);
    {
        int t = 0;
        t += mk_crsf_gps(F+t, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
        t += mk_crsf_other(F+t, 0xC8, 0x14, 10);
        t += mk_crsf_gps(F+t, 0xC8, 380350000, 1285400000, 0, 0, 1000, 8);
        t += mk_crsf_gps(F+t, 0xEA, 380360000, 1285410000, 0, 0, 1000, 8);
        a_crsf_feed(&p, F, (ausize)t);
        CHECK_EQI(p.gps_updates, 3, "three GPS frames in one read");
        CHECK_EQI(p.frames_crc_ok, 4, "all four frames validated");
        CHECK_NEAR(p.gps.lat, 38.0360000, 1e-7, "last frame wins");
    }

    /* ---- junk before a valid frame ---------------------------------- */
    a_crsf_init(&p);
    {
        au8 buf[512]; int t = 0;
        for (int i = 0; i < 37; i++) buf[t++] = (au8)(i * 7 + 3);
        t += mk_crsf_gps(buf+t, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
        a_crsf_feed(&p, buf, (ausize)t);
        CHECK_EQI(p.gps_updates, 1, "valid frame found after 37 junk bytes");
        CHECK(p.resync_bytes > 0, "junk bytes counted as resync (%llu)",
              (unsigned long long)p.resync_bytes);
    }

    /* ---- bad CRC ----------------------------------------------------- */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
    F[n-1] ^= 0xFF;
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "bad CRC rejected");
    CHECK(p.frames_crc_fail >= 1, "CRC failure counted (%llu)",
          (unsigned long long)p.frames_crc_fail);

    /* one flipped payload bit must also fail */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
    F[5] ^= 0x01;
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "single flipped payload bit rejected");

    /* ---- address filter (F-CRSF-1) ----------------------------------- */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0x5A, 380340000, 1285390000, 0, 0, 1000, 8);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 0, "CRC-valid frame with illegal address 0x5A rejected");
    CHECK_EQI(p.addr_rejected, 1, "address rejection counted");
    CHECK_EQI(p.addr_reject_last, 0x5A, "rejected address recorded for the bench");

    a_crsf_init(&p);
    a_crsf_set_addr_policy(&p, A_CRSF_ADDR_ANY);
    n = mk_crsf_gps(F, 0x5A, 380340000, 1285390000, 0, 0, 1000, 8);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "ADDR_ANY rollback policy restores acceptance");

    {
        int all = 1;
        au8 good[] = {0x00,0xC8,0xEA,0xEC,0xEE};
        for (unsigned i=0;i<sizeof(good);i++){
            a_crsf_init(&p);
            n = mk_crsf_gps(F, good[i], 380340000, 1285390000, 0, 0, 1000, 8);
            a_crsf_feed(&p, F, (ausize)n);
            if (p.gps_updates != 1) all = 0;
        }
        CHECK(all, "all five documented CRSF addresses accepted");
    }

    /* ---- invalid length ---------------------------------------------- */
    a_crsf_init(&p);
    { au8 b[8] = {0xC8, 0x00, 0x02, 0x00, 0xC8, 0x01, 0x02, 0x00};
      a_crsf_feed(&p, b, sizeof(b));
      CHECK(p.len_rejected > 0, "len=0 rejected (%llu)", (unsigned long long)p.len_rejected); }
    a_crsf_init(&p);
    { au8 b[8] = {0xC8, 0xFF, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00};
      a_crsf_feed(&p, b, sizeof(b));
      CHECK(p.len_rejected > 0, "len=255 (> max 62) rejected"); }

    /* ---- truncated frame, then completed ----------------------------- */
    a_crsf_init(&p);
    n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
    a_crsf_feed(&p, F, (ausize)(n - 1));
    CHECK_EQI(p.gps_updates, 0, "truncated frame not acted on");
    CHECK_EQI(p.frames_crc_fail, 0, "truncated frame is not counted as a line error");
    CHECK(p.probe_mismatch > 0, "exploratory mismatches tracked separately (%llu)",
          (unsigned long long)p.probe_mismatch);
    a_crsf_feed(&p, F + n - 1, 1);
    CHECK_EQI(p.gps_updates, 1, "frame completes when the last byte arrives");

    /* a frame that never completes must not wedge the parser */
    a_crsf_init(&p);
    a_crsf_feed(&p, F, 10);
    for (int i = 0; i < 100; i++) { au8 z = 0; a_crsf_feed(&p, &z, 1); }
    n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "parser recovers after an abandoned partial frame");

    /* ---- stream restart ---------------------------------------------- */
    a_crsf_init(&p);
    a_crsf_feed(&p, F, 9);                       /* half a frame in flight */
    a_crsf_resync(&p);                           /* writer restarted */
    n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
    a_crsf_feed(&p, F, (ausize)n);
    CHECK_EQI(p.gps_updates, 1, "resync discards the partial frame cleanly");

    /* splicing without resync must not fabricate a position */
    a_crsf_init(&p);
    a_crsf_feed(&p, F, 9);
    a_crsf_feed(&p, F, (ausize)n);               /* spliced restart */
    CHECK(p.gps_updates <= 1, "spliced stream yields at most the one real frame");

    /* ---- long-running stream ----------------------------------------- */
    a_crsf_init(&p);
    {
        au64 want = 0;
        for (int i = 0; i < 20000; i++) {
            as32 la = 380340000 + (i % 1000);
            n = mk_crsf_gps(F, 0xC8, la, 1285390000, 0, (au16)(i % 36000), 1000, 9);
            /* feed in awkward 7-byte pieces to keep the reassembler working */
            for (int o = 0; o < n; o += 7) {
                int c = (n - o) < 7 ? (n - o) : 7;
                a_crsf_feed(&p, F + o, (ausize)c);
            }
            want++;
            if ((i % 97) == 0) { au8 j[5] = {1,2,3,4,5}; a_crsf_feed(&p, j, 5); }
        }
        CHECK_EQI(p.gps_updates, want, "20000 frames over a fragmented stream");
        CHECK_EQI(p.overflow_drops, 0, "no buffer overflow over a long run");
        CHECK(p.n < A_CRSF_BUF, "assembly buffer bounded at end (%u < %u)",
              p.n, A_CRSF_BUF);
    }

    /* ---- RC_CHANNELS_PACKED (0x16) decode ---------------------------- */
    {
        /* Distinct values across the CRSF range, incl. the canonical endpoints
         * 172 (min), 992 (centre), 1811 (max). */
        au16 ch[16] = {172,992,1811,1000, 200,1500,988,996,
                       172,1811,500,750, 1024,2047,0,1360};
        a_crsf_init(&p);
        n = mk_crsf_rc(F, 0xC8, ch);
        a_crsf_feed(&p, F, (ausize)n);
        CHECK_EQI(p.rc_updates, 1, "RC_CHANNELS_PACKED frame accepted");
        CHECK_EQI(p.rc_frames, 1, "RC frame counted");
        int all = 1;
        for (int c = 0; c < 16; c++)
            if (p.rc.ch[c] != (ch[c] & 0x7FF)) { all = 0;
                printf("    ch%d got %u want %u\n", c, p.rc.ch[c], ch[c] & 0x7FF); }
        CHECK(all, "all 16 channels round-trip (11-bit LE unpack)");
        CHECK_EQI(p.rc.addr, 0xC8, "RC frame address recorded");

        /* direct unpack API matches the parser path */
        au16 out[16];
        a_crsf_unpack_channels(F + 3, out);
        int same = 1;
        for (int c = 0; c < 16; c++) if (out[c] != p.rc.ch[c]) same = 0;
        CHECK(same, "a_crsf_unpack_channels matches the framed decode");
    }
    /* RC interleaved with GPS in one stream: both decode, neither clobbers */
    a_crsf_init(&p);
    {
        au16 ch[16]; for (int c=0;c<16;c++) ch[c]=(au16)(172 + c*100);
        int t = 0;
        t += mk_crsf_gps(F+t, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
        t += mk_crsf_rc(F+t, 0xEE, ch);
        t += mk_crsf_gps(F+t, 0xC8, 380350000, 1285400000, 0, 0, 1000, 8);
        a_crsf_feed(&p, F, (ausize)t);
        CHECK_EQI(p.rc_updates, 1, "RC frame decoded alongside GPS frames");
        CHECK_EQI(p.gps_updates, 2, "both GPS frames still decoded");
        CHECK_EQI(p.rc.ch[3], 472, "RC channel value correct in mixed stream");
    }
    /* a truncated RC frame is not acted on, then completes */
    {
        au16 ch[16]; for (int c=0;c<16;c++) ch[c]=992;
        a_crsf_init(&p);
        n = mk_crsf_rc(F, 0xC8, ch);
        a_crsf_feed(&p, F, (ausize)(n - 1));
        CHECK_EQI(p.rc_updates, 0, "truncated RC frame not acted on");
        a_crsf_feed(&p, F + n - 1, 1);
        CHECK_EQI(p.rc_updates, 1, "RC frame completes when the last byte arrives");
    }
    /* a bad-CRC RC frame is rejected */
    {
        au16 ch[16]; for (int c=0;c<16;c++) ch[c]=992;
        a_crsf_init(&p);
        n = mk_crsf_rc(F, 0xC8, ch);
        F[n-1] ^= 0xFF;
        a_crsf_feed(&p, F, (ausize)n);
        CHECK_EQI(p.rc_updates, 0, "bad-CRC RC frame rejected");
    }

    /* ---- oversized single feed --------------------------------------- */
    a_crsf_init(&p);
    {
        static au8 big[70000];
        for (unsigned i = 0; i < sizeof(big); i++) big[i] = (au8)(i * 31);
        a_crsf_feed(&p, big, sizeof(big));
        CHECK(p.n < A_CRSF_BUF, "70 KB single feed leaves a bounded buffer");
        n = mk_crsf_gps(F, 0xC8, 380340000, 1285390000, 0, 0, 1000, 8);
        a_crsf_feed(&p, F, (ausize)n);
        CHECK_EQI(p.gps_updates, 1, "parser still works after a 70 KB junk feed");
    }

    return atest_report();
}
