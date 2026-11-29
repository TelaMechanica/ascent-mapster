# Second-pass review

A fresh review of the corrective package itself, performed after all changes
were complete. The brief was to look for fixes that introduced new regressions,
mismatches between the tests and the implementation, tests that exercise mocks
rather than production code, undocumented assumptions, dead files, and claims
stronger than the evidence.

**It found six real defects in this package's own work.** All six were fixed
before packaging. They are listed first, because a review that reports nothing
is not a review.

---

## Defects found in this package, and fixed

### S1 — The tap mirrored TX and RX into **one** ring, interleaving two byte streams
**Severity: would have broken the headline feature.**

Found while writing `IPC_CONTRACT.md`, not while writing code — the act of
having to state the contract exposed it. `read()` and `write()` both called
`mirror()`, which wrote to a single ring. CRSF framing on the combined stream
would have been destroyed for both directions: every frame boundary would land
inside a foreign frame, CRC would fail continuously, and the symptom on the
bench would have looked like "the tap doesn't work" rather than "the tap mixes
two streams".

**Fixed:** one ring per direction, `A_RING_PATH_TX` and `A_RING_PATH_RX`, never
mixed. The engine selects with `ASCENT_CRSF_RING`. This also turned the old
F-ENG-1 finding (*"TX mirror hardcoded, no RX fallback"*) from a hand-wave into
an actual fix.

### S2 — The shim's staleness banner assumed a packed QImage stride
**Severity: corrupted display on any Qt build that pads scanlines.**

`blit_scratch()` correctly honoured `QImage::bytesPerLine()`, but `banner()`
drew straight into `Bits` through an `a_canvas`, which assumes `stride == w*4`.
For 600×340 ARGB32 those happen to be equal on this Qt, which is exactly why it
would have survived review and then failed on a different build.

**Fixed:** the banner is drawn into the packed scratch buffer and then blitted.
`blit_scratch()` is the single place that knows the QImage layout. **Superseded 2026-09-17:** it no longer calls `bytesPerLine()` — that symbol was removed; the stride is computed. The separation of banner drawing from the QImage is kept regardless.

### S3 — `dup`/`dup2`/`dup3` returned −1 when `dlsym` had not resolved
**Severity: violated the fail-open contract the package claims.**

F-TAP-6 was fixed for `read`, `write`, `close`, `open` and `openat` — each falls
through to a raw syscall — but the three `dup` interposers still had
`if (!real_dup) return -1;`. That is precisely the defect the original review
raised: an interposer inventing a failure the stock call would not have
produced.

**Fixed:** all three fall through to `SYS_dup`/`SYS_dup3`. Note that AArch64 has
no `dup2` syscall, so `dup2(a,b)` maps to `dup3(a,b,0)` with the `a == b` case
handled separately, because `dup3` returns `EINVAL` there and `dup2` does not.

### S4 — `ascent_sqlite.c` had **no tests at all**
**Severity: an entire module of new bounds checks was unverified.**

The most uncomfortable finding. F-SQL-1/2/3 were fixed by adding validation to
the tile reader, and that module was then left out of the test runner's module
list. Bounds checks that have never been executed are not fixes; they are
assertions about code nobody ran.

**Fixed:** `tests/test_sqlite.c` plus nine real SQLite fixtures generated with
Python's `sqlite3` using the genuine ATAK schema — including a 200 KB blob that
forces a real overflow-page chain. The suite verifies the good path byte-exactly,
refuses five malformed databases at open, confirms three that *legally* open then
fail closed, runs 4008 lookups against scrambled b-tree pages, and flips one byte
at a time across the first 8 KB of a good database (1171 variants) with ASan as
the judge. 28 assertions, all passing.

Writing it immediately exposed **three wrong expectations in my own test** — see
S6.

### S5 — The tap's descriptor bitmap was a non-atomic read-modify-write
**Severity: low impact, but it runs inside the stock daemon.**

`bset`/`bclr` did `m[fd>>3] |= bit` from whichever thread performed the I/O.
Descriptors 0–7 share a byte, so two threads classifying nearby descriptors
could lose each other's bit and misclassify one — which in the worst case means
mirroring a descriptor that is not the UART, i.e. feeding foreign bytes to the
CRSF decoder. That is the F-TAP-3 failure mode arriving by a different route.

**Fixed:** `__atomic_fetch_or` / `__atomic_fetch_and` / `__atomic_load_n`,
relaxed ordering. Verified that this did **not** reintroduce libgcc outline-atomic
imports — the tap's import list is still exactly `__errno_location`, `dlsym`,
`getenv`.

### S6 — Four wrong expectations in my own tests
**Severity: would have shipped tests that assert the wrong thing.**

Caught because the tests were run rather than assumed:

| Test claim | Reality |
|---|---|
| MAVLink v2 trim length 36 | 35 — the tail is three zero bytes, not two |
| `a_sql_tile_key(15,56165,9458) == 60265545010` | 17946551538; my constant was wrong, the code was right |
| `sqlite_bad_reserved.sqlite` refused at open | a large reserved-space byte is **legal**; it opens and then fails closed |
| `sqlite_truncated.sqlite` refused at open | page 1 is intact, so it opens; truncation is only detectable when a missing page is needed |

Two further test bugs were caught by the sanitizers during development: a
19-byte CRSF frame written into a 16-byte stack buffer (ASan), and a SIGBUS
handler that `siglongjmp`ed back into an already-completed guard, producing an
infinite loop. The second one also revealed something worth knowing: the
producer's own `close()` touches its mapping, so an externally truncated frame
file can fault the *producer* too. Nothing in the shipped design truncates a
published frame file, so this is noted rather than fixed.

---

## Regressions introduced by the fixes — checked, and what was found

| Fix | Regression risk | Checked how | Result |
|---|---|---|---|
| CRSF address filter | Could reject the real stream entirely | Cannot be checked without hardware | **Open risk.** Default STRICT with `ASCENT_CRSF_ADDR_ANY=1` rollback, the rejected address recorded in the stats line, and bench step B2 written specifically to settle it |
| CRSF scanner rewrite (forward scan past incomplete candidates) | Could accept a false frame earlier than a real one | 45 assertions plus 240 k fuzz iterations; the retained-tail bound proved ≤ 64 bytes | No regression found |
| Splitting `frames_crc_fail` from `probe_mismatch` | Changes a number the bench will read | Documented in the header and in the stats line | Intentional |
| MAVLink zero-extension | Could make short garbage pass the length guards | **This is why CRC validation must land first.** Ordering is stated in the resolution doc and the mission-sync spec | Mitigated by ordering |
| MAVLink CRC_EXTRA table | A wrong value rejects a whole message type | Fails closed; counted per message id | **Open risk**, bench step B4 |
| Object partitioning 10 → 2×64 slots | More memory, different eviction | Measured: +18 kB; soak shows flat RSS | No regression |
| Relative TTL from `(stale − time)` | A sender with a broken clock difference gets the default | Clamped to [1 s, 24 h]; tested | Deliberate — it avoids depending on the VRX wall clock |
| Symbology rewrite | Previously-friendly markers now render differently | 39 assertions over 22 type strings | **Intentional and visible.** Bench step B5 is a judgement call |
| Heading arrow projection | Changes hardware-proven visual behaviour | Verified numerically against `atan(1/cos(lat))` | **Intentional.** Up to 6.8° different at 38 N. Bench step B5 |
| 3-buffer frame + seqlock | More tmpfs (1.6 → 2.4 MB); retries | 2000-cycle stress: 93 retries in 8000 reads, 0 give-ups | No regression |
| Frame magic/version bump | An old shim cannot read a new frame file | Deliberate: it refuses rather than misreading | Intentional, documented in the changelog |
| `rename()` publication | Inode changes on every start | The only consumer follows `instance_id` | No regression |
| Shim rebuilding the overlay | Leaks one QLabel per window change | Accepted trade; bounded; bench item 10 | **Known cost**, documented |
| SIGBUS handler in GlassesUI | Could conflict with a handler Qt installs | Chains to the previous handler; only diverts faults inside the guarded copy | **Unverifiable off-hardware**, bench item 9 |
| SQLite bounds checks | Could reject a valid real database | 28 assertions on real fixtures; the good path verified byte-exact | No regression found, but the fixtures are synthetic — bench step B1 |
| Bounded receive drains | Could drop traffic under legitimate bursts | 64 datagrams × 20 Hz = 1280/s per socket | Headroom is large |

---

## Tests that exercise mocks rather than production code

Audited explicitly, because this is the easiest way for a test suite to be
worthless.

**Finding: none of the parser, store, renderer, ring or frame logic is mocked.**
`RUN_TESTS.sh` links all eleven `src/*.c` modules into every suite, and
`BUILD_ALL.sh` compiles the same files for AArch64. The test doubles are:

* `tests/frames.h` — an **input generator**, not a reimplementation.
* forked child processes in `test_frame.c` and `stress_frame.c` — **real
  processes**, real `SIGKILL`, real inode replacement.
* `tests/make_corpus.c` — an input generator.

**One genuine limitation, and it matters:** `frames.h` builds test frames using
the *production* CRC routines (`a_crsf_crc8`, `a_mav_crc`, `a_mav_crc_extra`).
A frame is therefore accepted for the same arithmetic reason a device frame
would be — but the generator and the parser **share the CRC_EXTRA table**, so no
test here can independently verify those values. This is stated in
`frames.h`, in `test_corpus/README.md`, in `PROVEN_STATE.md` item 7, and in
bench step B4. It is the single largest "test passes but proves less than it
appears to" risk in the package.

## Code with no host test coverage at all

| File | Why | Consequence |
|---|---|---|
| `src/ascent_map_engine.c` | needs Qt, a real `map.sqlite`, and AArch64 | `main()`, `render()`, `load_mosaic()`, `telemetry_poll()` are **compile-verified only**. Every module they call is tested; the wiring between them is not. `test_integration.c` reproduces that wiring against the same modules, which is the closest available substitute. |
| `src/ascent_frame_overlay.c` | needs a live Qt application | The P0-2 fix is **code-reviewed, not executed**. Bench step B7d is the only thing that settles it. |
| `src/ascent_uart_mirror_tap.c` | AArch64 raw-syscall glue | The interposition itself is untested. Its *decisions* are fully tested via `ascent_tap_core.c`. |

No AArch64 emulator was available, so **not one instruction of `bin/` has been
executed anywhere.** This is stated in `PROVEN_STATE.md` and is the most
important caveat in the package.

---

## Undocumented assumptions — found and now documented

1. **`CLOCK_MONOTONIC` is system-wide**, so producer and consumer timestamps are
   comparable. True on Linux; the staleness logic depends on it. Now stated in
   `ascent_sys.h` and `IPC_CONTRACT.md`.
2. ~~**`QImage::bytesPerLine()` may exceed `width*4`.**~~ **Closed 2026-09-17:** the symbol is gone and the stride is computed as `width*4`, which is exact for Qt's 32-bit formats and memory-safe regardless. Originally: assumed equal in one place
   (S2). Now handled and documented.
3. **AArch64 has no `dup2` syscall.** Discovered while fixing S3; now a comment.
4. **The tap's ring is bound from a mapping the tap made with raw syscalls**,
   because using libc `open`/`close` there would recurse through its own
   interposers. Now the documented reason `a_ring_writer_bind()` exists.
5. **Descriptors ≥ 1024 are never mirrored.** A deliberate bounded-memory choice,
   not an oversight. Now stated in the header and in `RESOURCE_LIMITS.md`.
6. **Log files are never rotated.** Now in `RESOURCE_LIMITS.md` with a rate
   (~35 kB/hour) rather than left implicit.
7. **A 64 % ring drop rate under two maximally-contending writer threads** is
   normal and by design. Measured under TSan; would be negligible at UART rates.
   Now in `IPC_CONTRACT.md`.

---

## Claims audited against evidence

| Claim | Verdict |
|---|---|
| "bit-reproducible on the same toolchain" | **Verified** by building twice and comparing SHA-256 |
| "no forbidden imports" | **Verified**, and enforced by `BUILD_ALL.sh` on every build |
| "the engine cannot transmit" | **Verified** from the ELF import table, not from the source |
| "the tap never opens the UART" | **Verified**: `/dev/ttyS2` appears only as a comparison string, and there is no `open` of it |
| "no SIGBUS across 2000 restart cycles" | **Verified** by execution with a trapping handler |
| "no fd or memory leak" | **Verified** by `/proc/self/fd` and `VmRSS` before and after |
| "240 000 fuzz iterations found nothing" | **Verified**; `test_corpus/crashes/` is empty and `RUN_TESTS.sh` fails if it is not |
| "zero TSan warnings" | **Verified** in two configurations, including 19 forced lap events |
| "the P0-2 use-after-free is fixed" | **NOT verified.** Code-reviewed only. Stated as such everywhere it appears |
| "the CRSF address filter is correct" | **NOT verified.** No real capture exists |
| "the MAVLink CRC_EXTRA table is correct" | **NOT verified.** Shares the table with the tests |
| "flight-ready" | **Never claimed, anywhere** |

Two claims were **weakened** during this pass after checking them:

* An earlier draft of `REDTEAM_FINDINGS_RESOLUTION.md` marked F-ENG-1 FIXED on
  the grounds that "both directions now go to the same ring". That was not a fix,
  it was defect S1. The entry now describes separate rings and a selector.
* `PROVEN_STATE.md` originally said "12 suites, 460+ assertions". The real
  figures after adding `test_sqlite` and `tsan_ring` are 14 suites and 560+;
  corrected rather than left flattering-but-stale.

---

## Binary-level checks on this package's own output

The originating review's method was turned back on this package. Results are in
`PROVENANCE.md`; the two that matter:

* **`O_TRUNC` appears exactly once** in `bin/ascent_map_engine`, applied to the
  private temp path — the same register subsequently passed to `rename()`. The
  published path is never truncated. That is the P0-1 fix confirmed in the
  shipped artifact rather than inferred from the source.
* The **capability assertion is a property of the ELF**, not of the source:
  the engine imports `socket`, `bind` and `recvfrom` and no transmit primitive;
  the shim imports no network symbol at all; the tap imports exactly
  `__errno_location`, `dlsym` and `getenv`.

One incidental finding: the frame magic is not present as an immediate because
GCC vectorised the header initialisation and loads it from a `.rodata` template.
Worth recording, because "the constant is missing from the disassembly" is
exactly the kind of observation that leads a reviewer to a wrong conclusion.

## Dead or stale files

Checked by searching every file's basename across the tree. **None found.**
Every file under `src/` and `tests/` is referenced by a build script, a test, or
a document. The ambiguous and stale files from the reviewed package — the
mismatched `ascent_map_engine_crsf_waypoints.c`, the unbuilt `_pre_symbols.c`,
and the two competing engine binaries — are not carried forward, and
`PROVENANCE.md` has a table mapping each old name to what replaced it.

---

## Remaining uncertainties, stated explicitly

Ranked by how much they would cost if wrong.

1. **Nothing in `bin/` has ever executed.** No emulator was available. The first
   run is bench step B1 and it could fail for reasons no host test can predict —
   the device's glibc, its Qt build, its `_start` handling.
2. **The P0-2 fix is unproven.** It is the more likely of the two P0s to recur,
   because it depends on Qt semantics rather than on POSIX ones. Only B7d settles it.
3. **The CRSF address filter could reject everything.** A rollback exists and is
   one environment variable, but if the bench operator does not read the stats
   line they will conclude the tap is broken.
4. **The MAVLink CRC_EXTRA table is unverified and self-referentially tested.**
5. **The SQLite fixtures are synthetic.** The bounds checks are proven against
   databases this package generated, not against the real `map.sqlite`. A check
   that is too strict would show as `tiles decoded: <8` at B1.
6. **The shim's SIGBUS handler could conflict** with one GlassesUI installs. It
   chains, but the interaction is unobservable off-hardware.
7. **The QLabel leak is bounded but unmeasured** on a real menu-heavy session.
8. **The 3-buffer seqlock margin is derived, not measured on ARM.** The
   derivation is in `ascent_frame.h` and the retry counters would expose a
   mistake, but AArch64's weaker memory model has only been reasoned about,
   never observed — the stress test ran on x86-64.
9. **P1-6 remains a flight blocker.** The map still covers ~2.9 × 2.4 km.
10. **The symbology and the corrected heading arrow are judgement calls** that
    only a pilot looking at the real display can settle.

Item 8 deserves emphasis: **every concurrency result in this package was
obtained on x86-64, which has a stronger memory model than AArch64.** The
barriers are explicit and the derivation does not rely on x86 ordering, but a
missing barrier would not necessarily show up in these tests.
