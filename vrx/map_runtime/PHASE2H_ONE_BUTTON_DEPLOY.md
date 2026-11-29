# Phase2H — one-button map deployment, and the aircraft on the map

Status: **source complete, host-tested, NOT hardware-accepted.** The VRX was off
the network when this landed (no RNDIS route, `ping 192.168.3.102` 100% loss), so
every claim below is a host claim. The acceptance list at the end is unrun.

## Why

The operator's words, verbatim: *"the ui is way too complicated"*, and *"I want to
load and deploy maps of my choice with simple interactions in the application."*

DEPLOY TO VRX verified a package and then printed a table of shell commands to
retype into a root shell — serve, `wget` to a staging name, `sha256sum`, compare,
rename, restart the engine. Every step correct, every step manual, on the page
whose entire purpose is putting a map on an aircraft.

## What changed

### 1. The map package server could not be trusted (the load-bearing fix)

`START SERVING` reported success on a port it did not own. Root cause, and it is
not a race: Python's `http.server.HTTPServer` sets `allow_reuse_address = 1`, and
**on Windows `SO_REUSEADDR` permits binding a port another process already
holds.** The bind genuinely succeeded; requests then went to whichever server won.
On the bench that was an unrelated bench-kit HTTP server squatting on 8000, which
is why the operator's deploys fetched the wrong thing. On Linux the identical code
fails loudly, which is why this never showed up in the suite.

Now: `allow_reuse_address = False`, an ordered fallback list
(`MAP_SERVER_FALLBACK_PORTS`), and — because a bind is not a serve — a sentinel
self-check that requires *our* handler to answer before `start()` returns. Failure
raises `MAP_SERVER_NO_PORT` or `MAP_SERVER_HIJACKED` instead of reporting success.
`state()` exposes `map_server_running`, `map_server_port`, `map_server_root` and
`last_server_error`, and the port passed to `install_map` is the one actually
bound.

### 2. One DEPLOY button

`MapDeploy` (`runtime/dev_harness.py`) runs the sequence on a background thread and
publishes which stage it is in. `POST /api/maps/deploy` starts it, `GET
/api/maps/deploy` polls it.

```
validating → starting map server → serving → transferring →
verifying → activating → renderer active
```

`DEPLOY_STAGES` is exported and the UI renders the list **from it**, so the backend
and the page cannot drift.

**`deployed` is set only after `wait_for_map()`** — generation advanced, name and
projection match the request, renderer `ACTIVE`, no dataset error. A verified
transfer shows as `verifying` and nothing more. This is the invariant the whole
phase exists to protect and `test_transfer_verified_is_not_deployed_when_the_engine_never_activates`
pins it.

**Failure keeps its stage.** `{code, message, evidence, stage}`, rendered as
`FAILED AT <STAGE> — CODE: message`. Nothing collapses to "Deploy failed."

Fails closed with `NO_RUNTIME_CONNECTION` when no correlated bridge is connected.
There is no fallback path, and inventing one would be the "pick any RNDIS adapter"
mistake with a map attached.

The old command table survives behind `MANUAL STEPS…` for a root shell when the
bridge is unavailable.

### 3. The aircraft on the map

The engine already decoded MAVLink/CRSF position to draw the moving map; it simply
never published it. `map_status_publish()` now emits `aircraft_{valid,lat,lon,
course_cd,satellites,fix,age_ms,fresh,source}` using a new `kvdeg_()` fixed-point
emitter — seven decimals, integer arithmetic, so the engine keeps its no-printf /
no-libm property under `-nostdlib -ffreestanding`.

The bridge relays it verbatim under `"aircraft"` and **its read buffer went 1 KiB →
4 KiB**: a short read there would not have failed, it would have silently dropped
whichever keys the engine writes last, which is exactly these.

`/api/maps` carries `aircraft`. The AREA panel gained an `AIRCRAFT` button that
centres the package rectangle on it, a one-line fix readout, and a circle marker on
the picker map — drawn in the CoT player layer, never as the draggable package
marker, because it is a position report and not the area centre.

A fix the engine stops calling fresh is shown **hollow and labelled `STALE <age>`**
rather than hidden. A stale position is still an orientation; hiding it leaves the
operator with nothing. The button does not follow the aircraft afterwards — a
package rectangle drifting under the operator would be unusable.

## Evidence

* Host suite: **1399 passed, 9 skipped, 781 subtests**.
* Engine host suite: **17 suites, 0 failures** (ASan/UBSan).
* DOM shim `tests/widget_layout_render_check.cjs`: all checks pass, and it caught a
  real null-safety bug — `m.doc` can exist without the `aircraft` key.
* `sha256sum -c SHA256SUMS.txt`: clean.
* Builds: `ascent_map_engine` `e5215898…`, bridge `271c7859…`.

Two bugs this work found in its own tests, recorded because both would have made a
green suite meaningless:

* `rowid = 1` matched no row in `tiles` (`key INTEGER PRIMARY KEY` means rowid *is*
  the ATAK key, which is large), so the "corrupt a tile" test corrupted nothing and
  the validation stage was never actually exercised.
* `kv()`, `val()` and `notice()` all escape internally; the first draft passed
  `esc()`-ed text into them and double-escaped. Pre-existing callers do this too.

## Hardware acceptance — UNRUN

1. Deploy Wichita from Ascent Control. Expect every stage, ending `renderer active`.
2. Deploy Korea. Expect slot B, generation advanced.
3. Deploy Wichita again. Expect slot A.
4. Occupied port: start `python -m http.server 8000` first, then deploy. Expect a
   fallback port reported, **not** a success on 8000.
5. Wrong hash: corrupt a byte after verify. Expect failure at `verifying`.
6. Unsupported projection: expect `PROJECTION_UNSUPPORTED` at `validating`.
7. Bridge down: expect `NO_RUNTIME_CONNECTION` at `validating`.
8. Aircraft: with the GPS-equipped drone linked, expect a position on the AREA
   panel and a marker on the picker map; pull the link and expect it to go `STALE`
   rather than vanish or freeze silently.
9. Menu regression: open MENU → map hides; close MENU → map returns.

---

# Hardware session 2026-10-04 — five defects found and fixed on the unit

The unit came back on the network. Everything below was found by running the
real path against real hardware; none of it was visible to the host suite.

Root access survived the reboot exactly as `ROOT_ACCESS_VRX_2026-10-03.md`
predicted — the key is on the ubifs rootfs, not in `/tmp`. The private key was
moved out of the session scratchpad to `~/.ssh/ascent_vrx` with an `ssh vrx`
alias, so a temp cleanup cannot cost a serial re-provision.

## D1 — the engine refused to start without a map, which made deploy impossible

`/tmp` is tmpfs, so a freshly booted unit has no map, and `tiles_open()` failing
returned `3` from `main()`. But the deploy path waits for the engine to report
the map drawing — so on a just-rebooted unit, the one that most needs a deploy,
every deploy would have ended in an activation timeout with a dead engine behind
it. The engine now waits for the control file, publishing status throughout.
`last_dataset_error` is deliberately left empty while waiting: "nothing deployed
yet" is not a rejection, and `wait_for_map()` treats a non-empty error as a hard
refusal, so setting one would have failed every first deploy.

## D2 — telemetry came up after the dataset wait

The aircraft position is an orientation aid for choosing what to package, which
the operator does precisely when no map is deployed. Initialising telemetry
after the wait left `aircraft_valid=0` for exactly as long as the position was
most useful. `telemetry_init()` now runs first and the wait loop pumps
`telemetry_poll()`.

## D3 — the first deploy reported failure on a map that was drawing

Observed directly: `renderer=ACTIVE`, correct name, correct projection, 663
frames published — and `wait_for_map()` refused it. `dataset_generation` was
still 0, because the hot-swap path incremented it and the startup/seed path did
not. The counter now increments at the one place every successful open passes
through. **The check in `wait_for_map()` was not weakened** — requiring the
generation to advance is what distinguishes a new map from the old one still
drawing. The engine was wrong, not the check.

## D4 — an unreachable package server stalled the whole bridge for ~2 minutes

`http_fetch()` set `SO_RCVTIMEO`/`SO_SNDTIMEO`, **which do not apply to
`connect()`**. A dead host left it in the kernel's full SYN retry, and since the
bridge serves one client at a time it answered nothing for the duration. On the
bench this looked like a hung bridge; it was waiting on a dead host. Now a
non-blocking connect bounded by `poll()` at `FETCH_CONNECT_MS` 5000, reported as
`CONNECT_TIMED_OUT`. Measured after the fix: refusal in 5.0 s, and the next
`get_map_status` answered in 0.00 s.

## D5 — `srid` is an INTEGER in some packages

`ATAK_metadata` is an untyped key/value table. The Korea fixture stores `srid`
as an integer; `package_projection()` called `.strip()` on it and raised
`AttributeError`, which would have reached the operator as a raw Python
traceback instead of a deploy result. Coerced with `str()`.

Also: `install_map` ran on the adapter's 4 s default, which is sized for a
status read. It blocks for the entire device-side fetch and hash, so a large
package would have been reported as failed while succeeding. It now uses
`INSTALL_TIMEOUT` 600 s.

## What was measured on hardware

| Check | Result |
|---|---|
| First deploy onto an idle engine | Wichita, 2,985,984 B, 0.1 s, slot A, **gen 1, ACTIVE** |
| Second deploy | Wichita again → **slot B, gen 2** |
| Third | Charleston → **slot A, gen 3** |
| Fourth | Korea → **slot B, gen 4** |
| Wrong SHA-256 | refused, `nothing was installed` |
| Unsupported projection | refused host-side before the wire |
| Server not listening | `CONNECT_TIMED_OUT` in 5.0 s; bridge responsive in 0.00 s after |
| `../../etc/passwd`, `/etc/shadow`, `a;reboot`, `x$(reboot)`, `..%2f..%2fetc` | all refused instantly, "bare .sqlite filename, no path" |
| Occupied port, **on real Windows** | old code bound a port another process held; new code refused it (WSAEADDRINUSE 10048) and fell back to 8012 |
| Shim | `attached=1`, `map_hidden=0`, 6565 blits, **0 torn, 0 SIGBUS** |

A/B alternation is correct and never writes the slot the engine has open.

## Still unverified, and why

* **Visual confirmation of the map on screen.** The shim counters are strong
  evidence (attached, blitting, zero torn frames) but they are not a photograph.
  RTSP capture decoded to garbage this session and there is no `/dev/fb0` — the
  display is DRM, not fbdev — so there is no remote view. One glance settles it.
* **The menu regression.** Needs a physical button press. `menu_hides` and
  `menu_shows` are both 0, i.e. untested, not failed.
* **The aircraft position with a live fix.** The tap is loaded and both rings
  exist, but `ttyS2` TX and RX were both **idle** over a 5 s window — no CRSF
  bytes at all — so `aircraft_valid` stayed 0. The plumbing is proven end to end
  (engine → bridge → adapter, pinned by six tests against the real binary); what
  is unproven is that this airframe's telemetry reaches `ttyS2`. Worth trying
  `ASCENT_CRSF_RING=rx`, and worth checking whether this aircraft sends MAVLink
  to UDP 14550 instead, which the engine also binds.
* **The Deploy button itself**, clicked in Ascent Control. The backend path it
  calls is now hardware-proven; the click is not.
