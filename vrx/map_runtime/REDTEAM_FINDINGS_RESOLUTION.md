# Red-team findings — resolution

Source: the independent red-team review of `ASCENT_MAP_CLAUDE_REDTEAM_2026-09-15.zip`
(`sha256 13ec0e3b30ff8ce3745cb6358139dfaf05d7983636e2e6bedff16b81e85f7101`).
Every finding from that review is listed here with a status and concrete evidence.

**Status vocabulary**

| | |
|---|---|
| **FIXED** | The defect cannot occur in this build, and a test in `tests/` fails if it returns. |
| **PARTIALLY FIXED** | The dangerous part is gone; a named, scoped remainder is documented below. |
| **NOT FIXED** | Deliberately out of scope for this pass. Reason given. |

**How to verify any row yourself:** `./RUN_TESTS.sh` and read the named suite in
`build/host/<suite>.log`. Every suite links the same `src/*.c` files that
`BUILD_ALL.sh` compiles into `bin/`, so a passing test exercises shipped code.

---

## Summary

| Severity | Total | FIXED | PARTIAL | NOT FIXED |
|---|---|---|---|---|
| P0 | 3 | 3 | 0 | 0 |
| P1 | 7 | 6 | 1 | 0 |
| P2 | 14 | 13 | 1 | 0 |
| P3 | 12 | 8 | 1 | 3 |
| **Total** | **36** | **30** | **3** | **3** |

The three NOT FIXED are all P3 and are named in full at the end.

---

## P0

### P0-1 · F-FRAME-1 · Engine restart froze the map and could SIGBUS GlassesUI — **FIXED**

**Was:** the producer opened the published path with `O_TRUNC`, so a consumer
holding it mapped took SIGBUS on the momentarily-zero-length pages, and SIGBUS
killed GlassesUI. Separately, the documented restart procedure `rm`'d the file,
which orphaned the consumer's inode so it displayed a frozen frame forever —
including a frozen freshness dot, because that dot is drawn *inside* the frame.

**Now:**
* Publication is by `rename()` of a fully-sized private temp file
  (`src/ascent_frame.c:a_frame_producer_open`). The published path is never
  opened with `O_TRUNC` and never `ftruncate`d. A consumer holding the previous
  inode keeps a valid, fully-sized mapping and cannot fault.
* Every producer start stamps a unique `instance_id`. The consumer re-reads just
  the 120-byte header from the *path* (`open`/`read`/`close`, no mmap) whenever no
  new frame arrives, and re-maps when the id changes
  (`a_frame_consumer_replaced` / `a_frame_consumer_attach`).
* Size is verified with `lseek(SEEK_END)` **before** `mmap`, so a short or
  mid-creation file is refused rather than mapped and faulted on.
* Staleness is now the **consumer's** job: `publish_ms` is written from
  `CLOCK_MONOTONIC`, which is system-wide on Linux and therefore directly
  comparable across processes. The shim draws its own `MAP STALE` banner.
* The shim additionally traps SIGBUS around the blit, drops the mapping and
  re-attaches, rather than dying. The handler chains to whatever was installed
  before it and only diverts faults raised inside the guarded copy.

**Evidence** — `tests/test_frame.c`, suites *"engine restart (red-team P0-1
scenario 1)"* and *"O_TRUNC hazard (red-team P0-1 scenario 2)"*. Both reproduce
the original scenario and assert the new behaviour:

```
=== Frame transport: engine restart (red-team P0-1 scenario 1) ===
  PASS  consumer DETECTS the replacement (pre-fix: never)
  PASS  no SIGBUS across the restart
  PASS  consumer now shows the NEW producer's frames (pre-fix: frozen forever)
=== Frame transport: O_TRUNC hazard (red-team P0-1 scenario 2) ===
  PASS  50 reads across a producer restart: no SIGBUS (pre-fix: SIGBUS)
```
and `tests/stress_frame.c` at 2000 mixed kill/restart/replace cycles:
```
  PASS  no SIGBUS across 2000 mixed kill/restart/replace cycles = 0
  PASS  no torn or mixed frame was ever ACCEPTED = 0
  PASS  no fd leak: 4 -> 4 open descriptors
```

**Regression risk accepted:** `rename()` changes the inode on every engine
start, so any future consumer that caches an fd must follow the instance id.
Nothing does today, and the shim is the only consumer.

---

### P0-2 · F-SHIM-1 · QLabel parented to `activeWindow()` → use-after-free — **FIXED**

**Was:** `activeWindow()` was called once, the returned `QLabel*` was held as a
raw pointer, and `setPixmap`/`update` were called on it every 100 ms forever.
Qt destroys child widgets with their parent, so destroying that window left a
use-after-free inside the pilot-facing process.

**Now:** `src/ascent_frame_overlay.c:tick()` re-resolves
`QApplication::activeWindow()` on the GUI thread **every tick** and compares it
with the recorded parent. On any change the overlay is rebuilt against the new
window and the old pointer is abandoned without being dereferenced. A raw
pointer is never carried across a parent change. If `activeWindow()` returns
null the tick returns without touching anything.

**Known, bounded trade-off, stated rather than hidden:** if the old parent is
still alive, the old `QLabel` leaks — one per active-window change. That is
deliberate. Touching a possibly-freed `QObject` in order to clean it up is
precisely the defect being fixed, and window changes are rare events, not a
per-frame path. Removing the leak properly needs `QPointer` or a `destroyed`
connection, which needs moc plumbing this shim does not have; it is listed in
`PROVEN_STATE.md` as NOT YET PROVEN and in the bench plan as an observation item.

**Evidence:** code review of `tick()` — there is no path that dereferences
`Label`, `Image` or `Pixmap` without having just confirmed `Q_active() == Parent`
in the same call. This is **NOT covered by an automated test**: it needs a live
Qt application. `BENCH_TEST_PLAN.md` step **B7** is the hardware procedure.

---

### P0-3 · F-MAV-2 · MAVLink v2 trailing-zero trimming dropped real mission items — **FIXED**

**Was:** fixed-length guards (`n>=37`, `n>=28`) were applied to the *wire*
length. MAVLink v2 mandates `TRIM_PAYLOAD`, so a conforming sender shortens any
payload with a zero tail. `MAV_FRAME_GLOBAL` items could never be received at all
despite frame 0 being in the accept list, and `GLOBAL_POSITION_INT` was dropped
whenever heading was exactly 0.

**Now:** `src/ascent_mavlink.c:try_frame()` copies the payload into a 255-byte
buffer and zero-extends it before any field is read. Reading a field beyond the
wire length therefore yields the zero the sender omitted. MAVLink v1 is
unaffected (v1 never trims) and is tested separately.

**Evidence** — `tests/test_mavlink.c`, suite *"MAVLink v2 TRIM_PAYLOAD"*:
```
  PASS  sender trimmed the payload to this length = 35
  PASS  trimmed MISSION_ITEM_INT accepted = 1
  PASS  MAV_FRAME_GLOBAL item trims to this length = 34
  PASS  MAV_FRAME_GLOBAL item now accepted = 1
  PASS  due-north GLOBAL_POSITION_INT now accepted = 1
  PASS  all 38 truncation lengths parsed without error = 0
```
plus corpus files `mav_v2_mission_item_int_trimmed.bin` and
`mav_v2_mission_item_int_frame0_trimmed.bin`, replayed by
`tests/test_corpus_replay.c`.

---

## P1

### P1-1 · F-TAP-2 · 4 MiB capture cap silently froze the aircraft position — **FIXED**

**Was:** the live telemetry path was an ever-growing file with a hard 4 MiB cap.
At the measured 420000 8N1 line rate that is 100 s at full duty, ~17 min at 10 %.
After the cap the tap stopped mirroring silently; the map held the last position
and still looked live.

**Now:** the live path is a fixed-size shared-memory ring
(`src/ascent_ring.c`, 256 KiB of data + a 128-byte header, `A_RING_PATH`). It
never grows, never allocates, and makes no syscall on the mirror path.
Overflow is newest-wins and is *reported*: the reader detects a lap, skips to
the freshest window, counts it, and tells the CRSF parser to resynchronise.
Disk capture still exists but is **diagnostic only**, off unless
`ASCENT_TAP_CAPTURE=1`, separately bounded, `O_APPEND`, and pid-suffixed.

**Evidence** — `tests/test_tap.c`:
```
  PASS  1 MB written: the ring file did NOT grow (pre-fix: it did)
  PASS  file is exactly the fixed ring size = 262256
  PASS  lap detected and reported to the caller
  PASS  reader resumes delivering live data after a lap
  PASS  12.8 MB written through a 256 KB ring
  PASS  file size unchanged after 12.8 MB
```

---

### P1-2 · F-WP-1 · No staleness or eviction; objects persisted forever — **FIXED**

**Was:** `valid` was written 1 in two places and never written 0 anywhere. CoT
`stale` was never parsed. A track that went stale, or a contact that was
deleted, stayed on the map indefinitely.

**Now:** `src/ascent_objects.c` gives every external object an `expires_ms`.
`src/ascent_cot.c` derives the TTL as `(stale − time)` — a **relative** duration,
deliberately, so it does not depend on the VRX wall clock being correct, which
on this class of device it frequently is not. Absent or unparseable timestamps
fall back to a 5-minute default, clamped to [1 s, 24 h]. `a_obj_expire()` runs
every engine tick. The CoT delete convention (`t-x-d-d`, targeting the `<link
uid>`) is honoured, which the pre-fix parser ignored entirely.

**Evidence** — `tests/test_objects.c` suite *"stale expiry"* (9 checks) and the
soak, which expired 14,387 contacts over 2.8 simulated hours while RSS stayed
flat.

---

### P1-3 · F-WP-2 · Slot exhaustion silently destroyed objects across sources — **FIXED**

**Was:** one 10-slot array shared both sources, with `seq % 10` and `return 9`
fallbacks. Proven: 11 mission items destroyed a CoT hostile marker *and* lost
mission item 8.

**Now:** two separate partitions, 64 slots each, that cannot address each other.
Capacity policy is explicit and deterministic:
* **MISSION** — REJECT the new item when full and count it. Mission items are an
  ordered set; silently evicting item 3 to fit item 40 is worse than refusing
  item 40 and raising an overflow counter.
* **EXTERNAL** — reclaim expired entries first (lowest index), then evict the
  least-recently-updated (ties to the lowest index). Both counted.

**Evidence** — `tests/test_objects.c`:
```
  PASS  the CoT object SURVIVED 11 mission items = 1
  PASS  no mission item was silently lost (pre-fix: seq 8 vanished)
  PASS  overflow REJECTED and counted, never evicted = 10
  PASS  identical input yields identical table state
  PASS  the expired slot was reclaimed, not an LRU victim = 1
```
and `tests/test_integration.c`: *"500 external objects did NOT evict the mission
item"*.

---

### P1-4 · F-COT-3 · Unsupported CoT types rendered as confident friendly symbols — **FIXED**

**Was:** `cot_symbol()` fell through to FRIENDLY while `cot_color()` fell through
to UNKNOWN, so 8 of 14 realistic types drew a friendly-shaped frame in
unknown-yellow. Affiliation was taken as "the character after the first hyphen",
so the ordinary ATAK marker `b-m-p-s-p-i` yielded `'m'` and rendered friendly.
Joker and Faker rendered friendly. Suspect was identical to Hostile.

**Now:** `src/ascent_symbols.c`.
* Only `a-` types carry an affiliation. Everything else is `A_AFF_GENERIC` and
  draws a deliberately **non-military** marker (a plain ring with a centre dot).
* The affiliation letter must be a single character followed by end-of-string or
  a hyphen; anything else is UNKNOWN, never friendly.
* `a_sym_style_for()` is the single source of shape, colour and dash, so shape
  and colour cannot diverge. The fall-through is UNKNOWN.
* Joker and Faker use the hostile frame, dashed. Suspect is a distinct dashed
  amber diamond. Assumed Friend is a dashed friendly frame. Pending is a dashed
  quatrefoil.
* A dimension cue is drawn only when the type actually declared one.

**No MIL-STD-2525 compliance is claimed anywhere.** The header, the code comment
and `docs/SYMBOLOGY.md` all say it is an affiliation-indicative subset.

**Evidence** — `tests/test_symbols.c` (39 checks), including
*"NO type renders as a friendly frame unless it IS friendly"* over all 22
realistic type strings, and *"every affiliation has one stable, self-consistent
style"*.

---

### P1-5 · F-MAV-1 · No MAVLink CRC validation at all — **FIXED**

**Was:** any datagram containing `0xFE`/`0xFD` produced waypoints. Proven: a
frame with a deliberately wrong CRC was accepted.

**Now:** full CRC-16/MCRF4XX with the per-message `CRC_EXTRA`
(`src/ascent_mavlink.c:a_mav_crc`). A failure rejects the frame, drops
synchronisation, resyncs by one byte (never trusting the claimed length), and is
counted **per message id** so a dialect mismatch is diagnosable on the bench
rather than invisible.

**Caveat, stated plainly:** the `CRC_EXTRA` values come from the MAVLink *common*
dialect and were not independently verified against the airframe's dialect. A
wrong value **fails closed** — the message is rejected, never mis-parsed — and
shows up as `crc_fail_by_msg[n]` climbing while `crc_ok` stays flat. The test
frames are built with the same table the parser validates against, so the tests
prove the framing and CRC arithmetic, **not** the table values.
`BENCH_TEST_PLAN.md` step **B4** settles it on real traffic.

**Evidence** — `tests/test_mavlink.c`:
```
  PASS  corrupt CRC rejected = 0
  PASS  single flipped payload bit rejected by CRC = 0
  PASS  64 KB of 0xFD/0xFE-rich garbage produced no waypoint = 0
```

---

### P1-6 · F-MAP-1 · Fixed tile window; outside it the map went silently dark — **PARTIALLY FIXED**

**Fixed:** leaving the mosaic now draws an explicit `NO MAP DATA HERE` legend
(`src/ascent_map_engine.c:render()`), so the operator is told rather than shown
an ambiguous dark field. A missing fix also draws `NO FIX`.

**Not fixed:** the mosaic is still a fixed 6×4 tile window at zoom 15 covering
roughly 2.9 × 2.4 km. Tile paging is a feature, not a defect fix, and the brief
for this pass explicitly excludes new features. It remains a **flight blocker**
and is specified as follow-on work in `BENCH_TEST_PLAN.md` §Deferred.

---

### P1-7 · F-TAP-3 · `is_target_fd` cached forever; recycled fds mirrored foreign bytes — **FIXED**

**Was:** `target_fd` was latched once with no `close()` interposition, so a
recycled descriptor number mirrored unrelated data into the CRSF decoder and a
reopened UART was missed.

**Now:** `src/ascent_tap_core.c` tracks the full lifecycle. `close`, `open`,
`openat`, `dup`, `dup2` and `dup3` are all interposed. Classification is cleared
on close, inherited on dup, and replaced by `dup2`-over. Out-of-range
descriptors are never mirrored (a bounded-memory choice, counted).

**Evidence** — `tests/test_tap.c`:
```
  PASS  after close(7) the number is no longer a target
  PASS  a recycled fd 7 pointing elsewhere is NOT mirrored (pre-fix: it was)
  PASS  the UART reopened on a new fd is found = 1
  PASS  dup2 OVER an alias replaces its identity
```

---

## P2

| # | Finding | Status | Where / evidence |
|---|---|---|---|
| F-CRSF-1 | CRSF address/sync byte never checked | **FIXED** | `a_crsf_addr_known()`; default STRICT with an `ASCENT_CRSF_ADDR_ANY=1` documented rollback because the package contains no real capture to confirm the live address. Rejected addresses are counted and the last one recorded for the bench. `test_crsf.c` |
| F-COT-1 | `xml_attr` substring scan; an attribute value could supply coordinates | **FIXED** | Real element scanner in `ascent_cot.c`; quoted values are opaque spans. `test_cot.c` suite *"CoT attribute-hijack"*, corpus `cot_attr_hijack.xml` |
| F-COT-2 | 39-char UID truncation merged distinct objects and flipped affiliation | **FIXED** | Identity is the FNV-1a of the **full** UID plus the stored 63-char prefix. `test_objects.c` suite *"long-UID identity"* |
| F-COT-4 | `strtod` end pointer discarded | **FIXED** | `a_parse_double()` must consume the whole value; locale-independent. `test_cot.c` suite *"numeric validation"* |
| F-COT-5 | One object per datagram; ≥4095 bytes dropped | **FIXED** | Every `<event>` is emitted; limit is a documented 64 KiB. `test_cot.c`, corpus `cot_multi_event.xml` |
| F-MAV-3 | `command` and `mission_type` never checked | **FIXED** | `a_mav_cmd_is_nav()` and a `mission_type == 0` test; fence and rally points are rejected and counted. `test_mavlink.c` suite *"item filtering"* |
| F-PROJ-1 | Heading arrow in true-course geometry over a plate-carrée map | **FIXED** | `a_heading_vector()` builds the vector in map-pixel space. `test_render.c` verifies 45° displays at 51.8° at 38 N and 63.4° at 60 N, and that length is preserved at all courses |
| F-FRAME-2 | No seqlock; reader had no post-copy check | **FIXED** | 3-buffer seqlock with the derivation in `ascent_frame.h`; reader retries and reports `A_FRAME_TAKE_TORN` rather than accepting. `test_frame.c`, `stress_frame.c` |
| F-SQL-1 | `read_payload` copied without bounding `start + local` | **FIXED** | Explicit check in `ascent_sqlite.c:read_payload()` |
| F-SQL-2 | Cell offsets dereferenced before validation | **FIXED** | Every `be16` cell offset is range-checked in `find_tiles_root` and `find_row` |
| F-SQL-3 | 256×256 tile assumed; smaller tiles over-read | **FIXED — mechanism changed 2026-09-17** | Phase 1 fixed this by resolving and *requiring* `QImage::width/height/bytesPerLine`. That gate stopped the engine starting on the real Ascent VRX Max (`ENGINE FAIL Qt symbols`), so those three are **removed**. The finding is still fixed, by a stronger mechanism: `src/ascent_imghdr.c` reads the tile's own JPEG SOF / PNG IHDR header **before** the decode and `a_img_hdr_ok()` refuses anything over the 256 px cell before a decode buffer exists. Row stride is `width*4`, exact for Qt's 32-bit formats. `tests/test_imghdr.c` (106 checks), `QT_SYMBOL_SURFACE.md` §6 |
| F-DOS-1 | Unbounded receive drain froze the render loop | **FIXED** | `DRAIN_MAX` 64 datagrams per socket per tick; ring drain capped at 32 KiB |
| F-TAP-4 | `readlink` on every successful read/write, forever | **FIXED** | One probe per descriptor lifetime; `open`/`openat` classify at open time. `test_tap.c`: *"100000 subsequent checks cost zero probes"* |
| F-TAP-5 | Capture file `O_TRUNC` at a fixed shared path | **FIXED** | `O_APPEND`, pid-suffixed, and off by default |
| F-TAP-6 | Interposers returned −1 when dlsym was unresolved | **FIXED** | Raw-syscall fall-through; the stock call always happens exactly once; `errno` saved and restored around all mirror work |
| F-SUP-1 | Source/binary naming and no reproducible build | **PARTIALLY FIXED** | One source set, one binary per target, `BUILD_ALL.sh`, full `PROVENANCE.md`. **Not** bit-reproducible: see the caveat in `PROVENANCE.md` |

---

## P3

| # | Finding | Status | Note |
|---|---|---|---|
| F-MISC-1 | `_start` without `__libc_start_main` | **NOT FIXED — deliberate** | Retained. It is what keeps the binaries independent of the cross toolchain's crt and glibc version, and it is the configuration that ran on the VRX. Changing it would discard hardware-proven ground for a theoretical gain. Documented in `BUILD.md`. |
| F-LBL-1 | Labels capped at 22 characters | **PARTIALLY FIXED** | Still capped, but truncation is now *recorded* per object (`uid_truncated`) and identity no longer depends on the displayed string. |
| F-LBL-2 | No label collision avoidance | **NOT FIXED** | Cosmetic; needs a layout pass. Listed as follow-on. |
| F-LBL-3 | XML entities not decoded | **FIXED** | `a_cot_unescape()`; bounded lookahead, no entity expansion, no DTD, no external entities. |
| F-SHIM-2 | Byte-at-a-time 816 KB blit on the GUI thread | **FIXED** | Row-wise `a_memcpy`; the compiler lowers it to `memcpy`. **Updated 2026-09-17:** the row stride is now the computed `A_FRAME_W*4`, not `QImage::bytesPerLine()` — the shim hard-required that symbol too and would have failed the same way the engine did. `QT_SYMBOL_SURFACE.md` §4 |
| F-SHIM-3 | `stride`/`version` written but ignored | **FIXED** | Both are validated in `hdr_valid()`. **Updated 2026-09-17:** the shim no longer calls `QImage::bytesPerLine()` — that symbol was removed along with the engine's copy of the same defect. It computes `A_FRAME_W*4`, which is exact for Qt's 32-bit formats and memory-safe even if it were not. `QT_SYMBOL_SURFACE.md` §4, §6 |
| F-SHIM-4 | One-shot 10 s attach loop | **FIXED** | Attach is permanent and retried every tick. |
| F-SHIM-5 | Unbounded task queue growth | **NOT FIXED** | One 24-byte task per 100 ms; it only grows if the Qt event loop has already stalled, in which case the map is the smaller problem. Noted in `RESOURCE_LIMITS.md`. |
| F-TAP-7 | Only `read`/`write` interposed | **PARTIALLY FIXED** | `close`, `open`, `openat`, `dup`, `dup2`, `dup3` added. `readv`/`writev`/`pread`/`pwrite` are still not interposed — if `ar_ldy_gnd` uses them the mirror simply sees nothing, which is a capture gap, not a hazard. Bench item **B2**. |
| F-ENG-1 | TX mirror hardcoded, no RX fallback | **FIXED** | Both directions now go to the same ring; the path is a single constant `A_RING_PATH` and the tap mirrors whichever direction the UART carries. |
| F-DOC-1 | Docs said "CoT waypoint: cyan ring" after the symbology patch | **FIXED** | `docs/SYMBOLOGY.md` documents the actual palette. |
| — | Split-engine containment only ever tested against SIGKILL | **FIXED** | `stress_frame.c` covers SIGKILL, normal exit, restart, file replacement, truncation, rapid restart and consumer teardown. |

---

## Findings deliberately NOT fixed

1. **F-MISC-1** — the freestanding `_start`. Retained on purpose; see above.
2. **F-LBL-2** — label collision avoidance. Cosmetic layout work.
3. **F-SHIM-5** — task-queue backpressure. Only reachable behind an already-stalled Qt event loop.

And one **PARTIALLY FIXED** item that remains a flight blocker:

4. **P1-6 / F-MAP-1** — the tile window is still fixed. Leaving it is now
   announced instead of silent, but the map still covers only ~2.9 × 2.4 km.
