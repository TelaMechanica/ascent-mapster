# Toolchain

## Verified

```
aarch64-linux-gnu-gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
GNU ld (GNU Binutils for Ubuntu) 2.42
gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0        # host, for tests
```

Build host: x86-64 Linux, Ubuntu 24.04 under WSL2.
Target: AArch64 / RK3568, glibc, Linux.

## Install (Debian/Ubuntu)

```sh
sudo apt install gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu gcc
```

## Using a different cross toolchain

```sh
CROSS=aarch64-none-linux-gnu- ./BUILD_ALL.sh
```

`BUILD_ALL.sh` uses `${CROSS}gcc` and `${CROSS}readelf` throughout. The
capability check runs against whatever it produced, so a substituted toolchain
is still held to the same assertions.

**Expect different bytes.** `PROVENANCE.md` records the SHA-256 of every
artifact produced by the verified toolchain. A different compiler version will
not reproduce them; that is a difference to explain, not a failure.

## What the build assumes about the target

* Linux, AArch64, glibc, with `/lib/ld-linux-aarch64.so.1` as the interpreter.
* `libQt5Core.so.5` and `libQt5Gui.so.5` present at `/usr/lib/` — the engine
  `dlopen`s them at runtime; they are not link-time dependencies.
* 4 KiB pages (`-Wl,-z,max-page-size=4096`).
* `/tmp` is writable and is tmpfs, with roughly 3.0 MB free.

None of these is checked at build time. The first three are settled by bench
step B1, the last by step B0.

## Sanitizers

The host test build uses AddressSanitizer and UndefinedBehaviorSanitizer
together. ThreadSanitizer is mutually exclusive with ASan, so `tsan_ring` is a
separate build and runs only under `./RUN_TESTS.sh full`. On some kernels TSan
needs ASLR disabled, which is why the runner invokes it through
`setarch "$(uname -m)" -R`.
