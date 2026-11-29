# Ascent moving-map — Phase 2b, 2026-09-18

> ## Corrective build: frozen display + menu z-order
>
> Gate 1 passed on hardware: the engine runs, zoom commits, and the published
> pixels differ per zoom level. Two **shim** defects remained, both introduced
> by Phase 2:
>
> * the display froze on the first frame — the shim cached `QImage::bits()`
>   once, which only ever worked because the proven build's `ARGB32` format
>   forced a deep copy per frame; Phase 2's `RGB32` turned that into a shallow
>   share;
> * the stock menu appeared behind the map — Phase 2's 0.5 Hz `raise()`.
>
> **`bin/ascent_map_engine` is byte-identical to Phase 2a.** Read
> `SHIM_DISPLAY_FIX.md`, then `VRX_RETEST.md` gate 2.

# Phase 2a, 2026-09-17

> ## Corrective build: `ENGINE FAIL Qt symbols`
>
> The Phase 2 engine did not start on the VRX. It required three
> const-qualified `QImage` accessors that do not exist in the target's
> `libQt5Gui.so.5.15.10`. Those came from **Phase 1**, not Phase 2 — `qt_init()`
> was byte-identical between them — and Phase 1's own `PROVEN_STATE.md` had
> already flagged them as unproven.
>
> They are removed. The engine now uses exactly the five non-const `QImage`
> symbols the hardware-proven POC used, and gets tile dimensions from the tile's
> own JPEG/PNG header instead.
>
> **Read `VRX_RETEST.md` first — the next hardware step is one gate, engine
> only.** Per-symbol accounting is in `QT_SYMBOL_SURFACE.md`.

# Phase 2, 2026-09-16

**Flicker hardening + dynamic tile paging / zoom.**

Built on `ASCENT_MAP_CORRECTIVE_2026-09-15.zip`
(`sha256 d8de12cb79a7f125be562839d585b743d0b0625c28557fefc5d0a90db4f2a2e5`),
which is unmodified and not included here. That package in turn answered the
red-team review of `ASCENT_MAP_CLAUDE_REDTEAM_2026-09-15.zip`
(`sha256 13ec0e3b30ff8ce3745cb6358139dfaf05d7983636e2e6bedff16b81e85f7101`).

The Phase 1 baseline was re-verified before any change was made: manifest clean
at 114 files, 13 suites PASS, and all three binaries rebuilt **byte-identically**
from its own source.

## What Phase 2 does

1. **Flicker hardening.** The overlay is persistent, popup-filtered and
   rebuild-capped; repaints happen only when pixels change; queued GUI work is
   bounded; the update rate is configurable and independent of telemetry.
   Nothing writes `/dev/fb0` — proven from source *and* binary strings.
2. **Dynamic tile paging.** The fixed ~2.9 x 2.4 km window is gone. Tiles page
   on demand from the SQLite store with a hard-bounded LRU cache, zoom levels
   derived from the database, discrete zoom bands, aircraft-centred zoom, and a
   latitude-corrected scale bar.

> ## This is not flight-ready, and it has never run on hardware.
> No AArch64 emulator was available, so **not one instruction of `bin/` has been
> executed anywhere.** Everything claimed is either host-proven against the same
> source, or explicitly listed as unproven. See `PROVEN_STATE.md`.

## Start here

```sh
./BUILD_ALL.sh      # build bin/ for AArch64 + capability check   (~15 s)
./RUN_TESTS.sh      # host regression suite, ASan + UBSan         (~6 min)
./RUN_TESTS.sh full # adds soak, 6-seed fuzz and ThreadSanitizer  (~20 min)
```

Both scripts are self-contained: no hardware, no network, no root.

## What to read, in order

### Phase 2b documents (read these first)

| Document | Answers |
|---|---|
| **`SHIM_DISPLAY_FIX.md`** | Why the display froze while every counter climbed, why the menu was behind the map, and what changed |
| **`VRX_RETEST.md`** | Gate 2: shim only. Gate 1 is retained for reference |

### Phase 2a documents

| Document | Answers |
|---|---|
| **`VRX_RETEST.md`** | The **only** hardware procedure to run next: transfer, verify, launch the engine alone, read the log. Nothing else until it passes |
| **`QT_SYMBOL_SURFACE.md`** | Every Qt symbol the engine and shim use, which were hardware-proven and which were introduced, and how F-SQL-3 stays fixed without the removed ones |

### Phase 2 documents

| Document | Answers |
|---|---|
| **`PHASE2_REVIEW_NOTES.md`** | The six defects Phase 2's own second review found in Phase 2's work, and the gaps that remain |
| **`FLICKER_RENDER_PATH_ANALYSIS.md`** | The render path end to end, with every claim filed as proven-from-source / host-tested / needs-the-VRX |
| **`TILE_PAGING_ARCHITECTURE.md`** | Tile scheme, zoom derivation, cache sizing, transitions, scale maths, dataset strategy |
| **`RC_ZOOM_DESIGN.md`** | Engineering design for optional RC zoom. **Design only — not implemented** |
| **`VRX_FLICKER_BENCH_PLAN.md`** | The ordered hardware procedure for this phase, with PASS / FAIL / INCONCLUSIVE per step and explicit stop rules |

### Carried forward from Phase 1

| Document | Answers |
|---|---|
| **`REDTEAM_FINDINGS_RESOLUTION.md`** | Every one of the 36 findings, marked FIXED / PARTIALLY FIXED / NOT FIXED with evidence |
| **`PROVEN_STATE.md`** | What is hardware-proven, what is host-proven, and what is neither — **updated for Phase 2** |
| **`SECOND_PASS_REVIEW.md`** | A fresh review of *this* package. Six defects it found in its own work, and the remaining uncertainties |
| **`BENCH_TEST_PLAN.md`** | The Phase 1 hardware procedure. Still applies; `VRX_FLICKER_BENCH_PLAN.md` is the Phase 2 addition |
| `CHANGELOG.md` | What changed and what was deliberately kept |
| `BUILD.md`, `PROVENANCE.md` | Toolchain, flags, exact commands, per-artifact hashes |
| `IPC_CONTRACT.md` | The two shared-memory channels, in full |
| `RESOURCE_LIMITS.md` | Every bounded structure, and the two unbounded ones |
| `docs/SYMBOLOGY.md` | What the symbols mean, and why no 2525 compliance is claimed |
| `MAVLINK_MISSION_SYNC_DESIGN.md`, `KMZ_OVERLAY_DESIGN.md` | Specifications only — deliberately not implemented |
| `docs/ASCENT_MAP_REDTEAM_2026-09-15.md` | The originating review, for reference |

## Layout

```
src/            production sources, compiled for BOTH AArch64 and the host
tests/          host suites; they link the same src/*.c
test_corpus/    replayable inputs, each labelled REAL or SYNTHETIC
bin/            the three shipped AArch64 artifacts
build/host/     test binaries and logs (generated)
docs/           the originating review, symbology notes
```

## The three artifacts

| | Runs as | Injected into |
|---|---|---|
| `bin/ascent_map_engine` | its own process | — |
| `bin/libascent_frame_overlay.so` | `LD_PRELOAD` | `GlassesUI` |
| `bin/libascent_uart_mirror_tap.so` | `LD_PRELOAD` | `ar_ldy_gnd` |

Both proven architectural decisions are kept unchanged in shape: the **split
engine**, and the **non-consuming UART mirror** that never opens `/dev/ttyS2`.
The review found the coupling broken, not the architecture.

## The headline fixes

* **P0-1** — frames are published by `rename()`, never `O_TRUNC`; the consumer
  follows producer replacement by instance id and draws its own staleness
  banner. Both original failure scenarios are reproduced as tests and pass.
* **P0-2** — the overlay's parent window is re-resolved every tick; no raw
  `QLabel*` survives a parent change.
* **P0-3** — MAVLink v2 payloads are zero-extended, so trimmed mission items
  are received at all.
* **P1-1** — live telemetry moved from a 4 MiB-capped growing file to a fixed
  256 KiB ring, one per direction.
* **P1-5** — MAVLink CRC is validated.

## Known, and deliberate

* **P1-6 is a flight blocker**: the map still covers a fixed ~2.9 × 2.4 km
  window. Leaving it now says `NO MAP DATA HERE` instead of going silently dark,
  but tile paging is not implemented.
* One `QLabel` leaks per active-window change — the safe side of the
  use-after-free trade.
* Log files are not rotated.
