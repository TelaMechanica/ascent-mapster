# Phase 2 second-pass review notes

2026-09-16. After implementing Phase 2 I reviewed my own changes adversarially
and tried to break them. **Six defects were found and fixed before packaging.**
They are recorded here in full, including the ones that would have been
embarrassing on the bench, because a review that finds nothing is not evidence
of quality — it is evidence of a review that did not try.

Everything below was found on the host. **None of it was found on hardware,
because nothing in this package has run on hardware.**

---

## Summary

| ID | Severity | Area | Status |
|---|---|---|---|
| P2-A | **P1** | Tile paging / engine wiring | fixed, regression-tested |
| P2-B | **P1** | Tile cache | fixed, regression-tested |
| P2-C | P2 | Tile cache | fixed, regression-tested |
| P2-D | **P1** | Projection | fixed, regression-tested |
| P2-E | **P1** | Shim queued-task budget | fixed, source-reviewed only |
| P2-F | **P1** | SQLite range probe | fixed, regression-tested on a large fixture |

Also found and fixed during initial development, before the formal review pass:

| ID | Area | What |
|---|---|---|
| P2-G | Trig | A 1-degree interpolated sine table gave ~0.24° of latitude error in the Mercator inverse near ±45°, because the naive `atan` series converges like 1/k at \|a\|=1. Replaced with range-reduced Taylor evaluation plus two half-angle reductions. |
| P2-H | Decoder contract | The decode stride was documented as "packed at the image width" but composition reads slots at a fixed `A_TILE_PX` stride. Any tile narrower than 256 px would have sheared. Contract fixed to `A_TILE_PX` stride; an undersized-tile fixture and test added. |

---

## P2-A — the pager warmed one position and the renderer drew another

**Severity: P1. Visible as missing terrain at the trailing edge whenever the
aircraft moves.**

The engine eases the displayed centre toward the newest GPS fix, exactly as
the hardware-proven build did. In my first Phase 2 wiring that easing still
happened *inside* `render()`, while `a_tiles_prepare()` was called with the
**raw** telemetry position:

```c
/* main loop */
double plat = VS.valid ? VS.lat : rlat;        /* RAW */
a_tiles_prepare(&TILES, plat, plon, ...);      /* warms tiles around here   */
render(buf);                                   /* eases, then draws AROUND  */
                                               /* a DIFFERENT point         */
```

During movement the two positions differ by up to the easing lag, so the pager
loaded the tiles for where the aircraft *is* and the compositor asked for the
tiles for where the display had eased *to*. The difference is small when
stationary and grows with speed — which is the worst possible failure shape,
because it is invisible on a bench that is not moving.

**Fix.** Easing is now a separate `ease_position()` step called once per
rendered frame, before `prepare()`. Both consumers read the same `rlat`/`rlon`.

**Regression test.** `test_tiles.c` pins the *consequence* rather than the
wiring, so it stays meaningful if the engine is restructured again: it warms a
pager at position A, composes at position B two tiles away, and asserts the
result is **incomplete**. A matched warm/compose at the same position is
asserted complete in the same block.

---

## P2-B — a corrupt tile evicted a good one

**Severity: P1. A run of corrupt tiles quietly emptied the cache of tiles that
were still on screen.**

`tile_get()` chose an eviction victim and then decoded **straight into that
victim's pixel buffer**:

```c
a_tile_slot *v = cache_victim(p);              /* evicts a GOOD tile ... */
int ok = p->decode(..., v->px, ...);           /* ... before we know if  */
if (!ok) { v->valid = 0; ... }                 /*     the new one works  */
```

So every failed decode destroyed a resident tile and put nothing in its place.
With a handful of corrupt tiles in the viewport — which the ragged fixture
deliberately has, and which a real partially-downloaded tileset will have —
the cache is stripped of tiles that are still being displayed, and they are
re-fetched on the next frame only to be evicted again.

**Fix.** One decode scratch buffer is allocated for the life of the pager.
Decode writes there; a cache slot is taken **only after the decode has
succeeded**, and the pixels are copied in. A failed decode now disturbs
nothing. Cost: one extra 256 KiB buffer and one 256 KiB copy per successful
load (bounded at 6 loads/frame = 1.5 MB/s at 10 Hz).

**Regression test.** Fill the cache from the ragged fixture, record the
resident key set, clear the negative cache so the bad tiles are attempted
again, then assert **every previously resident tile survived**.

---

## P2-C — the negative cache was thrown away on every zoom commit

**Severity: P2. Re-query storm for the first frames after each zoom change.**

I had `neg_clear()` on zoom commit, with a comment reasoning that the ring is
small so clearing keeps it relevant to the level on screen. That reasoning was
wrong: the negative cache is keyed by the full OSMdroid key, which **encodes
the zoom**, so entries for other levels are harmless. Clearing them meant that
after every zoom change the engine re-queried SQLite for tiles it had already
established were absent — exactly when it is busiest loading the new level.

**Fix.** Removed the clear. The ring (512 entries) is large enough for several
levels' worth of absences.

**Regression test.** Accumulate absences over an uncovered area, force a zoom
commit, assert the negative cache survived it.

---

## P2-D — objects vanished when the tileset did

**Severity: P1. The whole tactical picture disappeared if the map database was
missing, empty or unreadable.**

With no tiles, `p->zoom` is `-1`. `a_tiles_world_to_screen()` refused on that,
so `render()`'s object loop skipped **every** CoT contact and mission waypoint.
The map correctly said `NO MAP DATA HERE` — and silently dropped everything
else with it.

That is backwards. Contacts and waypoints do not need terrain; they need a
scale. An operator with no map loaded should still see where the contacts are
relative to the aircraft.

**Fix.** `a_tiles_proj_zoom()` returns the committed zoom, or a fallback
(`A_TILE_PROJ_FALLBACK_Z`, 15) when there is none. Objects project against it.
The scale bar is still suppressed in that state, because there is no map to
measure and claiming a scale for terrain that is not drawn would be a silent
placeholder.

**Regression test.** Against the empty-table fixture: no zoom levels, no
committed zoom, but the aircraft still projects to the exact viewport centre, a
north-east waypoint still projects up-and-right, and **no scale bar is
produced**.

---

## P2-E — a destroyed-but-never-called queued task leaked the post budget

**Severity: P1. The overlay would have stopped updating permanently after two
such events.**

Phase 2 bounds outstanding queued GUI invocations to `A_MAX_PENDING` (2), to
stop work accumulating behind a stalled GUI thread. My first version released
the budget only on the call path:

```c
if (which == 0) { free(t); return; }          /* destroy: budget NOT released */
if (which != 1) return;
tick();
__sync_fetch_and_sub(&Pending, 1);            /* only here */
```

Qt may destroy a queued invocation **without calling it** — the receiver is
gone, or the event queue is flushed during shutdown. Every such event
permanently consumed one of the two slots. After two, `enqueue()` would refuse
forever and the map would freeze with no error and no crash: the worst kind of
failure, because it looks like a stale frame rather than a bug.

**Fix.** The task carries a `called` flag; the destroy path releases the budget
when the call never happened.

**Not host-tested.** This lives in the Qt-calling half of the shim, which has
no host harness — the policy modules are testable precisely because they are
separated from it, and this bug was in the part that is left over. It was
found by reading, not by testing. **Bench step G and the `posts_dropped` /
`ticks` counters are the instruments**: if `ticks` stops advancing while the
process is alive, this is the first suspect.

This is an honest gap in the test strategy and is recorded as such.

---

## P2-F — the zoom-discovery range probe silently under-reported on real databases

**Severity: P1. A populated zoom level could be reported as absent on exactly
the large datasets this phase exists to support.**

My first `a_sql_range_any()` was a breadth-collecting DFS: at each interior
page it gathered every child whose rowid span intersected the query range and
pushed them all onto an explicit stack.

```c
a_sql_probe_ent stack[A_SQL_MAX_DEPTH];        /* 32 entries */
...
for (au32 i = nk; i > 0; i--) {
    if (sp >= A_SQL_MAX_DEPTH) { d->malformed++; break; }   /* SILENT DROP */
    stack[sp].pg = kids[i-1]; ...
}
```

A zoom-level query spans an entire level, so at the root **most children
match**. I measured a realistic tileset to check:

```
20 000 tiles, 4 KiB pages
root page type: 5 (interior), cells: 134
```

134 children, a 32-entry stack, and an inner cap of 64 on the collection array
as well. Children were dropped, and the drop was recorded only as a
`malformed` counter increment — not as a failure of the query. The observable
effect is a zoom level that exists in the database being reported as absent,
which means it never appears in `zmask`, never appears in the band mapping,
and is unreachable by any zoom request.

The 100 km multi-scale dataset described in `TILE_PAGING_ARCHITECTURE.md` §12
is precisely the shape that triggers this.

**Fix.** Replaced the DFS with a pure **descent**, which needs no stack at all.
In an integer-rowid b-tree an interior cell key is the largest rowid in that
child's subtree, so the first child whose key ≥ `lo` is exactly the subtree
containing the smallest rowid ≥ `lo`; every earlier subtree is entirely below
`lo`. Following that single child per level reaches the answer in O(depth) page
reads with no branching and nothing to truncate.

**Regression test.** A new fixture, `sqlite_tiles_large.sqlite` — 12 800 tiles
across z12/z14/z16, a multi-level b-tree. The test asserts all three levels are
discovered, that the 12 000-tile middle level is **not** missed, that genuinely
absent levels are still reported absent, and that discovery costs **46 page
reads** rather than a table scan.

> This is the defect I am least comfortable about having written, because the
> host fixtures I had at the time (a few hundred rows) were all single-level
> b-trees and could not have exposed it. The lesson is recorded in the gaps
> section below.

---

## What I tried to break and could not

These were attacked and held. Listed so a reviewer knows what has already been
probed and can spend effort elsewhere.

| Attack | Result |
|---|---|
| Frame publication — torn reads, producer kill, restart, sequence wrap | Held. `ascent_frame.c` was **not modified** in this phase; its 49 checks and 2 000 stress cycles still pass unchanged. |
| 500 000 randomised hostile window sequences (NULLs, popups, garbage geometry, failing builds) | Widget creation stayed under the cap; every tick produced exactly one decision; the policy remained usable afterwards. |
| 20 000 interleaved random zoom requests during movement, including out-of-range | Cache bound never exceeded; committed zoom never left `[zmin,zmax]`; clamping fired. |
| Zoom requests for levels that do not exist in a gapped tileset | Snap to a level that does; `zoom_in`/`zoom_out` step over the gap and are no-ops at the ends. |
| Cache with 12 slots, 30 zoom changes | Residency never exceeded the bound; two pagers given identical input produced identical resident sets and identical eviction counts. |
| Absurd movement — one whole tile per frame, ≈9.6 km/s | Hit rate degrades 98.2 % → 71.5 % but does not collapse; loads stay bounded. |
| 4 000 frames of continuous movement | Residency flat at 32/32; ASan clean; no fd growth. |
| Corrupt blob, oversize-claim blob, zero-length blob, absent tile — all in one viewport | Each refused at the right layer; every pixel still accounted for exactly once. |
| Antimeridian crossing | Object 0.02° across the line draws beside the aircraft, not a world away. |
| Southern **and** western hemisphere | Full coverage; cardinal directions correct. |
| Double `a_tiles_free()` | Safe. |
| Slot count 1 and 100 000 | Clamped to `[8,256]`, nothing allocated out of bounds. |
| Cadence: 10 000 inputs in 10 s at 5/10/15/30 Hz | Repaints bounded by the cadence at every rate. |
| A 5 s GUI stall | One tick on recovery, not a 50-tick catch-up burst. |
| Clock jumping backwards | No repaint storm. |

---

## Known gaps in this phase's testing

Stated plainly, because they bound what the host results mean.

1. **The Qt-calling half of the shim has no host harness.** The decision logic
   was extracted into `ascent_overlay.c` precisely so it could be tested, and
   it is — 78 checks. What remains in `ascent_frame_overlay.c` is symbol
   resolution, the Qt calls themselves, and the queued-task plumbing. **P2-E
   was in that remainder and was found by reading.** There may be more there.

2. **The image decoder used on the host is synthetic.** Real JPEG decode
   happens through the device's own QtGui and cannot be exercised here. The
   *contract* is tested (stride, size limits, failure handling); the decoder
   is not.

3. **No AArch64 execution anywhere.** Same as Phase 1: no emulator was
   available, so not one instruction of `bin/` has run.

4. **My fixtures were too small to expose P2-F.** The original tile fixtures
   were a few hundred rows, which produce single-page b-trees. Structural bugs
   in b-tree traversal are invisible at that size. `sqlite_tiles_large.sqlite`
   now exists for this reason, and any future work touching the reader should
   use it.

5. **Timing numbers are host numbers.** The cache hit rates and page-read
   counts are real measurements of real code, but on x86-64 under ASan with a
   synthetic decoder. They say nothing about RK3568 latency. That is what
   `us_prepare_max` / `us_render_max` exist to report at the bench, and bench
   step **K** captures them before anything else runs.

---

## Things deliberately NOT changed

* `src/ascent_frame.c` — the shared-frame transport. It carries the P0-1 fix
  and is the most heavily tested module in the package. Phase 2 had no reason
  to touch it and did not.
* `src/ascent_uart_mirror_tap.c` and `ascent_tap_core.c` — untouched. The
  built `libascent_uart_mirror_tap.so` is **byte-identical** to Phase 1's,
  which is a useful check in itself.
* `a_heading_vector()` — left on the integer trig table. Its behaviour is
  pinned by the existing 35 projection checks and there was no reason to
  perturb a hardware-proven result for accuracy it does not need.
* The split-engine architecture and the non-consuming UART mirror. No flaw was
  found in either; both were reviewed against the flicker question and both
  help rather than hinder.

---

## One design decision a reviewer should challenge

**The `QImage` format changed from `ARGB32` to `RGB32`.**

The reasoning is in `FLICKER_RENDER_PATH_ANALYSIS.md` §10: the frame is opaque
by construction, and declaring it ARGB32 makes Qt composite it source-over —
a per-pixel blend against whatever is already in the backing store, which is
the kind of thing that turns a partial flush into a visible artefact.

But ARGB32 is what the **hardware-proven** build used, and this package changes
it on reasoning rather than on measurement. It is a deliberate, single-variable
change with a one-environment-variable rollback (`ASCENT_OVERLAY_FMT=argb32`),
and bench step **A** is where it is judged.

If a reviewer thinks changing a proven parameter on theory is the wrong call
for this phase, that is a reasonable position and the rollback is trivial.
