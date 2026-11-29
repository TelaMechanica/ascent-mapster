# Flicker and tearing: the actual render path

Phase 2, 2026-09-16.

A parallel engineer raised the concern that prompted this:

> "You'll be fighting with the VRX framebuffer and seeing a lot of flickering
> no doubt."

This document answers it from the code and the binaries, and is careful about
what that can and cannot establish. Everything is filed under one of three
headings and they are never mixed:

* **PROVEN FROM SOURCE/BINARY** — established here, on this tree, now.
* **HOST TESTABLE** — demonstrated by `./RUN_TESTS.sh`, which is logic, not
  device behaviour.
* **NEEDS THE VRX** — cannot be settled without hardware; goes to
  `VRX_FLICKER_BENCH_PLAN.md`.

---

## 0. The headline: nothing here writes to the framebuffer

**PROVEN FROM SOURCE/BINARY.** Two independent checks, both reproducible:

```
$ grep -rn "fb0\|framebuffer\|/dev/fb" src/ tests/
(no matches)

$ for f in bin/*; do strings -a "$f" | grep -i "/dev/"; done
/dev/ttyS2                              <- libascent_uart_mirror_tap.so only
ASCENT UART TAP target /dev/ttyS2 acquired
```

The engine and the shim contain no `/dev/` string at all. `BUILD_ALL.sh` fails
the build if any artifact other than the UART tap references `/dev/tty`, and
lists every dynamic import so a reviewer can see there is no `ioctl`, no
`mmap` of a device node and no framebuffer symbol.

The display model is, and remains:

```
custom engine  ->  complete off-screen RGBA frame
               ->  rename-published shared file (triple buffered, seqlocked)
               ->  tiny GlassesUI shim
               ->  QImage -> QPixmap -> QLabel::setPixmap
               ->  Qt / linuxfb normal paint path
               ->  display
```

There are never two processes writing `/dev/fb0`. Only Qt inside GlassesUI
ever touches it, exactly as it does for the stock UI.

---

## 1. Is the overlay widget persistent, or recreated?

### What Phase 1 did

`tick()` called `QApplication::activeWindow()` every 100 ms and rebuilt the
overlay whenever the returned pointer differed from the one it held:

```c
void *p = Q_active();
if (!p) { Ready = 0; return; }
if (p != Parent || !Ready) { build_overlay(p); }
```

**PROVEN FROM SOURCE.** That has three distinct flicker mechanisms:

1. **A `QMenu` is a top-level widget** and can become the active window while
   it is up. Opening a menu therefore reparented the map *into the menu*, and
   closing it reparented again. Two rebuilds — and two leaked `QLabel`s — per
   menu interaction, with the overlay visibly moving.
2. **`activeWindow()` returns NULL transiently** during window transitions.
   The `Ready = 0` on NULL meant the *next* non-NULL tick rebuilt even when it
   was the same window that had been there all along.
3. **Nothing bounded the rebuild count.** The Phase 1 notes call the leak
   "one QLabel per window change"; window changes are unbounded over a
   session, so the leak was too.

### What Phase 2 does

All of it moved into `src/ascent_overlay.c` as a pure policy, so it is
testable without Qt:

| Condition | Phase 1 | Phase 2 |
|---|---|---|
| Same window as last tick | keep | keep |
| Popup-sized candidate (menu, tooltip) | **rebuild into it** | **reject, keep the overlay** |
| NULL for one or two ticks | clear ready → **rebuild next tick** | **skip the tick, touch nothing** |
| NULL sustained past `stable_ticks` | — | declare the window lost, rebuild when one returns |
| Different large window, one tick | **rebuild** | observe; rebuild only if it persists |
| Different large window, persistent | rebuild | rebuild, **once** |
| Past the rebuild cap | unbounded | **refuse, fail invisible** |

The popup filter uses `QWidget::geometry()` and a `640x360` floor. The stock
window is `1920x1080`; a menu is a couple of hundred pixels. The margin is
wide, and the threshold is `ASCENT_OVERLAY_MINW`/`MINH` if a bench finds a
device where it is not.

`QWidget::geometry()` is resolved **optionally**. If it is missing on the
device's Qt build the shim logs `popup filter DISABLED` and falls back to the
stability window alone — it does not refuse to start.

**HOST TESTABLE, and tested** (`tests/test_overlay.c`):

* 200 ticks on one window → exactly **1** widget.
* 10 000 menu open/close cycles → **0** further widgets.
* 5 000 one-tick NULL gaps → **0** further widgets.
* 3 000 single-tick focus flickers → **0** further widgets.
* 40 genuine page changes → exactly **40** rebuilds.
* 200 000 ticks of hostile window churn → capped at **64** widgets, then IDLE.
* 500 000 randomised ticks with half the builds failing → still under the cap,
  every tick produces exactly one decision, the policy remains usable.

**NEEDS THE VRX:** that Qt really does report a `QMenu` as the active window on
this build, and that the stock window's geometry is what we assume. Bench
steps **F** and **G**.

---

## 2. Does every GUI mutation happen on the Qt GUI thread?

**PROVEN FROM SOURCE.** Yes, and the structure is unchanged from the
hardware-proven design. The helper thread created in the constructor does
exactly one thing:

```c
for (;;) {
    au64 now = a_now_ms();
    if (a_cadence_due(&CAD, now)) enqueue();
    a_sleep_ms(gran);
}
```

`enqueue()` posts a `QSlotObjectBase` through
`QMetaObject::invokeMethodImpl(..., Qt::QueuedConnection, ...)`. Every Qt call
— `activeWindow`, `geometry`, the `QLabel`/`QImage`/`QPixmap` constructors,
`setPixmap`, `update`, `raise` — happens inside `tick()`, which runs only from
the slot, i.e. on the thread that owns `QApplication`.

### Phase 2 change: the post queue is bounded

Phase 1 posted unconditionally every 100 ms. If the GUI thread stalled — a
modal, a slow paint, a page transition — the posts accumulated and then all
ran back to back, producing a burst of repaints *exactly* when the UI was
already struggling. That is a visible stutter.

Phase 2 allows at most `A_MAX_PENDING` (2) outstanding posts and counts the
drops (`posts_dropped`).

**P2-E, found in this phase's own self-review:** the first version released the
budget only on the call path. Qt may destroy a queued invocation *without*
calling it (receiver gone, queue flushed at shutdown), which permanently
consumed a slot; after two such events the overlay would have stopped updating
for good. The destroy path now releases the budget when the call never
happened.

**NEEDS THE VRX:** that `invokeMethodImpl`'s destroy path behaves as expected
on this Qt build. Watch `posts_dropped` and `ticks` in the log — if `ticks`
stops advancing while the process lives, this is the first suspect.

---

## 3. How often does the shim poll and publish?

**PROVEN FROM SOURCE.**

| | Phase 1 | Phase 2 |
|---|---|---|
| Engine render/publish | fixed 20 Hz, every loop iteration | **configurable 5/10/15/30, default 10** |
| Shim tick | fixed 10 Hz | **configurable 5/10/15/30, default 15** |
| Engine input poll | 20 Hz | 20 Hz (unchanged) |

The engine's input loop still runs at 20 Hz so telemetry is consumed promptly,
but **rendering is now on its own clock**:

```
inputs update state   (as fast as they arrive)
        |
        v
renderer samples state at the cadence
        |
        v
publishes one complete frame
```

`a_cadence_due()` advances without drift and, if it has fallen more than a
whole period behind, resynchronises to *now* rather than firing a catch-up
burst. Catching up is precisely what makes an overlay stutter after a stall.

**HOST TESTABLE, and tested:** 10 000 telemetry inputs inside 10 simulated
seconds produce at most `10000/period + 1` repaints at each of 5/10/15/30 Hz;
a 5-second stall produces **one** tick, not fifty; a backwards clock produces
none.

### Why 10 Hz for the map

* It is the rate the **hardware-proven** build ran at, with stock video and
  stock MSP OSD still working.
* At z15 (1.88 m/px at 38 N) a 300 km/h aircraft moves 8.3 m/s ≈ 4.4 px/s.
  At 10 Hz that is under half a pixel per frame. A faster map buys nothing an
  operator can perceive and costs CPU on an RK3568 that is also doing video.
* Fewer flushes per second is fewer opportunities for a tear (see §9).

### Why 15 Hz for the shim

Slightly above the producer so the display is not gated by beat frequency with
it, and the extra polls are nearly free: with no new frame,
`a_frame_consumer_take` returns `NO_NEW` after a single sequence compare and
`a_paint_decide` returns `A_PAINT_NONE`, so **no copy, no conversion and no
invalidation happen at all**.

The trade-off, stated: 15 against 10 produces an irregular display interval
(66/66/66 ms polls against 100 ms publishes). For map content this is not
perceptible. Both rates are configurable precisely so the bench can try the
combinations in steps B–E.

---

## 4. Is the whole screen invalidated, or only the overlay?

**PROVEN FROM SOURCE — about what we *request*.** The only invalidation the
shim ever asks for is on the label itself:

```c
Q_setpix(Label, Pixmap);   /* QLabel::setPixmap -> updateLabel() -> update() */
Q_update(Label);           /* QWidget::update() on the same widget          */
```

`update()` is never called on the parent, on the window, or on anything else.
The label is `setFixedSize(600, 340)` and explicitly `move()`d, so its rect is
a known 600x340 at a known origin (`ASCENT_OVERLAY_X`/`Y`, default 0,0).

**The overlay rectangle is therefore `(Cfg_x, Cfg_y, 600, 340)`** in parent
coordinates — 204 000 pixels, 9.8 % of a 1920x1080 screen.

### Why the second `update()` is kept

`QLabel::setPixmap` already calls `updateLabel()`, which calls `update()`.
The explicit call is redundant. It is kept deliberately: Qt coalesces multiple
`update()` requests within one event-loop iteration into a single paint event
with a single dirty region, so the second call costs one function call and
**zero** extra repaints — while protecting against a Qt build whose `setPixmap`
path differs. Removing it would gain nothing measurable and carries a
non-zero freeze risk.

### What we cannot prove from here

**NEEDS THE VRX.** Whether Qt's linuxfb backend actually *flushes* only that
region. Reading Qt 5.15's `QLinuxFbScreen`, the generic fb path tracks a dirty
region and blits its bounding rectangle, so partial flush is expected — but
"expected from reading upstream source" is not "observed on this device's Qt
build". The honest statement is:

> The implementation **requests** minimal invalidation and can prove it
> requests nothing more. Whether the platform honours it is bench step **A**.

One known amplifier is outside our control: `QLabel::setPixmap` calls
`updateGeometry()`, which marks the layout dirty. With `setFixedSize` the size
hint cannot change, so a relayout should be a no-op — but if the stock parent
window has a `QLayout` that manages children, it may reposition or repaint
more than our rect. That is also bench step **A**, and it is why the overlay
position is now explicit rather than incidental.

---

## 5. Does QLabel/QPixmap replacement cause repaint churn?

**PROVEN FROM SOURCE.** Phase 1 repainted unconditionally every tick in two
states that never change:

* engine not running → redraw the identical "MAP ENGINE NOT RUNNING" banner at
  10 Hz, forever;
* producer stale → redraw the identical "MAP STALE" banner at 10 Hz.

Phase 2 routes every repaint through `a_paint_decide()`, which returns
`A_PAINT_NONE` unless the pixels genuinely changed: a new frame was taken, or
the banner state *transitioned*.

**HOST TESTABLE, and tested:** 10 000 ticks with no engine produce **one**
paint. 5 000 further stale ticks produce **zero**. Polling faster than the
producer publishes produces zero.

### Cost per painted frame

Three full-frame copies of 600x340x4 = 816 KiB remain:

1. `a_frame_consumer_take` — mmap → `Scratch`
2. `blit_scratch` — `Scratch` → `QImage` bits at the computed `width*4` stride (was `bytesPerLine()` until 2026-09-17; that symbol is removed)
3. `QPixmap::convertFromImage` — `QImage` → platform pixmap

At 10 Hz that is ~24 MB/s of memcpy, which is small for an RK3568. Copy 1 and
2 could be merged, since the stride is now known to be `width*4`, but the scratch buffer is
what makes the seqlock retry safe (a torn read is discarded before it can
reach the widget), so it stays.

**NEEDS THE VRX:** the actual CPU cost. Bench step **B6** in the Phase 1 plan;
the shim now logs `blits`, `ticks` and `paint_skips` every 30 s so the ratio
can be read off directly.

---

## 6. Can parent changes cause disappearance or duplicate widgets?

Covered by §1. Two additional properties:

**PROVEN FROM SOURCE.** On `A_OVL_IDLE` the shim `return`s before touching
`Label`, `Image` or `Pixmap`. Nothing is dereferenced when there is no valid
target — the overlay simply stops updating and whatever was last painted stays
on screen until the parent repaints over it. That is the "fail invisible"
requirement.

**PROVEN FROM SOURCE.** A failed `build_overlay()` calls
`a_ovl_build_failed()`, which does **not** consume the rebuild budget. A
transient allocation failure therefore cannot permanently disable the overlay.
Tested.

### Residual risk, stated plainly

Resuming on the same pointer after a *short* NULL gap assumes the window was
not destroyed and a different one allocated at the same address inside that
gap. The window for that ABA is `stable_ticks` ticks (3, ~200 ms at 15 Hz)
rather than unbounded as in Phase 1. Closing it entirely needs a QObject
destruction notification, which is far more Qt ABI than this shim should
carry. **Bench step G**, and `ovl_lost` / `ovl_builds` in the log are the
instruments.

---

## 7. Can menus or popups destabilise z-order?

**PROVEN FROM SOURCE.** `raise()` was called once at build time in Phase 1. If
GlassesUI raised any sibling afterwards, the overlay stayed behind it forever.

Phase 2 re-issues `raise()` every `ASCENT_OVERLAY_RAISE_MS` (default 2000).
`QWidget::raise()` on a child reorders it in the parent's child list and
invalidates only its own rect, so at 0.5 Hz the cost is negligible while
z-order recovers automatically.

**NEEDS THE VRX:** whether the overlay ever actually loses z-order, and whether
2 s recovery is fast enough to be acceptable or slow enough to be visible as a
flash. Bench steps **F** and **G**.

---

## 8. Can the transport expose a partially published frame?

**PROVEN FROM SOURCE, and unchanged from Phase 1** — `src/ascent_frame.c` was
not modified in this phase.

* Publication is by `rename()`, which is atomic. The published path is never
  opened `O_TRUNC` and never `ftruncate`d, so a consumer holding the previous
  inode keeps a valid, fully sized mapping and cannot fault.
* Three buffers plus a sequence number. The consumer reads `seq`, copies,
  re-reads `seq`, and accepts only if the delta is `<= buffers - 2`. The index
  it read is next written by frame `s0-1+N`, which the producer *starts* when
  `seq` reaches `s0+N-2`, so any larger delta means the copy may have been
  overwritten mid-flight.
* `instance_id` lets the consumer detect producer replacement by re-reading
  only the 64-byte header from the path — no mmap, no fault.

**HOST TESTABLE, and tested** (`test_frame`, 49 checks; `stress_frame`, 2000
kill/restart/replace cycles): torn reads are rejected, hostile truncation
survived, 60 rapid restarts handled, 64-bit sequence wrap handled, no fd leak,
no memory growth.

Phase 2 adds one consumer-side property: `a_paint_decide` counts a **sequence
regression** (`seq_regress`), which is the signature of a producer restart, so
the bench can distinguish "engine restarted" from "engine stalled" in the log.

---

## 9. Does linuxfb offer double buffering, panning or vsync?

**NEEDS THE VRX — and the honest answer is: largely no, and this is the one
real tearing risk.**

What can be said from the environment already recorded as hardware-proven
(Qt 5.15.10, `QT_QPA_PLATFORM=linuxfb`, `/dev/fb0`, `rockchipdrmfb`,
1920x1080):

* The linuxfb platform plugin composites into its own backing store and then
  copies the dirty region into the mapped framebuffer. There is no page flip
  and no vblank synchronisation in that path by default.
* Consequently a flush that lands while the display controller is scanning out
  the same rows **can** tear. This is a property of linuxfb, not of anything
  in this package, and it applies to the stock UI too.

What Phase 2 does about it, all of which is genuine but none of which is a
fix:

* **Fewer flushes.** 10 Hz instead of 20 Hz publication, and zero flushes when
  nothing changed, cuts the number of opportunities substantially.
* **A smaller dirty rectangle.** 600x340 rather than anything larger means the
  write window is shorter, so the chance of straddling the scan-out point is
  proportionally lower.
* **An opaque copy instead of a blend.** See §10.

Bench steps **B** through **E** exist to measure whether tearing is visible at
5, 10, 15 and 30 Hz. If it is visible at 30 and not at 10, that is the
expected shape and 10 stands. **Do not describe tearing as solved.**

---

## 10. Is opacity/transparency composition stable?

**PROVEN FROM SOURCE.** The engine writes every pixel of every frame:
`a_tiles_compose_view` fills the whole viewport before drawing tiles over it,
and every colour constant in the render path has `0xFF` alpha. The frame is
**opaque by construction**.

Phase 1 nevertheless declared the `QImage` as `Format_ARGB32`. Qt then treats
the pixmap as potentially transparent and composites it *source-over* — a
per-pixel blend that reads the destination. Blending against whatever is
already in the backing store is exactly the kind of thing that turns a partial
flush into a visible artefact.

Phase 2 declares `Format_RGB32` (4) instead, so Qt does a straight copy.

This is a **deliberate change from the hardware-proven configuration** and is
called out as such:

* The visible output is identical for opaque data — RGB32 simply forces the
  alpha byte to 0xFF, which it already is.
* The rollback is one environment variable: `ASCENT_OVERLAY_FMT=argb32`.
* It is bench step **A**, and if anything looks wrong the rollback is the first
  thing to try.

---

## 11. Summary table

| Question | Verdict | Category |
|---|---|---|
| `/dev/fb0` touched by custom code | **No** | source + binary |
| Two processes writing the framebuffer | **No** | source + binary |
| Overlay persistent | **Yes**, rebuilt only on a persistent real window change | source + host test |
| Menus cause rebuilds | **No** (popup filter) | host test; VRX confirms the premise |
| Transient NULL causes rebuilds | **No** | host test |
| Widget creation bounded | **Yes**, hard cap 64 | host test |
| All GUI work on the GUI thread | **Yes** | source |
| Queued work bounded | **Yes**, 2 outstanding | source |
| Repaint rate independent of input rate | **Yes** | source + host test |
| Idle overlay repaints | **Zero** | host test |
| Full-screen invalidation requested | **No**, label rect only | source |
| Partial flush honoured by linuxfb | **Unknown** | **VRX** |
| Tearing eliminated | **No — mitigated only** | **VRX** |
| Torn frame can reach the screen | **No** | source + host test |
| Stale frame after producer restart | **No**, detected and reported | source + host test |
| Composition blend-free | **Yes** with RGB32 default | source; VRX confirms appearance |
| Z-order recovers | **By design**, 0.5 Hz re-raise | **VRX** |

---

## 12. What the bench should read out of the log

The shim writes a `SHIM STAT` block to `/tmp/ascent_frame_overlay.log` every
`ASCENT_OVERLAY_STATS_MS` (default 30 s). The fields that matter for flicker:

| Field | Healthy | What a bad value means |
|---|---|---|
| `ovl_builds` | 1, or one per real page change | climbing steadily → the popup/stability filter is not working on this device |
| `ovl_popup_rej` | climbs while menus are used | zero while menus are used → `geometry()` did not resolve |
| `ovl_nullgaps` | small | large → focus is unstable; check `ovl_lost` |
| `ovl_lost` | 0 | non-zero → windows really are being destroyed |
| `ovl_capped` | 0 | non-zero → the rebuild cap was hit; the overlay has stopped updating |
| `blits` vs `ticks` | blits ≈ engine publish rate | blits ≈ ticks with no engine → the paint policy is not skipping |
| `paint_skips` | large when idle | zero when idle → repaint churn |
| `posts_dropped` | small | large → the GUI thread is not keeping up |
| `cad_late` | small | large → the helper thread is being starved |
| `seq_regress` | 0 | non-zero → the engine restarted |
| `torn_giveups` | 0 | non-zero → the transport is under real contention |
| `sigbus` | 0 | non-zero → something truncated the frame file |
