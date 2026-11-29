/* ascent_mapoverlay.c -- bounded parse + world-pass draw of KMZ vector overlays.
 * See ascent_mapoverlay.h for the format and the host/engine split. */

#include "ascent_mapoverlay.h"

/* ---- tiny bounded scanners (no libc; match the engine's self-contained style) */

static int ovl_streq(const char *a, const char *b)
{
    au32 i = 0;
    for (; a[i] && b[i]; i++) if (a[i] != b[i]) return 0;
    return a[i] == b[i];
}

/* One whitespace-delimited token from *p, NUL-terminated in place. NULL at end. */
static char *ovl_tok(char **p)
{
    char *s = *p;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == 0) { *p = s; return 0; }
    char *start = s;
    while (*s && *s != ' ' && *s != '\t') s++;
    if (*s) { *s = 0; s++; }
    *p = s;
    return start;
}

/* Exactly 8 hex digits -> AARRGGBB. Trailing junk rejects. */
static int ovl_hex8(const char *s, au32 *out)
{
    au32 v = 0;
    for (int i = 0; i < 8; i++) {
        char c = s[i]; au32 d;
        if (c >= '0' && c <= '9') d = (au32)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (au32)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (au32)(c - 'A' + 10);
        else return 0;
        v = (v << 4) | d;
    }
    if (s[8] != 0) return 0;
    *out = v;
    return 1;
}

/* Small unsigned decimal. */
static int ovl_int(const char *s, int *out)
{
    int v = 0, any = 0;
    au32 i = 0;
    for (; s[i] >= '0' && s[i] <= '9'; i++) {
        v = v * 10 + (s[i] - '0');
        any = 1;
        if (v > 1000000) return 0;
    }
    if (!any || s[i] != 0) return 0;
    *out = v;
    return 1;
}

/* Plain decimal double: [+-]?digits[.digits]? -- no exponent (KML coords have none). */
static int ovl_double(const char *s, double *out)
{
    au32 i = 0; int neg = 0, any = 0; double v = 0.0;
    if (s[i] == '-') { neg = 1; i++; } else if (s[i] == '+') { i++; }
    while (s[i] >= '0' && s[i] <= '9') { v = v * 10.0 + (double)(s[i] - '0'); i++; any = 1; }
    if (s[i] == '.') {
        i++;
        double f = 0.1;
        while (s[i] >= '0' && s[i] <= '9') { v += (double)(s[i] - '0') * f; f *= 0.1; i++; any = 1; }
    }
    if (!any || s[i] != 0) return 0;
    *out = neg ? -v : v;
    return 1;
}

/* ---- public -------------------------------------------------------------- */

void a_ovl_reset(a_ovl_store *s)
{
    if (!s) return;
    au64 g = s->generation;         /* generation is the caller's; preserve it */
    a_memset(s, 0, sizeof *s);
    s->show = 1;
    s->generation = g;
}

au32 a_ovl_parse(a_ovl_store *s, const char *text, ausize len)
{
    if (!s) return 0;
    a_ovl_reset(s);
    if (!text || len == 0) return 0;
    if (len > A_OVL_MAX_FILE) len = A_OVL_MAX_FILE;

    ausize i = 0;
    while (i < len) {
        /* carve one line [i, j) */
        ausize j = i;
        while (j < len && text[j] != '\n') j++;

        char lb[A_OVL_MAX_LINE];
        ausize k = 0;
        for (ausize t = i; t < j && k < A_OVL_MAX_LINE - 1; t++) {
            char c = text[t];
            if (c == '\r') continue;
            lb[k++] = c;
        }
        lb[k] = 0;
        i = (j < len) ? j + 1 : j;

        char *p = lb;
        char *d = ovl_tok(&p);
        if (!d || d[0] == '#') continue;

        if (ovl_streq(d, "show")) {
            char *v = ovl_tok(&p);
            if (v && (v[0] == '0' || v[0] == '1') && v[1] == 0) s->show = (v[0] == '1');
            continue;
        }

        au8 kind;
        if      (ovl_streq(d, "poly"))  kind = A_OVL_POLYGON;
        else if (ovl_streq(d, "line"))  kind = A_OVL_LINE;
        else if (ovl_streq(d, "point")) kind = A_OVL_POINT;
        else continue;                              /* unknown directive -> skip */

        if (s->nfeat >= A_OVL_MAX_FEATURES) continue;

        char *ct = ovl_tok(&p); au32 color;
        if (!ct || !ovl_hex8(ct, &color)) continue;

        char *ft = ovl_tok(&p); au32 fill = 0;
        if (ft && !(ft[0] == '-' && ft[1] == 0)) { if (!ovl_hex8(ft, &fill)) fill = 0; }

        char *wt = ovl_tok(&p); int w = 1;
        if (wt && !ovl_int(wt, &w)) w = 1;
        if (w < 1) w = 1;
        if (w > 8) w = 8;

        au32 first = s->npts, cnt = 0;
        char *coord;
        while ((coord = ovl_tok(&p)) != 0) {
            if (s->npts >= A_OVL_MAX_PTS) break;
            char *comma = coord;
            while (*comma && *comma != ',') comma++;
            if (*comma != ',') continue;            /* not lat,lon -> skip token */
            *comma = 0;
            double lat, lon;
            if (!ovl_double(coord, &lat) || !ovl_double(comma + 1, &lon)) continue;
            if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) continue;
            s->pts[s->npts].lat = lat;
            s->pts[s->npts].lon = lon;
            s->npts++; cnt++;
            if (kind == A_OVL_POINT) break;
        }

        au32 need = (kind == A_OVL_POINT) ? 1u : 2u;
        if (cnt < need) { s->npts = first; continue; }  /* roll back the vertices */

        a_ovl_feature *f = &s->feat[s->nfeat++];
        f->kind = kind; f->width = (au8)w;
        f->color = color; f->fill = fill;
        f->first = first; f->count = cnt;
    }
    return s->nfeat;
}

/* Dark 1px halo then the colour, so the stroke reads on bright and dark terrain
 * alike -- the same treatment the aircraft arrow and CoT discs use. */
static void ovl_edge(const a_canvas *cv, int x0, int y0, int x1, int y1, int w, au32 col)
{
    a_line(cv, x0, y0, x1, y1, w + 2, 0xFF101010u);
    a_line(cv, x0, y0, x1, y1, w, col);
}

void a_ovl_draw(const a_ovl_store *s, const a_canvas *cv, const a_tile_pager *tiles,
                double clat, double clon, au32 fw, au32 fh)
{
    if (!s || !cv || !tiles) return;
    if (!s->show || s->nfeat == 0) return;

    for (au32 fi = 0; fi < s->nfeat; fi++) {
        const a_ovl_feature *f = &s->feat[fi];

        if (f->kind == A_OVL_POINT) {
            const a_ovl_pt *pt = &s->pts[f->first];
            int x, y;
            if (!a_tiles_world_to_screen(tiles, clat, clon, pt->lat, pt->lon, fw, fh, &x, &y))
                continue;
            int r = (f->width < 2) ? 4 : (int)f->width + 3;
            a_circle(cv, x, y, r + 1, r + 1, 0xFF101010u);   /* filled dark halo (t>=r) */
            a_circle(cv, x, y, r, r, f->color);              /* filled colour           */
            continue;
        }

        /* polygon / polyline: connect consecutive projectable vertices; a vertex
         * that will not project breaks the run rather than drawing a wild edge. */
        int have = 0, px = 0, py = 0, fx = 0, fy = 0, first = 1;
        for (au32 vi = 0; vi < f->count; vi++) {
            const a_ovl_pt *pt = &s->pts[f->first + vi];
            int x, y;
            if (!a_tiles_world_to_screen(tiles, clat, clon, pt->lat, pt->lon, fw, fh, &x, &y)) {
                have = 0; continue;
            }
            if (first) { fx = x; fy = y; first = 0; }
            if (have) ovl_edge(cv, px, py, x, y, (int)f->width, f->color);
            px = x; py = y; have = 1;
        }
        if (f->kind == A_OVL_POLYGON && !first && have)
            ovl_edge(cv, px, py, fx, fy, (int)f->width, f->color);   /* close the ring */
    }
}
