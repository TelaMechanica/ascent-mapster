# Import provenance — Phase2B runtime into git

Until 2026-09-30 the authoritative Ascent VRX Max map runtime existed **only** as
a folder in Windows Downloads, despite having already passed hardware milestones.
This file records exactly what was imported and from where, so the lineage is not
lost again.

**Nothing was modified during import.** No reformatting, no cleanup, no history
rewrite. The tree here is byte-identical to the package that produced the
hardware-tested binaries, and its own `SHA256_MANIFEST.txt` still verifies
142/142 after the copy.

## Source of this import

```
/mnt/c/Users/<user>/Downloads/ASCENT_MAP_PHASE2B_SHIM_DISPLAY_FIX_2026-09-18.zip
sha256  07175d12aac266a941843d339579dade982b7a97c01a622df0ef72d3b7c300b6
```

## The hardware-tested binaries

These three are the artifacts that ran on the physical rooted Ascent VRX Max. They are
committed as-is, not rebuilt, because a rebuild on a different toolchain would
produce different bytes and break the link to the bench results.

| Artifact | SHA-256 |
|---|---|
| `bin/ascent_map_engine` | `78cc0b3248cf22be23b0d79ff5b9ea7154fca2d6febd1b1a401d506d869e805a` |
| `bin/libascent_frame_overlay.so` | `db0a5dc1f6f1ef5c4ae85dd5ccce5c6c20ed399ab561b7f22c37094d962dd942` |
| `bin/libascent_uart_mirror_tap.so` | `35b27ea25dc1189bedacfcf15b4193103092bec0cb66421b2e0b3c62e9b5b4b7` |

The engine binary `78cc0b32…` is **unchanged since Phase2A** and is byte-identical
to the copy in `ASCENT_PHASE2B_BENCH_FILES/` (2026-09-20), which is the set that
was actually taken to the bench. The shim `db0a5dc1…` is likewise byte-identical
to `ASCENT_PHASE2B_BENCH_FILES/libascent_frame_overlay_phase2b.so`.

## Lineage

Every step below is a package in Downloads. Only the last one is imported here;
the rest are recorded so the chain is traceable.

| Date | Package | What it changed |
|---|---|---|
| 2026-09-15 | `ASCENT_MAP_CORRECTIVE_2026-09-15` | Red-team corrective pass. Frame lifecycle, Qt lifetime, MAVLink CRC + v2 trim, ring IPC, object store, symbology. |
| 2026-09-16 | `ASCENT_MAP_PHASE2_PAGING_FLICKER_2026-09-16` | Dynamic tile paging, bounded tile cache, zoom discovery, flicker work. |
| 2026-09-16 | `ASCENT_PHASE2_VRX_BENCH_KIT_2026-09-16` | Bench kit for the above. |
| 2026-09-17 | `ASCENT_MAP_PHASE2A_QT_SYMBOL_FIX_2026-09-17b` | Removed the three const `QImage` accessors that caused `ENGINE FAIL Qt symbols`; dimensions now come from the tile's own JPEG/PNG header (`ascent_imghdr.c`). **Engine `78cc0b32…` dates from here.** |
| 2026-09-18 | `ASCENT_MAP_PHASE2B_SHIM_DISPLAY_FIX_2026-09-18` | **This import.** Shim-only: fixed the stale `QImage::bits()` pointer so the display actually refreshes. |
| 2026-09-20 | `ASCENT_PHASE2B_BENCH_FILES` | Binaries only, no source. Byte-identical to this tree's `bin/`. The set taken to the bench. |

## Hardware status carried in with this import

From the package's own `PROVEN_STATE.md` and `VRX_RETEST.md`, not re-asserted here:

* **Gate 1 PASSED on hardware** (2026-09-17) — engine starts, Qt gate passes,
  SQLite exposes z12–z15, zoom commits, and published pixels genuinely differ per
  zoom level (two distinct pixel-only SHA-256s captured).
* **Gate 2** — the shim display fix. Addressed by `db0a5dc1…`; see
  `SHIM_DISPLAY_FIX.md` and `VRX_RETEST.md`.

## Not imported

`build/host/` — generated test binaries and logs. Regenerate with `./RUN_TESTS.sh`.

## Where work continues

Track: **VRX map runtime**, branch `vrx/map-runtime`, worktree
`/home/<user>/ascent-vrx-map`. This is a third track alongside Ascent Control
(`master`) and 19.2.5 firmware (`firmware/19-2-5-track`); see CLAUDE.md
"One worktree per track".
