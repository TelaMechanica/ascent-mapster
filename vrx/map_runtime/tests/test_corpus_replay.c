/* test_corpus_replay.c — replay every file in test_corpus/ through the
 * PRODUCTION parsers and assert the documented outcome.
 *
 * This is what makes the corpus load-bearing: if a future change alters how
 * any of these inputs is handled, this suite fails. It also replays anything
 * a fuzz run saved into test_corpus/crashes/, so a regression cannot quietly
 * reappear.
 */
#include "atest.h"
#include "../src/ascent_crsf.h"
#include "../src/ascent_mavlink.h"
#include "../src/ascent_cot.h"
#include "../src/ascent_objects.h"
#include "../src/ascent_frame.h"
#include <dirent.h>
#include <unistd.h>

static au8 BUF[1 << 20];
static ausize load(const char *name)
{
    char p[256]; snprintf(p, sizeof p, "test_corpus/%s", name);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    ausize n = fread(BUF, 1, sizeof BUF, f);
    fclose(f);
    return n;
}

typedef struct { int pos, item, count, clear; double lat, lon; au16 seq, cmd; } mrec;
static mrec M;
static void m_pos(void*u,double la,double lo,au16 c,int cv,au8 s,au8 f,au32 id)
{ (void)u;(void)c;(void)cv;(void)s;(void)f;(void)id; M.pos++; M.lat=la; M.lon=lo; }
static void m_cnt(void*u,au16 n,au8 t){ (void)u;(void)n;(void)t; M.count++; }
static void m_clr(void*u,au8 t){ (void)u;(void)t; M.clear++; }
static void m_itm(void*u,au16 s,au16 c,au8 f,au8 t,double la,double lo,float a)
{ (void)u;(void)f;(void)t;(void)a; M.item++; M.seq=s; M.cmd=c; M.lat=la; M.lon=lo; }
static const a_mav_sink MS = { m_pos, m_cnt, m_clr, m_itm, 0 };

typedef struct { int obj, rm; char uid[256]; double lat, lon; au64 ttl; char cs[128]; } crec;
static crec K;
static void c_obj(void*u,const char*uid,ausize ul,const char*t,const char*cs,
                  double la,double lo,au64 ttl)
{ (void)u;(void)t; K.obj++; ausize n=ul<255?ul:255; memcpy(K.uid,uid,n); K.uid[n]=0;
  snprintf(K.cs,sizeof K.cs,"%s",cs); K.lat=la; K.lon=lo; K.ttl=ttl; }
static void c_rm(void*u,const char*uid,ausize ul)
{ (void)u; K.rm++; ausize n=ul<255?ul:255; memcpy(K.uid,uid,n); K.uid[n]=0; }
static const a_cot_sink CS = { .object=c_obj, .remove=c_rm, .user=0 };

#define CRSF_CASE(file, expect_updates, why) do {                            \
    ausize n = load(file);                                                   \
    a_crsf_parser p; a_crsf_init(&p);                                        \
    if (!n) { CHECK(0, "%s MISSING from the corpus", file); }                \
    else { a_crsf_feed(&p, BUF, n);                                          \
      CHECK_EQI(p.gps_updates, expect_updates, "%-42s %s", file, why); }     \
} while (0)

int main(void)
{
    SUITE("Corpus replay: CRSF");
    CRSF_CASE("crsf_gps_valid.bin",             1, "accepted");
    CRSF_CASE("crsf_gps_negative_latlon.bin",   1, "negative lat/lon accepted");
    CRSF_CASE("crsf_gps_zero_zero.bin",         0, "0/0 rejected");
    CRSF_CASE("crsf_gps_bad_crc.bin",           0, "bad CRC rejected");
    CRSF_CASE("crsf_gps_illegal_address.bin",   0, "illegal address rejected");
    CRSF_CASE("crsf_invalid_lengths.bin",       0, "invalid lengths rejected");
    CRSF_CASE("crsf_gps_truncated.bin",         0, "truncated frame not acted on");
    CRSF_CASE("crsf_multi_frame.bin",           4, "four frames in one buffer");
    CRSF_CASE("crsf_junk_then_valid.bin",       1, "found after junk");
    { ausize n = load("crsf_gps_negative_latlon.bin");
      a_crsf_parser p; a_crsf_init(&p); a_crsf_feed(&p, BUF, n);
      CHECK_NEAR(p.gps.lat, -33.86, 1e-7, "negative latitude value");
      CHECK_NEAR(p.gps.lon, -58.37, 1e-7, "negative longitude value"); }
    { ausize n = load("crsf_gps_illegal_address.bin");
      a_crsf_parser p; a_crsf_init(&p);
      a_crsf_set_addr_policy(&p, A_CRSF_ADDR_ANY);
      a_crsf_feed(&p, BUF, n);
      CHECK_EQI(p.gps_updates, 1, "%-42s %s", "crsf_gps_illegal_address.bin",
                "accepted under the documented ADDR_ANY rollback"); }

    SUITE("Corpus replay: MAVLink");
    struct { const char *f; int pos, item, count; const char *why; } MT[] = {
      {"mav_v1_gps_raw_int.bin",                    1,0,0,"v1 position"},
      {"mav_v2_gps_raw_int_full.bin",               1,0,0,"v2 position, untrimmed"},
      {"mav_v2_gps_raw_int_trimmed.bin",            1,0,0,"v2 position, TRIMMED"},
      {"mav_v2_mission_item_int_full.bin",          0,1,0,"mission item, untrimmed"},
      {"mav_v2_mission_item_int_trimmed.bin",       0,1,0,"mission item, TRIMMED (was dropped pre-fix)"},
      {"mav_v2_mission_item_int_frame0_trimmed.bin",0,1,0,"MAV_FRAME_GLOBAL trimmed (unreachable pre-fix)"},
      {"mav_v1_mission_item.bin",                   0,1,0,"v1 MISSION_ITEM float coords"},
      {"mav_v2_bad_crc.bin",                        0,0,0,"bad CRC rejected"},
      {"mav_v2_signed.bin",                         1,0,0,"signed frame, signature skipped"},
      {"mav_v2_unsupported_msg.bin",                0,0,0,"unsupported message ignored"},
      {"mav_v2_truncated.bin",                      0,0,0,"truncated message not acted on"},
      {"mav_v2_mission_download_sequence.bin",      0,5,1,"full GCS download: count + 5 items"},
    };
    for (unsigned i = 0; i < sizeof MT / sizeof *MT; i++) {
        ausize n = load(MT[i].f);
        memset(&M, 0, sizeof M);
        a_mav_parser p; a_mav_init(&p);
        if (!n) { CHECK(0, "%s MISSING from the corpus", MT[i].f); continue; }
        a_mav_feed(&p, BUF, n, &MS);
        CHECK(M.pos == MT[i].pos && M.item == MT[i].item && M.count == MT[i].count,
              "%-44s pos=%d item=%d count=%d  (%s)", MT[i].f, M.pos, M.item, M.count, MT[i].why);
    }
    { ausize n = load("mav_v2_mission_download_sequence.bin");
      memset(&M,0,sizeof M); a_mav_parser p; a_mav_init(&p);
      a_mav_feed(&p, BUF, n, &MS);
      CHECK_EQI(M.cmd, 21, "the final item of the download is NAV_LAND");
      CHECK_EQI(p.crc_fail, 0, "no CRC failure anywhere in the download"); }

    SUITE("Corpus replay: CoT");
    struct { const char *f; int obj, rm; const char *why; } CT[] = {
      {"cot_atak_pli.xml",      1,0,"realistic ATAK PLI with a full <detail>"},
      {"cot_hostile.xml",       1,0,"hostile contact"},
      {"cot_poi_marker.xml",    1,0,"b-m-p-s-p-i marker is accepted as an object"},
      {"cot_delete.xml",        0,1,"t-x-d-d issues a remove, creates nothing"},
      {"cot_attr_hijack.xml",   1,0,"hijack attempt still yields exactly one object"},
      {"cot_multi_event.xml",   3,0,"three events in one datagram"},
      {"cot_bad_number.xml",    0,0,"non-numeric latitude rejected"},
      {"cot_truncated.xml",     0,0,"missing </event> fails closed"},
      {"cot_entities.xml",      1,0,"entity-bearing callsign"},
      {"cot_long_uid.xml",      1,0,"64+ character uid"},
    };
    for (unsigned i = 0; i < sizeof CT / sizeof *CT; i++) {
        ausize n = load(CT[i].f);
        memset(&K, 0, sizeof K);
        a_cot_stats st; memset(&st, 0, sizeof st);
        if (!n) { CHECK(0, "%s MISSING from the corpus", CT[i].f); continue; }
        a_cot_parse((const char*)BUF, n, &CS, &st);
        CHECK(K.obj == CT[i].obj && K.rm == CT[i].rm,
              "%-26s obj=%d rm=%d  (%s)", CT[i].f, K.obj, K.rm, CT[i].why);
    }
    { ausize n = load("cot_attr_hijack.xml"); memset(&K,0,sizeof K);
      a_cot_stats st; memset(&st,0,sizeof st);
      a_cot_parse((const char*)BUF, n, &CS, &st);
      CHECK_NEAR(K.lat, 38.0340, 1e-9, "hijack corpus: lat comes from <point>");
      CHECK_NEAR(K.lon, 128.5390, 1e-9, "hijack corpus: lon comes from <point>"); }
    { ausize n = load("cot_atak_pli.xml"); memset(&K,0,sizeof K);
      a_cot_stats st; memset(&st,0,sizeof st);
      a_cot_parse((const char*)BUF, n, &CS, &st);
      CHECK(strcmp(K.cs,"ALPHA-2")==0, "ATAK PLI callsign = %s", K.cs);
      CHECK_EQI(K.ttl, 120000, "ATAK PLI TTL from (stale - time) = 120 s"); }
    { ausize n = load("cot_delete.xml"); memset(&K,0,sizeof K);
      a_cot_stats st; memset(&st,0,sizeof st);
      a_cot_parse((const char*)BUF, n, &CS, &st);
      CHECK(strcmp(K.uid,"HOSTILE-1")==0, "delete targets the <link uid>: %s", K.uid); }
    { ausize n = load("cot_entities.xml"); memset(&K,0,sizeof K);
      a_cot_stats st; memset(&st,0,sizeof st);
      a_cot_parse((const char*)BUF, n, &CS, &st);
      CHECK(strcmp(K.cs,"A&B <1> AB")==0, "entities decoded: '%s'", K.cs); }

    SUITE("Corpus replay: frame headers");
    { struct { const char *f; int ok; } FT[] = {
        {"frame_header_valid.bin",1},{"frame_header_bad_magic.bin",0},
        /* wrong_dims declares 1280x720 but keeps the 600x340 stride and byte
         * counts. Before Phase2E it was refused for having the wrong width;
         * now it is refused for disagreeing with itself, which is the
         * stronger reason. */
        {"frame_header_wrong_dims.bin",0},{"frame_header_wrong_version.bin",0},
        /* Phase2E: consistent non-default geometry -> ACCEPTED. */
        {"frame_header_alt_geometry.bin",1},
        /* Phase2E: width beyond A_FRAME_MAX_W -> refused on bounds. */
        {"frame_header_oversize.bin",0} };
      for (unsigned i=0;i<sizeof FT/sizeof FT[0];i++){
        ausize n = load(FT[i].f);
        CHECK(n == A_FRAME_HDR_BYTES, "%-32s is a %llu-byte header", FT[i].f,
              (unsigned long long)n);
        /* Build a full-size file with this header and try to attach. */
        char p[256]; snprintf(p,sizeof p,"/tmp/ascent_replay_%d.bin",(int)getpid());
        FILE *g = fopen(p,"wb");
        fwrite(BUF,1,n,g);
        static au8 zero[65536];
        for (au64 k = n; k < A_FRAME_FILE_BYTES; k += sizeof zero)
            fwrite(zero,1,(size_t)((A_FRAME_FILE_BYTES-k) < sizeof zero ?
                                   (A_FRAME_FILE_BYTES-k) : sizeof zero),g);
        fclose(g);
        a_frame_consumer c; a_frame_consumer_init(&c,p);
        int got = a_frame_consumer_attach(&c);
        CHECK_EQI(got, FT[i].ok, "%-32s attach", FT[i].f);
        a_frame_consumer_detach(&c);
        unlink(p);
      } }

    SUITE("Corpus replay: saved fuzz crash cases");
    { DIR *d = opendir("test_corpus/crashes");
      int n = 0;
      if (d) { struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0]=='.') continue;
            char p[300]; snprintf(p,sizeof p,"test_corpus/crashes/%s",e->d_name);
            FILE *f = fopen(p,"rb"); if(!f) continue;
            ausize sz = fread(BUF,1,sizeof BUF,f); fclose(f);
            /* Replay through every parser: none may fault. */
            a_crsf_parser cp; a_crsf_init(&cp); a_crsf_feed(&cp,BUF,sz);
            a_mav_parser  mp; a_mav_init(&mp);  a_mav_feed(&mp,BUF,sz,&MS);
            a_cot_stats st; memset(&st,0,sizeof st);
            a_cot_parse((const char*)BUF,sz,&CS,&st);
            n++;
        }
        closedir(d); }
      CHECK(1, "replayed %d saved crash case(s) with no fault", n);
      if (n == 0) printf("        (none saved - the fuzzers have found nothing)\n"); }

    return atest_report();
}
