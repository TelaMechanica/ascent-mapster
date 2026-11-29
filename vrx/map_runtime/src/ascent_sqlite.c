#include "ascent_sqlite.h"
#include "ascent_sys.h"

static int rd_at(int fd, as64 off, void *buf, au32 n)
{
    if (lseek(fd, off, SEEK_SET) < 0) return 0;
    return a_read_full(fd, buf, n) == (assize)n;
}

/* Bounded varint. Returns 0 if fewer than the needed bytes are available. */
static int varint(const au8 *p, au32 avail, au64 *out, au32 *used)
{
    au64 v = 0;
    au32 i = 0;
    for (; i < 8; i++) {
        if (i >= avail) return 0;
        au8 b = p[i];
        v = (v << 7) | (au64)(b & 0x7F);
        if (!(b & 0x80)) { *out = v; *used = i + 1; return 1; }
    }
    if (8 >= avail) return 0;
    v = (v << 8) | p[8];
    *out = v; *used = 9;
    return 1;
}

/* SQLite serial-type -> content length. -1 for an invalid type. */
static as64 st_len(au64 st)
{
    if (st == 0 || st == 8 || st == 9) return 0;
    if (st <= 4) return (as64)st;
    if (st == 5) return 6;
    if (st == 6 || st == 7) return 8;
    if (st == 10 || st == 11) return -1;      /* reserved */
    return (as64)((st - 12) / 2);
}

static au64 intbe(const au8 *p, au32 n)
{
    au64 v = 0;
    for (au32 i = 0; i < n; i++) v = (v << 8) | p[i];
    return v;
}

static int read_page(a_sqlite *d, au32 pg, au8 *buf)
{
    if (pg == 0) return 0;
    d->page_reads++;
    return rd_at(d->fd, (as64)(pg - 1) * (as64)d->page_size, buf, d->page_size);
}

/* Locate the root page of the `tiles` table by scanning sqlite_master (page 1,
 * a leaf table b-tree). Every offset is validated against the page size. */
static au32 find_tiles_root(a_sqlite *d)
{
    au8 *p = malloc(d->page_size);
    au32 root = 0;
    if (!p) return 0;
    if (!read_page(d, 1, p)) { free(p); return 0; }

    const au32 H = 100;                       /* page 1 carries the file header */
    if (H + 8 > d->page_size) { free(p); d->malformed++; return 0; }
    if (p[H] != 13) { free(p); d->malformed++; return 0; }   /* leaf table */
    au32 nc = a_be16(p + H + 3);
    if (nc > (d->page_size - H - 8) / 2) { free(p); d->malformed++; return 0; }

    for (au32 i = 0; i < nc; i++) {
        au32 cp = H + 8 + 2 * i;
        if (cp + 2 > d->page_size) break;
        au32 co = a_be16(p + cp);
        if (co == 0 || co >= d->page_size) { d->malformed++; continue; }

        au64 psz, rid; au32 u1, u2;
        if (!varint(p + co, d->page_size - co, &psz, &u1)) { d->malformed++; continue; }
        if (!varint(p + co + u1, d->page_size - co - u1, &rid, &u2)) { d->malformed++; continue; }
        (void)rid;
        au32 po = co + u1 + u2;
        /* Only records living entirely inside this page are considered; the
         * sqlite_master rows we need are small. */
        if (psz > 3000 || po > d->page_size || psz > (au64)(d->page_size - po)) continue;

        const au8 *pl = p + po;
        au32 plen = (au32)psz;
        au64 hs; au32 uh;
        if (!varint(pl, plen, &hs, &uh)) { d->malformed++; continue; }
        if (hs > plen) { d->malformed++; continue; }

        au64 st[5] = {0};
        au32 sp = uh, n = 0;
        while (sp < (au32)hs && n < 5) {
            au32 u = 0; au64 v = 0;
            if (!varint(pl + sp, plen - sp, &v, &u)) break;
            st[n++] = v; sp += u;
        }
        if (n < 5) continue;

        au32 off = (au32)hs;
        const au8 *v[5] = {0}; au32 L[5] = {0};
        int ok = 1;
        for (int k = 0; k < 5; k++) {
            as64 l = st_len(st[k]);
            if (l < 0 || off > plen || (au64)l > (au64)(plen - off)) { ok = 0; break; }
            L[k] = (au32)l; v[k] = pl + off; off += (au32)l;
        }
        if (!ok) continue;
        /* column 1 of sqlite_master is `name` */
        if (L[1] == 5 && a_memcmp(v[1], "tiles", 5) == 0) {
            /* column 3 is `rootpage` */
            if (st[3] == 8)      root = 0;
            else if (st[3] == 9) root = 1;
            else if (L[3] <= 8)  root = (au32)intbe(v[3], L[3]);
            break;
        }
    }
    free(p);
    return root;
}

int a_sql_open(a_sqlite *d, int fd)
{
    a_memset(d, 0, sizeof(*d));
    d->fd = fd;
    au8 h[100];
    if (!rd_at(fd, 0, h, 100)) return 0;
    if (a_memcmp(h, "SQLite format 3", 16) != 0) { d->malformed++; return 0; }
    au32 ps = a_be16(h + 16);
    if (ps == 1) ps = A_SQL_PAGE_MAX;
    if (ps < 512 || ps > A_SQL_PAGE_MAX) { d->malformed++; return 0; }
    /* page size must be a power of two */
    if (ps & (ps - 1)) { d->malformed++; return 0; }
    au32 reserved = h[20];
    if (reserved > ps - 480) { d->malformed++; return 0; }
    d->page_size = ps;
    d->usable    = ps - reserved;
    d->tiles_root = find_tiles_root(d);
    return d->tiles_root != 0;
}

au64 a_sql_tile_key(int z, int x, int y)
{
    return ((((au64)z << z) + (au64)x) << z) + (au64)y;
}

/* Walk the integer-rowid table b-tree for `key`. */
static int find_row(a_sqlite *d, au64 key, au32 *pg_out, au32 *co_out,
                    au64 *psz_out, au32 *u1_out, au32 *u2_out)
{
    au8 *p = malloc(d->page_size);
    if (!p) return 0;
    au32 pg = d->tiles_root;

    for (int depth = 0; depth < 32; depth++) {
        if (!read_page(d, pg, p)) { free(p); return 0; }
        au32 typ = p[0];

        if (typ == 5) {                        /* interior table */
            if (12 > d->page_size) break;
            au32 nc = a_be16(p + 3);
            if (nc > (d->page_size - 12) / 2) { d->malformed++; break; }
            au32 chosen = 0;
            for (au32 i = 0; i < nc; i++) {
                au32 co = a_be16(p + 12 + 2 * i);
                if (co == 0 || co + 4 >= d->page_size) { d->malformed++; continue; }
                au64 k; au32 u;
                if (!varint(p + co + 4, d->page_size - co - 4, &k, &u)) { d->malformed++; continue; }
                if (key <= k) { chosen = a_be32(p + co); break; }
            }
            if (!chosen) {
                if (8 + 4 > d->page_size) { d->malformed++; break; }
                chosen = a_be32(p + 8);          /* right-most pointer */
            }
            if (chosen == 0 || chosen == pg) { d->malformed++; break; }
            pg = chosen;
            continue;
        }
        if (typ == 13) {                       /* leaf table */
            if (8 > d->page_size) break;
            au32 nc = a_be16(p + 3);
            if (nc > (d->page_size - 8) / 2) { d->malformed++; break; }
            for (au32 i = 0; i < nc; i++) {
                au32 co = a_be16(p + 8 + 2 * i);
                if (co == 0 || co >= d->page_size) { d->malformed++; continue; }
                au64 psz, rid; au32 u1, u2;
                if (!varint(p + co, d->page_size - co, &psz, &u1)) { d->malformed++; continue; }
                if (!varint(p + co + u1, d->page_size - co - u1, &rid, &u2)) { d->malformed++; continue; }
                if (rid == key) {
                    *pg_out = pg; *co_out = co; *psz_out = psz;
                    *u1_out = u1; *u2_out = u2;
                    free(p); return 1;
                }
                if (rid > key) break;
            }
            break;
        }
        d->malformed++;
        break;
    }
    free(p);
    d->not_found++;
    return 0;
}

/* Reassemble a record payload, following overflow pages. */
static au8 *read_payload(a_sqlite *d, au32 pg, au32 co, au64 psz,
                         au32 u1, au32 u2, au32 *out_len)
{
    if (psz == 0 || psz > A_SQL_BLOB_MAX) { d->oversize++; return 0; }

    au8 *p = malloc(d->page_size);
    au8 *out = malloc((ausize)psz);
    if (!p || !out) { if (p) free(p); if (out) free(out); return 0; }
    if (!read_page(d, pg, p)) { free(p); free(out); return 0; }

    au32 U = d->usable;
    if (U < 40) { free(p); free(out); d->malformed++; return 0; }
    au32 maxL = U - 35;
    au32 minL = ((U - 12) * 32 / 255) - 23;

    au32 local;
    if (psz <= (au64)maxL) local = (au32)psz;
    else {
        local = minL + (au32)((psz - minL) % (U - 4));
        if (local > maxL) local = minL;
    }

    au32 start = co + u1 + u2;
    /* THE F-SQL-1 CHECK. The pre-fix reader copied here unconditionally. */
    if (start > d->page_size || local > d->page_size - start) {
        free(p); free(out); d->malformed++; return 0;
    }
    a_memcpy(out, p + start, local);

    au64 got = local;
    au32 ov = 0;
    if (psz > got) {
        /* the 4-byte overflow pointer follows the local part */
        if (start + local + 4 > d->page_size) {
            free(p); free(out); d->malformed++; return 0;
        }
        ov = a_be32(p + start + local);
    }

    au32 guard = 0;
    while (got < psz && ov) {
        if (++guard > 65536) { d->malformed++; break; }   /* overflow-page loop */
        if (!read_page(d, ov, p)) { free(p); free(out); return 0; }
        au32 nxt = a_be32(p);
        au64 want = psz - got;
        au32 take = (want > (au64)(U - 4)) ? (U - 4) : (au32)want;
        if (4 + take > d->page_size) { free(p); free(out); d->malformed++; return 0; }
        a_memcpy(out + got, p + 4, take);
        got += take;
        ov = nxt;
    }
    free(p);
    if (got != psz) { free(out); d->malformed++; return 0; }
    *out_len = (au32)psz;
    return out;
}

int a_sql_tile_blob(a_sqlite *d, au64 key, au8 **out, au32 *len)
{
    au32 pg, co, u1, u2, plen = 0;
    au64 psz;
    *out = 0; *len = 0;
    if (!find_row(d, key, &pg, &co, &psz, &u1, &u2)) return 0;

    au8 *pl = read_payload(d, pg, co, psz, u1, u2, &plen);
    if (!pl) return 0;

    au64 hs; au32 uh;
    if (!varint(pl, plen, &hs, &uh) || hs > plen) { free(pl); d->malformed++; return 0; }

    au64 st[3] = {0};
    au32 sp = uh;
    for (int i = 0; i < 3; i++) {
        au32 u = 0; au64 v = 0;
        if (!varint(pl + sp, plen - sp, &v, &u) || sp + u > (au32)hs) {
            free(pl); d->malformed++; return 0;
        }
        st[i] = v; sp += u;
    }

    au32 off = (au32)hs;
    for (int i = 0; i < 3; i++) {
        as64 l = st_len(st[i]);
        /* THE F-SQL-2 CHECK: the blob pointer and length handed to the image
         * decoder are validated against the record before use. */
        if (l < 0 || off > plen || (au64)l > (au64)(plen - off)) {
            free(pl); d->malformed++; return 0;
        }
        if (i == 2) {
            if (l == 0) { free(pl); return 0; }
            /* Hand back the whole allocation; the caller frees it. */
            *out = pl; *len = (au32)l;
            /* Move the blob to the front so the caller can free one pointer. */
            for (au32 k = 0; k < (au32)l; k++) pl[k] = pl[off + k];
            return 1;
        }
        off += (au32)l;
    }
    free(pl);
    return 0;
}

/* ---- Phase 2: bounded range existence probe -----------------------------
 * "Does the tiles table hold ANY row whose rowid lies in [lo,hi]?"
 *
 * Zoom discovery asks this once per candidate zoom level, because in the
 * OSMdroid key layout a whole zoom occupies one contiguous rowid range.
 *
 * This is a pure DESCENT, not a search. In an integer-rowid b-tree an interior
 * cell key is the LARGEST rowid in that child's subtree, so the first child
 * whose key >= lo is exactly the subtree holding the smallest rowid >= lo;
 * every earlier subtree is entirely below lo. Descending that one child at
 * each level reaches the leaf containing the smallest rowid >= lo in O(depth)
 * page reads, and a single comparison against hi then settles the question.
 *
 * P2-F (Phase 2 self-review): the first implementation did a breadth-collecting
 * DFS with an explicit 32-entry stack. A REAL tileset is far wider than that -
 * a 20 000-tile database has 134 cells on its root page alone - so the stack
 * overflowed and children were silently dropped, which could report a zoom
 * level as absent when it was present. A descent has no such failure mode: it
 * visits at most one page per level.
 *
 * It FAILS CLOSED: any page it cannot parse ends the walk and reports "no row",
 * never a fabricated one.
 */
int a_sql_range_any(a_sqlite *d, au64 lo, au64 hi, au64 *first)
{
    if (first) *first = 0;
    if (!d || d->fd < 0 || d->tiles_root == 0) return 0;
    if (lo > hi) return 0;
    if (d->page_size < 512 || d->page_size > A_SQL_PAGE_MAX) return 0;

    au8 *p = malloc(d->page_size);
    if (!p) return 0;

    au32 pg = d->tiles_root;
    int  found = 0;
    au64 best = 0;

    for (int depth = 0; depth < A_SQL_MAX_DEPTH; depth++) {
        if (!read_page(d, pg, p)) break;
        au32 typ = p[0];

        if (typ == 5) {                            /* interior table */
            if (12 > d->page_size) { d->malformed++; break; }
            au32 nc = a_be16(p + 3);
            if (nc > (d->page_size - 12) / 2) { d->malformed++; break; }

            au32 chosen = 0;
            for (au32 i = 0; i < nc; i++) {
                au32 co = a_be16(p + 12 + 2 * i);
                if (co == 0 || co + 4 >= d->page_size) { d->malformed++; continue; }
                au64 k; au32 u;
                if (!varint(p + co + 4, d->page_size - co - 4, &k, &u)) { d->malformed++; continue; }
                if (k >= lo) { chosen = a_be32(p + co); break; }
            }
            if (!chosen) {
                /* Every cell key is below lo, so anything >= lo is to the
                 * right of them all. */
                if (8 + 4 > d->page_size) { d->malformed++; break; }
                chosen = a_be32(p + 8);
            }
            if (chosen == 0 || chosen == pg) { d->malformed++; break; }
            pg = chosen;
            continue;
        }

        if (typ == 13) {                           /* leaf table */
            if (8 > d->page_size) { d->malformed++; break; }
            au32 nc = a_be16(p + 3);
            if (nc > (d->page_size - 8) / 2) { d->malformed++; break; }
            for (au32 i = 0; i < nc; i++) {
                au32 co = a_be16(p + 8 + 2 * i);
                if (co == 0 || co >= d->page_size) { d->malformed++; continue; }
                au64 psz, rid; au32 u1, u2;
                if (!varint(p + co, d->page_size - co, &psz, &u1)) { d->malformed++; continue; }
                if (!varint(p + co + u1, d->page_size - co - u1, &rid, &u2)) { d->malformed++; continue; }
                (void)psz;
                if (rid < lo) continue;            /* rowids ascend */
                if (rid <= hi) { best = rid; found = 1; }
                break;                             /* first >= lo settles it */
            }
            break;
        }

        d->malformed++;                            /* not a table b-tree page */
        break;
    }

    free(p);
    if (found && first) *first = best;
    if (!found) d->not_found++;
    return found;
}
