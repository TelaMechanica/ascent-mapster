# Phase2C — menu detection, and the symbol names that never existed

Shim-only. The engine and the UART tap are **not** rebuilt and their binaries are
byte-identical to the hardware-tested set.

---

## 1. Why Phase2B measured `map_hides=0`

Phase2B's conclusion was that the menu heuristic "failed". It did, but not for
the reason recorded. Two separate defects were folded into one symptom.

### 1a. `activeWindow()` cannot see a menu

The detector was:

```c
int stock_ui = (cand != NULL && cand != OVL.current);   /* cand = activeWindow() */
```

**A Qt popup does not become the active window.** `QMenu` is shown as a popup
widget: it grabs input, but `QApplication::activeWindow()` keeps pointing at the
window underneath. So when a stock menu opened, `cand` did not change, `stock_ui`
stayed false, and `map_hides` stayed 0 — while the menu was visibly on screen.
The counter was accurate; the instrument was wrong.

Modal dialogs are a different case again: `QDialog::exec()` shows a modal, which
*can* change the active window, but the map was still on top for the popup case,
and the popup case is the common one.

### 1b. Two of the looked-up symbols have never existed

```c
rs("_ZN7QWidget4moveEii",     &Q_move);   /* QWidget::move(int,int)   */
rs("_ZNK7QWidget8geometryEv", &Q_geom);   /* QWidget::geometry()      */
```

Both name functions that Qt declares **inline** in `qwidget.h`:

```cpp
inline void QWidget::move(int ax, int ay) { move(QPoint(ax, ay)); }
inline const QRect &QWidget::geometry() const { return data->crect; }
```

An inline function emits no symbol. These were never going to resolve on any Qt
build, on any device, ever. `QWidget::setFixedSize(int,int)` resolved and looked
like a counter-example, but it is out-of-line in `qwidget.cpp` — that is the
whole difference.

`QT_SYMBOL_SURFACE.md` §2 attributed the failures to const-qualification and
flagged it as a hypothesis. The hypothesis was wrong; the real split is
inline vs out-of-line. The three `QImage` accessors it removed happen to be both
const **and** out-of-line, so that removal was still correct — for a different
reason than recorded. That document's §2 should be read with this note beside it.

---

## 2. What the device actually exports

Measured, not inferred. Source: the RK3568 rootfs unpacked from
`Ascent_vrx_max_v19_2_14_UpgradeFiles.zip` (RKFW → RKAF → UBI → UBIFS), reading
`/usr/lib/libQt5Widgets.so.5.15.10` — 8,835 exported symbols.

| Symbol | Status |
|---|---|
| `_ZN7QWidget4moveEii` | absent (inline) |
| `_ZN7QWidget6resizeEii` | absent (inline) |
| `_ZN7QWidget11setGeometryEiiii` | absent (inline) |
| `_ZNK7QWidget8geometryEv` | absent (inline) |
| **`_ZN7QWidget4moveERK6QPoint`** | **EXPORTED** |
| **`_ZN7QWidget6resizeERK5QSize`** | **EXPORTED** |
| **`_ZN7QWidget11setGeometryERK5QRect`** | **EXPORTED** |
| **`_ZNK7QWidget13frameGeometryEv`** | **EXPORTED** |
| **`_ZN12QApplication17activePopupWidgetEv`** | **EXPORTED** |
| **`_ZN12QApplication17activeModalWidgetEv`** | **EXPORTED** |
| `_ZN7QWidget4hideEv`, `_ZN7QWidget4showEv` | EXPORTED (already used) |

Stronger than "exported": **GlassesUI's own import table already contains**
`_ZN7QWidget11setGeometryERK5QRect`, `_ZN7QWidget4moveERK6QPoint`,
`_ZN7QWidget6resizeERK5QSize` and `_ZN7QObject18installEventFilterEPS_`. They are
already bound in the exact process the shim is injected into.

> **Two measurements were discarded before this one.** A raw `grep` of the
> compressed firmware image, and an exact-match that missed the `@@Qt_5` version
> suffix. Both reported *known-proven* control symbols as absent, which is what
> exposed them. Any symbol query here must carry controls; without them this
> table would have been confidently wrong twice.

### Version caveat

The rootfs read is **19.2.14**; the bench unit may be on another release. Qt is
5.15.10 in both and the inline/out-of-line split is a property of Qt's own
headers, so the geometry result transfers. The GlassesUI binary examined
(`338a3471…`) is **not** the recorded bench binary (`631bb9d9…`), so
"GlassesUI uses QMenu and modal QDialog" is re-confirmed at the bench by the
`menu_detection_mechanism` and `popup_detects`/`modal_detects` counters rather
than assumed here.

---

## 3. What GlassesUI's menus actually are

From its import table:

* **QMenu** — 20 symbols, including `_ZN5QMenuC2EP7QWidget` (constructor) and
  overrides of `paintEvent`, `keyPressEvent`, `hideEvent`, `mousePressEvent`.
  GlassesUI subclasses `QMenu`. A `QMenu` is a **popup**.
* **QDialog** — 17 symbols, including `_ZN7QDialog4execEv` (modal),
  `_ZN7QDialog4openEv`, `setVisible`, `done`/`accept`/`reject`.

So `activePopupWidget()` covers the menus and `activeModalWidget()` covers the
dialogs. Between them they describe the stock UI as GlassesUI actually builds it.

---

## 4. The change

Entirely inside `src/ascent_frame_overlay.c`.

```c
/* Qt passes QPoint/QSize/QRect by const reference -> pointer to a small POD:
 *   QPoint {x, y}            2 ints
 *   QSize  {w, h}            2 ints
 *   QRect  {x1, y1, x2, y2}  4 ints   (x2/y2 INCLUSIVE) */
typedef void  (*fn_move_pt)(void*, const int*);
typedef void  (*fn_resize_sz)(void*, const int*);
typedef void  (*fn_setgeom)(void*, const int*);
typedef void *(*fn_w0)(void);
```

resolved with `rs()`, never `R()` — **nothing became hard-required**:

```c
rs("_ZN7QWidget4moveERK6QPoint",             &Q_move_pt);
rs("_ZN7QWidget6resizeERK5QSize",            &Q_resize_sz);
rs("_ZN7QWidget11setGeometryERK5QRect",      &Q_setgeom);
rs("_ZN12QApplication17activePopupWidgetEv", &Q_popup);
rs("_ZN12QApplication17activeModalWidgetEv", &Q_modal);
```

Detection, replacing the `activeWindow()` comparison:

```c
if (Q_popup || Q_modal) {
    void *popup = Q_popup ? Q_popup() : NULL;
    void *modal = Q_modal ? Q_modal() : NULL;
    if (popup && (popup == Label || popup == OVL.current)) { MenuFalsePositives++; popup = NULL; }
    if (modal && (modal == Label || modal == OVL.current)) { MenuFalsePositives++; modal = NULL; }
    if (popup) PopupDetects++;
    if (modal) ModalDetects++;
    stock_ui = popup || modal;
} else {
    stock_ui = (cand && cand != OVL.current);   /* exact Phase2B behaviour */
}
```

**Deliberately in scope and no further:**

| | |
|---|---|
| Position | resolved and reported, **not called**. Phase2D. |
| Resize | resolved and reported, **not called**. Phase2E, because `A_FRAME_W/H` are compile-time constants shared with the engine — not a shim-only change. |
| Legacy lookups | **retained**, so a bench log still shows them failing and the record stays honest. |
| Periodic `raise()` | still gone. `raise()` happens once on build and once on restore from hide. |
| Frame contract | untouched. |
| Engine | not rebuilt. |

---

## 5. Counters

| Counter | Meaning |
|---|---|
| `menu_detection_mechanism=` | `popup+modal`, `popup`, `modal`, or `activeWindow-fallback`. Logged once at startup. |
| `popup_detects=` | ticks on which a QMenu-style popup was active |
| `modal_detects=` | ticks on which a modal dialog was active |
| `menu_hides=` | overlay hidden for stock UI |
| `menu_shows=` | overlay restored |
| `menu_false_positives=` | a detector returned our own overlay or its parent. **Expected 0.** Counted so "expected" is measured. |

`map_hides=` / `map_shows=` are retained as aliases of `menu_hides`/`menu_shows`
so the existing `VRX_RETEST.md` greps keep working.

Capability lines, for Phase2D/2E planning:

```
SHIM CAP move(QPoint) resolved
SHIM CAP setGeometry(QRect) resolved - Phase2D path available
SHIM CAP resize(QSize) resolved - Phase2E path available
SHIM legacy move(int,int) NOT resolved (expected: inline in Qt headers)
```

---

## 6. Binaries

| Artifact | SHA-256 | Changed |
|---|---|---|
| `bin/ascent_map_engine` | `78cc0b3248cf22be23b0d79ff5b9ea7154fca2d6febd1b1a401d506d869e805a` | **no** — byte-identical to the hardware-tested engine |
| `bin/libascent_uart_mirror_tap.so` | `35b27ea25dc1189bedacfcf15b4193103092bec0cb66421b2e0b3c62e9b5b4b7` | **no** |
| `bin/libascent_frame_overlay.so` | `bf948c2b59d60616c358740567df828a08cc4d045935169ee7e28f186ef9b765` | **yes** (was `db0a5dc1…`) |

The engine and tap were rebuilt from unmodified source and came out
**byte-identical** to the hardware-tested copies, which also confirms this
toolchain is the one that produced Phase2A/2B.

**Transfer only the shim.** The engine on the unit is already correct.

---

## 7. Bench procedure

Prerequisite: Gate 1 and Gate 2 already passed, so the map renders and zoom
commits. This gate tests menu behaviour only.

```sh
# 1. transfer the shim ONLY, verify
sha256sum /tmp/ascent/libascent_frame_overlay.so
#   expect bf948c2b59d60616c358740567df828a08cc4d045935169ee7e28f186ef9b765

# 2. confirm the engine on the unit is untouched
sha256sum /tmp/ascent/ascent_map_engine
#   expect 78cc0b3248cf22be23b0d79ff5b9ea7154fca2d6febd1b1a401d506d869e805a

# 3. restart GlassesUI with the shim, engine already running
: > /tmp/ascent_frame_overlay.log

# 4. FIRST read the mechanism line - it decides how to read everything else
grep -E "menu_detection_mechanism|SHIM CAP|legacy move" /tmp/ascent_frame_overlay.log
```

| Mechanism line | Meaning |
|---|---|
| `popup+modal` | both detectors resolved. Full coverage. |
| `popup` or `modal` | only one resolved. Partial; report which. |
| `activeWindow-fallback` | **neither resolved.** Identical to Phase2B; expect `menu_hides=0`. Report it — it would contradict the firmware evidence. |

Then the acceptance sequence:

| Step | Action | PASS |
|---|---|---|
| 1 | normal video | map visible |
| 2 | open a stock **menu** | **map hidden**, menu fully unobstructed |
| 3 | close it | map returns |
| 4 | open a **modal dialog** (settings) | map hidden, dialog unobstructed |
| 5 | close it | map returns |
| 6 | repeat 2–5 about ten times | counters climb in step, no drift |

```sh
grep -E "menu_hides|menu_shows|popup_detects|modal_detects|menu_false_positives" \
     /tmp/ascent_frame_overlay.log
```

| Field | PASS | A bad value means |
|---|---|---|
| `popup_detects=` | > 0 after opening a menu | 0 → GlassesUI's menus are not popups on this build; capture which widget class |
| `modal_detects=` | > 0 after a settings dialog | 0 → its dialogs are not modal; report |
| `menu_hides=` / `menu_shows=` | climbing, and **equal** once back to video | hides > shows + 1 → the map is stuck hidden |
| `menu_false_positives=` | **0** | non-zero → a detector is returning our own overlay; report immediately |
| `raises=` | small and static | climbing → a periodic raise has returned |
| `sigbus=`, `torn_giveups=`, `posts_dropped=` | 0 | unchanged from Gate 2 |

**Stop immediately if:** stock video degrades, MSP OSD breaks, GlassesUI exits,
or RC/telemetry regresses.

### Rollback

One file, no engine involvement:

```sh
cp /tmp/ascent/libascent_frame_overlay_phase2b.so /tmp/ascent/libascent_frame_overlay.so
# sha256 db0a5dc1f6f1ef5c4ae85dd5ccce5c6c20ed399ab561b7f22c37094d962dd942
```
then restart GlassesUI. The engine never changed, so nothing else needs undoing.
A VRX power cycle also clears everything — all artifacts live in `/tmp`.

---

## 8. Status

| | |
|---|---|
| Symbol availability on the device's Qt | **evidence from the firmware image**, not yet re-confirmed on the bench unit |
| GlassesUI uses QMenu popups + modal QDialog | **evidence from the 19.2.14 binary**; bench-confirmed by the counters |
| Menu hide/show behaviour | **NOT YET PROVEN** — this gate |
| Live X/Y | **NOT YET PROVEN** — Phase2D, symbols resolved and reported only |
| Live resize | **NOT YET PROVEN** — Phase2E, frame-contract change |
| Engine unchanged | **verified** — rebuild is byte-identical |
