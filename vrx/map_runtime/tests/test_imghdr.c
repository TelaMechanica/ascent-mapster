/* test_imghdr.c — the image-header parser, and the Qt symbol surface.
 *
 * Two jobs, both regressions against the ENGINE FAIL Qt symbols defect of
 * 2026-09-17:
 *
 *   1. `a_img_hdr_parse` must read tile dimensions correctly and must fail
 *      closed on anything it cannot positively identify. It is what replaced
 *      QImage::width/height/bytesPerLine, so it carries the F-SQL-3 guarantee
 *      now and has to be at least as strong.
 *
 *   2. **The engine must never again require a const-qualified QImage
 *      accessor.** Those symbols are absent from the target's
 *      libQt5Gui.so.5.15.10 and requiring them stopped the engine dead. The
 *      checks below fail if any reappear - in the source, or in the built
 *      AArch64 ELF when one is present.
 *
 * Run under ASan + UBSan.
 */
#include "atest.h"
#include "../src/ascent_imghdr.h"

/* ---- builders ------------------------------------------------------------ */

/* Minimal but REAL JPEG segment chain: SOI, APP0/JFIF, DQT, SOF0, SOS. */
static au32 mk_jpeg(au8 *b, au32 cap, au32 w, au32 h, au8 sof_marker)
{
    au32 i = 0;
    #define PUT(x) do { if (i < cap) b[i++] = (au8)(x); } while (0)
    PUT(0xFF); PUT(0xD8);                                  /* SOI            */
    /* APP0 JFIF, length 16 */
    PUT(0xFF); PUT(0xE0); PUT(0x00); PUT(0x10);
    PUT('J'); PUT('F'); PUT('I'); PUT('F'); PUT(0);
    for (int k = 0; k < 7; k++) PUT(0);
    /* DQT, length 6 (2 len + 1 pq/tq + 3 filler) */
    PUT(0xFF); PUT(0xDB); PUT(0x00); PUT(0x06); PUT(0x00); PUT(1); PUT(2); PUT(3);
    /* SOF: len 11, precision 8, height, width, 1 component */
    PUT(0xFF); PUT(sof_marker); PUT(0x00); PUT(0x0B); PUT(0x08);
    PUT(h >> 8); PUT(h & 0xFF);
    PUT(w >> 8); PUT(w & 0xFF);
    PUT(0x01); PUT(0x01); PUT(0x11); PUT(0x00);
    /* SOS */
    PUT(0xFF); PUT(0xDA); PUT(0x00); PUT(0x08);
    PUT(1); PUT(1); PUT(0); PUT(0); PUT(63); PUT(0);
    PUT(0xAA); PUT(0xBB);                                  /* entropy data   */
    #undef PUT
    return i;
}

static au32 mk_png(au8 *b, au32 cap, au32 w, au32 h)
{
    static const au8 SIG[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    au32 i = 0;
    #define PUT(x) do { if (i < cap) b[i++] = (au8)(x); } while (0)
    for (int k = 0; k < 8; k++) PUT(SIG[k]);
    PUT(0); PUT(0); PUT(0); PUT(13);                       /* IHDR length    */
    PUT('I'); PUT('H'); PUT('D'); PUT('R');
    PUT(w >> 24); PUT(w >> 16); PUT(w >> 8); PUT(w);
    PUT(h >> 24); PUT(h >> 16); PUT(h >> 8); PUT(h);
    PUT(8); PUT(6); PUT(0); PUT(0); PUT(0);                /* depth, colour  */
    PUT(0); PUT(0); PUT(0); PUT(0);                        /* CRC            */
    #undef PUT
    return i;
}

/* ---- source / binary scanning -------------------------------------------- */
static int file_has(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int found = 0;
    size_t nl = strlen(needle);
    char *buf = malloc(1 << 20);
    if (!buf) { fclose(f); return -1; }
    size_t n = fread(buf, 1, (1 << 20) - 1, f);
    buf[n] = 0;
    for (size_t i = 0; i + nl <= n; i++)
        if (memcmp(buf + i, needle, nl) == 0) { found = 1; break; }
    free(buf); fclose(f);
    return found;
}

/* A quoted occurrence, i.e. a real string literal that would reach the ELF -
 * as opposed to the name merely being discussed in a comment. */
static int src_has_literal(const char *path, const char *sym)
{
    char q[128];
    snprintf(q, sizeof q, "\"%s\"", sym);
    return file_has(path, q);
}

int main(void)
{
    au8 buf[512];

    /* ===================================================================== */
    SUITE("JPEG: dimensions come from the SOF segment");
    /* ===================================================================== */
    {
        struct { au32 w, h; } SZ[] = {
            { 256, 256 }, { 128, 128 }, { 256, 64 }, { 1, 1 },
            { 255, 129 }, { 512, 512 }, { 65535, 65535 }
        };
        for (unsigned i = 0; i < sizeof SZ / sizeof *SZ; i++) {
            au32 n = mk_jpeg(buf, sizeof buf, SZ[i].w, SZ[i].h, 0xC0);
            a_img_hdr h;
            CHECK(a_img_hdr_parse(buf, n, &h), "%ux%u JPEG parses", SZ[i].w, SZ[i].h);
            CHECK_EQI(h.kind, A_IMG_JPEG, "kind is JPEG");
            CHECK_EQI(h.w, SZ[i].w, "width");
            CHECK_EQI(h.h, SZ[i].h, "height");
            CHECK(h.qt_format && strcmp(h.qt_format, "JPEG") == 0,
                  "and the format string handed to Qt is the proven JPEG");
        }
        /* Every real SOF marker must be recognised; the three that are NOT
         * frames must not be mistaken for one. */
        au8 SOFS[] = { 0xC0,0xC1,0xC2,0xC3,0xC5,0xC6,0xC7,0xC9,0xCA,0xCB,0xCD,0xCE,0xCF };
        for (unsigned i = 0; i < sizeof SOFS; i++) {
            au32 n = mk_jpeg(buf, sizeof buf, 256, 192, SOFS[i]);
            a_img_hdr h;
            CHECK(a_img_hdr_parse(buf, n, &h) && h.w == 256 && h.h == 192,
                  "SOF marker 0x%02X recognised", SOFS[i]);
        }
        au8 NOTSOF[] = { 0xC4, 0xC8, 0xCC };      /* DHT, JPG, DAC */
        for (unsigned i = 0; i < sizeof NOTSOF; i++) {
            au32 n = mk_jpeg(buf, sizeof buf, 256, 192, NOTSOF[i]);
            a_img_hdr h;
            CHECK(!a_img_hdr_parse(buf, n, &h),
                  "0x%02X is NOT a frame marker and yields no dimensions", NOTSOF[i]);
        }
    }

    /* ===================================================================== */
    SUITE("PNG: dimensions come from IHDR");
    /* ===================================================================== */
    {
        au32 n = mk_png(buf, sizeof buf, 256, 256);
        a_img_hdr h;
        CHECK(a_img_hdr_parse(buf, n, &h), "256x256 PNG parses");
        CHECK_EQI(h.kind, A_IMG_PNG, "kind is PNG");
        CHECK_EQI(h.w, 256, "width");
        CHECK_EQI(h.h, 256, "height");
        CHECK(h.qt_format && strcmp(h.qt_format, "PNG") == 0, "format string is PNG");

        n = mk_png(buf, sizeof buf, 64, 300);
        CHECK(a_img_hdr_parse(buf, n, &h) && h.w == 64 && h.h == 300, "non-square PNG");

        /* A PNG whose first chunk is not IHDR is malformed and must be refused
         * rather than read further. */
        n = mk_png(buf, sizeof buf, 256, 256);
        buf[12] = 'X';
        CHECK(!a_img_hdr_parse(buf, n, &h), "first chunk not IHDR is refused");
        n = mk_png(buf, sizeof buf, 256, 256);
        buf[11] = 12;                                   /* IHDR length != 13 */
        CHECK(!a_img_hdr_parse(buf, n, &h), "wrong IHDR length is refused");
    }

    /* ===================================================================== */
    SUITE("Fails CLOSED on anything it cannot positively identify");
    /* ===================================================================== */
    {
        a_img_hdr h;
        CHECK(!a_img_hdr_parse(0, 0, &h), "NULL blob");
        CHECK(!a_img_hdr_parse(buf, 0, &h), "zero length");
        CHECK(!a_img_hdr_parse((const au8*)"NOT-AN-IMAGE-AT-ALL", 19, &h),
              "the ragged fixture's corrupt tile");
        CHECK_EQI(h.kind, A_IMG_UNKNOWN, "and kind is left UNKNOWN");
        CHECK_EQI(h.w, 0, "with no dimensions");

        /* Truncation at EVERY length of a valid JPEG. Not one may produce a
         * parse that claims dimensions it did not actually read. */
        au32 full = mk_jpeg(buf, sizeof buf, 256, 256, 0xC0);
        int bad = 0, ok_at = 0;
        for (au32 cut = 0; cut < full; cut++) {
            a_img_hdr t;
            int r = a_img_hdr_parse(buf, cut, &t);
            if (r) {
                ok_at++;
                if (t.w != 256 || t.h != 256 || t.kind != A_IMG_JPEG) bad++;
            }
        }
        CHECK_EQI(bad, 0, "%u truncation points: any that parsed gave the RIGHT answer", full);
        CHECK(ok_at > 0, "and the header is readable before the whole file is (%d cuts)", ok_at);

        /* Same for PNG. */
        full = mk_png(buf, sizeof buf, 256, 256);
        bad = 0;
        for (au32 cut = 0; cut < full; cut++) {
            a_img_hdr t;
            if (a_img_hdr_parse(buf, cut, &t) && (t.w != 256 || t.h != 256)) bad++;
        }
        CHECK_EQI(bad, 0, "PNG truncation points never produce a wrong answer");

        /* Zero dimensions are refused: they would divide the tile cell by zero
         * further down. */
        full = mk_jpeg(buf, sizeof buf, 0, 256, 0xC0);
        CHECK(!a_img_hdr_parse(buf, full, &h), "zero width refused");
        full = mk_jpeg(buf, sizeof buf, 256, 0, 0xC0);
        CHECK(!a_img_hdr_parse(buf, full, &h), "zero height refused");

        /* A segment claiming to run past the end of the buffer. */
        full = mk_jpeg(buf, sizeof buf, 256, 256, 0xC0);
        buf[4] = 0x7F; buf[5] = 0xFF;                  /* APP0 length huge   */
        CHECK(!a_img_hdr_parse(buf, full, &h), "a segment running off the end is refused");

        /* A length of 0 or 1 is illegal (it includes its own two bytes) and
         * would otherwise let the walk stand still. */
        full = mk_jpeg(buf, sizeof buf, 256, 256, 0xC0);
        buf[4] = 0x00; buf[5] = 0x00;
        CHECK(!a_img_hdr_parse(buf, full, &h), "a zero segment length is refused");
        full = mk_jpeg(buf, sizeof buf, 256, 256, 0xC0);
        buf[4] = 0x00; buf[5] = 0x01;
        CHECK(!a_img_hdr_parse(buf, full, &h), "a length of 1 is refused");

        /* SOS before any SOF: there is no frame to read. */
        au8 sos[] = { 0xFF,0xD8, 0xFF,0xDA, 0x00,0x08, 1,1,0,0,63,0, 0xAA };
        CHECK(!a_img_hdr_parse(sos, sizeof sos, &h), "SOS with no SOF yields nothing");
        au8 eoi[] = { 0xFF,0xD8, 0xFF,0xD9 };
        CHECK(!a_img_hdr_parse(eoi, sizeof eoi, &h), "SOI then EOI yields nothing");

        /* Fill bytes between segments are legal and must not derail the walk. */
        au8 fill[600];
        au32 fn = 0;
        fill[fn++] = 0xFF; fill[fn++] = 0xD8;
        for (int k = 0; k < 40; k++) fill[fn++] = 0xFF;   /* fill run */
        fill[fn++] = 0xC0; fill[fn++] = 0x00; fill[fn++] = 0x0B; fill[fn++] = 0x08;
        fill[fn++] = 0x01; fill[fn++] = 0x00;            /* h = 256 */
        fill[fn++] = 0x01; fill[fn++] = 0x00;            /* w = 256 */
        fill[fn++] = 0x01; fill[fn++] = 0x01; fill[fn++] = 0x11; fill[fn++] = 0x00;
        CHECK(a_img_hdr_parse(fill, fn, &h) && h.w == 256 && h.h == 256,
              "a run of FF fill bytes before the marker is handled");
    }

    /* ===================================================================== */
    SUITE("Randomised: never crash, never claim what it did not read");
    /* ===================================================================== */
    {
        au32 rng = 0xA5A5F00Du;
        au8 fz[1024];
        int claimed = 0;
        for (int iter = 0; iter < 200000; iter++) {
            au32 n = 1u + (rng >> 20) % (au32)sizeof fz;
            for (au32 i = 0; i < n; i++) {
                rng = rng * 1664525u + 1013904223u;
                /* Bias heavily toward marker bytes so the JPEG walk is
                 * actually exercised rather than rejected at byte 0. */
                fz[i] = ((rng >> 16) & 3u) ? (au8)(rng >> 8) : 0xFFu;
            }
            if ((iter & 1) == 0) { fz[0] = 0xFF; fz[1] = 0xD8; }
            a_img_hdr h;
            if (a_img_hdr_parse(fz, n, &h)) {
                claimed++;
                if (h.kind == A_IMG_UNKNOWN || h.w == 0 || h.h == 0 || !h.qt_format) {
                    CHECK(0, "a successful parse returned an inconsistent header");
                    break;
                }
            }
        }
        CHECK(1, "200 000 random inputs: no crash, no hang (ASan is the judge)");
        CHECK(claimed > 0, "%d of them parsed, all self-consistent", claimed);
    }

    /* ===================================================================== */
    SUITE("The size policy that replaced F-SQL-3's post-decode check");
    /* ===================================================================== */
    {
        a_img_hdr h;
        au32 n = mk_jpeg(buf, sizeof buf, 256, 256, 0xC0);
        a_img_hdr_parse(buf, n, &h);
        CHECK(a_img_hdr_ok(&h, 256), "a 256x256 tile passes a 256 cap");
        CHECK(!a_img_hdr_ok(&h, 255), "and fails a 255 cap");

        n = mk_jpeg(buf, sizeof buf, 128, 128, 0xC0);
        a_img_hdr_parse(buf, n, &h);
        CHECK(a_img_hdr_ok(&h, 256), "an undersized tile passes - it is legal, just small");

        /* THE F-SQL-3 CASE, now caught BEFORE any decode buffer exists. */
        n = mk_jpeg(buf, sizeof buf, 4096, 4096, 0xC0);
        CHECK(a_img_hdr_parse(buf, n, &h), "a 4096x4096 tile parses");
        CHECK(!a_img_hdr_ok(&h, 256),
              "and is REFUSED against a 256 cap - the over-read is prevented "
              "before a decode is even attempted");

        n = mk_jpeg(buf, sizeof buf, 257, 1, 0xC0);
        a_img_hdr_parse(buf, n, &h);
        CHECK(!a_img_hdr_ok(&h, 256), "one pixel over the cap is still refused");

        a_img_hdr u; u.kind = A_IMG_UNKNOWN; u.w = 10; u.h = 10; u.qt_format = 0;
        CHECK(!a_img_hdr_ok(&u, 256), "an UNKNOWN container never passes the gate");
        CHECK(!a_img_hdr_ok(&h, 0), "a zero cap never passes");
        CHECK(!a_img_hdr_ok(0, 256), "a NULL header never passes");
    }

    /* ===================================================================== */
    SUITE("REGRESSION: the engine must not require const QImage accessors");
    /* ===================================================================== */
    {
        /* These three are absent from the target's libQt5Gui.so.5.15.10 -
         * confirmed on device with nm -D, readelf -Ws and objdump -T. Phase 1
         * added them to a hard startup gate for F-SQL-3 and the engine died
         * with "ENGINE FAIL Qt symbols" before rendering anything.
         *
         * If any of them reappears as a STRING LITERAL in the engine source,
         * or in the built ELF, this suite fails. Mentioning them in a comment
         * is fine and deliberate - that is where the history is recorded. */
        static const char *FORBIDDEN[] = {
            "_ZNK6QImage5widthEv",
            "_ZNK6QImage6heightEv",
            "_ZNK6QImage13bytesPerLineEv",
        };
        static const char *SRC[] = {
            "src/ascent_map_engine.c",
            "src/ascent_frame_overlay.c",
            "src/ascent_tiles.c",
            "src/ascent_imghdr.c",
        };
        for (unsigned f = 0; f < 3; f++) {
            for (unsigned k = 0; k < sizeof SRC / sizeof *SRC; k++) {
                int r = src_has_literal(SRC[k], FORBIDDEN[f]);
                if (r < 0) { CHECK(0, "%s unreadable", SRC[k]); continue; }
                CHECK(r == 0, "%-28s does not ask for %s", SRC[k], FORBIDDEN[f]);
            }
        }

        /* And the authoritative check, on the linked AArch64 ELF when one has
         * been built. BUILD_ALL.sh enforces the same thing at build time; this
         * repeats it so a plain ./RUN_TESTS.sh also catches it. */
        int present = file_has("bin/ascent_map_engine", "ELF");
        if (present < 0) {
            CHECK(1, "bin/ascent_map_engine not built - ELF check skipped "
                     "(BUILD_ALL.sh still enforces it)");
        } else {
            for (unsigned f = 0; f < 3; f++)
                CHECK(file_has("bin/ascent_map_engine", FORBIDDEN[f]) == 0,
                      "the built engine ELF does not reference %s", FORBIDDEN[f]);
            /* The five that ARE proven must all still be there, or the engine
             * has stopped decoding altogether. */
            static const char *PROVEN[] = {
                "_ZN6QImageC1Ev", "_ZN6QImageD1Ev", "_ZN6QImage4bitsEv",
                "_ZN6QImage12loadFromDataEPKhiPKc",
                "_ZN6QImage23convertToFormat_inplace",
            };
            for (unsigned k = 0; k < 5; k++)
                CHECK(file_has("bin/ascent_map_engine", PROVEN[k]) == 1,
                      "and still references the proven %s", PROVEN[k]);
        }
    }

    return atest_report();
}
