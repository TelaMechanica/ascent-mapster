/* test_cot_pb.c — TAK Protocol protobuf CoT decoder. Links the PRODUCTION module.
 *
 * The fixture is a REAL DATAGRAM, captured on 2026-10-10 from ATAK-CIV 5.8.0.5
 * on a Samsung SM-S936U1 multicasting to 239.2.3.1:6969. It is not synthesised
 * from the schema, because the bug this file exists to prevent was precisely a
 * decoder that agreed with the schema in theory and dropped the real thing.
 *
 * Field numbers are from the TAK source itself
 * (commoncommo/core/impl/protobuf/{cotevent,detail,contact,group}.proto), not
 * inferred from this capture.
 *
 * NOTE WHAT THE CAPTURE PROVES ABOUT Contact: ATAK left Detail.contact EMPTY
 * and put the whole legacy <detail> XML in Detail.xmlDetail, so the callsign
 * is only reachable through the XML fallback. A decoder that read Contact and
 * stopped would report this player with no name.
 */
#include "atest.h"
#include "../src/ascent_cot.h"
#include <string.h>
#include <stdio.h>

typedef struct {
    int objects, removes, ex_calls;
    char uid[256]; ausize uid_len;
    char type[128], cs[128], team[64];
    double lat, lon; au64 ttl;
} rec;
static rec R;

static void on_obj(void *u, const char *uid, ausize ul, const char *type,
                   const char *cs, double lat, double lon, au64 ttl)
{
    rec *r = u; r->objects++;
    ausize c = ul < sizeof(r->uid) - 1 ? ul : sizeof(r->uid) - 1;
    memcpy(r->uid, uid, c); r->uid[c] = 0; r->uid_len = ul;
    snprintf(r->type, sizeof r->type, "%s", type ? type : "");
    snprintf(r->cs, sizeof r->cs, "%s", cs ? cs : "");
    r->lat = lat; r->lon = lon; r->ttl = ttl;
}
static void on_obj_ex(void *u, const char *uid, ausize ul, const char *type,
                      const char *cs, const char *team,
                      double lat, double lon, au64 ttl)
{
    rec *r = u; r->ex_calls++;
    snprintf(r->team, sizeof r->team, "%s", team ? team : "");
    on_obj(u, uid, ul, type, cs, lat, lon, ttl);
}
static void on_rm(void *u, const char *uid, ausize ul)
{
    rec *r = u; r->removes++;
    ausize c = ul < sizeof(r->uid) - 1 ? ul : sizeof(r->uid) - 1;
    memcpy(r->uid, uid, c); r->uid[c] = 0; r->uid_len = ul;
}

static a_cot_sink SINK    = { .object = on_obj, .remove = on_rm,
                              .object_ex = on_obj_ex, .user = &R };
static a_cot_sink SINK_PLAIN = { .object = on_obj, .remove = on_rm, .user = &R };
static a_cot_stats ST;

/* The captured datagram. */
static unsigned char PKT[512];
static ausize PKT_N;

static int load_fixture(void)
{
    FILE *f = fopen("test_corpus/cot_takproto_atak_pli.bin", "rb");
    if (!f) return 0;
    PKT_N = fread(PKT, 1, sizeof PKT, f);
    fclose(f);
    return PKT_N > 0;
}

static void go(const a_cot_sink *s, const void *b, ausize n)
{
    memset(&R, 0, sizeof R); memset(&ST, 0, sizeof ST);
    a_cot_parse((const char *)b, n, s, &ST);
}

int main(void)
{
    SUITE("TAK protobuf CoT");

    if (!load_fixture()) {
        /* Run from the package root; the corpus path is relative. */
        CHECK(0, "fixture test_corpus/cot_takproto_atak_pli.bin loads");
        return atest_report();
    }

    /* ---- framing ------------------------------------------------------- */
    CHECK(a_cot_is_takproto((const char *)PKT, PKT_N), "a real ATAK datagram is recognised as TAK Protocol");
    CHECK(!a_cot_is_takproto("<event uid='x'/>", 16), "XML is not mistaken for TAK Protocol");
    CHECK(!a_cot_is_takproto("\xbf\x01", 2), "a truncated header is refused");
    CHECK(!a_cot_is_takproto("\xbf\x01\x00\x00", 4), "a wrong second magic byte is refused");

    /* ---- the real packet ----------------------------------------------- */
    go(&SINK, PKT, PKT_N);
    CHECK(R.objects == 1, "one object is emitted");
    CHECK(R.ex_calls == 1, "the extended sink is preferred when present");
    CHECK(strcmp(R.uid, "ANDROID-4a27e4c8f23a3eb9") == 0, "uid is the full ANDROID- identity");
    CHECK(strcmp(R.type, "a-f-G-U-C") == 0, "type is the CoT type");

    /* The coordinate the old host-side scanner called ambiguous. lat and lon
     * sit next to hae, ce and le, all five fixed64 doubles. */
    CHECK(R.lat > 35.14432 && R.lat < 35.14433, "latitude is field 10, not a guess");
    CHECK(R.lon < -78.89620 && R.lon > -78.89621, "longitude is field 11, not a guess");

    /* THE TWO THAT DECIDE HOW IT DRAWS. */
    CHECK(strcmp(R.cs, "MERL") == 0, "callsign is recovered from xmlDetail when Contact is empty");
    CHECK(strcmp(R.team, "Cyan") == 0, "team comes through as the TAK group name");

    /* TTL is relative: stale - send. The capture carries both. */
    CHECK(R.ttl > 0 && R.ttl <= 24u * 3600u * 1000u, "ttl is a relative duration, not a wall-clock time");

    CHECK(ST.accepted == 1, "the datagram is counted as accepted");
    CHECK(ST.malformed == 0, "and nothing is counted as malformed");

    /* ---- a consumer with no object_ex still works ----------------------- */
    go(&SINK_PLAIN, PKT, PKT_N);
    CHECK(R.objects == 1 && R.ex_calls == 0, "a sink without object_ex still receives the object");
    CHECK(R.lat > 35.14432 && R.lat < 35.14433, "and still gets the coordinate");

    /* ---- hostile input -------------------------------------------------- */
    /* Every truncation of a valid datagram. None may read out of bounds, and
     * none may emit an object from a message it could not finish reading. */
    for (ausize cut = 1; cut < PKT_N; cut++) {
        go(&SINK, PKT, cut);
        if (R.objects) {
            /* An object from a truncated message is only acceptable if every
             * field it reported was complete; the decoder refuses otherwise. */
            CHECK(0, "no object from a truncated datagram");
            break;
        }
    }
    CHECK(1, "every truncation is survived without emitting a partial object");

    /* Each single-byte corruption. The decoder may reject or may produce a
     * different value; what it may not do is crash or read past the end. */
    for (ausize i = 0; i < PKT_N; i++) {
        unsigned char save = PKT[i];
        PKT[i] = (unsigned char)(save ^ 0xFF);
        go(&SINK, PKT, PKT_N);
        PKT[i] = save;
    }
    CHECK(1, "every single-byte corruption is survived");

    /* Degenerate buffers. */
    go(&SINK, "", 0);
    CHECK(R.objects == 0, "an empty buffer emits nothing");
    go(&SINK, "\xbf\x01\xbf", 3);
    CHECK(R.objects == 0, "a header with no message emits nothing");

    /* A varint that never terminates must not spin or overrun. */
    {
        unsigned char bad[64];
        memset(bad, 0xFF, sizeof bad);
        bad[0] = 0xbf; bad[1] = 0x01; bad[2] = 0xbf;
        go(&SINK, bad, sizeof bad);
        CHECK(R.objects == 0, "an unterminated varint is refused");
    }

    /* A length prefix claiming more than the datagram holds. */
    {
        unsigned char bad[16] = { 0xbf, 0x01, 0xbf, 0x12, 0x7F, 0x00 };
        go(&SINK, bad, 6);
        CHECK(R.objects == 0, "a submessage longer than the datagram is refused");
    }

    /* ---- the delete convention ------------------------------------------ */
    /* t-x-d-d in field 1 with a uid and a coordinate must remove, not add. */
    {
        unsigned char del[] = {
            0xbf, 0x01, 0xbf,
            /* cotEvent, len 32: type 9 + uid 5 + lat 9 + lon 9. Counted,
             * not estimated -- the first version said 30 and the decoder
             * correctly refused to read past the length it was given. */
            0x12, 0x20,
              0x0a, 0x07, 't','-','x','-','d','-','d',   /* type */
              0x2a, 0x03, 'a','b','c',                   /* uid (field 5) */
              0x51, 0,0,0,0,0,0,0x40,0x40,               /* lat = 32.0 */
              0x59, 0,0,0,0,0,0,0x40,0x40                /* lon = 32.0 */
        };
        go(&SINK, del, sizeof del);
        CHECK(R.removes == 1 && R.objects == 0, "a delete removes rather than adds");
        CHECK(strcmp(R.uid, "abc") == 0, "and names the uid to remove");
    }

    return atest_report();
}
