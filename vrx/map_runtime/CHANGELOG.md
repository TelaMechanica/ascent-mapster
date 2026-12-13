# Changelog

## Phase2C-rev — 2026-10-03 — menu detection that works (shim only)

**Engine not rebuilt.** `78cc0b32…` and tap `35b27ea2…` byte-identical.
Only `libascent_frame_overlay.so` changed (`bf948c2b…` -> `0ae982b9…`).

Gate 3 **PASSES**: the overlay yields when the stock menu opens and returns
when it closes, hardware-proven, verified by counters and by screenshot.

Phase2C's popup/modal mechanism is **disproven** — both detectors returned
null through an open menu. GlassesUI shows its menu as a plain `QWidget`, so
the shim now interposes `QWidget::show()`, `hide()` and `setVisible(bool)` and
observes the host's own calls.

Three hardware-found defects, each fixed:

1. `-fvisibility=hidden` + `--gc-sections` **deleted** the interposers outright.
   They need `visibility("default")` and `used`.
2. Binding the real functions in `resolve()` swallowed GlassesUI's startup for
   ~12 s — blank OSD, null `activeWindow()`, no attach. Binding is now lazy on
   first call.
3. Counting widgets cannot work: Qt does not call `hide()` on children, so the
   menu's 85 children were never retired and the map latched hidden. Raising
   the bound 64 -> 512 cleared `vis_overflow` and did **not** fix the latch,
   proving the bound was not the cause. A hide while elevated above a learned
   resting baseline is now the close edge.

New counters: `vis_show_calls`, `vis_hide_calls`, `vis_setvisible_calls`,
`vis_foreign_visible`, `vis_foreign_peak`, `vis_overflow`, `vis_bind_fail`,
`vis_baseline`, `vis_resyncs`, `vis_close_edges`.

No positioning, no resize, no frame-contract change.

## Phase2C — 2026-09-30 — menu detection (shim only)

**Engine not rebuilt.** `78cc0b32…` and tap `35b27ea2…` are byte-identical to
the hardware-tested binaries. Only `libascent_frame_overlay.so` changed
(`db0a5dc1…` -> `bf948c2b…`).

### Fixed
* **Menu detection.** `activeWindow()` was the wrong instrument: a Qt popup never
  becomes the active window, so a `QMenu` was invisible to it. That is why
  Phase2B measured `map_hides=0` with the menu visibly on top. Detection now uses
  `QApplication::activePopupWidget()` and `activeModalWidget()`, which match how
  GlassesUI actually builds its UI.
* **Two symbol lookups that could never succeed.** `QWidget::move(int,int)` and
  `QWidget::geometry()` are declared **inline** in Qt's headers and emit no
  symbol in any Qt build. Replaced by the exported `move(const QPoint&)` and
  `frameGeometry()` forms. The earlier const-qualification theory in
  `QT_SYMBOL_SURFACE.md` §2 is superseded — the real split is inline vs
  out-of-line.

### Added
* Optional lookups for `move(QPoint)`, `resize(QSize)`, `setGeometry(QRect)`,
  `activePopupWidget()`, `activeModalWidget()`. All via `rs()`, never `R()` —
  nothing became hard-required.
* Counters `popup_detects`, `modal_detects`, `menu_hides`, `menu_shows`,
  `menu_false_positives`, and a `menu_detection_mechanism=` startup line.
  `map_hides`/`map_shows` retained as aliases.
* Capability lines for Phase2D/2E planning.
* `PHASE2C_MENU_DETECTION.md`.

### Deliberately NOT done
* Position is resolved and reported but **not called** — Phase2D.
* Resize is resolved and reported but **not called** — Phase2E, because
  `A_FRAME_W/H` are shared compile-time constants.
* The frame contract, the engine, and the direct CoT listener are untouched.
* The legacy dead lookups are **retained** so a bench log still shows them
  failing and the record stays honest.



## 2026-09-18 — Phase 2b: frozen display, and menu behind the map

Two confirmed hardware defects, **both in the shim, both introduced by
Phase 2**. `SHIM_DISPLAY_FIX.md` carries the full analysis.

**`bin/ascent_map_engine` is byte-identical** to Phase 2a
(`78cc0b32…d869e805a`). No engine source was touched.

### Fixed — the display froze on the first frame

The bench isolated it precisely: engine healthy, zoom committing, published
pixels demonstrably different per zoom level (two distinct pixel-only
SHA-256s), every shim counter climbing — and the screen stuck on the first map.

The shim acquired the QImage's pixel base **once**, at build, and wrote through
that cached pointer forever. `QImage::bits()` is non-const and detaches, so
that is unsound the moment the image data is shared with the QPixmap.

The hardware-proven POC shim used the *same* pattern and worked, because it
used `Format_ARGB32`: that differs from the raster pixmap's native premultiplied
format, so `QRasterPlatformPixmap::createPixmapForImage` took its
`convertToFormat()` branch and **deep-copied the current pixels every frame**.
Phase 2 changed the format to `Format_RGB32`, which *equals* that native format,
so the same code took `image = sourceImage` — a **shallow share**. The QPixmap
and the QLabel's copy then referenced the buffer we were mutating behind Qt's
back, and Qt was free to conclude nothing had changed.

* **`src/ascent_surface.{h,c}` (new).** Re-acquires the destination base
  immediately before every copy; a failed acquire means **do not present**
  rather than re-showing what Qt still holds.
* The cached `Bits` pointer is gone.
* `QImage` format default is back to the hardware-proven **ARGB32**;
  `ASCENT_OVERLAY_FMT=rgb32` still selects RGB32 and is now safe, but is not
  the default and has never run on a device.
* Counters: `surf_acquires`, `surf_writes`, `surf_rebinds`,
  `surf_acq_fail`, `present_skipped`.

Ruled out by source, not guesswork: the QImage never pointed at the mmap.
`take()` copies into `Scratch` (malloc'd once, never remapped) before anything
reaches Qt, so `remaps=2` was invisible to it. The requested safety property was
already satisfied and is kept.

### Fixed — the stock menu appeared behind the map

Phase 2 added a 0.5 Hz `raise()`. The proven shim raises **once**, at build.
The periodic version reasserted the map above anything shown later, and with
`QWidget::geometry()` unresolved the popup filter could not compensate
(`ovl_popup_rej=0`).

* **Periodic re-raise is OFF by default** (`ASCENT_OVERLAY_RAISE_MS=0`) —
  a reversion to proven behaviour. A widget shown later now lands above the map
  by ordinary Qt sibling ordering.
* **The map yields to stock dialogs:** when `activeWindow()` is a window other
  than the overlay's parent, the map is hidden and restored on return.
  `QWidget::hide()` is resolved **optionally** — no new hard requirement. While
  hidden the shim keeps consuming frames so the transport and staleness logic
  stay healthy. Counters: `map_hides`, `map_shows`.
* Stated limit: the yield fires only when the dialog is a separate active
  window. If GlassesUI's menu is a child of the same top-level window,
  removing the re-raise is what covers it. `map_hides` at the bench says which.

### Added — the regression harness

`tests/test_surface.c` (**50 checks**) drives the real producer, real consumer
and real surface module, with Qt replaced by a hostile acquirer that returns a
**different, poisoned buffer on every call**. Two payloads differing at every
pixel; the second must reach the buffer that would be painted. It also runs the
**old cached-base implementation as a control and asserts it FAILS** — so the
harness is proven to discriminate. Plus acquire failure, padded stride with a
guard band, stride clamping, and delivery across a producer restart and remap.

### Not regressed

Producer restart/remap handling, `ovl_builds=1`, no SIGBUS, no `/dev/fb0`, no
UART ownership, bounded GUI posting, and all engine paging/zoom behaviour.
`src/ascent_frame.c` and the UART tap are untouched; the tap still builds
byte-identical to Phase 1.

| | Phase 2a | Phase 2b |
|---|---|---|
| Suites | 16 | **17** |
| `test_surface` | — | **50 checks** (new) |
| Everything else | unchanged counts | unchanged counts |

---

## 2026-09-17 — Phase 2a: corrective, `ENGINE FAIL Qt symbols`

**A confirmed hardware regression.** On the Ascent VRX Max (RK3568, Qt 5.15.10,
linuxfb) the Phase 2 engine started, logged `ENGINE FAIL Qt symbols` and exited
before rendering anything.

### Root cause — NOT introduced by Phase 2

`qt_init()` is **byte-identical** between the Phase 1 corrective package and
Phase 2. The hard gate was introduced by **Phase 1 (2026-09-15)** as its fix for
red-team **F-SQL-3** ("256×256 tile assumed; smaller tiles over-read"), which it
fixed by resolving and *requiring* three additional `QImage` accessors:

```
_ZNK6QImage5widthEv
_ZNK6QImage6heightEv
_ZNK6QImage13bytesPerLineEv
```

None of the three exists in the target's `libQt5Gui.so.5.15.10` — confirmed on
device with `nm -D`, `readelf -Ws` and `objdump -T`. Every symbol that *does*
resolve there is non-const (`_ZN6QImage…`); every one that fails is
const-qualified (`_ZNK6QImage…`).

Phase 1 recorded the risk itself — `PROVEN_STATE.md` listed these as unproven
item #2 and `BENCH_TEST_PLAN.md` anticipated this exact failure text. Phase 2's
error was shipping on top of an unproven hard gate without revisiting it. This
is **an ABI/symbol-resolution regression, not evidence that Qt raster decoding
is unsupported**: the POC decoded the real TAK JPEG tiles on this same device
using the non-const set.

### Fixed — the engine uses only the hardware-proven five

`src/ascent_map_engine.c`. The three const accessors are **removed**. The
engine now resolves exactly the five non-const `QImage` symbols the
hardware-proven POC used, and each failure names its own symbol instead of the
undifferentiated `ENGINE FAIL Qt symbols`.

Full per-symbol accounting, engine and shim, proven vs introduced:
**`QT_SYMBOL_SURFACE.md`**.

### Added — `src/ascent_imghdr.{h,c}`, how F-SQL-3 stays fixed

Tile dimensions now come from the tile's **own** header, read before the decode:
JPEG SOF segment, PNG IHDR chunk. `a_img_hdr_ok()` refuses anything over the
256 px cell *before a decode buffer is allocated for it*.

This is stronger than the accessors it replaces, not merely equivalent: it
validates **before** the decode rather than after, needs nothing from the
target, is fully host-testable (106 checks), and refuses an unrecognised
container rather than decoding it blind. The `loadFromData` call also returns to
the proven call shape — the format string is passed explicitly, as the POC
passed `"JPEG"` — because the container is now known.

`bytesPerLine` is replaced by `width*4`, which is **exact** for Qt's 32-bit
formats (`QImageData::create` computes `((w*32+31)>>5)<<2 == w*4`) and
memory-safe regardless: reading `h` rows at `w*4` touches at most `h*w*4` bytes
of a buffer sized `bytes_per_line*h >= w*4*h`.

### Fixed — the same defect in the shim, before it reached the bench

`libascent_frame_overlay.so` **also** hard-required
`_ZNK6QImage13bytesPerLineEv` (added by Phase 1 for F-SHIM-2/3) and would have
failed identically at the next gate. Removed; the stride is computed. **That is
the only change to the shim.**

`QWidget::geometry()` — added by Phase 2 for the popup filter — is also
const-qualified and likely absent on this target, but it is resolved
*optionally* and cannot prevent startup. If it is missing the popup filter
disables itself and logs so; see `QT_SYMBOL_SURFACE.md` §4.

### Added — three layers of regression protection

1. `BUILD_ALL.sh` fails the build if **any** artifact references
   `_ZNK6QImage`, and pins the engine's `QImage` set to exactly the proven five.
   It inspects the linked ELF.
2. `tests/test_imghdr.c` (**106 checks**) asserts the forbidden names appear as
   string literals in no source file and, when `bin/` is built, that the ELF
   does not reference them while still referencing all five proven ones.
3. `QT_SYMBOL_SURFACE.md` as the standing record of which entries have hardware
   evidence.

Both guards were verified to actually fire by temporarily reintroducing the
symbol: the build failed and the test failed at both source and ELF level.

### Corrected — Ascent VRX Max serial baud is 420000, not 460800

Live stock evidence shows `ar_ldy_gnd` opening `/dev/ttyS2` at **420000** (the
standard ELRS/CRSF rate). Corrected in `PROVEN_STATE.md`, `IPC_CONTRACT.md`,
`REDTEAM_FINDINGS_RESOLUTION.md` and `src/ascent_ring.h`, with the ring-headroom
figures recomputed (256 KiB is ~6.2 s at 420000, not ~5.7 s).

**No code changed.** The mirror tap never sets a baud rate — it does not open
the UART — and the ring is sized in bytes. `docs/ASCENT_MAP_REDTEAM_2026-09-15.md`
still carries the old figure and was deliberately **not** edited: it is an
archived record of what was said.

### Phase 2 functionality preserved

Unchanged and still green at their exact counts: dynamic tile paging, multi-zoom
and zoom clamping, bounded LRU cache, staged zoom transitions, telemetry/render
position consistency (P2-A), negative cache (P2-C), missing and corrupt tile
handling, the no-direct-`/dev/fb0` architecture, shared-frame lifecycle, and the
GUI queue/lifetime/flicker mitigations. `src/ascent_frame.c`,
`src/ascent_uart_mirror_tap.c`, `src/ascent_tap_core.c` and the telemetry and
object modules were **not touched**; the UART tap still builds byte-identical to
Phase 1.

### Tests

| | Phase 2 | Phase 2a |
|---|---|---|
| Suites (`RUN_TESTS.sh`) | 15 | **16** |
| `test_imghdr` | — | **106 checks** (new) |
| Everything else | unchanged counts | unchanged counts |

---

## 2026-09-16 — Phase 2: flicker hardening and dynamic tile paging

Input: `ASCENT_MAP_CORRECTIVE_2026-09-15.zip`
(`sha256 d8de12cb79a7f125be562839d585b743d0b0625c28557fefc5d0a90db4f2a2e5`).
That archive is **not** modified and is **not** included here.

**Not flight-ready. Nothing in `bin/` has run on hardware.** See `PROVEN_STATE.md`.

The Phase 1 baseline was re-verified before any change: `sha256sum -c` clean at
114 files, `./RUN_TESTS.sh` PASS at 13 suites, and `./BUILD_ALL.sh` reproduced
all three shipped binaries **byte-identically**.

### Architecture — what was kept

Unchanged in shape, and reviewed specifically against the flicker question
before being kept:

* **The split engine.** Reviewed and retained. It is what makes bench step H
  possible (kill the producer, GlassesUI survives) and it keeps SQLite and
  image decode out of the pilot-facing process entirely.
* **The non-consuming UART mirror.** Untouched. `libascent_uart_mirror_tap.so`
  builds **byte-identical** to Phase 1.
* **The shared-frame transport.** `src/ascent_frame.c` was not modified.
* **`-nostdlib` with a hand-written `_start`.**

### Added — dynamic tile paging (closes P1-6 / F-MAP-1)

`src/ascent_tiles.{h,c}`, `TILE_PAGING_ARCHITECTURE.md`.

* The fixed 6x4 mosaic and its four hardcoded corner constants are **gone**.
  Tiles are paged on demand; the aircraft can range over the whole tileset.
* Zoom levels are **derived from the database**, never hardcoded: one bounded
  b-tree range probe per candidate level (46 page reads on a 12 800-tile
  fixture, not a table scan). `min_zoom`, `max_zoom`, `current_zoom` exposed.
* Requested zoom is clamped to what the tileset holds, snapping over gaps.
* Six discrete bands (REGION..DETAIL) mapped onto the levels that actually
  exist — three usable levels yield three distinct zooms, not six invented ones.
* Bounded LRU cache: 48 slots x 256 KiB = **12 MiB**, hard ceiling 64 MiB.
  Deterministic eviction, zoom in the key, allocated entirely at init so there
  is no allocation on the render path.
* Bounded negative cache for absent tiles: 30 repeat frames over a ragged area
  issue **zero** new page reads.
* Zoom transitions commit only when the new level is settled, so a half-loaded
  grid is never displayed; bounded so an unsatisfiable level still appears.
* One-tile prefetch border, bounded, lower priority, **no threads**.
* `NO MAP DATA HERE` preserved; `PARTIAL MAP COVERAGE` added as a distinct state.
* EPSG:4326 geodetic math preserved exactly and asserted against the
  hardware-proven z15 constants. Web Mercator math is implemented **separately**
  and is **not wired to anything**; nothing infers the scheme.

### Added — map scale display

Scale bar in metres/kilometres, latitude-corrected, with the zoom band and raw
level shown beside it as a debugging aid rather than as the only scale.

### Changed — flicker hardening

`src/ascent_overlay.{h,c}` (new, host-testable policy) and
`src/ascent_frame_overlay.c`. Full analysis in
`FLICKER_RENDER_PATH_ANALYSIS.md`.

* **Popup filter.** A `QMenu` can become the active window; Phase 1 rebuilt the
  overlay into it and rebuilt again on close, leaking two `QLabel`s per menu
  interaction. Popup-sized candidates are now rejected and the overlay kept.
  10 000 menu cycles create **zero** widgets.
* **Stability window.** A new window must persist before it is adopted, so a
  one-tick focus flicker costs nothing.
* **Transient NULL no longer rebuilds.** A short gap skips the tick; only a
  sustained NULL is treated as a real window loss.
* **Hard rebuild cap.** Past it the overlay fails **invisible** rather than
  leaking without limit.
* **Repaint only when pixels changed.** An idle overlay now costs **zero**
  repaints; Phase 1 repainted an identical banner at 10 Hz forever.
* **Bounded queued GUI work.** At most 2 outstanding posts, so a stalled GUI
  thread cannot accumulate a burst.
* **Configurable cadence, independent of telemetry**: 5/10/15/30 Hz, default
  10 Hz engine / 15 Hz shim. 10 000 inputs in 10 s produce at most the
  cadence's worth of repaints.
* **Z-order recovery**: `raise()` re-issued at 0.5 Hz.
* **Explicit overlay position**, making the invalidated rectangle deterministic.
* **`QImage` format `ARGB32` -> `RGB32`.** The frame is opaque by construction,
  so this replaces a per-pixel source-over blend with a straight copy. This is a
  **deliberate change from the hardware-proven configuration**; rollback is
  `ASCENT_OVERLAY_FMT=argb32`, and it is bench step A.
* **Counters** for every one of the above, emitted every 30 s.

### Changed — SQLite reader

`a_sql_range_any()` added: a bounded range-existence probe by pure b-tree
descent. No other part of the reader was modified.

### Fixed during Phase 2's own second review

Six defects found by attacking my own implementation, all fixed before
packaging, all but one regression-tested. Full write-ups in
`PHASE2_REVIEW_NOTES.md`.

| ID | What |
|---|---|
| P2-A | The pager warmed tiles at the raw telemetry position while the renderer drew at the eased position — missing terrain at the trailing edge whenever the aircraft moved. |
| P2-B | A corrupt tile evicted a good resident tile before the decode was known to work. |
| P2-C | The negative cache was thrown away on every zoom commit, causing a re-query storm. |
| P2-D | With no tileset, CoT contacts and mission waypoints vanished along with the terrain. |
| P2-E | A queued GUI task destroyed without being called leaked the post budget; after two, the overlay would have frozen permanently. Source-reviewed only — no host harness exists for that layer. |
| P2-F | The zoom-discovery probe used a 32-entry DFS stack; a real 20 000-tile database has 134 cells on its root page alone, so children were silently dropped and a populated zoom level could be reported absent. |

### Tests

| | Phase 1 | Phase 2 |
|---|---|---|
| Suites | 13 | **15** |
| `test_tiles` | — | **340 checks** (new) |
| `test_overlay` | — | **78 checks** (new) |
| Everything else | unchanged counts | unchanged counts |

New fixtures, all deterministic and generated by `tests/make_tile_corpus.py`
with the genuine ATAK/OSMdroid schema: multi-zoom, zoom-gaps, ragged (absent /
corrupt / oversize-claim / zero-length tiles), a 106 km corridor, southern and
western hemisphere, undersized 128 px tiles, a 12 800-tile multi-level b-tree,
and an empty tiles table.

### Not implemented in this phase, deliberately

KMZ import, KML parsing, active MAVLink mission synchronisation, RC-channel
control (design only — `RC_ZOOM_DESIGN.md`), direct framebuffer writes,
any replacement of stock `GlassesUI` or `ar_ldy_gnd`, any RF/baseband change.

---

## 2026-09-15 — corrective pass against the red-team review

Input: `ASCENT_MAP_CLAUDE_REDTEAM_2026-09-15.zip`
(`sha256 13ec0e3b30ff8ce3745cb6358139dfaf05d7983636e2e6bedff16b81e85f7101`).
That archive is **not** modified and is **not** included here.

**Not flight-ready. Nothing in `bin/` has run on hardware.** See `PROVEN_STATE.md`.

---

### Architecture — what was kept

Both proven architectural decisions are retained deliberately and unchanged in
shape:

* **The split engine.** A separate process still does the database, decode,
  geospatial and parsing work; a thin shim still only blits. The review found
  the *coupling* broken, not the split.
* **The non-consuming UART mirror.** The tap still never opens, reads, writes or
  configures `/dev/ttyS2`. It still mirrors only bytes the stock process already
  transferred successfully.
* **`-nostdlib` with a hand-written `_start`**, and the engine linking
  `libc.so.6` dynamically with the standard interpreter — byte-for-byte the same
  linkage shape as the hardware-proven `aca01d4b…` build.

### Changed — shared frame transport (P0-1)

* Publication is now by `rename()` of a fully-sized private temp file. **The
  published path is never opened with `O_TRUNC` and never `ftruncate`d.**
* Added a per-start `instance_id`; the consumer follows producer replacement by
  re-reading the header from the path.
* Size is verified with `lseek(SEEK_END)` before `mmap`.
* Buffer count 2 → **3**, with a documented n-buffer seqlock and a post-copy
  validity check. The consumer retries and can report `TORN`; it never returns a
  mixed frame.
* Added `publish_ms` from `CLOCK_MONOTONIC` so the **consumer** can measure
  staleness. Frame magic and version bumped to `AMA2` / 2 — an old shim will
  refuse a new frame file rather than misread it.
* Header 32 → 120 bytes; file 1 632 032 → 2 448 120 bytes.

### Changed — GlassesUI shim (P0-2)

* `QApplication::activeWindow()` is re-resolved **every tick** and the overlay is
  rebuilt when it changes. No raw `QLabel*` is carried across a parent change.
* Added a SIGBUS guard around the blit that drops the mapping and re-attaches
  instead of dying, chaining to any previously installed handler.
* The attach loop is now **permanent**, not a one-shot 10 s startup loop.
* The shim draws its own `MAP STALE` and `MAP ENGINE NOT RUNNING` banners. An
  indicator inside the frame cannot report that frames stopped arriving.
* The blit is row-wise and honours the QImage's real `bytesPerLine`.

### Changed — MAVLink (P0-3, P1-5, F-MAV-3)

* Added full **CRC-16/MCRF4XX with CRC_EXTRA**. Failures are rejected, counted
  per message id, and drop synchronisation rather than trusting the length.
* Added **v2 trailing-zero (TRIM_PAYLOAD) handling**: payloads are zero-extended
  to 255 bytes before any field is read. `MAV_FRAME_GLOBAL` items and
  heading-0 `GLOBAL_POSITION_INT` are now receivable at all.
* Added `command` filtering (`MAV_CMD_NAV_*` only) and `mission_type` filtering,
  so `DO_`/`CONDITION_` items and geofence/rally points are no longer plotted as
  navigation waypoints.
* Added passive observation of `MISSION_COUNT` and `MISSION_CLEAR_ALL`. **This
  build still never transmits.**

### Changed — CRSF (F-CRSF-1)

* Added an address-byte filter, default STRICT, with `ASCENT_CRSF_ADDR_ANY=1` as
  a documented rollback and the rejected address recorded for the bench.
* Rewrote the frame scanner: an incomplete candidate no longer blocks real
  frames queued behind it. This was found by a test, not by inspection.
* Split `frames_crc_fail` (aligned, i.e. line errors) from `probe_mismatch`
  (exploratory, i.e. normal while hunting in junk).
* Now decodes groundspeed, altitude and satellites, which were ignored.

### Changed — CoT (F-COT-1/2/4/5, F-LBL-3, P1-2)

* Replaced the substring `xml_attr` scan with a **real element scanner**.
  Attribute values are opaque quoted spans and can never be re-read as markup.
* Every `<event>` in a datagram is emitted; the limit is a documented 64 KiB.
* Strict, locale-independent numeric parsing that must consume the whole value.
* `stale` is parsed; the TTL is **relative** (`stale − time`) so it does not
  depend on the device wall clock.
* Added the `t-x-d-d` delete convention, targeting the `<link uid>`.
* Added entity decoding with bounded lookahead, no expansion, no DTD, no
  external entities.

### Changed — object store (P1-2, P1-3, F-COT-2)

* Replaced the single 10-slot array with **two 64-slot partitions** that cannot
  address each other.
* Identity is the FNV-1a of the **full** UID plus the stored 63-char prefix, so
  two long UIDs sharing a prefix stay two objects.
* Explicit deterministic capacity policy: mission rejects, external reclaims
  expired then evicts LRU. Both counted.
* Added expiry, and mission generations with atomic swap and a partial-download
  timeout.

### Changed — symbology (P1-4)

* Only `a-` types carry an affiliation; everything else is GENERIC and draws a
  deliberately **non-military** marker.
* One function now produces shape, colour and dash, so they cannot diverge. The
  fall-through is UNKNOWN, never FRIENDLY.
* Joker and Faker use the hostile frame. Suspect is distinct from Hostile.
  Assumed Friend and Pending are dashed.
* A dimension cue is drawn only when the type declared one.
* **No MIL-STD-2525 compliance is claimed.** See `docs/SYMBOLOGY.md`.

### Changed — UART mirror (P1-1, P1-7, F-TAP-4/5/6)

* Live telemetry moved from a 4 MiB-capped growing file to a **fixed 256 KiB
  shared-memory ring, one per direction**. TX and RX are never interleaved.
* Interposed `close`, `open`, `openat`, `dup`, `dup2`, `dup3` in addition to
  `read`/`write`; descriptor classification now tracks the full lifecycle.
* One probe per descriptor lifetime instead of a `readlink` on every call.
* Disk capture is diagnostic only, off unless `ASCENT_TAP_CAPTURE=1`,
  `O_APPEND`, pid-suffixed, separately bounded.
* The interposers never return −1 of their own accord; there is a raw-syscall
  fall-through and `errno` is saved and restored.
* Hidden visibility: only the eight interposers are exported.

### Changed — engine

* Bounded receive drains (64 datagrams per socket per tick, 32 KiB from the ring).
* Added `NO MAP DATA HERE` and `NO FIX` legends (partial P1-6).
* The heading arrow is built in **map-pixel space** (F-PROJ-1): at 38 N a 45°
  track now draws at 51.8°, matching the plate-carrée terrain under it.
* The SQLite reader validates every cell offset and payload span, and the tile
  copy uses the decoded image's real dimensions and stride.
* Added a 30-second statistics line covering every rejection counter.
* `ASCENT_CRSF_RING` selects TX, RX or an explicit path.

### Added

* `tests/` — 14 suites, 560+ assertions, all linking the production modules,
  all under ASan and UBSan.
* `tests/test_sqlite.c` — the tile reader against real SQLite fixtures,
  including 1171 single-byte corruptions.
* `tests/tsan_ring.c` — ThreadSanitizer exercise of the telemetry ring.
* `tests/stress_frame.c` — 2000-cycle frame lifecycle stress.
* `tests/fuzz_parsers.c` — deterministic seeded fuzzing of all four parsers plus
  the object store and renderer.
* `tests/soak.c` — accelerated long-run resource measurement.
* `test_corpus/` — 35 replayable inputs, each labelled REAL or SYNTHETIC.
* `BUILD_ALL.sh` with a **capability check that fails the build** on a forbidden
  import.
* `RUN_TESTS.sh`, one command, clear PASS/FAIL.
* `PROVENANCE.md`, `IPC_CONTRACT.md`, `RESOURCE_LIMITS.md`, `PROVEN_STATE.md`,
  `BENCH_TEST_PLAN.md`, `SECOND_PASS_REVIEW.md`, `docs/SYMBOLOGY.md`, and
  specifications for the two deferred features.

### Removed

* `ascent_map_engine_crsf_waypoints.c`, `…_pre_symbols.c`,
  `ascent_frame_overlay_split.c` and both old engine binaries. Every shipped
  binary now has exactly one entry-point source named after it.

### Known and deliberate

* **P1-6 tile paging is not implemented.** The map still covers a fixed
  ~2.9 × 2.4 km window. Flight blocker.
* One `QLabel` leaks per active-window change — the safe side of the
  use-after-free trade. See `REDTEAM_FINDINGS_RESOLUTION.md` P0-2.
* Log files are not rotated.
* MAVLink `CRC_EXTRA` values are unverified against the airframe's dialect; they
  fail closed and are counted per message.
* The CRSF address filter is unverified against a real capture; there is a
  one-variable rollback.
