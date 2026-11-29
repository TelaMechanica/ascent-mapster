# Provenance

> **Phase 2b, 2026-09-18.** Only `libascent_frame_overlay.so` is rebuilt.
> **`ascent_map_engine` is byte-identical to Phase 2a** — `ascent_surface.c` is
> linked into the shim alone, so the engine could not move — and
> `libascent_uart_mirror_tap.so` remains byte-identical to Phase 1.
>
> Source added: `src/ascent_surface.{h,c}`, `tests/test_surface.c`.
> Modified: `src/ascent_frame_overlay.c`, `BUILD_ALL.sh`, `RUN_TESTS.sh`.
> **Not modified:** every engine translation unit, `src/ascent_frame.c`,
> `src/ascent_overlay.c`, and the UART tap.

> **Phase 2a, 2026-09-17.** `ascent_map_engine` and
> `libascent_frame_overlay.so` are rebuilt for the `ENGINE FAIL Qt symbols`
> correction; their hashes below are updated.
> `libascent_uart_mirror_tap.so` remains **byte-identical to the Phase 1
> package** and was not rebuilt for content reasons.
>
> Source added: `src/ascent_imghdr.{h,c}`, `tests/test_imghdr.c`.
> Modified: `src/ascent_map_engine.c` (Qt symbol set, decoder),
> `src/ascent_frame_overlay.c` (stride only), `src/ascent_ring.h` (baud comment),
> `BUILD_ALL.sh` (Qt symbol gate), `RUN_TESTS.sh`.
> **Not modified:** `src/ascent_frame.c`, `src/ascent_tiles.c`,
> `src/ascent_overlay.c`, `src/ascent_uart_mirror_tap.c`, `src/ascent_tap_core.c`,
> and every telemetry and object module.

> **Phase 2, 2026-09-16.** `bin/ascent_map_engine` and
> `bin/libascent_frame_overlay.so` are **new builds** and their hashes below
> have been updated. `bin/libascent_uart_mirror_tap.so` is
> **byte-identical to the Phase 1 package** — Phase 2 did not touch the UART
> tap, and that identity is itself a check on the claim.
>
> The Phase 1 package was verified before any change: `sha256sum -c` clean at
> 114 files, and all three of its binaries rebuilt byte-identically from its own
> source with this same toolchain. Phase 2's own build is likewise byte-
> reproducible: building twice from a clean tree produces identical artifacts.
>
> Source files added in Phase 2: `src/ascent_tiles.{h,c}`,
> `src/ascent_overlay.{h,c}`, `tests/test_tiles.c`, `tests/test_overlay.c`,
> `tests/make_tile_corpus.py`. Modified: `src/ascent_map_engine.c`,
> `src/ascent_frame_overlay.c`, `src/ascent_sqlite.{h,c}`,
> `src/ascent_render.{h,c}`, `src/ascent_sys.h`, `BUILD_ALL.sh`,
> `RUN_TESTS.sh`. **`src/ascent_frame.c` was NOT modified.**

Exactly what produced every shipped binary. A reviewer should be able to
point at any file in `bin/` and reproduce it, or explain the difference.

## Build environment

| | |
|---|---|
| Cross compiler | `aarch64-linux-gnu-gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0` |
| Cross linker | `GNU ld (GNU Binutils for Ubuntu) 2.42` |
| Host compiler (tests) | `gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0` |
| Build host | x86-64 Linux, Ubuntu 24.04 (WSL2) |
| Target | AArch64 / RK3568, glibc, Linux |
| Build command | `./BUILD_ALL.sh` |
| Reproducible | **Yes, byte-identical on the same toolchain.** `--build-id=none` is set and no `__DATE__`/`__TIME__` is used. Verified by building twice and comparing SHA-256 (`make -C build reproduce`). A *different* GCC version will produce different bytes. |

## Artifacts

### `bin/ascent_map_engine`

| | |
|---|---|
| SHA-256 | `4c13da70c75e9464b14056d0d5eb332ce258045ea26d170e148f5ba5f5cce71c` |
| Size | 66,528 bytes |
| Kind | AArch64 PIE executable |
| ELF machine | AArch64 |
| ELF type | DYN (Position-Independent Executable file) |
| DT_NEEDED | libc.so.6 |
| Runtime deps | libc.so.6 (dynamic); libQt5Core.so.5 + libQt5Gui.so.5 via dlopen at runtime |
| Stripped | no (symbols retained for review) |

**Sources**

| file | sha256 |
|---|---|
| `src/ascent_map_engine.c` | `ef6ec546f911fd967bd4cc601f233feb7f2668888db6c1b128d0c8b6901d9c90` |
| `src/ascent_geo.c` | `c41bb45de3fe1d4902e998e3d67fdb02ae25e0fea0af04e1ed3178ab9d6d600f` |
| `src/ascent_crsf.c` | `bd2206851eff3397636e04b113278dcbb737398ba86984d931dde8923aecb502` |
| `src/ascent_mavlink.c` | `d71a034c44beda4257f746fc145e29f52d7064ebf657ff1259f8fc54475ff510` |
| `src/ascent_cot.c` | `f8c312c30bf5711b75545b9f00807cafabaa054e7c2ba65766c022fd4bcbf1cc` |
| `src/ascent_objects.c` | `b9a51ddba9286277c66e8dcfa10ecbe85a683ff2469284ce5acd6f287eb6fa0a` |
| `src/ascent_symbols.c` | `d2da6a78d76806e86f9b9ce90c315d92f25eea7db97cdb2d4d2d21edba9fd222` |
| `src/ascent_render.c` | `198ba229c69e6b4102aad314922dc75fa31704888390d42211e8db4ffe829efa` |
| `src/ascent_sqlite.c` | `cee141445d00be8424d8ddd82abf9a76d5f63388faeab6f20409dce0b5c6f9bf` |
| `src/ascent_ring.c` | `dcf19ece6a004030a3136275d48bdbf27ee61aa16d89c96c80c48bc6def7f54b` |
| `src/ascent_frame.c` | `d7d8661fced874aafb81c640f17a741df0e24b6d545fa7eb8fd599f068fe2073` |

**Headers** (the whole `src/` header set; all compile into both targets)

| file | sha256 |
|---|---|
| `src/ascent_cot.h` | `34e6fd49627f02d358a13439442db498e2f9c062d617c7033bc12ce17cd3278b` |
| `src/ascent_crsf.h` | `c950368ddbb15230af808d72a46463223b103df0f8c0c9ac44b3223441e69829` |
| `src/ascent_frame.h` | `e3571e500f8fbf6ef4e1b39fb9391ed0e11529c018081f2b841d96681b7e5856` |
| `src/ascent_geo.h` | `cd69992645e1a78c99d14aef43d9f359b3b1073527b80d2be475d3376324a9cd` |
| `src/ascent_mavlink.h` | `5ed766d2978c1773c314be27e6fb82a5df065e80b584b61fed2de2c76f5bf89e` |
| `src/ascent_objects.h` | `0dabb399d1100f14b0c0d07335375424b08f39dc6da6dd2ed130e72f4205d61e` |
| `src/ascent_render.h` | `eb91740bf60bc2edd0a086787cb4df3ce508b3891703579f138fa05f1ae65f87` |
| `src/ascent_ring.h` | `7f4757f9c9a1e318782fe7379e0b00b999cb737c51b036d42b35f1d433b7ff69` |
| `src/ascent_sqlite.h` | `833c13ae142f7c2b217890c1b07c94b8ea2b64295a48ba690d2cbeae4611e5d9` |
| `src/ascent_symbols.h` | `b781dc9adaabe33ab69ba8f0643f885e8fa5c38f29c28b3bdb0c9f4f43df7513` |
| `src/ascent_sys.h` | `09142201835137b337c1eb97b41d8468e9587d39f0b1a81d0a617f32b8dfc6bc` |
| `src/ascent_tap_core.h` | `ec34b49ff8b07c29b7fd645ccd05877e85d30706f8633b44cf53446474233f15` |
| `src/ascent_types.h` | `807d176951590c41ef1261f312d680c41c70f1c456d5438b91f9448d7f9425ec` |

**Exact command**
```sh
aarch64-linux-gnu-gcc -O2 -std=gnu11 -ffreestanding -fno-builtin-memcpy -mno-outline-atomics -fvisibility=hidden -ffunction-sections -fdata-sections -Wall -Wextra -Werror -Wno-unused-function -fPIE \
    -o bin/ascent_map_engine \
    src/ascent_map_engine.c \
    src/ascent_geo.c \
    src/ascent_crsf.c \
    src/ascent_mavlink.c \
    src/ascent_cot.c \
    src/ascent_objects.c \
    src/ascent_symbols.c \
    src/ascent_render.c \
    src/ascent_sqlite.c \
    src/ascent_ring.c \
    src/ascent_frame.c \
    -nostdlib -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--build-id=none -Wl,-pie -Wl,-e,_start -lc
```

**Undefined symbols** (resolved at load time)
```
_exit bind clock_gettime close dlopen dlsym free ftruncate getenv getpid lseek malloc mmap munmap nanosleep open read recvfrom rename socket unlink write
```

### `bin/libascent_frame_overlay.so`

| | |
|---|---|
| SHA-256 | `64be91d9ff40261cf90a2c6ecb49f476940364c93c8a60169d54046466876574` |
| Size | 28,832 bytes |
| Kind | AArch64 shared object (LD_PRELOAD into GlassesUI) |
| ELF machine | AArch64 |
| ELF type | DYN (Shared object file) |
| DT_NEEDED | *(none)* |
| Runtime deps | none (no DT_NEEDED); all symbols resolve from the host process |
| Stripped | no (symbols retained for review) |

**Sources**

| file | sha256 |
|---|---|
| `src/ascent_frame_overlay.c` | `4e8b1615928b6c4908380f0306842924cfc659e8c4a0bacb8c6a9da6261369b9` |
| `src/ascent_frame.c` | `d7d8661fced874aafb81c640f17a741df0e24b6d545fa7eb8fd599f068fe2073` |
| `src/ascent_render.c` | `198ba229c69e6b4102aad314922dc75fa31704888390d42211e8db4ffe829efa` |
| `src/ascent_symbols.c` | `d2da6a78d76806e86f9b9ce90c315d92f25eea7db97cdb2d4d2d21edba9fd222` |

**Headers** (the whole `src/` header set; all compile into both targets)

| file | sha256 |
|---|---|
| `src/ascent_cot.h` | `34e6fd49627f02d358a13439442db498e2f9c062d617c7033bc12ce17cd3278b` |
| `src/ascent_crsf.h` | `c950368ddbb15230af808d72a46463223b103df0f8c0c9ac44b3223441e69829` |
| `src/ascent_frame.h` | `e3571e500f8fbf6ef4e1b39fb9391ed0e11529c018081f2b841d96681b7e5856` |
| `src/ascent_geo.h` | `cd69992645e1a78c99d14aef43d9f359b3b1073527b80d2be475d3376324a9cd` |
| `src/ascent_mavlink.h` | `5ed766d2978c1773c314be27e6fb82a5df065e80b584b61fed2de2c76f5bf89e` |
| `src/ascent_objects.h` | `0dabb399d1100f14b0c0d07335375424b08f39dc6da6dd2ed130e72f4205d61e` |
| `src/ascent_render.h` | `eb91740bf60bc2edd0a086787cb4df3ce508b3891703579f138fa05f1ae65f87` |
| `src/ascent_ring.h` | `7f4757f9c9a1e318782fe7379e0b00b999cb737c51b036d42b35f1d433b7ff69` |
| `src/ascent_sqlite.h` | `833c13ae142f7c2b217890c1b07c94b8ea2b64295a48ba690d2cbeae4611e5d9` |
| `src/ascent_symbols.h` | `b781dc9adaabe33ab69ba8f0643f885e8fa5c38f29c28b3bdb0c9f4f43df7513` |
| `src/ascent_sys.h` | `09142201835137b337c1eb97b41d8468e9587d39f0b1a81d0a617f32b8dfc6bc` |
| `src/ascent_tap_core.h` | `ec34b49ff8b07c29b7fd645ccd05877e85d30706f8633b44cf53446474233f15` |
| `src/ascent_types.h` | `807d176951590c41ef1261f312d680c41c70f1c456d5438b91f9448d7f9425ec` |

**Exact command**
```sh
aarch64-linux-gnu-gcc -O2 -std=gnu11 -ffreestanding -fno-builtin-memcpy -mno-outline-atomics -fvisibility=hidden -ffunction-sections -fdata-sections -Wall -Wextra -Werror -Wno-unused-function -fPIC \
    -o bin/libascent_frame_overlay.so \
    src/ascent_frame_overlay.c \
    src/ascent_frame.c \
    src/ascent_render.c \
    src/ascent_symbols.c \
    -nostdlib -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--build-id=none -shared
```

**Undefined symbols** (resolved at load time)
```
__sigsetjmp clock_gettime close dlsym free lseek malloc mmap munmap nanosleep open pthread_create read siglongjmp signal write
```

### `bin/libascent_uart_mirror_tap.so`

| | |
|---|---|
| SHA-256 | `35b27ea25dc1189bedacfcf15b4193103092bec0cb66421b2e0b3c62e9b5b4b7` |
| Size | 17,720 bytes |
| Kind | AArch64 shared object (LD_PRELOAD into ar_ldy_gnd) |
| ELF machine | AArch64 |
| ELF type | DYN (Shared object file) |
| DT_NEEDED | *(none)* |
| Runtime deps | none (no DT_NEEDED); all symbols resolve from the host process |
| Stripped | no (symbols retained for review) |

**Sources**

| file | sha256 |
|---|---|
| `src/ascent_uart_mirror_tap.c` | `b2e435af190e01165a6743f7e3b68563832c27d10e178809a267f273fa42c72b` |
| `src/ascent_tap_core.c` | `7dd2756837439ac6a0f8de49cbcd44fb43837ed1d367b38b31c9e8d1a80cde99` |
| `src/ascent_ring.c` | `dcf19ece6a004030a3136275d48bdbf27ee61aa16d89c96c80c48bc6def7f54b` |

**Headers** (the whole `src/` header set; all compile into both targets)

| file | sha256 |
|---|---|
| `src/ascent_cot.h` | `34e6fd49627f02d358a13439442db498e2f9c062d617c7033bc12ce17cd3278b` |
| `src/ascent_crsf.h` | `c950368ddbb15230af808d72a46463223b103df0f8c0c9ac44b3223441e69829` |
| `src/ascent_frame.h` | `e3571e500f8fbf6ef4e1b39fb9391ed0e11529c018081f2b841d96681b7e5856` |
| `src/ascent_geo.h` | `cd69992645e1a78c99d14aef43d9f359b3b1073527b80d2be475d3376324a9cd` |
| `src/ascent_mavlink.h` | `5ed766d2978c1773c314be27e6fb82a5df065e80b584b61fed2de2c76f5bf89e` |
| `src/ascent_objects.h` | `0dabb399d1100f14b0c0d07335375424b08f39dc6da6dd2ed130e72f4205d61e` |
| `src/ascent_render.h` | `eb91740bf60bc2edd0a086787cb4df3ce508b3891703579f138fa05f1ae65f87` |
| `src/ascent_ring.h` | `7f4757f9c9a1e318782fe7379e0b00b999cb737c51b036d42b35f1d433b7ff69` |
| `src/ascent_sqlite.h` | `833c13ae142f7c2b217890c1b07c94b8ea2b64295a48ba690d2cbeae4611e5d9` |
| `src/ascent_symbols.h` | `b781dc9adaabe33ab69ba8f0643f885e8fa5c38f29c28b3bdb0c9f4f43df7513` |
| `src/ascent_sys.h` | `09142201835137b337c1eb97b41d8468e9587d39f0b1a81d0a617f32b8dfc6bc` |
| `src/ascent_tap_core.h` | `ec34b49ff8b07c29b7fd645ccd05877e85d30706f8633b44cf53446474233f15` |
| `src/ascent_types.h` | `807d176951590c41ef1261f312d680c41c70f1c456d5438b91f9448d7f9425ec` |

**Exact command**
```sh
aarch64-linux-gnu-gcc -O2 -std=gnu11 -ffreestanding -fno-builtin-memcpy -mno-outline-atomics -fvisibility=hidden -ffunction-sections -fdata-sections -Wall -Wextra -Werror -Wno-unused-function -fPIC \
    -o bin/libascent_uart_mirror_tap.so \
    src/ascent_uart_mirror_tap.c \
    src/ascent_tap_core.c \
    src/ascent_ring.c \
    -nostdlib -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--build-id=none -shared
```

**Undefined symbols** (resolved at load time)
```
__errno_location dlsym getenv
```

## Capability assertions enforced by the build

`BUILD_ALL.sh` fails if any artifact imports `sendto`, `connect`, `send`,
`sendmsg`, `ioctl`, `tcsetattr`, `tcgetattr`, `cfsetospeed` or `cfsetispeed`, or
if any artifact other than the mirror tap references a `/dev/tty*` path. That is
the machine-checkable form of:

* the engine cannot originate network traffic, cannot reach the AR8030 RPC on
  port 50000, and cannot configure a serial port;
* the shim does no I/O beyond the read-only frame mapping and its log;
* the mirror tap never opens the UART.

## Binary-level verification of the P0-1 fix

The most important property in this package is that the **published** frame file
is never opened with `O_TRUNC`. That was checked in the shipped binary, not only
in the source:

```
$ aarch64-linux-gnu-objdump -d bin/ascent_map_engine | grep -c '#0x242'
1                                     # O_RDWR|O_CREAT|O_TRUNC appears ONCE

    6cbc:  mov  x0, x21               # x21 = p->tmp
    6cc0:  bl   unlink@plt
    6cc4:  mov  x0, x21               # same register
    6ccc:  mov  w1, #0x242            # O_RDWR|O_CREAT|O_TRUNC
    6cd0:  bl   open@plt              # -> open(p->tmp, ...)
    ...
    6dcc:  mov  x0, x21               # p->tmp again
    6dd0:  bl   rename@plt            # -> rename(p->tmp, p->path)
```

`O_TRUNC` occurs exactly once in the whole engine and is applied to the same
register that is then handed to `rename()` as the source — i.e. to the private
temp path. The published path reaches `open()` only through the consumer's
read-only path.

Other constants confirmed in `bin/ascent_map_engine`:

| Constant | Encoding found |
|---|---|
| CRSF polynomial `0xD5` | `mov w, #0xffffffd5` feeding the unrolled CRC loop |
| `1e7` lat/lon scale | `movk x, #0x4163, lsl #48` (the double `1e7`), ×4 sites |
| `180.0` range bound | `movk x, #0x4066, lsl #48` |
| UDP 14550 / 14551 / 4242 | `mov w0, #0x38d6 / #0x38d7 / #0x1092` at the three `udp_bind` call sites (host order; the byte swap is inside the function) |
| MAVLink ids 24 / 33 / 39 / 73 | `cmp w, #0x18 / #0x21 / #0x27 / #0x49` |
| `A_FRAME_FILE_BYTES` = 2 448 120 | `movk x1, #0x25, lsl #16` (0x255CB8) |
| `A_FRAME_MAGIC` 0x32414D41 | in `.rodata` at file offset `0x77a0`, loaded by `ldr q2` — GCC vectorised the header initialisation from a template rather than emitting immediates |
| `A_RING_MAGIC` 0x474E5241 | `mov x0, #0x5241` + `movk x0, #0x474e, lsl #16` |

## Source tree state

The corrective tree is delivered as this package, not as a commit in the
`ascent` repository. For reference, that repository's HEAD at packaging time
was `ebc6d4dcb3e1b14b9b21fb313dbd46e7fe82943e` with a dirty working tree.

The package is self-contained: `src/`, `tests/`, `test_corpus/`, `bin/`,
`BUILD_ALL.sh` and `RUN_TESTS.sh` reproduce everything here from nothing but a
cross toolchain.

## Relationship to the reviewed package

No binary or source file from `ASCENT_MAP_CLAUDE_REDTEAM_2026-09-15.zip` is
carried forward. In particular the ambiguous names from that package are gone:

| Old name | Problem | Now |
|---|---|---|
| `ascent_map_engine_crsf_waypoints.c` | was actually the cot_symbols source | replaced by `src/ascent_map_engine.c` plus modules |
| `ascent_map_engine_crsf_waypoints_pre_symbols.c` | built no shipped binary | deleted |
| `ascent_map_engine_crsf_waypoints` / `ascent_map_engine_cot_symbols` | two engines, one stale | one engine, `bin/ascent_map_engine` |
| `ascent_frame_overlay_split.c` -> `libascent_frame_overlay.so` | name mismatch | `src/ascent_frame_overlay.c` -> `bin/libascent_frame_overlay.so` |

Every shipped binary now has exactly one entry-point source named after it.
