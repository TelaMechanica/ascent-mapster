# Phase2G — Ascent Control drives the VRX live — **HARDWARE-PROVEN** 2026-10-03

Ascent Control's SCREEN LAYOUT editor now applies zoom and geometry to the
physical unit. Proven end to end on the bench.

## Acceptance

| Check | Result |
|---|---|
| Ascent Control connected to the physical VRX | PASS |
| zoom changed from the UI, physical map zooms | PASS — zoom 15 |
| drag + Apply | PASS |
| resize + Apply | PASS |
| combined geometry, exact placement | PASS — **1008x576 at (88,80)** requested and rendered |
| GlassesUI restart | none (11769 throughout) |
| map-engine restart | none (6988) |
| `ar_ldy_gnd` restart | none (603) |
| stock menu hides the map | PASS |
| map returns on close | PASS — **to the same rectangle** |
| CoT `:4242` | unaffected |
| SIGBUS / torn frames / corruption | none |

What Ascent Control wrote, and what the shim reported back:

```
/tmp/ascent_overlay_geom : 88 80          shim: x=88  y=80
/tmp/ascent_map_size     : 1008 576       shim: frame_w=1008 frame_h=576
/tmp/ascent_map_zoom     : 15             display: DETAIL Z15

map_hides=1  map_shows=1  vis_foreign_peak=86  vis_baseline=1
popup_detects=0  modal_detects=0  menu_false_positives=0
geom_applies=5   <- unchanged across the menu cycle
sigbus=0  torn_retries=0  torn_giveups=0  seq_regress=0  geom_parse_fail=0
```

Geometry survived the menu cycle exactly: the map hid, then returned to
1008x576 at (88,80) rather than to a default.

## Files changed

| File | Change |
|---|---|
| `runtime/caddx_vrx_runtime.py` | `set_widget_geometry` implemented; stale UNCARRIED text |
| `runtime/caddx_display_profiles.py` | provenance corrected for position, resize, menu_hide |
| `runtime/dev_harness.py` | atomic apply; `_vrx_runtime_note()` derived from the probe |
| `runtime/www/app.js` | runtime prose derived from reported capabilities (re-pinned) |
| `tests/locked_ui.py` | re-pin + rationale |
| `tests/widget_layout_render_check.cjs` | fixtures and assertions for the new states |
| `tests/test_widget_layout_store.py` | provenance guards |
| `tests/test_vrx_runtime_bridge.py` | adapter + sandboxing |

## Adapter calls used

`set_widget_geometry(widget_id, Geometry(x,y,w,h))` as the atomic primitive,
and `set_map_zoom(widget_id, zoom)`. The apply loop satisfies both the `move`
and `resize` actions with **one** geometry call: position and size reach the
VRX through two different readers (shim polls geometry at 4 Hz, engine polls
size at 2 Hz and republishes as a new producer instance), so two commands
would let the unit sit in a rectangle nobody asked for.

## Capability state

Read from the live unit, derived end to end with no constant edited:

```
supports_custom_widgets      true     supports_map_datasets  false
supports_dynamic_zoom        true     supports_opacity       false
supports_widget_position     true     runtime_reporting      true
supports_widget_resize       true
supports_menu_aware_overlay  true
```

## The UI was asserting something that had stopped being true

Two strings in the VRX RUNTIME panel were hardcoded:

* `THIS BRIDGE CARRIES MAP ZOOM ONLY. Position, resize, opacity and dataset
  selection are absent because those mechanisms have not been demonstrated...`
* `ZOOM CAN BE APPLIED. POSITION AND RESIZE STILL CANNOT.`

Both were accurate on 2026-09-30 and false the moment Phase2D and Phase2E
landed. This is the **same stale-by-construction failure** the bridge made with
its compiled-in capability constants, one layer up — and the 2026-09-30 pin had
already stated the correct principle ("the capability table renders what the
bridge reported... if a future bridge reports more, the editor opens up with no
change here"). Two strings simply did not follow it. They are now derived from
`p.capabilities`, the same data the DEVICE REPORTS table renders, so the prose
and the grid cannot disagree.

**Unreachable now means UNKNOWN, not unsupported.** With no bridge answering
every flag reads false because nothing reported them; the panel says that
rather than repeating a conclusion the probe cannot support.

## Fail-closed behaviour, demonstrated not just claimed

* **No correlated binding -> nothing sent.** Running the backend from WSL,
  where no USB device is selected, returned `NO_CORRELATED_NETWORK_BINDING`
  and refused to connect. Multiple Ascent units expose the same
  `192.168.3.102`, so an unpinned socket could drive a different aircraft.
* **No bridge -> nothing faked.** With the bridge down the panel reported NOT
  REACHABLE and CONNECT RUNTIME stayed disabled.
* **Capability absent -> refused at the device.** The bridge returns
  `CAP_UNAVAILABLE` and writes no control file.

## Not proven

* Repeated apply cycles beyond those performed.
* Behaviour with an aircraft connected and live video.
* Persistence: everything on the VRX still lives in `/tmp`.
