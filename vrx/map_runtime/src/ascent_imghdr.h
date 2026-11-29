/* ascent_imghdr.h — read an image's dimensions from its OWN header, before it
 * is handed to a decoder.
 *
 * ============================================================================
 * WHY THIS EXISTS: the ENGINE FAIL Qt symbols regression, 2026-09-17
 * ============================================================================
 *
 * The hardware-proven POC loader resolved five QImage symbols and then assumed
 * every tile was exactly 256x256 ARGB32, copying 256 rows of 1024 bytes
 * whatever the decoder actually produced. Red-team finding F-SQL-3 correctly
 * called that a heap over-read on any smaller tile.
 *
 * The Phase 1 corrective package fixed it by resolving three MORE Qt symbols
 * and requiring them at startup:
 *
 *     _ZNK6QImage5widthEv
 *     _ZNK6QImage6heightEv
 *     _ZNK6QImage13bytesPerLineEv
 *
 * On the real Ascent MAX (RK3568, Qt 5.15.10, linuxfb) those three do not
 * exist in libQt5Gui.so.5.15.10's dynamic symbol table - confirmed on target
 * with nm -D, readelf -Ws and objdump -T. The engine therefore logged
 * "ENGINE FAIL Qt symbols" and exited before rendering anything.
 *
 * Note the shape of it: every symbol that WORKS on the device is non-const
 * (_ZN6QImage...), and every symbol that fails is const-qualified
 * (_ZNK6QImage...). Whether that is because the accessors are inline in this
 * build or because the vendor reduced the export set does not matter, and this
 * file does not try to find out. The correction is simply to stop asking.
 *
 * ============================================================================
 * WHAT THIS DOES INSTEAD
 * ============================================================================
 *
 * Every container the tile store can hold states its own dimensions in its
 * header, in a fixed, well-documented place, before any pixel data. We read
 * them ourselves:
 *
 *   JPEG : SOF0/1/2/3/5/6/7/9/A/B/D/E/F segment -> height, width
 *   PNG  : IHDR chunk -> width, height
 *
 * This is STRICTLY BETTER than the Qt accessors it replaces, for three
 * reasons, and that is the argument for the change rather than merely a
 * workaround:
 *
 *   1. It validates BEFORE the decode. An oversize or absurd tile is refused
 *      without ever allocating a decode buffer for it. The Qt-accessor version
 *      could only ask after the decoder had already run.
 *   2. It needs nothing from the target. No dlsym, no ABI assumption, no
 *      version dependency - and it is fully testable on the host, which the
 *      accessors never were.
 *   3. It fails CLOSED and legibly. An unrecognised container is refused and
 *      counted, so the bench can see immediately that the store is not what we
 *      think it is, rather than the engine silently over-reading.
 *
 * ============================================================================
 * THE STRIDE, AND WHY width*4 IS SAFE
 * ============================================================================
 *
 * The removed `bytesPerLine` told the caller the real row stride. We now
 * compute it as width*4. For Qt's 32-bit formats that is EXACT, not an
 * approximation: QImageData::create computes
 *
 *     bytes_per_line = ((width * depth + 31) >> 5) << 2
 *
 * which for depth == 32 is exactly width * 4, with no padding possible.
 *
 * And it is memory-safe even if some Qt build ever did pad. A consumer reading
 * `h` rows at a stride of `w*4` touches at most h*w*4 bytes of a buffer Qt
 * sized at bytes_per_line*h >= w*4*h. A padded build would shear the image;
 * it could not over-read it. The unsafe direction - reading MORE than was
 * allocated - is closed by refusing any header whose dimensions exceed the
 * caller's cap before the decode happens at all.
 */
#ifndef ASCENT_IMGHDR_H
#define ASCENT_IMGHDR_H
#include "ascent_types.h"

typedef enum {
    A_IMG_UNKNOWN = 0,
    A_IMG_JPEG    = 1,
    A_IMG_PNG     = 2
} a_img_kind;

typedef struct {
    a_img_kind kind;
    au32       w, h;
    const char *qt_format;   /* "JPEG" / "PNG": the exact string the
                              * hardware-proven loader passed to
                              * QImage::loadFromData. Never NULL on success. */
} a_img_hdr;

/* Parse just enough of `blob` to learn the container and its dimensions.
 *
 * Returns 1 and fills `out` on success. Returns 0 - leaving out->kind as
 * A_IMG_UNKNOWN - for anything it cannot positively identify: a container it
 * does not know, a truncated header, a malformed segment chain, or zero
 * dimensions. It never reads past `blen`, never allocates, and never loops
 * without bound.
 *
 * It does NOT enforce a maximum size; that is the caller's policy. See
 * a_img_hdr_ok().
 */
int a_img_hdr_parse(const au8 *blob, au32 blen, a_img_hdr *out);

/* Convenience policy check: parsed, known container, non-zero, and both
 * dimensions within `max_edge`. This is the gate that replaces F-SQL-3's
 * post-decode check. */
int a_img_hdr_ok(const a_img_hdr *h, au32 max_edge);

#endif
