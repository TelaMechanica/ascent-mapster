# Proven state

Three categories, kept strictly apart. **A host test never promotes anything to
hardware-proven.** Where this package claims something, it says which category
the claim sits in.

> **2026-10-04 — HARDWARE-PROVEN: live CRSF aircraft position on the map.**
> The map engine draws the aircraft from structured CRSF taken off
> `/dev/ttyS2`, with an aircraft connected and live video. Engine reports
> `valid=true lat=35.1442424 lon=-78.896211 sats=23 source=CRSF fresh=true`,
> `crsf_gps=1153`, `crsf_crcerr=0`, `ring_laps=0`. **Operator-confirmed by
> eye:** the arrow sits in the correct place on the map and rotates as the
> aircraft is physically rotated. The OSD-text fallback is no longer the
> source.
>
> The feed is `libascent_uart_mirror_tap.so`, preloaded into `ar_ldy_gnd` by
> `INSTALL_TO_VRX.sh`. Proven across a reboot: tap mapped, both rings present,
> 745 CRC-valid CRSF frames per 8 KiB, every frame addressed `0xC8`, 9 resync
> bytes. Control, handset telemetry and the map all run together, which had
> not happened before this date.
>
> **Visibility accounting replaced, and the old approach is DISPROVEN.**
> Counting show/hide calls cannot work on this firmware: Qt calls `hide()` on
> no child of a widget being hidden, so one hide arrived for 85 widgets and
> the count never fell back. Inferring the subtree from arrival order failed
> the opposite way and stopped the map hiding at all. The shim now asks Qt
> directly — `QWidget::isVisibleTo(nullptr)`, which Qt implements as
> `isVisible()` — sweeping on the GUI thread every 200 ms, with `operator
> delete` and the three `QWidget` destructors interposed so a freed widget can
> never remain in the table. Detection is now EDGE-based: the resting count
> drifts upward about seven widgets per menu cycle, which no level threshold
> can survive.
>
> **NOT proven for this build:** menu and settings hide/show were measured and
> fixed by counters, but the operator has not re-confirmed repeated
> open/close cycles by eye since the edge-detection shim was deployed. Treat
> menu behaviour as instrumented-good and visually unverified. Long-run
> stability of the sweep is also unproven.

> **Phase2C-rev, 2026-10-03 — HARDWARE-PROVEN: menu-aware hide/show works.**
> Opening the stock menu hides the map overlay; closing it restores the map.
> At rest nothing spurious fires. Shim
> `0ae982b959baa662f049cb4bb3d62a1f4acf2595939e6ad7bfd9a34a423d4840`; engine
> `78cc0b32…` byte-identical and not rebuilt. Counters at the moment of proof:
> `map_hides=1 map_shows=1 vis_foreign_peak=86 vis_overflow=0
> popup_detects=0 modal_detects=0 menu_false_positives=0`.
> Verified both by counters and by direct screenshot of the unit's framebuffer
> via its RTSP feed, which composites the Qt GUI.
> Full account, including the three defects found on hardware:
> `GATE3_RESULT_2026-10-03.md`.
>
> **Still NOT proven:** behaviour with an aircraft connected and live video,
> repeated open/close cycles beyond the one proven cycle, menus deeper than the
> top-level screen, and long-run stability.
>
> **DISPROVEN on this firmware, do not retry:** `QApplication::activeWindow()`
> (Phase2B), `activePopupWidget()` and `activeModalWidget()` (Phase2C). All
> three returned null through a demonstrably open menu. GlassesUI shows its
> menu as a plain `QWidget`; it links no `QStackedWidget`.

> **Phase 2a, 2026-09-17 — the first real hardware result for this line.**
> The Phase 2 engine was run on the VRX. It logged `ENGINE FAIL Qt symbols` and
> exited. That is a genuine hardware observation, and it establishes that **at
> least one of the eight symbols the gate named was NULL** — the message did not
> say which. The three const-qualified accessors Phase 1 added are the prime
> suspects, because the prior engine `aca01d4b` resolved the other six on this
> same device through the identical dlopen/dlsym path. They are removed and the
> engine is now a strict subset of that proven set.
>
> **Not established:** that those three are genuinely absent from the device's
> `libQt5Gui.so.5`. That rested on on-target `nm`/`readelf`/`objdump`, which an
> independent review found returning nothing for *any* QImage symbol — including
> ones known to resolve. See `QT_SYMBOL_SURFACE.md` §2. Phase 2A's per-symbol
> failure messages will name the culprit on the next run if this is wrong.
>
> Nothing else was promoted. The engine still has not rendered on hardware; it
> did not get far enough to try. Everything in NOT YET PROVEN stands.
>
> **Also corrected 2026-09-17:** the Ascent VRX Max serial baud below was recorded as
> 460800 and is actually **420000**.

> **Phase 2, 2026-09-16.** Nothing in this document was promoted by Phase 2.
> The HARDWARE PROVEN section below is inherited from the Phase 1 package and
> is **unchanged** — Phase 2 ran on no hardware at all. What Phase 2 changed is
> the HOST section (two new suites) and the NOT YET PROVEN section (new items,
> and P1-6 moved out of "deliberately not implemented" into "implemented,
> unverified"). Phase 2 also **re-verified** the Phase 1 baseline before
> touching it: manifest clean at 114 files, 13 suites PASS, and all three
> shipped binaries rebuilt **byte-identically**.

---

## Phase2C (2026-09-30) — menu detection

### HOST / EVIDENCE PROVEN
* The device's `libQt5Widgets.so.5.15.10` exports `move(const QPoint&)`,
  `resize(const QSize&)`, `setGeometry(const QRect&)`, `frameGeometry()`,
  `activePopupWidget()` and `activeModalWidget()`. Read directly from the RK3568
  rootfs unpacked from `Ascent_vrx_max_v19_2_14_UpgradeFiles.zip`.
* The `(int,int)` overloads are **absent because Qt declares them inline** — not
  because of const-qualification. `setFixedSize(int,int)` resolved because it is
  out-of-line.
* `GlassesUI` (19.2.14, `338a3471…`) already imports `setGeometry(QRect)`,
  `move(QPoint)`, `resize(QSize)` and `installEventFilter`.
* GlassesUI builds menus as `QMenu` subclasses and dialogs as modal `QDialog`.
* Regression suite: **17 suites, 0 failures**, ASan + UBSan.
* Engine and tap rebuild **byte-identical** to the hardware-tested binaries.

### NOT YET PROVEN
* **Menu hide/show on hardware.** This is Gate 3 and it has not been run.
* That the *bench* unit's GlassesUI matches 19.2.14's widget structure. The
  binary examined is `338a3471…`; the recorded bench binary is `631bb9d9…`.
  The `menu_detection_mechanism=` and `popup_detects`/`modal_detects` counters
  settle this on the first run.
* **Live X/Y** — Phase2D. Symbols are resolved and reported; nothing calls them.
* **Live resize** — Phase2E. `A_FRAME_W/H` are compile-time constants shared
  with the engine, so resize is a frame-contract change, not a shim change.


## Correction carried forward

The red-team review that prompted this work stated that *"neither shipped engine
binary has ever been run on hardware."* **That was wrong** and is corrected here:

> `ascent_map_engine_crsf_waypoints` (`sha256 aca01d4b…6d3a98b`) **did run on the
> physical VRX.** It attached to the `/dev/ttyS2` mirror, its network object
> ingestion was exercised on the device, and updating the same object identity
> visibly moved the rendered marker north and west.

Only the later tactical-symbol binary (`ascent_map_engine_cot_symbols`,
`00ca4f64…`) had not been hardware-tested. Everything below is written on that
corrected basis.

---

## HARDWARE PROVEN

Observed on the physical rooted Caddx Ascent VRX Max (RK3568 / AArch64). These
facts are inherited, not re-demonstrated by this package, and this package is
built to preserve them.

* `GlassesUI` is the stock pilot-facing Qt application and the final renderer
  for MSP DisplayPort OSD forwarded by `ar_ldy_gnd`.
* Qt 5.15.10, `QT_QPA_PLATFORM=linuxfb`, `/dev/fb0`, `rockchipdrmfb`, 1920×1080.
* `LD_PRELOAD` injection into `GlassesUI` works; `QApplication` can be found; a
  queued callback reaches the real GUI thread; a child `QLabel` renders visibly.
* Arbitrary raster via `QImage` → `QPixmap` → `QLabel::setPixmap`.
* Direct read of the supplied ATAK/OSMdroid SQLite tile store on the VRX, with
  JPEG tile BLOBs decoded by the VRX's own Qt.
* A 600×340 moving map renders at 10 Hz with the aircraft centred, terrain
  moving underneath, world-fixed markers, and a rotating course arrow, **while
  stock video and stock MSP OSD keep working**.
* The split-engine layout runs: a separate engine process publishing frames,
  a thin shim blitting them. Killing the engine with SIGKILL left GlassesUI
  alive and froze the map.
* **The real Ascent VRX Max serial telemetry path:** `ar_ldy_gnd`, `/dev/ttyS2`,
  BYPASS / ELRS-TT, **420000** 8N1, no RTS/CTS, with substantial RX and TX activity.
  (Corrected 2026-09-17: earlier documents said 460800. Live stock evidence shows
  `ar_ldy_gnd` opening `/dev/ttyS2` at **420000**, which is the standard ELRS/CRSF
  rate. No code changes: the mirror tap never sets a baud rate, and the ring is
  sized in bytes, not in baud.)
* **Raw CRSF was captured on that path, and GPS frame type `0x02` was observed
  in the live stream.**
* The preload mirror tap mirrors successful stock `/dev/ttyS2` transfers without
  opening the UART itself.
* CoT UDP input on port 4242 was bench-tested successfully; updating the same
  CoT uid moved the same world-fixed object correctly north and west.
* The current GPS-less bench airframe legitimately reports 0/0 with zero
  satellites.
* `ascent_map_engine_crsf_waypoints` (`aca01d4b…`) ran on the VRX and attached
  to the ttyS2 mirror (see the correction above).

---

## HOST / HARNESS PROVEN

Demonstrated by `./RUN_TESTS.sh` on this build, on an x86-64 host, under
AddressSanitizer and UndefinedBehaviorSanitizer. Every suite links the **same**
`src/*.c` translation units that `BUILD_ALL.sh` compiles into `bin/`, so these
results are about production code — but they are **not** hardware results.

| Suite | Checks | What it establishes |
|---|---|---|
| `test_crsf` | 45 | Frame layout, CRC8 0xD5, big-endian signed 1e-7 lat/lon, heading in centidegrees, groundspeed, altitude offset, satellites; 0/0 rejection; reassembly across **every** split point; multiple frames per read; junk-then-valid; bad CRC; illegal address; invalid length; truncation; stream restart; 20 000 frames over a fragmented stream; 70 KB junk feed |
| `test_mavlink` | 64 | v1 and v2 framing; signature skipping; **CRC-16/MCRF4XX with CRC_EXTRA**; **v2 trailing-zero trimming** at all 38 lengths; MISSION_ITEM and MISSION_ITEM_INT field offsets; frame/command/mission_type filtering; 64 KB of 0xFD/0xFE-rich garbage producing nothing; reassembly across every split point; byte-at-a-time delivery; a synthetic GCS mission download |
| `test_cot` | 65 | Element-aware scanning; the **attribute-hijack** case; CDATA and comments inert; strict numeric validation; multiple events per datagram; delete semantics via `<link uid>`; entity decoding; billion-laughs inertness; malformed and truncated input failing closed; 4095-byte and oversize documents; ISO-8601 including offsets |
| `test_objects` | 68 | Identity by full-UID hash; **two 63-char-prefix-sharing UIDs stay two objects with their affiliations intact**; mission/external partitioning; a CoT object surviving 11 mission items; no mission item lost; deterministic capacity (reject for mission, reclaim-then-LRU for external); determinism across identical input; TTL expiry and clamping; mission generations with atomic swap and partial-download timeout; long and malformed labels |
| `test_symbols` | 39 | All 22 realistic CoT type strings classified; **no type renders as a friendly frame unless it is friendly**; shape and colour cannot diverge; suspect distinct from hostile; generic fallback is non-military; dimension extraction |
| `test_render` | 35 | Every primitive clipped, verified with guard bands **and** ASan; 8 KB labels at scale 8 off-canvas; all 256 byte values; 12 affiliations × 64 extreme positions; **the projection fix numerically** (45° displays at 51.8° at 38 N, 63.4° at 60 N, length preserved at all courses) |
| `test_tap` | 63 | Descriptor lifecycle including close/reuse, reopen, dup/dup2/dup3; one probe per lifetime; ring basics; **the ring file not growing under 12.8 MB of traffic**; lap detection and recovery; writer restart via epoch; every failure mode non-fatal; oversized writes trimmed; **contention drops rather than blocks** |
| `test_frame` | 49 | Producer-first and consumer-first; **both P0-1 scenarios**; hostile truncation survived; short / bad-magic / wrong-dimension / wrong-version / zero-length files refused; producer SIGKILL and clean exit; 60 rapid restarts; 64-bit sequence wrap; torn-read rejection; 200 consumer create/destroy cycles; undersized destination refused |
| `test_sqlite` | 28 | The tile reader against **real** SQLite files built with the genuine ATAK schema, including a 200 KB blob spanning overflow pages: good-path content verified byte-exact; five malformed databases refused at open; three that legally open and then fail closed; 4008 lookups against scrambled b-tree pages; **1171 single-byte corruptions** with ASan as the judge |
| `test_integration` | 32 | The whole chain wired together: mirror bursts → CRSF → state; tap restart without splicing; a trimmed GCS mission download → atomic commit; CoT alongside the mission; the same identity moving; expiry; 200 render/publish/consume round trips; **hostile traffic cannot corrupt the picture** |
| `test_corpus_replay` | 51 | Every file in `test_corpus/` replayed through the production parsers with its documented outcome asserted |
| `stress_frame` | 7 | **2000** mixed kill/restart/replace/teardown cycles: no SIGBUS, no torn frame accepted, no fd leak, no memory growth |
| `fuzz_parsers` | 10 | **240 000 iterations across 6 seeds** over CRSF, MAVLink, CoT, the object store, the frame header and the renderer. No crash, no hang, no unbounded allocation, no out-of-bounds access. `test_corpus/crashes/` is empty. |
| `tsan_ring` | 12 ×2 | **ThreadSanitizer**, two concurrent writers plus a reader: 5.6 M write calls, every one either accepted or dropped with none lost or double-counted, `wpos` exactly equal to the accepted byte count (no interleaving), the try-lock released. **Zero TSan warnings** in both a keeping-up run (3 laps) and a deliberately-lagging run (19 laps). |
| `test_tiles` | **340** | **NEW in Phase 2.** Dynamic tile paging against real SQLite fixtures built with the genuine ATAK/OSMdroid schema: the EPSG:4326 geodetic layout asserted against the hardware-proven z15 constants to 1e-12; geodetic and Mercator proven distinct and never inferred from each other; per-zoom key ranges proven non-overlapping for all 23 levels; zoom discovery on a **12 800-tile multi-level b-tree** in 46 page reads; clamping including gapped tilesets; six bands mapped onto three real levels; sampled viewport pixels traced back to the exact tile texel they must come from; undersized 128 px tiles placed correctly; 300 steps across 80+ tile boundaries with no blanking; the edge of the database; return to a cached area; ragged coverage with absent / corrupt / oversize-claim / zero-length tiles; 30 repeat frames issuing **zero** page reads; cache hard bound across 30 zoom changes; deterministic eviction proven by replaying an identical sequence into a second pager; zoom in the cache key; zoom transitions never showing a half-loaded grid; latitude-corrected scale bars whose labels match their real ground length within 10 % at nine levels; 4 000 frames of realistic movement at a **98.2 %** hit rate; 20 000 interleaved random zoom-and-move frames; the antimeridian; southern and western hemisphere; and the six Phase 2 self-review regressions |
| `test_overlay` | **78** | **NEW in Phase 2.** The shim's decision logic under abuse, with no Qt: 200 ticks on one window build **one** widget; **10 000 menu open/close cycles build zero**; 5 000 transient NULL gaps build zero; 3 000 single-tick focus flickers build zero; 40 genuine page changes build exactly 40; **200 000 ticks of hostile window churn stay capped at 64**; 500 000 randomised ticks with half the builds failing stay under the cap and leave the policy usable; a failed build does not consume the rebuild budget; 10 000 idle ticks produce **one** paint and 5 000 stale ticks produce **zero**; a producer restart is detected as a sequence regression and still paints; and **10 000 telemetry inputs inside 10 simulated seconds produce at most the cadence's worth of repaints at each of 5/10/15/30 Hz**, with a 5 s stall producing one tick rather than a 50-tick burst |
| `soak` | 14 | 200 000 engine ticks ≈ **2.8 simulated hours**: RSS flat between midpoint and end, no descriptor growth, ring and frame files never grew, 14 387 contacts expired, 4967 LRU evictions, 64-bit sequence wrapped and kept working, zero CRC failures |

**Also host-proven:** the build is byte-reproducible on the same toolchain, and
`BUILD_ALL.sh`'s capability check passes — no artifact imports `sendto`,
`connect`, `send`, `sendmsg`, `ioctl` or any `tc*`/`cfset*` function.

---

## NOT YET PROVEN

Everything below needs the physical VRX. Nothing here should be described as
working until `BENCH_TEST_PLAN.md` says it is.

### Nothing in `bin/` has run on hardware
All three artifacts are **new builds from a new source tree**. They are
compile-verified, capability-checked and exercised through their host-portable
logic, and they have never executed on a VRX. No AArch64 emulator was available
in the build environment, so **not one instruction of `bin/` has been executed
anywhere.**

### Specific items

| # | Not proven | Why it needs hardware | Bench step |
|---|---|---|---|
| 1 | The engine starts at all on the VRX | `_start` without `__libc_start_main`, `dlopen` of the device's Qt, the device's glibc | B1 |
| 2 | Qt symbol resolution | **PARTLY SETTLED 2026-09-17.** The gate refused on hardware; it named eight symbols and did not say which. The three Phase 1 accessors are removed, leaving a strict subset of the six that `aca01d4b` resolved on this device. Whether those three are truly absent is **not** established — the symbol-dump evidence is unreliable. `QT_SYMBOL_SURFACE.md` §2 | `VRX_RETEST.md` |
| 3 | Tile decode against the real `map.sqlite` | The bounds check is now a pre-decode header parse rather than a post-decode Qt query. `tile_hdr_unknown` and `tile_hdr_reject` report a disagreement with the real store directly | `VRX_RETEST.md` step 6 |
| 4 | **Which CRSF address byte the live ttyS2 stream uses** | The supplied package contained no real capture. The filter defaults to STRICT and could reject everything. `ASCENT_CRSF_ADDR_ANY=1` is the documented rollback. | **B2** |
| 5 | **Which direction (TX or RX) carries the CRSF telemetry** | Assumed TX from the prior bench note. `ASCENT_CRSF_RING=rx` selects the other. | **B2** |
| 6 | Whether `ar_ldy_gnd` uses `readv`/`writev`/`pread`/`pwrite` for the UART | If so the mirror sees nothing; those are not interposed | B2 |
| 7 | **The MAVLink `CRC_EXTRA` table against the airframe's dialect** | Values are from the common dialect. A wrong entry fails closed and shows as `crc_fail_by_msg` climbing. | **B4** |
| 8 | **P0-2: that re-resolving `activeWindow()` prevents the use-after-free** | Needs a live Qt application and a window-destroying event | **B7** |
| 9 | That the shim's SIGBUS handler does not conflict with one GlassesUI installs | Cannot be observed without the real process | B7 |
| 10 | The bounded QLabel leak on window change is acceptable in practice | Needs long-run observation with menu interaction | B7 |
| 11 | CPU cost of the engine at 20 Hz on RK3568 | Host timings do not transfer | B6 |
| 12 | tmpfs headroom for ~3.0 MB of ring + frame files | Depends on the device's `/tmp` sizing | B1 |
| 13 | That the new symbology is legible at 600×340 on the real display | Subjective and display-dependent | B5 |
| 14 | That the projection-corrected heading arrow looks right over real terrain | It is mathematically correct; whether it reads correctly to a pilot is a bench judgement | B5 |
| 15 | Real ATAK/WinTAK CoT from an actual TAK client | Only synthetic CoT has been replayed | B3 |
| 16 | Real GCS mission traffic from Mission Planner or QGroundControl | Only synthetic frames have been replayed | B4 |
| 17 | End-to-end latency from UART byte to pixel | Needs the real pipeline | B6 |

### Phase 2 additions to this list

Everything Phase 2 built is in this category. It is host-proven and
**hardware-unverified**, without exception.

| # | Not proven | Why it needs hardware | Bench step |
|---|---|---|---|
| 18 | **That tile paging works against the real `map.sqlite`** | The host fixtures use the genuine schema but synthetic payloads. Real JPEG blobs, real b-tree shapes and real coverage gaps are only on the device. | **K**, J |
| 19 | **Real JPEG decode time on RK3568** | The host decoder is synthetic. This is the number that decides whether 10 Hz holds; `us_prepare_max` reports it. | **K** |
| 20 | **That `QWidget::geometry()` resolves on this Qt build** | Without it the popup filter is disabled and the shim falls back to the stability window alone. The shim logs which. | **A** |
| 21 | **That a `QMenu` really does become the active window here** | It is the premise of the whole popup filter. If it does not, the filter is harmless but unnecessary. | **F** |
| 22 | **That linuxfb honours partial invalidation** | The shim can prove it *requests* only its own 600x340 rect. Whether the platform flushes only that is a device question. | **A** |
| 23 | **Whether tearing occurs, and at what rate** | linuxfb has no page flip and no vblank sync. Mitigated (fewer, smaller flushes) but **not solved**. | **B–E** |
| 24 | **That `RGB32` is correct on the device** | A deliberate change from the hardware-proven `ARGB32`. Rollback: `ASCENT_OVERLAY_FMT=argb32`. | **A** |
| 25 | **P2-E: that a destroyed-but-uncalled queued task releases the post budget** | In the Qt-calling half of the shim, which has no host harness. Found by reading. If `ticks` stops advancing while the process lives, this is the first suspect. | **G** |
| 26 | **That the rebuild cap is never reached in normal use** | Depends on how many real window changes a session produces. `ovl_capped` reports it. | **G** |
| 27 | **Z-order recovery at 0.5 Hz** | Whether the overlay ever loses z-order at all, and whether 2 s is fast enough to be acceptable or slow enough to be seen as a flash. | **F**, **G** |
| 28 | **tmpfs headroom** | Unchanged frame file (2 448 120 B) but the tile cache is now 12 MiB of RSS. | **K** |

### Deliberately not implemented
* ~~Tile paging~~ — **implemented in Phase 2** (see above). It is no longer a
  gap in the design; it is an unverified implementation.
* RC-channel zoom control — **design only**, `RC_ZOOM_DESIGN.md`. The generic
  adapter boundary exists and is used; no RC code was written.
* Active MAVLink mission synchronisation — specification only, `MAVLINK_MISSION_SYNC_DESIGN.md`.
* KMZ overlay import — specification only, `KMZ_OVERLAY_DESIGN.md`.
* Web Mercator / generic MBTiles — math implemented and tested, **not wired**.
* Log rotation.
* Label collision avoidance.

---

## What this package does NOT claim

* **It is not flight-ready, and nothing here should be read as saying so.**
* **Flicker is not "fixed".** Specific, identified flicker *mechanisms* have
  been removed and are host-tested. Tearing under linuxfb is mitigated, not
  eliminated, and no flicker claim of any kind has been observed on a device.
* It is not hardware-validated. See the category above.
* The MAVLink CRC_EXTRA values are not independently verified.
* The CRSF address filter is not verified against a real capture.
* Host tests prove logic, not device behaviour, timing, or thermal envelope.
* A passing fuzz run is evidence of absence of *found* defects over the space it
  explored, not a proof of correctness.
