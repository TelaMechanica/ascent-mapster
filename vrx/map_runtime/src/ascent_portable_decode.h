/* Optional standard-platform tile decoder. No display or install capability. */
#ifndef ASCENT_PORTABLE_DECODE_H
#define ASCENT_PORTABLE_DECODE_H
#include "ascent_types.h"

#define A_DECODE_MAX_INPUT (1024u * 1024u)
#define A_DECODE_MAX_MEMORY (4u * 1024u * 1024u)
#define A_DECODE_MAX_ALLOCS 4096u

/* Optional callback user data. Zero limits select defaults; nonzero limits may
 * only reduce them. Peak counts requested bytes INCLUDING our allocation headers,
 * not allocator-internal overhead. Outputs describe the last admitted call. */
typedef struct {
    au32 memory_limit, allocation_limit;
    au32 peak_bytes, allocations;
} a_decode_budget;

/* Same contract as a_tile_decode_fn: fixed 256-pixel row stride, straight-alpha
 * 0xAARRGGBB words. On failure dst, w and h are untouched. Concurrent calls are
 * refused without waiting: the existing map engine decodes on one worker.
 * Accepts bounded JPEG and CRC-checked PNG only. user is NULL or a_decode_budget*. */
int a_portable_decode(void *user, const au8 *blob, au32 blen,
                      au32 *dst, au32 dst_cap_px, au32 *w, au32 *h);
#endif
