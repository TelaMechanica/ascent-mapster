#include "ascent_tiles.h"
#include "ascent_sys.h"
#include "ascent_render.h"   /* a_cosd / a_sind: one trig table for the whole build */
#include "ascent_geo.h"      /* a_finite */

/* ========================================================================== *
 * Scheme math
 * ========================================================================== */

static int z_ok(int z){ return z >= A_TILE_ZMIN && z <= A_TILE_ZMAX; }

au64 a_tiles_nx(a_tile_scheme s, int z)
{
    if (!z_ok(z)) return 0;
    /* geodetic covers 360 deg of longitude with tiles 180/2^z wide, so it has
     * TWICE as many columns as rows. Mercator is square. This is the single
     * most important difference between the two layouts. */
    return (s == A_TS_GEODETIC) ? (1ull << (z + 1)) : (1ull << z);
}
au64 a_tiles_ny(a_tile_scheme s, int z)
{
    (void)s;
    if (!z_ok(z)) return 0;
    return 1ull << z;
}
double a_tiles_world_w(a_tile_scheme s, int z)
{
    au64 n = a_tiles_nx(s, z);
    return n ? (double)n * (double)A_TILE_PX : 0.0;
}
double a_tiles_world_h(a_tile_scheme s, int z)
{
    au64 n = a_tiles_ny(s, z);
    return n ? (double)n * (double)A_TILE_PX : 0.0;
}

/* natural log, no libm: ln(m * 2^e) = e*ln2 + ln(m), m in [1,2), atanh series */
static double a_ln(double v)
{
    if (!(v > 0.0) || !a_finite(v)) return 0.0;
    int e = 0;
    while (v >= 2.0) { v *= 0.5; e++; }
    while (v <  1.0) { v *= 2.0; e--; }
    double t = (v - 1.0) / (v + 1.0), t2 = t * t, term = t, sum = 0.0;
    for (int k = 1; k < 40; k += 2) { sum += term / (double)k; term *= t2; }
    return 2.0 * sum + (double)e * 0.69314718055994530942;
}

int a_tiles_ll_to_px(a_tile_scheme s, int z, double lat, double lon,
                     double *px, double *py)
{
    if (!z_ok(z) || !px || !py) return 0;
    if (!a_finite(lat) || !a_finite(lon)) return 0;
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) return 0;
    double W = a_tiles_world_w(s, z), H = a_tiles_world_h(s, z);
    if (W <= 0.0 || H <= 0.0) return 0;

    if (s == A_TS_GEODETIC) {
        /* Plate carree: both axes linear in degrees. */
        *px = (lon + 180.0) / 360.0 * W;
        *py = (90.0 - lat)  / 180.0 * H;
        return 1;
    }
    /* Web Mercator. Undefined at the poles, so clamp to the standard
     * +-85.0511287798 limit rather than producing an infinity. */
    double la = lat;
    if (la >  85.0511287798) la =  85.0511287798;
    if (la < -85.0511287798) la = -85.0511287798;
    double r = la * 0.017453292519943295;
    double sn = a_sind(la), cs = a_cosd(la);
    if (cs <= 1e-12) return 0;
    (void)r;
    /* ln(tan(lat) + sec(lat)) == asinh(tan(lat)) */
    double tn = sn / cs;
    double y  = a_ln(tn + 1.0 / cs);
    *px = (lon + 180.0) / 360.0 * W;
    *py = (1.0 - y / 3.14159265358979323846) * 0.5 * H;
    return 1;
}

/* Newton square root; the engine links -nostdlib and must not pull in libm. */
static double t_sqrt(double m)
{
    if (!(m > 0.0)) return 0.0;
    double r = m > 1.0 ? m : 1.0, prev = 0.0;
    for (int i = 0; i < 40 && r != prev; i++) { prev = r; r = 0.5 * (r + m / r); }
    return r;
}

/* sinh via a range-reduced exponential. */
static double a_sinh(double t)
{
    int neg = 0;
    double u = t;
    if (u < 0.0) { u = -u; neg = 1; }
    if (u > 80.0) u = 80.0;                 /* beyond this the map is at a pole */
    int halvings = 0;
    while (u > 0.5) { u *= 0.5; halvings++; }
    double e = 1.0, term = 1.0;
    for (int k = 1; k < 24; k++) { term *= u / (double)k; e += term; }
    while (halvings-- > 0) e *= e;
    double v = 0.5 * (e - 1.0 / e);
    return neg ? -v : v;
}

/* atan, accurate across the whole range.
 *
 * The naive alternating series is useless near |a| = 1: it converges like 1/k,
 * so even 60 terms leave about half a degree of error - which is exactly where
 * latitude 45 lands, and is how a 0.24-degree error was caught in test_tiles.
 * Two applications of the half-angle identity
 *     atan(a) = 2 * atan(a / (1 + sqrt(1 + a^2)))
 * pull the argument below tan(11.25 deg) = 0.199 before the series is used, at
 * which point 24 terms are far beyond double precision.
 */
static double a_atan(double a)
{
    int neg = 0, big = 0;
    if (a < 0.0) { a = -a; neg = 1; }
    if (!a_finite(a)) return neg ? -1.57079632679489661923 : 1.57079632679489661923;
    if (a > 1.0) { a = 1.0 / a; big = 1; }
    for (int i = 0; i < 2; i++) a = a / (1.0 + t_sqrt(1.0 + a * a));
    double s2 = a * a, term = a, out = 0.0;
    for (int k = 0; k < 24; k++) {
        out += ((k & 1) ? -1.0 : 1.0) * term / (double)(2 * k + 1);
        term *= s2;
    }
    out *= 4.0;                              /* undo the two halvings */
    if (big) out = 1.57079632679489661923 - out;
    return neg ? -out : out;
}

int a_tiles_px_to_ll(a_tile_scheme s, int z, double px, double py,
                     double *lat, double *lon)
{
    if (!z_ok(z) || !lat || !lon) return 0;
    if (!a_finite(px) || !a_finite(py)) return 0;
    double W = a_tiles_world_w(s, z), H = a_tiles_world_h(s, z);
    if (W <= 0.0 || H <= 0.0) return 0;

    /* Longitude wraps; latitude clamps. */
    double x = px;
    while (x <  0.0) x += W;
    while (x >= W)   x -= W;
    double y = py;
    if (y < 0.0) y = 0.0;
    if (y > H)   y = H;

    *lon = x / W * 360.0 - 180.0;
    if (s == A_TS_GEODETIC) { *lat = 90.0 - y / H * 180.0; return 1; }

    /* Mercator inverse: lat = atan(sinh(pi * (1 - 2y/H))) */
    double t = 3.14159265358979323846 * (1.0 - 2.0 * y / H);
    *lat = a_atan(a_sinh(t)) * 57.295779513082320876;
    return 1;
}


/* WGS84 degree lengths. Standard series, accurate to well under a metre over
 * the whole latitude range, and far more accurate than the map itself. */
static double m_per_deg_lon(double lat)
{
    return 111412.84 * a_cosd(lat) - 93.5 * a_cosd(3.0 * lat)
         + 0.118 * a_cosd(5.0 * lat);
}

double a_tiles_mpp(a_tile_scheme s, int z, double lat)
{
    double W = a_tiles_world_w(s, z);
    if (W <= 0.0) return 0.0;
    if (!a_finite(lat) || lat < -90.0 || lat > 90.0) return 0.0;
    /* Degrees of longitude per pixel, times ground metres per degree of
     * longitude at this latitude. For geodetic this is exact; for Mercator the
     * horizontal scale is the same expression because x is linear in lon. */
    (void)s;
    double deg_per_px = 360.0 / W;
    double m = deg_per_px * m_per_deg_lon(lat);
    return m > 0.0 ? m : 0.0;
}

int a_tiles_key_range(int z, au64 *lo, au64 *hi)
{
    if (!z_ok(z) || !lo || !hi) return 0;
    /* key = ((z << z) + x) << z) + y, x < 2^(z+1), y < 2^z.
     * The base term z*2^(2z) grows fast enough that zoom ranges never
     * overlap, which is what makes a single range probe per zoom sound. */
    au64 base = ((au64)z << z) << z;
    au64 xmax = (1ull << (z + 1)) - 1ull;
    au64 ymax = (1ull << z) - 1ull;
    *lo = base;
    *hi = base + (xmax << z) + ymax;
    return 1;
}

int a_tiles_key_split(au64 key, int z, au64 *x, au64 *y)
{
    au64 lo, hi;
    if (!a_tiles_key_range(z, &lo, &hi)) return 0;
    if (key < lo || key > hi) return 0;
    au64 r = key - lo;
    if (y) *y = r & ((1ull << z) - 1ull);
    if (x) *x = r >> z;
    return 1;
}

/* ========================================================================== *
 * Pager
 * ========================================================================== */

int a_tiles_init(a_tile_pager *p, a_sqlite *db, a_tile_scheme scheme,
                 a_tile_decode_fn decode, void *decode_user,
                 au32 nslots, au32 nneg)
{
    if (!p) return 0;
    a_memset(p, 0, sizeof(*p));
    if (nslots < A_TILE_SLOTS_MIN) nslots = A_TILE_SLOTS_MIN;
    if (nslots > A_TILE_SLOTS_MAX) nslots = A_TILE_SLOTS_MAX;
    if (nneg   < 64u)              nneg   = 64u;
    if (nneg   > 8192u)            nneg   = 8192u;

    p->db = db; p->scheme = scheme;
    p->decode = decode; p->decode_user = decode_user;
    p->zmin = -1; p->zmax = -1; p->zoom = -1; p->req_zoom = -1;
    p->loads_per_tick  = A_TILE_LOADS_DEF;
    p->commit_wait_max = 10;
    p->prefetch = 1;

    p->slots = (a_tile_slot*)malloc((ausize)nslots * sizeof(a_tile_slot));
    if (!p->slots) return 0;
    a_memset(p->slots, 0, (ausize)nslots * sizeof(a_tile_slot));

    /* Every slot owns its pixels for its whole life. Allocating up front means
     * the high-water memory mark is reached at init, not after an hour of
     * flight, and there is no allocation on the render path at all. */
    for (au32 i = 0; i < nslots; i++) {
        p->slots[i].px = (au32*)malloc((ausize)A_TILE_PX * A_TILE_PX * 4u);
        if (!p->slots[i].px) {
            for (au32 k = 0; k < i; k++) free(p->slots[k].px);
            free(p->slots); p->slots = ASCENT_NULL;
            return 0;
        }
    }
    p->nslots = nslots;

    /* One decode scratch buffer for the life of the pager (P2-B). */
    p->scratch = (au32*)malloc((ausize)A_TILE_PX * A_TILE_PX * 4u);
    if (!p->scratch) { a_tiles_free(p); return 0; }

    p->neg = (au64*)malloc((ausize)nneg * sizeof(au64));
    if (!p->neg) { a_tiles_free(p); return 0; }
    a_memset(p->neg, 0, (ausize)nneg * sizeof(au64));
    p->nneg = nneg;
    return 1;
}

void a_tiles_free(a_tile_pager *p)
{
    if (!p) return;
    if (p->slots) {
        for (au32 i = 0; i < p->nslots; i++) free(p->slots[i].px);
        free(p->slots);
    }
    if (p->neg) free(p->neg);
    if (p->scratch) free(p->scratch);
    p->slots = ASCENT_NULL; p->neg = ASCENT_NULL; p->scratch = ASCENT_NULL;
    p->nslots = 0; p->nneg = 0;
}

/* ---- negative cache ------------------------------------------------------ */
static int neg_has(const a_tile_pager *p, au64 key)
{
    for (au32 i = 0; i < p->neg_fill; i++) if (p->neg[i] == key) return 1;
    return 0;
}
static void neg_add(a_tile_pager *p, au64 key)
{
    if (!p->neg || p->nneg == 0) return;
    if (neg_has(p, key)) return;
    p->neg[p->neg_head] = key;
    p->neg_head = (p->neg_head + 1u) % p->nneg;
    if (p->neg_fill < p->nneg) p->neg_fill++;
    p->neg_inserts++;
}

/* ---- zoom discovery ------------------------------------------------------ */
au32 a_tiles_discover(a_tile_pager *p)
{
    if (!p) return 0;
    p->zmask = 0; p->zmin = -1; p->zmax = -1;
    if (!p->db) return 0;
    au32 n = 0;
    for (int z = A_TILE_ZMIN; z <= A_TILE_ZMAX; z++) {
        au64 lo, hi, first = 0;
        if (!a_tiles_key_range(z, &lo, &hi)) continue;
        if (a_sql_range_any(p->db, lo, hi, &first)) {
            p->zmask |= (1u << z);
            if (p->zmin < 0) p->zmin = z;
            p->zmax = z;
            n++;
        }
    }
    if (n) {
        /* Start at the most detailed level present, which is what the
         * hardware-proven build effectively showed (z15 was its only level). */
        p->zoom = p->zmax;
        p->req_zoom = p->zmax;
    }
    return n;
}

int a_tiles_clamp(a_tile_pager *p, int z)
{
    if (!p || p->zmin < 0 || p->zmax < 0) return z;
    if (z < p->zmin) { p->zoom_clamps++; return p->zmin; }
    if (z > p->zmax) { p->zoom_clamps++; return p->zmax; }
    /* Levels inside the range need not all exist (a tileset may hold 12,13,16).
     * Snap upward to the next level that does, then downward if there is none. */
    if (p->zmask & (1u << z)) return z;
    for (int u = z + 1; u <= p->zmax; u++) if (p->zmask & (1u << u)) { p->zoom_clamps++; return u; }
    for (int dn = z - 1; dn >= p->zmin; dn--) if (p->zmask & (1u << dn)) { p->zoom_clamps++; return dn; }
    return z;
}

void a_tiles_request_zoom(a_tile_pager *p, int z)
{
    if (!p || p->zmin < 0) return;
    int c = a_tiles_clamp(p, z);
    if (c == p->req_zoom) return;
    p->req_zoom = c;
    p->commit_waits = 0;
}

static int next_present(const a_tile_pager *p, int from, int dir)
{
    for (int z = from; z >= p->zmin && z <= p->zmax; z += dir)
        if (p->zmask & (1u << z)) return z;
    return -1;
}
void a_tiles_zoom_in(a_tile_pager *p)
{
    if (!p || p->zmin < 0) return;
    int n = next_present(p, p->req_zoom + 1, +1);
    if (n >= 0) a_tiles_request_zoom(p, n);
}
void a_tiles_zoom_out(a_tile_pager *p)
{
    if (!p || p->zmin < 0) return;
    int n = next_present(p, p->req_zoom - 1, -1);
    if (n >= 0) a_tiles_request_zoom(p, n);
}

/* ---- discrete bands ------------------------------------------------------ */
static const char *BANDN[A_ZOOM_BANDS] =
    { "REGION", "FAR", "MEDIUM", "NORMAL", "CLOSE", "DETAIL" };
const char *a_tiles_band_name(int band)
{
    if (band < 0 || band >= A_ZOOM_BANDS) return "?";
    return BANDN[band];
}

/* Bands are spread across the levels that actually exist. With fewer usable
 * levels than bands, several bands map to the same zoom rather than inventing
 * levels the database does not contain. */
int a_tiles_band_zoom(const a_tile_pager *p, int band)
{
    if (!p || p->zmin < 0 || p->zmax < 0) return 0;
    if (band < 0) band = 0;
    if (band >= A_ZOOM_BANDS) band = A_ZOOM_BANDS - 1;

    /* Collect present levels ascending. */
    int lv[A_TILE_ZMAX + 1]; int n = 0;
    for (int z = p->zmin; z <= p->zmax; z++)
        if (p->zmask & (1u << z)) lv[n++] = z;
    if (n == 0) return p->zmin;
    if (n == 1) return lv[0];
    /* band 0 (REGION) -> coarsest, band 5 (DETAIL) -> finest, evenly spread
     * with rounding so the endpoints are always exactly hit. */
    int idx = (band * (n - 1) + (A_ZOOM_BANDS - 1) / 2) / (A_ZOOM_BANDS - 1);
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    return lv[idx];
}

int a_tiles_zoom_band(const a_tile_pager *p)
{
    if (!p || p->zmin < 0) return A_BAND_NORMAL;
    int best = 0, bestd = 1 << 30;
    for (int b = 0; b < A_ZOOM_BANDS; b++) {
        int z = a_tiles_band_zoom(p, b);
        int d = z - p->zoom; if (d < 0) d = -d;
        if (d < bestd) { bestd = d; best = b; }
    }
    return best;
}

/* ---- cache --------------------------------------------------------------- */
static a_tile_slot *cache_find(a_tile_pager *p, au64 key)
{
    for (au32 i = 0; i < p->nslots; i++)
        if (p->slots[i].valid && p->slots[i].key == key) return &p->slots[i];
    return ASCENT_NULL;
}

/* Strictly deterministic: the first empty slot, otherwise the slot with the
 * smallest `used` stamp, ties broken by the lowest index. */
static a_tile_slot *cache_victim(a_tile_pager *p)
{
    au32 best = 0; au64 bu = (au64)~0ull; int found_empty = 0;
    for (au32 i = 0; i < p->nslots; i++) {
        if (!p->slots[i].valid) { best = i; found_empty = 1; break; }
        if (p->slots[i].used < bu) { bu = p->slots[i].used; best = i; }
    }
    if (!found_empty) p->evictions++;
    return &p->slots[best];
}

/* Load one tile into the cache. Returns the slot, or NULL when the database
 * does not hold it or the decode failed (both of which are remembered so the
 * next frame does not repeat the work). */
static a_tile_slot *tile_get(a_tile_pager *p, int z, au64 tx, au64 ty)
{
    au64 nx = a_tiles_nx(p->scheme, z), ny = a_tiles_ny(p->scheme, z);
    if (nx == 0 || ny == 0) return ASCENT_NULL;
    if (ty >= ny) return ASCENT_NULL;            /* no wrap across the poles */
    tx %= nx;                                    /* longitude wraps */

    au64 key = a_sql_tile_key(z, (int)tx, (int)ty);
    a_tile_slot *s = cache_find(p, key);
    if (s) { p->hits++; s->used = ++p->clock; return s; }
    if (neg_has(p, key)) { p->absent_hits++; return ASCENT_NULL; }
    p->misses++;

    if (!p->db || !p->decode) { neg_add(p, key); return ASCENT_NULL; }

    au8 *blob = ASCENT_NULL; au32 blen = 0;
    if (!a_sql_tile_blob(p->db, key, &blob, &blen) || !blob || blen == 0) {
        if (blob) free(blob);
        p->sql_absent++; neg_add(p, key);
        return ASCENT_NULL;
    }

    /* P2-B (found in the Phase 2 self-review): decode into a dedicated scratch
     * buffer, and only take a cache slot once the decode has SUCCEEDED.
     * Decoding straight into the victim evicted a perfectly good resident tile
     * before knowing whether the new one was usable, so a run of corrupt tiles
     * quietly emptied the cache of tiles that were still on screen. */
    au32 w = 0, h = 0;
    int ok = p->decode(p->decode_user, blob, blen, p->scratch,
                       A_TILE_PX * A_TILE_PX, &w, &h);
    free(blob);

    if (!ok || w == 0 || h == 0 || w > A_TILE_PX || h > A_TILE_PX) {
        /* A decoder that reports a size it cannot have produced is refused.
         * Nothing resident was disturbed. */
        p->decode_fail++; neg_add(p, key);
        return ASCENT_NULL;
    }

    a_tile_slot *v = cache_victim(p);
    for (au32 row = 0; row < h; row++)
        a_memcpy(v->px + (ausize)row * A_TILE_PX,
                 p->scratch + (ausize)row * A_TILE_PX, (ausize)w * 4);
    v->key = key; v->z = z; v->tx = tx; v->ty = ty;
    v->w = w; v->h = h; v->valid = 1; v->used = ++p->clock;
    p->loads++;
    return v;
}

/* ---- viewport geometry --------------------------------------------------- */
/* Top-left world pixel of a viewport of vw*vh centred on (lat,lon). */
static int view_origin(const a_tile_pager *p, int z, double lat, double lon,
                       au32 vw, au32 vh, double *ox, double *oy)
{
    double cx, cy;
    if (!a_tiles_ll_to_px(p->scheme, z, lat, lon, &cx, &cy)) return 0;
    *ox = cx - (double)vw * 0.5;
    *oy = cy - (double)vh * 0.5;
    return 1;
}

/* floor() for doubles without libm, valid over the range world pixels use. */
static as64 dfloor(double v)
{
    as64 i = (as64)v;
    return ((double)i > v) ? i - 1 : i;
}

void a_tiles_prepare(a_tile_pager *p, double lat, double lon, au32 vw, au32 vh)
{
    if (!p || p->zmin < 0) return;
    p->warms++;

    int target = (p->req_zoom >= 0) ? p->req_zoom : p->zoom;
    if (target < 0) return;
    au32 budget = p->loads_per_tick;

    double ox, oy;
    if (!view_origin(p, target, lat, lon, vw, vh, &ox, &oy)) return;

    as64 tx0 = dfloor(ox / (double)A_TILE_PX);
    as64 ty0 = dfloor(oy / (double)A_TILE_PX);
    as64 tx1 = dfloor((ox + (double)vw  - 1.0) / (double)A_TILE_PX);
    as64 ty1 = dfloor((oy + (double)vh - 1.0) / (double)A_TILE_PX);

    au64 ny = a_tiles_ny(p->scheme, target);
    au32 want = 0, have = 0;

    /* Pass 1: the tiles actually on screen. */
    for (as64 ty = ty0; ty <= ty1; ty++) {
        if (ty < 0 || (au64)ty >= ny) continue;
        for (as64 tx = tx0; tx <= tx1; tx++) {
            want++;
            au64 nx = a_tiles_nx(p->scheme, target);
            if (nx == 0) continue;
            au64 wx = (au64)((tx % (as64)nx + (as64)nx) % (as64)nx);
            au64 key = a_sql_tile_key(target, (int)wx, (int)ty);
            a_tile_slot *cs = cache_find(p, key);
            if (cs) {
                /* Touch it: a visible tile must never be the prefetch pass's
                 * eviction victim. Counted here because this fast path, not
                 * tile_get(), is where a warm viewport spends its lookups. */
                cs->used = ++p->clock;
                p->hits++; have++; continue;
            }
            if (neg_has(p, key)) { p->absent_hits++; have++; continue; }  /* settled */
            if (budget == 0) continue;                   /* unsettled this tick */
            budget--;
            tile_get(p, target, wx, (au64)ty);
            have++;   /* settled either way: loaded, or recorded as absent */
        }
    }

    /* Zoom commit: only switch the displayed level once the new one is fully
     * settled, so the operator never sees a half-loaded grid. Bounded, so a
     * level that can never be completed still becomes visible. */
    if (target != p->zoom) {
        if (have >= want || ++p->commit_waits >= p->commit_wait_max) {
            p->zoom = target;
            p->commit_waits = 0;
            p->zoom_commits++;
            /* P2-C (Phase 2 self-review): the negative cache is NOT cleared
             * here. Keys carry their zoom, so entries for the old level are
             * harmless, and dropping them made the first frames after every
             * zoom change re-query SQLite for tiles already known absent. */
        }
        return;   /* prefetch only around the level actually displayed */
    }

    /* Pass 2: one-tile border, strictly lower priority and only with budget
     * left over. Never blocks publication: it is the same bounded loop. */
    if (!p->prefetch || budget == 0) return;
    for (as64 ty = ty0 - 1; ty <= ty1 + 1 && budget; ty++) {
        if (ty < 0 || (au64)ty >= ny) continue;
        for (as64 tx = tx0 - 1; tx <= tx1 + 1 && budget; tx++) {
            if (ty >= ty0 && ty <= ty1 && tx >= tx0 && tx <= tx1) continue;
            au64 nx = a_tiles_nx(p->scheme, target);
            if (nx == 0) continue;
            au64 wx = (au64)((tx % (as64)nx + (as64)nx) % (as64)nx);
            au64 key = a_sql_tile_key(target, (int)wx, (int)ty);
            if (cache_find(p, key) || neg_has(p, key)) continue;
            budget--;
            tile_get(p, target, wx, (au64)ty);
        }
    }
}

void a_tiles_compose_view(a_tile_pager *p, double lat, double lon,
                          au32 *out, au32 vw, au32 vh, a_tile_compose *r)
{
    a_tile_compose z; a_memset(&z, 0, sizeof z);
    if (r) *r = z;
    if (!p || !out || vw == 0 || vh == 0) return;
    p->composes++;

    int zm = p->zoom;
    z.zoom_used = zm;

    double ox, oy;
    if (zm < 0 || !view_origin(p, zm, lat, lon, vw, vh, &ox, &oy)) {
        for (au32 i = 0; i < vw * vh; i++) out[i] = A_TILE_COL_ABSENT;
        z.px_absent = (au64)vw * vh;
        if (r) *r = z;
        return;
    }

    as64 tx0 = dfloor(ox / (double)A_TILE_PX);
    as64 ty0 = dfloor(oy / (double)A_TILE_PX);
    as64 tx1 = dfloor((ox + (double)vw  - 1.0) / (double)A_TILE_PX);
    as64 ty1 = dfloor((oy + (double)vh - 1.0) / (double)A_TILE_PX);

    /* Fill first, then overwrite with whatever tiles exist. That guarantees
     * every pixel is written exactly once even when the tile grid is ragged,
     * and is why a missing tile can never leave stale imagery on screen. */
    for (au32 i = 0; i < vw * vh; i++) out[i] = A_TILE_COL_ABSENT;

    au64 nx = a_tiles_nx(p->scheme, zm), ny = a_tiles_ny(p->scheme, zm);

    for (as64 ty = ty0; ty <= ty1; ty++) {
        for (as64 tx = tx0; tx <= tx1; tx++) {
            z.tiles_visible++;
            if (ty < 0 || (au64)ty >= ny || nx == 0) { z.tiles_absent++; continue; }
            au64 wx = (au64)((tx % (as64)nx + (as64)nx) % (as64)nx);
            au64 key = a_sql_tile_key(zm, (int)wx, (int)ty);
            a_tile_slot *s = cache_find(p, key);
            if (!s) { z.tiles_absent++; continue; }
            s->used = ++p->clock;
            z.tiles_hit++;

            /* Destination rectangle of this tile inside the viewport. */
            as64 dx0 = tx * (as64)A_TILE_PX - dfloor(ox);
            as64 dy0 = ty * (as64)A_TILE_PX - dfloor(oy);
            /* Sub-pixel: origin is a double; the fractional part is dropped
             * consistently for every tile so they stay aligned with each
             * other and with the object projection below. */
            for (au32 sy = 0; sy < s->h; sy++) {
                as64 dy = dy0 + (as64)sy;
                if (dy < 0 || dy >= (as64)vh) continue;
                for (au32 sx = 0; sx < s->w; sx++) {
                    as64 dx = dx0 + (as64)sx;
                    if (dx < 0 || dx >= (as64)vw) continue;
                    out[(au64)dy * vw + (au64)dx] = s->px[(au64)sy * A_TILE_PX + sx];
                    z.px_covered++;
                }
            }
        }
    }
    z.px_absent = (au64)vw * vh - z.px_covered;
    z.complete  = (z.tiles_absent == 0 && z.tiles_visible > 0);
    z.any_coverage = z.px_covered > 0;
    if (r) *r = z;
}

int a_tiles_proj_zoom(const a_tile_pager *p)
{
    /* P2-D (Phase 2 self-review): with an empty, missing or unreadable
     * tileset the committed zoom is -1, and world_to_screen used to refuse -
     * so CoT contacts and mission waypoints vanished along with the terrain.
     * They do not depend on terrain: a scale is all the projection needs.
     * Fall back to a fixed level so the tactical picture survives a map the
     * device does not have. The map itself still says NO MAP DATA HERE. */
    if (!p) return A_TILE_PROJ_FALLBACK_Z;
    if (p->zoom >= A_TILE_ZMIN && p->zoom <= A_TILE_ZMAX) return p->zoom;
    return A_TILE_PROJ_FALLBACK_Z;
}

int a_tiles_world_to_screen(const a_tile_pager *p, double clat, double clon,
                            double lat, double lon, au32 vw, au32 vh,
                            int *sx, int *sy)
{
    if (!p || !sx || !sy) return 0;
    int pz = a_tiles_proj_zoom(p);
    double cx, cy, wx, wy;
    if (!a_tiles_ll_to_px(p->scheme, pz, clat, clon, &cx, &cy)) return 0;
    if (!a_tiles_ll_to_px(p->scheme, pz, lat,  lon,  &wx, &wy)) return 0;

    /* Shortest way round in longitude, so an object just across the
     * antimeridian is drawn beside the aircraft rather than a world away. */
    double W = a_tiles_world_w(p->scheme, pz);
    double dx = wx - cx;
    if (W > 0.0) {
        while (dx >  W * 0.5) dx -= W;
        while (dx < -W * 0.5) dx += W;
    }
    double fx = (double)vw * 0.5 + dx;
    double fy = (double)vh * 0.5 + (wy - cy);
    if (!a_finite(fx) || !a_finite(fy)) return 0;
    /* Clamp into a bounded window: the renderer clips, but an absurd value
     * must not overflow the int conversion on the way there. */
    if (fx >  1.0e7) fx =  1.0e7;
    if (fx < -1.0e7) fx = -1.0e7;
    if (fy >  1.0e7) fy =  1.0e7;
    if (fy < -1.0e7) fy = -1.0e7;
    *sx = (int)dfloor(fx + 0.5);
    *sy = (int)dfloor(fy + 0.5);
    return 1;
}

/* ---- scale bar ----------------------------------------------------------- */
static const au32 NICE_M[] = {
    10u, 20u, 50u, 100u, 200u, 500u,
    1000u, 2000u, 5000u, 10000u, 20000u, 50000u, 100000u, 200000u, 500000u
};
#define NICE_N (sizeof NICE_M / sizeof NICE_M[0])

static void u32_str(au32 v, char *d, ausize cap)
{
    char t[12]; int k = 0;
    if (cap == 0) return;
    if (v == 0) t[k++] = '0';
    while (v && k < 11) { t[k++] = (char)('0' + v % 10u); v /= 10u; }
    ausize n = 0;
    while (k && n + 1 < cap) d[n++] = t[--k];
    d[n] = 0;
}

int a_tiles_scale_bar(const a_tile_pager *p, double lat, au32 max_px,
                      au32 *px, char *label, ausize label_cap)
{
    if (!p || !px || !label || label_cap < 8 || max_px < 16) return 0;
    if (p->zoom < A_TILE_ZMIN) return 0;      /* no tileset: no scale to claim */
    double mpp = a_tiles_mpp(p->scheme, p->zoom, lat);
    if (!(mpp > 0.0) || !a_finite(mpp)) return 0;

    /* Largest round distance whose bar fits in max_px. */
    int chosen = -1;
    for (int i = (int)NICE_N - 1; i >= 0; i--) {
        double w = (double)NICE_M[i] / mpp;
        if (w <= (double)max_px && w >= 16.0) { chosen = i; break; }
    }
    if (chosen < 0) return 0;

    double w = (double)NICE_M[chosen] / mpp;
    if (!(w >= 1.0) || w > 1.0e6) return 0;
    *px = (au32)(w + 0.5);
    if (*px == 0) return 0;

    au32 m = NICE_M[chosen];
    char num[16];
    if (m >= 1000u && (m % 1000u) == 0u) {
        u32_str(m / 1000u, num, sizeof num);
        ausize n = a_strlcpy(label, num, label_cap);
        (void)n;
        ausize l = a_strnlen(label, label_cap);
        if (l + 3 < label_cap) { label[l++] = ' '; label[l++] = 'k'; label[l++] = 'm'; label[l] = 0; }
    } else {
        u32_str(m, num, sizeof num);
        a_strlcpy(label, num, label_cap);
        ausize l = a_strnlen(label, label_cap);
        if (l + 2 < label_cap) { label[l++] = ' '; label[l++] = 'm'; label[l] = 0; }
    }
    return 1;
}
