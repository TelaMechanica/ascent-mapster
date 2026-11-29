#include "ascent_argb_compose.h"

int a_argb_view_valid(const a_argb_view *v)
{
    if (!v || !v->pixels || ((au64)v->pixels & 3u) ||
        !v->width || !v->height || v->width > 1920 || v->height > 1080 ||
        (v->stride_bytes & 3u) || v->stride_bytes < (au64)v->width * 4u ||
        v->stride_bytes > 1920u * 4u) return 0;
    au64 needed = v->stride_bytes * v->height;
    return needed <= v->capacity_bytes &&
           (au64)v->pixels + needed >= (au64)v->pixels;
}

static int disjoint(const a_argb_view *a, const a_argb_view *b)
{
    au64 ap = (au64)a->pixels, bp = (au64)b->pixels;
    return ap + a->stride_bytes * a->height <= bp ||
           bp + b->stride_bytes * b->height <= ap;
}

au32 a_argb_source_over(au32 s, au32 d)
{
    au32 sa = s >> 24, da = d >> 24;
    if (!sa) return d;
    if (sa == 255 || !da) return s;
    /* Keep alpha unrounded until all color channels are normalized. Max
     * numerator is 255^3, safely inside au32. Both inputs are STRAIGHT ARGB.
     * In particular, a transparent base must not darken translucent widgets.
     */
    au32 alpha = sa * 255u + da * (255u - sa);
    au32 result = ((alpha + 127u) / 255u) << 24;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        au32 sc = (s >> shift) & 255u, dc = (d >> shift) & 255u;
        au32 color = sc * sa * 255u + dc * da * (255u - sa);
        result |= ((color + alpha / 2u) / alpha) << shift;
    }
    return result;
}

static int clip(const a_argb_view *dst, a_argb_rect r,
                as64 *x0, as64 *y0, as64 *x1, as64 *y1)
{
    *x0 = r.x < 0 ? 0 : r.x;
    *y0 = r.y < 0 ? 0 : r.y;
    *x1 = (as64)r.x + r.width;
    *y1 = (as64)r.y + r.height;
    if (*x1 > dst->width) *x1 = dst->width;
    if (*y1 > dst->height) *y1 = dst->height;
    return *x1 > *x0 && *y1 > *y0;
}

int a_argb_restore(a_argb_view *dst, const a_argb_view *base, a_argb_rect r)
{
    if (!a_argb_view_valid(dst) || !a_argb_view_valid(base) ||
        dst->width != base->width || dst->height != base->height ||
        !disjoint(dst, base)) return 0;
    as64 x0, y0, x1, y1;
    if (!clip(dst, r, &x0, &y0, &x1, &y1)) return 1;
    for (as64 y = y0; y < y1; ++y) {
        au32 *d = (au32 *)((au8 *)dst->pixels + y * dst->stride_bytes);
        const au32 *s = (const au32 *)((const au8 *)base->pixels + y * base->stride_bytes);
        for (as64 x = x0; x < x1; ++x) d[x] = s[x];
    }
    return 1;
}

int a_argb_compose(a_argb_view *dst, const a_argb_view *widget, as32 x, as32 y)
{
    if (!a_argb_view_valid(dst) || !a_argb_view_valid(widget) ||
        !disjoint(dst, widget)) return 0;
    a_argb_rect r = {x, y, widget->width, widget->height};
    as64 x0, y0, x1, y1;
    if (!clip(dst, r, &x0, &y0, &x1, &y1)) return 1;
    for (as64 yy = y0; yy < y1; ++yy) {
        au32 *d = (au32 *)((au8 *)dst->pixels + yy * dst->stride_bytes);
        const au32 *s = (const au32 *)((const au8 *)widget->pixels + (yy-y) * widget->stride_bytes);
        for (as64 xx = x0; xx < x1; ++xx)
            d[xx] = a_argb_source_over(s[xx-x], d[xx]);
    }
    return 1;
}
