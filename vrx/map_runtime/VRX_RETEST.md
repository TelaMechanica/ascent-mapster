# VRX retest

## Gate 3 — menu behaviour (Phase2C, 2026-09-30)

**Shim only.** Engine `78cc0b32…` and tap `35b27ea2…` are byte-identical to the
hardware-tested set and must NOT be re-transferred. New shim:
`bf948c2b59d60616c358740567df828a08cc4d045935169ee7e28f186ef9b765`.

Phase2B's `map_hides=0` was an instrument fault, not a behaviour fault:
`activeWindow()` cannot see a `QMenu`, because a Qt popup never becomes the
active window. Detection now uses `QApplication::activePopupWidget()` and
`activeModalWidget()`. Two of the old lookups (`move(int,int)`,
`geometry()`) named **inline** Qt functions that have never existed as symbols.

Full analysis, counters, acceptance table and rollback:
**`PHASE2C_MENU_DETECTION.md`**. Read the `menu_detection_mechanism=` line first.

---

## Gate 2 — the display (2026-09-18)

**Gate 1 passed on hardware.** The engine starts, the Qt gate passes, SQLite
exposes z12–z15, zoom commits, and the published pixels genuinely differ per
zoom level (two distinct pixel-only SHA-256s captured). That part is settled
and is **not** retested here.

What failed is the display: every shim counter advanced and the screen stayed
frozen on the first map. Cause and fix: `SHIM_DISPLAY_FIX.md`.

**The engine binary is unchanged** —
`78cc0b3248cf22be23b0d79ff5b9ea7154fca2d6febd1b1a401d506d869e805a`. Only the
shim was rebuilt. Do not re-transfer the engine unless its hash does not match
what is already on the unit.

### Gate 2 steps

1. **Transfer the shim, verify the hash.**
   ```sh
   sha256sum /tmp/ascent/libascent_frame_overlay.so   # must match bin/
   ```
2. **Start the engine, then GlassesUI with the shim.** Same as before.
3. **Change zoom and watch the screen.**
   ```sh
   echo 12 > /tmp/ascent_map_zoom ; sleep 4
   echo 15 > /tmp/ascent_map_zoom ; sleep 4
   ```
   * **PASS** — the map visibly redraws and the **scale bar changes** (200 m at
     z15 will not still read 200 m at z12).
   * **FAIL** — still frozen. Capture the STAT block and stop.
4. **Read the new counters.**
   ```sh
   grep -E "surf_|present_skipped|map_hide|map_show|blits" /tmp/ascent_frame_overlay.log
   ```

   | Field | PASS | A bad value means |
   |---|---|---|
   | `surf_writes=` | climbing, ≈ `blits` | zero → nothing is reaching the image |
   | `surf_acquires=` | equal to `surf_writes` + `surf_acq_fail` | one acquire per frame is the whole fix |
   | `surf_rebinds=` | **any value is fine** | non-zero proves Qt *was* handing back a different buffer — i.e. the old cached pointer really was stale |
   | `surf_acq_fail=` | **0** | non-zero → `QImage::bits()` returned NULL; report it |
   | `present_skipped=` | **0** | non-zero → frames were correctly *not* presented after a failed acquire |

   `surf_rebinds` is the direct measurement of the defect. If it is large, the
   cached-pointer build could never have worked.

5. **Open a stock menu / settings dialog.**
   * **PASS** — the stock UI is **fully visible above** the map, and the map
     returns on exit.
   * Check which mechanism did it:
     ```sh
     grep -E "hide resolved|hide NOT resolved|map hidden|map restored|map_hides" \
          /tmp/ascent_frame_overlay.log
     ```
     * `map_hides` climbing → the map is yielding to a separate dialog window.
     * `map_hides=0` but the menu is still on top → the removal of the periodic
       re-raise was sufficient. **Also a PASS.**
     * Menu still behind the map → **FAIL**; report whether `hide` resolved.
6. **Confirm nothing regressed:** `ovl_builds=1`, `sigbus=0`,
   `torn_giveups=0`, `posts_dropped=0`, and a producer kill/restart still
   leaves GlassesUI alive and shows `MAP STALE`.

---

# Gate 1 — engine only (2026-09-17, PASSED on hardware)

Retained for reference. Corrective build for the `ENGINE FAIL Qt symbols`
regression.

**Run only what is on this page.** Do not load the GlassesUI shim, do not set
up the UART tap, do not test flicker, do not test paging. Those come after this
gate passes and are covered by `VRX_FLICKER_BENCH_PLAN.md`.

The whole question here is: **does the engine start and publish frames.**

---

## What changed, in one paragraph

The engine's startup gate named **eight** Qt symbols in one `if`, and logged one
message if any were NULL — so the failure said nothing about which. Five of the
eight are dlsym'd by the prior engine `aca01d4b`, which **ran on this device**
through the identical `dlopen`/`dlsym` path. The other three
(`QImage::width/height/bytesPerLine`, all const-qualified) were added by the
Phase 1 corrective pass for red-team F-SQL-3 and had never been resolved on any
device.

Those three are now **gone**. The engine asks for a strict **subset** of what
`aca01d4b` asked for, and gets tile dimensions from the tile's own JPEG/PNG
header instead. Each of the remaining five also has its **own** failure
message now, so if the premise is wrong this run will say exactly which symbol
is missing. Nothing else about the render path changed.

> Whether those three are genuinely absent from the device's Qt is **not**
> established — the on-target symbol dumps that suggested it have since been
> found unreliable. It does not affect the correction. See
> `QT_SYMBOL_SURFACE.md` §2.

---

## Step 0 — before you go to the bench

```sh
sha256sum -c SHA256_MANIFEST.txt     # must be clean
./BUILD_ALL.sh                       # must print BUILD OK
./RUN_TESTS.sh                       # must print RESULT: PASS
```

`BUILD_ALL.sh` now fails the build if any artifact asks for a const-qualified
`QImage` accessor again, and pins the engine's `QImage` set to exactly the
proven five. If that check is not in its output, you are not holding this
build.

---

## Step 1 — transfer and verify

```sh
# on the host
sha256sum bin/ascent_map_engine

# on the VRX, after transfer
sha256sum /tmp/ascent/ascent_map_engine
```

**The two must match exactly.** If they do not, stop — everything below is
meaningless against a different binary.

---

## Step 2 — launch the engine ONLY

Nothing else. No `LD_PRELOAD`, no shim, no tap.

```sh
mkdir -p /tmp/ascent
cp <your tileset> /tmp/map.sqlite        # the real ATAK/OSMdroid store
: > /tmp/ascent_map_engine.log
/tmp/ascent/ascent_map_engine &
echo "pid $!"
```

---

## Step 3 — confirm it is still alive

Wait 30 seconds, then:

```sh
pidof ascent_map_engine        # must print a pid
```

* **PASS** — the process is alive after 30 s.
* **FAIL** — it exited. Go straight to step 4 and read the log; do not retry.

---

## Step 4 — read the log

```sh
cat /tmp/ascent_map_engine.log
```

### What a PASS looks like

```
ENGINE start (phase2 build)
ENGINE Qt image symbols resolved (5, proven set)
ENGINE tile zoom levels found: N
ENGINE min_zoom=...
ENGINE max_zoom=...
ENGINE tile cache slots=48
ENGINE tile cache KiB=12288
ENGINE render cadence Hz=10
ENGINE frame published by rename
```

The line that settles the regression is:

> `ENGINE Qt image symbols resolved (5, proven set)`

### What each failure means now

The old message was a single undifferentiated `ENGINE FAIL Qt symbols`. It now
names the symbol, so a future ABI problem says which one.

| Log line | Meaning | Do |
|---|---|---|
| `ENGINE FAIL dlopen Qt` | `libQt5Core.so.5` / `libQt5Gui.so.5` not loadable | check the paths exist on target |
| `ENGINE FAIL Qt symbol QImage::...` | one of the **proven five** is missing | **stop and report which** — this would contradict the hardware-proven POC and needs investigating, not patching |
| `ENGINE FAIL open map.sqlite` | `/tmp/map.sqlite` absent or unreadable | put the tileset there |
| `ENGINE FAIL sqlite header/tiles root` | not a readable ATAK/OSMdroid database | check the file |
| `ENGINE WARN no tile zoom levels found` | opens, but the probe found no tiles | **not fatal** — the engine keeps running and the map shows `NO MAP DATA HERE`. Report `min_zoom`/`max_zoom` and the tileset's real levels |
| `ENGINE FAIL tile cache alloc` | 12 MiB allocation failed | report free memory |
| `ENGINE FAIL frame publish` | could not create `/tmp/ascent_map_frame.bin` | check tmpfs space |

---

## Step 5 — confirm frame publication

```sh
ls -l /tmp/ascent_map_frame.bin
```

* **PASS** — the file exists and is **2 448 120 bytes** exactly.
* **FAIL** — absent, or a different size.

Then confirm it is *advancing*, not just present:

```sh
md5sum /tmp/ascent_map_frame.bin; sleep 2; md5sum /tmp/ascent_map_frame.bin
```

* **PASS** — the two digests differ. The engine is rendering and publishing.
* **INCONCLUSIVE** — identical. With no telemetry the picture is static, so
  this can legitimately happen; the `STAT map_frames=` counter below is the
  better signal.

---

## Step 6 — the tile STAT block

Wait until 30 s of runtime have elapsed, then:

```sh
grep STAT /tmp/ascent_map_engine.log
```

The fields that matter for this gate:

| Field | PASS | What a bad value means |
|---|---|---|
| `map_frames=` | climbing | zero → the render cadence is not firing |
| `map_zmin=` / `map_zmax=` | plausible for your tileset | both 0 → zoom discovery found nothing |
| `tile_loads=` | > 0 | zero with a real tileset → nothing is being decoded |
| `tile_hits=` | climbing after the first frames | zero → the cache is not retaining anything |
| `tile_decodefail=` | **0** | non-zero → Qt refused tiles; see the two below |
| **`tile_hdr_unknown=`** | **0** | **non-zero → the store holds a container that is not JPEG or PNG.** Report the first 16 bytes of one tile blob |
| **`tile_hdr_reject=`** | **0** | non-zero → tiles are larger than 256×256; report their real size |
| `us_prepare_max=` | record it | this is the first real measurement of JPEG decode on RK3568 |
| `us_render_max=` | record it | |

`tile_hdr_unknown` and `tile_hdr_reject` are new in this build. They exist
precisely because the dimension source moved from Qt to our own header parse:
if that parse disagrees with the real tileset, these say so immediately instead
of the map silently going blank.

---

## Gate

**All of steps 3, 4 and 5 must PASS before anything else is attempted.**

If they do, the regression is closed and the next session is
`VRX_FLICKER_BENCH_PLAN.md`, starting at its step **L**.

If step 4 reports `ENGINE FAIL Qt symbol QImage::<one of the five>`, **do not
work around it.** That symbol is part of the hardware-proven set; its absence
would mean the Qt on this unit differs from the one the POC ran against, and
that needs to be understood before any further change.

---

## Please capture and return

```sh
cp /tmp/ascent_map_engine.log /tmp/engine_retest_$(date +%Y%m%d_%H%M).log
sha256sum /tmp/ascent/ascent_map_engine
ls -l /tmp/ascent_map_frame.bin
grep STAT /tmp/ascent_map_engine.log | tail -40
```

### The one extra thing worth running — it needs no binutils

An independent review found on-target `nm`/`readelf`/`objdump` returning
**nothing for any QImage symbol**, including the five that the prior engine
demonstrably resolved. So symbol-table dumps are not a reliable instrument here
and the earlier suggestion to use them is withdrawn.

The definitive test uses an artifact you already have. Run the **prior
hardware-proven engine** and read its log:

```sh
# ascent_map_engine_crsf_waypoints
# sha256 aca01d4b4c680d6fc3ff340c9c37ed4486f07c101d48280b131ae3cb66d3a98b
/tmp/ascent/ascent_map_engine_crsf_waypoints &
sleep 5; kill %1
grep "Qt image symbols" /tmp/ascent_map_engine.log
```

It dlopens the same two libraries with the same flags and dlsyms a **superset**
of Phase 2A's five.

| It logs | Meaning |
|---|---|
| `ENGINE Qt image symbols PASS` | the five resolve on this device today. Phase 2A's premise holds, and the three Phase 1 accessors were the cause |
| `ENGINE FAIL Qt symbols` | **something about this unit changed since `aca01d4b` ran.** Stop. Do not patch around it — report it, because it invalidates an inherited hardware-proven fact |

It writes only `/tmp` files and does not touch the UART or GlassesUI.

If you would still like a symbol dump, use absolute paths and keep stderr —
the earlier command had neither:

```sh
command -v nm readelf objdump
readlink -f /usr/lib/libQt5Gui.so.5
nm -D /usr/lib/libQt5Gui.so.5 2>&1 | wc -l       # 0 or an error => tooling, not Qt
nm -D /usr/lib/libQt5Gui.so.5 2>&1 | grep -c QImage
```

---

## Also corrected in this build, unrelated to the gate

Documentation said the Ascent VRX Max serial port runs at **460800**. Live stock evidence
shows `ar_ldy_gnd` opening `/dev/ttyS2` at **420000** — the standard ELRS/CRSF
rate. `PROVEN_STATE.md`, `IPC_CONTRACT.md`, `REDTEAM_FINDINGS_RESOLUTION.md`
and `src/ascent_ring.h` now say 420000, with the ring-headroom figures
recomputed (256 KiB is ~6.2 s at 420000, up from ~5.7 s at the wrongly-recorded
rate).

**No code changed.** The mirror tap never sets a baud rate — it does not open
the UART at all — and the ring is sized in bytes. The archived review document
`docs/ASCENT_MAP_REDTEAM_2026-09-15.md` still contains the old figure and has
deliberately **not** been edited: it is a record of what was said at the time.
