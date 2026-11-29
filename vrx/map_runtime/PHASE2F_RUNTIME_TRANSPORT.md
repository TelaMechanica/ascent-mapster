# Phase2F — proven controls unified under the runtime bridge — **HARDWARE-PROVEN** 2026-10-03

| Artifact | SHA256 |
|---|---|
| engine | `e51d333265bb39548951fbd9f4e0dc77686d27f1bb739b377800b628bba08ebb` |
| shim | `ee9bef37ed4eb660d675206dd8043c4cae557155c57768e7388fbd96e7242d7a` |
| bridge v0.2.0 | `2d9305d6ff082245dd8f9c3fd7ada091d7329d59a4e5a93f7632241fcdc54118` |
| uart tap (unchanged) | `35b27ea25dc1189bedacfcf15b4193103092bec0cb66421b2e0b3c62e9b5b4b7` |

Rollback sets, all hardware-proven and preserved in git:
Phase2E `7211d573…` + `c9b6d861…` · Phase2D `78cc0b32…` + `ff88813f…` ·
Phase2C-rev shim `0ae982b9…`.

**Engine and shim remain a versioned pair (frame contract v3).** Deploy both or
roll back both.

## Merge

`191c12b` (bridge) and `d9f21a3` (comm truncation) merged from master. The two
lines touch disjoint paths — neither commit modifies anything under `vrx/` — so
this was a reconcile, not an integration. Branch is now 15 ahead, 0 behind.

## What was added, and what was deliberately not

Three commands, wired to mechanisms already proven rather than reimplementing
geometry:

| Command | Mechanism | Proven by |
|---|---|---|
| `set_widget_position` | `/tmp/ascent_overlay_geom`, shim polls 4 Hz | Phase2D |
| `set_widget_size` | `/tmp/ascent_map_size`, engine polls 2 Hz | Phase2E |
| `set_widget_geometry` | both, size first then position | — |

`set_widget_geometry` is the atomic primitive; the other two are the same
handler with one half absent.

**Ordering inside the atomic call is deliberate: size is written first,
position second.** The shim re-applies position on a geometry change, so
writing position last means the final state is correct whichever reader wins
the race.

### Live resize without restarting anything

The engine owns the producer lifecycle, so a size change is handled there
rather than by having the transport restart the process. It is delivered the
way Phase2E proved a resize travels — as a **new producer instance** — so the
consumer follows it through the `instance_id` path that already exists.
Nothing resizes a live mapping under a reader.

`size_control_poll()` opens the new producer **before** closing the old one.
`open_sz` builds a private temp file and renames, so it does not need the old
one gone first, and a failed resize leaves a working producer instead of an
engine with nowhere to draw.

### Capabilities are no longer compiled in

Bridge v0.1.0 hardcoded:

```
"supports_widget_position":false,
"supports_widget_resize":false,
"supports_menu_aware_overlay":false
```

Phase2C and Phase2D then proved two of those true on hardware, leaving the
transport asserting the opposite of the truth. A compiled-in capability list is
**stale by construction** — it describes the day it was written, and would have
gone stale again at the next phase.

The shim now publishes `/tmp/ascent_overlay_status` every 2 s with what it
actually resolved (`cap_position`, `cap_resize`, `cap_menu_aware`,
`menu_mechanism`) and its live state (geometry, attachment, hidden, counters).
The bridge derives the three flags from it.

**An absent or stale shim yields false for all three** — and the reply says
that means *unknown*, not unsupported. Freshness window is 15 s against a 2 s
write cadence. Flags the hardware has not demonstrated — `supports_map_datasets`,
`supports_opacity` — stay hardcoded false.

### Fail-closed, not fake

The geometry commands refuse with `CAP_UNAVAILABLE` when the shim does not
report the capability, because a control that writes a file nothing reads is
precisely the fake live control the brief forbids. A half-specified geometry is
refused (`GEOMETRY_PARTIAL`) rather than completed by guesswork — inventing the
missing half would move the widget somewhere nobody asked for. The specific
fault is diagnosed before the general one.

## Acceptance — all on hardware

| Check | Result |
|---|---|
| `set_map_zoom` 13 | PASS — `DETAIL Z15`/200 M → `FAR Z13`/1 KM on screen |
| `set_widget_position` 1240,680 | PASS — 0.96 |
| `set_widget_size` 800×450 | PASS — 0.98 |
| `set_widget_geometry` 100,80,480×270 | PASS — 0.94 |
| GlassesUI restart | none (30370 throughout) |
| map-engine restart | none (21636 throughout) |
| `ar_ldy_gnd` restart | none (603 throughout) |
| stock menu hides map | PASS |
| map returns after menu | PASS |
| CoT `:4242` | PASS — `cot_accepted=5` |
| SIGBUS | 0 |
| torn frames | `torn_retries=0 torn_giveups=0 seq_regress=0` |
| visible corruption | none observed |

```
map_hides=1  map_shows=1  vis_foreign_peak=86  vis_baseline=1
popup_detects=0  modal_detects=0  menu_false_positives=0
geom_applies=9  status_writes=45  status_fails=0  posts_dropped=0
engine: resizes=2  resize_rejects=0
```

Capability state after validation, read from the live unit:

```
supports_custom_widgets      true
supports_dynamic_zoom        true
supports_widget_position     true
supports_widget_resize       true
supports_menu_aware_overlay  true
supports_map_datasets        false
supports_opacity             false
runtime_reporting            true
```

## An unplanned result worth keeping

Position was set to (1240,680), then size to 800×450. The shim re-clamped to
**(1120,630)** — exactly `1920-800, 1080-450` — because the widget no longer fit
at the old origin. Phase2D's bounds logic composed correctly with a Phase2E
resize with neither aware of the other. Not designed; observed.

## Test changes, and why two were rewritten rather than deleted

Three bridge tests failed on the intentional contract change. Two encoded real
safety properties and were rewritten against the new design:

* **Writable-path allowlist.** Previously "the only `O_WRONLY` open is
  `ZOOM_PATH`". There are now three control files and a single `write_ctl()`
  writer, so the test pins the constants `write_ctl()` is called with
  (`ZOOM_PATH`, `SIZE_PATH`, `GEOM_PATH`) and asserts no second writable
  `open()` exists anywhere in the file. The property — writable paths are a
  fixed compile-time allowlist, never caller-supplied — is preserved.
* **Capability declaration.** Previously "these three flags are literally
  `:false`". Now: the flags are formatted from runtime values, each derived
  from a named `status_flag()` key, absent status reads false, and the
  undemonstrated flags remain hardcoded false.

The third was a genuine behaviour change: `set_widget_geometry` is no longer an
unknown command, so a malformed call returns a specific geometry error instead
of `CMD_UNKNOWN`.

Bridge: 41 passed, 27 subtests. Map runtime: 17 suites, 0 failures.

## Known, and not a defect

`engine_running` reads **false** in bridge replies during this bench because the
test binary is named `engine_p2f`; the bridge looks for `ascent_map_engine` in
`/proc`. In production the name matches. Recorded so it is not later read as a
real negative.

## Bench procedure note

`app_monitor.sh` restarts GlassesUI after 3 consecutive misses (~3 s), which is
exactly the length of a `killall` + settle. It raced a swap during this phase
and slipped a **stock** GlassesUI into the gap; several steps were then spent
inspecting the wrong process and briefly suspecting the shim would not load.
**Stop the supervisor across a shim swap and restart it afterwards.**

## Not proven

* Ascent Control driving any of this end to end — that is Phase2G.
* Sizes above 1024×576; 1920×1080 in particular remains untested and carries
  materially higher tmpfs/RAM cost.
* Repeated resize cycles beyond those performed here.
* Behaviour with an aircraft connected and live video.
* Persistence: every control file and binary lives in `/tmp` and does not
  survive a reboot. That is Phase2I.
