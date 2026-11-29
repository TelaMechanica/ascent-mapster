# Qt symbol surface — every symbol, and where it came from

2026-09-17. Written because the `ENGINE FAIL Qt symbols` regression happened by
letting this list grow without anyone tracking which entries had ever run on a
device.

**The rule from here on: a Qt symbol may only be added to a hard requirement
with bench evidence that it resolves on the target.** `BUILD_ALL.sh` enforces
the specific case that broke; this document is the record for the rest.

---

## 1. What actually happened

The Phase 1 corrective package (2026-09-15) fixed red-team **F-SQL-3** —
"256×256 tile assumed; smaller tiles over-read" — by resolving three extra
`QImage` accessors and **requiring them at startup**. Phase 2 (2026-09-16)
inherited `qt_init()` byte-identically; a diff of the two files shows no change
at all in that function.

Phase 1 knew the risk and wrote it down. Its own `PROVEN_STATE.md` line 108:

> | 2 | Qt symbol resolution, including the three **newly required** accessors
> `QImage::width/height/bytesPerLine` | Depends on the exact Qt 5.15.10 build on
> the device | B1 |

and `BENCH_TEST_PLAN.md` line 80 anticipated the exact failure text. The
package predicted this outcome. The mistake was shipping a second package on
top of an unproven hard gate without revisiting it.

It was initially reported that all three are absent from the target's
`libQt5Gui.so.5.15.10`, on the strength of on-target `nm -D`, `readelf -Ws` and
`objdump -T`. **That evidence is no longer trusted** — see §2 — and the absence
is a hypothesis. What is certain is that the gate refused, that it names eight
symbols at once, and that six of those eight are demonstrably resolvable on
this device by a binary that ran there.

---

## 2. The primary evidence for the proven set

**Corrected 2026-09-17 (b), after independent review.** The first version of
this document asserted a clean non-const/const split as established fact. The
non-const half is now backed by the primary artifact; the const half is **not**,
and is downgraded to a hypothesis below.

### The hardware-proven engine, examined directly

The prior engine binary is on file and its hash matches the one
`PROVEN_STATE.md` records as having run on the physical VRX:

```
ascent_map_engine_crsf_waypoints
sha256 aca01d4b4c680d6fc3ff340c9c37ed4486f07c101d48280b131ae3cb66d3a98b
```

What it is, from the ELF:

| | |
|---|---|
| Type | standalone AArch64 PIE executable |
| `DT_NEEDED` | **`libc.so.6` only** — no Qt linkage of any kind |
| Dynamic imports | include **`dlopen`** and **`dlsym`** |
| dlopens | `/usr/lib/libQt5Core.so.5`, `/usr/lib/libQt5Gui.so.5`, `RTLD_NOW\|RTLD_GLOBAL` |

Its `qt_init()`, from its source:

```c
q_ctor   = dlsym(g,"_ZN6QImageC1EiiNS_6FormatE");
q_ctor0  = dlsym(g,"_ZN6QImageC1Ev");
q_dtor   = dlsym(g,"_ZN6QImageD1Ev");
q_bits   = dlsym(g,"_ZN6QImage4bitsEv");
q_load   = dlsym(g,"_ZN6QImage12loadFromDataEPKhiPKc");
q_convert= dlsym(g,"_ZN6QImage23convertToFormat_inplaceE...");
if(!q_ctor||!q_ctor0||!q_dtor||!q_bits||!q_load||!q_convert){
    logl("ENGINE FAIL Qt symbols"); return 0; }
logl("ENGINE Qt image symbols PASS");
```

Same paths, same flags, same all-or-nothing gate, **same message string**. On
the device it passed and went on to log `ENGINE direct SQLite tiles PASS`.

**This is not "an in-process POC rendered".** It is this engine's standalone
`dlopen` + `dlsym` path, on this device, with a recorded hash.

### Phase 2A's set is a strict SUBSET of it

| Symbol | proven engine | Phase 2A engine |
|---|---|---|
| `_ZN6QImageC1Ev` | yes | yes |
| `_ZN6QImageD1Ev` | yes | yes |
| `_ZN6QImage4bitsEv` | yes | yes |
| `_ZN6QImage12loadFromDataEPKhiPKc` | yes | yes |
| `_ZN6QImage23convertToFormat_inplace…` | yes | yes |
| `_ZN6QImageC1EiiNS_6FormatE` | yes | **no** (not needed) |
| `_ZNK6QImage5widthEv` | **no** | **no** |
| `_ZNK6QImage6heightEv` | **no** | **no** |
| `_ZNK6QImage13bytesPerLineEv` | **no** | **no** |

Phase 2A asks for **five of the six** the proven engine asked for, and nothing
else. It cannot require a symbol that binary did not.

> Verify with `grep -a`, not `strings | grep '^_Z'`. In this binary
> `_ZN6QImage4bitsEv` is immediately preceded by printable build-id bytes, so
> `strings` emits it as part of a longer run and a `^_Z` anchor misses it. That
> artifact briefly made it look absent during this review.

### What is NOT established

That the three const-qualified accessors are absent from the device's
`libQt5Gui.so.5`. That came from on-target `nm`/`readelf`/`objdump` output, and
an independent review found the same tooling returning **nothing for any
QImage symbol at all** — including the five that the binary above demonstrably
resolved. So that tooling is not currently trustworthy and the const/non-const
split is a **hypothesis, not a finding**.

**The correction does not depend on it.** The Phase 1 and Phase 2 gate was one
message for eight symbols:

```c
if (!q_ctor0 || !q_dtor || !q_bits || !q_load || !q_conv
    || !q_w || !q_h || !q_bpl) { logs("ENGINE FAIL Qt symbols"); return 0; }
```

so the log proves only that **at least one of eight was NULL** — not which.
Combined with the proven engine, which resolved six of those eight on this
device: the two remaining candidates are the three Phase 1 added and never had
evidence for. Restoring the proven subset is the correct move whichever it was,
and Phase 2A's per-symbol failure messages will name the culprit on the first
retest run if the premise is wrong.

## 3. Engine — `bin/ascent_map_engine`

Resolved from `/usr/lib/libQt5Gui.so.5` via `dlsym` after `dlopen`.

| Symbol | C++ | Status | Hard-required |
|---|---|---|---|
| `_ZN6QImageC1Ev` | `QImage::QImage()` | **proven — `aca01d4b`, same dlsym path** | yes |
| `_ZN6QImageD1Ev` | `QImage::~QImage()` | **proven — `aca01d4b`, same dlsym path** | yes |
| `_ZN6QImage4bitsEv` | `QImage::bits()` | **proven — `aca01d4b`, same dlsym path** | yes |
| `_ZN6QImage12loadFromDataEPKhiPKc` | `QImage::loadFromData(const uchar*, int, const char*)` | **proven — `aca01d4b`, same dlsym path** | yes |
| `_ZN6QImage23convertToFormat_inplaceENS_6FormatE6QFlagsIN2Qt19ImageConversionFlagEE` | `QImage::convertToFormat_inplace(Format, ImageConversionFlags)` | **proven — `aca01d4b`, same dlsym path** | yes |

**That is the entire list. Five symbols, all non-const, all proven.**

### Removed in this correction

| Symbol | C++ | Introduced | Why it is gone |
|---|---|---|---|
| `_ZNK6QImage5widthEv` | `QImage::width() const` | Phase 1, for F-SQL-3 | never in the proven engine, no evidence it resolves; dimensions now come from the tile's own header |
| `_ZNK6QImage6heightEv` | `QImage::height() const` | Phase 1, for F-SQL-3 | as above |
| `_ZNK6QImage13bytesPerLineEv` | `QImage::bytesPerLine() const` | Phase 1, for F-SQL-3 | as above; stride is `width*4`, exact for Qt's 32-bit formats |

Verify against the shipped ELF:

```sh
# grep -a, NOT strings|grep '^_Z' - see the note in section 2
$ for s in _ZN6QImageC1Ev _ZN6QImageD1Ev _ZN6QImage4bitsEv \
           _ZN6QImage12loadFromDataEPKhiPKc _ZN6QImage23convertToFormat_inplace; do
      grep -qa "$s" bin/ascent_map_engine && echo "present $s"; done
$ grep -ca '_ZNK6QImage' bin/ascent_map_engine        # must be 0

_ZN6QImage12loadFromDataEPKhiPKc
_ZN6QImage23convertToFormat_inplaceENS_6FormatE6QFlagsIN2Qt19ImageConversionFlagEE
_ZN6QImage4bitsEv
_ZN6QImageC1Ev
_ZN6QImageD1Ev
```

Nothing else. `BUILD_ALL.sh` asserts exactly this set and fails the build on any
`_ZNK6QImage` in any artifact.

### The engine also dlopens

| Library | Purpose |
|---|---|
| `/usr/lib/libQt5Core.so.5` | `RTLD_GLOBAL`, so QtGui's own dependencies resolve |
| `/usr/lib/libQt5Gui.so.5` | the image decoder |

Both are dlopened by `aca01d4b` at the same paths with the same flags.

---

## 4. Shim — `bin/libascent_frame_overlay.so`

Resolved with `RTLD_DEFAULT` from inside the `GlassesUI` process.

### Hard-required

| Symbol | C++ | Status |
|---|---|---|
| `_ZN16QCoreApplication4selfE` | `QCoreApplication::self` (data) | **hardware-proven (POC)** |
| `_ZN12QApplication12activeWindowEv` | `QApplication::activeWindow()` | **hardware-proven (POC)** |
| `_Znwm` | `operator new(size_t)` | **hardware-proven (POC)** |
| `_ZN6QLabelC1EP7QWidget6QFlagsIN2Qt10WindowTypeEE` | `QLabel::QLabel(QWidget*, WindowFlags)` | **hardware-proven (POC)** |
| `_ZN7QWidget12setAttributeEN2Qt15WidgetAttributeEb` | `QWidget::setAttribute` | **hardware-proven (POC)** |
| `_ZN7QWidget14setFocusPolicyEN2Qt11FocusPolicyE` | `QWidget::setFocusPolicy` | **hardware-proven (POC)** |
| `_ZN6QLabel12setAlignmentE6QFlagsIN2Qt13AlignmentFlagEE` | `QLabel::setAlignment` | **hardware-proven (POC)** |
| `_ZN7QWidget12setFixedSizeEii` | `QWidget::setFixedSize` | **hardware-proven (POC)** |
| `_ZN7QWidget4showEv` | `QWidget::show()` | **hardware-proven (POC)** |
| `_ZN7QWidget5raiseEv` | `QWidget::raise()` | **hardware-proven (POC)** |
| `_ZN7QWidget6updateEv` | `QWidget::update()` | **hardware-proven (POC)** |
| `_ZN6QImageC1EiiNS_6FormatE` | `QImage::QImage(int, int, Format)` | **hardware-proven (POC)** |
| `_ZN6QImageD1Ev` | `QImage::~QImage()` | **hardware-proven (POC)** |
| `_ZN6QImage4bitsEv` | `QImage::bits()` | **hardware-proven (POC)** |
| `_ZN7QPixmapC1Ev` | `QPixmap::QPixmap()` | **hardware-proven (POC)** |
| `_ZN7QPixmap16convertFromImageERK6QImage6QFlagsIN2Qt19ImageConversionFlagEE` | `QPixmap::convertFromImage` | **hardware-proven (POC)** |
| `_ZN6QLabel9setPixmapERK7QPixmap` | `QLabel::setPixmap` | **hardware-proven (POC)** |
| `_ZN11QMetaObject16invokeMethodImplEP7QObjectPN9QtPrivate15QSlotObjectBaseEN2Qt14ConnectionTypeEPv` | `QMetaObject::invokeMethodImpl` | **hardware-proven (POC)** |

All non-const. All proven.

### Removed in this correction

| Symbol | Introduced | Why it is gone |
|---|---|---|
| `_ZNK6QImage13bytesPerLineEv` | Phase 1, for F-SHIM-2/3 | **the same absent symbol that killed the engine.** The shim hard-required it too and would have failed identically at the next bench gate. Stride is now `A_FRAME_W*4`. |

> This is the only reason the shim was touched. It was not otherwise modified.

### Optional — resolved, never required

| Symbol | C++ | Introduced | If absent |
|---|---|---|---|
| `_ZN7QWidget4moveEii` | `QWidget::move(int,int)` | Phase 2 | the overlay sits wherever the parent puts it — Phase 1 behaviour. Logged. |
| `_ZNK7QWidget8geometryEv` | `QWidget::geometry() const` | Phase 2 | **const-qualified, so on the evidence above it is likely absent on this target.** The popup filter is disabled and target selection falls back to the stability window alone. Logged as `popup filter DISABLED`. |

Both use `rs()`, not `R()`. Neither can prevent the shim from starting — that
is deliberate, and it is why my Phase 2 additions did not cause this outage
while Phase 1's did.

**Consequence to expect at the bench:** if `geometry()` is absent, the Phase 2
popup filter is unavailable. Quick menu open/close is still absorbed by the
3-tick stability window; a menu held open longer than ~200 ms could still
trigger one overlay rebuild, bounded by the rebuild cap. `VRX_FLICKER_BENCH_PLAN.md`
step A reports which path is active and step F measures the effect. There is no
non-const getter for widget geometry to substitute, so this is accepted rather
than worked around.

---

## 5. UART mirror tap — `bin/libascent_uart_mirror_tap.so`

**No Qt symbols at all.** Its only dynamic imports are `__errno_location`,
`dlsym` and `getenv`. It builds byte-identical to the Phase 1 package.

---

## 6. How F-SQL-3 stays fixed without the removed symbols

The finding was real: assuming 256×256 over-reads a smaller tile. The
replacement is `src/ascent_imghdr.c`, which reads the dimensions from the
tile's **own** header before the decode:

* JPEG — the SOF0/1/2/3/5/6/7/9/A/B/D/E/F segment
* PNG — the IHDR chunk

and `a_img_hdr_ok()` refuses anything over the 256 px cell **before a decode
buffer is allocated for it**.

This is stronger than what it replaces, not merely equivalent:

| | Phase 1 (Qt accessors) | Now (own header parse) |
|---|---|---|
| When the size is known | after the decoder has run | **before** |
| Oversize tile | decoded, then cropped | **refused, never decoded** |
| Depends on the target's Qt ABI | **yes** | no |
| Testable on the host | no | **yes — 106 checks** |
| Unrecognised container | decoded blind | **refused and counted** (`tile_hdr_unknown`) |

### The stride

`bytesPerLine` is replaced by `width*4`. For Qt's 32-bit formats that is exact,
not an approximation: `QImageData::create` computes
`((width * depth + 31) >> 5) << 2`, which for `depth == 32` is exactly
`width * 4`, with no padding possible.

It is also **memory-safe even if that were ever untrue**. Reading `h` rows at a
stride of `w*4` touches at most `h*w*4` bytes of a buffer Qt sized at
`bytes_per_line * h >= w*4*h`. A padded build could shear the image; it could
not over-read it. The unsafe direction — touching *more* than was allocated —
is closed by the pre-decode size gate above.

---

## 7. Regression protection

Three layers, deliberately overlapping:

1. **Build time.** `BUILD_ALL.sh` fails if any artifact references
   `_ZNK6QImage`, and pins the engine's `QImage` set to exactly the proven
   five. It inspects the linked ELF, so a symbol reintroduced by any route is
   caught.
2. **Host tests.** `tests/test_imghdr.c` asserts the three forbidden names
   appear as string literals in no source file, and — when `bin/` has been
   built — that the ELF does not reference them while still referencing all
   five proven ones.
3. **This document**, as the record of which entries have hardware evidence.

Mentioning a forbidden symbol in a *comment* is fine and intentional: that is
where the history lives. The tests look for quoted string literals, which is
what would actually reach the binary.
