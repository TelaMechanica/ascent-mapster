"""Build ATAK/OSMdroid tile packages for the VRX moving map.

The VRX map engine reads a SQLite store whose schema and key packing are its own,
not MBTiles. Both were read out of the engine source and verified against its test
fixtures:

    CREATE TABLE tiles (key INTEGER PRIMARY KEY, provider TEXT, tile BLOB)
    CREATE TABLE ATAK_metadata (key TEXT, value TEXT)
    CREATE TABLE ATAK_catalog (key INTEGER PRIMARY KEY, path TEXT)
    CREATE TABLE android_metadata (locale TEXT)

    key = (((z << z) + x) << z) + y          -- ascent_sqlite.c a_sql_tile_key

`a_tiles_key_range` gives each zoom a disjoint key range, which is how the engine
**discovers** which zooms a file contains. It does not read min/max zoom from
metadata. So a manifest's declared zoom range is a claim about the file that must
agree with what is actually in the table, and this module derives it from the rows
rather than from the request.

Source definitions are ATAK `customMapSource` XML: a URL template with `{$x}`,
`{$y}`, `{$z}` (and sometimes `{$q}` quadkey or `{$serverpart}`), a zoom range and
a tile type. **They contain no tile data** -- building a package means fetching.

--------------------------------------------------------------------------------
WHAT THIS MODULE REFUSES TO DO
--------------------------------------------------------------------------------

* **Build without a size budget.** Tile count goes up 4x per zoom level, so the
  difference between a 12 MB package and a 1.5 GB one is two clicks on a slider.
  The estimate is computed before a single byte is fetched and the build stops if
  it does not fit.
* **Exceed 100 km on the longest side.** An operator-set geometry guard, separate
  from the size budget: a 70 km square is only 100 km corner to corner but is
  11 GB at z18. The km cap bounds the shape; the budget bounds the cost.
* **Claim a zoom range it did not achieve.** Providers have holes, and a 404 is
  normal rather than fatal. The manifest reports what was stored, including which
  tiles were missing.
"""

from __future__ import annotations

import hashlib
import json
import math
import re
import shutil
import sqlite3
import urllib.parse

import caddx_tile_image as tileimg
import time
import urllib.error
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path

EARTH_CIRCUMFERENCE_M = 40075016.686

# Geometry guard. Not a size guard -- see the module docstring.
MAX_SIDE_KM = 100.0
WARN_SIDE_KM = 60.0

# Used only for the pre-fetch estimate; the real figure comes from the fetch.
ASSUMED_TILE_BYTES = 25 * 1024

ZOOM_MIN, ZOOM_MAX = 0, 22

USER_AGENT = "AscentControl/0.9 (map tile packager; contact via device operator)"


def _package_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as package:
        for block in iter(lambda: package.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


class MapTileError(RuntimeError):
    def __init__(self, code: str, message: str, evidence=None):
        super().__init__(message)
        self.code = code
        self.evidence = evidence or {}


# --------------------------------------------------------------------------- #
# Source definitions
# --------------------------------------------------------------------------- #

# Web Mercator bounds, for building WMS BBOX values.
_MERC_MAX = 20037508.342789244


def tile_bbox_3857(z: int, x: int, y: int) -> tuple[float, float, float, float]:
    """(minx, miny, maxx, maxy) of a tile in EPSG:3857 metres."""
    span = 2 * _MERC_MAX / (2 ** z)
    minx = -_MERC_MAX + x * span
    maxy = _MERC_MAX - y * span
    return minx, maxy - span, minx + span, maxy


class MapSource:
    """One ATAK map source.

    Covers both shapes in the supplied set. `customMapSource` is a slippy XYZ
    template. `customWmsMapSource` is a WMS endpoint, and its tiles are built as
    GetMap requests over the tile's own EPSG:3857 bounding box -- the five WMS
    sources here include the openly licensed Canadian and German basemaps, so
    skipping them would cut the usable set roughly in half.

    `customMultiLayerMapSource` is **not** supported: it composites several layers
    and the compositing rule is not expressed in the file.
    """

    def __init__(self, name, url, min_zoom, max_zoom, tile_type, background=None,
                 wms_layers=None, wms_version=None, wms_srs=None):
        self.name = name
        self.url = url
        self.min_zoom = int(min_zoom)
        self.max_zoom = int(max_zoom)
        self.tile_type = (tile_type or 'jpg').lower()
        self.background = background
        self.wms_layers = wms_layers
        self.wms_version = wms_version or '1.1.1'
        self.wms_srs = wms_srs or 'EPSG:3857'

    @property
    def is_wms(self) -> bool:
        return self.wms_layers is not None

    @property
    def server_parts(self) -> list[str]:
        """Sub-domains for a `{$serverpart}` template, if it uses one."""
        return ['a', 'b', 'c'] if '{$serverpart}' in self.url else []

    def tile_url(self, z: int, x: int, y: int) -> str:
        if self.is_wms:
            minx, miny, maxx, maxy = tile_bbox_3857(z, x, y)
            fmt = 'image/png' if self.tile_type.lower() == 'png' else 'image/jpeg'
            # 1.3.0 renamed SRS to CRS. For EPSG:3857 the axis order is x,y in both,
            # so only the parameter name changes.
            axis = 'CRS' if self.wms_version.startswith('1.3') else 'SRS'
            sep = '' if self.url.endswith(('?', '&')) else ('&' if '?' in self.url else '?')
            return (f'{self.url}{sep}SERVICE=WMS&VERSION={self.wms_version}'
                    f'&REQUEST=GetMap&LAYERS={self.wms_layers}&STYLES='
                    f'&{axis}={self.wms_srs}'
                    f'&BBOX={minx:.6f},{miny:.6f},{maxx:.6f},{maxy:.6f}'
                    f'&WIDTH=256&HEIGHT=256&FORMAT={fmt}&TRANSPARENT=FALSE')
        u = self.url
        if '{$serverpart}' in u:
            parts = self.server_parts
            u = u.replace('{$serverpart}', parts[(x + y) % len(parts)])
        if '{$q}' in u:
            u = u.replace('{$q}', quadkey(z, x, y))
        return (u.replace('{$z}', str(z)).replace('{$x}', str(x))
                 .replace('{$y}', str(y)))

    def describe(self) -> dict:
        return {'name': self.name, 'url': self.url, 'min_zoom': self.min_zoom,
                'max_zoom': self.max_zoom, 'tile_type': self.tile_type,
                'uses_quadkey': '{$q}' in self.url,
                'server_parts': self.server_parts,
                'kind': 'wms' if self.is_wms else 'xyz',
                'wms_layers': self.wms_layers,
                'wms_version': self.wms_version if self.is_wms else None}


def parse_source(xml_text: str) -> MapSource:
    """Parse one customMapSource XML document."""
    try:
        root = ET.fromstring(xml_text.strip())
    except ET.ParseError as e:
        raise MapTileError('SOURCE_NOT_XML', f'not parseable as XML: {e}') from None
    if root.tag not in ('customMapSource', 'customWmsMapSource'):
        raise MapTileError(
            'SOURCE_WRONG_ROOT',
            f'root element is <{root.tag}>. Supported: <customMapSource> (slippy XYZ) '
            f'and <customWmsMapSource>. <customMultiLayerMapSource> composites '
            f'several layers and the compositing rule is not in the file, so it is '
            f'refused rather than guessed at.',
            {'root': root.tag})

    def txt(tag, default=None):
        el = root.find(tag)
        if el is None or el.text is None:
            if default is None:
                raise MapTileError('SOURCE_MISSING_FIELD', f'<{tag}> is missing')
            return default
        # Several of these sources wrap the URL in CDATA with surrounding whitespace.
        return el.text.strip()

    wms = root.tag == 'customWmsMapSource'
    return MapSource(name=txt('name'), url=txt('url'),
                     min_zoom=txt('minZoom', '0'), max_zoom=txt('maxZoom', '20'),
                     tile_type=txt('tileType', 'jpg'),
                     background=txt('backgroundColor', '#000000'),
                     wms_layers=txt('layers') if wms else None,
                     wms_version=txt('version', '1.1.1') if wms else None,
                     wms_srs=txt('coordinatesystem', 'EPSG:3857') if wms else None)


def load_sources(directory) -> dict[str, MapSource]:
    """Every parseable customMapSource under a directory tree, keyed by name."""
    out: dict[str, MapSource] = {}
    for path in sorted(Path(directory).rglob('*.xml')):
        try:
            src = parse_source(path.read_text(encoding='utf-8', errors='ignore'))
        except MapTileError:
            continue
        out[src.name] = src
    return out


# --------------------------------------------------------------------------- #
# Tile geometry
# --------------------------------------------------------------------------- #

def lonlat_to_tile(lat: float, lon: float, z: int) -> tuple[int, int]:
    """Web Mercator (EPSG:3857) slippy tile containing a point."""
    lat = max(-85.05112878, min(85.05112878, lat))
    n = 2 ** z
    x = int((lon + 180.0) / 360.0 * n)
    r = math.radians(lat)
    y = int((1.0 - math.asinh(math.tan(r)) / math.pi) / 2.0 * n)
    return max(0, min(n - 1, x)), max(0, min(n - 1, y))


def tile_to_lonlat(x: int, y: int, z: int) -> tuple[float, float]:
    """North-west corner of a tile."""
    n = 2 ** z
    lon = x / n * 360.0 - 180.0
    lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * y / n))))
    return lat, lon


def quadkey(z: int, x: int, y: int) -> str:
    """Bing-style quadkey, for sources whose template uses `{$q}`."""
    out = []
    for i in range(z, 0, -1):
        digit = 0
        mask = 1 << (i - 1)
        if x & mask:
            digit += 1
        if y & mask:
            digit += 2
        out.append(str(digit))
    return ''.join(out)


def tile_key(z: int, x: int, y: int) -> int:
    """The engine's own packing: ascent_sqlite.c a_sql_tile_key."""
    return (((z << z) + x) << z) + y


def key_range(z: int) -> tuple[int, int]:
    """The disjoint key range a zoom occupies. ascent_tiles.c a_tiles_key_range."""
    base = (z << z) << z
    return base, base + (((1 << (z + 1)) - 1) << z) + (1 << z) - 1


def key_split(key: int) -> tuple[int, int, int] | None:
    """Recover (z, x, y). The inverse the engine uses to discover zooms."""
    for z in range(ZOOM_MIN, ZOOM_MAX + 1):
        lo, hi = key_range(z)
        if lo <= key <= hi:
            r = key - lo
            return z, r >> z, r & ((1 << z) - 1)
    return None


def metres_per_tile(lat: float, z: int) -> float:
    return EARTH_CIRCUMFERENCE_M * math.cos(math.radians(lat)) / (2 ** z)


# --------------------------------------------------------------------------- #
# Selection
# --------------------------------------------------------------------------- #

class Rectangle:
    """The selection. A square by default; stretch it and it becomes a corridor.

    Held as a centre plus width/height in km rather than as a bounding box,
    because that is how it is driven: drag a point, then size the box around it.
    """

    def __init__(self, lat: float, lon: float, width_km: float, height_km: float | None = None):
        if not -85.05 <= lat <= 85.05:
            raise MapTileError('CENTRE_OUT_OF_RANGE',
                               f'latitude {lat} is outside Web Mercator coverage')
        if not -180 <= lon <= 180:
            raise MapTileError('CENTRE_OUT_OF_RANGE', f'longitude {lon} is out of range')
        height_km = width_km if height_km is None else height_km
        if width_km <= 0 or height_km <= 0:
            raise MapTileError('RECT_EMPTY', 'the selection has no area')
        longest = max(width_km, height_km)
        if longest > MAX_SIDE_KM:
            raise MapTileError(
                'RECT_TOO_LARGE',
                f'the longest side is {longest:.1f} km; the limit is '
                f'{MAX_SIDE_KM:.0f} km. Split a longer route into overlapping '
                f'packages rather than raising this.',
                {'longest_km': longest, 'limit_km': MAX_SIDE_KM})
        self.lat, self.lon = float(lat), float(lon)
        self.width_km, self.height_km = float(width_km), float(height_km)

    @property
    def warnings(self) -> list[str]:
        longest = max(self.width_km, self.height_km)
        out = []
        if longest > WARN_SIDE_KM:
            out.append(f'the longest side is {longest:.1f} km, beyond the '
                       f'{WARN_SIDE_KM:.0f} km that covers a typical FPV corridor')
        return out

    def bounds(self) -> tuple[float, float, float, float]:
        """(south, west, north, east) in degrees."""
        dlat = (self.height_km * 1000) / 111320.0 / 2
        dlon = (self.width_km * 1000) / (111320.0 * math.cos(math.radians(self.lat))) / 2
        return (self.lat - dlat, self.lon - dlon, self.lat + dlat, self.lon + dlon)

    def tiles_at(self, z: int):
        """Every (x, y) covering the rectangle at one zoom."""
        s, w, n, e = self.bounds()
        x0, y0 = lonlat_to_tile(n, w, z)
        x1, y1 = lonlat_to_tile(s, e, z)
        for x in range(min(x0, x1), max(x0, x1) + 1):
            for y in range(min(y0, y1), max(y0, y1) + 1):
                yield x, y

    def count_at(self, z: int) -> int:
        s, w, n, e = self.bounds()
        x0, y0 = lonlat_to_tile(n, w, z)
        x1, y1 = lonlat_to_tile(s, e, z)
        return (abs(x1 - x0) + 1) * (abs(y1 - y0) + 1)

    def describe(self) -> dict:
        s, w, n, e = self.bounds()
        return {'centre': {'lat': self.lat, 'lon': self.lon},
                'width_km': self.width_km, 'height_km': self.height_km,
                'bounds': {'south': s, 'west': w, 'north': n, 'east': e},
                'warnings': self.warnings}


# --------------------------------------------------------------------------- #
# Deployment size thresholds
#
# These describe the CURRENT /tmp development deployment on the VRX, and nothing
# else. They are NOT properties of the map format and must not be treated as
# permanent: production persistent-storage limits are to be defined separately
# after the MAX storage survey. The names say "DEV_TMPFS" so a later reader cannot
# mistake them for a format constraint.
# --------------------------------------------------------------------------- #
DEV_TMPFS_WARN_BYTES = 150 * 1024 * 1024
DEV_TMPFS_STRONG_WARN_BYTES = 300 * 1024 * 1024
DEV_TMPFS_CEILING_BYTES = int(469.5 * 1024 * 1024)

# Measured, not assumed. Two packages from different providers with very different
# tile sizes (Canada Toporama z12-15, OpenTopoMap z11-13) both came out at 5.6%
# over the sum of their tile blobs -- SQLite page overhead plus the schema and
# metadata rows. Re-measure if the schema changes.
SQLITE_OVERHEAD_RATIO = 1.056


def sqlite_size_estimate(tile_bytes_total: int) -> int:
    """Final .sqlite size for a given weight of tile blobs."""
    return int(round(tile_bytes_total * SQLITE_OVERHEAD_RATIO))


def deployment_assessment(sqlite_bytes: int) -> dict:
    """
    How this package sits against the current /tmp development deployment.

    Deliberately advisory and deliberately scoped. It reports a level and says what
    the number refers to, rather than blocking a build on a limit that belongs to
    one temporary deployment target.
    """
    mb = sqlite_bytes / 1048576
    if sqlite_bytes >= DEV_TMPFS_CEILING_BYTES:
        level, message = "over_ceiling", (
            f"{mb:.0f} MB is at or above the ~469.5 MiB tmpfs ceiling of the current "
            "/tmp deployment. Do not plan a package this size for it.")
    elif sqlite_bytes >= DEV_TMPFS_STRONG_WARN_BYTES:
        level, message = "strong_warning", (
            f"{mb:.0f} MB is well past the 300 MB strong-warning point for the "
            "current /tmp deployment, and leaves little headroom under the "
            "~469.5 MiB tmpfs ceiling.")
    elif sqlite_bytes >= DEV_TMPFS_WARN_BYTES:
        level, message = "warning", (
            f"{mb:.0f} MB is past the 150 MB warning point for the current /tmp "
            "deployment.")
    else:
        level, message = "ok", f"{mb:.0f} MB is within the current /tmp development budget."
    return {
        "level": level, "message": message,
        "sqlite_bytes": sqlite_bytes,
        "warn_bytes": DEV_TMPFS_WARN_BYTES,
        "strong_warn_bytes": DEV_TMPFS_STRONG_WARN_BYTES,
        "ceiling_bytes": DEV_TMPFS_CEILING_BYTES,
        "scope": ("These thresholds describe the CURRENT /tmp development deployment "
                  "only. They are not limits of the map format, and production "
                  "persistent-storage limits will be defined separately after the "
                  "MAX storage survey."),
    }


def sample_tile_bytes(source, rect, zoom: int, *, samples: int = 6,
                      fetch=None) -> dict:
    """
    Measure this source's real bytes per tile, instead of assuming one number for
    every provider.

    ASSUMED_TILE_BYTES is a single constant, and the spread between providers makes
    it close to meaningless for sizing: measured on this bench at z10, Canada
    Toporama returned 1,651 bytes, USGS imagery 21,125 and OpenTopoMap 43,788. That
    is a 26x range, so an estimate built on one constant can be wrong by more than an
    order of magnitude in either direction.

    Sampling is at the MAXIMUM zoom because that level is most of the package (each
    level holds 4x the tiles of the one below it), and spread across the rectangle
    because a package that straddles city and ocean has very different tiles in each.

    Returns what it actually measured, including how many tiles were missing, so the
    caller can say "measured" or "assumed" rather than implying a precision it does
    not have.
    """
    fetch = fetch or fetch_tile
    s_, w_, n_, e_ = rect.bounds()
    ax, ay = lonlat_to_tile(n_, w_, zoom)
    bx, by = lonlat_to_tile(s_, e_, zoom)
    x0, x1 = min(ax, bx), max(ax, bx)
    y0, y1 = min(ay, by), max(ay, by)
    points = []
    span_x, span_y = x1 - x0, y1 - y0
    for fx, fy in ((0.5, 0.5), (0.0, 0.0), (1.0, 1.0), (0.0, 1.0), (1.0, 0.0),
                   (0.25, 0.75), (0.75, 0.25), (0.5, 0.0)):
        px = x0 + int(round(span_x * fx))
        py = y0 + int(round(span_y * fy))
        if (px, py) not in points:
            points.append((px, py))
        if len(points) >= samples:
            break

    sizes, missing, errors = [], 0, 0
    for px, py in points:
        try:
            data = fetch(source, zoom, px, py)
        except MapTileError:
            errors += 1
            continue
        if data is None:
            missing += 1
            continue
        sizes.append(len(data))

    if not sizes:
        # All-missing and all-erroring are different findings and must not be
        # collapsed. A provider that answers "no tile" everywhere in the rectangle
        # has no coverage there -- discovered here in seconds instead of after a
        # build that stores nothing. (Measured: USGS imagery returns no tiles over
        # Ottawa; it is a US layer.)
        if missing and not errors:
            note = ('This source returned no tile anywhere in this rectangle. It '
                    'almost certainly has no coverage here -- check the area or '
                    'pick another source. A build would store nothing.')
            code = 'no_coverage'
        elif errors:
            note = (f'Every sample failed ({errors} error(s)). The provider may be '
                    'unreachable or refusing requests; the size below is a generic '
                    'assumption.')
            code = 'unreachable'
        else:
            note = ('No tile could be sampled, so the size below uses the generic '
                    'assumption and may be wrong by an order of magnitude.')
            code = 'unsampled'
        return {'measured': False, 'finding': code, 'zoom': zoom,
                'attempted': len(points), 'missing': missing, 'errors': errors,
                'mean_bytes': None, 'note': note}
    mean = int(round(sum(sizes) / len(sizes)))
    return {'measured': True, 'finding': 'partial' if missing else 'ok',
            'zoom': zoom, 'attempted': len(points),
            'samples': len(sizes), 'missing': missing, 'errors': errors,
            'mean_bytes': mean, 'min_bytes': min(sizes), 'max_bytes': max(sizes),
            'note': (f'Measured from {len(sizes)} real tile(s) at zoom {zoom}: '
                     f'{min(sizes):,}-{max(sizes):,} bytes, mean {mean:,}.')}


def estimate(rect: Rectangle, zmin: int, zmax: int,
             tile_bytes: int = ASSUMED_TILE_BYTES) -> dict:
    """Tile count and size, per zoom, before anything is fetched."""
    if zmin > zmax:
        raise MapTileError('ZOOM_RANGE_INVERTED', f'zmin {zmin} is above zmax {zmax}')
    if not (ZOOM_MIN <= zmin and zmax <= ZOOM_MAX):
        raise MapTileError('ZOOM_OUT_OF_RANGE', f'zoom must lie in {ZOOM_MIN}..{ZOOM_MAX}')
    per_zoom = []
    total = 0
    for z in range(zmin, zmax + 1):
        n = rect.count_at(z)
        total += n
        per_zoom.append({'zoom': z, 'tiles': n, 'bytes': n * tile_bytes})
    top = per_zoom[-1]['tiles']
    bottom = per_zoom[0]['tiles']
    return {'zmin': zmin, 'zmax': zmax, 'tiles': total,
            'bytes': total * tile_bytes, 'per_zoom': per_zoom,
            'tile_bytes': tile_bytes,
            'assumed_tile_bytes': tile_bytes,
            'rectangle': rect.describe(),
            # The single most useful thing to show: what one more level costs.
            'next_zoom_multiplier': 4,
            # Exact, not "roughly": each level holds 4x the tiles of the one below,
            # so the top level is most of the package and the bottom is a rounding
            # error. Stating the real share beats advising in generalities.
            'top_zoom_share': round(top / total, 4) if total else 0.0,
            'bottom_zoom_share': round(bottom / total, 6) if total else 0.0,
            'one_more_zoom_bytes': top * 4 * tile_bytes,
            # The pre-scrape figures, all six, so the operator sees the whole bill
            # before a single tile is fetched: bounds and zoom range come from
            # `rectangle` and zmin/zmax, tiles per zoom from `per_zoom`, the total
            # from `tiles`, the download from `bytes`, and the final file from the
            # measured SQLite overhead rather than a guess.
            'download_bytes': total * tile_bytes,
            'sqlite_bytes': sqlite_size_estimate(total * tile_bytes),
            'sqlite_overhead_ratio': SQLITE_OVERHEAD_RATIO}


def fits_budget(est: dict, budget_bytes: int) -> dict:
    over = est['bytes'] > budget_bytes
    advice = None
    if over:
        for z in range(est['zmax'] - 1, est['zmin'] - 1, -1):
            trial = sum(e['bytes'] for e in est['per_zoom'] if e['zoom'] <= z)
            if trial <= budget_bytes:
                advice = (f"drop the maximum zoom to {z} and it fits "
                          f"({trial / 1048576:.0f} MB)")
                break
        else:
            advice = 'reduce the area, or raise the budget'
    return {'fits': not over, 'budget_bytes': budget_bytes,
            'estimated_bytes': est['bytes'],
            'over_by_bytes': max(0, est['bytes'] - budget_bytes),
            'advice': advice}


# --------------------------------------------------------------------------- #
# Fetch and pack
# --------------------------------------------------------------------------- #

def detect_format(blob: bytes) -> str:
    """Sniff the real format. The ATAK `tileType` field is not reliable."""
    if blob[:2] == b'\xff\xd8':
        return 'jpeg'
    if blob[:8] == b'\x89PNG\r\n\x1a\n':
        return 'png'
    if blob[:4] in (b'RIFF',):
        return 'webp'
    return 'unknown'


SCHEMA = (
    "CREATE TABLE tiles (key integer primary key, provider text, tile BLOB)",
    "CREATE TABLE ATAK_metadata (key text, value text)",
    "CREATE TABLE ATAK_catalog (key integer primary key, path text)",
    "CREATE TABLE android_metadata (locale text)",
)


def fetch_tile(source: MapSource, z: int, x: int, y: int, *,
               timeout: float = 20.0, opener=None) -> bytes | None:
    """One tile, or None where the provider legitimately has no tile.

    None means ABSENT, and only 404 and 204 mean that: a hole in the data, which
    the sampler is entitled to read as "no coverage here".

    403 used to be in that set and is not. 403 is the provider refusing YOU --
    a rate limit, a User-Agent block, a key that is required or expired -- and
    nothing about the data. Counting it as absent made a throttled provider look
    like an empty one, and the sampler then told the operator, with confidence,
    that the source "almost certainly has no coverage here -- check the area or
    pick another source". That sends them to change the area when the repair is
    to wait, slow down, or supply a key. It also let a build that was blocked out
    of every tile finish as a success storing nothing.

    It now raises like any other non-2xx, so the sampler reports "the provider
    may be unreachable or refusing requests" and a build retries and then fails
    loudly rather than shipping an empty package.
    """
    url = source.tile_url(z, x, y)
    req = urllib.request.Request(url, headers={'User-Agent': USER_AGENT})
    try:
        open_fn = opener or urllib.request.urlopen
        with open_fn(req, timeout=timeout) as r:
            return r.read()
    except urllib.error.HTTPError as e:
        if e.code in (404, 204):
            return None
        raise MapTileError('TILE_HTTP_ERROR', f'{url} returned {e.code}',
                           {'z': z, 'x': x, 'y': y, 'status': e.code}) from None
    except Exception as e:
        raise MapTileError('TILE_FETCH_FAILED', f'{url}: {type(e).__name__}: {e}',
                           {'z': z, 'x': x, 'y': y}) from None


# ---- projection contract -------------------------------------------------
# Stable strings written into the package and read by the deploy layer. They
# are the wire contract between this builder and the VRX engine: Ascent Control
# never sees the engine's internal enum, and the engine never guesses.
#
# THIS BUILDER ALWAYS PRODUCES WEB MERCATOR, because deg2num() below is
# (lon+180)/360 and asinh(tan(lat)) -- the slippy-map scheme every bundled
# source serves. The constant is tied to that maths, not to the provider name.
PROJECTION_WEB_MERCATOR = 'EPSG:3857'
PROJECTION_GEODETIC = 'EPSG:4326'
SUPPORTED_PROJECTIONS = (PROJECTION_GEODETIC, PROJECTION_WEB_MERCATOR)


def package_projection(meta: dict) -> str:
    """The projection a package declares.

    An older package predates the field entirely. Those are the ATAK/OSMdroid
    fixtures, which are geodetic, and the fixture in this project declares
    srid=4326 -- so absence is read as geodetic rather than refused, and an
    explicit srid is honoured. Anything present but unrecognised FAILS CLOSED:
    drawing a package in the wrong projection puts the aircraft in the wrong
    place, which is worse than refusing to draw it.
    """
    # ATAK_metadata is a key/value table with no type discipline: a real
    # fixture in this project stores srid as an INTEGER and others store it as
    # text. Coercing here is not laxness -- the alternative was an
    # AttributeError reaching the operator as a raw Python traceback in place
    # of a deploy result. Observed on the bench 2026-10-04.
    declared = str(meta.get('projection') or '').strip()
    if not declared:
        srid = str(meta.get('srid') if meta.get('srid') is not None else '').strip()
        if srid in ('', '4326'):
            return PROJECTION_GEODETIC
        if srid == '3857':
            return PROJECTION_WEB_MERCATOR
        raise MapTileError('PROJECTION_UNSUPPORTED',
                           f'the package declares srid {srid!r}, which this build '
                           f'cannot draw', {'supported': list(SUPPORTED_PROJECTIONS)})
    if declared not in SUPPORTED_PROJECTIONS:
        raise MapTileError('PROJECTION_UNSUPPORTED',
                           f'the package declares projection {declared!r}, which this '
                           f'build cannot draw',
                           {'declared': declared, 'supported': list(SUPPORTED_PROJECTIONS)})
    return declared


def build_package(source: MapSource, rect: Rectangle, zmin: int, zmax: int,
                  out_path, *, budget_bytes: int, provider: str | None = None,
                  fetch=fetch_tile, progress=None, retries: int = 2,
                  pause_s: float = 0.0) -> dict:
    """Fetch and pack. Refuses before fetching if the estimate does not fit."""
    est = estimate(rect, zmin, zmax)
    fit = fits_budget(est, budget_bytes)
    if not fit['fits']:
        raise MapTileError(
            'OVER_BUDGET',
            f"the estimate is {est['bytes'] / 1048576:.0f} MB against a budget of "
            f"{budget_bytes / 1048576:.0f} MB. {fit['advice']}.",
            {'estimate': est, 'budget': fit})

    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    if out_path.exists():
        out_path.unlink()

    provider = provider or source.name
    stored = missing = rejected = 0
    stored_bytes = 0
    reasons: dict[str, int] = {}
    rejected_examples: list = []
    formats: dict[str, int] = {}
    zooms_present: dict[int, int] = {}

    conn = sqlite3.connect(str(out_path))
    try:
        for stmt in SCHEMA:
            conn.execute(stmt)
        conn.execute("INSERT INTO android_metadata (locale) VALUES ('en_US')")
        for z in range(zmin, zmax + 1):
            for x, y in rect.tiles_at(z):
                blob = None
                for attempt in range(retries + 1):
                    try:
                        blob = fetch(source, z, x, y)
                        break
                    except MapTileError:
                        if attempt == retries:
                            raise
                        time.sleep(0.5 * (attempt + 1))
                if blob is None:
                    missing += 1
                    continue
                # Validate against the renderer's storage contract before writing.
                # A tile that is the wrong size, the wrong container, truncated, or
                # a provider error page served with HTTP 200 is recorded as REJECTED
                # and left out -- never stretched, never stored to be discovered as
                # a blank square on the aircraft. (Measured: the PL Ortofoto WMTS
                # layer answers an XML <ExceptionReport> with a success status.)
                ok, info = tileimg.is_storable(blob, source=source.name)
                if not ok:
                    rejected += 1
                    reasons[info['code']] = reasons.get(info['code'], 0) + 1
                    if len(rejected_examples) < 5:
                        rejected_examples.append(
                            {'z': z, 'x': x, 'y': y, **{k: info[k] for k in ('code', 'message')}})
                    continue
                conn.execute("INSERT OR REPLACE INTO tiles (key, provider, tile) "
                             "VALUES (?, ?, ?)", (tile_key(z, x, y), provider, blob))
                stored += 1
                stored_bytes += len(blob)
                formats[detect_format(blob)] = formats.get(detect_format(blob), 0) + 1
                zooms_present[z] = zooms_present.get(z, 0) + 1
                if progress and stored % 50 == 0:
                    progress({'stored': stored, 'missing': missing,
                              'bytes': stored_bytes, 'zoom': z})
                if pause_s:
                    time.sleep(pause_s)
        s, w, n, e = rect.bounds()
        meta = {
            # ---- deployment contract, v1 -------------------------------------
            # The package must be able to say what it is. Until now projection
            # was nowhere in the file: the builder always produced Web Mercator
            # and the engine always assumed geodetic, so a correct package drew
            # nothing and neither side could detect the disagreement.
            #
            # PROJECTION IS EXPLICIT, NEVER INFERRED FROM THE PROVIDER. Provider
            # and projection are separate concepts; a provider can serve either,
            # and guessing from a name is how the next silent mismatch happens.
            'schema_version': '1',
            'projection': PROJECTION_WEB_MERCATOR,
            'tile_size': '256',
            'min_zoom': str(zmin), 'max_zoom': str(zmax),
            'tile_count': str(stored),
            'name': f'{source.name} {rect.width_km:g}x{rect.height_km:g}km',
            'provider': provider, 'source_url': source.url,
            'tile_type': source.tile_type,
            'bounds_south': f'{s:.6f}', 'bounds_west': f'{w:.6f}',
            'bounds_north': f'{n:.6f}', 'bounds_east': f'{e:.6f}',
            'centre_lat': f'{rect.lat:.6f}', 'centre_lon': f'{rect.lon:.6f}',
            'built_by': 'Ascent Control',
            'built_at': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
        }
        conn.executemany("INSERT INTO ATAK_metadata (key, value) VALUES (?, ?)",
                         sorted(meta.items()))
        conn.commit()
    finally:
        conn.close()

    if stored == 0:
        out_path.unlink(missing_ok=True)
        # Separate the two causes: a source with no coverage here, and a source
        # whose tiles this renderer cannot store. They need different actions.
        if rejected and not missing:
            raise MapTileError(
                'ALL_TILES_REJECTED',
                f'every tile failed the renderer storage contract ({reasons}); the '
                'package was not written',
                {'rejected': rejected, 'reasons': reasons,
                 'examples': rejected_examples})
        raise MapTileError('NO_TILES_STORED',
                           'every tile was missing; the package was not written',
                           {'missing': missing, 'rejected': rejected,
                            'reasons': reasons})

    digest = _package_sha256(out_path)
    rejection = {'rejected': rejected, 'reasons': reasons,
                 'examples': rejected_examples}
    # Zoom range is DERIVED from what was stored, never from the request: the
    # engine discovers zooms from the key ranges present, so a declared range that
    # disagrees with the table would be a false claim about the file.
    return {
        'ok': True, 'path': str(out_path), 'sha256': digest,
        'file_bytes': out_path.stat().st_size,
        'tiles_stored': stored, 'tiles_missing': missing,
        'tiles_rejected': rejected, 'rejection': rejection,
        'tile_bytes': stored_bytes,
        'zoom_min': min(zooms_present), 'zoom_max': max(zooms_present),
        'zooms': {str(k): v for k, v in sorted(zooms_present.items())},
        'requested_zoom_min': zmin, 'requested_zoom_max': zmax,
        'source': source.describe(), 'rectangle': rect.describe(),
        # Detected, not declared. USGS declares png in its ATAK XML and serves
        # JPEG; the engine sniffs the magic so it does not care, but a manifest
        # that repeated the declaration would be wrong.
        'formats_detected': formats,
        'declared_tile_type': source.tile_type,
        'estimate': est, 'budget': fit,
        'note': ('Zoom range is derived from the rows actually stored. The engine '
                 'discovers zooms by probing key ranges and does not read them from '
                 'metadata, so a declared range must match the table.'),
    }


def write_manifest(result: dict, path=None) -> str:
    path = Path(path or (Path(result['path']).with_suffix('.manifest.json')))
    path.write_text(json.dumps(result, indent=2, sort_keys=True), encoding='utf-8')
    return str(path)


# How long a reader waits for a writer to finish before giving up.
#
# Python's sqlite3 already defaults to 5000 ms -- NOT zero, which is the C
# library's default and the wrong thing to assume here. So an operator who saw
# "database is locked" on the bench had a writer holding the file for longer
# than five seconds, which means the build was genuinely still running. The
# timeout is raised, but the real fix is upstream: do not read a package whose
# build has not finished. See `build_in_progress` in the deploy path.
READ_BUSY_TIMEOUT_S = 20.0


def open_package_readonly(path):
    """Open a package for reading, waiting out a writer rather than failing.

    Raises a NAMED error if the file really is still held, because "database is
    locked" is a SQLite sentence, not something an operator can act on.
    """
    # Percent-encode the path. Splicing it in raw let a filename containing
    # '?' or '#' change what the URI MEANS -- SQLite then read 'mode=ro' as
    # part of an access-mode value and reported 'no such access mode', which
    # fails closed but names nothing the operator can act on.
    uri = 'file:' + urllib.parse.quote(str(Path(path))) + '?mode=ro'
    conn = sqlite3.connect(uri, uri=True,
                           timeout=READ_BUSY_TIMEOUT_S)
    try:
        conn.execute(f'PRAGMA busy_timeout = {int(READ_BUSY_TIMEOUT_S * 1000)}')
        # Touch the schema now, inside this function, so a lock surfaces here
        # with a useful message instead of somewhere in the middle of a scan.
        conn.execute("select count(*) from sqlite_master").fetchone()
    except sqlite3.OperationalError as e:
        conn.close()
        if 'locked' in str(e).lower() or 'busy' in str(e).lower():
            raise MapTileError(
                'PACKAGE_BUSY',
                'the package is still being written, so it was not read. If a '
                'build is running, wait for it to finish and try again.',
                {'path': str(path), 'waited_seconds': READ_BUSY_TIMEOUT_S}) from None
        conn.close
        raise
    return conn


# The CHEAP structural contract -- the only two tables the VRX map engine actually
# depends on to render an ATAK/OSMdroid cache: `tiles` (the data, with the engine's
# own key packing) and `ATAK_metadata` (the srid package_projection() reads).
# `android_metadata` and `ATAK_catalog` are NOT engine dependencies: `android_metadata`
# is a locale row the Android/OSMdroid tooling (and our own build/deploy layer) adds,
# and `ATAK_catalog` is a provenance index. A raw native ATAK cache that renders fine
# in ATAK routinely ships with only {tiles, ATAK_catalog, ATAK_metadata} and no
# `android_metadata` at all, so requiring it would reject a valid cache.
STRUCTURE_REQUIRED_TABLES = {'tiles', 'ATAK_metadata'}

# The FULL built-package schema. Our builder writes all four; the explicit audit
# route (maps_verify) still demands them.
FULL_REQUIRED_TABLES = {'tiles', 'ATAK_metadata', 'ATAK_catalog', 'android_metadata'}


def _sample_keys(keys: list, sample_tiles: int) -> list:
    """A bounded sample of keys: first N, last N, and a strided middle.

    Covers the two ends (where a truncated build or a bad final zoom shows up) and a
    spread across the middle, without ever being the every-tile scan. Returns at most
    ~`sample_tiles` keys.
    """
    n = len(keys)
    if sample_tiles <= 0 or n <= sample_tiles:
        return list(keys)
    head = sample_tiles // 3
    tail = sample_tiles // 3
    mid = sample_tiles - head - tail
    idx = set(range(head))
    idx.update(range(n - tail, n))
    if mid > 0:
        step = max(1, n // mid)
        idx.update(range(0, n, step))
    return [keys[i] for i in sorted(idx)]


def verify_package(path, *, sample_limit: int = 0, full: bool = False,
                   sample_tiles: int = 128) -> dict:
    """
    Pre-flight a tile package before it is put on hardware, so a failure surfaces
    here instead of as a blank or wrong map on the aircraft with no error anywhere.

    DEFAULT (cheap, ATAK-friendly) -- the behaviour the deploy gates and import use.
    A raw externally-built ATAK/OSMdroid SQLite cache "just works":

      * Required tables are only {tiles, ATAK_metadata} (STRUCTURE_REQUIRED_TABLES),
        NOT `android_metadata`/`ATAK_catalog`. If it renders in ATAK, it renders here.
      * The tile count and zoom levels come from a KEYS-ONLY pass
        (`select key from tiles`). The `tile` BLOB is never read in that pass, so no
        tile bytes come off disk to count -- on a multi-GB cache this is the difference
        between reading a few MB of integers and reading the whole file. It rejects
        only on unkeyed rows or an empty table.
      * Image sanity (256x256 JPEG/PNG, not truncated, not an error page) runs on a
        BOUNDED sample only -- first N, last N, strided middle, ~`sample_tiles` -- via
        `is_storable`, not on every tile.
      * The sha256 is a streaming read, so the file is never loaded into memory.

    `full=True` -- the exhaustive audit. Requires the full built-package schema
    (FULL_REQUIRED_TABLES) and validates EVERY tile blob. Correct for a package we
    just built and the explicit `maps_verify` audit route; too costly as a deploy gate
    on a large raw cache whose tiles already render in ATAK.

    `sample_limit` (> 0) caps how many tiles are image-checked: in `full` mode it is
    the original "check only the first N" cap; in the cheap default it caps the bounded
    sample size. 0 means the default (every tile in `full`, ~`sample_tiles` in cheap).

    Both modes return the SAME dict keys existing callers consume (`ok`, `problems`,
    `metadata`, `sha256`, `tiles`, `zoom_min`, `zoom_max`, `formats`, `tables`,
    `schema_ok`, `tiles_checked`, `zooms`, `dimensions`, `bad_tiles`, `bad_reasons`,
    `file_bytes`, `path`, `deployment`), plus `verified_by`.
    """
    path = Path(path)
    if not path.is_file():
        raise MapTileError('PACKAGE_MISSING', f'{path} does not exist')
    if full:
        return _verify_full(path, sample_limit=sample_limit)
    return _verify_structure(path, sample_tiles=(sample_limit or sample_tiles))


def _verify_full(path: Path, *, sample_limit: int = 0) -> dict:
    """The exhaustive audit: full built-package schema + every tile blob."""
    conn = open_package_readonly(path)
    try:
        tables = {r[0] for r in conn.execute(
            "select name from sqlite_master where type='table'")}
        required = FULL_REQUIRED_TABLES
        schema_ok = required <= tables
        meta = dict(conn.execute("select key, value from ATAK_metadata")) if \
            'ATAK_metadata' in tables else {}

        zooms: dict[int, int] = {}
        formats: dict[str, int] = {}
        dimensions: dict[str, int] = {}
        bad: list = []
        reasons: dict[str, int] = {}
        checked = total = 0
        unkeyed = 0

        # One row at a time, by design. The renderer pages tiles on demand with a
        # bounded cache, so the verifier must not be the thing that requires the
        # whole database in memory.
        for key, blob in conn.execute("select key, tile from tiles"):
            total += 1
            split = key_split(key)
            if split:
                zooms[split[0]] = zooms.get(split[0], 0) + 1
            else:
                unkeyed += 1
            if sample_limit and checked >= sample_limit:
                continue
            checked += 1
            ok, info = tileimg.is_storable(bytes(blob))
            if ok:
                formats[info['format']] = formats.get(info['format'], 0) + 1
                d = f"{info['width']}x{info['height']}"
                dimensions[d] = dimensions.get(d, 0) + 1
            else:
                reasons[info['code']] = reasons.get(info['code'], 0) + 1
                if len(bad) < 10:
                    bad.append({'key': key, 'zoom': split[0] if split else None,
                                **{k: info[k] for k in ('code', 'message')}})
    finally:
        conn.close()

    size = path.stat().st_size
    problems = []
    if not schema_ok:
        problems.append(f"missing table(s): {sorted(required - tables)}")
    if total == 0:
        problems.append('the tiles table is empty')
    if unkeyed:
        problems.append(f'{unkeyed} row(s) have a key the engine cannot decode')
    if reasons:
        problems.append(f'{sum(reasons.values())} tile(s) the renderer cannot draw: {reasons}')
    off_size = {d: n for d, n in dimensions.items() if d != f'{tileimg.ENGINE_TILE_PX}x{tileimg.ENGINE_TILE_PX}'}
    if off_size:
        problems.append(f'tile dimensions other than 256x256: {off_size}')

    return {
        'ok': not problems,
        'path': str(path),
        'file_bytes': size,
        'sha256': _package_sha256(path),
        'schema_ok': schema_ok,
        'tables': sorted(tables),
        'tiles': total,
        'tiles_checked': checked,
        # Discovered, not declared -- the engine probes key ranges and never reads a
        # zoom range out of metadata.
        'zooms': {str(k): v for k, v in sorted(zooms.items())},
        'zoom_min': min(zooms) if zooms else None,
        'zoom_max': max(zooms) if zooms else None,
        'formats': formats,
        'dimensions': dimensions,
        'bad_tiles': bad,
        'bad_reasons': reasons,
        'problems': problems,
        'metadata': meta,
        'deployment': deployment_assessment(size),
        'verified_by': 'full',
    }


def _verify_structure(path: Path, *, sample_tiles: int = 128) -> dict:
    """The cheap, ATAK-friendly default: keys-only count + bounded sample image check."""
    conn = open_package_readonly(path)
    try:
        tables = {r[0] for r in conn.execute(
            "select name from sqlite_master where type='table'")}
        meta = dict(conn.execute("select key, value from ATAK_metadata")) if \
            'ATAK_metadata' in tables else {}

        zooms: dict[int, int] = {}
        unkeyed = 0
        keys: list = []
        if 'tiles' in tables:
            # KEYS-ONLY pass: the `tile` BLOB is deliberately NOT in this select, so
            # counting and zoom discovery never pull tile bytes off disk. On a multi-GB
            # cache this is the difference between reading a few MB of integers and
            # reading the whole file.
            for (key,) in conn.execute("select key from tiles"):
                keys.append(key)
                split = key_split(key)
                if split:
                    zooms[split[0]] = zooms.get(split[0], 0) + 1
                else:
                    unkeyed += 1
        total = len(keys)

        # Image sanity on a bounded sample only.
        formats: dict[str, int] = {}
        dimensions: dict[str, int] = {}
        bad: list = []
        reasons: dict[str, int] = {}
        sample = _sample_keys(keys, sample_tiles)
        for key in sample:
            row = conn.execute("select tile from tiles where key=?", (key,)).fetchone()
            blob = row[0] if row else None
            ok, info = tileimg.is_storable(bytes(blob) if blob is not None else b'')
            if ok:
                formats[info['format']] = formats.get(info['format'], 0) + 1
                d = f"{info['width']}x{info['height']}"
                dimensions[d] = dimensions.get(d, 0) + 1
            else:
                reasons[info['code']] = reasons.get(info['code'], 0) + 1
                split = key_split(key)
                if len(bad) < 10:
                    bad.append({'key': key, 'zoom': split[0] if split else None,
                                **{k: info[k] for k in ('code', 'message')}})
    finally:
        conn.close()

    size = path.stat().st_size
    schema_ok = STRUCTURE_REQUIRED_TABLES <= tables
    problems = []
    if not schema_ok:
        problems.append(f"missing table(s): {sorted(STRUCTURE_REQUIRED_TABLES - tables)}")
    if total == 0:
        problems.append('the tiles table is empty')
    if unkeyed:
        problems.append(f'{unkeyed} row(s) have a key the engine cannot decode')
    if reasons:
        problems.append(
            f'{sum(reasons.values())} sampled tile(s) the renderer cannot draw: {reasons}')
    off_size = {d: n for d, n in dimensions.items()
                if d != f'{tileimg.ENGINE_TILE_PX}x{tileimg.ENGINE_TILE_PX}'}
    if off_size:
        problems.append(f'sampled tile dimensions other than 256x256: {off_size}')

    return {
        'ok': not problems,
        'path': str(path),
        'file_bytes': size,
        'sha256': _package_sha256(path),
        'schema_ok': schema_ok,
        'tables': sorted(tables),
        'tiles': total,
        # How many tiles were actually image-checked -- far fewer than `tiles` on a
        # large cache, which is the point of the cheap gate.
        'tiles_checked': len(sample),
        'tiles_sampled': len(sample),
        # Discovered from key ranges, the way the engine discovers them.
        'zooms': {str(k): v for k, v in sorted(zooms.items())},
        'zoom_min': min(zooms) if zooms else None,
        'zoom_max': max(zooms) if zooms else None,
        'formats': formats,
        'dimensions': dimensions,
        'bad_tiles': bad,
        'bad_reasons': reasons,
        'problems': problems,
        'metadata': meta,
        'srid': meta.get('srid'),
        'deployment': deployment_assessment(size),
        'verified_by': 'structure',
    }


def inspect_package(path) -> dict:
    """Read a built package back the way the engine would see it."""
    conn = open_package_readonly(path)
    try:
        tables = {r[0] for r in conn.execute(
            "select name from sqlite_master where type='table'")}
        zooms: dict[int, int] = {}
        total = 0
        for (key,) in conn.execute("select key from tiles"):
            split = key_split(key)
            if split:
                zooms[split[0]] = zooms.get(split[0], 0) + 1
            total += 1
        meta = dict(conn.execute("select key, value from ATAK_metadata"))
    finally:
        conn.close()
    return {'tables': sorted(tables), 'tiles': total,
            'zooms': {str(k): v for k, v in sorted(zooms.items())},
            'metadata': meta,
            'schema_ok': {'tiles', 'ATAK_metadata', 'ATAK_catalog',
                          'android_metadata'} <= tables}


# --------------------------------------------------------------------------- #
# Import of an externally-produced tile store (ATAK / OSMdroid "cached map")
# --------------------------------------------------------------------------- #
#
# A native ATAK cached map is ALREADY the engine's own format: the same
# `tiles(key, provider, tile)` table, the same (((z<<z)+x)<<z)+y key packing,
# 256 px JPEG tiles, and an ATAK_metadata `srid` that package_projection() reads.
# What a dropped file lacks is only what OUR deploy/verify layer adds: the
# android_metadata table verify_package requires, and the name / tile_count /
# centre / projection keys the deploy path reads. Importing therefore VALIDATES
# the tiles (it never rewrites a tile blob) and NORMALISES the copy to conform,
# rather than loosening verify_package for every package.

_NAME_SAFE = re.compile(r'[^A-Za-z0-9._-]+')


def _sanitize_name(raw: str, fallback: str = 'imported_map') -> str:
    name = _NAME_SAFE.sub('_', (raw or '').strip()).strip('_.')[:64].strip('_.')
    return name or fallback


def _tile_lonlat(z: int, x: int, y: int, projection: str) -> tuple[float, float]:
    """Centre of tile (z, x, y), APPROXIMATE -- it only centres the view, it is
    never used to place tiles (the engine keys those). Web Mercator uses the
    slippy-map inverse; geodetic uses the ATAK 2:1 grid (2^(z+1) cols x 2^z rows)."""
    if projection == PROJECTION_WEB_MERCATOR:
        n = 2.0 ** z
        lon = (x + 0.5) / n * 360.0 - 180.0
        lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * (y + 0.5) / n))))
        return lon, lat
    cols, rows = 2.0 ** (z + 1), 2.0 ** z
    return (x + 0.5) / cols * 360.0 - 180.0, 90.0 - (y + 0.5) / rows * 180.0


def ingest_external_sqlite(src_path, dest_dir, *, sample_tiles: int = 16) -> dict:
    """Validate an external ATAK/OSMdroid .sqlite and normalise a copy into
    ``dest_dir`` as a deployable package.

    Returns the same shape as a built package's manifest. Raises MapTileError with
    a named code on anything it refuses. It NEVER rewrites a tile blob: the tiles
    are the engine's format already, so importing is validate-then-conform, not
    transcode.
    """
    src = Path(src_path)
    if not src.is_file():
        raise MapTileError('IMPORT_FILE_MISSING', f'{src} does not exist')
    if src.suffix.lower() != '.sqlite':
        raise MapTileError('IMPORT_NOT_SQLITE',
                           'only a .sqlite tile store can be imported',
                           {'suffix': src.suffix})

    conn = open_package_readonly(src)
    try:
        tables = {r[0] for r in conn.execute(
            "select name from sqlite_master where type='table'")}
        if 'tiles' not in tables:
            raise MapTileError('IMPORT_NOT_A_TILE_STORE',
                               'the file has no tiles table, so it is not a map tile '
                               'store', {'tables': sorted(tables)})
        cols = {r[1] for r in conn.execute("PRAGMA table_info(tiles)")}
        if not {'key', 'tile'} <= cols:
            raise MapTileError('IMPORT_NOT_A_TILE_STORE',
                               'the tiles table is not in the ATAK/OSMdroid shape '
                               '(needs key and tile columns)', {'columns': sorted(cols)})
        meta = dict(conn.execute("select key, value from ATAK_metadata")) if \
            'ATAK_metadata' in tables else {}
        projection = package_projection(meta)   # raises PROJECTION_UNSUPPORTED on bad srid
        has_provider = 'provider' in cols

        total = unkeyed = 0
        zooms: dict[int, int] = {}
        minx: dict[int, int] = {}; maxx: dict[int, int] = {}
        miny: dict[int, int] = {}; maxy: dict[int, int] = {}
        provider = None
        keys: list = []
        # KEYS-ONLY count/bounds pass: the `tile` BLOB is deliberately NOT selected, so
        # counting, zoom discovery and the bounding box never pull tile bytes off disk.
        # On a multi-GB raw ATAK cache that is the difference between reading a few MB of
        # integers and reading the whole file. Image sanity is a bounded sample below.
        sel = ("select key, provider from tiles" if has_provider
               else "select key from tiles")
        for row in conn.execute(sel):
            if has_provider:
                key, prov = row
            else:
                (key,) = row; prov = None
            total += 1
            split = key_split(key)
            if not split:
                unkeyed += 1
                continue
            z, x, y = split
            keys.append(key)
            zooms[z] = zooms.get(z, 0) + 1
            minx[z] = min(minx.get(z, x), x); maxx[z] = max(maxx.get(z, x), x)
            miny[z] = min(miny.get(z, y), y); maxy[z] = max(maxy.get(z, y), y)
            if provider is None and prov:
                provider = str(prov)
        if total == 0:
            raise MapTileError('IMPORT_EMPTY', 'the tiles table is empty')
        if unkeyed:
            raise MapTileError(
                'IMPORT_BAD_KEYS',
                f'{unkeyed} tile(s) have a key the engine cannot decode; this is not '
                'an ATAK/OSMdroid tile store', {'unkeyed': unkeyed})
        # Image sanity on a BOUNDED sample only (first N, last N, strided middle), so a
        # raw cache is validated without reading every blob. The final verify_package
        # below runs the same cheap bounded check as the deploy-side gate.
        for key in _sample_keys(keys, sample_tiles):
            row = conn.execute("select tile from tiles where key=?", (key,)).fetchone()
            blob = row[0] if row else None
            ok, info = tileimg.is_storable(bytes(blob) if blob is not None else b'')
            if not ok:
                raise MapTileError(
                    'IMPORT_TILES_UNSUPPORTED',
                    f'a tile is not something the renderer can draw: '
                    f'{info.get("message")}', {'code': info.get('code')})
    finally:
        conn.close()

    zmin, zmax = min(zooms), max(zooms)
    lon0, lat0 = _tile_lonlat(zmax, minx[zmax], miny[zmax], projection)
    lon1, lat1 = _tile_lonlat(zmax, maxx[zmax], maxy[zmax], projection)
    centre_lat, centre_lon = (lat0 + lat1) / 2.0, (lon0 + lon1) / 2.0

    name = _sanitize_name(provider or src.stem)
    dest_dir = Path(dest_dir)
    dest_dir.mkdir(parents=True, exist_ok=True)
    dest = dest_dir / f'{name}.sqlite'
    n = 2
    while dest.exists():
        dest = dest_dir / f'{name}_{n}.sqlite'; n += 1
    shutil.copy2(src, dest)

    # Normalise the COPY so it passes verify_package and the deploy contract.
    conn = sqlite3.connect(str(dest))
    try:
        conn.execute("CREATE TABLE IF NOT EXISTS android_metadata (locale text)")
        if not conn.execute("select count(*) from android_metadata").fetchone()[0]:
            conn.execute("insert into android_metadata (locale) values ('en_US')")
        conn.execute("CREATE TABLE IF NOT EXISTS ATAK_metadata (key text, value text)")
        conn.execute("CREATE TABLE IF NOT EXISTS ATAK_catalog "
                     "(key integer primary key, path text)")
        add = {
            'projection': projection, 'tile_size': '256',
            'min_zoom': str(zmin), 'max_zoom': str(zmax),
            'tile_count': str(total), 'name': name,
            'centre_lat': f'{centre_lat:.6f}', 'centre_lon': f'{centre_lon:.6f}',
            'provider': provider or name,
            'built_by': 'Ascent Control (imported)',
            'imported_from': src.name,
            'imported_at': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
            'schema_version': '1',
        }
        have = {k for (k,) in conn.execute("select key from ATAK_metadata")}
        for k, v in sorted(add.items()):
            if k in have:
                conn.execute("update ATAK_metadata set value=? where key=?", (v, k))
            else:
                conn.execute("insert into ATAK_metadata (key, value) values (?, ?)", (k, v))
        conn.commit()
    finally:
        conn.close()

    v = verify_package(dest)
    if not v['ok']:
        dest.unlink(missing_ok=True)
        dest.with_suffix('.manifest.json').unlink(missing_ok=True)
        raise MapTileError(
            'IMPORT_VERIFY_FAILED',
            'the imported map did not pass verification: ' + '; '.join(v['problems']),
            {'problems': v['problems']})

    result = {
        'ok': True, 'path': str(dest), 'sha256': v['sha256'],
        'file_bytes': v['file_bytes'],
        'tiles_stored': v['tiles'], 'tiles_missing': 0, 'tiles_rejected': 0,
        'zoom_min': v['zoom_min'], 'zoom_max': v['zoom_max'], 'zooms': v['zooms'],
        'formats_detected': v['formats'], 'projection': projection,
        'imported': True, 'import_kind': 'tak',
        'source': {'name': provider or name, 'kind': 'Imported (TAK/ATAK)'},
        'imported_from': src.name,
        'centre_lat': f'{centre_lat:.6f}', 'centre_lon': f'{centre_lon:.6f}',
        'note': ('Imported ATAK/OSMdroid tile store. Tiles were validated and left '
                 'unmodified; metadata was normalised for deployment. Centre is '
                 'approximate (derived from the tile bounds).'),
    }
    write_manifest(result, dest.with_suffix('.manifest.json'))
    return result


def selftest() -> dict:
    assert tile_key(14, 28083, 4729) == 4218212985
    assert key_split(4218212985) == (14, 28083, 4729)
    assert key_split(230081694) == (12, 7020, 1182)
    r = Rectangle(40.0, -105.0, 5)
    assert r.count_at(16) > r.count_at(14)
    e = estimate(r, 12, 16)
    assert e['tiles'] == sum(p['tiles'] for p in e['per_zoom'])
    assert not fits_budget(e, 1024)['fits']
    assert quadkey(3, 3, 5) == '213'
    return {'ok': True}


if __name__ == '__main__':
    print(selftest())
