# Georeferenced KMZ overlays — implementation specification

**Status: SPECIFICATION ONLY. Not implemented in this package.**

The proposed model — **immutable base raster + separate georeferenced overlay
layers composited at render time** — is correct and should be built as specified.
It is non-destructive, it allows add/remove/replace without rebuilding the base,
and it keeps vector objects in world coordinates where they inherit the clipping
and bounds checking the renderer already has. This document fills in what the
original architecture note left out.

---

## 1. Settle the base CRS first. Everything depends on it.

The current base is **EPSG:4326 plate carrée**. That is not an assumption; the
four window constants were re-derived exactly:

```
tile span = 180 / 2^15 = 0.0054931640625 deg
WEST  = 56165 * span - 180 = 128.5235595703125   (matches the source exactly)
EAST  = 56171 * span - 180 = 128.5565185546875
NORTH = 90 - 9458 * span   =  38.045654296875
SOUTH = 90 - 9462 * span   =  38.023681640625
```

`lonx()`/`laty()` are therefore linear in degrees, which is correct for 4326 and
would be wrong for anything else.

**The architecture note lists "ATAK/OSMdroid SQLite or MBTiles" as if they were
interchangeable. They are not. MBTiles is EPSG:3857 by specification.** Mixing a
3857 base with 4326 overlay geometry and the current linear projection
misregisters overlays by hundreds of metres to kilometres at mid latitudes.

**Required:** determine the base CRS per source from its metadata
(`ATAK_metadata`, or the MBTiles `metadata` table), store it in the overlay
index, and **refuse** a base whose CRS the renderer does not implement. Do not
default, do not guess. Add the projection as an explicit interface:

```c
typedef struct {
    int  (*lonlat_to_px)(const void *ctx, double lat, double lon, int *x, int *y);
    void (*px_to_lonlat)(const void *ctx, int x, int y, double *lat, double *lon);
    int  crs;                 /* 4326 or 3857 */
} a_projection;
```

KML geometry is **always** geographic degrees, so with a 4326 base the composite
is a linear resample and with a 3857 base it is not.

## 2. GroundOverlay geometry: two distinct paths

### 2.1 `LatLonBox` — affine

`<north> <south> <east> <west>` plus an optional `<rotation>` in degrees,
counter-clockwise, **about the box centre**.

Consequence the note misses: after rotation the footprint is **no longer
axis-aligned**. A viewport intersection test against the raw `LatLonBox` will be
wrong. Store the four computed corners in the index, not just N/S/E/W, and test
against the rotated hull.

### 2.2 `gx:LatLonQuad` — projective

Four corner coordinates in counter-clockwise order starting from the lower-left.
**A quad is a general projective mapping (a homography), not a box plus a
rotation.** Implementing it through the `LatLonBox` path silently misplaces
imagery — the error is zero at the corners and maximal in the middle, which is
exactly the shape of a bug nobody notices until it matters.

Implement it as a genuine 3×3 homography with a per-destination-pixel inverse
map. Refuse anything that is neither a `LatLonBox` nor a `LatLonQuad` rather than
approximating it.

### 2.3 Not in scope
`<altitudeMode>`, `<gx:altitudeMode>`, `<Region>`/`<Lod>` visibility, and
`PhotoOverlay`. Parse and ignore; do not silently reinterpret.

## 3. Colour and opacity — the byte order is a trap

KML `<color>` is **`aabbggrr`**: alpha first, and **blue before red**. The engine's
frame is `0xAARRGGBB`. A straight reinterpretation swaps red and blue.

It is also a **modulate** colour per the spec, not a pure opacity:

```
out.rgb = base.rgb * (1 - a) + (overlay.rgb * mod.rgb) * a
```

where `a = mod.a / 255`. Treating it as opacity alone is correct only when
`mod.rgb == 0xFFFFFF`, which is the common case and therefore the one that hides
the bug.

## 4. Draw order needs a total order

`<drawOrder>` is a per-overlay integer, may be negative, and ties are
**undefined by the specification**. Define one and store it:

```
sort key = (drawOrder, import_sequence, href)
```

It is global across all overlays, not per-KMZ, so it belongs in the index rather
than being recomputed per archive.

The layer stack is fixed and is **not** KML-ordered:

```
  base raster                       (always bottom)
  KMZ ground overlays               (sorted by the key above)
  KML vector objects                )
  MAVLink mission waypoints         )  world-coordinate pass,
  CoT objects                       )  always above all raster
  aircraft symbol                   (always top)
  consumer staleness banner         (drawn by the shim, above everything)
```

## 5. Resolution: resample once at import, never per frame

The base is a fixed grid at one zoom; at z15/4326 one pixel is ≈ 2.4 m
north-south. A KMZ overlay carries no pyramid and may be far finer.
Point-sampling a 10 000² overlay every frame at 20 Hz will not hold frame rate on
an RK3568.

**Required:** at import, resample each overlay **once**, with an area/box filter,
into the base tile grid's pixel space, and cache it as overlay tiles keyed
`(overlay_id, z, x, y)`. The render loop then does aligned, alpha-blended tile
copies and its cost stays `O(VW·VH)` — which is what preserves the existing
render budget, the one thing on this device that is actually proven.

This also makes the viewport test a tile-key range intersection: exact and cheap.

## 6. Viewport clipping

With the overlay-tile cache, clipping is a key-range intersection. Before the
cache exists, test the rotated hull (§2.1) against the current view rectangle and
skip non-intersecting overlays before any sampling.

Outside every overlay's footprint the base raster shows through unchanged — that
is the whole point of the non-destructive model. Outside the *base*, the engine
already draws `NO MAP DATA HERE`.

## 7. Antimeridian and poles

Not relevant to the current data (≈128.5 °E) and not worth implementation effort
now — but cheap to design in and expensive to retrofit:

* Store `west`/`east` allowing `east < west` to mean "crosses 180°", and make the
  viewport test a two-interval test.
* Clamp latitude to the grid range; 4326 plate carrée degenerates at ±90.

Write the index format to allow both from day one even if the importer rejects
such overlays initially.

## 8. Vector KML stays vector

Placemark, LineString, Polygon and labels must **not** be rasterised into the
overlay cache. Render them in the same world-coordinate pass that already handles
CoT and mission waypoints, so they inherit:

* `a_px()` clipping, which the fuzzer and guard-band tests already cover;
* the existing label renderer and its bounds;
* the object store's capacity and expiry model.

Map KML features onto the existing `a_object` where possible. A Placemark is an
external object with `A_AFF_GENERIC`; it should not borrow military symbology.

## 9. Persistent overlay index

A small **separate** SQLite database or flat JSON at a persistent path.
**Never inside the base map file**, which must stay immutable.

| Field | Why |
|---|---|
| `overlay_id` | stable key for the cache directory |
| `source_path`, `source_sha256` | detect a swapped file |
| `kml_href` | which image inside the archive |
| `geometry_kind` | `box` or `quad` |
| `corners[4]` (lat, lon) | already rotation-resolved (§2.1) |
| `rotation_deg` | retained for re-import |
| `draw_order`, `import_sequence` | the total order (§4) |
| `color_abgr` | the modulate colour (§3) |
| `crs` | the base CRS this was resampled against (§1) |
| `enabled` | toggle without deleting |
| `cache_dir`, `cache_generation` | resampled tiles |
| `imported_at`, `importer_version` | invalidate on format change |

Add, remove and replace then become an index row plus a cache directory, with no
base rebuild — which is exactly the stated requirement.

## 10. Hostile and oversized archives

**The architecture note does not address this at all, and a KMZ is an
attacker-shaped input**: a ZIP containing XML that references images. The engine
currently has no ZIP code and no XML parser beyond the deliberately small CoT
scanner.

| Threat | Required mitigation |
|---|---|
| **Zip-slip** | Reject any entry whose name is absolute, contains `..`, or contains a backslash. **Never use the archive-supplied path for output** — extract to an engine-chosen sanitised filename. |
| **Decompression bomb** | Enforce a total-uncompressed-bytes budget and a per-entry compression-ratio cap **while streaming**. Do not trust the central directory's declared sizes; they are attacker-controlled. Suggested: 256 MiB total, 200:1 per entry. |
| **Entry-count explosion** | Cap entries (suggested 4096). |
| **Nested archives** | Refuse a KMZ inside a KMZ. |
| **Image decode bomb** | Check declared dimensions **before** decoding. A 65535² PNG is a 17 GB allocation. Use `QImageReader::size()` and `setAllocationLimit()`, never `loadFromData` on an unbounded blob. Suggested cap 16384² and 256 MiB decoded. Note `load_mosaic` had exactly this hole (F-SQL-3); the fix there is the pattern to copy. |
| **XXE / external entities** | KML needs a real XML parser. Disable entity expansion and external entity resolution. The CoT scanner's bounded-lookahead approach is a good model. |
| **Billion laughs** | Follows from the above: no entity expansion at all. |
| **`<NetworkLink>`** | **Refuse, or gate behind an explicit operator opt-in.** It is a remote-fetch primitive embedded in a map file, on a device whose entire safety argument is that it does not originate network traffic. |
| **Symlinks in the archive** | Refuse entries with symlink mode bits. |
| **Path length** | Cap at 255 bytes. |

**Run the import in the map-engine process, never in the shim**, and ideally in a
short-lived forked child so a decoder crash costs one import rather than the
engine. Hash-pin imported overlays in the index.

## 11. Import must not run in the render loop

The engine is a single `for(;;)` at 20 Hz with no provision for long work; a
large KMZ import would stall the map for seconds, and the shim would correctly
start showing `MAP STALE`.

Use a separate importer process (or an explicit state machine with a per-tick
work budget) writing into the cache directory, with the engine watching an index
generation counter and hot-swapping when it changes. The frame transport already
handles a producer that goes quiet.

## 12. Prerequisites — fix these first

1. **F-SQL-1/2/3** — done. The importer will clone this decode pattern; it needed
   to be correct first.
2. **P0-1, frame lifecycle** — done. Import makes engine restarts routine.
3. **F-DOS-1 and the allocation caps** — done for telemetry; §10 extends the same
   discipline to archives.
4. **§1, the base CRS decision.** Not a code change — a decision. Make it before
   writing a line of compositor.

## 13. Testing

* A corpus of hostile archives: zip-slip, bomb, nested, oversized image, XXE,
  NetworkLink, symlink, truncated ZIP, corrupt central directory. Each must be
  **refused with a specific reason**, and the fuzzer must cover the importer.
* A registration test: a synthetic overlay with known corners composited over a
  synthetic base, asserting per-pixel placement to within one pixel, at several
  latitudes, for both `LatLonBox` and `LatLonQuad`.
* A colour test asserting `aabbggrr` → `AARRGGBB` with red and blue the right way
  round — the bug this document exists to prevent.
* A frame-rate test asserting the render loop stays `O(VW·VH)` with 16 overlays
  loaded.
