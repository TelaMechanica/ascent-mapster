/* ascent_tiles.h — dynamic tile paging, zoom management and viewport
 * composition.
 *
 * Phase 2 replaces the fixed 6x4-tile mosaic (a ~2.9 x 2.4 km window, red-team
 * P1-6 / F-MAP-1) with demand paging out of the tile database, so the aircraft
 * can travel the full extent the database covers.
 *
 * ============================================================================
 * TILE SCHEME: TWO DISTINCT COORDINATE SYSTEMS, NEVER INFERRED FROM EACH OTHER
 * ============================================================================
 *
 * The hardware-proven database is an ATAK / OSMdroid store, which is
 * **EPSG:4326 geodetic (plate carree)**, NOT the slippy-map Web Mercator that
 * ordinary MBTiles use. The two disagree about both the tile grid shape and
 * the latitude mapping, and confusing them puts the aircraft in the wrong
 * place. They are therefore separate enum values with separate math, and
 * `A_TS_GEODETIC` is the only one the engine wires up.
 *
 *   A_TS_GEODETIC (EPSG:4326, ATAK/OSMdroid) - PROVEN LAYOUT
 *     grid at zoom z : 2^(z+1) columns x 2^z rows
 *     tile span      : 180 / 2^z degrees on BOTH axes
 *     lon -> x       : (lon + 180) / (180 / 2^z)
 *     lat -> y       : (90 - lat)  / (180 / 2^z)
 *     latitude is linear; there is no Mercator stretch.
 *
 *   A_TS_MERCATOR (EPSG:3857, standard MBTiles/XYZ) - IMPLEMENTED, NOT WIRED
 *     grid at zoom z : 2^z x 2^z
 *     lon -> x       : (lon + 180) / 360 * 2^z
 *     lat -> y       : (1 - ln(tan(lat) + sec(lat)) / pi) / 2 * 2^z
 *     Provided so a future generic-MBTiles path has correct math to call, and
 *     so the difference is expressed in code rather than in prose. Selecting
 *     it is an explicit caller decision. NOTHING in this module infers the
 *     scheme from the file: there is no heuristic, and there is no default
 *     other than geodetic.
 *
 * The verification of the geodetic constants is in the existing engine: at
 * zoom 15, x=56165 gives exactly 128.5235595703125 E and y=9458 gives exactly
 * 38.045654296875 N, which are the WEST/NORTH constants the hardware-proven
 * build used. test_tiles.c asserts that identity so the proven window can
 * never be silently re-derived under Mercator assumptions.
 *
 * ============================================================================
 * MEMORY IS BOUNDED BY CONSTRUCTION
 * ============================================================================
 *
 * The cache is a fixed slot array sized at init and never grown. Every decoded
 * tile is A_TILE_PX * A_TILE_PX * 4 bytes = 256 KiB, so the cache footprint is
 * exactly nslots * 256 KiB and does NOT scale with the size of the database or
 * the distance travelled. See RESOURCE_LIMITS.md.
 *
 * A separate, also fixed, negative ring remembers keys the database does not
 * contain, so a flight over an area with no coverage does not re-query SQLite
 * for the same absent tiles on every single frame.
 *
 * ============================================================================
 * DECODE IS INJECTED
 * ============================================================================
 *
 * This module never decodes an image. On the VRX the engine hands it a
 * decoder backed by the device's own QtGui (the hardware-proven JPEG path);
 * the host tests hand it a synthetic decoder. That is what lets the paging,
 * cache, projection and clamping logic be tested under ASan on the host while
 * the actual decode stays exactly where it was proven.
 */
#ifndef ASCENT_TILES_H
#define ASCENT_TILES_H
#include "ascent_types.h"
#include "ascent_sqlite.h"

#define A_TILE_PX        256u        /* nominal tile edge                     */
#define A_TILE_PX_MAX    512u        /* a decoded tile larger than this is refused */
#define A_TILE_ZMIN      0
#define A_TILE_ZMAX      22          /* z*2^(2z) must stay inside 64 bits      */
#define A_TILE_SLOTS_MIN 8u
#define A_TILE_SLOTS_MAX 256u        /* hard cap: 256 * 256 KiB = 64 MiB       */
#define A_TILE_SLOTS_DEF 48u         /* 12 MiB - see TILE_PAGING_ARCHITECTURE.md */
#define A_TILE_NEG_DEF   512u        /* absent-key ring entries (8 B each)     */
#define A_TILE_LOADS_DEF 6u          /* SQLite+decode operations per prepare() */
/* Zoom used to project world objects when the tileset supplies none, so that
 * contacts and waypoints survive a missing map (P2-D). */
#define A_TILE_PROJ_FALLBACK_Z 15

/* Colour written where the database has no tile. Deliberately distinct from
 * the tile-decode-failure colour so the bench can tell them apart. */
#define A_TILE_COL_ABSENT 0xFF101010u
#define A_TILE_COL_BAD    0xFF2A1010u

typedef enum { A_TS_GEODETIC = 0, A_TS_MERCATOR = 1 } a_tile_scheme;

/* ---- pure scheme math (no I/O, no allocation) --------------------------- */
au64   a_tiles_nx(a_tile_scheme s, int z);          /* columns at zoom z      */
au64   a_tiles_ny(a_tile_scheme s, int z);          /* rows at zoom z         */
double a_tiles_world_w(a_tile_scheme s, int z);     /* world width in pixels  */
double a_tiles_world_h(a_tile_scheme s, int z);
/* lat/lon -> world pixel. Returns 0 (and leaves outputs untouched) for a
 * non-finite or out-of-range input, or an unsupported zoom. */
int    a_tiles_ll_to_px(a_tile_scheme s, int z, double lat, double lon,
                        double *px, double *py);
/* world pixel -> lat/lon. x wraps in longitude; y is clamped to the poles. */
int    a_tiles_px_to_ll(a_tile_scheme s, int z, double px, double py,
                        double *lat, double *lon);
/* Ground metres per horizontal pixel at this latitude. WGS84 ellipsoidal
 * degree lengths; see MAP SCALE in TILE_PAGING_ARCHITECTURE.md. */
double a_tiles_mpp(a_tile_scheme s, int z, double lat);
/* Inclusive rowid range occupied by an entire zoom level in the OSMdroid key
 * layout. Returns 0 if z is out of range. */
int    a_tiles_key_range(int z, au64 *lo, au64 *hi);
/* Decompose an OSMdroid key. Returns 0 if it does not belong to zoom z. */
int    a_tiles_key_split(au64 key, int z, au64 *x, au64 *y);

/* ---- decoder injection --------------------------------------------------- */
/* Decode `blob` into `dst`.
 *
 * STRIDE CONTRACT: `dst` is an A_TILE_PX x A_TILE_PX RGBA8888 buffer
 * (dst_cap_px pixels). The decoded image goes in its TOP-LEFT corner at a row
 * stride of A_TILE_PX pixels - NOT at a stride of the image's own width. The
 * composition step reads slots at that fixed stride, so a decoder that packs
 * rows tightly would shear any tile narrower than A_TILE_PX.
 *
 * Must set *w and *h to what it actually produced, both <= A_TILE_PX, and must
 * never write outside the buffer. Return 1 on success, 0 on failure. */
typedef int (*a_tile_decode_fn)(void *user, const au8 *blob, au32 blen,
                                au32 *dst, au32 dst_cap_px, au32 *w, au32 *h);

/* ---- cache slot ---------------------------------------------------------- */
typedef struct {
    au64  key;
    int   z;
    au64  tx, ty;
    au32 *px;          /* A_TILE_PX*A_TILE_PX pixels, owned, never realloc'd  */
    au32  w, h;        /* what the decoder actually produced                  */
    au64  used;        /* LRU stamp                                           */
    int   valid;
} a_tile_slot;

/* ---- compose result ------------------------------------------------------ */
typedef struct {
    int  zoom_used;
    au32 tiles_visible, tiles_hit, tiles_loaded, tiles_absent, tiles_bad;
    au64 px_covered, px_absent;
    int  complete;          /* every visible tile was present and decoded     */
    int  any_coverage;      /* at least one pixel came from a real tile       */
} a_tile_compose;

/* ---- pager --------------------------------------------------------------- */
typedef struct {
    a_sqlite        *db;
    a_tile_scheme    scheme;
    a_tile_decode_fn decode;
    void            *decode_user;

    a_tile_slot *slots;
    au32         nslots;
    au64         clock;

    au32 *scratch;          /* one decode buffer; a failed decode must not
                             * disturb a resident tile (P2-B)                 */
    au64 *neg;              /* bounded ring of keys known to be absent        */
    au32  nneg, neg_head, neg_fill;

    /* zoom availability, derived from the database - never hardcoded */
    au32 zmask;             /* bit z set when zoom z holds at least one tile  */
    int  zmin, zmax;        /* -1 / -1 when the tileset is empty              */
    int  zoom;              /* committed zoom: what compose() will draw       */
    int  req_zoom;          /* requested zoom: what prepare() is warming      */
    au32 commit_waits;      /* prepare() calls spent waiting to commit        */
    au32 commit_wait_max;   /* after this many, commit anyway                 */

    au32 loads_per_tick;
    int  prefetch;          /* 1 = warm a one-tile border when budget remains */

    /* instrumentation (see PERFORMANCE in TILE_PAGING_ARCHITECTURE.md) */
    au64 hits, misses, loads, evictions, absent_hits, decode_fail, sql_absent;
    au64 composes, warms, zoom_commits, zoom_clamps, neg_inserts;
} a_tile_pager;

/* nslots is clamped into [A_TILE_SLOTS_MIN, A_TILE_SLOTS_MAX]. Returns 1 on
 * success. On failure nothing is allocated. */
int  a_tiles_init(a_tile_pager *p, a_sqlite *db, a_tile_scheme scheme,
                  a_tile_decode_fn decode, void *decode_user,
                  au32 nslots, au32 nneg);
void a_tiles_free(a_tile_pager *p);

/* Probe the database for which zoom levels actually contain tiles and set
 * zmask/zmin/zmax. One bounded b-tree range probe per candidate zoom, so it is
 * O(zooms * log n) page reads and never a table scan. Returns the number of
 * zoom levels found. Safe on a malformed database: it reports zero. */
au32 a_tiles_discover(a_tile_pager *p);

/* Clamp a requested zoom into what the tileset actually holds. Returns the
 * clamped value; returns `z` unchanged when no zoom is available at all. */
int  a_tiles_clamp(a_tile_pager *p, int z);

/* Request a zoom. The value is clamped; the change is not visible until a
 * prepare()/compose() pair commits it (see ZOOM TRANSITIONS in the doc). */
void a_tiles_request_zoom(a_tile_pager *p, int z);
void a_tiles_zoom_in(a_tile_pager *p);
void a_tiles_zoom_out(a_tile_pager *p);

/* ---- discrete user zoom bands -------------------------------------------- */
/* Bands are mapped onto whatever the tileset actually holds, so a database
 * with three usable levels yields three distinct bands rather than six. */
#define A_ZOOM_BANDS 6
typedef enum {
    A_BAND_REGION = 0, A_BAND_FAR, A_BAND_MEDIUM,
    A_BAND_NORMAL, A_BAND_CLOSE, A_BAND_DETAIL
} a_zoom_band;
/* Zoom level for a band, given the tileset's min/max. Always in range. */
int  a_tiles_band_zoom(const a_tile_pager *p, int band);
/* The band whose zoom is nearest to the pager's committed zoom. */
int  a_tiles_zoom_band(const a_tile_pager *p);
const char *a_tiles_band_name(int band);

/* ---- per-tick work ------------------------------------------------------- */
/* Loads up to loads_per_tick tiles for the viewport centred on lat/lon, and
 * decides whether a pending zoom request can be committed. Does NOT draw. */
void a_tiles_prepare(a_tile_pager *p, double lat, double lon, au32 vw, au32 vh);

/* Compose the viewport at the COMMITTED zoom into `out` (vw*vh pixels).
 * Never partially fills: every pixel is written, either from a tile or with
 * A_TILE_COL_ABSENT. Loads nothing - prepare() owns the I/O budget. */
void a_tiles_compose_view(a_tile_pager *p, double lat, double lon,
                          au32 *out, au32 vw, au32 vh, a_tile_compose *r);

/* Screen pixel for a world position, relative to a viewport centred on
 * (clat,clon) at the committed zoom. Returns 0 when the position is not
 * representable (non-finite, or a zoom with no world size). */
/* The zoom world_to_screen will actually use: the committed one, or the
 * fallback when there is no tileset. */
int  a_tiles_proj_zoom(const a_tile_pager *p);
int  a_tiles_world_to_screen(const a_tile_pager *p, double clat, double clon,
                             double lat, double lon, au32 vw, au32 vh,
                             int *sx, int *sy);

/* ---- scale bar ----------------------------------------------------------- */
/* Choose a round ground distance whose on-screen length is <= max_px. Sets
 * *px to the bar length in pixels and fills `label` (e.g. "2 km", "500 m").
 * Returns 0 when no sensible bar fits, in which case nothing is drawn. */
int  a_tiles_scale_bar(const a_tile_pager *p, double lat, au32 max_px,
                       au32 *px, char *label, ausize label_cap);

#endif
