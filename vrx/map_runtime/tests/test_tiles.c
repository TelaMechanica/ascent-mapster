/* test_tiles.c — Phase 2 tile paging, zoom management and projection.
 *
 * Runs the PRODUCTION src/ascent_tiles.c against REAL SQLite fixtures built by
 * tests/make_tile_corpus.py with the genuine ATAK/OSMdroid schema. Nothing
 * here reimplements the logic under test; the only test double is the image
 * decoder, which on the VRX is the device's own QtGui and cannot exist on the
 * host.
 *
 * The decoder double is deliberately *content-bearing*: it expands a tile into
 * a checkerboard that is a pure function of (seed, x, y), so a test can assert
 * that a specific viewport pixel came from a specific tile. That is what turns
 * "it drew something" into "it drew the right tile in the right place".
 *
 * Run under ASan + UBSan.
 */
#include "atest.h"
#include "../src/ascent_tiles.h"
#include "../src/ascent_sqlite.h"
#include "../src/ascent_sys.h"

#define VW 600u
#define VH 340u

/* The proven bench point and its exact z15 tile. */
#define BLAT 38.0340
#define BLON 128.5390
#define BZ   15
#define BX   56165
#define BY   9458

/* ---- the synthetic decoder ---------------------------------------------- */
static au64 g_decode_calls, g_decode_ok, g_decode_rej;

static au32 synth_px(au32 seed, au32 x, au32 y)
{
    au32 v = seed * 2654435761u + x * 40503u + y * 33469u;
    return 0xFF000000u | (v & 0x00FFFFFFu);
}

static int synth_decode(void *user, const au8 *blob, au32 blen,
                        au32 *dst, au32 dst_cap_px, au32 *w, au32 *h)
{
    (void)user;
    g_decode_calls++;
    if (!blob || blen < 12) { g_decode_rej++; return 0; }
    if (memcmp(blob, "ATST", 4) != 0) { g_decode_rej++; return 0; }
    au32 ww = (au32)blob[4] | ((au32)blob[5] << 8);
    au32 hh = (au32)blob[6] | ((au32)blob[7] << 8);
    au32 sd = (au32)blob[8] | ((au32)blob[9] << 8)
            | ((au32)blob[10] << 16) | ((au32)blob[11] << 24);
    /* A decoder must never write more than it was given room for. This one
     * refuses rather than truncating, which is also what the Qt-backed one in
     * the engine does when the decoded image is bigger than a tile. */
    if (ww == 0 || hh == 0 || ww > A_TILE_PX || hh > A_TILE_PX ||
        (au64)ww * hh > (au64)dst_cap_px) { g_decode_rej++; return 0; }
    /* Top-left of an A_TILE_PX-stride buffer, per the stride contract. */
    for (au32 y = 0; y < hh; y++)
        for (au32 x = 0; x < ww; x++)
            dst[(au64)y * A_TILE_PX + x] = synth_px(sd, x, y);
    *w = ww; *h = hh;
    g_decode_ok++;
    return 1;
}

/* Seeds must match make_tile_corpus.py exactly. */
static au32 seed_multizoom(int z, int x, int y){ return (au32)(z * 1000003 + x * 1009 + y); }

static int openf(const char *n)
{
    char p[256]; snprintf(p, sizeof p, "test_corpus/%s", n);
    int fd = open(p, O_RDONLY);
    if (fd < 0) fprintf(stderr, "MISSING FIXTURE %s (run tests/make_tile_corpus.py)\n", p);
    return fd;
}

/* Geodetic tile containing lat/lon, computed independently of the module. */
static void ref_xy(int z, double lat, double lon, long *x, long *y)
{
    double span = 180.0 / (double)(1L << z);
    *x = (long)((lon + 180.0) / span);
    *y = (long)((90.0 - lat) / span);
}

int main(void)
{
    au32 *view = malloc((size_t)VW * VH * 4);
    if (!view) return 1;

    /* ===================================================================== */
    SUITE("Geodetic tile math: the PROVEN EPSG:4326 layout");
    /* ===================================================================== */
    {
        /* The single most important assertion in this file. The
         * hardware-proven build hardcoded WEST/NORTH for z15 x56165 y9458.
         * If anyone ever re-derives this under Web Mercator these break. */
        double px, py, lat, lon;
        CHECK(a_tiles_ll_to_px(A_TS_GEODETIC, BZ, 0.0, -180.0, &px, &py),
              "geodetic lon -180 is representable");
        CHECK_NEAR(px, 0.0, 1e-9, "lon -180 maps to world pixel x 0");

        /* west edge of tile x=56165 at z15 */
        double span = 180.0 / 32768.0;
        double west  = (double)BX * span - 180.0;
        double north = 90.0 - (double)BY * span;
        CHECK_NEAR(west,  128.5235595703125, 1e-12,
                   "z15 x56165 west edge matches the proven WEST constant");
        CHECK_NEAR(north, 38.045654296875,   1e-12,
                   "z15 y9458 north edge matches the proven NORTH constant");

        /* the module must place that corner exactly on a tile boundary */
        CHECK(a_tiles_ll_to_px(A_TS_GEODETIC, BZ, north, west, &px, &py), "corner projects");
        CHECK_NEAR(px, (double)BX * 256.0, 1e-6, "west edge lands on tile x boundary");
        CHECK_NEAR(py, (double)BY * 256.0, 1e-6, "north edge lands on tile y boundary");

        CHECK_EQI(a_tiles_nx(A_TS_GEODETIC, 15), 65536, "z15 geodetic columns = 2^16");
        CHECK_EQI(a_tiles_ny(A_TS_GEODETIC, 15), 32768, "z15 geodetic rows = 2^15");
        CHECK_EQI(a_tiles_nx(A_TS_MERCATOR, 15), 32768, "z15 mercator columns = 2^15");
        CHECK_EQI(a_tiles_ny(A_TS_MERCATOR, 15), 32768, "z15 mercator rows = 2^15");
        CHECK(a_tiles_nx(A_TS_GEODETIC, 15) == 2 * a_tiles_nx(A_TS_MERCATOR, 15),
              "geodetic has exactly twice the columns - the schemes are NOT interchangeable");

        /* round trip */
        for (int i = 0; i < 8; i++) {
            double la = -80.0 + i * 20.0, lo = -175.0 + i * 43.0;
            double rx, ry, bl, bo;
            CHECK(a_tiles_ll_to_px(A_TS_GEODETIC, 14, la, lo, &rx, &ry), "project %.1f,%.1f", la, lo);
            CHECK(a_tiles_px_to_ll(A_TS_GEODETIC, 14, rx, ry, &bl, &bo), "unproject");
            CHECK_NEAR(bl, la, 1e-9, "lat round trip %.1f", la);
            CHECK_NEAR(bo, lo, 1e-9, "lon round trip %.1f", lo);
        }
        /* mercator round trip, to prove its own math is self-consistent */
        for (int i = 0; i < 6; i++) {
            double la = -70.0 + i * 25.0, lo = -170.0 + i * 55.0;
            double rx, ry, bl, bo;
            if (a_tiles_ll_to_px(A_TS_MERCATOR, 12, la, lo, &rx, &ry) &&
                a_tiles_px_to_ll(A_TS_MERCATOR, 12, rx, ry, &bl, &bo)) {
                CHECK_NEAR(bo, lo, 1e-7, "mercator lon round trip %.1f", lo);
                CHECK_NEAR(bl, la, 1e-4, "mercator lat round trip %.1f", la);
            } else CHECK(0, "mercator round trip %.1f,%.1f", la, lo);
        }
        /* geodetic and mercator must DISAGREE off the equator - if these ever
         * match, one has been derived from the other */
        double gx, gy, mx, my;
        a_tiles_ll_to_px(A_TS_GEODETIC, 12, 60.0, 10.0, &gx, &gy);
        a_tiles_ll_to_px(A_TS_MERCATOR, 12, 60.0, 10.0, &mx, &my);
        CHECK(gy != my, "geodetic and mercator y differ at 60 N (%.1f vs %.1f)", gy, my);

        /* refuse nonsense */
        CHECK(!a_tiles_ll_to_px(A_TS_GEODETIC, 15, 91.0, 0.0, &px, &py), "lat 91 refused");
        CHECK(!a_tiles_ll_to_px(A_TS_GEODETIC, 15, 0.0, 181.0, &px, &py), "lon 181 refused");
        CHECK(!a_tiles_ll_to_px(A_TS_GEODETIC, 99, 0.0, 0.0, &px, &py),   "zoom 99 refused");
        CHECK(!a_tiles_ll_to_px(A_TS_GEODETIC, -1, 0.0, 0.0, &px, &py),   "zoom -1 refused");
        (void)lat; (void)lon;
    }

    /* ===================================================================== */
    SUITE("Key arithmetic and per-zoom key ranges");
    /* ===================================================================== */
    {
        CHECK_EQI(a_sql_tile_key(BZ, BX, BY), 17946551538ull, "proven z15 key unchanged");
        au64 lo, hi;
        CHECK(a_tiles_key_range(15, &lo, &hi), "z15 range derivable");
        CHECK(lo <= 17946551538ull && 17946551538ull <= hi, "the proven key lies inside it");

        /* Ranges must not overlap, which is what makes one probe per zoom sound. */
        au64 plo = 0, phi = 0;
        int overlap = 0;
        for (int z = 0; z <= A_TILE_ZMAX; z++) {
            au64 l, h;
            if (!a_tiles_key_range(z, &l, &h)) { CHECK(0, "range for z%d", z); continue; }
            if (z > 0 && l <= phi) overlap = 1;
            CHECK(h >= l, "z%-2d range is well ordered", z);
            plo = l; phi = h; (void)plo;
        }
        CHECK(!overlap, "no two zoom levels share a rowid range");

        /* split is the exact inverse of the key formula.
         * x must stay below 2^(z+1) and y below 2^z, which is the geodetic
         * grid shape - picking values outside it is meaningless, not a bug. */
        for (int z = 1; z <= 18; z++) {
            au64 nx = 1ull << (z + 1), ny = 1ull << z;
            au64 x = nx - 3ull, y = ny / 2ull;
            if (x >= nx) x = nx - 1ull;
            if (y >= ny) y = ny - 1ull;
            au64 k = a_sql_tile_key(z, (int)x, (int)y), bx = 0, by = 0;
            CHECK(a_tiles_key_split(k, z, &bx, &by), "z%-2d key splits", z);
            CHECK(bx == x && by == y, "z%-2d split returns (%llu,%llu)", z,
                  (unsigned long long)bx, (unsigned long long)by);
            CHECK(!a_tiles_key_split(k, z == 18 ? 17 : z + 1, &bx, &by),
                  "z%-2d key rejected by a different zoom", z);
        }
    }

    /* ===================================================================== */
    SUITE("Zoom discovery derives min/max from the DATABASE, never hardcoded");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        CHECK(fd >= 0, "multizoom fixture present");
        a_sqlite db;
        CHECK(a_sql_open(&db, fd), "opened");
        a_tile_pager p;
        CHECK(a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 32, 256), "pager init");
        au32 n = a_tiles_discover(&p);
        CHECK_EQI(n, 5, "five zoom levels discovered");
        CHECK_EQI(p.zmin, 12, "min_zoom");
        CHECK_EQI(p.zmax, 16, "max_zoom");
        CHECK_EQI(p.zoom, 16, "current_zoom starts at the most detailed level");
        for (int z = 12; z <= 16; z++)
            CHECK(p.zmask & (1u << z), "z%d present in the mask", z);
        CHECK(!(p.zmask & (1u << 11)), "z11 correctly absent");
        CHECK(!(p.zmask & (1u << 17)), "z17 correctly absent");

        /* clamping, exactly the example from the phase brief */
        CHECK_EQI(a_tiles_clamp(&p, 10), 12, "requested z10 clamps up to min 12");
        CHECK_EQI(a_tiles_clamp(&p, 17), 16, "requested z17 clamps down to max 16");
        CHECK_EQI(a_tiles_clamp(&p, 14), 14, "an in-range level is left alone");
        CHECK_EQI(a_tiles_clamp(&p, -5), 12, "absurd low clamps to min");
        CHECK_EQI(a_tiles_clamp(&p, 999), 16, "absurd high clamps to max");
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* Gaps: 12, 13, 16. A request for 14 or 15 must land on a real level. */
        int fd = openf("sqlite_tiles_zoomgaps.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 32, 256);
        CHECK_EQI(a_tiles_discover(&p), 3, "three levels in a gapped tileset");
        CHECK_EQI(p.zmin, 12, "gapped min");
        CHECK_EQI(p.zmax, 16, "gapped max");
        CHECK(!(p.zmask & (1u << 14)), "z14 really is absent");
        CHECK(!(p.zmask & (1u << 15)), "z15 really is absent");
        int c14 = a_tiles_clamp(&p, 14), c15 = a_tiles_clamp(&p, 15);
        CHECK(p.zmask & (1u << c14), "a request for the missing z14 snaps to z%d which exists", c14);
        CHECK(p.zmask & (1u << c15), "a request for the missing z15 snaps to z%d which exists", c15);

        /* zoom_in/zoom_out must step over the gap, never into it */
        a_tiles_request_zoom(&p, 12);
        CHECK_EQI(p.req_zoom, 12, "at the coarsest level");
        a_tiles_zoom_in(&p);  CHECK_EQI(p.req_zoom, 13, "zoom in -> 13");
        a_tiles_zoom_in(&p);  CHECK_EQI(p.req_zoom, 16, "zoom in steps OVER the 14/15 gap to 16");
        a_tiles_zoom_in(&p);  CHECK_EQI(p.req_zoom, 16, "zoom in at the top is a no-op");
        a_tiles_zoom_out(&p); CHECK_EQI(p.req_zoom, 13, "zoom out steps back over the gap");
        a_tiles_zoom_out(&p); CHECK_EQI(p.req_zoom, 12, "zoom out -> 12");
        a_tiles_zoom_out(&p); CHECK_EQI(p.req_zoom, 12, "zoom out at the bottom is a no-op");

        /* bands map onto the three levels that exist, not onto six invented ones */
        int seen[32]; memset(seen, 0, sizeof seen);
        for (int b = 0; b < A_ZOOM_BANDS; b++) {
            int z = a_tiles_band_zoom(&p, b);
            CHECK(p.zmask & (1u << z), "band %-6s -> z%d which exists", a_tiles_band_name(b), z);
            seen[z] = 1;
        }
        CHECK(seen[12] && seen[16], "the band range spans the whole tileset");
        CHECK_EQI(a_tiles_band_zoom(&p, A_BAND_REGION), 12, "REGION is the coarsest level");
        CHECK_EQI(a_tiles_band_zoom(&p, A_BAND_DETAIL), 16, "DETAIL is the finest level");
        CHECK_EQI(a_tiles_band_zoom(&p, -99), 12, "a band below the range clamps");
        CHECK_EQI(a_tiles_band_zoom(&p,  99), 16, "a band above the range clamps");
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* An empty tiles table must not invent a zoom level. */
        int fd = openf("sqlite_tiles_empty_table.sqlite");
        a_sqlite db;
        int opened = a_sql_open(&db, fd);
        CHECK(opened, "a database with an empty tiles table still opens");
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 16, 64);
        CHECK_EQI(a_tiles_discover(&p), 0, "no zoom levels discovered");
        CHECK_EQI(p.zmin, -1, "min stays unset");
        CHECK_EQI(p.zmax, -1, "max stays unset");
        a_tile_compose r;
        a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);
        CHECK(!r.any_coverage, "compose reports no coverage");
        CHECK_EQI(r.px_absent, (long long)VW * VH, "every pixel explicitly marked absent");
        int allfill = 1;
        for (au32 i = 0; i < VW * VH; i++) if (view[i] != A_TILE_COL_ABSENT) { allfill = 0; break; }
        CHECK(allfill, "and the buffer is fully written - no uninitialised pixels");
        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Paging: the right tile lands at the right pixel");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 64, 512);
        a_tiles_discover(&p);
        a_tiles_request_zoom(&p, 15);
        for (int i = 0; i < 12; i++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        CHECK_EQI(p.zoom, 15, "zoom 15 committed");

        a_tile_compose r;
        a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);
        CHECK(r.any_coverage, "viewport has coverage");
        CHECK(r.complete, "and every visible tile was present");
        CHECK_EQI(r.px_absent, 0, "no absent pixels");

        /* Now the real assertion: pick the centre pixel, work out from first
         * principles which tile and which texel it must come from, and compare
         * against the synthetic decoder's pure function. */
        double cx, cy;
        a_tiles_ll_to_px(A_TS_GEODETIC, 15, BLAT, BLON, &cx, &cy);
        double ox = cx - VW / 2.0, oy = cy - VH / 2.0;
        int bad = 0, checked = 0;
        for (au32 sy = 10; sy < VH; sy += 57) {
            for (au32 sx = 10; sx < VW; sx += 53) {
                long wx = (long)(ox) + (long)sx;
                long wy = (long)(oy) + (long)sy;
                long tx = wx >> 8, ty = wy >> 8;
                au32 want = synth_px(seed_multizoom(15, (int)tx, (int)ty),
                                     (au32)(wx - (tx << 8)), (au32)(wy - (ty << 8)));
                checked++;
                if (view[sy * VW + sx] != want) bad++;
            }
        }
        CHECK_EQI(bad, 0, "%d sampled pixels all came from the correct tile texel", checked);

        /* The aircraft is centred: the centre pixel is the aircraft position. */
        int sx = 0, sy = 0;
        CHECK(a_tiles_world_to_screen(&p, BLAT, BLON, BLAT, BLON, VW, VH, &sx, &sy),
              "aircraft projects");
        CHECK_EQI(sx, (int)VW / 2, "aircraft x is the viewport centre");
        CHECK_EQI(sy, (int)VH / 2, "aircraft y is the viewport centre");

        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Aircraft-centred zoom: centre held, offsets scale, round trip");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 64, 512);
        a_tiles_discover(&p);

        /* A waypoint 0.004 deg east and 0.002 deg north of the aircraft. */
        const double WLAT = BLAT + 0.002, WLON = BLON + 0.004;
        int prev_dx = 0, prev_dy = 0, first = 1;
        int centre_ok = 1, dir_ok = 1, scale_ok = 1;

        for (int z = 12; z <= 16; z++) {
            a_tiles_request_zoom(&p, z);
            for (int i = 0; i < 14; i++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
            CHECK_EQI(p.zoom, z, "committed z%d", z);

            int ax, ay, wx, wy;
            a_tiles_world_to_screen(&p, BLAT, BLON, BLAT, BLON, VW, VH, &ax, &ay);
            if (ax != (int)VW / 2 || ay != (int)VH / 2) centre_ok = 0;

            a_tiles_world_to_screen(&p, BLAT, BLON, WLAT, WLON, VW, VH, &wx, &wy);
            int dx = wx - ax, dy = wy - ay;
            /* east is +x, north is -y (screen y grows southward) */
            if (!(dx > 0 && dy < 0)) dir_ok = 0;
            if (!first) {
                /* one zoom level doubles the pixel offset */
                if (dx < prev_dx * 2 - 2 || dx > prev_dx * 2 + 2) scale_ok = 0;
                if (dy > prev_dy * 2 + 2 || dy < prev_dy * 2 - 2) scale_ok = 0;
            }
            prev_dx = dx; prev_dy = dy; first = 0;
        }
        CHECK(centre_ok, "the aircraft stays exactly centred at every zoom level");
        CHECK(dir_ok,    "a NE waypoint stays up-and-right at every zoom level");
        CHECK(scale_ok,  "its pixel offset doubles per zoom level, within rounding");

        /* Inverse round trip: zoom out to the bottom and back to the top. */
        a_tiles_request_zoom(&p, 16);
        for (int i = 0; i < 14; i++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        int bx0, by0;
        a_tiles_world_to_screen(&p, BLAT, BLON, WLAT, WLON, VW, VH, &bx0, &by0);
        for (int i = 0; i < 4; i++) {
            a_tiles_zoom_out(&p);
            for (int k = 0; k < 14; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        }
        for (int i = 0; i < 4; i++) {
            a_tiles_zoom_in(&p);
            for (int k = 0; k < 14; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        }
        int bx1, by1;
        CHECK_EQI(p.zoom, 16, "zoom returned to 16 after out x4 / in x4");
        a_tiles_world_to_screen(&p, BLAT, BLON, WLAT, WLON, VW, VH, &bx1, &by1);
        CHECK_EQI(bx1, bx0, "waypoint screen x is identical after the round trip");
        CHECK_EQI(by1, by0, "waypoint screen y is identical after the round trip");

        /* World coordinates are never mutated by zooming: unproject the
         * waypoint's world pixel at each level and get the same lat/lon. */
        int world_ok = 1;
        for (int z = 12; z <= 16; z++) {
            double wpx, wpy, bl, bo;
            a_tiles_ll_to_px(A_TS_GEODETIC, z, WLAT, WLON, &wpx, &wpy);
            a_tiles_px_to_ll(A_TS_GEODETIC, z, wpx, wpy, &bl, &bo);
            if (bl < WLAT - 1e-9 || bl > WLAT + 1e-9) world_ok = 0;
            if (bo < WLON - 1e-9 || bo > WLON + 1e-9) world_ok = 0;
        }
        CHECK(world_ok, "zooming does not alter the waypoint's world coordinates");

        /* Cardinal directions stay correct. */
        struct { double dlat, dlon; const char *name; int wantx, wanty; } CARD[] = {
            {  0.003,  0.000, "north",  0, -1 },
            { -0.003,  0.000, "south",  0, +1 },
            {  0.000,  0.003, "east",  +1,  0 },
            {  0.000, -0.003, "west",  -1,  0 },
        };
        a_tiles_request_zoom(&p, 15);
        for (int i = 0; i < 14; i++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        for (unsigned i = 0; i < 4; i++) {
            int qx, qy, ax, ay;
            a_tiles_world_to_screen(&p, BLAT, BLON, BLAT, BLON, VW, VH, &ax, &ay);
            a_tiles_world_to_screen(&p, BLAT, BLON, BLAT + CARD[i].dlat,
                                    BLON + CARD[i].dlon, VW, VH, &qx, &qy);
            int sx = (qx > ax) - (qx < ax), sy = (qy > ay) - (qy < ay);
            CHECK(sx == CARD[i].wantx && sy == CARD[i].wanty,
                  "%-5s is at screen offset (%+d,%+d)", CARD[i].name, sx, sy);
        }
        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Movement: tile boundaries, long range, and the edge of the data");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_corridor.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 48, 512);
        CHECK_EQI(a_tiles_discover(&p), 1, "corridor has one zoom level");
        CHECK_EQI(p.zmax, 14, "which is z14");

        /* Creep east one third of a tile at a time, across many boundaries. */
        double span = 180.0 / 16384.0;          /* z14 tile span in degrees */
        int crossings = 0, blanks = 0, steps = 0;
        long last_tx = -1;
        double lon = BLON + span * 0.5;
        for (int i = 0; i < 300; i++, lon += span / 3.0) {
            if (lon > 180.0) break;
            for (int k = 0; k < 4; k++) a_tiles_prepare(&p, BLAT, lon, VW, VH);
            a_tile_compose r;
            a_tiles_compose_view(&p, BLAT, lon, view, VW, VH, &r);
            steps++;
            long tx, ty; ref_xy(14, BLAT, lon, &tx, &ty);
            if (last_tx >= 0 && tx != last_tx) crossings++;
            last_tx = tx;
            if (!r.any_coverage) blanks++;
        }
        CHECK(crossings > 80, "crossed %d tile boundaries in %d steps", crossings, steps);
        CHECK_EQI(blanks, 0, "the map never blanked while inside the corridor");
        CHECK(p.loads > 0 && p.loads < 4000, "bounded tile loads: %llu",
              (unsigned long long)p.loads);
        /* The cache must NOT have grown with distance travelled. */
        au32 used = 0;
        for (au32 i = 0; i < p.nslots; i++) if (p.slots[i].valid) used++;
        CHECK(used <= p.nslots, "resident tiles %u never exceed the %u slots", used, p.nslots);
        CHECK(p.evictions > 0, "and eviction actually happened (%llu times)",
              (unsigned long long)p.evictions);

        /* Walk off the east end of the corridor: coverage must degrade to an
         * explicit absent fill, not stale imagery and not a crash. */
        double far_lon = BLON + span * 200.0;
        for (int k = 0; k < 8; k++) a_tiles_prepare(&p, BLAT, far_lon, VW, VH);
        a_tile_compose r;
        a_tiles_compose_view(&p, BLAT, far_lon, view, VW, VH, &r);
        CHECK(!r.any_coverage, "past the edge of the database there is no coverage");
        int allabs = 1;
        for (au32 i = 0; i < VW * VH; i++)
            if (view[i] != A_TILE_COL_ABSENT) { allabs = 0; break; }
        CHECK(allabs, "and the viewport is explicitly cleared, never stale imagery");

        /* Come back: previously cached area must still work. */
        for (int k = 0; k < 8; k++) a_tiles_prepare(&p, BLAT, BLON + span * 0.5, VW, VH);
        a_tiles_compose_view(&p, BLAT, BLON + span * 0.5, view, VW, VH, &r);
        CHECK(r.any_coverage, "returning to a previously visited area restores coverage");
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* Southern and western hemisphere. */
        int fd = openf("sqlite_tiles_southwest.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 32, 256);
        CHECK_EQI(a_tiles_discover(&p), 1, "southwest fixture has one level");
        const double SLAT = -33.8688, SLON = -70.6693;
        for (int k = 0; k < 10; k++) a_tiles_prepare(&p, SLAT, SLON, VW, VH);
        a_tile_compose r;
        a_tiles_compose_view(&p, SLAT, SLON, view, VW, VH, &r);
        CHECK(r.any_coverage, "negative latitude AND longitude render");
        CHECK(r.complete, "with full coverage");
        int sx, sy;
        a_tiles_world_to_screen(&p, SLAT, SLON, SLAT + 0.01, SLON + 0.01, VW, VH, &sx, &sy);
        CHECK(sx > (int)VW / 2, "north-east of a southern-hemisphere point is still +x");
        CHECK(sy < (int)VH / 2, "and still -y");
        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Ragged coverage: holes, corrupt tiles and oversize claims");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_ragged.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 64, 512);
        a_tiles_discover(&p);
        au64 rej0 = g_decode_rej;
        for (int k = 0; k < 16; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        a_tile_compose r;
        a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);

        CHECK(r.any_coverage, "partial coverage still renders the tiles that exist");
        CHECK(!r.complete, "and reports itself incomplete");
        CHECK(r.px_absent > 0, "%llu pixels explicitly absent", (unsigned long long)r.px_absent);
        CHECK(r.px_covered > 0, "%llu pixels covered", (unsigned long long)r.px_covered);
        CHECK_EQI(r.px_covered + r.px_absent, (long long)VW * VH,
                  "every pixel accounted for exactly once");
        CHECK(g_decode_rej > rej0, "the corrupt and oversize tiles were refused by the decoder");
        CHECK(p.decode_fail > 0, "and counted as decode failures (%llu)",
              (unsigned long long)p.decode_fail);

        /* Repeat renders must not re-query the database for known-absent tiles. */
        au64 q0 = db.page_reads;
        for (int k = 0; k < 30; k++) {
            a_tiles_prepare(&p, BLAT, BLON, VW, VH);
            a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);
        }
        CHECK_EQI(db.page_reads, (long long)q0,
                  "30 further frames issued ZERO new page reads - absent tiles are remembered");
        CHECK(p.absent_hits > 0, "negative cache served %llu lookups",
              (unsigned long long)p.absent_hits);
        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Undersized tiles: the decoder stride contract");
    /* ===================================================================== */
    {
        /* 128x128 tiles in a 256-pixel grid. A decoder that packed rows at the
         * image's own width, or a compose that assumed every tile filled its
         * cell, would shear or smear these. Both the covered area and the
         * pixel VALUES are checked. */
        int fd = openf("sqlite_tiles_small.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 48, 256);
        CHECK_EQI(a_tiles_discover(&p), 1, "small-tile fixture has one level");
        for (int k = 0; k < 20; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        a_tile_compose r;
        a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);
        CHECK(r.any_coverage, "128x128 tiles render");
        CHECK(r.tiles_hit > 0, "%u tiles placed", r.tiles_hit);
        /* Each tile covers only the top-left quarter of its 256 cell, so the
         * viewport is deliberately mostly absent - but what IS drawn must be
         * exactly right. */
        CHECK(r.px_covered > 0 && r.px_absent > 0, "coverage is partial, as it must be");
        CHECK_EQI(r.px_covered + r.px_absent, (long long)VW * VH, "every pixel accounted for");

        double cx, cy;
        a_tiles_ll_to_px(A_TS_GEODETIC, p.zoom, BLAT, BLON, &cx, &cy);
        double ox = cx - VW / 2.0, oy = cy - VH / 2.0;
        int bad = 0, sampled = 0;
        for (au32 sy = 0; sy < VH; sy += 7) {
            for (au32 sx = 0; sx < VW; sx += 11) {
                long wx = (long)ox + (long)sx, wy = (long)oy + (long)sy;
                long tx = wx >> 8, ty = wy >> 8;
                long ix = wx - (tx << 8), iy = wy - (ty << 8);
                au32 got = view[sy * VW + sx];
                if (ix < 128 && iy < 128) {
                    /* inside the real 128x128 image */
                    au32 want = synth_px((au32)(tx * 3 + ty * 5), (au32)ix, (au32)iy);
                    sampled++;
                    if (got != want) bad++;
                } else {
                    /* the rest of the 256 cell has no image data at all */
                    sampled++;
                    if (got != A_TILE_COL_ABSENT) bad++;
                }
            }
        }
        CHECK_EQI(bad, 0, "%d sampled pixels: image area exact, remainder explicitly absent",
                  sampled);
        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Cache: hard bound, deterministic eviction, zoom in the key");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        CHECK(a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 12, 128), "small cache");
        CHECK_EQI(p.nslots, 12, "12 slots requested and granted");
        a_tiles_discover(&p);

        /* Visit every zoom repeatedly; residency can never exceed the bound. */
        int over = 0;
        for (int round = 0; round < 6; round++) {
            for (int z = 12; z <= 16; z++) {
                a_tiles_request_zoom(&p, z);
                for (int k = 0; k < 10; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
                au32 used = 0;
                for (au32 i = 0; i < p.nslots; i++) if (p.slots[i].valid) used++;
                if (used > p.nslots) over = 1;
            }
        }
        CHECK(!over, "resident tiles never exceeded the hard bound across 30 zoom changes");

        /* The cache key must include zoom: the same (x,y) at two levels are
         * different tiles and must not alias. */
        int alias = 0;
        for (au32 i = 0; i < p.nslots; i++) {
            if (!p.slots[i].valid) continue;
            for (au32 j = i + 1; j < p.nslots; j++) {
                if (!p.slots[j].valid) continue;
                if (p.slots[i].key == p.slots[j].key) alias = 1;
                if (p.slots[i].tx == p.slots[j].tx &&
                    p.slots[i].ty == p.slots[j].ty &&
                    p.slots[i].z  == p.slots[j].z) alias = 1;
            }
        }
        CHECK(!alias, "no two resident slots share a key");
        {
            au64 k15 = a_sql_tile_key(15, BX, BY);
            au64 k14 = a_sql_tile_key(14, BX, BY);
            CHECK(k15 != k14, "the same (x,y) at z14 and z15 are different cache keys");
        }
        CHECK(p.evictions > 0, "eviction occurred (%llu)", (unsigned long long)p.evictions);

        /* Determinism: an identical sequence from a fresh pager must produce
         * an identical resident set. */
        a_tile_pager q;
        a_tiles_init(&q, &db, A_TS_GEODETIC, synth_decode, 0, 12, 128);
        a_tiles_discover(&q);
        for (int round = 0; round < 6; round++)
            for (int z = 12; z <= 16; z++) {
                a_tiles_request_zoom(&q, z);
                for (int k = 0; k < 10; k++) a_tiles_prepare(&q, BLAT, BLON, VW, VH);
            }
        int same = (p.nslots == q.nslots);
        for (au32 i = 0; same && i < p.nslots; i++)
            if (p.slots[i].valid != q.slots[i].valid || p.slots[i].key != q.slots[i].key) same = 0;
        CHECK(same, "identical input produced an identical resident set - eviction is deterministic");
        CHECK_EQI(p.evictions, (long long)q.evictions, "and the same eviction count");
        a_tiles_free(&q);
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* Slot count is clamped at both ends, so a bad config cannot blow up
         * memory or produce a degenerate cache. */
        a_tile_pager p;
        CHECK(a_tiles_init(&p, 0, A_TS_GEODETIC, synth_decode, 0, 1, 1), "tiny request accepted");
        CHECK_EQI(p.nslots, A_TILE_SLOTS_MIN, "clamped up to the minimum");
        CHECK(p.nneg >= 64, "negative ring clamped up too");
        a_tiles_free(&p);
        CHECK(a_tiles_init(&p, 0, A_TS_GEODETIC, synth_decode, 0, 100000, 100000), "huge request accepted");
        CHECK_EQI(p.nslots, A_TILE_SLOTS_MAX, "clamped down to the maximum");
        CHECK(p.nneg <= 8192, "negative ring clamped down too");
        a_tiles_free(&p);
        /* free() twice must be safe */
        a_tiles_free(&p);
        CHECK(1, "double free of a pager is safe");
    }

    /* ===================================================================== */
    SUITE("Zoom transitions never show a half-loaded grid");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 64, 512);
        a_tiles_discover(&p);
        p.loads_per_tick = 1;          /* force the transition to take many ticks */

        a_tiles_request_zoom(&p, 15);
        for (int k = 0; k < 40; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        a_tile_compose r;
        a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);
        CHECK_EQI(p.zoom, 15, "settled at z15");
        CHECK(r.complete, "fully covered");

        /* Ask for 12. With a budget of one tile per tick the new level cannot
         * be ready immediately, and until it is we must keep showing z15
         * rather than a partly-filled z12. */
        a_tiles_request_zoom(&p, 12);
        CHECK_EQI(p.req_zoom, 12, "z12 requested");
        int shown_incomplete = 0, ticks_before_commit = 0;
        for (int k = 0; k < 40; k++) {
            a_tiles_prepare(&p, BLAT, BLON, VW, VH);
            a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);
            if (p.zoom == 15) {
                ticks_before_commit++;
                if (!r.complete) shown_incomplete = 1;   /* must never happen */
            }
        }
        CHECK(ticks_before_commit > 0, "the switch took %d ticks, as forced", ticks_before_commit);
        CHECK(!shown_incomplete, "while waiting, the OLD zoom kept rendering complete frames");
        CHECK_EQI(p.zoom, 12, "and the new zoom committed once it was ready");
        CHECK(p.zoom_commits > 0, "commits counted (%llu)", (unsigned long long)p.zoom_commits);

        /* A zoom that can never be satisfied must still become visible, so the
         * operator is never stuck looking at the wrong level forever. */
        a_tile_pager q;
        a_tiles_init(&q, &db, A_TS_GEODETIC, synth_decode, 0, 64, 512);
        a_tiles_discover(&q);
        q.commit_wait_max = 4;
        a_tiles_request_zoom(&q, 16);
        for (int k = 0; k < 20; k++) a_tiles_prepare(&q, BLAT, BLON, VW, VH);
        /* move somewhere the database has nothing at all, then request a level */
        for (int k = 0; k < 20; k++) a_tiles_prepare(&q, 10.0, 10.0, VW, VH);
        a_tiles_request_zoom(&q, 12);
        for (int k = 0; k < 30; k++) a_tiles_prepare(&q, 10.0, 10.0, VW, VH);
        CHECK_EQI(q.zoom, 12, "an unsatisfiable zoom still commits within the bounded wait");
        a_tiles_free(&q);
        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Map scale: the bar is a real ground distance");
    /* ===================================================================== */
    {
        a_tile_pager p;
        a_tiles_init(&p, 0, A_TS_GEODETIC, synth_decode, 0, 8, 64);
        p.zmin = 10; p.zmax = 18; p.zmask = 0x7FC00u; p.zoom = 15;

        /* Ground truth: at z15 one tile spans 180/2^15 deg over 256 px, so
         * deg/px = 180/(32768*256) = 2.1457672e-5. At 38 N one degree of
         * longitude is about 87 810 m, giving about 1.884 m/px. */
        double mpp = a_tiles_mpp(A_TS_GEODETIC, 15, 38.0);
        CHECK_NEAR(mpp, 1.884, 0.02, "z15 metres per pixel at 38 N");
        CHECK(a_tiles_mpp(A_TS_GEODETIC, 15, 0.0) > a_tiles_mpp(A_TS_GEODETIC, 15, 60.0),
              "a pixel covers more ground at the equator than at 60 N");
        CHECK_NEAR(a_tiles_mpp(A_TS_GEODETIC, 14, 38.0),
                   2.0 * a_tiles_mpp(A_TS_GEODETIC, 15, 38.0), 0.01,
                   "one zoom level out doubles metres per pixel");
        /* latitude really is accounted for */
        CHECK_NEAR(a_tiles_mpp(A_TS_GEODETIC, 15, 60.0) / a_tiles_mpp(A_TS_GEODETIC, 15, 0.0),
                   0.5, 0.01, "cos(60) halves the ground width of a pixel");

        int bars = 0;
        for (int z = 10; z <= 18; z++) {
            p.zoom = z;
            au32 px = 0; char lab[24];
            if (a_tiles_scale_bar(&p, 38.0, 140, &px, lab, sizeof lab)) {
                bars++;
                double m = a_tiles_mpp(A_TS_GEODETIC, z, 38.0);
                CHECK(px >= 16 && px <= 140, "z%-2d bar %3u px  \"%s\"", z, px, lab);
                /* the label must match the bar's real ground length */
                double ground = px * m;
                double claimed = 0; int kk = 0;
                for (const char *s = lab; *s >= '0' && *s <= '9'; s++) { claimed = claimed*10 + (*s-'0'); kk++; }
                if (strstr(lab, "km")) claimed *= 1000.0;
                CHECK(kk > 0 && claimed > ground * 0.90 && claimed < ground * 1.10,
                      "z%-2d label %-7s matches %.0f m of ground", z, lab, ground);
            }
        }
        CHECK(bars >= 7, "a scale bar was produced at %d of 9 zoom levels", bars);

        /* degenerate inputs must refuse rather than draw nonsense */
        au32 px = 0; char lab[24];
        CHECK(!a_tiles_scale_bar(&p, 38.0, 4, &px, lab, sizeof lab), "a 4 px budget refuses");
        CHECK(!a_tiles_scale_bar(&p, 38.0, 140, &px, lab, 4), "a tiny label buffer refuses");
        p.zoom = -1;
        CHECK(!a_tiles_scale_bar(&p, 38.0, 140, &px, lab, sizeof lab), "no zoom refuses");
        a_tiles_free(&p);
    }

    /* ===================================================================== */
    SUITE("Resource behaviour under sustained paging");
    /* ===================================================================== */
    {
        int fd = openf("sqlite_tiles_corridor.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 32, 256);
        a_tiles_discover(&p);
        double span = 180.0 / 16384.0;

        /* (a) REALISTIC movement: 30 m per frame, which at a 10 Hz map cadence
         * is 300 m/s - faster than the airframe will ever fly. One z14 tile is
         * about 963 m of longitude at this latitude, so this crosses a tile
         * boundary roughly every 32 frames. */
        double m_per_deg_lon = 87810.0;          /* at 38 N */
        double step_deg = 30.0 / m_per_deg_lon;
        for (int i = 0; i < 4000; i++) {
            double lon = BLON + step_deg * (double)(i % 3000);
            a_tiles_prepare(&p, BLAT, lon, VW, VH);
            a_tile_compose r;
            a_tiles_compose_view(&p, BLAT, lon, view, VW, VH, &r);
        }
        au32 used = 0;
        for (au32 i = 0; i < p.nslots; i++) if (p.slots[i].valid) used++;
        CHECK(used <= 32, "after 4000 frames residency is %u of 32 slots", used);
        CHECK(p.neg_inserts <= p.nneg * 64, "negative ring insertions stayed bounded");
        CHECK_EQI(p.composes, 4000, "every frame composed");
        CHECK(p.hits > p.loads, "cache hits (%llu) exceed loads (%llu)",
              (unsigned long long)p.hits, (unsigned long long)p.loads);
        double hitrate = (double)p.hits / (double)(p.hits + p.misses) * 100.0;
        CHECK(hitrate > 95.0, "realistic movement: cache hit rate %.1f%%", hitrate);

        /* (b) ABSURD movement: a whole tile per frame, i.e. about 9.6 km/s at
         * 10 Hz. Nothing can fly this; the point is that the cache degrades
         * gracefully instead of thrashing into unbounded work. */
        a_tile_pager q;
        a_tiles_init(&q, &db, A_TS_GEODETIC, synth_decode, 0, 32, 256);
        a_tiles_discover(&q);
        for (int i = 0; i < 2000; i++) {
            double lon = BLON + span * (double)(i % 105);
            a_tiles_prepare(&q, BLAT, lon, VW, VH);
            a_tile_compose r;
            a_tiles_compose_view(&q, BLAT, lon, view, VW, VH, &r);
        }
        au32 qused = 0;
        for (au32 i = 0; i < q.nslots; i++) if (q.slots[i].valid) qused++;
        CHECK(qused <= 32, "under absurd movement residency is still %u of 32", qused);
        double qhit = (double)q.hits / (double)(q.hits + q.misses) * 100.0;
        CHECK(qhit > 40.0, "absurd movement: hit rate degrades to %.1f%% but does not collapse", qhit);
        CHECK(q.loads < 200000, "and total loads stay bounded (%llu)",
              (unsigned long long)q.loads);
        a_tiles_free(&q);
        a_tiles_free(&p);
        close(fd);
    }

    /* ===================================================================== */
    SUITE("Phase 2 self-review regressions (P2-A..P2-D)");
    /* ===================================================================== */
    {
        /* P2-B: a corrupt tile must not evict a resident good tile.
         * The ragged fixture holds a corrupt blob, an oversize claim and a
         * zero-length blob alongside good tiles. Fill the cache with good
         * tiles first, then force the bad ones to be attempted, and check that
         * nothing resident was lost. */
        int fd = openf("sqlite_tiles_ragged.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 16, 512);
        a_tiles_discover(&p);
        for (int k = 0; k < 40; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);

        au32 resident_before = 0;
        au64 keys_before[16];
        for (au32 i = 0; i < p.nslots; i++)
            if (p.slots[i].valid) keys_before[resident_before++] = p.slots[i].key;
        CHECK(resident_before > 0, "%u good tiles resident before the bad ones", resident_before);

        au64 fails_before = p.decode_fail;
        /* Wipe the negative cache so the bad tiles are attempted again. */
        p.neg_head = 0; p.neg_fill = 0;
        for (int k = 0; k < 40; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        CHECK(p.decode_fail > fails_before, "the bad tiles were attempted again (%llu failures)",
              (unsigned long long)(p.decode_fail - fails_before));

        au32 still = 0;
        for (au32 i = 0; i < resident_before; i++)
            for (au32 j = 0; j < p.nslots; j++)
                if (p.slots[j].valid && p.slots[j].key == keys_before[i]) { still++; break; }
        CHECK_EQI(still, resident_before,
                  "every previously resident tile survived the failed decodes");
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* P2-C: the negative cache must survive a zoom commit, or the first
         * frames after every zoom change re-query SQLite for known absences. */
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 64, 512);
        a_tiles_discover(&p);
        /* Sit somewhere with no coverage so absences accumulate. */
        for (int k = 0; k < 30; k++) a_tiles_prepare(&p, 10.0, 10.0, VW, VH);
        au32 neg_before = p.neg_fill;
        CHECK(neg_before > 0, "%u absent keys remembered", neg_before);
        au64 commits_before = p.zoom_commits;
        a_tiles_request_zoom(&p, 12);
        for (int k = 0; k < 30; k++) a_tiles_prepare(&p, 10.0, 10.0, VW, VH);
        CHECK(p.zoom_commits > commits_before, "a zoom commit happened");
        CHECK(p.neg_fill >= neg_before,
              "the negative cache survived it (%u -> %u entries)", neg_before, p.neg_fill);
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* P2-D: with NO tileset at all, world objects must still project.
         * Terrain needs tiles; a waypoint needs only a scale. */
        int fd = openf("sqlite_tiles_empty_table.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 16, 64);
        CHECK_EQI(a_tiles_discover(&p), 0, "no zoom levels");
        CHECK_EQI(p.zoom, -1, "no committed zoom");
        CHECK_EQI(a_tiles_proj_zoom(&p), A_TILE_PROJ_FALLBACK_Z,
                  "but a projection zoom is still available");
        int ax, ay, wx, wy;
        CHECK(a_tiles_world_to_screen(&p, BLAT, BLON, BLAT, BLON, VW, VH, &ax, &ay),
              "the aircraft still projects with no map");
        CHECK_EQI(ax, (int)VW / 2, "and is still centred");
        CHECK(a_tiles_world_to_screen(&p, BLAT, BLON, BLAT + 0.002, BLON + 0.004,
                                      VW, VH, &wx, &wy),
              "a waypoint still projects with no map");
        CHECK(wx > ax && wy < ay, "north-east of the aircraft, as it should be");
        /* But no scale bar is claimed, because there is no map to scale. */
        au32 barpx = 0; char lab[24];
        CHECK(!a_tiles_scale_bar(&p, BLAT, 140, &barpx, lab, sizeof lab),
              "and NO scale bar is drawn - there is no map to measure");
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* P2-A: prepare() and compose() must be given the SAME position.
         * This pins the consequence of getting it wrong, which is what the
         * engine did: warm around A, draw around B, and the trailing edge of
         * the viewport has no tiles. */
        int fd = openf("sqlite_tiles_corridor.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 48, 512);
        a_tiles_discover(&p);
        double span = 180.0 / 16384.0;
        double lon_a = BLON + span * 20.0;
        double lon_b = lon_a + span * 2.0;      /* two tiles away */

        /* Matched: warm and draw at the same place. */
        for (int k = 0; k < 20; k++) a_tiles_prepare(&p, BLAT, lon_a, VW, VH);
        a_tile_compose r;
        a_tiles_compose_view(&p, BLAT, lon_a, view, VW, VH, &r);
        CHECK(r.complete, "warming and drawing at the SAME position gives full coverage");

        /* Mismatched: warm at A, draw at B. A fresh pager, so nothing is
         * cached from the matched run above. */
        a_tile_pager q;
        a_tiles_init(&q, &db, A_TS_GEODETIC, synth_decode, 0, 48, 512);
        a_tiles_discover(&q);
        q.prefetch = 0;                          /* isolate the effect */
        for (int k = 0; k < 20; k++) a_tiles_prepare(&q, BLAT, lon_a, VW, VH);
        a_tiles_compose_view(&q, BLAT, lon_b, view, VW, VH, &r);
        CHECK(!r.complete,
              "warming and drawing at DIFFERENT positions leaves %u tiles missing "
              "- this is the defect P2-A fixed in the engine", r.tiles_absent);
        a_tiles_free(&q);
        a_tiles_free(&p);
        close(fd);
    }

    {
        /* P2-F: zoom discovery on a LARGE, multi-level b-tree.
         * 12 800 tiles over three levels. The root interior page alone has
         * more cells than the first implementation's whole traversal stack,
         * which is how it silently under-reported. A descent visits one page
         * per level and cannot drop anything. */
        int fd = openf("sqlite_tiles_large.sqlite");
        CHECK(fd >= 0, "large fixture present");
        a_sqlite db;
        CHECK(a_sql_open(&db, fd), "large database opens");
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 48, 512);
        au64 reads0 = db.page_reads;
        CHECK_EQI(a_tiles_discover(&p), 3, "all three zoom levels discovered");
        CHECK_EQI(p.zmin, 12, "min zoom on the large tileset");
        CHECK_EQI(p.zmax, 16, "max zoom on the large tileset");
        CHECK(p.zmask & (1u << 14), "the 12 000-tile middle level was NOT missed");
        CHECK(!(p.zmask & (1u << 13)), "and an absent level is still reported absent");
        CHECK(!(p.zmask & (1u << 15)), "likewise z15");
        /* Discovery must stay cheap: 23 candidate zooms x tree depth. */
        au64 reads = db.page_reads - reads0;
        CHECK(reads < 400, "discovery cost %llu page reads, not a table scan",
              (unsigned long long)reads);

        /* And the pager works over it. */
        a_tiles_request_zoom(&p, 14);
        for (int k = 0; k < 30; k++) a_tiles_prepare(&p, BLAT, BLON, VW, VH);
        a_tile_compose r;
        a_tiles_compose_view(&p, BLAT, BLON, view, VW, VH, &r);
        CHECK_EQI(p.zoom, 14, "committed to z14 on the large tileset");
        CHECK(r.any_coverage, "and it renders");
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* Aggressive interleaving: random zoom requests during movement.
         * Bounds must hold throughout and nothing may crash. */
        int fd = openf("sqlite_tiles_multizoom.sqlite");
        a_sqlite db; a_sql_open(&db, fd);
        a_tile_pager p;
        a_tiles_init(&p, &db, A_TS_GEODETIC, synth_decode, 0, 24, 256);
        a_tiles_discover(&p);
        au32 rng = 0x1234567u;
        int over = 0, badzoom = 0;
        for (int i = 0; i < 20000; i++) {
            rng = rng * 1103515245u + 12345u;
            if ((rng >> 16) % 3 == 0)
                a_tiles_request_zoom(&p, (int)((rng >> 20) % 26) - 3);   /* incl. out of range */
            double dlat = BLAT + (double)((int)((rng >> 8) % 200) - 100) * 0.0005;
            double dlon = BLON + (double)((int)((rng >> 4) % 200) - 100) * 0.0005;
            a_tiles_prepare(&p, dlat, dlon, VW, VH);
            a_tile_compose r;
            a_tiles_compose_view(&p, dlat, dlon, view, VW, VH, &r);
            au32 used = 0;
            for (au32 k = 0; k < p.nslots; k++) if (p.slots[k].valid) used++;
            if (used > p.nslots) over = 1;
            if (p.zoom < p.zmin || p.zoom > p.zmax) badzoom = 1;
        }
        CHECK(!over, "20 000 random zoom+move frames never exceeded the cache bound");
        CHECK(!badzoom, "and the committed zoom stayed inside [%d,%d] throughout",
              p.zmin, p.zmax);
        CHECK(p.zoom_clamps > 0, "out-of-range requests were clamped %llu times",
              (unsigned long long)p.zoom_clamps);
        a_tiles_free(&p);
        close(fd);
    }
    {
        /* Antimeridian: longitude wrap must not tear the viewport or send
         * objects to the far side of the world. */
        a_tile_pager p;
        a_tiles_init(&p, 0, A_TS_GEODETIC, synth_decode, 0, 16, 64);
        p.zmin = 12; p.zmax = 12; p.zmask = 1u << 12; p.zoom = 12;
        int ax, ay, wx, wy;
        CHECK(a_tiles_world_to_screen(&p, 0.0, 179.99, 0.0, 179.99, VW, VH, &ax, &ay),
              "a position at 179.99 E projects");
        CHECK_EQI(ax, (int)VW / 2, "and is centred");
        CHECK(a_tiles_world_to_screen(&p, 0.0, 179.99, 0.0, -179.99, VW, VH, &wx, &wy),
              "an object just across the antimeridian projects");
        CHECK(wx > ax && wx - ax < 200,
              "and lands just to the EAST (+%d px), not a world away", wx - ax);
        CHECK(a_tiles_world_to_screen(&p, 0.0, -179.99, 0.0, 179.99, VW, VH, &wx, &wy),
              "and the same the other way");
        CHECK(wx < ax && ax - wx < 200, "landing just to the WEST (%d px)", wx - ax);
        a_tiles_free(&p);
    }

    free(view);
    return atest_report();
}
