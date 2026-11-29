# Optional RC-channel map zoom — engineering design

Phase 2, 2026-09-16. **DESIGN ONLY. No RC-channel control is implemented in
this phase**, per the phase brief. What *is* implemented is the isolated
adapter boundary that such a control would write to, and it is deliberately
generic.

---

## 1. The boundary that exists today

The map engine does not know, and must never know, where a zoom request came
from. It exposes exactly one concept: **a desired zoom state**.

```
   RC channel    buttons    GUI control    script / SSH
        \           |            |            /
         \          |            |           /
          +---------+------------+----------+
                         |
                  ADAPTER (owns debounce, hysteresis, failsafe)
                         |
                  writes an ABSOLUTE desired state
                         |
                         v
              /tmp/ascent_map_zoom      "14"  or  "NORMAL"
                         |
                         v
              engine: zoom_control_poll()   every 250 ms
                         |
                         v
              a_tiles_request_zoom(clamped)  -> commit when settled
```

Two C entry points back it, for an adapter that prefers to link rather than
write a file:

```c
void a_tiles_request_zoom(a_tile_pager *p, int z);   /* absolute, clamped */
void a_tiles_zoom_in (a_tile_pager *p);              /* next level that EXISTS */
void a_tiles_zoom_out(a_tile_pager *p);
int  a_tiles_band_zoom(const a_tile_pager *p, int band);   /* band -> level */
```

### Why a file, and why absolute

* **No new capability surface.** The engine already has no `sendto`, no
  `connect`, no `ioctl`. Adding a control socket would widen that; a 24-byte
  read of a local path does not. `BUILD_ALL.sh` still fails the build if any
  forbidden import appears.
* **The engine never writes it.** It acts on a *change of content*, not on
  consuming a command, so the operation is idempotent and the engine's
  filesystem behaviour stays read-only.
* **Absolute, not relative.** Relative stepping needs state, and state needs an
  owner. The adapter is that owner — it is the thing that knows the channel
  was at 1700 µs last frame. Handing the engine "+" would split one state
  machine across two processes.

Accepted content:

| Content | Meaning |
|---|---|
| `12`, `14`, `16` … | absolute zoom level, clamped to the tileset |
| `REGION` `FAR` `MEDIUM` `NORMAL` `CLOSE` `DETAIL` | band, resolved against the tileset's actual levels |

Anything else is ignored. The value is clamped by `a_tiles_clamp()`, so an
adapter can never drive the engine to a level the database does not hold.

---

## 2. Source of RC channel data

Three candidates on this airframe, in order of preference.

### 2a. CRSF `RC_CHANNELS_PACKED` (0x16) — preferred

The engine already parses CRSF from the non-consuming `/dev/ttyS2` mirror ring
and already reads GPS frame type `0x02` from that stream, which was **observed
live on hardware**. Frame `0x16` carries 16 channels packed as 11 bits each in
22 bytes.

```
[addr][len][type=0x16][22 bytes: ch1..ch16, 11 bits each, LSB first][crc8]
```

Unpack:

```c
static au16 crsf_ch(const au8 *p, int i)      /* i = 0..15 */
{
    au32 bit = (au32)i * 11u;
    au32 idx = bit >> 3, off = bit & 7u;
    au32 v = (au32)p[idx] | ((au32)p[idx+1] << 8) | ((au32)p[idx+2] << 16);
    return (au16)((v >> off) & 0x7FFu);       /* 0..2047, 172..1811 typical */
}
```

CRSF ticks map to microseconds as `us = (ticks - 992) * 5 / 8 + 1500`, so the
usual 172/992/1811 correspond to about 988/1500/2012 µs.

**Cost:** the parser already walks these frames and discards them. Adding one
`type == 0x16` branch is a handful of lines inside existing, tested code.

**Unknown:** whether `0x16` is actually present on the mirrored direction on
this airframe. **Only GPS `0x02` has been observed.** The adapter must treat
its absence as "no RC control", not as an error. That is bench work.

### 2b. MAVLink `RC_CHANNELS` (65) / `RC_CHANNELS_RAW` (35)

Available if a MAVLink stream is present on UDP 14550. Values are already in
microseconds. Requires a `CRC_EXTRA` entry per message and is subject to the
same dialect caveat Phase 1 recorded for the mission messages.

### 2c. A separate adapter process

Reads RC by any means and writes `/tmp/ascent_map_zoom`. Needs no engine change
at all. **This is the recommended way to prototype**, because it can be
developed and abandoned without touching a binary that goes near GlassesUI.

---

## 3. Channel → band mapping

Use a **dedicated 6-position switch channel** if one is free; otherwise any
proportional channel. Map to bands, not to raw levels: the band set is stable
while the tileset's levels are not.

```
 µs   988      1160     1330     1500     1670     1840    2012
      |---------|--------|--------|--------|--------|--------|
band   REGION     FAR     MEDIUM   NORMAL    CLOSE    DETAIL
```

Six equal bins across the usable range:

```c
static int band_from_us(au16 us)
{
    if (us < 900 || us > 2100) return -1;          /* implausible */
    int b = ((int)us - 988) * A_ZOOM_BANDS / (2012 - 988);
    if (b < 0) b = 0;
    if (b >= A_ZOOM_BANDS) b = A_ZOOM_BANDS - 1;
    return b;
}
```

The band is then resolved by `a_tiles_band_zoom()` **against the tileset that
is actually loaded**, so the same switch position gives a sensible level on a
three-level tileset and on a six-level one. A stick position never names a
zoom the database does not have.

---

## 4. Hysteresis, deadband and debounce

Three separate mechanisms. All three are needed; none substitutes for another.

### 4a. Hysteresis on the band edges

A stick parked exactly on a boundary, or a switch with a noisy detent, would
otherwise oscillate between two bands forever — and every oscillation is a
zoom transition, a cache churn and a visible map change.

```
band N-1  |                    |  band N
          |<-- H -->|<-- H -->|
              exit      enter
```

**Leaving** a band requires crossing its boundary by `H` µs; **entering**
requires crossing by `H` in the other direction. Recommended `H = 40 µs`,
about 4 % of the 1024 µs span and comfortably outside typical RC noise of
±5–15 µs.

```c
/* cur_band is retained; only a crossing beyond the guard band changes it */
int raw = band_from_us(us);
if (raw < 0) return;                       /* implausible: ignore this sample */
if (raw == cur_band) { stable++; return; }
int edge_us = 988 + (raw > cur_band ? raw : cur_band) * (2012 - 988) / A_ZOOM_BANDS;
if (abs((int)us - edge_us) < H) return;    /* inside the guard band: no change */
```

### 4b. Debounce in time

A band must be held for `D` consecutive samples before it is acted on. At the
20 Hz engine input rate, `D = 6` is about 300 ms — long enough to reject a
knock or a servo glitch, short enough to feel immediate.

```c
if (raw != pending) { pending = raw; held = 0; }
if (++held < D) return;
cur_band = pending;
request_zoom(a_tiles_band_zoom(pager, cur_band));
```

### 4c. Rate limit on commits

Even with hysteresis and debounce, an operator sweeping the stick end to end
would request every band in turn. Enforce a **minimum 500 ms between accepted
zoom changes** and always act on the *latest* band when the interval expires,
never on the queue of intermediate ones. Sweeping from REGION to DETAIL then
costs one transition, not five.

### 4d. Why zoom thrashing matters here specifically

Each committed change invalidates the working set: the new level's tiles are
not cached, so `prepare()` spends its whole budget reloading, and the pager
holds the old level until the new one settles. Thrashing therefore shows up as
a map that is permanently one level behind the switch. The engine's own
`commit_wait_max` bounds each transition, but it cannot fix a control source
that changes its mind ten times a second — that is the adapter's job.

---

## 5. Behaviour on signal loss

**Hold the last commanded zoom. Do not reset, do not re-centre, do not blank.**

| Event | Behaviour |
|---|---|
| RC frames stop arriving | keep the current zoom indefinitely |
| Channel reads implausible (<900 or >2100 µs) | ignore the sample entirely |
| Failsafe value observed | **ignore** — see below |
| Adapter process dies | file stops changing; engine keeps the last state |
| Control file deleted | engine keeps the last state |

The rationale is that map zoom is **not** a flight control. A link loss is
exactly when the operator most needs the picture to stay as they left it. A
failsafe-driven jump to REGION at the moment of a link problem would be
actively harmful.

Many receivers drive channels to a configured failsafe position on link loss,
which is indistinguishable from a deliberate stick movement by value alone.
The adapter must therefore gate on the **link-status flag**, not on the channel
value: CRSF `LINK_STATISTICS` (0x14) carries uplink RSSI and link quality.
**When link quality indicates failsafe, stop consuming the channel entirely**
rather than trusting the number it reports.

### Default zoom

At startup, before any RC sample is trusted:

1. `ASCENT_MAP_ZOOM` if set, clamped; else
2. the tileset's **most detailed** level (`zmax`).

Rationale for `zmax`: it is what the hardware-proven build effectively showed
(z15 was its only level), and starting detailed and zooming out is a more
natural recovery than the reverse.

---

## 6. Override precedence

More than one source may be active. Precedence, highest first:

| Rank | Source | Wins until |
|---|---|---|
| 1 | Explicit operator action (GUI, button, written file) | a timeout (suggest 30 s) elapses with no further action |
| 2 | RC channel | — |
| 3 | `ASCENT_MAP_ZOOM` startup default | the first source above acts |

**A deliberate action must not be immediately undone by a stick that has not
moved.** Without rank 1, an operator who selects DETAIL in a GUI would see it
reverted on the very next RC sample, because the stick still says NORMAL.

The suggested implementation keeps the whole precedence rule **in the adapter**:
it observes both sources, applies the timeout, and writes one absolute value.
The engine continues to see exactly one desired state and stays free of
policy — which is the property this whole boundary exists to preserve.

If a future design really needs precedence inside the engine, it should arrive
as an explicit `(source, priority, value)` tuple rather than as an implicit
last-writer-wins race between two writers of the same file.

---

## 7. Clamping is not the adapter's job

The adapter may request any level. `a_tiles_clamp()` is applied inside the
engine and is the single place that knows what the tileset holds:

```
tileset z12..z16, adapter asks for z18  ->  16
tileset z12,13,16, adapter asks for z14 ->  16   (snap up to a level that exists)
no tileset at all                       ->  request ignored, NO MAP DATA HERE
```

An adapter that duplicated this would go stale the moment the map database was
replaced. `tile_zoomclamp` in the STAT block counts how often it fires, which
is also how a bench spots an adapter mapping onto levels that do not exist.

---

## 8. Suggested implementation order

1. **Observe first.** Confirm CRSF `0x16` is present on the mirrored direction
   at all, by counting frames in the existing parser and logging the count.
   If it is absent, 2c is the only route and everything below changes.
2. **Adapter as a separate process.** Read RC, apply §4, write
   `/tmp/ascent_map_zoom`. No engine change; nothing near GlassesUI.
3. **Bench it** against `VRX_FLICKER_BENCH_PLAN.md` step I (repeated zoom in
   and out) with a real stick, watching `tile_zoomcommit` and `tile_zoomclamp`.
4. **Only then** consider folding it into the engine, and only if the separate
   process proves inadequate. The isolation is worth more than the process
   saved.

Nothing in this document should be implemented in the same change as a
GlassesUI-side modification.
