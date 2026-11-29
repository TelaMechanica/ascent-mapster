# Phase2D — live X/Y positioning — **HARDWARE-PROVEN** 2026-10-03

Shim `ff88813fb2166588a2f93f666a1976e42ae35f852a600216f8eb9818045014ca`.
Engine `78cc0b3248cf22be23b0d79ff5b9ea7154fca2d6febd1b1a401d506d869e805a`
**not rebuilt**. Tap `35b27ea2…` not rebuilt.

## Why this was a shim-only change

Confirmed by reading the tree before coding, as instructed:

* The shim's `A_FRAME_W` / `A_FRAME_H` drive **only** the image stride,
  `setFixedSize()`, the `QImage` allocation and the scratch canvas. They never
  participate in position. Width and height remain part of the shared
  engine/shim frame contract and are untouched here — that is Phase2E.
* Position already had config (`Cfg_x`/`Cfg_y`, env `ASCENT_OVERLAY_X/Y`) and a
  single call site:

  ```c
  if (Q_move) Q_move(lab, Cfg_x, Cfg_y);
  ```

  `Q_move` names `QWidget::move(int,int)`, which is **inline in `qwidget.h`** and
  exported by no Qt build. It has always been NULL. **Positioning was dead code
  from the day it was written.** The probe is retained, and still logs
  `NOT resolved`, so the record stays honest.

Phase2D routes position through the exported form Phase2C discovered and only
reported: `QWidget::setGeometry(const QRect&)`.

## Thread safety

`setGeometry` is called from `tick()`, which is delivered on the **Qt GUI
thread** by `QMetaObject::invokeMethodImpl` with a queued connection. That is
the same path the already-proven `hide`/`show`/`raise` calls use. No new
threading surface.

## QRect is not {x,y,w,h}

Qt's `QRect` is `{x1, y1, x2, y2}` with **x2/y2 inclusive**. `a_qrect()`
therefore emits `x + w - 1`, `y + h - 1`. Getting this wrong produces a widget
one pixel too large on each axis — the kind of error that looks like it works.

## Bounds validation

The display surface is taken from **what Qt was actually told**:
`QT_QPA_PLATFORM=linuxfb:size=WxH`, parsed at config time. Overridable with
`ASCENT_OVERLAY_SCRW` / `ASCENT_OVERLAY_SCRH`; falls back to 1920x1080.
Measured on this unit: `geom_scrw=1920 geom_scrh=1080`.

This matters because `/sys/class/graphics/fb0` attributes are **not readable**
on this hardware, which is why `ascent_runtime_bridge` reports
`resolution_known:false`. Phase2H will need a real answer; Phase2D does not
depend on one.

By default the widget is clamped wholly on-screen.
`ASCENT_OVERLAY_ALLOW_CLIP=1` permits deliberate partial-offscreen placement
while still refusing to put the widget entirely outside the surface.

## Live input — PROVISIONAL, replaced by Phase2F

Phase2D's own acceptance criteria require the map to move **without restarting
GlassesUI**, so a runtime input is unavoidable here. It deliberately mirrors the
already-proven zoom mechanism rather than inventing a second style:

```
/tmp/ascent_overlay_geom   containing   "<x> <y>"
```

polled from `tick()` at 4 Hz. **This is not the product control plane.** Phase2F
replaces it with the versioned runtime transport. It is recorded as provisional
so it does not quietly become the interface.

## Acceptance results — all on hardware

| Case | Requested | Observed | Score | Verdict |
|---|---|---|---|---|
| top-left | 0, 0 | TL | 0.96 | PASS |
| top-right | 1320, 0 | TR | 0.96 | PASS |
| bottom-left | 0, 740 | BL | 0.96 | PASS |
| bottom-right | 1320, 740 | BR | 0.96 | PASS |
| centre | 660, 370 | C | 0.96 | PASS |
| clamp high | 9999, 9999 | BR (clamped) | 0.96 | PASS |
| clamp negative | −500, −500 | TL (clamped) | 0.96 | PASS |

"Score" is the fraction of sampled pixels inside the expected 600x340 rect that
are greyscale map content. 0.96 at the expected position and 0.00–0.03 at every
other candidate: unambiguous separation. Verified from screenshots of the
unit's own RTSP feed, which composites the Qt GUI.

```
geom_applies=7  geom_clamps=2  geom_rejects=0  geom_parse_fail=0
geom_scrw=1920  geom_scrh=1080
sigbus=0  torn_retries=0  torn_giveups=0
map_hides=0  menu_false_positives=0
```

Process identity across the whole sweep:

| Process | Before | After | |
|---|---|---|---|
| GlassesUI | 19222 | 19222 | no restart |
| ascent_map_engine | 17493/17495 | 17493/17495 | no restart |
| ar_ldy_gnd | 603 | 603 | no restart |

## Two accounting bugs found and fixed during the run

Both were in diagnostics, not behaviour, and both would have shipped a
misleading acceptance record:

1. **Clamps over-counted 173 for 6 real moves.** Clamping was counted before the
   idempotency test, so a clamped value resting in the poll file re-counted at
   every 4 Hz read.
2. **Moving the test after the clamp then hid genuine clamps** whenever the
   clamped result equalled the position already held. Idempotency is now keyed
   on the **pre-clamp request**: one count per distinct request, and a request
   that had to be altered is recorded even when the position does not move.

## Known cosmetic defect

`logu()` takes an unsigned value, so a negative request prints as its two's
complement: `geom_req_x=4294966796` is `-500`. Display only — the clamp maths
is signed and correct, as the NEGCLAMP row proves. Not worth a rebuild on its
own; fold it into the next shim change.

## Phase2C regression check — **PASS** (2026-10-03, with Phase2D loaded)

Menu opened and closed on the bench with the Phase2D shim in place:

```
SHIM stock UI active: map hidden
SHIM vis resync - set cleared, relearning. close_edges=2
SHIM stock UI closed: map restored

map_hides=1  map_shows=1  vis_foreign_peak=86  vis_baseline=1
popup_detects=0  modal_detects=0  menu_false_positives=0
geom_applies=7   <- unchanged across the menu cycle: no geometry churn
```

GlassesUI 19222, engine 17495 and ar_ldy_gnd 603 all unchanged. Phase2D does
not regress Phase2C, and the menu cycle does not perturb geometry.

**Phase2D is fully accepted.**

## Not proven

* Repeated move cycles beyond the seven performed.
* Behaviour with an aircraft connected and live video.
* Any width/height change. `setFixedSize()` still pins 600x340 — Phase2E.

## Bench note — the unit rebooted mid-session

Between two sweeps the VRX rebooted (uptime reset, clock back to 2011, `/tmp`
emptied). Everything the development setup keeps in `/tmp` was lost: engine
binary, `map.sqlite`, frame file, bridge, shim. The first post-reboot sweep
scored 0.03 everywhere — **no map content, not a positioning failure**, and the
counters still showed all seven moves applying correctly.

**Root SSH survived the reboot**, which is the persistence property
`ROOT_ACCESS_VRX_2026-10-03.md` claims, now demonstrated rather than argued.

This is concrete motivation for Phase2I and Phase3A: `/tmp` is not a viable home
for anything that must outlive a power cycle.
