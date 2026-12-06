"""Cheap, ATAK-friendly verify_package default + the opt-in exhaustive audit.

A raw externally-built ATAK/OSMdroid SQLite tile cache must "just work" when
deployed: no every-tile scan, and no requirement for the android_metadata table.
These tests pin that contract and keep the strict audit available via full=True.
"""
import inspect
import sqlite3
import struct
import zlib
from pathlib import Path
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "host"))
import caddx_map_tiles as tiles  # noqa: E402


def png(size=256, r=0, g=0, b=255, a=255):
    """A valid PNG of a given square size (256 is storable; 512 is not)."""
    def chunk(tag, data):
        return (struct.pack('>I', len(data)) + tag + data
                + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff))
    ihdr = struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0)
    idat = zlib.compress((b'\0' + bytes([r, g, b, a]) * size) * size)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', idat) + chunk(b'IEND', b'')


ZOOM = 8   # 256 tiles per axis -- enough grid room for the row counts used here


def _raw_atak_cache(path, *, n=4, bad_index=None, bad_size=512, android_metadata=False,
                    atak_catalog=False):
    """Build a cache the way a native ATAK/OSMdroid export does: a `tiles` table and
    `ATAK_metadata` with a projection, and (deliberately) NO `android_metadata`.

    Keys are tile_key(ZOOM, i, 0) for i in range(n) (ascending), so sqlite returns
    rows in insertion order and row index == i. `bad_index` makes that one tile an
    oversized (non-storable) blob.
    """
    with sqlite3.connect(path) as db:
        db.execute("CREATE TABLE tiles (key integer primary key, provider text, tile BLOB)")
        db.execute("CREATE TABLE ATAK_metadata (key text, value text)")
        db.execute("INSERT INTO ATAK_metadata VALUES (?, ?)",
                   ('projection', tiles.PROJECTION_WEB_MERCATOR))
        if atak_catalog:
            db.execute("CREATE TABLE ATAK_catalog (key integer primary key, path text)")
        if android_metadata:
            db.execute("CREATE TABLE android_metadata (locale text)")
            db.execute("INSERT INTO android_metadata VALUES ('en_US')")
        for i in range(n):
            blob = png(size=bad_size) if i == bad_index else png()
            db.execute("INSERT INTO tiles VALUES (?, ?, ?)",
                       (tiles.tile_key(ZOOM, i, 0), 'raw', blob))
    return Path(path)


# ---- (a) raw ATAK cache WITHOUT android_metadata passes the cheap default -------- #

def test_raw_atak_cache_without_android_metadata_passes(tmp_path):
    path = _raw_atak_cache(tmp_path / 'raw.sqlite', n=6, atak_catalog=True,
                           android_metadata=False)
    result = tiles.verify_package(path)   # cheap default
    assert 'android_metadata' not in result['tables']
    assert result['ok'] is True, result['problems']
    assert result['verified_by'] == 'structure'
    assert result['tiles'] == 6
    assert result['zoom_min'] == ZOOM and result['zoom_max'] == ZOOM
    assert result['formats'].get('image/png') == 6
    # The full audit WOULD reject the same cache -- it demands android_metadata.
    strict = tiles.verify_package(path, full=True)
    assert strict['ok'] is False
    assert any('android_metadata' in p for p in strict['problems'])


def test_cheap_default_bounds_the_image_check(tmp_path):
    # 200 valid tiles; cheap default samples ~128 at most, never all 200.
    path = _raw_atak_cache(tmp_path / 'big.sqlite', n=200)
    result = tiles.verify_package(path)
    assert result['ok'] is True
    assert result['tiles'] == 200
    assert result['tiles_checked'] < 200
    assert result['tiles_checked'] == result['tiles_sampled']


# ---- (b) a wrong-size (512px) tile in the sample is still rejected ---------------- #

def test_wrong_size_tile_in_sample_is_rejected(tmp_path):
    # Small cache: every tile is in the bounded sample, so the 512px tile is checked.
    path = _raw_atak_cache(tmp_path / 'wrong.sqlite', n=4, bad_index=2, bad_size=512)
    result = tiles.verify_package(path)
    assert result['ok'] is False
    # is_storable rejects a 512px tile as TILE_TOO_LARGE (the renderer cannot resample).
    assert result['bad_reasons'].get('TILE_TOO_LARGE') == 1, result['bad_reasons']
    assert any('cannot draw' in p for p in result['problems']), result['problems']


# ---- (c) the default pass never selects the tile blob in the counting query ------- #

def test_default_counting_query_is_keys_only_source_text():
    src = inspect.getsource(tiles._verify_structure)
    assert 'select key from tiles' in src
    # The every-tile (key + blob) scan must NOT appear in the cheap path.
    assert 'select key, tile from tiles' not in src


def test_default_counting_query_is_keys_only_behavioural(tmp_path, monkeypatch):
    path = _raw_atak_cache(tmp_path / 'trace.sqlite', n=20)
    seen = []
    real_open = tiles.open_package_readonly

    def traced_open(p):
        conn = real_open(p)
        conn.set_trace_callback(lambda stmt: seen.append(stmt.lower()))
        return conn

    monkeypatch.setattr(tiles, 'open_package_readonly', traced_open)
    result = tiles.verify_package(path)   # cheap default
    assert result['ok'] is True

    joined = '\n'.join(seen)
    # The counting pass ran, keys-only.
    assert any(s.strip() == 'select key from tiles' for s in seen), seen
    # No full (key + blob) scan was ever issued in the cheap default.
    assert 'select key, tile from tiles' not in joined
    # Blobs only ever come off disk via the bounded per-key sample.
    blob_reads = [s for s in seen if 'tile from tiles where key' in s]
    assert 0 < len(blob_reads) <= result['tiles_sampled']


# ---- (d) full=True still does the exhaustive scan -------------------------------- #

def test_full_scan_catches_a_tile_the_cheap_sample_misses(tmp_path):
    # Bad tile at x=5 of 10. _sample_keys(keys, 3) -> indices {0, 9}, so x=5 is NOT
    # sampled: the cheap gate (sample size 3) passes, the exhaustive audit fails.
    path = _raw_atak_cache(tmp_path / 'miss.sqlite', n=10, bad_index=5, bad_size=512,
                           android_metadata=True, atak_catalog=True)

    cheap = tiles.verify_package(path, sample_limit=3)   # cheap, tiny sample
    assert cheap['verified_by'] == 'structure'
    assert cheap['ok'] is True, cheap['problems']       # the bad tile was not sampled

    full = tiles.verify_package(path, full=True)         # every tile
    assert full['verified_by'] == 'full'
    assert full['ok'] is False
    assert full['tiles_checked'] == full['tiles'] == 10  # every tile image-checked
    assert full['bad_reasons'].get('TILE_TOO_LARGE') == 1, full['bad_reasons']


def test_full_scan_accepts_a_complete_built_package(tmp_path):
    path = _raw_atak_cache(tmp_path / 'ok.sqlite', n=8, android_metadata=True,
                           atak_catalog=True)
    full = tiles.verify_package(path, full=True)
    assert full['ok'] is True, full['problems']
    assert full['tiles_checked'] == full['tiles'] == 8


# ---- ingest keeps adding metadata and no longer full-scans ----------------------- #

def test_ingest_adds_metadata_and_passes_without_android_metadata(tmp_path):
    src = _raw_atak_cache(tmp_path / 'incoming.sqlite', n=5, atak_catalog=False,
                          android_metadata=False)
    dest_dir = tmp_path / 'maps'
    result = tiles.ingest_external_sqlite(src, dest_dir)
    assert result['ok'] is True
    dest = Path(result['path'])
    with sqlite3.connect(dest) as db:
        tables = {r[0] for r in db.execute(
            "select name from sqlite_master where type='table'")}
        assert 'android_metadata' in tables           # ingest added it
        assert db.execute("select count(*) from android_metadata").fetchone()[0] == 1
        meta = dict(db.execute("select key, value from ATAK_metadata"))
    assert meta.get('tile_count') == '5'
    assert meta.get('projection') == tiles.PROJECTION_WEB_MERCATOR


def test_ingest_rejects_an_unsupported_tile(tmp_path):
    src = _raw_atak_cache(tmp_path / 'incoming.sqlite', n=4, bad_index=1, bad_size=512)
    with pytest.raises(tiles.MapTileError) as exc:
        tiles.ingest_external_sqlite(src, tmp_path / 'maps')
    assert exc.value.code == 'IMPORT_TILES_UNSUPPORTED'
