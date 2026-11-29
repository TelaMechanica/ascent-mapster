# VRX flicker and paging bench plan

Phase 2, 2026-09-16. Short, ordered, and it stops early on purpose.

**Nothing in this package has executed a single instruction on a VRX.** Every
step below is the first time its subject runs on hardware.

---

## Before you start

### Gate G0 — do not skip

| Check | Command | Required |
|---|---|---|
| Package hashes intact | `sha256sum -c SHA256_MANIFEST.txt` | all OK |
| Host suite green | `./RUN_TESTS.sh` | `RESULT: PASS` |
| Binaries are from this source | `./BUILD_ALL.sh` then compare `bin/` hashes | identical |
| Rollback ready | copy the Phase 1 package onto the device too | present |

### Setup

```sh
# on the VRX
mkdir -p /tmp/ascent
cp ascent_map_engine libascent_frame_overlay.so /tmp/ascent/
cp <your>.sqlite /tmp/map.sqlite
: > /tmp/ascent_map_engine.log
: > /tmp/ascent_frame_overlay.log
```

Engine and shim are started separately — that separation is the point of the
split architecture and it is what makes step **H** possible.

### Instruments

Both processes write a `STAT` block every 30 s. Read them with:

```sh
tail -f /tmp/ascent_map_engine.log   | grep STAT
tail -f /tmp/ascent_frame_overlay.log | grep STAT
```

Key fields and what a bad value means are tabulated in
`FLICKER_RENDER_PATH_ANALYSIS.md` §12 and
`TILE_PAGING_ARCHITECTURE.md` §13. Keep both open.

### What to watch for, at every step

Flicker · tearing · overlay disappearing · z-order change · stale frozen frame ·
menu corruption · **stock OSD corruption** · **video interruption** · CPU spike ·
UI latency.

The last three are the ones that end the session. If stock video or the stock
MSP OSD is disturbed at any point, **stop and record it** — that is a
regression against a hardware-proven baseline and outranks everything else
here.

### Verdicts

* **PASS** — the stated criterion is met and nothing on the watch list occurred.
* **FAIL** — the criterion is not met, or something on the watch list occurred.
* **INCONCLUSIVE** — could not be observed (symbol missing, engine refused to
  start, tileset lacked the data). Record why. **An INCONCLUSIVE is not a
  PASS** and does not satisfy a stop-gate.

### Stop rules

* **A FAIL at A, B, H, K or L ends the session.** Those are the load-bearing
  steps; later results are meaningless if they fail.
* A FAIL at any other step: finish the step you are on, then stop.
* Any video interruption or stock-OSD corruption: **stop immediately**.

---

## Step order

Steps run in this order for a reason: **L and K establish the baseline before
anything custom runs**, so that a later artefact can be attributed.

```
L  stock only          -> baseline
K  engine, no shim     -> engine is harmless on its own
A  overlay static      -> the paint path itself
B  5 Hz                -> cadence sweep
C  10 Hz                  (default)
D  15 Hz
E  30 Hz               -> the rate most likely to tear
F  menus
G  page/window changes
H  producer kill/restart
I  zoom in/out
J  fast movement across tiles
```

---

## L — Stock UI only (baseline)

Nothing custom loaded. No engine, no `LD_PRELOAD`.

Exercise the stock UI for 5 minutes: change pages, open menus, let video run.

**Record:** does the *stock* UI flicker or tear at all, on its own?

* **PASS** — stock UI is clean. Establishes that later artefacts are ours.
* **FAIL** — stock UI already flickers. **Stop.** Everything after this is
  uninterpretable until this is understood; the linuxfb backend tears for its
  own reasons and we would be chasing it.
* **INCONCLUSIVE** — could not exercise the UI.

> This step exists because "you'll be fighting with the VRX framebuffer" may be
> true of the platform regardless of what we do. Measure that first.

---

## K — Engine running, NO shim

```sh
/tmp/ascent/ascent_map_engine &
```

No `LD_PRELOAD`. The engine publishes frames; nothing consumes them.

Run 3 minutes. Check:

```sh
grep -E "ENGINE (start|FAIL|WARN|tile|min_zoom|max_zoom|render cadence)" /tmp/ascent_map_engine.log
ls -l /tmp/ascent_map_frame.bin        # expect 2 448 120 bytes
top -n1 | head -15                      # engine CPU
```

* **PASS** — stock UI is completely unaffected, the frame file exists at the
  expected size, `min_zoom`/`max_zoom` are logged and plausible for your
  tileset, and engine CPU is steady.
* **FAIL** — any change to the stock UI, or the engine exits. **Stop.** A
  process that only writes a file in `/tmp` must not be able to affect the
  display; if it does, the fault is somewhere we have not modelled.
* **INCONCLUSIVE** — engine would not start. Capture the last lines of the log;
  likely `dlopen` of Qt, or `map.sqlite` missing.

**Also record here** (it is free, and it is the number that matters most for
everything after):

```
STAT us_prepare_max=   <- real JPEG decode + SQLite on RK3568
STAT us_render_max=
STAT tile_hits= / tile_misses=
```

If `us_prepare_max` approaches the frame period (100 ms at 10 Hz), reduce
`ASCENT_TILE_LOADS` before continuing.

---

## A — Overlay static

Engine **stopped**. Shim loaded. The overlay should show
`MAP ENGINE NOT RUNNING` and then do nothing at all.

```sh
LD_PRELOAD=/tmp/ascent/libascent_frame_overlay.so <however GlassesUI is started>
```

Leave it for 3 minutes without touching anything.

Check:

```sh
grep -E "SHIM (constructor|thread|Qt symbols|WARN|FAIL|overlay|cadence|format)" \
     /tmp/ascent_frame_overlay.log
grep -E "SHIM STAT (ticks|blits|paint_skips|ovl_builds)" /tmp/ascent_frame_overlay.log
```

* **PASS** — the banner appears once and the rectangle is then completely
  static; `ovl_builds=1`; `blits=1`; `paint_skips` climbs steadily; no flicker
  anywhere on screen.
* **FAIL** — the banner area flickers or repaints visibly; or `blits` climbs
  with `ticks`. Either means the repaint policy is not skipping.
  **Stop** — every later step assumes a quiet idle path.
* **INCONCLUSIVE** — nothing renders. Check `SHIM FAIL resolve` in the log.

**Also record:**

* Does the log say `QWidget::geometry resolved (popup filter active)` or
  `popup filter DISABLED`? If disabled, **step F's result changes meaning** —
  note it there.
* Does `QWidget::move` resolve? If not, the overlay sits wherever the parent
  puts it and the rectangle in `FLICKER_RENDER_PATH_ANALYSIS.md` §4 is not
  what you will see.
* **Is the overlay opaque and clean-edged?** This is the first sighting of the
  RGB32 change. If it looks wrong — edge artefacts, wrong colours, anything
  composited oddly — retry with `ASCENT_OVERLAY_FMT=argb32` and record which
  one is correct. That single variable is the rollback.
* Watch specifically for a **full-screen repaint**: does anything outside the
  600x340 rectangle change when the banner is drawn? That is the partial-flush
  question and this is where it is answered.

---

## B — 5 Hz

Engine and shim both running, both at 5 Hz:

```sh
ASCENT_MAP_HZ=5 /tmp/ascent/ascent_map_engine &
ASCENT_OVERLAY_HZ=5 LD_PRELOAD=... <start GlassesUI>
```

Fly or simulate motion for 3 minutes.

* **PASS** — map updates visibly and smoothly; no tearing; no flicker; stock
  video and stock OSD unaffected.
* **FAIL** — any tearing or flicker, or stock video/OSD disturbed. **Stop** —
  if the slowest rate tears, the faster ones certainly will and the cause is
  not the rate.
* **INCONCLUSIVE** — no telemetry, so no motion to judge.

Record `blits`, `ticks`, `cad_late`, `posts_dropped`.

---

## C — 10 Hz (the default)

Same, `ASCENT_MAP_HZ=10 ASCENT_OVERLAY_HZ=15` — the shipped defaults.

Run 5 minutes, longer than the others: this is the configuration that will be
used.

* **PASS** — as B, and this is the configuration to keep.
* **FAIL** — record precisely what differs from B. If B passed and C fails,
  the rate matters and 5 Hz becomes the recommendation.
* **INCONCLUSIVE** — as B.

---

## D — 15 Hz

`ASCENT_MAP_HZ=15 ASCENT_OVERLAY_HZ=15`.

* **PASS** — no new artefacts against C.
* **FAIL** — note whether the artefact is tearing (expected to worsen with
  rate) or flicker (should not).
* **INCONCLUSIVE** — as B.

---

## E — 30 Hz

`ASCENT_MAP_HZ=30 ASCENT_OVERLAY_HZ=30`.

**This step is expected to be the worst.** It exists to find the ceiling, not
because 30 Hz is wanted.

* **PASS** — no tearing even at 30 Hz. Excellent, and it means the linuxfb
  flush is better behaved than assumed.
* **FAIL** — expected and acceptable, **provided B and C passed**. Record it
  as the ceiling and move on. Do **not** treat this as a blocker.
* **INCONCLUSIVE** — as B.

Record engine and GlassesUI CPU here; 30 Hz is where a CPU spike will show.

---

## F — Menus opened and closed while the overlay updates

Back to the defaults (`MAP_HZ=10`, `OVERLAY_HZ=15`). Open and close every menu
you can reach, at least 20 times, while the map is updating.

Then:

```sh
grep -E "SHIM STAT (ovl_builds|ovl_popup_rej|ovl_keeps)" /tmp/ascent_frame_overlay.log
```

* **PASS** — `ovl_builds` does **not** increase across the whole exercise,
  `ovl_popup_rej` climbs, the overlay neither moves nor disappears, and menus
  render correctly with no corruption.
* **FAIL** — `ovl_builds` climbs with menu use (the popup filter is not
  working on this Qt build — record the menu geometry if you can), or the
  overlay jumps into a menu, or menu rendering is corrupted.
* **INCONCLUSIVE** — step A reported `popup filter DISABLED`. In that case this
  step can only show whether the *stability window* alone is sufficient;
  record `ovl_builds` anyway, and treat any increase as expected rather than
  as a failure.

> This is the specific defect Phase 1 had: a menu becoming the active window
> rebuilt the overlay into it. It is the single most valuable step here.

---

## G — UI page and window changes

Navigate between every page the stock UI offers, at least 10 full cycles.

* **PASS** — the overlay reappears on each page within about a second,
  `ovl_builds` increases by roughly one per genuine page change (not more),
  `ovl_capped` stays 0, and nothing crashes.
* **FAIL** — GlassesUI crashes (**this is the P0-2 use-after-free and is the
  most serious possible outcome — stop immediately**), or `ovl_builds` climbs
  far faster than the page-change count, or `ovl_capped` becomes non-zero
  during normal use.
* **INCONCLUSIVE** — the UI has only one page.

Also record `ovl_nullgaps` and `ovl_lost`. A large `ovl_lost` means windows
really are being destroyed, which is the case the stability window is guarding.

---

## H — Producer kill and restart

With everything running:

```sh
kill -9 $(pidof ascent_map_engine)     # observe for 10 s
/tmp/ascent/ascent_map_engine &        # observe for 30 s
```

Repeat 5 times.

* **PASS** — GlassesUI **stays alive every time** (this is the load-bearing
  property of the split architecture); the map freezes, then within ~1.5 s
  shows `MAP STALE`; on restart the map resumes within a few seconds;
  `seq_regress` and/or `remaps` increase; `sigbus` stays **0**.
* **FAIL** — GlassesUI dies, or the overlay keeps showing a frozen map with no
  `MAP STALE` banner (a silently stale display is the P0-1 defect), or
  `sigbus` becomes non-zero. **Stop.**
* **INCONCLUSIVE** — engine would not restart.

---

## I — Repeated zoom in and out

```sh
for z in 12 13 14 15 16 15 14 13 12; do echo $z > /tmp/ascent_map_zoom; sleep 3; done
```

Use levels your tileset actually contains; check `map_zmin`/`map_zmax` in the
engine log first. Also try a band name: `echo NORMAL > /tmp/ascent_map_zoom`.

Repeat the sweep 5 times.

* **PASS** — the map changes scale within about a second of each write; the
  **aircraft stays centred throughout**; the scale bar changes to match; **the
  map never blanks and never shows a half-loaded tile grid**; `tile_zoomcommit`
  increases; memory is stable.
* **FAIL** — a partly-drawn grid is visible at any point, or the map blanks
  between levels, or the aircraft drifts off centre, or the scale bar disagrees
  with the terrain.
* **INCONCLUSIVE** — the tileset has only one zoom level. Record `map_zmin` and
  `map_zmax`; this step needs a multi-level tileset and should be repeated when
  one exists.

Check `tile_zoomclamp`: if it climbs, you are requesting levels the tileset
does not hold, which is being handled but means the request set is wrong.

---

## J — Rapid movement across tile boundaries

Move the aircraft (or inject motion) continuously for 5 minutes, covering as
much ground as the tileset allows — ideally several kilometres.

* **PASS** — terrain scrolls smoothly; no blanking at tile boundaries; the
  `NO MAP DATA HERE` legend appears **only** where the database genuinely has
  no coverage; `tile_evictions` climbs while memory stays flat; hit rate
  (`tile_hits` vs `tile_misses`) stays high.
* **FAIL** — visible seams or blanking inside covered area, memory growth over
  the 5 minutes, or the map lags the aircraft by more than about a second.
* **INCONCLUSIVE** — no way to generate motion.

> Memory growth here is the thing to watch hardest: it is what a cache that is
> not truly bounded would look like. Record RSS at the start and the end.

---

## After the run

Capture and keep:

```sh
cp /tmp/ascent_map_engine.log    /tmp/ascent_frame_overlay.log  <somewhere>
grep STAT /tmp/ascent_map_engine.log    | tail -40
grep STAT /tmp/ascent_frame_overlay.log | tail -30
```

Report, per step: verdict, what was seen, and the STAT values at the end of it.

### Do not

* Do not conclude "flicker is fixed" from a passing run. The honest claim
  available after a clean sweep is *"no flicker was observed at 5–15 Hz in
  these conditions"*.
* Do not treat a FAIL at E (30 Hz) as a blocker if B and C passed.
* Do not promote any of this to "flight-ready". That claim is not available
  from this package under any outcome.
