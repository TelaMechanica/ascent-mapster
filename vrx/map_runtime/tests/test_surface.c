/* test_surface.c — two distinct payloads must both reach the painted buffer.
 *
 * This is the regression harness for the frozen-display defect of 2026-09-18:
 * on hardware the engine published demonstrably different pixels per zoom
 * level, every shim counter advanced, and the physical display stayed frozen
 * on the first map forever.
 *
 * The cause was that the shim acquired the QImage's pixel base ONCE and wrote
 * through that cached pointer for the rest of the session. Under Qt that is
 * unsound: QImage::bits() detaches, so once the image data is shared with the
 * QPixmap the cached pointer is no longer the buffer Qt will paint.
 *
 * There is no Qt on the host, so the Qt object is replaced by an acquirer
 * double - and the double is deliberately HOSTILE: it returns a DIFFERENT
 * buffer on every call, which is exactly what a detaching QImage does. A
 * cached-pointer implementation cannot pass these tests; a re-acquiring one
 * must.
 *
 * Everything else in the path is the PRODUCTION code: the real
 * src/ascent_frame.c producer and consumer over a real mmap'd file, and the
 * real src/ascent_surface.c.
 *
 * Run under ASan + UBSan.
 */
#include "atest.h"
#include "../src/ascent_frame.h"
#include "../src/ascent_surface.h"
#include "../src/ascent_sys.h"

#define W A_FRAME_W
#define H A_FRAME_H
#define NPX ((au32)(W * H))

/* ---- payloads -------------------------------------------------------------
 * Two frames that differ at EVERY pixel, so "the second arrived" cannot be
 * satisfied by a partial or lucky copy. */
static au32 payload(int which, au32 i)
{
    return which == 1 ? (0xFF000000u | ((i * 2654435761u) & 0x00FFFFFFu))
                      : (0xFF000000u | ((~(i * 40503u)) & 0x00FFFFFFu));
}
static void fill(au32 *dst, int which)
{
    for (au32 i = 0; i < NPX; i++) dst[i] = payload(which, i);
}
static int matches(const au8 *base, ausize stride, int which)
{
    for (au32 y = 0; y < H; y++) {
        const au32 *row = (const au32*)(base + (ausize)y * stride);
        for (au32 x = 0; x < W; x++)
            if (row[x] != payload(which, y * W + x)) return 0;
    }
    return 1;
}

/* ---- the hostile acquirer -------------------------------------------------
 * Models QImage::bits() on an image whose data has been shared with a QPixmap:
 * every call detaches and hands back a fresh private buffer. The PREVIOUS
 * buffer is kept and poisoned, so an implementation that wrote through a
 * stale pointer is caught by content, not just by luck. */
typedef struct {
    au8  *bufs[8];
    ausize stride;
    int   idx;
    int   fail_next;
    au64  calls;
} detacher;

static au8 *detach_acquire(void *user)
{
    detacher *d = (detacher*)user;
    d->calls++;
    if (d->fail_next) { d->fail_next = 0; return 0; }
    d->idx = (d->idx + 1) % 8;
    /* poison the buffer we are about to hand out, so stale content cannot
     * masquerade as fresh content */
    memset(d->bufs[d->idx], 0x5A, d->stride * H);
    return d->bufs[d->idx];
}
static au8 *stable_acquire(void *user){ return (au8*)user; }

/* A deliberately WRONG implementation, kept here as the control: it caches the
 * base once, exactly as the shim did before the fix. If the test suite cannot
 * tell this apart from the real one, the suite proves nothing. */
static void buggy_cached_write(a_surface *s, const au32 *src, au8 **cache)
{
    if (!*cache) *cache = s->acquire(s->user);
    if (!*cache) return;
    for (au32 y = 0; y < H; y++)
        memcpy(*cache + (ausize)y * s->stride, src + (ausize)y * W, (ausize)W * 4);
}

int main(void)
{
    const ausize STRIDE = (ausize)W * 4;
    au32 *f1 = malloc((size_t)NPX * 4), *f2 = malloc((size_t)NPX * 4);
    au32 *scratch = malloc((size_t)A_FRAME_BUF_BYTES);
    if (!f1 || !f2 || !scratch) return 1;
    fill(f1, 1); fill(f2, 2);

    detacher D; memset(&D, 0, sizeof D);
    D.stride = STRIDE;
    for (int i = 0; i < 8; i++) { D.bufs[i] = malloc(STRIDE * H); if (!D.bufs[i]) return 1; }

    /* ===================================================================== */
    SUITE("Two distinct payloads through the REAL producer/consumer path");
    /* ===================================================================== */
    {
        const char *path = "/tmp/ascent_test_surface_frame.bin";
        unlink(path);
        a_frame_producer P;
        CHECK(a_frame_producer_open(&P, path, 0), "producer opened");
        a_frame_consumer C;
        a_frame_consumer_init(&C, path);
        CHECK(a_frame_consumer_attach(&C), "consumer attached");

        a_surface S;
        a_surface_init(&S, detach_acquire, &D, W, H, STRIDE);

        /* --- frame 1 --- */
        au32 *buf = a_frame_producer_begin(&P);
        CHECK(buf != 0, "producer buffer 1");
        memcpy(buf, f1, (size_t)NPX * 4);
        a_frame_producer_publish(&P, a_now_ms());

        CHECK_EQI(a_frame_consumer_take(&C, scratch, (ausize)A_FRAME_BUF_BYTES),
                  A_FRAME_TAKE_OK, "frame 1 taken");
        CHECK(a_surface_write(&S, scratch), "frame 1 written to the surface");
        CHECK(matches(S.last_base, STRIDE, 1), "the painted buffer holds PAYLOAD 1");

        /* --- frame 2, entirely different pixels --- */
        buf = a_frame_producer_begin(&P);
        CHECK(buf != 0, "producer buffer 2");
        memcpy(buf, f2, (size_t)NPX * 4);
        a_frame_producer_publish(&P, a_now_ms());

        CHECK_EQI(a_frame_consumer_take(&C, scratch, (ausize)A_FRAME_BUF_BYTES),
                  A_FRAME_TAKE_OK, "frame 2 taken");
        CHECK(a_surface_write(&S, scratch), "frame 2 written to the surface");

        /* THE ASSERTION THE HARDWARE DEFECT WOULD HAVE FAILED. */
        CHECK(matches(S.last_base, STRIDE, 2),
              "the painted buffer holds PAYLOAD 2 - the second frame reached "
              "the buffer that would be painted");
        CHECK(!matches(S.last_base, STRIDE, 1), "and no longer holds payload 1");
        CHECK(S.rebinds > 0, "the surface re-bound %llu time(s) - a cached base "
              "would have missed every one", (unsigned long long)S.rebinds);
        CHECK_EQI(S.acquires, 2, "one acquire per write, never fewer");

        a_frame_consumer_detach(&C);
        a_frame_producer_close(&P);
        unlink(path);
    }

    /* ===================================================================== */
    SUITE("The control: a cached base FAILS the same test");
    /* ===================================================================== */
    {
        /* If this passed, the harness would not be testing anything. */
        detacher D2; memset(&D2, 0, sizeof D2);
        D2.stride = STRIDE;
        for (int i = 0; i < 8; i++) D2.bufs[i] = D.bufs[i];
        a_surface S; a_surface_init(&S, detach_acquire, &D2, W, H, STRIDE);

        au8 *cache = 0;
        buggy_cached_write(&S, f1, &cache);
        CHECK(matches(cache, STRIDE, 1), "cached-base implementation shows payload 1");
        buggy_cached_write(&S, f2, &cache);

        /* It wrote payload 2 into the STALE buffer. The buffer that would now
         * be painted - the one a fresh acquire returns - does not have it. */
        au8 *current = detach_acquire(&D2);
        CHECK(!matches(current, STRIDE, 2),
              "the buffer that WOULD be painted does NOT hold payload 2 - this "
              "is exactly the frozen display observed on hardware");
        CHECK(matches(cache, STRIDE, 2), "the stale buffer holds it instead");
    }

    /* ===================================================================== */
    SUITE("Sustained: every one of many frames reaches the painted buffer");
    /* ===================================================================== */
    {
        a_surface S; a_surface_init(&S, detach_acquire, &D, W, H, STRIDE);
        int wrong = 0;
        for (int n = 0; n < 200; n++) {
            int which = (n & 1) ? 2 : 1;
            fill(scratch, which);
            if (!a_surface_write(&S, scratch)) { wrong++; continue; }
            if (!matches(S.last_base, STRIDE, which)) wrong++;
        }
        CHECK_EQI(wrong, 0, "200 alternating frames all landed correctly");
        CHECK_EQI(S.writes, 200, "200 writes");
        CHECK_EQI(S.acquires, 200, "200 acquires - one per frame, always");
        CHECK(S.rebinds >= 199, "%llu re-binds detected", (unsigned long long)S.rebinds);
    }

    /* ===================================================================== */
    SUITE("A surface that cannot be acquired is never presented");
    /* ===================================================================== */
    {
        a_surface S; a_surface_init(&S, detach_acquire, &D, W, H, STRIDE);
        fill(scratch, 1);
        CHECK(a_surface_write(&S, scratch), "normal write succeeds");
        D.fail_next = 1;
        fill(scratch, 2);
        CHECK(!a_surface_write(&S, scratch), "an acquire failure returns 0");
        CHECK_EQI(S.acquire_failures, 1, "and is counted");
        /* The caller must not present on 0 - the shim checks the return value
         * and skips convertFromImage/setPixmap entirely. */
        CHECK(matches(S.last_base, STRIDE, 1),
              "nothing was written, so the last good frame is intact");
        CHECK(a_surface_write(&S, scratch), "and the next frame recovers");
        CHECK(matches(S.last_base, STRIDE, 2), "with payload 2");
    }

    /* ===================================================================== */
    SUITE("Padded stride: rows land right, and nothing overflows");
    /* ===================================================================== */
    {
        /* Qt computes bytes_per_line == w*4 for 32-bit formats, but the
         * implementation must be safe if a build ever padded. */
        const ausize PAD = STRIDE + 64;
        au8 *big = malloc(PAD * H + 4096);
        CHECK(big != 0, "padded buffer allocated");
        memset(big, 0xC3, PAD * H + 4096);
        a_surface S; a_surface_init(&S, stable_acquire, big, W, H, PAD);
        fill(scratch, 2);
        CHECK(a_surface_write(&S, scratch), "write with a padded stride");
        CHECK(matches(big, PAD, 2), "every row is at its padded offset");
        int guard_ok = 1;
        for (ausize i = PAD * H; i < PAD * H + 4096; i++) if (big[i] != 0xC3) guard_ok = 0;
        CHECK(guard_ok, "the 4 KiB guard band past the end is untouched");
        free(big);
    }
    {
        /* A stride BELOW the packed width would overlap rows; it is clamped
         * up rather than allowed to corrupt. */
        a_surface S; a_surface_init(&S, stable_acquire, D.bufs[0], W, H, 4);
        CHECK_EQI(S.stride, (long long)STRIDE, "an impossible stride is clamped up");
    }

    /* ===================================================================== */
    SUITE("Producer restart and remap still deliver fresh pixels");
    /* ===================================================================== */
    {
        const char *path = "/tmp/ascent_test_surface_restart.bin";
        unlink(path);
        a_surface S; a_surface_init(&S, detach_acquire, &D, W, H, STRIDE);
        a_frame_consumer C; a_frame_consumer_init(&C, path);

        a_frame_producer P1;
        CHECK(a_frame_producer_open(&P1, path, 1111), "producer instance 1");
        au32 *b = a_frame_producer_begin(&P1);
        memcpy(b, f1, (size_t)NPX * 4);
        a_frame_producer_publish(&P1, a_now_ms());
        CHECK(a_frame_consumer_attach(&C), "consumer attached to instance 1");
        CHECK_EQI(a_frame_consumer_take(&C, scratch, (ausize)A_FRAME_BUF_BYTES),
                  A_FRAME_TAKE_OK, "took instance 1's frame");
        a_surface_write(&S, scratch);
        CHECK(matches(S.last_base, STRIDE, 1), "payload 1 displayed");

        /* Restart: a NEW producer renames a new inode over the path. */
        a_frame_producer P2;
        CHECK(a_frame_producer_open(&P2, path, 2222), "producer instance 2");
        b = a_frame_producer_begin(&P2);
        memcpy(b, f2, (size_t)NPX * 4);
        a_frame_producer_publish(&P2, a_now_ms());

        CHECK(a_frame_consumer_replaced(&C), "the consumer detects the replacement");
        a_frame_consumer_detach(&C);
        CHECK(a_frame_consumer_attach(&C), "and re-attaches to the new inode");
        CHECK_EQI(a_frame_consumer_take(&C, scratch, (ausize)A_FRAME_BUF_BYTES),
                  A_FRAME_TAKE_OK, "takes instance 2's frame");
        CHECK(a_surface_write(&S, scratch), "writes it");
        CHECK(matches(S.last_base, STRIDE, 2),
              "payload 2 reaches the painted buffer ACROSS a producer restart");

        a_frame_consumer_detach(&C);
        a_frame_producer_close(&P2);
        a_frame_producer_close(&P1);
        unlink(path);
    }

    /* ===================================================================== */
    SUITE("The shim source actually uses this path");
    /* ===================================================================== */
    {
        /* Source assertions, so the fix cannot be quietly undone by
         * reintroducing a cached base. */
        FILE *f = fopen("src/ascent_frame_overlay.c", "rb");
        CHECK(f != 0, "shim source readable");
        if (f) {
            char *b = malloc(1 << 20);
            size_t n = fread(b, 1, (1 << 20) - 1, f); b[n] = 0; fclose(f);
            /* publish still goes through a_surface_write with a Scratch-derived
             * packed buffer, never a cached QImage base. The source pointer is
             * `src`, which is Scratch itself (or, while a menu is faded, an
             * alpha-scaled COPY of Scratch in FadeBuf) -- both are stable packed
             * buffers, which is the property this suite exists to protect. */
            CHECK(strstr(b, "a_surface_write(&Surface, src)") != 0,
                  "publish goes through a_surface_write");
            CHECK(strstr(b, "const au32 *src = Scratch;") != 0,
                  "the published pixels originate from Scratch");
            CHECK(strstr(b, "static au32 *Bits;") == 0,
                  "the cached Bits pointer is GONE");
            CHECK(strstr(b, "Bits = bits") == 0, "and is never re-introduced");
            CHECK(strstr(b, "return Q_bits(Image);") != 0,
                  "the acquirer calls QImage::bits() live");
            CHECK(strstr(b, "static au32 Cfg_fmt     = QIMAGE_FORMAT_ARGB32;") != 0,
                  "the QImage format is back to the hardware-proven ARGB32");
            CHECK(strstr(b, "static au64 Cfg_raise_ms = 0;") != 0,
                  "the periodic re-raise is OFF by default (z-order defect)");
            CHECK(strstr(b, "rs(\"_ZN7QWidget4hideEv\"") != 0,
                  "QWidget::hide is resolved OPTIONALLY, never required");
            CHECK(strstr(b, "R(Q_hide") == 0, "and is not hard-required");
            free(b);
        }
    }

    for (int i = 0; i < 8; i++) free(D.bufs[i]);
    free(f1); free(f2); free(scratch);
    return atest_report();
}
