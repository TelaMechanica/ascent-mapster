# Phase2E — dynamic widget size — **HARDWARE-PROVEN** 2026-10-03

Engine `7211d57348036e774a3fe3909382ffe58a2ea5d6fa09961d4141b8596afad7bd`
**(rebuilt — the first engine change in this line)**.
Shim  `c9b6d861bf671bc4eb5e3d3b5af4b13faed4244e5d583a683e7030d42083babd`.
Tap   `35b27ea2…` unchanged.

Rollback pair, both hardware-proven: engine `78cc0b32…`, shim `ff88813f…`.

## What changed

`A_FRAME_W/H` are now **defaults, not the contract**. The header already
carried `width`, `height`, `stride`, `buffers`, `buf_bytes` and `file_bytes`;
what froze the geometry was that `hdr_valid()` *required* them to equal the
compile-time constants and both sides sized every allocation from those
constants. Phase2E makes both sides size from the header.

`A_FRAME_VERSION` 2 -> 3. A v2 producer and a v3 consumer now refuse each
other, which is the intended fail-closed behaviour for a semantics change.

### `hdr_valid()` is strictly stronger than before

It no longer compares against one hardcoded geometry. It checks the header is
**internally consistent** and within bounds:

```
stride     == width * 4
buf_bytes  == stride * height
file_bytes == hdr_bytes + buf_bytes * buffers
A_FRAME_MIN_W/H <= width/height <= A_FRAME_MAX_W/H
```

The old check never verified that stride, buf_bytes and file_bytes agreed with
each other — only that each matched 600x340. Every one of these fields sizes an
mmap or a memcpy, so each is treated as input even though our own producer
writes it, and all size arithmetic is done in `au64` so a corrupt header cannot
wrap a 32-bit intermediate into a small `file_bytes` for a huge width.

### The consumer maps what the header says

`attach()` now reads and validates the header **first**, then size-checks
against `probe.file_bytes`, then maps that many bytes and records `map_bytes`.
`detach()` munmaps `map_bytes`, never a constant — unmapping the wrong span is
its own bug class and was latent the moment geometry became variable.

`take()` sizes against the **attached** `buf_bytes` and returns
`A_FRAME_TAKE_DETACHED` when the caller's buffer is too small, so a consumer
that has not yet grown its scratch fails closed instead of overrunning.

### Geometry changes arrive as a new producer instance

The transport never resizes a live mapping under a reader. A resize is a new
producer with a new `instance_id`, which the consumer already follows. The shim
therefore handles geometry change in exactly one place — on attach.

## Acceptance results — all on hardware

| Requested | frame file | expected | map rendered | outside rect |
|---|---|---|---|---|
| 320x180 | 691,320 | 691,320 | 0.82 | 0.00 |
| 480x270 | 1,555,320 | 1,555,320 | 0.93 | 0.00 |
| 600x340 | 2,448,120 | 2,448,120 | 0.95 | 0.00 |
| 800x450 | 4,320,120 | 4,320,120 | 0.97 | 0.00 |
| 1024x576 | 7,078,008 | 7,078,008 | 0.98 | 0.00–0.03 |

Every frame file is byte-exact for `120 + w*h*4*3`. "Map rendered" is the
fraction of sampled pixels inside the expected rect that are map content;
"outside rect" samples a band immediately right of and below it, confirming the
widget is that size and not merely present.

```
geom_changes=5   vis_resyncs=5   scratch_grows=3   scratch_bytes=2359296
map_hides=0      map_shows=0     build_fail=0
sigbus=0  torn_retries=0  torn_giveups=0  seq_regress=0
posts_dropped=0  map_failures=0
```

`scratch_bytes` is 1024*576*4: the buffer grows to the largest geometry seen and
never shrinks, which costs memory but keeps a free/realloc out of the path the
SIGBUS handler can longjmp out of.

GlassesUI pid 5110 unchanged across the whole sweep. The engine restarts by
design — that is how a geometry change is delivered. `ar_ldy_gnd` untouched.

Host suite: **17 suites, 0 failures**, before and after.

## The hardware failure this went through first

The first hardware attempt **FAILED**: the shim followed the first geometry
change, rebuilt the overlay, and showed nothing. Counters said
`overlay built, total builds=1`, `map_hides=1`, `map_shows=0`.

Cause: the rebuild path reset the overlay policy but **not the Phase2C
visibility baseline**. That baseline had been learned against the old overlay
and the old widget set, so `stock_ui` evaluated true the instant the new
overlay armed, the map was hidden, and nothing ever restored it. The overlay
was built correctly and immediately hidden.

Fix: a geometry change now raises `VisResync`, the same flag an overflow
raises — clear the tracked set, relearn the baseline, show the map. One line,
reusing machinery Phase2C already had. `vis_resyncs=5` for five geometry
changes confirms it firing.

Two wrong diagnoses were made and discarded along the way, both recorded
because each looked convincing:

* **"The shim thread is dead / the log is frozen."** It was not. `SHIM STAT`
  blocks emit on a 30 s cadence, so a short observation window shows a frozen
  snapshot; `posts` later read 4551 -> 5916, proving it had been ticking.
* **"`a_ovl_init()` restores non-zero size minimums, so the policy can never
  adopt a window again."** Disproved by reading the code: `cand_size()` returns
  `1<<20` when `QWidget::geometry()` is unresolvable, so candidates pass any
  minimum.

## Not proven

* Sizes above 1024x576, and the `A_FRAME_MAX_W/H` 1920x1080 ceiling itself.
* Behaviour with an aircraft connected and live video.
* Phase2C menu interaction **after** Phase2E — needs one bench press.
* Long-run stability at a non-default size; the longest observed is minutes.
* Memory pressure at maximum geometry: 1920x1080 would be ~24.9 MB of tmpfs
  plus the same again mapped in two processes. Untested, and tmpfs is RAM.
