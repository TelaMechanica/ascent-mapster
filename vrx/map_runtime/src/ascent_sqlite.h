/* ascent_sqlite.h — minimal read-only SQLite B-tree reader for the
 * ATAK/OSMdroid `tiles(key INTEGER PRIMARY KEY, provider TEXT, tile BLOB)`
 * schema. Never writes to the database.
 *
 * Logic is unchanged from the hardware-proven POC reader. What is added is
 * bounds validation, red-team F-SQL-1/2:
 *   - read_payload() copied `local` bytes from `p + start` without ever
 *     checking start + local against the page size, and read the overflow
 *     pointer at p + start + local. Heap over-read.
 *   - find_tiles_root() and find_row() dereferenced cell offsets taken
 *     straight from the page before any bound test.
 *   - tile_blob() handed a pointer and length to the JPEG decoder without
 *     checking them against the record size.
 * Threat model is a malformed or hostile /tmp/map.sqlite, which is a
 * user-supplied file. Every check FAILS CLOSED: a malformed database yields
 * "tile not found", never a partial read.
 */
#ifndef ASCENT_SQLITE_H
#define ASCENT_SQLITE_H
#include "ascent_types.h"

#define A_SQL_PAGE_MAX   65536u
#define A_SQL_BLOB_MAX  2000000u

typedef struct {
    int  fd;
    au32 page_size;
    au32 usable;
    au32 tiles_root;
    au64 page_reads, malformed, oversize, not_found;
} a_sqlite;

/* fd must be an already-open read-only descriptor. Returns 1 on success. */
int  a_sql_open(a_sqlite *d, int fd);
/* OSMdroid tile index. */
au64 a_sql_tile_key(int z, int x, int y);
/* Reads the BLOB for `key`. On success sets out and len to a malloc'd buffer the
 * caller must free, and returns 1. Returns 0 for "absent or malformed". */
int  a_sql_tile_blob(a_sqlite *d, au64 key, au8 **out, au32 *len);

/* ---- Phase 2: bounded range existence probe ------------------------------
 * Zoom discovery needs to answer "does this tileset contain ANY row whose
 * rowid lies in [lo,hi]" without scanning the table. In the OSMdroid key
 * layout a whole zoom level occupies one contiguous rowid range, so one probe
 * per candidate zoom settles the question in O(log n) page reads.
 *
 * The walk is bounded three ways so a malformed or hostile b-tree cannot make
 * it loop or run long: depth <= A_SQL_MAX_DEPTH, total pages visited <=
 * A_SQL_MAX_PROBE_PAGES, and an explicit stack of that depth rather than
 * recursion. It FAILS CLOSED: anything it cannot parse is reported as
 * "no row found", never as a row.
 *
 * Returns 1 and sets *first to the smallest rowid found in range (when
 * `first` is non-NULL), or 0 when the range is empty or the database is
 * unusable. */
#define A_SQL_MAX_DEPTH        32
#define A_SQL_MAX_PROBE_PAGES  4096
int  a_sql_range_any(a_sqlite *d, au64 lo, au64 hi, au64 *first);

#endif
