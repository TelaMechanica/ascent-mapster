/* Bounded straight-ARGB composition for a producer-owned existing surface.
 * This module owns no display allocation, thread, mapping or frame lifetime.
 * Caller must serialize native painting and prove both views remain live.
 */
#ifndef ASCENT_ARGB_COMPOSE_H
#define ASCENT_ARGB_COMPOSE_H
#include "ascent_types.h"

typedef struct {
    au32 *pixels;
    au32 width, height;
    au64 stride_bytes, capacity_bytes;
} a_argb_view;

typedef struct { as32 x, y; au32 width, height; } a_argb_rect;

int a_argb_view_valid(const a_argb_view *view);
au32 a_argb_source_over(au32 source, au32 destination);
/* Invalid views/overlap refuse before any write. Clipping is bounded by the
 * visible destination; row padding and pixels outside the rectangle survive.
 * Restore requires matching base/destination dimensions, not matching stride.
 */
int a_argb_restore(a_argb_view *destination, const a_argb_view *base,
                   a_argb_rect rectangle);
int a_argb_compose(a_argb_view *destination, const a_argb_view *widget,
                   as32 x, as32 y);
#endif
