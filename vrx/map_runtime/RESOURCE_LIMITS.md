# Resource limits

Every externally-controlled or growing structure, its hard limit, where the
limit is enforced, and what happens when it is reached. "Externally controlled"
means an attacker or a malfunctioning peer can influence it.

## Hard limits

| Structure | Limit | Constant | Enforced in | On reaching it |
|---|---|---|---|---|
| Telemetry ring (per direction) | 262 144 B data + 128 B header | `A_RING_DATA_BYTES` | `ascent_ring.c` | Newest-wins overwrite; reader detects the lap, skips to the freshest half, counts `laps`, resyncs the parser |
| Single ring write | 262 144 B | `A_RING_DATA_BYTES` | `a_ring_write` | Only the freshest tail is kept; `oversize_trims++` |
| Ring drain per engine tick | 32 768 B | `RING_MAX` | `ascent_map_engine.c` | Remainder waits for the next tick (20 Hz = 640 KiB/s, 14x the line rate) |
| CRSF assembly buffer | 256 B | `A_CRSF_BUF` | `ascent_crsf.c` | Unreachable by construction (max frame 64 B); a defensive drop-oldest path exists and counts `overflow_drops` |
| CRSF frame length | 2..62 | `A_CRSF_MAX_LEN` | `parse_buffered` | Rejected, `len_rejected++`, resync by one byte |
| CRSF retained tail | <= 64 B | — | `parse_buffered` | Proven bound: an incomplete candidate needs `i+2+L > n` with `L <= 62` |
| MAVLink reassembly buffer | 1024 B | `A_MAV_BUF` | `ascent_mavlink.c` | Unreachable (max v2 frame 280 B); defensive drop-oldest counts `overflow_drops` |
| MAVLink payload | 255 B | `A_MAX_PAYLOAD` | `try_frame` | Wire length is clamped before the copy |
| CoT document | 65 536 B | `A_COT_MAX_DOC` | `a_cot_parse` | Truncated to the limit, `oversize++`; parsing continues on the prefix |
| CoT attribute value | 256 B | `A_COT_ATTR_CAP` | `store()` | Truncated, `attr_truncated++` |
| CoT entity lookahead | 12 B | — | `a_cot_unescape` | No entity expansion is possible; a billion-laughs payload is inert |
| Engine receive buffer | 65 536 B | `A_COT_MAX_DOC` | `RXBUF` | Static, not on the stack |
| Datagrams per socket per tick | 64 | `DRAIN_MAX` | `telemetry_poll` | Remainder waits; a flood cannot stop frame production |
| Mission objects | 64 | `A_MISSION_CAP` | `ascent_objects.c` | **Rejected**, `mission_rejected_full++`. Never evicted. |
| External objects | 64 | `A_EXT_CAP` | `ascent_objects.c` | Expired reclaimed first, then LRU eviction; both counted |
| Object UID stored | 63 chars + NUL | `A_UID_CAP` | `a_obj_ext_update` | Truncated for display only; **identity uses the full UID's hash**, so no aliasing |
| Object label | 47 chars + NUL | `A_LABEL_CAP` | `a_strlcpy` | Truncated, always NUL-terminated |
| Object type string | 47 chars + NUL | `A_TYPE_CAP` | `a_strlcpy` | Truncated |
| External object TTL | 1 s .. 24 h | `A_EXT_MIN/MAX_TTL_MS` | `a_obj_ext_update` | Clamped |
| Mission staging timeout | 10 s | `A_MISSION_STAGE_TIMEOUT_MS` | `a_obj_mission_tick` | Partial mission is committed rather than hanging |
| Label characters drawn | 22 | literal in `render()` | `a_text` | Truncated; drawing is clipped regardless |
| Text scale | 1..8 | — | `a_text` | Clamped |
| Draw coordinates | ±4096 | `A_COORD_LIM` | `line_impl` | Clamped before Bresenham so iteration is bounded; `a_px` clips every write |
| Circle radius / thickness | r <= 2048, t <= r | — | `a_circle` | Clamped |
| Frame file | 2 448 120 B | `A_FRAME_FILE_BYTES` | `ascent_frame.c` | Fixed; never grows |
| Frame buffers | 3 | `A_FRAME_BUFFERS` | `ascent_frame.h` | Fixed |
| Frame seqlock retries | 4 | — | `a_frame_consumer_take` | Returns `A_FRAME_TAKE_TORN`; never returns a mixed frame |
| SQLite page size | 512..65 536, power of two | `A_SQL_PAGE_MAX` | `a_sql_open` | Database rejected |
| SQLite record payload | 2 000 000 B | `A_SQL_BLOB_MAX` | `read_payload` | Rejected, `oversize++` |
| SQLite b-tree depth | 32 | — | `find_row` | Loop terminates, `not_found++` |
| SQLite overflow chain | 65 536 pages | — | `read_payload` | Loop terminates, `malformed++` |
| Tile mosaic | 1536 × 1024 × 4 = 6 291 456 B | `SW`,`SH` | `load_mosaic` | Single allocation at startup; never reallocated |
| Decoded tile copy | min(decoded, 256) px | — | `load_mosaic` | Only the decoded extent is copied |
| Tap fd table | 1024 descriptors | `A_TAP_FDMAX` | `ascent_tap_core.c` | Higher descriptors are never mirrored; `out_of_range++` |
| Tap probes | 1 per descriptor lifetime | — | `a_tap_needs_probe` | Cached thereafter |
| Diagnostic capture | 4 MiB default | `ASCENT_TAP_CAPTURE_BYTES` | `mirror()` | Stops writing; the live ring is unaffected |
| Engine log | unbounded on disk | — | — | **See below** |
| Shim log | unbounded on disk | — | — | **See below** |
| Open files, engine | 4 steady-state | — | — | map.sqlite closed after load; 3 UDP sockets + 0 (mappings hold inodes) |
| Open files, shim | 0 steady-state | — | — | the mapping holds the inode; the fd is closed immediately |

## Total memory

| Component | Bytes |
|---|---|
| Engine: tile mosaic | 6 291 456 |
| Engine: frame file (tmpfs) | 2 448 120 |
| Engine: objects, parsers, buffers | ~90 000 |
| Tap: two rings (tmpfs) | 524 544 |
| Shim: scratch frame | 816 000 |
| Shim: QImage + QPixmap | ~1 632 000 (Qt-owned) |
| **Total attributable** | **~11.8 MB**, of which ~3.0 MB is tmpfs |

Qt itself, already resident in GlassesUI, is not counted. The engine additionally
dlopens libQt5Core and libQt5Gui in its own process; that cost was present in the
hardware-proven build and is unchanged.

**Verified:** the soak ran 200 000 engine ticks (2.8 simulated hours) with RSS
flat between the midpoint and the end (8060 kB → 8060 kB) and zero descriptor
growth.

## The two unbounded things, stated plainly

**Log files.** `/tmp/ascent_map_engine.log` and `/tmp/ascent_frame_overlay.log`
are opened `O_APPEND` and never rotated. The engine writes ~17 lines per 30 s,
roughly **35 kB/hour**, so a multi-day session on a small tmpfs is a real
consideration. There is no rotation in this build. Mitigation for the bench is
to truncate them between runs, which the procedure in `BENCH_TEST_PLAN.md` does.
Rotation is listed as follow-on work.

**Shim task queue.** One 24-byte task is allocated per 100 ms tick and freed by
Qt's destroy callback. If the Qt event loop stalls, the queue grows at ~240
bytes/s. This is only reachable behind an already-stalled GUI thread, at which
point the map is not the problem. Noted rather than fixed.


---

# Phase 2 additions

Every structure added in Phase 2 is bounded at initialisation and none grows
with the size of the tile database, the distance travelled, or the length of
the session.

## Tile cache — `src/ascent_tiles.c`

| | |
|---|---|
| Slots | `A_TILE_SLOTS_DEF` **48**, clamped to `[8, 256]` |
| Bytes per slot | 256 x 256 x 4 = **256 KiB** |
| **Default footprint** | **12 MiB** |
| **Hard ceiling** | 256 slots = **64 MiB** |
| Allocated | entirely at `a_tiles_init()` |
| Grows with database size | **no** |
| Grows with distance travelled | **no** |
| Allocation on the render path | **none** |

Every slot's pixel buffer is allocated up front, so the high-water memory mark
is reached at startup rather than after an hour of flight. `a_tiles_free()`
releases all of it and is safe to call twice.

Sizing rationale (a 600x340 viewport needs at most 4x3 = 12 tiles; 30 with a
one-tile prefetch border; 42 to also hold one viewport of the previous zoom
during a transition) is in `TILE_PAGING_ARCHITECTURE.md` §6. The engine logs a
warning if the configured cache cannot hold one viewport.

**Tested:** 4 000 frames of movement across a 106 km corridor leave residency at
32 of 32 slots; 30 zoom changes against a 12-slot cache never exceed the bound;
20 000 interleaved random zoom-and-move frames never exceed it.

## Decode scratch — `src/ascent_tiles.c`

One 256 KiB buffer for the life of the pager. Added by **P2-B** so a failed
decode cannot disturb a resident tile. Fixed, never reallocated.

## Negative cache — `src/ascent_tiles.c`

| | |
|---|---|
| Entries | `A_TILE_NEG_DEF` **512**, clamped to `[64, 8192]` |
| Bytes per entry | 8 (one `au64` key) |
| **Footprint** | **4 KiB** |

A fixed ring of keys the database does not contain. Recycles rather than
growing. The database is read-only and static, so a remembered absence can
never go stale.

## Per-frame I/O budget — `src/ascent_tiles.c`

`A_TILE_LOADS_DEF` **6** SQLite lookups plus decodes per rendered frame,
clamped to `[1, 64]`. This is what bounds worst-case frame time against an
unknown decode cost, and it is the first thing to reduce if `us_prepare_max`
approaches the frame period on hardware.

Prefetch shares the same budget and never exceeds it.

## Zoom commit wait — `src/ascent_tiles.c`

`commit_wait_max` **10** ticks (1 s at 10 Hz). Bounds how long a pending zoom
may be withheld, so an unsatisfiable level still becomes visible.

## Overlay rebuilds — `src/ascent_overlay.c`

| | |
|---|---|
| Hard cap | `A_OVL_CAP_DEF` **64**, `ASCENT_OVERLAY_CAP` to override |
| Past the cap | the policy returns IDLE; the overlay **fails invisible** |

This is what bounds the known `QLabel` leak on a genuine parent change. Phase 1
described that leak as "one per window change", which is unbounded over a
session; Phase 2 makes popups and transients cost nothing at all and caps the
remainder absolutely.

**Tested:** 200 000 ticks of hostile window churn stop at exactly 64 widgets;
500 000 randomised ticks with half the builds failing stay under a 1 000 cap.

## Queued GUI work — `src/ascent_frame_overlay.c`

`A_MAX_PENDING` **2** outstanding queued slot invocations. A stalled GUI thread
therefore cannot accumulate work that later runs as a burst. Drops are counted
as `posts_dropped`.

**P2-E:** the budget is released on both the call and the destroy path. Releasing
it only on the call path leaked a slot every time Qt discarded an invocation
without running it, which would have frozen the overlay permanently after two.

## Zoom control file — `src/ascent_map_engine.c`

Read of at most **23 bytes** from `/tmp/ascent_map_zoom`, polled every 250 ms.
The engine never writes it. Unparsable content is ignored.

## Still unbounded

Unchanged from Phase 1, and still true:

* **The two log files.** `/tmp/ascent_map_engine.log` and
  `/tmp/ascent_frame_overlay.log` grow without rotation. Phase 2 adds STAT
  blocks to both, emitted every 30 s — roughly 1.5 KiB/hour for the engine and
  1 KiB/hour for the shim, on top of the Phase 1 rate. `ASCENT_MAP_STATS=0` and
  `ASCENT_OVERLAY_STATS_MS=0` silence the additions. Log rotation remains
  deliberately not implemented.
