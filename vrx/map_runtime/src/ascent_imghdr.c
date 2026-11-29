#include "ascent_imghdr.h"

/* ---- PNG -----------------------------------------------------------------
 * 8-byte signature, then the first chunk MUST be IHDR:
 *   len(4) = 13 | "IHDR" | width(4) | height(4) | bitdepth(1) | colour(1) ...
 * All multi-byte fields are big-endian. Nothing else in the file is needed.
 */
static const au8 PNG_SIG[8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };

static au32 be32(const au8 *p)
{
    return ((au32)p[0] << 24) | ((au32)p[1] << 16) | ((au32)p[2] << 8) | (au32)p[3];
}
static au32 be16(const au8 *p)
{
    return ((au32)p[0] << 8) | (au32)p[1];
}

static int parse_png(const au8 *b, au32 n, a_img_hdr *out)
{
    if (n < 8 + 8 + 8) return 0;                    /* sig + chunk hdr + w/h */
    for (int i = 0; i < 8; i++) if (b[i] != PNG_SIG[i]) return 0;
    if (be32(b + 8) != 13u) return 0;               /* IHDR length is fixed  */
    if (b[12] != 'I' || b[13] != 'H' || b[14] != 'D' || b[15] != 'R') return 0;
    au32 w = be32(b + 16), h = be32(b + 20);
    if (w == 0 || h == 0) return 0;
    out->kind = A_IMG_PNG; out->w = w; out->h = h; out->qt_format = "PNG";
    return 1;
}

/* ---- JPEG ----------------------------------------------------------------
 * SOI (FFD8), then a chain of segments. Each is FF <marker>, and every marker
 * except the standalone ones carries a big-endian 16-bit length that INCLUDES
 * the two length bytes themselves.
 *
 * A Start Of Frame segment carries the dimensions:
 *   FF Cx | len(2) | precision(1) | height(2) | width(2) | ncomp(1)
 *
 * SOF markers are C0-CF EXCEPT:
 *   C4 = DHT  (Huffman tables)
 *   C8 = JPG  (reserved)
 *   CC = DAC  (arithmetic coding conditioning)
 * Those three are ordinary segments, not frames, and must be skipped.
 *
 * Standalone markers carry no length: D0-D7 (RST), D8 (SOI), D9 (EOI),
 * 01 (TEM). FF bytes may also appear as fill before a marker.
 *
 * The walk stops at SOS (DA) - past that is entropy-coded data, and a
 * well-formed file always states its frame before its scan.
 */
static int is_sof(au8 m)
{
    if (m < 0xC0u || m > 0xCFu) return 0;
    return m != 0xC4u && m != 0xC8u && m != 0xCCu;
}

static int parse_jpeg(const au8 *b, au32 n, a_img_hdr *out)
{
    if (n < 4) return 0;
    if (b[0] != 0xFFu || b[1] != 0xD8u) return 0;    /* SOI */

    au32 i = 2;
    /* Bounded: every iteration advances i by at least 2, and the guard caps
     * the number of segments so a hostile file cannot make this walk long. */
    for (au32 seg = 0; seg < 4096u; seg++) {
        /* skip fill bytes */
        while (i < n && b[i] != 0xFFu) i++;
        while (i < n && b[i] == 0xFFu) i++;
        if (i >= n) return 0;                        /* ran out before a marker */

        au8 m = b[i++];
        if (m == 0xD9u || m == 0xDAu) return 0;      /* EOI or SOS: no frame  */
        if (m == 0x01u || (m >= 0xD0u && m <= 0xD8u)) continue;  /* standalone */

        if (i + 2 > n) return 0;
        au32 len = be16(b + i);
        if (len < 2u) return 0;                      /* length includes itself */

        if (is_sof(m)) {
            /* precision(1) height(2) width(2) ncomp(1) = 6 bytes after len */
            if (len < 8u) return 0;
            if (i + 7u > n) return 0;                /* header is truncated   */
            au32 h = be16(b + i + 3);
            au32 w = be16(b + i + 5);
            if (w == 0u || h == 0u) return 0;
            out->kind = A_IMG_JPEG; out->w = w; out->h = h; out->qt_format = "JPEG";
            return 1;
        }

        if (len > n - i) return 0;                   /* segment runs off the end */
        i += len;
    }
    return 0;                                        /* too many segments     */
}

int a_img_hdr_parse(const au8 *blob, au32 blen, a_img_hdr *out)
{
    if (!out) return 0;
    out->kind = A_IMG_UNKNOWN; out->w = 0; out->h = 0; out->qt_format = 0;
    if (!blob || blen == 0) return 0;

    if (parse_png(blob, blen, out)) return 1;
    out->kind = A_IMG_UNKNOWN; out->w = 0; out->h = 0; out->qt_format = 0;
    if (parse_jpeg(blob, blen, out)) return 1;
    out->kind = A_IMG_UNKNOWN; out->w = 0; out->h = 0; out->qt_format = 0;
    return 0;
}

int a_img_hdr_ok(const a_img_hdr *h, au32 max_edge)
{
    if (!h || h->kind == A_IMG_UNKNOWN) return 0;
    if (h->w == 0u || h->h == 0u) return 0;
    if (max_edge == 0u) return 0;
    if (h->w > max_edge || h->h > max_edge) return 0;
    return 1;
}
