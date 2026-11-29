# Gate 3 — Phase2C FAILED, Phase2C-rev PASSED (see the second half of this file)

Run date: 2026-10-03. Operator: Claude, over direct SSH to the VRX (first session
in which the device was driven without the user relaying console commands).

## Verdict

| Item | Status |
|---|---|
| Phase2C symbols resolve on hardware | **HARDWARE-PROVEN** |
| Phase2C detects a stock menu | **HARDWARE-DISPROVEN** |
| Overlay yields while a menu is open | **NOT PROVEN** (never triggered) |
| Stock video / MSP OSD / RC unaffected | **HARDWARE-PROVEN** (ar_ldy_gnd untouched throughout) |

Gate 3 does not pass. The detection *mechanism* is wrong, not the implementation
of it. Phase2D must not start on this base.

## Test conditions

* GlassesUI launched under `LD_PRELOAD=/tmp/libascent_frame_overlay.so`
  (`bf948c2b59d60616c358740567df828a08cc4d045935169ee7e28f186ef9b765`, Phase2C)
* Environment reproduced from `app_monitor.sh` exactly:
  `QT_QPA_PLATFORM=linuxfb:size=1920x1080`, `QT_QPA_FB_CUSTOM=1`
* Engine `78cc0b3248cf22be23b0d79ff5b9ea7154fca2d6febd1b1a401d506d869e805a`, running, rendering
* `ar_ldy_gnd` pid 595 untouched for the whole run
* Menu actuated by the user pressing the physical button

## Evidence

GlassesUI stdout confirms the keystrokes were received and handled:

```
Qt::Key_Enter
Qt::Key_Escape
Qt::Key_Enter
```

Shim counters at the same moment:

```
popup_detects=0        modal_detects=0        menu_false_positives=0
menu_hides=0           menu_shows=0
blits=1189             frame_paints=1189      ovl_builds=1
```

So `QApplication::activePopupWidget()` and `QApplication::activeModalWidget()`
both returned null while the menu was open, and the overlay kept painting at
15 Hz throughout. The user reported the menu was not visible on screen.

**Proven:** neither Qt API reports the stock menu.
**Inferred, not proven:** the overlay occludes it. Menu is visible with no
overlay and invisible with one blitting over it, but the occlusion was not
directly observed — a framebuffer read was not available this session.

## Root cause

`GlassesUI` (`338a3471323184537961805ad56fe7de4ef84011346c26e516c91485bd73e4e1`,
8,175,856 bytes) shows its menu as a **plain `QWidget`**. From its dynamic
symbol imports:

```
_ZN7QWidget10setVisibleEb          setVisible(bool)
_ZN7QWidget4showEv                 show()
_ZN7QWidget4hideEv                 hide()
_ZN7QWidget5lowerEv                lower()
```

No `QStackedWidget`, no `setCurrentIndex`, no `setCurrentWidget`.

`QMenu` *is* linked (`_ZN5QMenuC2EP7QWidget` plus vtable overrides, and
`QToolButton::setMenu`), but no QMenu was active as a popup during the test, so
whatever those serve is not the on-screen menu this gate cares about.

A plain widget made visible is invisible to all three mechanisms tried to date:

| Phase | Mechanism | Why it cannot work |
|---|---|---|
| 2B | `QApplication::activeWindow()` | a child widget is not a window |
| 2C | `activePopupWidget()` | the menu is not a popup |
| 2C | `activeModalWidget()` | the menu is not modal |

This is a single consistent error repeated three times: assuming the app uses a
standard Qt idiom instead of reading what it links.

## Incidental finding — `geometry()` is also inline

```
SHIM WARN QWidget::geometry NOT resolved - popup filter DISABLED,
          falling back to the stability window only
```

`QWidget::geometry()` is inline in `qwidget.h` and is therefore never exported,
the same class of defect as `move(int,int)`. Phase2C's own false-positive guard
compares widget pointers rather than rectangles so it is unaffected, but
**Phase2D needs a way to read a widget's current rect back** and this is not it.

## Confirmed good for Phase2D

The app itself imports exactly the exported forms the shim already resolved:

```
_ZN7QWidget11setGeometryERK5QRect
_ZN7QWidget4moveERK6QPoint
_ZN7QWidget6resizeERK5QSize
```

## Device state at end of run

Restored to stock: GlassesUI relaunched by `app_monitor.sh` with no `LD_PRELOAD`
(verified: zero `ascent_frame_overlay` regions in its memory map). Engine, bridge
and `ar_ldy_gnd` untouched. Everything staged lives in `/tmp` and clears on a
power cycle.

---

# GATE 3 — RETESTED AND **PASSED**, same day, Phase2C-rev

Everything above stands as the record of the Phase2C *mechanism* failing. This
section supersedes its "Phase2D must not start" conclusion: a different
mechanism now passes.

## Verdict

| Item | Status |
|---|---|
| Overlay yields when the stock menu opens | **HARDWARE-PROVEN** |
| Overlay returns when the menu closes | **HARDWARE-PROVEN** |
| No spurious yield at rest | **HARDWARE-PROVEN** (two 10–18 s windows, zero drift) |
| Stock OSD unaffected | **HARDWARE-PROVEN** (screenshot) |
| `ar_ldy_gnd` / video / MSP unaffected | **HARDWARE-PROVEN** (never signalled) |
| Engine unchanged | **HARDWARE-PROVEN** (`78cc0b32…` throughout) |

Artifact: `libascent_frame_overlay.so`
`0ae982b959baa662f049cb4bb3d62a1f4acf2595939e6ad7bfd9a34a423d4840`.

## Event trace, verbatim

```
SHIM vis_baseline learned=2
SHIM stock UI active: map hidden
SHIM vis resync - set cleared, relearning. close_edges=2
SHIM stock UI closed: map restored
SHIM vis_baseline learned=1
```

```
map_hides=1   map_shows=1   vis_foreign_peak=86   vis_baseline=2
vis_overflow=0   vis_resyncs=1   vis_close_edges=2
popup_detects=0  modal_detects=0  menu_false_positives=0
```

`popup_detects` and `modal_detects` stayed at zero **through a genuinely open
menu**, which independently re-confirms that the Phase2B and Phase2C
mechanisms could never have worked on this firmware.

## The mechanism, and the three measurements that shaped it

Interpose the three entry points GlassesUI actually imports —
`QWidget::show()`, `QWidget::hide()`, `QWidget::setVisible(bool)` — chain each
to the real implementation, and watch what the host does.

Three defects were found on hardware, each caught only because the unit's RTSP
stream turned out to composite the Qt GUI and could be screenshotted directly:

**1. The interposers were deleted by the build.** `-fvisibility=hidden`
`-ffunction-sections` `--gc-sections` compiled them hidden, then garbage
collected them: absent from the dynamic table *and* the static symtab. They
need explicit `visibility("default")` plus `used`. Silent failure — the
library loaded and did nothing.

**2. Binding in `resolve()` swallowed the host's entire startup.** The
interposers are live from the moment the library maps, but `resolve()` does not
run for ~12 s (400×25 ms QApplication hunt plus a 2 s settle). Every `show()`
in that window hit a null pointer and was dropped. Symptoms: blank OSD, null
`activeWindow()`, overlay never attached — one cause, three faces. Binding is
now lazy on first call, CAS-guarded, with `vis_bind_fail` reporting a miss.

**3. Counting individual widgets cannot work, and no array size fixes it.**
Qt does **not** call `hide()` on the children of a widget being hidden — they
keep their own visible flag and simply stop rendering. Measured: opening the
menu raises the count by **85**, closing it delivers **exactly one** hide, the
menu root's. The other 85 stay in the set forever, so the count can never fall
back and the map latches hidden. First attempt raised the bound 64 → 512, which
removed the overflow (`vis_overflow` 54 → 0) and did **not** fix the latch,
because the bound was never the problem.

The working model uses the signal that exists: a hide arriving while the count
is **elevated above the learned resting level** is the close edge. Drop the
whole set and relearn — the stale children are precisely what must be forgotten.

## Why a learned baseline

"Any foreign widget visible" is always true: GlassesUI keeps ordinary OSD
widgets up at rest and churns ~3.6 k `setVisible` calls per 25 s. The resting
level is therefore learned once, 2.5 s after the overlay arms, and only a count
above it counts as stock UI. Observed resting levels across runs: 7, 2, 2, 1 —
it varies with timing, which is why it is relative and re-learned rather than
a constant.

Ordinary churn cannot reach the close-edge path: at rest the count sits
*exactly* on the baseline with zero drift (measured over two separate windows),
so no tracked widget is being hidden at rest.

## Failure direction

Overflow and resync both fail toward **showing** the map. A stale "stock UI
present" is unrecoverable and leaves the operator with no map; a stale "clear"
costs at most one frame of overlap that the next detection corrects.

## Still not proven

* Behaviour with an aircraft connected and live video (bench had none powered).
* Repeated open/close cycles beyond the one proven cycle.
* Any menu deeper than the top-level Channel/Settings/Playback screen.
* Long-run stability; the longest observed session is minutes.
