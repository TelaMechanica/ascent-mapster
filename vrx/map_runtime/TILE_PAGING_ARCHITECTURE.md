# Dynamic tile paging, zoom and scale

Phase 2, 2026-09-16. Implemented in `src/ascent_tiles.{h,c}`, exercised by
`tests/test_tiles.c` (340 checks) against real SQLite fixtures.

This replaces red-team **P1-6 / F-MAP-1**, which Phase 1 recorded as a flight
blocker and deliberately did not fix.

---

## 1. What Phase 1 did, and why it had to go

```c
#define ZOOM 15
#define X0   56165      /* 6 tiles across */
#define Y0   9458       /* 4 tiles down   */
#define WEST   128.5235595703125
#define EAST   128.5565185546875
#define NORTH   38.045654296875
#define SOUTH   38.023681640625
```

Twenty-four tiles were decoded once at startup into a single 1536x1024 RGBA
mosaic (6 MiB) and the 600x340 viewport slid around inside it. Outside that
box the map drew `NO MAP DATA HERE`.

That box is **2.9 km east-west by 2.4 km north-south**. The aircraft may travel
**100 km**. The approach does not scale in any direction that matters:

* A 100 km square at z15 is roughly 164 x 164 tiles = 26 896 tiles. Decoded,
  that is **6.6 GiB** of RGBA. The device has nowhere to put it.
* It supported exactly one zoom level, chosen at compile time.
* The four corner constants hardcoded one specific place on Earth.

---

## 2. The replacement, in one picture

```
aircraft lat/lon  +  committed zoom
        |
        v
  world pixel of the viewport centre        a_tiles_ll_to_px()
        |
        v
  viewport origin = centre - (600/2, 340/2)
        |
        v
  visible tile range  tx0..tx1, ty0..ty1    (4 x 3 tiles at most)
        |
        +---> a_tiles_prepare():  load ONLY those, bounded per tick,
        |                         then a one-tile border if budget remains
        |
        v
  bounded LRU cache of decoded tiles        48 slots = 12 MiB
        |
        v
  a_tiles_compose_view(): 600x340 viewport, every pixel written
```

Two calls per frame, deliberately separated:

* **`a_tiles_prepare()`** does all the I/O — SQLite lookups and image decode —
  under a hard per-tick budget, and decides whether a pending zoom change can
  be committed. It draws nothing.
* **`a_tiles_compose_view()`** does no I/O at all. It composes from what is
  already cached. That is what guarantees a published frame is never waiting
  on a database read, and why a slow decode can never stall frame publication.

---

## 3. Tile scheme: EPSG:4326, and why Mercator is kept at arm's length

**The proven database is ATAK/OSMdroid, which is geodetic plate carrée, not
Web Mercator.** Confusing the two puts the aircraft in the wrong place.

| | `A_TS_GEODETIC` (proven, wired) | `A_TS_MERCATOR` (implemented, **not** wired) |
|---|---|---|
| Grid at zoom z | **2^(z+1) x 2^z** | 2^z x 2^z |
| Tile span | 180/2^z degrees, **both axes** | 360/2^z lon; non-linear lat |
| lon → x | `(lon+180)/360 * W` | same |
| lat → y | `(90-lat)/180 * H` — **linear** | `(1 - asinh(tan φ)/π)/2 * H` |
| Row count | half the column count | equal |

The geodetic constants are verified against the hardware-proven build. At
zoom 15:

```
x = 56165  ->  west edge  = 56165 * (180/2^15) - 180 = 128.5235595703125  E
y = 9458   ->  north edge = 90 - 9458 * (180/2^15)   =  38.045654296875   N
```

Those are *exactly* Phase 1's `WEST` and `NORTH`. `test_tiles.c` asserts both
to 1e-12, and asserts that geodetic has exactly twice the columns of Mercator
and that the two disagree on `y` at 60 N. If anyone ever re-derives this layer
under slippy-map assumptions, those checks fail.

**Nothing infers the scheme.** There is no heuristic and no sniffing. The
engine passes `A_TS_GEODETIC` explicitly. The Mercator math exists so that a
future generic-MBTiles path has something correct to call and so the
difference is expressed in code rather than prose; selecting it would be a
deliberate caller decision backed by schema or metadata evidence.

---

## 4. Zoom levels are derived from the database, never hardcoded

`a_tiles_discover()` probes the tileset and sets `zmask`, `zmin`, `zmax`.

In the OSMdroid key layout

```
key = (((z << z) + x) << z) + y      x < 2^(z+1),  y < 2^z
```

the `z * 2^(2z)` term grows fast enough that **each zoom level occupies one
contiguous, non-overlapping rowid range**. `test_tiles.c` asserts that
non-overlap for every level 0..22. So "does zoom z exist?" is a single range
question, and discovery is 23 range probes rather than a table scan.

`a_sql_range_any()` answers it by pure **descent**. In an integer-rowid b-tree
an interior cell key is the largest rowid in that child's subtree, so the first
child whose key ≥ `lo` is exactly the subtree holding the smallest rowid ≥ `lo`.
Following that one child per level reaches the answer in O(depth) page reads.

> **P2-F.** The first implementation did a breadth-collecting DFS with a
> 32-entry stack. A real 20 000-tile database has **134 cells on its root page
> alone**, so children were silently dropped and a populated zoom level could
> be reported as absent. Caught in this phase's own review; see
> `PHASE2_REVIEW_NOTES.md`. The descent has no such failure mode.

Measured on the 12 800-tile `sqlite_tiles_large.sqlite` fixture: **46 page
reads** for full discovery across three levels.

### Clamping

`a_tiles_clamp()` implements exactly the brief's example and one case beyond
it:

```
tileset holds z12..z16
  request z10  ->  12          (below min)
  request z17  ->  16          (above max)
  request z14  ->  14          (present)

tileset holds z12, z13, z16 only
  request z14  ->  16          (absent: snap UP to the next level that exists)
```

Snapping up rather than down is deliberate: more detail is the safer surprise.
If nothing exists above, it snaps down. A tileset with no levels at all clamps
nothing and the map reports `NO MAP DATA HERE`.

---

## 5. Discrete zoom bands

Six named bands map onto **whatever levels actually exist**:

```
REGION   FAR   MEDIUM   NORMAL   CLOSE   DETAIL
  |                                        |
 zmin  ...  evenly spread  ...           zmax
```

`a_tiles_band_zoom(band)` collects the present levels ascending and indexes
them by `(band * (n-1) + 2) / 5`. Endpoints are always hit exactly: REGION is
always the coarsest level present, DETAIL always the finest.

**A tileset with three usable levels yields three distinct zooms, not six
invented ones** — several bands simply resolve to the same level. A tileset
with one level makes all six identical. Tested against the gapped fixture.

`a_tiles_zoom_in()` / `zoom_out()` step to the next level that *exists*,
skipping gaps entirely, and are no-ops at the ends.

---

## 6. The cache

```
48 slots x 256 x 256 x 4 bytes = 12 MiB      (default)
```

**The size is derived, not guessed:**

| | tiles |
|---|---|
| 600 px wide → `ceil(600/256)+1` | 4 across |
| 340 px tall → `ceil(340/256)+1` | 3 down |
| **visible worst case** | **12** |
| with a one-tile prefetch border (6 x 5) | 30 |
| plus one viewport of the previous zoom during a transition | 42 |
| **default** | **48** (12 MiB) |

Bounds: `A_TILE_SLOTS_MIN` 8, `A_TILE_SLOTS_MAX` 256 (**64 MiB hard ceiling**),
`ASCENT_TILE_SLOTS` to override. Requests outside the range are clamped, not
rejected. The engine logs a warning if the configured cache cannot hold one
viewport, because that thrashes and leaves the map permanently incomplete.

**Properties, all tested:**

* **Hard bound.** Every slot's pixel buffer is allocated at `init`, so the
  high-water memory mark is reached at startup, not after an hour of flight,
  and there is **no allocation on the render path at all**.
* **Never grows with database size or distance travelled.** 4 000 frames of
  movement across a 106 km corridor leaves residency at 32 of 32 slots.
* **Deterministic eviction.** First empty slot, else lowest LRU stamp, ties by
  lowest index. Two pagers given identical input produce an identical resident
  set and an identical eviction count — asserted directly.
* **Zoom is in the key.** The cache key *is* the OSMdroid key, which encodes
  z. The same (x,y) at z14 and z15 are different keys and cannot alias.
  Asserted, plus a scan proving no two resident slots share a key.
* **Visible tiles are touched before prefetch runs**, so the border pass can
  never evict something on screen.

### Negative cache

A separate fixed ring (512 entries, 8 bytes each = 4 KiB) remembers keys the
database does not contain. Without it, flying over an area with no coverage
re-queried SQLite for the same absent tiles on **every frame**.

Measured: after the first pass over the ragged fixture, 30 further frames issue
**zero** new page reads.

The database is read-only and static, so a remembered absence can never go
stale. The ring is bounded, so a long flight simply recycles it.

### Decode failure isolation

> **P2-B.** The first implementation chose an eviction victim and decoded
> straight into its pixel buffer. A corrupt tile therefore evicted a perfectly
> good resident tile *before* anyone knew the new one was unusable, so a run of
> corrupt tiles quietly emptied the cache of tiles still on screen. Fixed:
> decode goes into a dedicated scratch buffer and a slot is taken only once the
> decode has succeeded. Tested — every previously resident tile survives a
> round of failed decodes.

---

## 7. Missing, corrupt and absent tiles

Coverage is **explicit at every pixel**. `a_tiles_compose_view` fills the whole
viewport with `A_TILE_COL_ABSENT` first, then overwrites with whatever tiles
exist. Consequences:

* Every pixel is written exactly once per frame — `px_covered + px_absent`
  always equals `600*340`, asserted.
* A missing tile can never leave **stale imagery** from a previous frame or a
  previous zoom. There is no path by which old pixels survive.
* Ragged, non-contiguous coverage is normal, not an error. Nothing assumes the
  tiles are a rectangle.

Four failure shapes are exercised by `sqlite_tiles_ragged.sqlite`:

| Shape | Behaviour |
|---|---|
| Tile simply absent from the database | `sql_absent`, negative-cached, drawn as absent |
| Blob that is not an image at all | decoder refuses, `decode_fail`, negative-cached |
| Blob claiming a size the decoder cannot have produced | refused **before** any copy |
| Zero-length blob | refused at the reader |

The UI reports three distinct states rather than one:

* **`NO MAP DATA HERE`** — no pixel came from a tile. Phase 1's legend,
  preserved verbatim.
* **`PARTIAL MAP COVERAGE`** — some tiles present, some not.
* neither — full coverage.

---

## 8. Zoom transitions never show a half-loaded grid

Switching level is a **commit**, not a jump:

```
request z'          req_zoom = clamp(z')
   |
   v
prepare() warms z' under the per-tick budget, while
compose() KEEPS DRAWING the committed zoom z
   |
   +-- all visible tiles of z' settled?  -> commit: zoom = z'
   |
   +-- commit_wait_max ticks elapsed?    -> commit anyway
```

"Settled" includes *known absent*, so a level that is genuinely incomplete
still commits as soon as that is established rather than waiting for tiles
that will never arrive. `commit_wait_max` (10 ticks, 1 s at 10 Hz) bounds the
wait absolutely, so an unsatisfiable zoom becomes visible instead of leaving
the operator stuck on the wrong level.

Tested with the load budget forced to 1 tile/tick: across 40 ticks of
transition the old zoom rendered **complete** frames throughout, then the new
zoom committed. A zoom requested over an area with no data commits within the
bounded wait.

Publication itself is atomic independently of all this — the frame is composed
fully into a private buffer and published by sequence number
(`FLICKER_RENDER_PATH_ANALYSIS.md` §8), so a partial compose can never be
observed even in principle.

---

## 9. Aircraft-centred zoom

The aircraft is at the viewport centre at every zoom, by construction: the
viewport origin is `centre_world_px - (vw/2, vh/2)`, so the centre pixel *is*
the aircraft.

`a_tiles_world_to_screen()` projects world objects at the **current** zoom, so
waypoints and contacts are reprojected on every zoom change rather than
translated.

**Tested:**

* The aircraft is at exactly `(300, 170)` at z12, z13, z14, z15 and z16.
* A waypoint 0.002° N / 0.004° E stays up-and-right at every level, and its
  pixel offset **doubles per level** within rounding.
* Zoom out x4 then in x4 returns the waypoint to the **identical** screen pixel.
* Unprojecting a waypoint's world pixel at each level returns the same lat/lon
  to 1e-9 — **zooming never alters world coordinates**.
* North/south/east/west resolve to the correct screen directions, including in
  the southern and western hemispheres.
* Across the antimeridian, an object 0.02° away is drawn beside the aircraft,
  not a world away (shortest-way-round in longitude).

> **P2-A.** The engine originally warmed tiles at the raw telemetry position
> while composing at the *eased* display position. During movement the two
> differed and the trailing edge of the viewport had no tiles. The easing is
> now a separate step producing one position that both consumers use. The
> consequence is pinned by a test that deliberately warms at A and draws at B
> and asserts the result is incomplete.

> **P2-D.** With no tileset at all the committed zoom is -1 and
> `world_to_screen` used to refuse — so CoT contacts and mission waypoints
> vanished along with the terrain. They do not need terrain, only a scale.
> There is now a projection fallback zoom, so the tactical picture survives a
> map the device does not have. The scale bar is still suppressed, because
> there is no map to measure.

---

## 10. Map scale

Ground metres per horizontal pixel:

```
deg_per_px = 360 / world_width_px            world_width_px = 2^(z+1) * 256
m_per_px   = deg_per_px * m_per_deg_lon(φ)

m_per_deg_lon(φ) = 111412.84 cos φ - 93.5 cos 3φ + 0.118 cos 5φ     (WGS84)
```

**Latitude is accounted for**, which matters on a plate-carrée map: a pixel
covers `cos φ` times as much ground at latitude φ as at the equator. Tested:
the ratio at 60 N is 0.5 within 1 %.

Worked example, z15 at 38 N:

```
deg_per_px = 360 / (65536 * 256) = 2.14577e-5
m_per_deg_lon(38) ≈ 87 810 m
m_per_px ≈ 1.884 m        (test asserts 1.884 +- 0.02)
```

The bar picks the largest round distance from
`{10,20,50,100,200,500 m, 1,2,5,10,20,50,100,200,500 km}` whose on-screen
length fits in 150 px and is at least 16 px, then draws it with end ticks and
its label:

```
|------|
  2 km
```

Tested at nine zoom levels: a bar is produced at every one, its pixel length
stays in `[16,150]`, and **the label matches the bar's real ground length
within 10 %**. Degenerate inputs (4 px budget, tiny label buffer, no zoom)
refuse rather than draw nonsense.

The zoom band and raw level (`NORMAL Z14`) are also shown, top right — but as a
debugging aid **beside** a real distance, never as the only scale the operator
gets.

---

## 11. Prefetch

One-tile border around the viewport, and only with budget left over after the
visible tiles are settled. It is the same bounded loop, not a thread: there
are **no background threads anywhere in the engine**, so prefetch can never
block or race frame publication.

Prefetch is skipped entirely while a zoom transition is pending, so warming the
new level is never starved by bordering the old one. `ASCENT_TILE_PREFETCH=0`
disables it.

---

## 12. Recommended multi-scale dataset strategy

The system does **not** need high-resolution tiles over the whole 100 km
radius, and building them that way is the main way to run out of storage.

| Area | Suggested levels | Why |
|---|---|---|
| Whole operating region, ~100 km radius | z11–z12 | Situational awareness. z12 is ~240 m/tile; a 100 km radius is ~840 x 840 tiles ≈ 700 k tiles at z12 — still a lot, so prefer z11 for the outer ring. |
| Route corridor, a few km either side | z13–z14 | Navigation along the planned track. |
| Target or site | z15–z16 | The detail that is actually worth storing. |

The pager supports this directly: levels need not be contiguous, tiles need not
be contiguous within a level, and clamping snaps a request onto whatever
exists. Flying outside the high-resolution island simply shows
`PARTIAL MAP COVERAGE` or a coarser band, never a crash and never a blank.

Storage sanity check, JPEG tiles at roughly 15 KiB each:

| Coverage | Tiles | Approx size |
|---|---|---|
| 100 km radius at z11 | ~53 k | ~800 MiB |
| 100 km corridor 4 km wide at z14 | ~1 700 | ~25 MiB |
| 5 x 5 km site at z16 | ~2 800 | ~42 MiB |

This integrates naturally with local raster overlays later: an overlay is just
another source composed after the base tiles.

---

## 13. Performance and instrumentation

`a_tiles_prepare` and `render` are timed every frame; the engine emits a block
every 30 s (`ASCENT_MAP_STATS=0` silences it), so it cannot flood the log:

```
STAT map_zoom= / map_zmin= / map_zmax=      what the engine believes it has
STAT map_frames=                            frames published
STAT tile_hits= / tile_misses=              cache hit rate
STAT tile_loads= / tile_evictions=
STAT tile_absent_hit=                       negative cache effectiveness
STAT tile_sql_absent= / tile_decodefail=
STAT tile_zoomcommit= / tile_zoomclamp=
STAT sql_pagereads=                         SQLite I/O volume
STAT us_prepare_max= / us_prepare_avg=      tile I/O + decode, microseconds
STAT us_render_max=  / us_render_avg=       compose + symbology, microseconds
```

**Host-measured** (x86-64, ASan, synthetic decoder — these are *not* device
numbers):

| | |
|---|---|
| Cache hit rate, realistic movement (30 m/frame) | **98.2 %** |
| Cache hit rate, absurd movement (one tile/frame ≈ 9.6 km/s) | 71.5 %, no collapse |
| Zoom discovery, 12 800-tile database | 46 page reads |
| Repeat frames over known-absent tiles | 0 page reads |

**NOT MEASURED ON HARDWARE.** Real JPEG decode on an RK3568 is the unknown
that matters, and it is what `us_prepare_max` exists to report. The design
protects the cadence from it in two ways regardless: the per-tick load budget
(6) bounds how much decode can happen in one frame, and compose never does I/O.
GlassesUI is a separate process and is never blocked on SQLite or decode under
any circumstances.

---

## 14. Configuration

| Variable | Default | Effect |
|---|---|---|
| `ASCENT_MAP_HZ` | 10 | Render/publish cadence; snaps to 5/10/15/30 |
| `ASCENT_MAP_ZOOM` | max present | Starting zoom, clamped to the tileset |
| `ASCENT_TILE_SLOTS` | 48 | Cache slots, clamped to [8,256] |
| `ASCENT_TILE_LOADS` | 6 | SQLite+decode operations per frame |
| `ASCENT_TILE_PREFETCH` | 1 | One-tile border prefetch |
| `ASCENT_MAP_STATS` | 1 | Emit the tile STAT block |

Zoom at runtime: write an absolute level or a band name to
`/tmp/ascent_map_zoom`. See `RC_ZOOM_DESIGN.md`.
