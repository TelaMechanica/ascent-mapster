# build/

This directory holds build *inputs* that are not the top-level entry points, and
is where generated build *outputs* land.

| | |
|---|---|
| `toolchain.md` | The exact toolchain, verified versions, and how to substitute another |
| `Makefile` | Convenience wrapper; `BUILD_ALL.sh` and `RUN_TESTS.sh` at the package root remain the canonical entry points |
| `host/` | **Generated.** Test binaries and per-suite logs from `RUN_TESTS.sh`. Safe to delete. |

The two scripts live at the package root rather than here because they are the
first thing a reviewer should see.
