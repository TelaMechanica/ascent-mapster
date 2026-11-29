/* A bounded memory-only decoder at the existing tile callback boundary.
 * libc includes belong here (outside freestanding src/), not in engine modules.
 * Target linkage is audited against the actual extracted stock libc.
 */
#include <stdlib.h>
#include <string.h>
#include "../src/ascent_portable_decode.h"
#include "../src/ascent_imghdr.h"
#include "../src/ascent_tiles.h"

typedef union allocation allocation;
union allocation {
    struct { allocation *next, *prev; ausize bytes; } block;
    long double alignment;
};
typedef struct {
    allocation *head;
    ausize used, peak, limit;
    au32 calls, max_calls;
} arena;
static arena *active;
static int admitted;

static void *bounded_malloc(ausize bytes)
{
    arena *a = active;
    if (!a || a->calls >= a->max_calls || bytes > a->limit ||
        sizeof(allocation) > a->limit - bytes ||
        a->used > a->limit - bytes - sizeof(allocation)) return 0;
    a->calls++;
    allocation *p = (allocation*)malloc(sizeof(allocation) + bytes);
    if (!p) return 0;
    p->block.bytes = bytes;
    p->block.prev = 0; p->block.next = a->head;
    if (a->head) a->head->block.prev = p;
    a->head = p;
    a->used += bytes + sizeof(allocation);
    if (a->used > a->peak) a->peak = a->used;
    return p + 1;
}
static void bounded_free(void *data)
{
    if (!data) return;
    allocation *p = (allocation*)data - 1;
    if (p->block.prev) p->block.prev->block.next = p->block.next;
    else active->head = p->block.next;
    if (p->block.next) p->block.next->block.prev = p->block.prev;
    active->used -= p->block.bytes + sizeof(allocation);
    free(p);
}
static void *bounded_realloc(void *data, ausize bytes)
{
    if (!data) return bounded_malloc(bytes);
    allocation *old = (allocation*)data - 1;
    void *replacement = bounded_malloc(bytes);
    if (!replacement) return 0;
    memcpy(replacement, data, old->block.bytes < bytes ? old->block.bytes : bytes);
    bounded_free(data);
    return replacement;
}

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_FAILURE_STRINGS
#define STBI_MAX_DIMENSIONS 256
#define STBI_MALLOC(n) bounded_malloc(n)
#define STBI_REALLOC_SIZED(p, oldsz, n) bounded_realloc(p, n)
#define STBI_FREE(p) bounded_free(p)
/* Keep upstream assertions in hosted/sanitized tests; target follows NDEBUG. */
#include "../third_party/stb/stb_image.h"

static au32 be32(const au8 *b)
{
    return (au32)b[0]<<24 | (au32)b[1]<<16 | (au32)b[2]<<8 | b[3];
}
static au32 crc32(const au8 *data, au32 size)
{
    au32 c = ~0u;
    for (au32 i = 0; i < size; i++) {
        c ^= data[i];
        for (int j = 0; j < 8; j++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}
/* Upstream intentionally does not check PNG CRCs and may tolerate truncated
 * containers. Require a complete, bounded envelope before invoking it. */
static int png_envelope(const au8 *b, au32 n)
{
    au32 at = 8, chunks = 0;
    int data = 0;
    while (at <= n && n - at >= 12) {
        au32 size = be32(b + at);
        if (++chunks > 4096 || size > n - at - 12) return 0;
        const au8 *kind = b + at + 4;
        if (chunks == 1 && (be32(kind) != 0x49484452u || size != 13)) return 0;
        if (crc32(kind, size + 4) != be32(b + at + 8 + size)) return 0;
        if (be32(kind) == 0x49444154u) data = 1;
        at += size + 12;
        if (be32(kind) == 0x49454e44u) return size == 0 && data && at == n;
    }
    return 0;
}

int a_portable_decode(void *user, const au8 *blob, au32 blen,
                      au32 *dst, au32 dst_cap_px, au32 *w, au32 *h)
{
    a_img_hdr header;
    if (!blob || !dst || !w || !h || blen > A_DECODE_MAX_INPUT ||
        !a_img_hdr_parse(blob, blen, &header) || !a_img_hdr_ok(&header, A_TILE_PX) ||
        (au64)header.h * A_TILE_PX > dst_cap_px) return 0;
    if (header.kind == A_IMG_PNG) {
        if (!png_envelope(blob, blen)) return 0;
    } else if (header.kind == A_IMG_JPEG) {
        if (blen < 4 || blob[blen-2] != 0xff || blob[blen-1] != 0xd9) return 0;
    } else return 0;
    if (__atomic_exchange_n(&admitted, 1, __ATOMIC_ACQUIRE)) return 0;
    a_decode_budget *budget = (a_decode_budget*)user;
    arena a = {0};
    a.limit = A_DECODE_MAX_MEMORY; a.max_calls = A_DECODE_MAX_ALLOCS;
    if (budget) {
        if (budget->memory_limit && budget->memory_limit < a.limit) a.limit = budget->memory_limit;
        if (budget->allocation_limit && budget->allocation_limit < a.max_calls) a.max_calls = budget->allocation_limit;
    }
    active = &a;
    int width = 0, height = 0, channels = 0;
    au8 *pixels = stbi_load_from_memory(blob, (int)blen, &width, &height, &channels, 4);
    int ok = pixels && width == (int)header.w && height == (int)header.h;
    if (ok) {
        for (au32 y = 0; y < header.h; y++) {
            for (au32 x = 0; x < header.w; x++) {
                const au8 *p = pixels + ((ausize)y * header.w + x) * 4;
                dst[(ausize)y * A_TILE_PX + x] = (au32)p[3]<<24 | (au32)p[0]<<16 | (au32)p[1]<<8 | p[2];
            }
        }
        *w = header.w; *h = header.h;
    }
    stbi_image_free(pixels);
    /* Also clean up on every codec failure, even if an upstream error path
     * leaves an allocation behind. Never carry an arena into another tile. */
    while (a.head) bounded_free(a.head + 1);
    if (budget) { budget->peak_bytes = (au32)a.peak; budget->allocations = a.calls; }
    active = 0;
    __atomic_store_n(&admitted, 0, __ATOMIC_RELEASE);
    return ok;
}
