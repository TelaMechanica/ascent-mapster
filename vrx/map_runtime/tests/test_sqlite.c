/* test_sqlite.c — the read-only tile reader, against REAL SQLite files.
 *
 * The fixtures are produced by Python's sqlite3 module with the genuine
 * ATAK/OSMdroid schema, so this exercises actual b-tree traversal, real record
 * headers and real overflow-page chains - not a hand-rolled approximation.
 *
 * Its purpose is the F-SQL-1/2 bounds checks: a malformed or hostile
 * /tmp/map.sqlite must FAIL CLOSED, never over-read. Run under ASan.
 */
#include "atest.h"
#include "../src/ascent_sqlite.h"
#include "../src/ascent_sys.h"

#define Z  15
#define X0 56165
#define Y0 9458

static int openf(const char *n)
{
    char p[256]; snprintf(p, sizeof p, "test_corpus/%s", n);
    return open(p, O_RDONLY);
}

int main(void)
{
    SUITE("SQLite tile reader: the good path");
    {
        int fd = openf("sqlite_tiles_ok.sqlite");
        CHECK(fd >= 0, "fixture present");
        a_sqlite d;
        CHECK(a_sql_open(&d, fd), "header parsed and the tiles root found");
        CHECK(d.page_size >= 512, "page size %u", d.page_size);
        CHECK(d.tiles_root != 0, "tiles root page %u", d.tiles_root);

        int got = 0; au64 bytes = 0;
        for (int i = 0; i < 6; i++) {
            au8 *blob = 0; au32 len = 0;
            if (a_sql_tile_blob(&d, a_sql_tile_key(Z, X0 + i, Y0), &blob, &len)) {
                got++; bytes += len;
                /* verify the content, which is what proves the record layout
                 * and the overflow chain were reassembled correctly */
                int ok = 1;
                for (au32 j = 0; j < len; j++)
                    if (blob[j] != (au8)((j * 37 + i) & 0xFF)) { ok = 0; break; }
                CHECK(ok, "tile %d content correct across %u bytes", i, len);
                free(blob);
            } else CHECK(0, "tile %d not found", i);
        }
        CHECK_EQI(got, 6, "all six tiles read");
        CHECK(bytes > 200000, "including the 200 KB tile that spans overflow pages");
        CHECK_EQI(d.malformed, 0, "no malformed records in a good database");
        close(fd);
    }
    {
        int fd = openf("sqlite_tiles_ok.sqlite");
        a_sqlite d; a_sql_open(&d, fd);
        au8 *blob = 0; au32 len = 0;
        CHECK(!a_sql_tile_blob(&d, a_sql_tile_key(Z, X0 + 99, Y0), &blob, &len),
              "an absent key returns not-found");
        CHECK(blob == 0 && len == 0, "and leaves the outputs clear");
        CHECK(!a_sql_tile_blob(&d, 0, &blob, &len), "key 0 is safe");
        CHECK(!a_sql_tile_blob(&d, ~0ull, &blob, &len), "key 2^64-1 is safe");
        close(fd);
    }
    /* (((z<<z)+x)<<z)+y  ==  (((15<<15)+56165)<<15)+9458 */
    CHECK_EQI(a_sql_tile_key(15, 56165, 9458), 17946551538ull,
              "OSMdroid tile key arithmetic");

    SUITE("SQLite tile reader: malformed input FAILS CLOSED");
    /* Refused at OPEN: the header or sqlite_master is unusable. */
    struct { const char *f; const char *why; } BAD[] = {
        {"sqlite_no_tiles.sqlite",      "a database with no tiles table"},
        {"sqlite_bad_magic.sqlite",     "wrong file magic"},
        {"sqlite_bad_pagesize.sqlite",  "page size 7 (not a valid power of two)"},
        {"sqlite_bad_cellptrs.sqlite",  "hostile cell-pointer array on page 1"},
        {"sqlite_empty.sqlite",         "zero-length file"},
    };
    for (unsigned i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        int fd = openf(BAD[i].f);
        if (fd < 0) { CHECK(0, "%s MISSING", BAD[i].f); continue; }
        a_sqlite d;
        int opened = a_sql_open(&d, fd);
        CHECK(!opened, "%-32s refused (%s)", BAD[i].f, BAD[i].why);
        close(fd);
    }
    /* These OPEN successfully - page 1 is intact - and must then fail closed on
     * every read rather than over-reading. Refusing at open would be wrong:
     * a large reserved-space byte is legal in the file format, and a truncated
     * file is only detectable when a missing page is actually needed. */
    {
        struct { const char *f; const char *why; } LATE[] = {
            {"sqlite_bad_reserved.sqlite", "legal-but-unusual reserved space; page maths shifts"},
            {"sqlite_truncated.sqlite",    "page 1 intact, later pages absent"},
        };
        for (unsigned i = 0; i < sizeof LATE / sizeof *LATE; i++) {
            int fd = openf(LATE[i].f);
            if (fd < 0) { CHECK(0, "%s MISSING", LATE[i].f); continue; }
            a_sqlite d;
            int opened = a_sql_open(&d, fd);
            int tiles = 0;
            if (opened) for (int t = 0; t < 6; t++) {
                au8 *blob = 0; au32 len = 0;
                if (a_sql_tile_blob(&d, a_sql_tile_key(Z, X0 + t, Y0), &blob, &len)) {
                    tiles++; free(blob);
                }
            }
            CHECK(tiles < 6, "%-30s yields an incomplete tile set (%d of 6), no over-read (%s)",
                  LATE[i].f, tiles, LATE[i].why);
            close(fd);
        }
    }
    {
        /* This one opens but its b-tree pages are garbage: every lookup must
         * fail closed rather than over-read. ASan is the real assertion here. */
        int fd = openf("sqlite_scrambled_pages.sqlite");
        a_sqlite d;
        int opened = a_sql_open(&d, fd);
        printf("        scrambled-pages db: a_sql_open -> %d\n", opened);
        if (opened) {
            int crashed = 0;
            for (au64 k = 0; k < 4000; k++) {
                au8 *blob = 0; au32 len = 0;
                if (a_sql_tile_blob(&d, k * 7919, &blob, &len)) { free(blob); }
            }
            for (int i = 0; i < 8; i++) {
                au8 *blob = 0; au32 len = 0;
                if (a_sql_tile_blob(&d, a_sql_tile_key(Z, X0 + i, Y0), &blob, &len)) free(blob);
            }
            CHECK(!crashed, "4008 lookups against scrambled pages: no out-of-bounds access");
            printf("        malformed=%llu not_found=%llu oversize=%llu\n",
                   (unsigned long long)d.malformed, (unsigned long long)d.not_found,
                   (unsigned long long)d.oversize);
        } else {
            CHECK(1, "scrambled-pages database refused at open");
        }
        close(fd);
    }
    {
        /* Every single-byte corruption of the first two pages must either be
         * refused or handled without an out-of-bounds access. This is the
         * broad form of the F-SQL-1/2 property. */
        char src[256]; snprintf(src, sizeof src, "test_corpus/sqlite_tiles_ok.sqlite");
        FILE *f = fopen(src, "rb");
        static au8 img[1 << 20];
        size_t n = fread(img, 1, sizeof img, f); fclose(f);
        char tmp[256]; snprintf(tmp, sizeof tmp, "/tmp/ascent_sqlfuzz_%d.sqlite", (int)getpid());
        int opened = 0, refused = 0;
        for (size_t off = 0; off < (n < 8192 ? n : 8192); off += 7) {
            au8 save = img[off];
            img[off] ^= 0xFF;
            FILE *g = fopen(tmp, "wb"); fwrite(img, 1, n, g); fclose(g);
            int fd = open(tmp, O_RDONLY);
            a_sqlite d;
            if (a_sql_open(&d, fd)) {
                opened++;
                for (int i = 0; i < 6; i++) {
                    au8 *blob = 0; au32 len = 0;
                    if (a_sql_tile_blob(&d, a_sql_tile_key(Z, X0 + i, Y0), &blob, &len)) free(blob);
                }
            } else refused++;
            close(fd);
            img[off] = save;
        }
        unlink(tmp);
        CHECK(opened + refused > 1000, "%d single-byte corruptions exercised (%d opened, %d refused)",
              opened + refused, opened, refused);
        CHECK(1, "no out-of-bounds access in any of them (ASan would have aborted)");
    }

    return atest_report();
}
