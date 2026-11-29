/* ascent_mapoverlay.h -- vector overlay layer (KMZ polygons / lines / points).
 *
 * WHERE THE WORK IS SPLIT. The host parses a .kmz -- the zip, the KML XML and
 * all of the hostile-archive hardening (KMZ_OVERLAY_DESIGN.md sec.10/11) -- and
 * writes a small, already-vector control file the engine polls. This module
 * owns only the bounded parse of that file and the draw of its features in the
 * world-coordinate pass, directly ABOVE the base raster and BELOW the live
 * CoT / mission / aircraft layer (KMZ_OVERLAY_DESIGN.md sec.4 and sec.8: "vector
 * KML stays vector"). Everything here is pure over plain data, so
 * tests/test_mapoverlay.c exercises parse + projection on the host with no Qt,
 * framebuffer or VRX.
 *
 * CONTROL FILE FORMAT (text, one directive per line):
 *
 *   # ...            comment, ignored         (also: blank lines)
 *   show <0|1>       layer visibility, default 1
 *   poly  <AARRGGBB> <AARRGGBB|-> <w> <lat,lon> <lat,lon> ...   closed outline
 *   line  <AARRGGBB> <->          <w> <lat,lon> <lat,lon> ...   open polyline
 *   point <AARRGGBB> <->          <w> <lat,lon>                 marker
 *
 * Colour is 0xAARRGGBB -- the frame's own byte order. The host does the KML
 * `aabbggrr -> AARRGGBB` conversion (KMZ_OVERLAY_DESIGN.md sec.3, the red/blue
 * trap), so the engine never re-does it. The fill colour is PARSED and carried
 * but NOT YET rendered: this cut draws outlines only (which is what the common
 * `<PolyStyle><fill>0</fill>` zone overlay wants). Filled polygons need a
 * bounded scanline fill and are a documented follow-up.
 *
 * DEFENSIVE. A malformed directive is skipped, never fatal; the file is
 * accepted with whatever valid features fit inside the caps below. Coordinates
 * are geographic degrees and are projected through the BASE map's own
 * projection (a_tiles_world_to_screen), so the overlay inherits the base CRS
 * and the renderer's existing clipping -- no projection or CRS code lives here.
 */
#ifndef ASCENT_MAPOVERLAY_H
#define ASCENT_MAPOVERLAY_H

#include "ascent_types.h"
#include "ascent_render.h"
#include "ascent_tiles.h"

/* Caps. Bounded so a hostile or merely large file cannot stall the 20 Hz loop
 * or overrun a buffer. The host importer must respect the same limits. */
#define A_OVL_MAX_FEATURES 64u
#define A_OVL_MAX_PTS      2048u     /* total vertices across all features */
#define A_OVL_MAX_FILE     65536u    /* bytes read from the control file */
#define A_OVL_MAX_LINE     4096u     /* one directive line */

enum { A_OVL_POLYGON = 0, A_OVL_LINE = 1, A_OVL_POINT = 2 };

typedef struct { double lat, lon; } a_ovl_pt;

typedef struct {
    au8  kind;        /* A_OVL_POLYGON / A_OVL_LINE / A_OVL_POINT */
    au8  width;       /* outline width in px, clamped 1..8            */
    au32 color;       /* 0xAARRGGBB outline / point colour            */
    au32 fill;        /* 0xAARRGGBB fill, 0 = none (carried, not drawn) */
    au32 first;       /* index into pts[] of the first vertex         */
    au32 count;       /* vertex count                                 */
} a_ovl_feature;

typedef struct {
    int           show;        /* layer visibility toggle, default 1  */
    au64          generation;  /* bumped on each accepted (re)load     */
    au32          nfeat;
    au32          npts;
    a_ovl_feature feat[A_OVL_MAX_FEATURES];
    a_ovl_pt      pts[A_OVL_MAX_PTS];
} a_ovl_store;

/* Clear to empty + visible. */
void a_ovl_reset(a_ovl_store *s);

/* Parse `len` bytes of control text into `s` (previous contents replaced).
 * Returns the number of features accepted. Never reads past `len`, never
 * exceeds the caps, never crashes on malformed input. Does NOT bump
 * generation -- the caller owns that on a detected change. */
au32 a_ovl_parse(a_ovl_store *s, const char *text, ausize len);

/* Draw the overlay in the world pass. No-op when hidden or empty, or while the
 * tile pager has no zoom yet (nothing to project against). Uses only the
 * bounds-checked primitives; a feature whose vertices do not project is simply
 * not drawn. */
void a_ovl_draw(const a_ovl_store *s, const a_canvas *cv, const a_tile_pager *tiles,
                double clat, double clon, au32 fw, au32 fh);

#endif /* ASCENT_MAPOVERLAY_H */
