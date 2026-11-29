# Independent red-team review — Ascent moving-map package

**Reviewer:** Claude Opus 5, independent pass, 2026-09-15
**Subject:** `ASCENT_MAP_CLAUDE_REDTEAM_2026-09-15.zip`
`sha256 13ec0e3b30ff8ce3745cb6358139dfaf05d7983636e2e6bedff16b81e85f7101` (185,110 bytes)

Every claim below was re-derived from the archive's own source, binaries and
disassembly. No builder-side PASS statement, filename or prior conclusion was
taken as evidence. Where a finding is marked **PROVEN (executed)** the parser was
lifted verbatim from the supplied source, compiled, and run against crafted input;
the harness output is quoted.

---

## 0. Verdict

| Question | Answer |
|---|---|
| Safe to continue bench testing? | **Yes, with three preconditions** — see §9. |
| Safe to proceed to flight testing? | **No.** Seven P0/P1 items, one of which can kill the pilot-facing video/OSD surface. |
| Can any of this disturb stock `ar_ldy_gnd`, RF or baseband? | **RF/baseband: no — proven at binary level.** `ar_ldy_gnd`: **yes, three narrow paths** (P0-2 is not one of them; F-TAP-1/3/5 are). |
| Can any of this disturb GlassesUI? | **Yes — two independent crash paths, both PROVEN.** This is the dominant risk in the package. |
| Retain the split-engine architecture? | **Yes, unreservedly.** It is the single best decision here. Its *implementation* has a defect (P0-1); the architecture does not. |
| Retain the non-consuming UART mirror? | **Yes, unreservedly.** The non-ownership claim is true and verifiable in the binary. The *tap's bookkeeping* needs three fixes. |

Nothing in this package should be redesigned. The proven architecture is sound and
the parts that are right are right for good reasons. Everything below is a defect
inside that architecture, not an argument against it.

---

## 1. Package integrity and source/binary correspondence

### 1.1 Hashes

All 18 entries in `SHA256_MANIFEST.txt` **verify exactly**. Both inner ZIPs verify
and unpack cleanly. `PACKAGE_CONTENTS.md` sizes all match.

### 1.2 ELF metadata (independently read, not taken from notes)

| Artifact | SHA-256 | Type | Arch | Notes |
|---|---|---|---|---|
| `ascent_map_engine_cot_symbols` | `00ca4f64…3201d9` | ELF64 PIE exec | AArch64 | `libc.so.6`, interp `/lib/ld-linux-aarch64.so.1`, **not stripped**, entry `0x15c18` |
| `ascent_map_engine_crsf_waypoints` | `aca01d4b…6d3a98b` | ELF64 PIE exec | AArch64 | as above **plus `RUNPATH=/lib:/usr/lib`** |
| `libascent_frame_overlay.so` | `04b30343…24ce9b6` | ELF64 shared | AArch64 | no `DT_NEEDED`; resolves against host namespace |
| `libascent_uart_mirror_tap.so` | `52fe2593…3c46df8` | ELF64 shared | AArch64 | no `DT_NEEDED`; exports `read`/`write` GLOBAL |

Both engines use a hand-rolled `_start` (16 bytes) that calls `main` and `_exit`
directly — `__libc_start_main` is never invoked. See F-MISC-1.

### 1.3 Correspondence — determined, not assumed

`DWP` is a 10-element array whose element size is a fingerprint of `struct dyn_wp`.
Compiling each candidate source and comparing against the shipped `.bss` symbol:

```
source                                        sizeof(DWP)   glyph table
z1/ascent_map_engine_crsf_waypoints.c  (141L)      720          absent
…_crsf_waypoints_pre_symbols.c         (187L)      720        present (280 B)
z2/ascent_map_engine_cot_symbols.c     (230L)     1600        present (280 B)

shipped ascent_map_engine_crsf_waypoints            720          ABSENT
shipped ascent_map_engine_cot_symbols              1600      present (glyph5x7.G, 280 B)
```

**Conclusions:**

1. `ascent_map_engine_cot_symbols` ↔ `ascent_map_engine_cot_symbols.c`
   (= top-level `ascent_map_engine_crsf_waypoints.c`, `d3cb90ec…`). **Corresponds.**
2. `ascent_map_engine_crsf_waypoints` ↔ **`z1/ascent_map_engine_crsf_waypoints.c`
   (`e6c810bc…`) — a file that exists only inside the inner ZIP and is NOT listed in
   `SHA256_MANIFEST.txt`.**
3. **The top-level file named `ascent_map_engine_crsf_waypoints.c` is not the source
   of the binary named `ascent_map_engine_crsf_waypoints`.** It is the CoT-symbols
   source under a stale name. The manifest hashes are all correct; the *names* imply
   a correspondence that does not exist.
4. **`ascent_map_engine_crsf_waypoints_pre_symbols.c` corresponds to no shipped
   binary.** It is an unbuilt intermediate (labels, no symbology).

### 1.4 Semantic verification against the shipped binary

Rebuild is **not byte-reproducible** — no build command, compiler version or flags
are recorded anywhere in the package, and the two engine binaries were not even
linked the same way (one carries `RUNPATH`, the other does not). Correspondence was
therefore established by disassembly:

| Claim | Evidence in `ascent_map_engine_cot_symbols` |
|---|---|
| CRC8 poly `0xD5` | `15e5c: mov w21, #0xffffffd5` feeding 8 unrolled `lsl`/`eor w15,w13,w21`/`csel` steps |
| 1e-7 lat/lon scale | `x22 = 0x416312D000000000` = `1e7` (double), used as divisor |
| `sane_ll` ±180 bound | `x23 = 0x4066800000000000` = `180.0` |
| UDP 14550 / 14551 / 4242 | byte-swapped port immediates `0xd638`, `0xd738`, `0x9210` present once each |
| MAVLink msg 24 / 33 / 73 / 39 | `cmp w,#0x18` `#0x21` `#0x49` `#0x27` |
| CoT datagram bound `n>4094` | `12ee8: cmn w8, #0xffe` |
| Frame file opened `O_RDWR\|O_CREAT\|O_TRUNC` | `12ae8: mov w1, #0x242` immediately before `bl ftruncate@plt` |
| CoT symbology present only in the newer build | `#0xa8ff` / `#0xd060` (friendly-blue, neutral-green halves) ×2 in `cot_symbols`, ×0 in `crsf_waypoints` |

**Verdict: no unexplained binary/source mismatch.** The shipped binaries do what the
shipped source says. But reproducibility is unproven, and §1.3(3) is a live trap for
the next person who edits "the" `crsf_waypoints.c`.

### 1.5 Binaries referenced as "proven" that are **not in this package**

`ascent_map_engine` `b063d09d…` (split-engine POC), `ascent_map_engine_livepos`
`1a44805d…`, `libascent_tak_sqlite_direct_poc.so` `0472743c…`.

**Neither shipped engine binary has ever been run on hardware.** Every "PROVEN" line
in the POC READMEs and in `…GLASSESUI_UI_RENDERING…` §19 belongs to an *earlier,
absent* binary. `…GLASSESUI_UI_RENDERING…` §19 itself lists crash-isolation under
**IN PROGRESS**, not PROVEN — which contradicts the framing in the review request.
The only crash-isolation test described anywhere is `kill $(pidof ascent_map_engine)`,
a clean SIGKILL that leaves the frame file intact. **That test does not exercise the
path that actually breaks (P0-1).**

---

## 2. P0 — must fix before further bench use

### P0-1 · `F-FRAME-1` · Engine restart silently freezes the map, and can SIGBUS GlassesUI
**Classification: PROVEN (executed).**

**Where:** `ascent_map_engine_cot_symbols.c:229` —
`open(FRAME_PATH, O_RDWR|O_CREAT|O_TRUNC, 0644)` then `ftruncate(fd, FILESZ)`
(confirmed in the binary at `0x12ae8`: `mov w1,#0x242`).
`ascent_frame_overlay_split.c:35` `open_frame()` maps the inode **once, at startup,
and never re-checks it**; `:36` `slot()` blits from that mapping forever.

**Two distinct failure modes, both reproduced by execution:**

*Scenario 1 — the documented procedure.* `ASCENT_SPLIT_ENGINE_POC_README.md` and
`ASCENT_LIVE_POSITION_MAP_POC_README.md` both start the engine with
`rm -f /tmp/ascent_map_frame.bin`. `rm` unlinks the inode; the shim keeps it mapped;
the new engine creates a **different** inode. Harness output:

```
SCENARIO 1 -- documented restart: 'rm -f /tmp/ascent_map_frame.bin' then start new engine
  new engine has published seq=5 with pixel 0x5A
  shim: updated=0  pixel still=0x43  shim seq=3
```

The shim is pinned to the orphaned inode and **displays a frozen frame indefinitely
with no error path**. Because the freshness dot is drawn *inside* the frame
(`:228`, `circle(out,20,20,9,9,sc)`), the staleness indicator is frozen too. The
operator sees a live-looking moving map that stopped being true minutes ago. This is
100% reproducible, not a race.

*Scenario 2 — restart without `rm`.* `O_TRUNC` sets the still-mapped inode to length
0. POSIX: accessing whole pages beyond EOF raises **SIGBUS**. `ftruncate` restores
the length microseconds later, but the shim's 10 Hz blit is inside the mapping ~1 %
of the time. Harness output:

```
SCENARIO 2 -- restart without rm: O_TRUNC on the inode the shim has mapped
  shim mapped and reading normally (pixel 0x77)
  new engine has just executed open(O_TRUNC); ftruncate() has NOT run yet.
  *** SIGBUS *** raised inside the shim's blit
```

The shim installs no `SIGBUS` handler, so the signal kills **GlassesUI**. Two
guaranteed variants of the same bug: if `ftruncate` fails (tmpfs pressure — the
engine already wants 1.6 MB here and 8 MB for the tap) the engine `return 3`s leaving
the file at length 0, and the shim SIGBUSes on its *next* tick with certainty; and
the same applies if GlassesUI is started while the engine is mid-init, which the 100 ×
100 ms `open_frame` retry loop makes reachable.

**Why this is P0 rather than P1:** the next documented bench action is exactly this.
`ASCENT_COT_SYMBOL_LABEL_PATCH_2026-09-15.md` says *"On the next bench session,
replace only the map-engine binary; keep the proven GlassesUI shim … unchanged."*
That instruction, executed literally, is the trigger. And these sessions run with
`app_monitor.sh` deliberately killed, so a GlassesUI death is **permanent until
manual recovery** — there is no watchdog to bring the video back.

**Minimum corrective patch**

*Engine* — never truncate a live inode; publish by atomic rename:
```c
int fd = open("/tmp/.ascent_map_frame.new", O_RDWR|O_CREAT|O_TRUNC, 0644);
if (fd < 0 || ftruncate(fd, FILESZ) != 0) { logl("ENGINE FAIL frame file"); return 3; }
/* mmap, fill the header, THEN: */
rename("/tmp/.ascent_map_frame.new", FRAME_PATH);
```
An old shim keeps its old inode alive and never faults.

*Shim* — follow the inode and fail visibly:
```c
/* in slot(), kind==1, before using the mapping */
static uint32_t stall; static ino_t cur_ino;
struct stat st;
if (stat("/tmp/ascent_map_frame.bin", &st)==0 && st.st_ino != cur_ino) { remap(); cur_ino=st.st_ino; }
uint32_t seq = h->seq;
if (seq == lastseq) { if (++stall > 20) mark_frame_stale(); return; }   /* 2 s */
stall = 0;
```
plus a `SIGBUS` handler that unmaps and re-enters the `open_frame` retry loop instead
of dying. The staleness signal **must be drawn by the shim, not the engine** — an
indicator inside the frame cannot report that the frame stopped arriving.

**Regression risk:** `rename()` changes the inode on every engine start, so any future
consumer that caches the fd must be updated at the same time. Nothing today does.
The shim currently has no `stat`/`fstat` import; adding one is a new `DT_NEEDED`-free
lookup against the host namespace, same as its existing imports.

---

### P0-2 · `F-SHIM-1` · QLabel parented to `activeWindow()` and never revalidated → use-after-free in GlassesUI
**Classification: PROVEN (code); LIKELY (to occur in ordinary use).**

**Where:** `ascent_frame_overlay_split.c:36` —
```c
void*p=A();                    /* QApplication::activeWindow(), called ONCE */
lab=N(4096); LC(lab,p,0);      /* QLabel(parent=p) -> Qt takes ownership */
```
and thereafter `:36` `SP(lab,pm); UP(lab);` every 100 ms, forever, through a **raw
pointer**. Qt destroys child widgets with their parent. The shim never observes
`QObject::destroyed`, never uses `QPointer`, and never re-resolves `activeWindow()`.

**Failure mode:** any GlassesUI event that destroys the window that happened to be
active at shim-init — a settings dialog closing, a mode/video-source change, a
transient window that was active during the 2 s init delay (`ms(2000)` at `:37`) —
frees the QLabel. The next tick calls `QLabel::setPixmap` on freed memory inside the
Qt GUI thread. That is a heap use-after-free in the pilot-facing process.

The risk is elevated by two facts already recorded in the package:
`ASCENT_GLOBAL_HANDOFF_GLASSESUI_UI_RENDERING_2026-09-15.md` §14 states the overlay is
already **above stock menu elements** because of the explicit `raise()` — so the
overlay and the stock menu system demonstrably interact; and the shim latches
`activeWindow()` after a fixed 2 s sleep with no check that the returned window is
the main window rather than a splash or dialog.

**Minimum corrective patch:** re-resolve and revalidate every tick, and make the
parent explicit rather than incidental:
```c
void *p = A();
if (!p) { ready = 0; return; }              /* no active window -> skip this frame */
if (p != cur_parent) {                      /* window changed: rebuild the label */
    lab = N(4096); LC(lab, p, 0);
    AT(lab, QT_WA_TRANSPARENT_FOR_MOUSE_EVENTS, 1); F(lab, QT_NO_FOCUS);
    AL(lab, QT_ALIGN_CENTER); FS(lab, VW, VH); SH(lab); RA(lab);
    cur_parent = p;
}
```
Resolving `_ZN7QWidget10destroyedEP7QObject` is not required; comparing the
`activeWindow()` pointer each tick is sufficient and costs one virtual call.

**Regression risk:** rebuilding the label re-runs `raise()`, so the §14 layering
behaviour is unchanged (still above stock menus — which §14 already flags as
POC-only). Do **not** take the opportunity to change layering in the same patch; keep
that as the separate menu-aware change §14 asks for.

---

### P0-3 · `F-MAV-2` · MAVLink v2 payload zero-trimming not handled — real mission items are silently dropped
**Classification: PROVEN (executed).**

**Where:** `ascent_map_engine_cot_symbols.c:102-103` — `msg==73 && n>=37`,
`msg==39 && n>=37`; `:105` passes the **wire** length `L` straight through as `n`.

MAVLink v2 mandates `TRIM_PAYLOAD`: trailing zero bytes are removed before
transmission. `MISSION_ITEM_INT` is 37 bytes with `frame` at offset 34, `current` 35,
`autocontinue` 36, `mission_type` 37 (extension). Any item whose tail is zero arrives
shorter than 37 and is rejected by the fixed-length guard.

```
== T5 MAVLink v2 zero-trim: MISSION_ITEM_INT frame=3, seq=1, 38.0400/128.5400 ==
  untrimmed L=37 : hits=1     [L=37] s0{src=1 seq=1 lat=38.040000 lon=128.540000}
  trimmed  L=36 : hits=0  <-- silently dropped      (autocontinue=0)
  trimmed  L=34 : hits=0  <-- silently dropped      (MAV_FRAME_GLOBAL, current=0, autocontinue=0)
```

`autocontinue=0` is normal on the **final** mission item. `MAV_FRAME_GLOBAL` (frame
= 0) is explicitly in the accept set at `:102` and can *never* be received, because
frame=0 with a zero tail always trims below 37. `GLOBAL_POSITION_INT` (msg 33,
`n>=28`) has the same defect: `hdg` is the last field, so the message is dropped
whenever heading is exactly 0 (due north).

This is the headline feature of package 1 and it does not work against a real GCS.
A bench session would produce a confusing false negative.

**Minimum corrective patch:** zero-extend before dispatch, and bound against the
*message's* known length rather than the wire length.
```c
/* in parse_mav(), v2 branch, before parse_mav_payload */
unsigned char pl[255]; int k=0;
for(; k<L && k<255; k++) pl[k]=b[i+10+k];
for(; k<255; k++) pl[k]=0;
parse_mav_payload(msg, pl, 255);
```
Keep the v1 branch as-is (v1 does not trim), or route both through the same
zero-extension for uniformity — it is harmless for v1.

**Regression risk:** none to existing behaviour; strictly widens acceptance. Do this
**after** P1-5 (CRC validation), never before — zero-extension plus no CRC makes the
garbage-acceptance rate in T6 worse, because short random frames start passing the
length guards.

---

## 3. P1 — must fix before flight use

### P1-1 · `F-TAP-2` · 4 MiB capture cap silently freezes the aircraft position mid-session
**PROVEN (code), quantified.**

`ascent_uart_mirror_tap.c:28,128-133` — `CAP_MAX = 4 MiB`; once `tx_total` reaches
it, `write()` stops mirroring **permanently and silently**. The engine's
`crsf_tap_poll` (`:130-132`) then sees `end == crsf_tap_off` and returns; `VS.lat/lon`
stop updating, `VS.valid` stays 1, and the map holds the last position.

The tap's own README records the live port as **460800 8N1 = 46,080 B/s**:

| ttyS2 TX duty | time to hit the 4 MiB cap |
|---|---|
| 100 % | **91 s** |
| 25 % | 6.1 min |
| 10 % | 15.2 min |
| 2 % | 76 min |

The only cue is the freshness dot going amber — and under P0-1 Scenario 1 even that
is frozen. **A moving map that stops tracking 6 minutes into a flight while still
looking live is the defining flight hazard in this package.**

**Minimum corrective patch:** make the capture a ring, not a cap, and make the engine
tolerate it:
```c
/* tap: wrap instead of stopping */
if (tx_total >= CAP_MAX) { lseek(tx_fd, 0, SEEK_SET); tx_total = 0; tx_wraps++; }
```
A cleaner fix for production is a fixed-size mmap'd ring with a write cursor in a
header, which removes the file-growth and truncation problems in F-TAP-5 at the same
time. Either way the engine must treat "no new bytes for >2 s" as a positive
staleness event, not as silence.

**Regression risk:** `lseek`-based wrapping breaks the engine's current
`end < crsf_tap_off` rotation detector (`:131`), which would then fire constantly.
Ship the tap and engine changes together, or use the header-cursor ring so the file
length stops being the protocol.

---

### P1-2 · `F-WP-1` · No staleness, no eviction — CoT and mission objects persist forever
**PROVEN (code + executed).**

`DWP[i].valid` is written in exactly two places, `wp_set_mav:78` and
`parse_cot_xml:91`, and **both write 1. Nothing in the program ever writes 0.** The
CoT `stale` attribute is never read (`xml_attr` is called for `lat`, `lon`, `uid`,
`type`, `callsign` only). There is no timestamp on a `dyn_wp` at all.

Consequences on a tactical display: a track that went stale twenty minutes ago is
drawn identically to one updated 200 ms ago; a CoT *delete* (`t-x-d-d`) is ignored
and the object stays; a mission cleared or replaced with fewer items leaves the
removed waypoints on the map forever.

**Minimum corrective patch:** add `uint64_t rx_ms; uint64_t stale_ms;` to
`struct dyn_wp`; set `rx_ms = now_ms()` on every update; parse the CoT `stale`
attribute (ISO-8601, so either parse it or approximate with a fixed TTL on first
pass); and in `render()` skip `DWP[i]` whose TTL has expired, or — better for
situational awareness — draw it dimmed rather than removing it silently.
Free the slot only after a longer hard expiry so the slot-exhaustion pressure in
P1-3 drops too.

**Regression risk:** none — the bench-proven behaviour ("updating the same CoT uid
moved the same world-fixed map object correctly north/west") is driven by
`wp_slot_uid`, which is untouched by this change.

---

### P1-3 · `F-WP-2` · Slot exhaustion silently destroys objects, across sources
**PROVEN (executed).**

`wp_slot_seq:77` falls back to `return seq%10`; `wp_slot_uid:80` falls back to
`return 9`. Both overwrite an occupied slot without regard to who owns it, and the
two waypoint sources share one 10-slot array.

```
== T7: one CoT hostile (ALPHA-2) then 11 MAVLink mission items ==
  [after] s0{src=1 seq=10 …} s1{seq=0} s2{seq=1} … s8{seq=7} s9{seq=9}
  -> slot0 (the CoT object ALPHA-2) source is now 1 (2=CoT, 1=MAVLink)
```

Two objects were destroyed in that one exchange: **mission item seq=8 never appears
at all**, and **the CoT object was overwritten by mission item 10** (`10 % 10 == 0`).
A ten-item mission is entirely ordinary. The CoT side behaves the same way:

```
== T9: 11 distinct CoT uids ==  U09 is absent; slot 9 holds U10.
```

**Minimum corrective patch:** partition the array and fail loudly rather than
silently:
```c
#define MAV_SLOTS 16
#define COT_SLOTS 16
static struct dyn_wp MWP[MAV_SLOTS], CWP[COT_SLOTS];
/* on exhaustion: evict the OLDEST by rx_ms (needs F-WP-1's timestamp), and
   set a global `overflow` flag that render() shows as a corner indicator. */
```
Silent eviction on a tactical display is the failure to remove, not the slot count.
The count should also rise — 10 is below a realistic mission or a small TAK picture.

**Regression risk:** `render()` iterates `DWP[0..9]`; splitting the array touches the
render loop, which is otherwise byte-identical to the hardware-proven baseline
(see §7). Keep the change mechanical: two loops over two arrays, no other edit.

---

### P1-4 · `F-COT-3` · Eight of fourteen realistic CoT types render as a friendly-shaped frame; shape and colour disagree
**PROVEN (executed).**

`cot_symbol:209-227` dispatches on affiliation with **friendly as the fall-through
`else`**, while `cot_color:203-208` uses **unknown-yellow as its fall-through**. The
two disagree for every affiliation letter outside `{f,h,s,n,u}`:

```
a-f-G-U-C   affil='f' -> BLUE RECTANGLE (FRIENDLY)      blue
a-h-G       affil='h' -> RED DIAMOND (hostile)          red
a-s-G       affil='s' -> RED DIAMOND (hostile)          red
a-n-G       affil='n' -> GREEN SQUARE (neutral)         green
a-u-G       affil='u' -> YELLOW QUATREFOIL (unknown)    yellow
a-p-G       affil='p' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
a-a-G       affil='a' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
a-j-G       affil='j' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
a-k-G       affil='k' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
a-o-G       affil='o' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
a-x-G       affil='x' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
b-m-p-s-p-i affil='m' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
t-x-takp-v  affil='x' -> BLUE RECTANGLE (FRIENDLY)      yellow   <== DISAGREE
```

Three of those matter operationally:

* **`b-m-p-s-p-i`** is the ordinary ATAK point-of-interest marker — one of the most
  common objects in any real CoT feed. `cot_affil_from_type:81` takes the character
  after the *first* hyphen, which for a `b-` (bits) type is the **type sub-class,
  not an affiliation at all**. It becomes `'m'`, falls through, and is drawn with a
  friendly unit frame.
* **`a-j-*` (Joker)** and **`a-k-*` (Faker)** are hostile-acting contacts. They
  render with the friendly frame.
* **Suspect is merged into hostile.** `:213` treats `s` and `h` identically. The
  patch note discloses this, but on a TAK-style display a suspect contact drawn
  identically to a confirmed hostile is a material error, not a simplification.

Secondary: at this size the friendly rectangle (28×20 px) and the neutral square
(24×24 px) are visually near-identical and are separated only by colour.

**On the compliance question the review asked:** the note
(`ASCENT_COT_SYMBOL_LABEL_PATCH_2026-09-15.md`) says *"it is not yet a complete
MIL-STD-2525 function-symbol atlas."* **That disclaimer is accurate and no false
compliance claim is made anywhere in the package.** The defect is not overclaiming;
it is that the *implemented* subset mis-renders types outside it.

**Minimum corrective patch:**
```c
static char cot_affil_from_type(const char*t){
  if(!t||!t[0]) return 'u';
  if(t[0]!='a' && t[0]!='A') return 'u';        /* only 'a-' types carry affiliation */
  if(t[1]!='-'||!t[2])       return 'u';
  char a = t[2]|0x20;
  switch(a){ case 'f': case 'h': case 's': case 'n': case 'u':
             case 'p': case 'a': case 'j': case 'k': case 'o': case 'x': return a;
             default: return 'u'; }
}
```
and make the symbol dispatch total, with **unknown as the fall-through, never
friendly**: `f`/`a` → friendly frame (draw `a` dashed); `h`/`j`/`k` → hostile
diamond; `s` → hostile diamond drawn dashed/thin, distinct from `h`; `n` → neutral
square; everything else → unknown quatrefoil. Then derive the colour from the *same*
switch so shape and colour cannot diverge — ideally have `cot_symbol()` call
`cot_color()` on a normalised affiliation rather than each mapping the raw char.

**Regression risk:** the bench-observed friendly-blue `a-f-G-U-C` case in the patch
note is unchanged by this patch. Nothing else in the package depends on affiliation.

---

### P1-5 · `F-MAV-1` · No MAVLink CRC validation whatsoever
**PROVEN (executed).**

`parse_mav:105` reads STX, LEN and MSGID and dispatches. The CRC16-MCRF4XX trailer
and the per-message `CRC_EXTRA` are never computed or compared.

```
== T6: MISSION_ITEM_INT with a deliberately wrong CRC (0xDEAD) ==
  wrong CRC accepted? hits=1   [badcrc] s0{src=1 seq=8738 lat=38.040000 lon=128.540000}
```

Any datagram containing byte `0xFE` or `0xFD` is treated as a frame. Combined with
`udp_bind_port:97` binding `INADDR_ANY`, **any host reachable on the RJ45 or usb0
network can plant waypoints on the pilot's map with no authentication and no
integrity check.** `sane_ll` filters roughly two thirds of random coordinates; the
`frame ∈ {0,3,5,6,10,11}` test filters ~98 %; the residue is still ~0.8 % of random
`0xFD`-initiated garbage, which at flood rates is continuous.

**Minimum corrective patch:** implement the standard MAVLink CRC with the
`CRC_EXTRA` table for the four messages actually consumed (24, 33, 39, 73) and reject
anything that fails. Roughly 30 lines. Do this **before** P0-3.

**Regression risk:** none — it strictly narrows acceptance. The bench UDP senders
described in `ASCENT_LIVE_POSITION_MAP_POC_README.md` emit *valid* MAVLink v1
`GPS_RAW_INT`, so they will keep working; verify that specifically, since a wrong
`CRC_EXTRA` table entry would silently kill the proven bench path.

---

### P1-6 · `F-MAP-1` · Fixed 6×4 tile window at one hardcoded location and zoom
**PROVEN (constants).**

`:32-38` `ZOOM 15`, `X0 56165`, `XN 6`, `Y0 9458`, `YN 4`. `load_mosaic:151` builds a
single 1536×1024 mosaic once at startup and never reloads. Outside that footprint the
blit at `:228` writes `0xff101010` — a uniform dark grey, with no message.

I re-derived the window independently and it is **internally exact** (see §6.1): it
covers 128.5236 E – 128.5565 E, 38.0237 N – 38.0457 N. That is roughly **2.9 km
× 2.4 km**, near Korea. Fly outside it — which for a fixed-wing is under two minutes
— and the map goes uniformly dark with no indication of why.

**Minimum corrective patch:** for flight, the mosaic must follow the aircraft. The
minimal version that preserves the current architecture is a 3×3 or 5×5 tile window
re-centred whenever the aircraft crosses a tile boundary, with the tile reads done
in the engine's existing single-threaded loop (they are `pread`-shaped and fast) and
a one-tile hysteresis so a boundary hover does not thrash. Until then, at minimum
detect "aircraft outside mosaic" and draw an explicit `NO MAP DATA` legend rather
than an ambiguous dark field.

**Regression risk:** this touches `load_mosaic` and the `lonx`/`laty` origin, the
most hardware-proven code in the package. Do it behind a flag, keep the fixed-window
path as the fallback, and re-verify §6.1's four boundary constants after the change.

---

### P1-7 · `F-TAP-3` · `is_target_fd` caches the descriptor forever; a recycled fd number mirrors foreign bytes
**PROVEN (code).**

`ascent_uart_mirror_tap.c:65-85` — once `/dev/ttyS2` is seen, `target_fd` is latched
and every later call short-circuits to `return fd == target_fd`. **`close()` is not
interposed.** If `ar_ldy_gnd` closes the UART and the kernel reuses that fd number
for anything else — a socket to the AR8030 RPC on 50000, a config file, a pipe —
those bytes are mirrored into `/tmp/ascent_ttyS2_tx.bin` and fed to
`crsf_stream_feed`. With no address-byte check (F-CRSF-1) and a 1-in-256 CRC8
collision per candidate offset, foreign traffic is a plausible source of a spurious
GPS position. The converse also holds: if ttyS2 is reopened on a new fd, the tap
silently mirrors the wrong descriptor and captures nothing.

**Minimum corrective patch:** interpose `close()` and invalidate:
```c
int close(int fd){
    if (fd == target_fd) target_fd = -1;
    if (!real_close_fn) real_close_fn = dlsym(RTLD_NEXT,"close");
    return real_close_fn(fd);
}
```
Better still, interpose `open`/`openat` and latch on the path at open time; that also
removes F-TAP-4's per-call `readlink`.

**Regression risk:** interposing `close` adds a third hot-path hook inside
`ar_ldy_gnd`. Keep it to the two lines above — no logging, no `readlink`, no
allocation.

---

## 4. P2 — correctness / robustness

### `F-CRSF-1` · CRSF address/sync byte never checked — PROVEN (executed)
`parse_crsf:107` and `crsf_stream_feed:117-124` key entirely on `(length, CRC8)`.
`b[i]` is never examined. Legal CRSF addresses are `0xC8` / `0xEA` / `0xEE`.
```
== T4 == addr=0x5A accepted? VS.valid=1 lat=38.0340000
```
Byte-stream resynchronisation after a gap will lock onto false frames at a rate of
roughly 1/256 per candidate offset. The `type==0x02 && L>=17` test plus `sane_ll`
suppress most, but this is the mechanism by which F-TAP-3's foreign bytes become a
wrong aircraft position. **Fix:** require `b[i] ∈ {0xC8,0xEA,0xEE}` before accepting
a candidate frame start. One line; strictly narrowing; zero regression risk against
the observed stock stream, which the mirror-tap README confirms is real CRSF.

### `F-COT-1` · `xml_attr` is a raw substring scan; an attribute *value* can hijack the parse — PROVEN (executed)
`xml_attr:79` searches the whole datagram for `key` followed by `=` and a quote, with
no element context and no awareness of quoting. `uid` is free-form and appears on
`<event>`, i.e. **before** `<point>`:
```
== T8 == <event uid='lat="9.9999" lon="9.9999" X' type="a-h-G"><point lat="38.0340" lon="128.5390"/></event>
  [hijack] s0{src=2 lat=9.999900 lon=9.999900 …}
  -> plotted at 9.9999/9.9999, real <point> was 38.0340/128.5390
```
The object is plotted somewhere other than its own `<point>`. The same mechanism lets
`<remarks>` text override `callsign`. Given the port is unauthenticated this is a
correctness defect rather than a privilege boundary, but it means the parser cannot
be trusted against non-ATAK or hostile senders. **Fix:** scan for the element first
(`<point`, then attributes up to the matching `>`; `<event`, likewise), and skip
quoted regions when searching. ~25 lines, no dependency added.

### `F-COT-2` · 39-character UID truncation merges distinct objects and can flip affiliation — PROVEN (executed)
`uid[40]` at `:73`/`:84`. TAK UIDs regularly exceed 39 characters.
```
== T10 == "ANDROID-aaa…-RED" (a-h-G, 38.030) then "ANDROID-aaa…-BLUE" (a-f-G, 38.040)
  [two long uids] s0{uid='ANDROID-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-' aff=f lat=38.040000}
```
Two distinct contacts collapsed into one slot and **a hostile became a friendly**.
**Fix:** widen to 64 bytes *and* key `wp_slot_uid` on a hash of the full UID with the
truncated string kept only for display; or reject over-length UIDs rather than
silently aliasing them.

### `F-COT-4` · `strtod` result never validated — PROVEN (executed)
`:90` — `strtod(latb,&e)` and the end pointer `e` is discarded.
```
== T12 == lat="not-a-number" -> [bad lat] s0{lat=0.000000 lon=128.539000 uid='BAD'}
```
`sane_ll` only rejects the *both*-zero case, so the object is accepted at latitude 0,
consumes a slot, and is clipped off-screen — invisible but real.
**Fix:** `if (e == latb || *e) return;` for each of lat and lon.
(Locale is not a hazard here: `setlocale` is never called and `_start` skips
`__libc_start_main`, so the C locale's `.` separator holds. Worth a comment so a
future `setlocale` does not silently break coordinate parsing.)

### `F-COT-5` · One object per datagram; ≥4095 bytes dropped — PROVEN (executed)
`parse_cot_xml` extracts exactly one uid/lat/lon, so a multi-event datagram loses all
but the first. `:84` rejects `n>4094` and `telemetry_poll:138` passes
`sizeof(b)-1 = 4095`, so anything at or above 4095 bytes vanishes silently
(`T13: n=4094 -> valid=1 ; n=4095 -> valid=0`). Rich `<detail>` payloads (medevac,
chat, geofence) reach that size. **Fix:** loop over `<event` occurrences; raise the
buffer to 64 KiB (the UDP datagram maximum) and log the drop.

### `F-MAV-3` · `command` and `mission_type` are never read
Offsets 30 (`command`) and 37 (`mission_type`) are ignored at `:102-103`. Every
mission item is rendered as a navigation waypoint, including `DO_*` / `CONDITION_*`
items and — because `mission_type` is unread and in v2 usually trimmed away entirely
— **geofence and rally points**. **Fix:** accept only `MAV_CMD_NAV_*` (16–31, 82–85)
and `mission_type == 0`; render fence/rally distinctly or not at all.

### `F-PROJ-1` · Heading arrow is drawn in true-course geometry over a plate-carrée map
**PROVEN (arithmetic).** The base is EPSG:4326 (§6.1), so `lonx`/`laty` are linear in
degrees and one degree of longitude occupies the same pixel count as one degree of
latitude. Ground track and displayed track therefore differ by the
`1/cos(latitude)` anisotropy, while `render:228` draws the arrow from a **circular**
16-entry `dx`/`dy` table at true course.

```
at 38.0 N   k=1.270   45deg course displays as 51.77deg ; worst error 6.82deg
at 50.0 N   k=1.556   worst error 12.56deg
at 60.0 N   k=2.000   worst error 19.47deg
```
The arrow disagrees with the terrain it is drawn on. **Fix:** build the heading
vector in map-pixel space —
`dx ∝ sin(course)/cos(lat)`, `dy ∝ −cos(course)`, then normalise to the existing
48 px radius — rather than indexing a circular table. The same factor applies to the
apparent scroll rate, which is currently 1.27× faster eastward than northward for the
same ground speed.

### `F-FRAME-2` · No seqlock; the reader has no barrier
Writer (`main:229`) fences correctly: render → `__sync_synchronize()` → flip `active`
→ `seq++`. Reader (`slot:36`) reads `seq`, then `active`, then copies 816 KB, with
**no barrier and no re-read of `seq` after the copy** — confirmed in the shipped
binary (`ldr w20,[x10,#24]` … byte-copy loop … `str w20,[x19,#2936]`, no second
load). The engine's *next* cycle renders into the buffer the shim may still be
copying. At 50 ms engine period versus a ~1 ms blit the margin is wide, so this is
latent rather than active, but it is unverified rather than safe. The independent
`seq`/`active` loads can also skip or duplicate one frame on AArch64's weak ordering.
**Fix:** classic seqlock — writer makes `seq` odd before rendering and even after;
reader reads `seq` before and after the copy and retries if it changed or is odd.
The `active & 1u` mask at `:36` is a good existing defensive touch; keep it.

### `F-SQL-1/2/3` · Unvalidated SQLite offsets and a hard 256×256 tile assumption
Threat model is a malformed or hostile `/tmp/map.sqlite`, which is user-supplied.
* `read_payload:61` — `cp(out, p+start, local)` where `start = co+u1+u2` is never
  checked against `d->ps`; `be32(p+start+local)` likewise. Heap over-read.
* `find_tiles_root:58` and `find_row:60` — cell offsets `co` are read from the page
  and dereferenced (`varint(p+co,…)`, `varint(p+co+4,…)`) before any bound test.
* `tile_blob:62` — `*blob = pl+off; *blen = L;` with `off` unvalidated against `psz`,
  then handed straight to `q_load()`. Qt reads past the allocation.
* `load_mosaic:151` — **assumes every decoded tile is exactly 256×256 ARGB32.**
  `cp(src+…, b+y*TS, TS*4)` for `y<256` against a smaller decoded image reads far past
  the QImage buffer (a 128×128 tile gives a ~196 KB over-read) and copies the result
  into the visible mosaic. A tile set with differently-sized or edge tiles triggers
  this with no malice at all.
**Fix:** bound every cell offset and payload span against `d->ps`/`psz` before use;
and resolve `QImage::width`/`height`/`bytesPerLine` and verify them before the row
copy. This code is also the natural template for the KMZ importer, so fixing it now
prevents the same pattern being cloned (§8).

### `F-DOS-1` · Unbounded receive drain freezes the render loop
`telemetry_poll:138` — `for(;;){ recvfrom(...MSG_DONTWAIT); if(n<=0)break; … }` across
all three sockets, all bound to `INADDR_ANY`. A sustained UDP flood on 4242 keeps the
engine inside that loop and **the map stops updating for the duration**, with no
staleness signal (the freshness dot is inside the frame that is no longer being
produced). **Fix:** cap iterations per socket per poll, e.g. `for(int k=0;k<64;k++)`.

### `F-TAP-4` · A `readlink` syscall on every successful read/write until ttyS2 is seen
`is_target_fd:72` short-circuits only **after** the target is found. Before that —
and **forever**, if the UART is never opened because the radio is not in
BYPASS/ELRS-TT — every successful `read()`/`write()` in `ar_ldy_gnd` performs a
`readlink("/proc/self/fd/N")`. `ar_ldy_gnd` holds eight RPC connections to the AR8030
daemon on 50000 plus video and socket IPC, so this is a hot path. **Fix:** interpose
`open`/`openat` and latch on the path, which makes the read/write hooks a single
integer compare; or at minimum cache negative results in a small fd bitmap.

### `F-TAP-5` · Capture files are `O_TRUNC`, not `O_APPEND`, at a fixed shared path
`tap_init:101-102`. This answers the review's question about repeated/restarted
preload contexts directly:
* A `fork()`+`exec()` child that inherits `LD_PRELOAD` runs the constructor again.
  `O_CLOEXEC` closed the inherited fd, so the child **re-opens and truncates the
  parent's live capture**, then writes from offset 0 while the parent continues
  writing at its large offset — producing a sparse file with a hole. The engine tails
  that hole as zeros, or as interleaved garbage.
* Restarting `ar_ldy_gnd` truncates the file the engine is tailing. The engine's
  rotation detector (`:131`) catches this only if it polls inside the window; its
  period is 50 ms, so a fast restart that writes past the old offset first is read as
  mid-stream garbage.
**Fix:** `O_APPEND`, and a pid-suffixed path (`/tmp/ascent_ttyS2_tx.%d.bin`) or an
advisory `flock` single-instance guard. The mmap'd ring suggested in P1-1 solves all
of this at once.

### `F-TAP-6` · Interposers return `-1` without setting `errno` if resolution has not completed
`read:111` / `write:126` — `if(!real_read_fn) return -1;`. `resolve_syms:87-95` guards
re-entry with a **non-atomic, non-thread-local** `resolving` flag, so a concurrent
call during constructor-time resolution returns a spurious failure to stock code, with
a stale `errno`. Constructors run before the program's own threads, so the window is
narrow — but the failure mode is "stock `ar_ldy_gnd` sees an unexplained read error on
its serial or RPC path", which is exactly the class of interference the tap is
supposed to be incapable of. **Fix:** resolve both symbols in the constructor and, if
either fails, set a `disabled` flag and make both hooks pure pass-throughs via
`syscall()` rather than returning `-1`.

### `F-SUP-1` · Naming and reproducibility (see §1.3–1.4)
Top-level `ascent_map_engine_crsf_waypoints.c` does not build
`ascent_map_engine_crsf_waypoints`; `…_pre_symbols.c` builds nothing shipped; the true
source of the older binary is only inside the inner ZIP and is absent from the
manifest; no build command or toolchain version is recorded; the two engines were
linked with different flags (`RUNPATH` present on one only). **Fix:** ship a
`Makefile` or a one-line build command per artifact, name sources after the binary
they produce, and record the compiler version next to each hash.

---

## 5. P3 — cleanup / future

* **`F-MISC-1`** `_start` calls `main` without `__libc_start_main`. `malloc`, `strtod`
  and `dlopen` happen to work because the dynamic loader runs libc's own constructors,
  but this is outside the supported glibc entry contract and can break on a libc
  update. Link normally, or document the dependency.
* **`F-LBL-1`** Labels are capped at 22 characters (`text(out,…,22)` at `:228`), so two
  UUID-style UIDs sharing a 22-character prefix display identically.
* **`F-LBL-2`** No label collision avoidance; the only adjustment is
  `ly=y-8; if(ly<2) ly=y+14;`. Ten nearby objects produce unreadable overlap.
* **`F-LBL-3`** XML entities (`&amp;`, `&#39;`) and CDATA are not decoded; they render
  literally, though `glyph5x7` safely drops unknown characters.
* **`F-SHIM-2`** The 816 KB frame copy is a byte-at-a-time loop (`ldrb`/`strb`,
  confirmed in the binary) executing on the Qt GUI thread. ~1 ms per tick — acceptable,
  but `memcpy` is free.
* **`F-SHIM-3`** `h->stride` and `h->version` are written by the engine and ignored by
  the shim, which hardcodes `VW*4`. A future geometry change would corrupt silently.
* **`F-SHIM-4`** `open_frame` is retried only 100 × 100 ms at startup; after that the
  shim gives up permanently. With P0-1's fix this retry loop should become the steady
  state, not a one-shot.
* **`F-SHIM-5`** `enqueue()` allocates a `Task` every 100 ms with no backpressure; a
  stalled Qt event loop grows the queue without bound.
* **`F-TAP-7`** Only `read`/`write` are interposed — `readv`, `writev`, `pread`,
  `pwrite`, `send`, `recv` and buffered stdio would be missed entirely.
* **`F-ENG-1`** The engine hardcodes the **TX** mirror with no RX fallback, while the
  tap README explicitly says *"whichever direction contains the desired telemetry is
  what we will decode."* Make the path a parameter.
* **`F-DOC-1`** `ASCENT_CRSF_WAYPOINT_KMZ_ARCHITECTURE_2026-09-15.md` documents
  *"CoT waypoint: cyan ring."* The symbology patch removed cyan entirely
  (`0xff00ffff` appears nowhere in the newer source). Documentation regression only.

---

## 6. Things that are correct, and should not be "fixed"

These were checked because the review asked, and they hold. Recording them so a
later pass does not churn them.

### 6.1 Geodetic tile math — exact
The base is **EPSG:4326 plate carrée**, not spherical Mercator, and the constants are
internally exact. At OSMdroid zoom 15 the 4326 grid is 2¹⁶ columns × 2¹⁵ rows,
`deg = 180/2¹⁵ = 0.0054931640625`:

```
WEST  = 56165*deg-180 = 128.5235595703125   src 128.5235595703125  ✓
EAST  = 56171*deg-180 = 128.5565185546875   src 128.5565185546875  ✓
NORTH = 90-9458*deg   =  38.045654296875    src  38.045654296875   ✓
SOUTH = 90-9462*deg   =  38.023681640625    src  38.023681640625   ✓
```
All four reproduce to the last digit. `tile_key:63` is the correct OSMdroid
`(((z<<z)+x)<<z)+y` index. Linear `lonx`/`laty` are the right projection for 4326 —
there is no Mercator term missing. (The one consequence to act on is F-PROJ-1, which
is about the *arrow*, not the map.)

### 6.2 CRSF plumbing — correct, and verified by execution
Frame layout `[addr][len][type][payload][crc]`, `len` counting type+payload+crc, CRC
over `len-1` bytes at `b+2` compared against `b[1+len]`: all correct. GPS frame 0x02
field offsets — lat 0-3, lon 4-7, groundspeed 8-9, **heading 10-11**, altitude 12-13,
satellites 14 — are right, big-endian signed, `/1e7`, heading in centidegrees matching
`course_cd` and the 16-sector `(cd+1125)/2250` arrow index (which cannot overflow:
max 35999 → 16 → `%16` → 0).

```
T1 well-formed frame        -> valid=1 lat=38.0340000 lon=128.5390000 course_cd=9000
T2 split across two reads   -> after 7 bytes valid=0 ; after rest valid=1, correct
T3 0/0 with zero satellites -> valid=0  (correctly rejected)
```
Partial-frame reassembly across read boundaries works. `sane_ll` correctly rejects
the GPS-less bench drone's 0/0. The ring-buffer arithmetic in `crsf_stream_feed:108-126`
was checked for overflow at every branch (including `n == sizeof(crsf_stream)` and the
`keep <= 0` path) and is sound. Resynchronisation after a bad CRC advances by one byte
and self-heals.

### 6.3 The non-consuming UART claim is true, and provable from the binary
`libascent_uart_mirror_tap.so` imports exactly `{dlsym, memcpy, open, readlink}`.
Its only string constants are `/proc/self/fd/`, `/dev/ttyS2` (used solely as a
`readlink` comparison target), and the two `/tmp` capture paths. **There is no
`ioctl`, no `tcsetattr`, no `cfsetspeed`, and no `open` of the UART.** Mirroring
happens only after the stock call has already returned `n > 0`, and capture writes go
through a raw `svc 0` / `SYS_write` (64, correct for AArch64) so they cannot recurse
through the interposer. The architecture is right and should be kept.

### 6.4 The engine cannot transmit, and cannot touch RF, baseband or a tty
`ascent_map_engine_cot_symbols` imports exactly:
`_exit bind clock_gettime close dlopen dlsym free ftruncate lseek malloc memcpy mmap
nanosleep open read recvfrom socket strtod write`.

**No `sendto`, no `connect`, no `send`, no `ioctl`, no `tcsetattr`.** This is a
property of the ELF, independent of the source. The engine is structurally incapable
of originating network traffic, of opening the AR8030 RPC on 50000, of touching
`/dev/artosyn_sdio`, or of configuring a serial port. Its only writes are the log file
and the frame file. **`no accidental stock GUI/RF/baseband mutation` is confirmed for
the engine.** Note that this guarantee is exactly what active MAVLink mission sync
would remove — see §9.

### 6.5 Rendering is bounds-safe
Every primitive terminates at `px()` (`:144`), which tests
`(unsigned)x<VW && (unsigned)y<VH`. `rect`, `line`, `circle`, `glyph`, `text` and
`cot_symbol` all route through it. `wp_label:188-198` is bounded at every write
(`n<cap-1`, `k<6`, explicit `out[n]=0`). `parse_cot_xml`'s `s[4096]` with the `n>4094`
guard cannot overflow. **No memory-corruption path was found from telemetry input** —
the buffer-safety posture of the drawing and label code is genuinely good. The
over-read risks are all on the `map.sqlite` side (F-SQL-1/2/3).

### 6.6 Labels are independent of the raster backend — claim verified
`glyph5x7`/`glyph`/`text`/`wp_label` (`:155-198`) touch only the output frame buffer.
They never reference `src`, `struct DB`, or any Qt symbol. Substituting MBTiles or a
KMZ compositor for the SQLite reader would leave them working unchanged. The claim in
the patch note is accurate.

### 6.7 CoT duplicate-UID update semantics are correct
`wp_slot_uid:80` matches on `source==2` and full string equality before falling back,
so re-sending the same uid updates the same slot. This is the mechanism behind the
bench observation that *"updating the same CoT uid moved the same world-fixed map
object correctly north/west"* — **confirmed, no regression.** (Subject to the
truncation aliasing in F-COT-2.)

---

## 7. Regression review

Normalising all three source generations to one statement per line:
**722 of 726 baseline statements are byte-identical in the latest build.**

The complete set of changes from the hardware-proven baseline:

| Area | Change | Regression? |
|---|---|---|
| SQLite B-tree reader (`db_open`, `find_tiles_root`, `find_row`, `read_payload`, `tile_blob`, `tile_key`) | none | **No — identical** |
| Geodetic constants, `lonx`, `laty`, easing (0.35), blit loop | none | **No — identical** |
| CRSF plumbing (`crsf_crc8`, `parse_crsf`, `crsf_stream_feed`, `crsf_tap_poll`, `crsf_tap_try_open`) | none | **No — identical** |
| MAVLink (`parse_mav`, `parse_mav_payload`) | none | **No — identical** |
| Shared-frame generation (`main`, header, double buffer, fences) | none | **No — identical** |
| Qt init, `load_mosaic`, heading arrow, freshness dot | none | **No — identical** |
| GlassesUI compatibility | `libascent_frame_overlay.so` is bit-identical (`04b30343…`) across every POC in the package | **No** |
| `struct dyn_wp` | 72 → 160 bytes (`label[40]`, `cot_type[48]`, `affil`, `dim`) | No behavioural change; `wp_set_mav` correctly clears the new fields |
| `parse_cot_xml` | now also extracts `type` and `callsign` | Widens parsing; introduces F-COT-3 |
| `render()` marker clip | `x>-20` → `x>-120` | Intentional, for left-side labels. Minor: CoT symbols at x≈−119 are invisible but still cost four `circle()` calls |
| `render()` CoT marker | fixed cyan ring → `cot_symbol()` + `cot_color()` | Behavioural change; introduces F-COT-3 and the F-DOC-1 documentation regression |
| Labels | new | Additive; F-LBL-1/2/3 |

**No regression was found in any of the eight areas the review asked about.** The
patch is well-isolated: the proven core was genuinely not disturbed. Note that this
is a *source* comparison — the pre-symbols intermediate has no binary, so a
binary-level regression comparison against an earlier labelled waypoint POC is
**not possible from this package** (§1.5).

---

## 8. KMZ overlay architecture — design review

The proposed model — **immutable SQLite/MBTiles base + separate georeferenced KMZ
overlay layers, composited at render time, vectors kept in world coordinates** — is
correct and should be adopted as specified. It satisfies the stated requirement
(add/remove/replace without rebuilding the base) and it keeps vector objects in the
same pass that already draws CoT and waypoints, which means they inherit the
pixel-level clipping in §6.5 for free. Do not change it. The gaps below are
omissions, not flaws in the model.

**8.1 The projection question is unaddressed and is the biggest risk.** The note lists
*"ATAK/OSMdroid SQLite or MBTiles"* as interchangeable base sources. They are not.
The current base is **EPSG:4326** (§6.1) and `lonx`/`laty` are hardcoded linear.
**MBTiles is EPSG:3857 by specification.** KML `LatLonBox`/`gx:LatLonQuad` are always
geographic degrees, so a 4326 base composites with a simple linear resample, while a
3857 base does not. Mixing them with the current linear projection misregisters
overlays by hundreds of metres to kilometres at mid latitudes. **Decide the base CRS
per source from its metadata (`ATAK_metadata.srid`, MBTiles `metadata`), store it in
the overlay index, and refuse a base whose CRS the renderer does not implement.**

**8.2 `gx:LatLonQuad` is not a box.** A quad is a general projective mapping
(homography), not an axis-aligned box plus rotation. Implementing it via the
`LatLonBox` path silently misplaces imagery. Treat them as two code paths:
`LatLonBox` (+`rotation`) as an affine special case, `LatLonQuad` as a full 3×3
homography with a per-destination-pixel inverse map. Refuse anything else rather than
approximating.

**8.3 `<rotation>` breaks the footprint test.** KML rotation is about the box centre,
counter-clockwise, in degrees. After rotation the footprint is no longer
axis-aligned, so viewport intersection must use the rotated hull — not the raw
`LatLonBox`. Storing only N/S/E/W in the index makes this impossible to get right
later; store the four computed corners.

**8.4 `<color>` is ABGR and modulates, not just alpha.** KML writes `aabbggrr` —
alpha first, and **blue before red**. A straight reinterpretation into the engine's
`0xAARRGGBB` swaps red and blue. It is also a modulate colour per the spec, not a
pure opacity. Implement as `out = base·(1−a) + (overlay ⊗ rgb)·a` with explicit
channel reordering.

**8.5 Draw order needs a defined total order.** `drawOrder` is a per-Overlay integer,
may be negative, and ties are undefined by the spec. Define one — `(drawOrder,
import sequence, href)` — and store it. It is global across overlays, not per-KMZ, so
it belongs in the index rather than being recomputed per archive. Treat the base
raster as `−∞` and the vector/CoT/waypoint/aircraft layers as always on top; they are
not KML-ordered and must not be folded into the same sort.

**8.6 Resolution selection: resample once at import, never per frame.** The base is a
fixed grid at one zoom; at z15/4326 one pixel is ≈2.4 m north-south. A KMZ overlay
carries no pyramid and may be far finer. Point-sampling a 10,000² overlay every frame
at 20 Hz will not hold frame rate on an RK3568. **Pre-resample each overlay once at
import, with an area/box filter, into the base tile grid's pixel space, and cache it
as overlay tiles keyed `(overlay_id, z, x, y)`.** The render loop then does aligned
alpha-blended tile copies and its cost stays O(VW·VH) — which is what keeps the
existing proven render budget intact. This also makes the viewport test a tile-key
range intersection, which is exact and cheap (8.7).

**8.7 Clipping** falls out of 8.6. Until then, test the rotated hull (8.3) against the
current view rectangle and skip non-intersecting overlays before any sampling.

**8.8 Antimeridian and poles.** Not relevant to the current data (≈128.5 °E) and I
would not spend implementation effort on it now — but it is cheap to design in and
expensive to retrofit. Let the index store `west`/`east` with `east < west` meaning
"crosses 180", and make the viewport test a two-interval test. Clamp latitude to the
grid range; 4326 plate carrée degenerates at ±90.

**8.9 Vector KML should stay vector.** Placemark / LineString / Polygon / labels must
**not** be rasterised into the overlay cache. Render them in the same world-coordinate
pass that already handles CoT and waypoints, so they inherit `px()` clipping, the
existing label renderer and the staleness model from F-WP-1. This is already implied
by the note and is the right call.

**8.10 Persistent overlay index.** A small separate SQLite or flat JSON at a
persistent path — **never inside the base map file**, which must stay immutable —
holding: overlay id, source KMZ path + SHA-256, KML href, geometry kind
(box | quad), four corners, rotation, drawOrder, colour/opacity, enabled flag, cache
directory, import timestamp, and the source CRS from 8.1. Add/remove/replace is then
an index row plus a cache directory, with no base rebuild, which is exactly the stated
requirement.

**8.11 Malicious / oversized KMZ — the note does not address this at all, and a KMZ
is an attacker-shaped input** (a ZIP containing XML containing image references).
Minimum requirements:
* **Zip-slip:** reject entries whose name is absolute, contains `..`, or contains a
  backslash. Never use the archive-supplied path for output — extract to an
  engine-chosen sanitised filename.
* **Zip bomb:** enforce a total-uncompressed-bytes budget and a per-entry compression
  ratio cap, enforced *while streaming*. Do not trust the central directory's declared
  sizes; they are attacker-controlled.
* **Entry count cap**, and refuse nested archives (a KMZ inside a KMZ).
* **Image decode:** check declared dimensions **before** decoding — a 65535² PNG is a
  17 GB allocation. Use `QImageReader::size()` / `setAllocationLimit` rather than
  `loadFromData` on an unbounded blob. Note that `load_mosaic` already has exactly
  this hole for tiles (F-SQL-3); fix it there first so the importer inherits a correct
  pattern.
* **XML:** unlike the CoT path, KML needs a real XML parser. Disable entity expansion
  (billion laughs) and external entity resolution (XXE). **Refuse or explicitly gate
  `<NetworkLink>`** — it is a remote-fetch primitive embedded in a map file, on a
  device whose whole safety argument is that it does not originate network traffic
  (§6.4).
* Run the import **in the map-engine process, never in the shim**, and ideally in a
  short-lived forked child so a decoder crash costs one import rather than the engine.
* Hash-pin imported overlays in the index so a swapped file is detected.

**8.12 Import must not run inside the render loop.** The engine is a single
`for(;;)` at 20 Hz with no provision for long work; a large KMZ import would stall the
map for seconds. Use a separate importer process (or an explicit state machine with a
per-tick work budget) writing into the cache directory, with the engine watching an
index generation counter and hot-swapping when it changes.

---

## 9. Answers to the specific questions

**Is it safe to continue bench testing?**
**Yes, with three preconditions.** The engine cannot transmit or touch RF/baseband
(§6.4) and the tap does not own the UART (§6.3), so the blast radius is GlassesUI and
the capture files. Before the next session:
1. Fix **P0-1** (frame-file lifecycle), or — as an interim — never restart the engine
   while GlassesUI is running: kill GlassesUI first, then the engine, then start them
   in that order. The patch note's "replace only the map-engine binary" instruction is
   unsafe as written.
2. Keep `app_monitor.sh` **running**, or accept that any GlassesUI crash is permanent
   until manual recovery. If the watchdog must be off, have the recovery command
   pasted and ready.
3. Expect **P0-3** to make MAVLink waypoint testing look broken. Fix it, or test
   waypoints with deliberately untrimmed v1 frames, or you will burn a session
   diagnosing a working transport.

**Is it safe to proceed to flight testing?**
**No.** Blockers: P0-1, P0-2 (either can take down the pilot-facing video/OSD surface
while the watchdog is off), P1-1 (position silently freezes 1.5–15 min in), P1-2 and
P1-3 (stale and silently destroyed tactical objects), P1-4 (hostile-acting contacts
drawn friendly), P1-5 (unauthenticated waypoint injection), P1-6 (map goes dark
outside a ~2.9 × 2.4 km box).

**Could any of this interfere with stock `ar_ldy_gnd`, GlassesUI, RF behaviour or
serial telemetry?**
* **RF / baseband: no.** Proven at binary level (§6.4). No RPC client, no
  `/dev/artosyn_sdio`, no ioctl, no transmit primitive in any of the four artifacts.
* **Serial telemetry: no consumption, but yes to corruption of the *capture*.** The
  UART is never opened, read, written or configured by our code (§6.3). But F-TAP-3
  (recycled fd), F-TAP-5 (`O_TRUNC`, shared path, fork/exec) and F-TAP-6 (spurious
  `-1`) are three distinct ways the tap can mislead the decoder or, in F-TAP-6's case,
  return an error to stock code.
* **`ar_ldy_gnd`: yes, narrowly.** F-TAP-6 is the only path that can return a wrong
  value to stock code; F-TAP-4 imposes a `readlink` syscall on its hot I/O path,
  potentially forever.
* **GlassesUI: yes, and this is the dominant risk.** P0-1 and P0-2 are independent
  crash paths, both proven. Additionally the overlay is already drawn above stock menu
  elements (handoff §14) and the shim blits on the Qt GUI thread.

**Should the split-engine architecture be retained?** **Yes.** It is correct and it is
the reason the crash surface is as small as it is. Its containment property is real
for engine *faults* — but note it was only ever tested against `SIGKILL`, and
`…GLASSESUI_UI_RENDERING…` §19 still lists crash isolation as IN PROGRESS. P0-1 and
P0-2 are defects in the *coupling* (file lifecycle, widget lifetime), not in the split.
Fix those and the containment claim becomes true as stated.

**Should the non-consuming UART mirror approach be retained?** **Yes, unreservedly.**
It is the right technique, the non-ownership claim is verifiable in the binary, and
using a raw `svc` for capture writes to avoid interposer recursion is a genuinely good
detail. Fix the bookkeeping (F-TAP-2/3/4/5/6); do not replace the approach.

**Which findings must be fixed before active MAVLink mission sync?**
Active sync means the engine must *transmit*, which **destroys the guarantee in §6.4**
— today the engine is structurally incapable of originating traffic, and adding
`sendto` removes the strongest safety property in the package. Before that:
1. **P1-5 (CRC validation)** — mandatory and first. Without it the engine would not
   only *act* on forged `MISSION_COUNT`/`MISSION_ITEM`, it would *reply* to forged
   requests, injecting traffic onto a bus shared with the flight controller.
2. **P0-3 (v2 zero-trim)** — a mission download stalls on the first trimmed item.
3. **P1-3 / P1-2 (slot partitioning, eviction)** plus explicit `MISSION_COUNT` and
   `MISSION_CLEAR_ALL` handling, or a re-download leaves stale items behind.
4. **F-MAV-3** — filter on `command` and `mission_type` before the fence and rally
   protocols start arriving.
5. Fix the sysid/compid choice explicitly and document it; a collision with the FC or
   GCS is a flight-safety event, not a bug.
6. Gate transmit behind a compile-time or config flag and re-state §6.4 accurately
   afterwards.

**Which findings must be fixed before KMZ import?**
1. **F-SQL-1/2/3** — the importer will clone this exact unvalidated-decode pattern.
   Fix the bounds checks and the 256×256 assumption first so the template is correct.
2. **P0-1** — import makes engine restarts frequent; the frame-file lifecycle must be
   safe before that becomes routine.
3. **F-DOS-1** and the allocation caps in 8.11 — same class of unbounded work.
4. Settle **8.1 (base CRS)** before writing a single line of compositor; it determines
   the whole coordinate path.

---

## 10. Suggested fix order

1. P0-1 frame-file lifecycle (engine `rename()` + shim `stat`/re-map/SIGBUS handler/stall detection)
2. P0-2 shim widget lifetime
3. P1-5 MAVLink CRC → then P0-3 v2 zero-trim (in that order)
4. P1-1 tap ring buffer → F-TAP-3/5/6 together (one tap patch)
5. P1-2 + P1-3 staleness and slot partitioning (one waypoint-model patch)
6. P1-4 affiliation dispatch
7. F-CRSF-1, F-COT-1/2/4/5, F-DOS-1
8. P1-6 moving tile window — flight prerequisite, largest change, highest regression risk; do it last and behind a flag
9. F-SUP-1 naming and a recorded build command — do this opportunistically at any point

---

## Appendix A — how to reproduce this review

```sh
unzip ASCENT_MAP_CLAUDE_REDTEAM_2026-09-15.zip -d rt
cd rt/ASCENT_MAP_REDTEAM_2026-09-15
sha256sum -c SHA256_MANIFEST.txt                       # 18/18 OK
unzip ASCENT_CRSF_WAYPOINTS_AND_KMZ_ARCHITECTURE.zip -d ../z1
unzip ASCENT_COT_SYMBOL_LABEL_PATCH.zip -d ../z2

# §1.3 correspondence: the DWP element size is the struct fingerprint
readelf -sW ascent_map_engine_crsf_waypoints | awk '$8=="DWP"'   # 720
readelf -sW ascent_map_engine_cot_symbols    | awk '$8=="DWP"'   # 1600
readelf -sW ascent_map_engine_crsf_waypoints | grep glyph5x7     # absent
aarch64-linux-gnu-gcc -O2 -nostdlib -fno-builtin -o t ../z1/ascent_map_engine_crsf_waypoints.c -lc
readelf -sW t | awk '$8=="DWP"'                                   # 720, no glyph table -> matches

# §1.4 semantic verification
aarch64-linux-gnu-objdump -d ascent_map_engine_cot_symbols > cot.dis
grep '#0xffffffd5' cot.dis            # CRC8 poly 0xD5
grep -E '0xd638|0xd738|0x9210' cot.dis # UDP 14550 / 14551 / 4242, byte-swapped
grep '#0x242' cot.dis                  # O_RDWR|O_CREAT|O_TRUNC on the frame file

# §7 regression surface
norm(){ tr ';' '\n' <"$1" | sed 's/^[ \t]*//;s/[ \t]*$//' | grep -v '^$'; }
diff <(norm ../z1/ascent_map_engine_crsf_waypoints.c) <(norm ../z2/ascent_map_engine_cot_symbols.c)
```

The parser harness (§T1–T13) and the frame-lifecycle reproducer (§P0-1) lift the
functions verbatim from the supplied source and compile for the host; both are
reproducible from the code quoted inline in the findings above.
