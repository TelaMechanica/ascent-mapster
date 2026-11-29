#!/usr/bin/env python3
"""make_tile_corpus.py — build the Phase 2 tile-paging SQLite fixtures.

Uses Python's sqlite3 with the GENUINE ATAK/OSMdroid schema, exactly as the
Phase 1 fixtures were built, so tests/test_tiles.c exercises real b-tree
traversal, real record headers and real overflow chains rather than a
hand-rolled approximation.

Run from the package root:   python3 tests/make_tile_corpus.py

Every fixture is deterministic: the tile payloads are generated from a fixed
formula, so rebuilding produces byte-identical files and the SHA-256 manifest
stays stable.

Tile payload format
-------------------
These are NOT real JPEGs. The host tests inject a synthetic decoder (see
tests/test_tiles.c), because JPEG decode on the VRX is done by the device's own
QtGui and is not available - or wanted - on the host. The payload is a tiny
header the synthetic decoder understands:

    "ATST" | w:u16le | h:u16le | seed:u32le

which it expands into a checkerboard whose pixel values are a pure function of
(seed, x, y). That lets a test assert that the pixel at a given viewport
position came from a specific tile, which is what proves the paging maths.
"""
import os
import sqlite3
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.path.dirname(HERE), "test_corpus")

SCHEMA = [
    "CREATE TABLE ATAK_catalog (key integer primary key, path text)",
    "CREATE TABLE ATAK_metadata (key text, value text)",
    "CREATE TABLE android_metadata (locale text)",
    "CREATE TABLE tiles (key integer primary key, provider text, tile BLOB)",
]


def osm_key(z, x, y):
    """OSMdroid/ATAK index: (((z << z) + x) << z) + y."""
    return (((z << z) + x) << z) + y


def tile_blob(w=256, h=256, seed=0):
    return b"ATST" + struct.pack("<HHI", w, h, seed & 0xFFFFFFFF)


def geodetic_xy(z, lat, lon):
    """EPSG:4326 geodetic tile containing lat/lon at zoom z.

    Grid is 2^(z+1) x 2^z; one tile spans 180/2^z degrees on both axes.
    """
    span = 180.0 / (1 << z)
    x = int((lon + 180.0) / span)
    y = int((90.0 - lat) / span)
    return x, y


def build(path, rows, *, schema=SCHEMA, page_size=4096):
    if os.path.exists(path):
        os.unlink(path)
    con = sqlite3.connect(path)
    con.execute("PRAGMA page_size=%d" % page_size)
    con.execute("PRAGMA journal_mode=DELETE")
    for s in schema:
        con.execute(s)
    con.executemany("INSERT INTO tiles (key, provider, tile) VALUES (?,?,?)", rows)
    con.execute("INSERT INTO ATAK_metadata (key,value) VALUES ('name','ascent phase2 fixture')")
    con.commit()
    con.execute("VACUUM")
    con.commit()
    con.close()
    return os.path.getsize(path)


def main():
    os.makedirs(OUT, exist_ok=True)
    made = []

    # ---------------------------------------------------------------- #
    # 1. Multi-zoom, contiguous z12..z16 around the proven bench point.
    #    z15 x56165 y9458 is the exact tile the hardware-proven build used,
    #    so the same geographic point exists at every level here.
    # ---------------------------------------------------------------- #
    LAT, LON = 38.0340, 128.5390
    rows = []
    for z in range(12, 17):
        cx, cy = geodetic_xy(z, LAT, LON)
        # A 5x5 block at each level, which is more than one 600x340 viewport
        # needs at any of them.
        for dy in range(-2, 3):
            for dx in range(-2, 3):
                x, y = cx + dx, cy + dy
                if x < 0 or y < 0:
                    continue
                rows.append((osm_key(z, x, y), "PIXIA",
                             tile_blob(seed=(z * 1000003 + x * 1009 + y))))
    made.append(("sqlite_tiles_multizoom.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_multizoom.sqlite"), rows),
                 "z12..z16, 5x5 tiles per level around 38.034N 128.539E"))

    # ---------------------------------------------------------------- #
    # 2. Non-contiguous zoom levels: 12, 13 and 16 only. Clamping must snap
    #    a request for 14 or 15 onto a level that actually exists.
    # ---------------------------------------------------------------- #
    rows = []
    for z in (12, 13, 16):
        cx, cy = geodetic_xy(z, LAT, LON)
        for dy in range(-1, 2):
            for dx in range(-1, 2):
                x, y = cx + dx, cy + dy
                if x < 0 or y < 0:
                    continue
                rows.append((osm_key(z, x, y), "PIXIA",
                             tile_blob(seed=(z * 7919 + x * 31 + y))))
    made.append(("sqlite_tiles_zoomgaps.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_zoomgaps.sqlite"), rows),
                 "zooms 12, 13 and 16 only - levels 14 and 15 absent"))

    # ---------------------------------------------------------------- #
    # 3. A single level with a deliberate HOLE in the middle and a corrupt
    #    tile, to exercise ragged coverage and decode failure side by side.
    # ---------------------------------------------------------------- #
    z = 15
    cx, cy = geodetic_xy(z, LAT, LON)
    rows = []
    for dy in range(-3, 4):
        for dx in range(-3, 4):
            x, y = cx + dx, cy + dy
            if x < 0 or y < 0:
                continue
            if dx == 0 and dy == 0:
                continue                      # the hole: absent at the centre
            if dx == 1 and dy == 0:
                rows.append((osm_key(z, x, y), "PIXIA", b"NOT-AN-IMAGE-AT-ALL"))
                continue                      # decode must fail, not crash
            if dx == 2 and dy == 0:
                # Claims a size the decoder cannot have produced.
                rows.append((osm_key(z, x, y), "PIXIA", tile_blob(w=4096, h=4096, seed=1)))
                continue
            if dx == -2 and dy == 0:
                rows.append((osm_key(z, x, y), "PIXIA", b""))   # zero-length blob
                continue
            rows.append((osm_key(z, x, y), "PIXIA",
                         tile_blob(seed=(x * 1009 + y))))
    made.append(("sqlite_tiles_ragged.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_ragged.sqlite"), rows),
                 "z15 7x7 with an absent centre tile, a corrupt tile, an "
                 "oversize-claim tile and a zero-length tile"))

    # ---------------------------------------------------------------- #
    # 4. A long east-west corridor at z14, ~100 km wide, for the long-range
    #    movement test. At z14 one tile spans 180/16384 deg = 0.010986 deg;
    #    at 38 N that is about 963 m of longitude, so 110 tiles is ~106 km.
    # ---------------------------------------------------------------- #
    z = 14
    cx, cy = geodetic_xy(z, LAT, LON)
    rows = []
    for dx in range(0, 110):
        for dy in range(-1, 2):
            x, y = cx + dx, cy + dy
            if x < 0 or y < 0:
                continue
            rows.append((osm_key(z, x, y), "PIXIA",
                         tile_blob(seed=(x * 65537 + y))))
    made.append(("sqlite_tiles_corridor.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_corridor.sqlite"), rows),
                 "z14 corridor 110 tiles east x 3 north-south (~106 km)"))

    # ---------------------------------------------------------------- #
    # 5. Southern and western hemisphere, to prove negative lat/lon work.
    # ---------------------------------------------------------------- #
    z = 13
    SLAT, SLON = -33.8688, -70.6693        # southern AND western
    cx, cy = geodetic_xy(z, SLAT, SLON)
    rows = []
    for dy in range(-2, 3):
        for dx in range(-2, 3):
            x, y = cx + dx, cy + dy
            if x < 0 or y < 0:
                continue
            rows.append((osm_key(z, x, y), "PIXIA",
                         tile_blob(seed=(x * 13 + y * 17))))
    made.append(("sqlite_tiles_southwest.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_southwest.sqlite"), rows),
                 "z13 around 33.87S 70.67W - negative latitude and longitude"))

    # ---------------------------------------------------------------- #
    # 6. UNDERSIZED tiles: 128x128 instead of 256x256. These exercise the
    #    decoder stride contract - a decoder that packed rows at the image's
    #    own width instead of A_TILE_PX would shear every one of them.
    # ---------------------------------------------------------------- #
    z = 15
    cx, cy = geodetic_xy(z, LAT, LON)
    rows = []
    for dy in range(-2, 3):
        for dx in range(-2, 3):
            x, y = cx + dx, cy + dy
            if x < 0 or y < 0:
                continue
            rows.append((osm_key(z, x, y), "PIXIA",
                         tile_blob(w=128, h=128, seed=(x * 3 + y * 5))))
    made.append(("sqlite_tiles_small.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_small.sqlite"), rows),
                 "z15 5x5 of 128x128 tiles - half the nominal tile size"))

    # ---------------------------------------------------------------- #
    # 7. A LARGE tileset: deep, wide b-tree across three zoom levels.
    #    This is the shape that broke the first range-probe implementation
    #    (P2-F): its root interior page alone has well over a hundred cells.
    # ---------------------------------------------------------------- #
    rows = []
    for z, count in ((12, 400), (14, 12000), (16, 400)):
        cx, cy = geodetic_xy(z, LAT, LON)
        side = int(count ** 0.5) + 1
        made_n = 0
        for dy in range(side):
            for dx in range(side):
                if made_n >= count:
                    break
                x, y = cx + dx, cy + dy
                rows.append((osm_key(z, x, y), "PIXIA",
                             tile_blob(seed=(z * 101 + x * 7 + y))))
                made_n += 1
    made.append(("sqlite_tiles_large.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_large.sqlite"), rows),
                 "%d tiles over z12/z14/z16 - a multi-level b-tree" % len(rows)))

    # ---------------------------------------------------------------- #
    # 8. A database whose tiles table is EMPTY. It opens, and zoom discovery
    #    must report nothing rather than inventing a level.
    # ---------------------------------------------------------------- #
    made.append(("sqlite_tiles_empty_table.sqlite",
                 build(os.path.join(OUT, "sqlite_tiles_empty_table.sqlite"), []),
                 "valid schema, zero tile rows"))

    w = max(len(n) for n, _, _ in made)
    print("Phase 2 tile fixtures written to %s\n" % OUT)
    for name, size, desc in made:
        print("  %-*s %8d B   %s" % (w, name, size, desc))
    return 0


if __name__ == "__main__":
    sys.exit(main())
