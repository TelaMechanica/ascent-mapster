/* test_mapoverlay.c -- KMZ vector overlay parse + world-pass draw.
 *
 * Links the PRODUCTION modules (src/ascent_mapoverlay.c, src/ascent_tiles.c,
 * src/ascent_render.c). The only double is the synthetic tile decoder, copied
 * from test_tiles.c so the draw tests run against a real pager and the genuine
 * EPSG:4326 projection. Run under ASan + UBSan.
 */
#include "atest.h"
#include "../src/ascent_mapoverlay.h"
#include "../src/ascent_tiles.h"
#include "../src/ascent_sqlite.h"
#include "../src/ascent_sys.h"

#define VW 600u
#define VH 340u
#define BLAT 38.0340
#define BLON 128.5390

/* ---- synthetic decoder + fixture opener (from test_tiles.c) --------------- */
static au32 synth_px(au32 seed, au32 x, au32 y)
{ au32 v = seed*2654435761u + x*40503u + y*33469u; return 0xFF000000u | (v & 0x00FFFFFFu); }
static int synth_decode(void *user, const au8 *blob, au32 blen,
                        au32 *dst, au32 dst_cap_px, au32 *w, au32 *h)
{
    (void)user;
    if (!blob || blen < 12 || memcmp(blob, "ATST", 4) != 0) return 0;
    au32 ww = (au32)blob[4] | ((au32)blob[5] << 8);
    au32 hh = (au32)blob[6] | ((au32)blob[7] << 8);
    au32 sd = (au32)blob[8] | ((au32)blob[9]<<8) | ((au32)blob[10]<<16) | ((au32)blob[11]<<24);
    if (ww==0||hh==0||ww>A_TILE_PX||hh>A_TILE_PX||(au64)ww*hh>(au64)dst_cap_px) return 0;
    for (au32 y=0;y<hh;y++) for (au32 x=0;x<ww;x++) dst[(au64)y*A_TILE_PX+x]=synth_px(sd,x,y);
    *w=ww; *h=hh; return 1;
}
static int openf(const char *n)
{ char p[256]; snprintf(p,sizeof p,"test_corpus/%s",n); return open(p,O_RDONLY); }

static au64 nonzero(const au32 *v, au32 n){ au64 c=0; for(au32 i=0;i<n;i++) if(v[i]) c++; return c; }

int main(void)
{
    a_ovl_store S;

    SUITE("overlay parse: kinds, colour, counts");
    {
        au32 n = a_ovl_parse(&S,
            "# a zone and a route\n"
            "poly FF00AA33 - 2 38.10,128.50 38.11,128.51 38.12,128.49\n"
            "line FFFFFFFF - 1 38.0,128.5 38.1,128.6\n"
            "point FF0000FF - 3 38.05,128.55\n", 0);
        CHECK_EQI(n, 0, "len=0 parses nothing");

        const char *t =
            "# a zone and a route\n"
            "show 1\n"
            "poly FF00AA33 - 2 38.10,128.50 38.11,128.51 38.12,128.49\n"
            "line FFFFFFFF - 1 38.0,128.5 38.1,128.6\n"
            "point FF0000FF - 3 38.05,128.55\n";
        n = a_ovl_parse(&S, t, strlen(t));
        CHECK_EQI(n, 3, "three features parsed");
        CHECK_EQI(S.show, 1, "visible");
        CHECK_EQI(S.feat[0].kind, A_OVL_POLYGON, "first is a polygon");
        CHECK_EQI(S.feat[0].count, 3, "polygon has 3 vertices");
        CHECK_EQI((long long)S.feat[0].color, 0xFF00AA33LL, "polygon colour AARRGGBB");
        CHECK_EQI(S.feat[0].width, 2, "polygon width");
        CHECK_EQI(S.feat[1].kind, A_OVL_LINE, "second is a line");
        CHECK_EQI(S.feat[1].count, 2, "line has 2 vertices");
        CHECK_EQI(S.feat[2].kind, A_OVL_POINT, "third is a point");
        CHECK_EQI(S.feat[2].count, 1, "point has 1 vertex");
        CHECK_NEAR(S.pts[S.feat[2].first].lat, 38.05, 1e-9, "point lat");
        CHECK_NEAR(S.pts[S.feat[2].first].lon, 128.55, 1e-9, "point lon");
    }

    SUITE("overlay parse: fill, show toggle, malformed survival");
    {
        const char *t =
            "show 0\n"
            "poly FFFFFFFF 8000FF00 1 38.0,128.5 38.1,128.5 38.1,128.6\n";
        au32 n = a_ovl_parse(&S, t, strlen(t));
        CHECK_EQI(n, 1, "one polygon");
        CHECK_EQI(S.show, 0, "show 0 hides the layer");
        CHECK_EQI((long long)S.feat[0].fill, 0x8000FF00LL, "fill colour carried");

        const char *bad =
            "garbage line that is not a directive\n"
            "poly ZZZZZZZZ - 1 38,128 39,128\n"            /* bad colour -> dropped */
            "poly FF00FF00 - 1 nope notacoord\n"           /* no valid coords -> dropped */
            "poly FF00FF00 - 1 38.0,128.5\n"               /* <2 verts for a poly -> dropped */
            "line FF112233 - 2 38.0,128.5 38.1,128.6\n"    /* the one good feature */
            "point 1234\n";                                /* truncated -> dropped */
        n = a_ovl_parse(&S, bad, strlen(bad));
        CHECK_EQI(n, 1, "only the one well-formed feature survives the junk");
        CHECK_EQI((long long)S.feat[0].color, 0xFF112233LL, "and it is the right one");
        CHECK_EQI(S.show, 1, "show defaults back to 1 on a fresh parse");

        /* out-of-range coordinate is skipped, not stored */
        const char *oob = "line FF000000 - 2 99.0,128.5 38.0,128.5 38.1,128.6\n";
        n = a_ovl_parse(&S, oob, strlen(oob));
        CHECK_EQI(n, 1, "line parses");
        CHECK_EQI(S.feat[0].count, 2, "the 99-degree vertex was dropped, 2 remain");
    }

    SUITE("overlay parse: caps hold");
    {
        /* 70 point features -> capped at A_OVL_MAX_FEATURES */
        char big[8192]; ausize k=0;
        for (int i=0;i<70;i++) k += (ausize)snprintf(big+k, sizeof big-k,
            "point FF0000FF - 1 38.0,128.5\n");
        au32 n = a_ovl_parse(&S, big, k);
        CHECK_EQI(n, (long long)A_OVL_MAX_FEATURES, "feature count capped");

        /* one polygon with far more vertices than A_OVL_MAX_PTS */
        static char huge[200000]; ausize h=0;
        h += (ausize)snprintf(huge+h, sizeof huge-h, "poly FF00FF00 - 1");
        for (int i=0;i<3000;i++) h += (ausize)snprintf(huge+h, sizeof huge-h, " 38.0,128.5");
        huge[h++]='\n';
        n = a_ovl_parse(&S, huge, h);
        CHECK(S.npts <= A_OVL_MAX_PTS, "total vertices capped at %u (got %u)",
              (unsigned)A_OVL_MAX_PTS, (unsigned)S.npts);
    }

    SUITE("overlay draw: renders when visible, gated by show, projects on screen");
    {
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        CHECK(fd >= 0, "multizoom fixture present");
        a_sqlite db; CHECK(a_sql_open(&db, fd), "db opened");
        a_tile_pager p;
        CHECK(a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 64, 512), "pager init");
        a_tiles_discover(&p);
        a_tiles_request_zoom(&p, 15);
        for (int i=0;i<12;i++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);

        au32 *view = calloc((size_t)VW*VH, 4);
        CHECK(view != 0, "view allocated");
        a_canvas cv = { view, VW, VH };

        /* a small box around the view centre, so every vertex projects on screen */
        const char *box =
            "poly FF00FFAA - 3 38.0330,128.5380 38.0330,128.5400 "
            "38.0350,128.5400 38.0350,128.5380\n";
        au32 n = a_ovl_parse(&S, box, strlen(box));
        CHECK_EQI(n, 1, "box polygon parsed");

        a_ovl_draw(&S, &cv, &p, BLAT, BLON, VW, VH);
        au64 drawn = nonzero(view, VW*VH);
        CHECK(drawn > 0, "visible polygon drew pixels (%llu)", (unsigned long long)drawn);

        /* those pixels sit where the geometry projects: a known vertex maps into
         * the frame and has colour near it */
        int sx, sy;
        CHECK(a_tiles_world_to_screen(&p, BLAT, BLON, 38.0330, 128.5380, VW, VH, &sx, &sy),
              "a vertex projects");
        CHECK(sx > 0 && sx < (int)VW && sy > 0 && sy < (int)VH,
              "the vertex lands inside the frame (%d,%d)", sx, sy);
        au64 near = 0;
        for (int dy=-6; dy<=6; dy++) for (int dx=-6; dx<=6; dx++) {
            int x=sx+dx, y=sy+dy;
            if (x>=0 && x<(int)VW && y>=0 && y<(int)VH && view[(au32)y*VW+(au32)x]) near++;
        }
        CHECK(near > 0, "overlay drew near the projected vertex (%llu px)", (unsigned long long)near);

        /* hidden -> nothing */
        for (au32 i=0;i<VW*VH;i++) view[i]=0;
        S.show = 0;
        a_ovl_draw(&S, &cv, &p, BLAT, BLON, VW, VH);
        CHECK_EQI((long long)nonzero(view, VW*VH), 0, "show=0 draws nothing");

        free(view);
        a_tiles_free(&p);
    }

    return atest_report();
}
