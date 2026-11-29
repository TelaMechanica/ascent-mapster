# Build

## Quick start

```sh
./BUILD_ALL.sh      # builds bin/ for AArch64 and runs the capability check
./RUN_TESTS.sh      # host regression suite, ASan + UBSan, ~6 minutes
./RUN_TESTS.sh full # adds the soak and a 6-seed fuzz, ~20 minutes
```

Both scripts are self-contained. No hardware, no network, no root.

`RUN_TESTS.sh` regenerates the Phase 2 tile fixtures only if they are missing
(`tests/make_tile_corpus.py`, needs `python3` with `sqlite3`). They are shipped
in `test_corpus/` and are deterministic, so a normal run never rewrites a file
the manifest covers.

## Toolchain

| | |
|---|---|
| Cross compiler | `aarch64-linux-gnu-gcc` **13.3.0** (Ubuntu 13.3.0-6ubuntu2~24.04.1) |
| Host compiler | `gcc` **13.3.0**, same package set |
| Binutils | `aarch64-linux-gnu-ld` 2.42 |
| Build host | x86-64 Linux (Ubuntu 24.04 under WSL2) |
| Target | AArch64 / RK3568, glibc, Linux |
| Fixture generator | `python3` with the `sqlite3` module (3.45.1 used here) |

Override the cross prefix with `CROSS=`:

```sh
CROSS=aarch64-none-linux-gnu- ./BUILD_ALL.sh
```

## The one source set, compiled two ways

Everything under `src/` is compiled **twice, unchanged**:

* for AArch64 with `-nostdlib -ffreestanding`, producing `bin/`
* for the host with normal libc, ASan and UBSan, producing the test binaries

That is deliberate and it is the reason the host tests are worth anything: a
passing test exercised the same translation unit that is in the shipped binary,
not a reimplementation of it. The only thing that differs is `src/ascent_sys.h`,
which under `-DASCENT_HOSTED` includes the real libc headers and otherwise
declares the same functions itself.

Consequence: **no file under `src/` may include a libc header.** Add what you
need to `ascent_sys.h` instead.

## Flags, and why

```
-O2 -std=gnu11 -ffreestanding -fno-builtin-memcpy
-mno-outline-atomics -fvisibility=hidden
-ffunction-sections -fdata-sections
-Wall -Wextra -Werror -Wno-unused-function

link: -nostdlib -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--build-id=none
      engine only:  -Wl,-pie -Wl,-e,_start -lc
```

| Flag | Why it is not optional |
|---|---|
| `-nostdlib` + hand-written `_start` | Carried over from the hardware-proven POC. It keeps the shipped binaries independent of this cross toolchain's crt objects and glibc version, which we cannot match against the VRX exactly. The engine still links `libc.so.6` dynamically and uses the standard interpreter, exactly as the proven `aca01d4b…` build did. **Do not "fix" this by linking normally without re-proving it on hardware.** |
| `-mno-outline-atomics` | Without it GCC emits `__aarch64_ldadd8_sync` and friends from libgcc. `-nostdlib` does not provide them, and the preload libraries would carry unresolvable symbols into `ar_ldy_gnd` and GlassesUI. |
| `-fvisibility=hidden` | The preload libraries must not shadow unrelated symbols inside the stock processes. Only the interposers and the constructor are exported. |
| `--gc-sections` | Drops unused module code, which is what keeps the tap's import list down to three symbols. |
| `-z max-page-size=4096` | The AArch64 linker defaults to 64 KiB segment alignment, which inflates the files roughly fivefold for no benefit on a 4 KiB-page target. |
| `-Werror` | Every warning in this tree has been fixed rather than suppressed. Two real bugs were found this way. |

## What `BUILD_ALL.sh` asserts

After linking it checks each artifact and **fails the build** if any of these
is violated:

* correct ELF machine (AArch64) and type
* no import of `sendto`, `connect`, `send`, `sendmsg`, `ioctl`, `tcsetattr`,
  `tcgetattr`, `cfsetospeed`, `cfsetispeed`
* no `/dev/tty*` string in anything except the mirror tap, where `/dev/ttyS2`
  is present only as a comparison target for `readlink` and `open`

The first check is the machine-verifiable form of "this cannot originate network
traffic, cannot reach the AR8030 RPC on port 50000, and cannot configure a
serial port". Re-run it after any change:

```sh
./BUILD_ALL.sh | sed -n '/capability surface/,/sizes/p'
```

## Reproducibility

`--build-id=none` is set and there are no `__DATE__`/`__TIME__` macros, so two
builds on the same toolchain produce byte-identical output. Verify:

```sh
./BUILD_ALL.sh && sha256sum bin/* > /tmp/a
./BUILD_ALL.sh && sha256sum bin/* > /tmp/b
diff /tmp/a /tmp/b && echo REPRODUCIBLE
```

**This is same-toolchain reproducibility only.** A different GCC version will
produce different bytes. `PROVENANCE.md` records the exact compiler for every
shipped artifact so a reviewer can reproduce it or explain a difference.

## Layout

```
src/            production sources; compiled for BOTH targets
  ascent_types.h      fixed-width types, freestanding primitives
  ascent_sys.h        the ONLY place the OS is named
  ascent_geo.*        strict decimal parsing, WGS84 validation
  ascent_crsf.*       CRSF byte-stream parser
  ascent_mavlink.*    MAVLink v1/v2 parser, CRC + zero-extension
  ascent_cot.*        CoT element scanner, ISO-8601, entity decoding
  ascent_objects.*    partitioned object store, expiry, mission generations
  ascent_symbols.*    affiliation classification and symbol style
  ascent_render.*     clipped primitives, glyphs, symbols, projection
  ascent_sqlite.*     bounds-checked read-only tile reader
  ascent_ring.*       telemetry ring (tap <-> engine)
  ascent_frame.*      shared-frame producer/consumer
  ascent_tap_core.*   descriptor lifecycle for the mirror
  ascent_map_engine.c       the engine   -> bin/ascent_map_engine
  ascent_frame_overlay.c    the shim     -> bin/libascent_frame_overlay.so
  ascent_uart_mirror_tap.c  the mirror   -> bin/libascent_uart_mirror_tap.so
tests/          host suites; link the same src/*.c
test_corpus/    replayable inputs; see its README for REAL vs SYNTHETIC
bin/            shipped AArch64 artifacts
build/host/     test binaries and logs (generated)
docs/           the originating red-team report and symbology notes
```


---

# Phase 2 runtime configuration

Every value below has a safe default. Nothing needs to be set for the package
to run as intended; these exist so the bench can sweep the flicker parameters
without a rebuild.

## Engine (`ascent_map_engine`)

| Variable | Default | Range | Effect |
|---|---|---|---|
| `ASCENT_MAP_HZ` | `10` | snaps to 5/10/15/30 | Render and publish cadence. Independent of telemetry rate. |
| `ASCENT_MAP_ZOOM` | tileset max | clamped | Starting zoom level. |
| `ASCENT_TILE_SLOTS` | `48` | 8–256 | Decoded-tile cache slots. 256 KiB each, so the default is 12 MiB and the ceiling is 64 MiB. |
| `ASCENT_TILE_LOADS` | `6` | 1–64 | SQLite lookups + decodes per rendered frame. Lower it if `us_prepare_max` approaches the frame period. |
| `ASCENT_TILE_PREFETCH` | `1` | 0/1 | One-tile border prefetch. |
| `ASCENT_MAP_STATS` | `1` | 0/1 | Emit the tile STAT block every 30 s. |
| `ASCENT_CRSF_ADDR_ANY` | unset | `1` | Phase 1 rollback: disable the CRSF address filter. |
| `ASCENT_CRSF_RING` | TX | `rx` or a path | Phase 1: which mirror direction carries CRSF. |

Zoom at runtime: write an absolute level or a band name to
`/tmp/ascent_map_zoom`.

```sh
echo 14       > /tmp/ascent_map_zoom
echo NORMAL   > /tmp/ascent_map_zoom
```

The engine polls it every 250 ms, acts on **change of content**, never writes
it, and clamps the result to what the tileset holds. See `RC_ZOOM_DESIGN.md`.

## Shim (`libascent_frame_overlay.so`)

| Variable | Default | Range | Effect |
|---|---|---|---|
| `ASCENT_OVERLAY_HZ` | `15` | snaps to 5/10/15/30 | Overlay tick rate. |
| `ASCENT_OVERLAY_FMT` | `rgb32` | `rgb32`/`argb32` | **Rollback for the Phase 2 opaque-composition change.** |
| `ASCENT_OVERLAY_X` / `_Y` | `0` / `0` | 0–8192 | Overlay position in the parent. |
| `ASCENT_OVERLAY_MINW` / `_MINH` | `640` / `360` | 0–8192 | Popup filter floor. `0` disables the filter. |
| `ASCENT_OVERLAY_STABLE` | `3` | 1–240 | Ticks a new window must persist before adoption. |
| `ASCENT_OVERLAY_CAP` | `64` | 1–100000 | Hard rebuild cap. |
| `ASCENT_OVERLAY_RAISE_MS` | `2000` | 0–3600000 | Z-order re-raise interval; `0` disables. |
| `ASCENT_OVERLAY_STALE_MS` | `1500` | 200–60000 | Age before `MAP STALE`. |
| `ASCENT_OVERLAY_STATS_MS` | `30000` | 0–3600000 | STAT block interval; `0` disables. |

An unparsable value falls back to the default rather than to zero, and every
value is clamped, so a typo cannot produce a runaway repaint loop.

## New source files in Phase 2

| File | Links into | Purpose |
|---|---|---|
| `src/ascent_tiles.{h,c}` | engine, tests | Tile scheme math, zoom discovery and clamping, LRU cache, viewport composition, scale bar |
| `src/ascent_overlay.{h,c}` | engine, shim, tests | Overlay target policy, repaint decision, update cadence |

The shim gained `ascent_overlay.c` and one new dynamic import, `getenv`. The
capability check in `BUILD_ALL.sh` is unchanged and still passes: no `sendto`,
`connect`, `send`, `sendmsg`, `ioctl` or any `tc*`/`cfset*` in any artifact, and
no `/dev/tty` reference outside the UART tap.
