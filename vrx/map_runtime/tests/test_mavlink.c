/* test_mavlink.c — MAVLink v1/v2 parser. Links the PRODUCTION module. */
#include "atest.h"
#include "frames.h"

typedef struct {
    int pos_calls, item_calls, count_calls, clear_calls;
    double lat, lon; au16 course; int course_valid; au8 sats, fix; au32 msgid;
    au16 last_seq, last_cmd; au8 last_frame, last_mtype; double ilat, ilon; float ialt;
    au16 mcount; au8 mtype;
    int armed_calls, armed;
} rec;

static void on_pos(void *u, double lat, double lon, au16 c, int cv, au8 s, au8 f, au32 m)
{ rec *r=u; r->pos_calls++; r->lat=lat; r->lon=lon; r->course=c; r->course_valid=cv;
  r->sats=s; r->fix=f; r->msgid=m; }
static void on_item(void *u, au16 seq, au16 cmd, au8 fr, au8 mt, double la, double lo, float al)
{ rec *r=u; r->item_calls++; r->last_seq=seq; r->last_cmd=cmd; r->last_frame=fr;
  r->last_mtype=mt; r->ilat=la; r->ilon=lo; r->ialt=al; }
static void on_count(void *u, au16 c, au8 mt){ rec *r=u; r->count_calls++; r->mcount=c; r->mtype=mt; }
static void on_clear(void *u, au8 mt){ rec *r=u; r->clear_calls++; r->mtype=mt; }

static void on_armed(void *u, int armed)
{ rec *r=u; r->armed_calls++; r->armed=armed; }

static rec R;
static a_mav_sink SINK = { .position = on_pos, .mission_count = on_count,
                           .mission_clear = on_clear, .mission_item = on_item,
                           .armed = on_armed, .user = &R };
static void reset(a_mav_parser *p){ memset(&R,0,sizeof R); a_mav_init(p); }

static au8 F[2048], PL[64];

int main(void)
{
    SUITE("MAVLink v1/v2 parser");
    a_mav_parser p;

    /* ---- MAVLink v1 -------------------------------------------------- */
    reset(&p);
    mk_gps_raw_int(PL, 380340000, 1285390000, 9000, 3, 11);
    { int n = mk_mav_v1(F, 1, 1, 1, A_MSG_GPS_RAW_INT, PL, 30);
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.pos_calls, 1, "v1 GPS_RAW_INT accepted");
    CHECK_EQI(p.frames_v1, 1, "counted as v1");
    CHECK_NEAR(R.lat, 38.0340000, 1e-7, "v1 latitude");
    CHECK_NEAR(R.lon, 128.5390000, 1e-7, "v1 longitude");
    CHECK_EQI(R.course, 9000, "v1 course");
    CHECK_EQI(R.sats, 11, "v1 satellites");

    /* ---- MAVLink v2 -------------------------------------------------- */
    reset(&p);
    { int n = mk_mav_v2(F, 1, 1, 1, A_MSG_GPS_RAW_INT, PL, 52, 0);
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.pos_calls, 1, "v2 GPS_RAW_INT accepted");
    CHECK_EQI(p.frames_v2, 1, "counted as v2");

    /* signed v2 frame: 13 trailing signature bytes must be skipped */
    reset(&p);
    { int n = mk_mav_v2(F, 1, 1, 1, A_MSG_GPS_RAW_INT, PL, 52, 1);
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.pos_calls, 1, "signed v2 frame accepted");
    CHECK_EQI(p.signed_frames, 1, "signature counted");
    CHECK_EQI(p.n, 0, "signature consumed, nothing left buffered");

    /* ---- v2 TRAILING-ZERO TRIMMING (the P0-3 regression) ------------- */
    SUITE("MAVLink v2 TRIM_PAYLOAD (red-team P0-3 / F-MAV-2)");
    {
        /* frame=3, current=0, autocontinue=0, mission_type=0 -> the
         * conforming sender trims to 36 bytes. Pre-fix this was dropped. */
        mk_mission_item_int(PL, 7, 16, 3, 380400000, 1285400000, 100.0f, 0, 0, 0);
        au8 L = mav_trim(PL, 38);
        reset(&p);
        int n = mk_mav_v2(F, 1, 1, 1, A_MSG_MISSION_ITEM_INT, PL, L, 0);
        a_mav_feed(&p, F, (ausize)n, &SINK);
        CHECK_EQI(L, 35, "sender trimmed the payload to this length");
        CHECK_EQI(R.item_calls, 1, "trimmed MISSION_ITEM_INT accepted");
        CHECK_EQI(R.last_seq, 7, "seq survived the trim");
        CHECK_NEAR(R.ilat, 38.0400000, 1e-7, "lat survived the trim");
    }
    {
        /* MAV_FRAME_GLOBAL (0) with a zero tail trims to 34 - the case that
         * could NEVER be received before, despite frame 0 being accepted. */
        mk_mission_item_int(PL, 3, 16, 0, 380410000, 1285410000, 50.0f, 0, 0, 0);
        au8 L = mav_trim(PL, 38);
        reset(&p);
        int n = mk_mav_v2(F, 1, 1, 1, A_MSG_MISSION_ITEM_INT, PL, L, 0);
        a_mav_feed(&p, F, (ausize)n, &SINK);
        CHECK_EQI(L, 34, "MAV_FRAME_GLOBAL item trims to this length");
        CHECK_EQI(R.item_calls, 1, "MAV_FRAME_GLOBAL item now accepted");
        CHECK_EQI(R.last_frame, 0, "frame read as GLOBAL");
    }
    {
        /* GLOBAL_POSITION_INT with heading exactly 0 (due north) trims. */
        mk_global_pos_int(PL, 380340000, 1285390000, 0);
        au8 L = mav_trim(PL, 28);
        reset(&p);
        int n = mk_mav_v2(F, 1, 1, 1, A_MSG_GLOBAL_POSITION_INT, PL, L, 0);
        a_mav_feed(&p, F, (ausize)n, &SINK);
        CHECK(L < 28, "heading-0 GLOBAL_POSITION_INT trims to %u", L);
        CHECK_EQI(R.pos_calls, 1, "due-north GLOBAL_POSITION_INT now accepted");
        CHECK_EQI(R.course, 0, "course 0 preserved");
    }
    {
        /* Every trim length from full down to 1 must behave sanely. */
        int accepted = 0, crashed = 0;
        for (au8 L = 38; L >= 1; L--) {
            mk_mission_item_int(PL, 5, 16, 3, 380400000, 1285400000, 0.0f, 0, 1, 0);
            reset(&p);
            int n = mk_mav_v2(F, 1, 1, 1, A_MSG_MISSION_ITEM_INT, PL, L, 0);
            a_mav_feed(&p, F, (ausize)n, &SINK);
            if (R.item_calls) accepted++;
            if (p.crc_ok != 1) crashed++;
        }
        CHECK_EQI(crashed, 0, "all 38 truncation lengths parsed without error");
        CHECK(accepted >= 1, "at least the valid prefixes produced an item (%d)", accepted);
    }

    /* ---- v1 must NOT be zero-extended beyond its wire length --------- */
    SUITE("MAVLink v1 compatibility");
    reset(&p);
    mk_mission_item_int(PL, 9, 16, 3, 380400000, 1285400000, 0.0f, 0, 1, 0);
    { int n = mk_mav_v1(F, 1, 1, 1, A_MSG_MISSION_ITEM_INT, PL, 37);  /* v1: no ext */
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.item_calls, 1, "v1 MISSION_ITEM_INT (37 bytes, no extension) accepted");
    CHECK_EQI(R.last_mtype, 0, "absent mission_type reads as 0 = MISSION");

    /* ---- MISSION_ITEM (float) ---------------------------------------- */
    SUITE("MISSION_ITEM / MISSION_ITEM_INT");
    reset(&p);
    mk_mission_item(PL, 2, 16, 3, 38.04f, 128.54f, 75.0f, 0, 1, 0);
    { int n = mk_mav_v1(F, 1, 1, 1, A_MSG_MISSION_ITEM, PL, 37);
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.item_calls, 1, "MISSION_ITEM (float coords) accepted");
    CHECK_NEAR(R.ilat, 38.04, 1e-4, "float latitude");
    CHECK_NEAR(R.ilon, 128.54, 1e-4, "float longitude");
    CHECK_NEAR(R.ialt, 75.0, 1e-4, "altitude");

    reset(&p);
    mk_mission_item_int(PL, 12, 82, 6, 380400000, 1285400000, 120.0f, 0, 1, 0);
    { int n = mk_mav_v2(F, 1, 1, 1, A_MSG_MISSION_ITEM_INT, PL, 38, 0);
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.item_calls, 1, "SPLINE_WAYPOINT (cmd 82) accepted");
    CHECK_EQI(R.last_cmd, 82, "command preserved");

    /* ---- filtering: frame / command / mission_type (F-MAV-3) --------- */
    SUITE("MAVLink item filtering (F-MAV-3)");
    reset(&p);
    mk_mission_item_int(PL, 1, 16, 1, 380400000, 1285400000, 0.0f, 0, 1, 0); /* LOCAL_NED */
    { int n = mk_mav_v2(F,1,1,1,A_MSG_MISSION_ITEM_INT,PL,38,0); a_mav_feed(&p,F,(ausize)n,&SINK); }
    CHECK_EQI(R.item_calls, 0, "non-global frame (LOCAL_NED) rejected");
    CHECK_EQI(p.item_rejected_frame, 1, "frame rejection counted");

    reset(&p);
    mk_mission_item_int(PL, 1, 178, 3, 380400000, 1285400000, 0.0f, 0, 1, 0); /* DO_CHANGE_SPEED */
    { int n = mk_mav_v2(F,1,1,1,A_MSG_MISSION_ITEM_INT,PL,38,0); a_mav_feed(&p,F,(ausize)n,&SINK); }
    CHECK_EQI(R.item_calls, 0, "DO_CHANGE_SPEED (cmd 178) not plotted as a waypoint");
    CHECK_EQI(p.item_rejected_cmd, 1, "command rejection counted");

    reset(&p);
    mk_mission_item_int(PL, 1, 16, 3, 380400000, 1285400000, 0.0f, 0, 1, A_MISSION_TYPE_FENCE);
    { int n = mk_mav_v2(F,1,1,1,A_MSG_MISSION_ITEM_INT,PL,38,0); a_mav_feed(&p,F,(ausize)n,&SINK); }
    CHECK_EQI(R.item_calls, 0, "geofence point not plotted as a mission waypoint");
    CHECK_EQI(p.item_rejected_type, 1, "mission_type rejection counted");

    reset(&p);
    mk_mission_item_int(PL, 1, 16, 3, 0, 0, 0.0f, 0, 1, 0);   /* 0/0 */
    { int n = mk_mav_v2(F,1,1,1,A_MSG_MISSION_ITEM_INT,PL,38,0); a_mav_feed(&p,F,(ausize)n,&SINK); }
    CHECK_EQI(R.item_calls, 1, "0/0 item is delivered to the sink (store rejects it)");

    /* ---- bad CRC (the P1-5 regression) ------------------------------- */
    SUITE("MAVLink CRC validation (red-team P1-5 / F-MAV-1)");
    reset(&p);
    mk_mission_item_int(PL, 4, 16, 3, 380400000, 1285400000, 0.0f, 0, 1, 0);
    { int n = mk_mav_v2(F, 1, 1, 1, A_MSG_MISSION_ITEM_INT, PL, 38, 0);
      F[n-1] ^= 0xFF; F[n-2] ^= 0xFF;
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.item_calls, 0, "corrupt CRC rejected");
    CHECK(p.crc_fail >= 1, "CRC failure counted (%llu)", (unsigned long long)p.crc_fail);

    reset(&p);
    { int n = mk_mav_v2(F, 1, 1, 1, A_MSG_GPS_RAW_INT, PL, 52, 0);
      F[20] ^= 0x01;                       /* flip one payload bit */
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.pos_calls, 0, "single flipped payload bit rejected by CRC");

    /* random garbage containing many 0xFD/0xFE bytes must produce nothing */
    reset(&p);
    {
        static au8 junk[65536];
        unsigned long s = 12345;
        for (unsigned i = 0; i < sizeof(junk); i++) {
            s = s * 1103515245 + 12345;
            junk[i] = (au8)((i % 5 == 0) ? ((s & 1) ? 0xFD : 0xFE) : (s >> 16));
        }
        a_mav_feed(&p, junk, sizeof(junk), &SINK);
        CHECK_EQI(R.item_calls, 0, "64 KB of 0xFD/0xFE-rich garbage produced no waypoint");
        CHECK_EQI(R.pos_calls, 0, "...and no position");
        CHECK_EQI(p.crc_ok, 0, "...and no frame validated");
        CHECK(p.n < A_MAV_BUF, "buffer bounded after garbage (%u)", p.n);
    }

    /* ---- unsupported message ----------------------------------------- */
    SUITE("MAVLink framing edge cases");
    reset(&p);
    { au8 pl2[20]; memset(pl2, 0x5A, sizeof pl2);
      int n = mk_mav_v2(F, 1, 1, 1, 30 /* ATTITUDE, not in our table */, pl2, 20, 0);
      a_mav_feed(&p, F, (ausize)n, &SINK); }
    CHECK_EQI(R.pos_calls, 0, "unsupported message ignored");
    CHECK(p.unknown_msg >= 1, "unknown message counted (%llu)",
          (unsigned long long)p.unknown_msg);

    /* known message after an unknown one, in the same buffer */
    reset(&p);
    {
        int t = 0;
        mk_gps_raw_int(PL, 380340000, 1285390000, 100, 3, 9);
        t += mk_mav_v2(F+t, 1,1,1, A_MSG_HEARTBEAT, PL, 9, 0);   /* establishes sync */
        { au8 pl2[20]; memset(pl2,0x5A,sizeof pl2);
          t += mk_mav_v2(F+t, 2,1,1, 30, pl2, 20, 0); }
        t += mk_mav_v2(F+t, 3,1,1, A_MSG_GPS_RAW_INT, PL, 52, 0);
        a_mav_feed(&p, F, (ausize)t, &SINK);
        CHECK_EQI(R.pos_calls, 1, "known message after an unknown one is still found");
    }

    /* ---- truncated message ------------------------------------------- */
    reset(&p);
    mk_gps_raw_int(PL, 380340000, 1285390000, 100, 3, 9);
    { int n = mk_mav_v2(F, 1,1,1, A_MSG_GPS_RAW_INT, PL, 52, 0);
      a_mav_feed(&p, F, (ausize)(n-1), &SINK);
      CHECK_EQI(R.pos_calls, 0, "truncated message not acted on");
      a_mav_feed(&p, F+n-1, 1, &SINK);
      CHECK_EQI(R.pos_calls, 1, "message completes when the last byte arrives"); }

    /* ---- multiple packets in one buffer ------------------------------ */
    reset(&p);
    {
        int t = 0;
        for (int i = 0; i < 8; i++) {
            mk_mission_item_int(PL, (au16)i, 16, 3, 380400000+i*1000, 1285400000, 0.0f, 0, 1, 0);
            t += mk_mav_v2(F+t, (au8)i, 1, 1, A_MSG_MISSION_ITEM_INT, PL, 38, 0);
        }
        a_mav_feed(&p, F, (ausize)t, &SINK);
        CHECK_EQI(R.item_calls, 8, "eight packets in one buffer");
        CHECK_EQI(R.last_seq, 7, "last sequence number");
    }

    /* ---- split packets across reads, every boundary ------------------ */
    {
        mk_gps_raw_int(PL, 380340000, 1285390000, 4500, 3, 10);
        int n = mk_mav_v2(F, 1,1,1, A_MSG_GPS_RAW_INT, PL, 52, 0);
        int ok = 1;
        for (int cut = 1; cut < n; cut++) {
            reset(&p);
            a_mav_feed(&p, F, (ausize)cut, &SINK);
            a_mav_feed(&p, F+cut, (ausize)(n-cut), &SINK);
            if (R.pos_calls != 1) { ok = 0; printf("    split at %d failed\n", cut); }
        }
        CHECK(ok, "message reassembled across all %d split points", n-1);
    }
    /* byte-at-a-time delivery */
    reset(&p);
    {
        int t = 0;
        for (int i = 0; i < 3; i++) {
            mk_mission_item_int(PL, (au16)i, 16, 3, 380400000+i*1000, 1285400000, 0.0f, 0, 1, 0);
            t += mk_mav_v2(F+t, (au8)i, 1, 1, A_MSG_MISSION_ITEM_INT, PL, 38, 0);
        }
        for (int i = 0; i < t; i++) a_mav_feed(&p, F+i, 1, &SINK);
        CHECK_EQI(R.item_calls, 3, "three messages delivered one byte at a time");
    }

    /* ---- sequence / update behaviour --------------------------------- */
    SUITE("MAVLink mission sequencing");
    reset(&p);
    {
        int t = 0;
        mk_mission_item_int(PL, 5, 16, 3, 380400000, 1285400000, 0.0f, 0, 1, 0);
        t += mk_mav_v2(F+t, 1,1,1, A_MSG_MISSION_ITEM_INT, PL, 38, 0);
        mk_mission_item_int(PL, 5, 16, 3, 380450000, 1285450000, 0.0f, 0, 1, 0);
        t += mk_mav_v2(F+t, 2,1,1, A_MSG_MISSION_ITEM_INT, PL, 38, 0);
        a_mav_feed(&p, F, (ausize)t, &SINK);
        CHECK_EQI(R.item_calls, 2, "both items delivered to the sink");
        CHECK_NEAR(R.ilat, 38.0450000, 1e-7, "the later seq-5 item is the one that stands");
    }
    reset(&p);
    { au8 pl2[8]; memset(pl2,0,sizeof pl2); pl2[0]=12; pl2[1]=0; pl2[2]=1; pl2[3]=1; pl2[4]=0;
      int n = mk_mav_v2(F,1,1,1,A_MSG_MISSION_COUNT,pl2,5,0);
      a_mav_feed(&p,F,(ausize)n,&SINK); }
    CHECK_EQI(R.count_calls, 1, "MISSION_COUNT observed");
    CHECK_EQI(R.mcount, 12, "mission count value");
    reset(&p);
    { au8 pl2[4]; memset(pl2,0,sizeof pl2); pl2[0]=1; pl2[1]=1; pl2[2]=0;
      int n = mk_mav_v2(F,1,1,1,A_MSG_MISSION_CLEAR_ALL,pl2,3,0);
      a_mav_feed(&p,F,(ausize)n,&SINK); }
    CHECK_EQI(R.clear_calls, 1, "MISSION_CLEAR_ALL observed");

    /* ---- realistic GCS-shaped exchange -------------------------------- */
    SUITE("Realistic GCS mission download (synthetic, QGC/MP shaped)");
    reset(&p);
    {
        int t = 0;
        /* heartbeat, count, then items 0..4 with realistic trailing zeros */
        au8 hb[9]; memset(hb,0,sizeof hb); hb[4]=2; hb[5]=3; hb[7]=4; hb[8]=3;
        t += mk_mav_v2(F+t, 0,1,1, A_MSG_HEARTBEAT, hb, mav_trim(hb,9), 0);
        au8 mc[5]; memset(mc,0,sizeof mc); mc[0]=5; mc[2]=255; mc[3]=0;
        t += mk_mav_v2(F+t, 1,1,1, A_MSG_MISSION_COUNT, mc, mav_trim(mc,5), 0);
        for (int i = 0; i < 5; i++) {
            au16 cmd = (i==0) ? 22 : (i==4 ? 21 : 16);   /* TAKEOFF .. LAND */
            au8 autocont = (i==4) ? 0 : 1;               /* last item: 0 -> trims */
            mk_mission_item_int(PL,(au16)i,cmd,3,380340000+i*2000,1285390000+i*1500,
                                 (float)(50+i*10),(au8)(i==0),autocont,0);
            t += mk_mav_v2(F+t,(au8)(2+i),1,1,A_MSG_MISSION_ITEM_INT,PL,mav_trim(PL,38),0);
        }
        a_mav_feed(&p, F, (ausize)t, &SINK);
        CHECK_EQI(R.count_calls, 1, "MISSION_COUNT in the exchange");
        CHECK_EQI(R.mcount, 5, "announced item count");
        CHECK_EQI(R.item_calls, 5, "all five items accepted including the trimmed last one");
        CHECK_EQI(R.last_cmd, 21, "final item is NAV_LAND");
        CHECK_EQI(p.crc_fail, 0, "no CRC failures in a clean exchange");
    }

    /* ---- HEARTBEAT armed bit ----------------------------------------------
     * The map visibility policy refuses to hide the overlay while the aircraft
     * is flying, and this is where "flying" comes from. CRSF carries a flight
     * mode string rather than an armed flag, so this is the only armed
     * indication the build trusts; decoding it wrong would either pin the map
     * on permanently or leave the reported bug in place. */
    {
        au8 hb[9];
        a_mav_parser P;
        int n;
        memset(hb, 0, sizeof hb);

        memset(&R, 0, sizeof R);
        hb[6] = 0;                                  /* base_mode, not armed */
        n = mk_mav_v2(F, 1, 1, 1, A_MSG_HEARTBEAT, hb, 9, 0);
        a_mav_init(&P); a_mav_feed(&P, F, (ausize)n, &SINK);
        CHECK_EQI(R.armed_calls, 1, "a heartbeat always reports, armed or not");
        CHECK_EQI(R.armed, 0, "base_mode without the safety bit is disarmed");

        memset(&R, 0, sizeof R);
        hb[6] = A_MAV_MODE_FLAG_SAFETY_ARMED;
        n = mk_mav_v2(F, 1, 1, 1, A_MSG_HEARTBEAT, hb, 9, 0);
        a_mav_init(&P); a_mav_feed(&P, F, (ausize)n, &SINK);
        CHECK_EQI(R.armed, 1, "MAV_MODE_FLAG_SAFETY_ARMED decodes as armed");

        /* Other base_mode bits must not read as armed -- bit 7 alone means it. */
        memset(&R, 0, sizeof R);
        hb[6] = 0x7F;
        n = mk_mav_v2(F, 1, 1, 1, A_MSG_HEARTBEAT, hb, 9, 0);
        a_mav_init(&P); a_mav_feed(&P, F, (ausize)n, &SINK);
        CHECK_EQI(R.armed, 0, "every other base_mode bit set is still disarmed");

        /* A corrupt frame must not report at all: a bad CRC reaching the armed
         * callback would let line noise pin the map on. */
        memset(&R, 0, sizeof R);
        hb[6] = A_MAV_MODE_FLAG_SAFETY_ARMED;
        n = mk_mav_v2(F, 1, 1, 1, A_MSG_HEARTBEAT, hb, 9, 0);
        F[n - 1] ^= 0xFF;
        a_mav_init(&P); a_mav_feed(&P, F, (ausize)n, &SINK);
        CHECK_EQI(R.armed_calls, 0, "a CRC-failed heartbeat reports nothing");
    }

    return atest_report();

}
