# Bench test plan

Ordered, each step naming what it settles and what to do if it fails. Steps are
written so that **nothing that can affect flight happens before the thing that
can affect flight has been observed**.

**Keep the aircraft unarmed and props off for every step in this document.**

## Ground rules

* `app_monitor.sh` supervises both `GlassesUI` and `ar_ldy_gnd`. The procedure
  below stops it for manual control. **A crash with the monitor stopped is
  permanent until you restore it.** Keep the recovery command on the clipboard:

  ```sh
  /ar8030soc/GlassesUI -t 485 -v 34 -w 160 -s 1 2>&1 | /ar8030soc/wireless/wifi_arbiter.sh >/tmp/glassesui_recovery.log 2>&1 &
  /ar8030soc/ar_ldy_gnd --board_type 485 --board_ver 34 --rf_board 160 --subtype 1 >/tmp/ar_ldy_gnd_stock.log 2>&1 &
  /ar8030soc/app_monitor.sh 485 34 160 1 >/tmp/app_monitor.log 2>&1 &
  ```
* Transfer and verify every artifact by hash before running it:
  ```sh
  wget -O /tmp/<f> http://<host>:8000/<f> && sha256sum /tmp/<f>
  ```
  Compare against `SHA256_MANIFEST.txt`.
* Truncate the logs between steps so each step's evidence stands alone:
  ```sh
  : > /tmp/ascent_map_engine.log ; : > /tmp/ascent_frame_overlay.log
  ```

---

## B0 — Baseline, before anything is loaded

Record the stock state so later comparisons mean something.

```sh
pidof GlassesUI ar_ldy_gnd app_monitor.sh
df -h /tmp
cat /proc/meminfo | head -3
ls -l /dev/ttyS2
```

**Record:** free tmpfs (need ≈ 3.0 MB headroom for the ring and frame files),
free RAM, the three PIDs.

---

## B1 — Engine alone. Does any of it run?

Nothing is injected into a stock process in this step, so the blast radius is
one new process.

```sh
# engine only; GlassesUI and ar_ldy_gnd untouched
rm -f /tmp/ascent_map_engine.log
/tmp/ascent_map_engine >/tmp/engine_console.log 2>&1 &
sleep 4
pidof ascent_map_engine
cat /tmp/ascent_map_engine.log
ls -l /tmp/ascent_map_frame.bin
```

**Expect**
```
ENGINE start (corrective build)
ENGINE Qt image symbols resolved
ENGINE tiles decoded: 24
ENGINE CRSF ring: TX
ENGINE CRSF ttyS2 ring not present yet        <-- expected; the tap is not loaded
ENGINE MAVLink UDP 14550 bound
ENGINE CRSF bench UDP 14551 bound
ENGINE CoT UDP 4242 bound
ENGINE frame published by rename
```
and `/tmp/ascent_map_frame.bin` exactly **2 448 120 bytes**.

**Settles:** items 1, 2, 3 and 12 in `PROVEN_STATE.md`.

**If `ENGINE FAIL Qt symbols`:** the three newly required accessors
(`QImage::width/height/bytesPerLine`) did not resolve on this Qt build. That is
the F-SQL-3 fix's only new dependency. Report the exact line; the fallback is to
restore the 256×256 assumption behind a flag.

**If `ENGINE FAIL sqlite header/tiles root` or `tiles decoded: <8`:** the new
bounds checks are rejecting a real database. Capture `STAT sql_malformed=` from
the 30-second stats line — a non-zero value names the check that is firing.

---

## B2 — Mirror tap. Which address, which direction?

This is the step that settles the two assumptions this build could not verify
from the supplied material. **Do it before anything depends on CRSF.**

```sh
MON=$(pidof app_monitor.sh); [ -n "$MON" ] && kill $MON
kill $(pidof ar_ldy_gnd)
rm -f /tmp/ascent_ttyS2_*.ring
LD_PRELOAD=/tmp/libascent_uart_mirror_tap.so \
  /ar8030soc/ar_ldy_gnd --board_type 485 --board_ver 34 --rf_board 160 --subtype 1 \
  >/tmp/tap_console.log 2>&1 &
sleep 5
pidof ar_ldy_gnd            # MUST be alive
cat /tmp/tap_console.log
ls -l /tmp/ascent_ttyS2_tx.ring /tmp/ascent_ttyS2_rx.ring
```

**Expect** `ar_ldy_gnd` alive, both ring files **262 272 bytes each and not
growing**, and:
```
ASCENT UART TAP v2 - mirror only, ring IPC, no UART ownership
ASCENT UART TAP target /dev/ttyS2 acquired
```

**Confirm the stock link still works.** Check video, OSD and RC as you normally
would. Any degradation here means the tap is interfering and it must come out.

Now, with the CRSF airframe connected, restart the engine and read the counters:

```sh
kill $(pidof ascent_map_engine); : > /tmp/ascent_map_engine.log
/tmp/ascent_map_engine >/tmp/engine_console.log 2>&1 &
sleep 35
grep STAT /tmp/ascent_map_engine.log
```

**Read these four lines:**

| Line | Meaning | Action |
|---|---|---|
| `STAT ring_bytes=` **0** | the tap is not mirroring, or the wrong direction | try `ASCENT_CRSF_RING=rx`; if still 0, `ar_ldy_gnd` may use `writev`/`readv` (item 6) |
| `STAT ring_bytes=` large, `STAT crsf_gps=` **0**, `STAT crsf_addrrej=` **large** | **the address filter is rejecting everything** | read `STAT crsf_addrlast=` — that decimal value is the real address byte. Either add it to `a_crsf_addr_known()` or set `ASCENT_CRSF_ADDR_ANY=1` |
| `STAT crsf_gps=` climbing | **working** | record the rate |
| `STAT crsf_crcerr=` climbing fast | genuine line errors, or a wrong frame layout | capture a raw sample (below) |

**Capture a real sample for the corpus** — this is the missing artefact the
whole review kept running into:
```sh
ASCENT_TAP_CAPTURE=1 <relaunch ar_ldy_gnd as above>
sleep 20
ls -l /tmp/ascent_ttyS2_tx.*.bin
cat /tmp/ascent_ttyS2_tx.*.bin > /dev/tcp/<HOST_IP>/5556
```
Add it to `test_corpus/` labelled **REAL CAPTURE** with the date and conditions.

**Settles:** items 4, 5, 6.

---

## B3 — CoT, without touching GlassesUI

The engine is still standalone.

```sh
# from the laptop
printf '%s' '<event version="2.0" uid="ALPHA-2" type="a-f-G-U-C" time="2026-09-15T10:00:00Z" stale="2026-09-15T10:05:00Z"><point lat="38.0341" lon="128.5391"/><detail><contact callsign="ALPHA-2"/></detail></event>' \
  | nc -u -w1 192.168.3.102 4242
```
then
```sh
grep 'STAT cot_' /tmp/ascent_map_engine.log
```
**Expect** `cot_accepted` = 1, `cot_malformed` = 0.

Repeat with a real ATAK or WinTAK client if one is available — that is the
point of the step, and item 15 is not settled by synthetic CoT.

Then check expiry: stop sending and confirm the object disappears after its
stale interval (5 minutes by default when the sender gives no `stale`).

**Settles:** item 15, and the P1-2 expiry fix on hardware.

---

## B4 — MAVLink, and the CRC_EXTRA question

```sh
# point a real GCS at the VRX, or replay a recorded stream to UDP 14550
grep 'STAT mav_' /tmp/ascent_map_engine.log
```

| Observation | Meaning |
|---|---|
| `mav_crcok` climbing, `mav_crcfail` ≈ 0 | the CRC_EXTRA table matches this dialect |
| `mav_crcok` 0, `mav_crcfail` climbing | **wrong CRC_EXTRA for the messages being sent.** Fails closed, so nothing is mis-parsed. Report which message ids; the per-message counters are in `crc_fail_by_msg[]` |
| both 0, `mav_unknown` climbing | traffic is arriving but only of message types this build does not decode |

Then trigger a mission download from the GCS and confirm the items appear and
that a second download **replaces** rather than accumulates
(`STAT obj_mission=` should return to the new count, not sum).

**Settles:** items 7 and 16.

---

## B5 — The shim. First contact with GlassesUI.

This is the first step that can affect the pilot-facing display. The engine must
already be running and publishing (B1).

```sh
MON=$(pidof app_monitor.sh); [ -n "$MON" ] && kill $MON
kill $(pidof GlassesUI)
rm -f /tmp/ascent_frame_overlay.log
export QT_QPA_PLATFORM=linuxfb:size=1920x1080
export QT_QPA_FB_CUSTOM=1
LD_PRELOAD=/tmp/libascent_frame_overlay.so \
  /ar8030soc/GlassesUI -t 485 -v 34 -w 160 -s 1 2>&1 \
  | /ar8030soc/wireless/wifi_arbiter.sh >/tmp/glassesui_overlay.log 2>&1 &
sleep 6
pidof GlassesUI
cat /tmp/ascent_frame_overlay.log
```

**Expect**
```
SHIM constructor (corrective build)
SHIM thread start (corrective build)
SHIM Qt symbols resolved
SHIM loop 10Hz, permanent re-attach
SHIM attached to a map frame
SHIM overlay (re)built on the current active window
```

**Look at the screen and judge:**
* map visible, aircraft centred, terrain moving;
* stock video still running;
* stock MSP OSD still running;
* symbol shapes legible at this size — friendly rectangle vs neutral square are
  close, and colour is what separates them (item 13);
* the heading arrow reads correctly against the terrain (item 14) — it is now
  drawn in map-pixel space, so at 38 N a 45° track is drawn at about 51.8°.
  That is deliberate and correct for a plate-carrée map; confirm it does not
  look wrong to a pilot.

**Settles:** items 13, 14.

---

## B6 — Cost

With everything running:
```sh
top -b -n 3 | grep -E 'ascent_map_engine|GlassesUI|ar_ldy_gnd'
cat /proc/$(pidof ascent_map_engine)/status | grep -E 'VmRSS|Threads'
df -h /tmp
```
**Record** engine CPU %, engine RSS, GlassesUI RSS delta versus B0, tmpfs used.

Expected order of magnitude from the host soak: the engine's own data is ~9 MB
plus Qt; the shim adds ~0.8 MB of scratch plus Qt's pixmap. If the engine is
using more than a few percent of a core at 20 Hz, reduce `TICK_MS` and re-measure.

**Settles:** items 11, 17.

---

## B7 — The P0 lifecycle tests. **This is the important step.**

These are the two defects that caused this whole pass, and the ones no host test
can fully settle.

### B7a — Engine restart with GlassesUI live

This is the exact action that broke the previous build.

```sh
# with the map visibly running:
kill $(pidof ascent_map_engine)
sleep 2
# the map should now show a MAP STALE banner, NOT a frozen live-looking map
/tmp/ascent_map_engine >/tmp/engine_console.log 2>&1 &
sleep 2
grep 'SHIM' /tmp/ascent_frame_overlay.log | tail -5
pidof GlassesUI        # MUST still be alive
```
**Expect:** GlassesUI alive throughout; the map shows `MAP STALE` while the
engine is down; `SHIM producer replaced; re-attaching` appears; the map resumes.

**Repeat at least 20 times.** The pre-fix failure was probabilistic.

### B7b — Restart including the `rm` that used to orphan the inode

```sh
kill $(pidof ascent_map_engine)
rm -f /tmp/ascent_map_frame.bin          # the old documented procedure
/tmp/ascent_map_engine >/dev/null 2>&1 &
sleep 2
pidof GlassesUI
```
**Expect:** the map follows the new engine. The pre-fix build froze here
permanently and silently.

### B7c — Engine SIGKILL, left dead

```sh
kill -9 $(pidof ascent_map_engine)
sleep 10
pidof GlassesUI
```
**Expect:** GlassesUI alive, map frozen on the last frame **with the STALE
banner**. This is the containment property, now covering the case the original
SIGKILL test also covered plus the banner that was missing.

### B7d — Window destruction (**the P0-2 fix**)

Item 8 in `PROVEN_STATE.md` is settled only here.

With the map running, **open and close every stock menu, dialog and settings
screen you can reach**, repeatedly, for several minutes.

**Expect:** GlassesUI stays alive. Watch for
`SHIM overlay (re)built on the current active window` in the log each time the
active window changes — that line appearing is the fix working.

**If GlassesUI dies here, stop.** That is the use-after-free and the fix is
insufficient.

Also note the known bounded trade-off: one `QLabel` is leaked per window change.
Over a long menu-heavy session watch GlassesUI's RSS. A few hundred bytes per
change is expected; anything faster needs investigation.

### B7e — Shim with no engine at all

```sh
kill $(pidof ascent_map_engine)
kill $(pidof GlassesUI)
# relaunch GlassesUI with the shim, engine NOT running
```
**Expect:** GlassesUI starts normally and shows `MAP ENGINE NOT RUNNING`.
Then start the engine and confirm the map appears **without restarting
GlassesUI** — this is the permanent-attach fix (F-SHIM-4).

**Settles:** items 8, 9, 10.

---

## B8 — Soak

Leave everything running for at least two hours with telemetry flowing.

```sh
watch -n 300 'grep STAT /tmp/ascent_map_engine.log | tail -20; \
              ls -l /tmp/ascent_*.ring /tmp/ascent_map_frame.bin /tmp/ascent_*.log; \
              df -h /tmp'
```

**Expect:** ring and frame files never change size; `obj_ext` bounded at or
below 64; `obj_expired` climbing steadily (expiry working); `ring_laps` near
zero; no growth in engine RSS; GlassesUI alive.

**Watch the log sizes.** They are not rotated in this build
(`RESOURCE_LIMITS.md`), roughly 35 kB/hour from the engine.

---

## Restore

```sh
kill $(pidof ascent_map_engine) 2>/dev/null
kill $(pidof GlassesUI) $(pidof ar_ldy_gnd)
/ar8030soc/GlassesUI -t 485 -v 34 -w 160 -s 1 2>&1 | /ar8030soc/wireless/wifi_arbiter.sh >/tmp/glassesui_recovery.log 2>&1 &
/ar8030soc/ar_ldy_gnd --board_type 485 --board_ver 34 --rf_board 160 --subtype 1 >/tmp/ar_ldy_gnd_stock.log 2>&1 &
/ar8030soc/app_monitor.sh 485 34 160 1 >/tmp/app_monitor.log 2>&1 &
pidof app_monitor.sh
rm -f /tmp/ascent_*.ring /tmp/ascent_map_frame.bin
```

Nothing in this package writes outside `/tmp`, touches `/factory`, or persists
across a power cycle. Removing the files above and restoring the monitor returns
the unit to stock.

---

## Deferred — not in this package, still required before flight

1. **Tile paging** (P1-6). The map covers a fixed ~2.9 × 2.4 km window. Outside
   it you now get `NO MAP DATA HERE` instead of a silent dark field, but the map
   is still unusable outside that box. **This is a flight blocker.**
2. Log rotation.
3. Label collision avoidance.
4. Active MAVLink mission sync — spec only.
5. KMZ overlay import — spec only.
6. A real captured CRSF sample in the corpus (produced by step B2).
