/* Does a player arriving on BOTH paths draw twice?
 *
 * The architecture is deliberately two-path: the VRX hears the meshes its own
 * NICs can reach, and Ascent Control forwards the ones it cannot -- an
 * Industrial with only RNDIS, a PC on a switch bridging several MANETs. On a
 * MAX both can be live at once, and the SAME handset can then arrive twice.
 */
#include "../src/ascent_objects.h"
#include "../src/ascent_cot.h"
#include "atest.h"
#include <stdio.h>
#include <string.h>

static a_objstore OBJ;
static void on_ex(void *u, const char *uid, ausize ul, const char *type,
                  const char *cs, const char *team,
                  double lat, double lon, au64 ttl)
{ (void)u; a_obj_ext_update_team(&OBJ, uid, ul, type, cs, team, lat, lon, ttl, 1000); }
static void on_rm(void *u, const char *uid, ausize ul)
{ (void)u; a_obj_ext_remove(&OBJ, uid, ul); }
static a_cot_sink SINK = { .remove = on_rm, .object_ex = on_ex, .user = 0 };
static a_cot_stats ST;

int main(void)
{
    unsigned char pkt[512];
    FILE *f = fopen("test_corpus/cot_takproto_atak_pli.bin", "rb");
    if (!f) { SUITE("CoT dual path"); CHECK(0, "fixture loads"); return atest_report(); }
    ausize n = fread(pkt, 1, sizeof pkt, f); fclose(f);

    SUITE("CoT dual path: mesh + PC bridge");
    a_obj_init(&OBJ);
    /* mesh path (VRX heard it on 239.2.3.1:6969) */
    a_cot_parse((const char*)pkt, n, &SINK, &ST);
    printf("after mesh path      : ext_n=%u added=%llu updated=%llu\n",
           OBJ.ext_n, (unsigned long long)OBJ.ext_added,
           (unsigned long long)OBJ.ext_updated);
    /* bridge path (PC forwarded the same datagram to 4242) */
    a_cot_parse((const char*)pkt, n, &SINK, &ST);
    printf("after bridge path too: ext_n=%u added=%llu updated=%llu\n",
           OBJ.ext_n, (unsigned long long)OBJ.ext_added,
           (unsigned long long)OBJ.ext_updated);

    const a_object *o = 0;
    for (au32 i = 0; i < a_obj_count(&OBJ); i++) {
        const a_object *c = a_obj_at(&OBJ, i);
        if (c && c->used) { o = c; break; }
    }
    CHECK_EQI(OBJ.ext_n, 1, "one marker, not two");
    CHECK_EQI(OBJ.ext_added, 1, "the second arrival ADDS nothing");
    CHECK_EQI(OBJ.ext_updated, 1, "it refreshes the marker instead");
    CHECK(o != 0, "the marker exists");
    if (o) {
        CHECK(strcmp(o->label, "Fixture") == 0, "and carries the callsign");
        CHECK(strcmp(o->team, "Cyan") == 0, "and the team, so it draws as one");
    }
    /* ---- clearing between flights -------------------------------------- */
    /* Flight 1: the copilot drops a route. Those are b-m-p-* markers and they
     * carry a long stale on purpose, so they outlive the flight that wanted
     * them. Flight 2 must be able to drop them WITHOUT dropping live people. */
    {
        au64 long_ttl = 12ull * 3600ull * 1000ull;   /* 12 h, as a route point */
        for (int i = 0; i < 5; i++) {
            char uid[16];
            snprintf(uid, sizeof uid, "route-%d", i);
            a_obj_ext_update_team(&OBJ, uid, strlen(uid), "b-m-p-s-p-i",
                                  "WP", 0, 35.0 + i * 0.001, -78.0,
                                  long_ttl, 1000);
        }
        CHECK_EQI(OBJ.ext_n, 6, "five route points plus the live contact");

        au32 gone = a_obj_ext_clear(&OBJ, A_CLEAR_MARKERS);
        CHECK_EQI(gone, 5, "clearing markers removes the route");
        CHECK_EQI(OBJ.ext_n, 1, "and leaves the live contact alone");

        const a_object *left = 0;
        for (au32 i = 0; i < a_obj_count(&OBJ); i++) {
            const a_object *c = a_obj_at(&OBJ, i);
            if (c && c->used) { left = c; break; }
        }
        CHECK(left && strcmp(left->label, "Fixture") == 0,
              "the person who is still transmitting is still on the map");

        /* And the whole-store clear, for a genuinely fresh start. */
        a_obj_ext_clear(&OBJ, A_CLEAR_ALL);
        CHECK_EQI(OBJ.ext_n, 0, "clearing everything leaves nothing");
    }

    return atest_report();
}
