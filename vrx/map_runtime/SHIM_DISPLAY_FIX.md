# The frozen display, and the menu behind the map

2026-09-18. Two shim defects, both introduced by Phase 2, both found on real
hardware. **The engine is not involved and its binary is unchanged.**

---

## 1. The frozen display

### What the bench saw

| Evidence | Verdict |
|---|---|
| Engine starts, Qt gate passes, SQLite exposes z12–z15 | engine healthy |
| `tile_zoomcommit` increments, `map_zoom` changes | zoom works |
| Pixel-only SHA-256 differs between z15 and z12 | **the producer really is publishing different pixels** |
| `frames_taken`, `frame_paints`, `blits` all climbing | the shim is doing all its work |
| `remaps=2`, `sigbus=0`, `torn_giveups=0`, `posts_dropped=0`, `ovl_builds=1` | transport healthy, one overlay |
| Physical display stuck on the first map, still showing the 200 m scale | **consumer/display defect** |

### Two hypotheses ruled out by source

* **"QImage constructed once over stale mapped memory."** It never points at the
  mmap. `a_frame_consumer_take()` copies out of the producer mapping into
  `Scratch` — a `malloc` made once at startup and never remapped — and only
  then is anything handed toward Qt. `remaps=2` moved the *consumer* mapping;
  no Qt object ever saw it.
* **"Image object surviving producer rename/remap."** Same reason. The safety
  property asked for in the brief — copy into shim-owned stable memory before
  touching Qt — was already in place and is kept.

The defect is entirely on the Qt side of `Scratch`.

### The mechanism

The shim acquired the QImage's pixel base **once**, at build time, and wrote
through that cached pointer for the rest of the session:

```c
Q_img(img, W, H, fmt);
Bits = Q_bits(img);          /* cached for the life of the overlay */
...
memcpy(Bits, Scratch, ...);  /* every frame, straight through the cache */
```

That pattern is unsound under Qt, because `QImage::bits()` is **non-const and
calls `detach()`**: the moment the image data is shared, the correct base
changes and the cached one is somebody else's buffer.

The hardware-proven POC shim used **the same pattern** — and worked. The
difference is one constant:

| | proven shim | Phase 2 |
|---|---|---|
| `QImage` format | `Format_ARGB32` (5) | **`Format_RGB32` (4)** |

which decides the branch taken in `QRasterPlatformPixmap::createPixmapForImage`:

```cpp
if (sourceImage.format() == format) image = sourceImage;                   // SHALLOW
else                                image = sourceImage.convertToFormat(…); // DEEP COPY
```

* **ARGB32** differs from the raster pixmap's native premultiplied format, so
  every `convertFromImage()` **deep-copied the current pixels**. The cached
  pointer was still wrong in principle, but the per-frame deep copy hid it.
* **RGB32** *equals* that native format, so the pixmap took a **shallow share**
  of our `QImageData`. The `QPixmap` — and the `QLabel`'s own copy of it — then
  referenced the very buffer we were mutating behind Qt's back, and Qt's
  copy-on-write and `cacheKey()` machinery was free to treat it as unchanged.

**This was my change.** `PHASE2_REVIEW_NOTES.md` flagged it as "the one design
decision a reviewer should challenge" — a hardware-proven parameter altered on
reasoning rather than measurement. The bench has answered.

### Why every counter rose while nothing moved

Each counter measures *our* work, and all of it was correct:

| Counter | Proves | Why the screen could still freeze |
|---|---|---|
| `frames_taken` | a new frame reached `Scratch` | `Scratch` is not the display |
| `frame_paints` | the paint policy saw a new sequence | a decision, not a paint |
| `blits` | `convertFromImage` succeeded; `setPixmap`+`update` were called | Qt was *told*; it was entitled to conclude the content was unchanged |
| `ovl_builds=1` | the QImage/QPixmap/QLabel trio was built once | **one stale binding persisted all session** |

### The fix

`src/ascent_surface.{h,c}` — a small module whose single job is:

> Every accepted frame is copied into the surface's **current** pixel base,
> re-acquired immediately before the copy, never into one cached from an
> earlier frame.

```c
au8 *base = s->acquire(s->user);   /* QImage::bits() - detaches if shared */
if (!base) { s->acquire_failures++; return 0; }   /* and we do NOT present */
... copy ...
```

Three changes in the shim:

1. **The cached `Bits` is gone.** `surface_acquire()` calls `Q_bits(Image)`
   live, once per published frame.
2. **A failed acquire does not present.** Previously the code would have gone
   on to `convertFromImage`/`setPixmap`, re-showing whatever Qt still held —
   the frozen-frame symptom itself. It now skips and counts `present_skipped`.
3. **The format default is back to the hardware-proven `ARGB32`.**
   `ASCENT_OVERLAY_FMT=rgb32` still selects RGB32 and is now *safe* because the
   base is re-acquired — but it has never been shown to work on a device and is
   not the default.

`Scratch` remains the only stable pixel source, so no Qt object can hold a
pointer into producer memory. That property is unchanged.

### The regression harness

`tests/test_surface.c` (**50 checks**) drives the **real** `ascent_frame.c`
producer and consumer over a real mmap'd file, and the **real**
`ascent_surface.c`. Qt is replaced by a deliberately hostile acquirer that
returns a **different buffer on every call** — exactly what a detaching QImage
does — and poisons each buffer before handing it out, so stale content cannot
masquerade as fresh.

It publishes two payloads that differ at **every pixel** and asserts the second
reaches the buffer that would be painted. It also carries the **control**: the
old cached-base implementation, run through the same test, and asserted to
**fail** it — so the harness is proven to discriminate rather than merely pass.

Also covered: 200 alternating frames; acquire failure (nothing written, last
good frame intact, next frame recovers); a padded stride with a 4 KiB guard
band; a stride below the packed width being clamped rather than overlapping
rows; and delivery **across a producer restart and remap**. Plus source
assertions that the cached pointer cannot be reintroduced.

---

## 2. The stock menu behind the map

### Cause

Phase 2 added a 0.5 Hz `raise()` for "z-order recovery". The hardware-proven
shim calls `raise()` **once**, when the overlay is built. The periodic version
reasserts the map above anything GlassesUI shows afterwards — including menus —
every two seconds. With `QWidget::geometry()` unresolved on this target the
popup filter could not compensate (`ovl_popup_rej=0`), so nothing held it back.

### Fix, in two parts, neither requiring a new hard symbol

**1. The periodic re-raise is OFF by default** (`ASCENT_OVERLAY_RAISE_MS=0`).
`raise()` happens once at build, exactly as in the proven shim. A widget
GlassesUI shows *later* then lands above the map naturally, which is ordinary
Qt sibling ordering. This alone removes the reported defect, and it is a
reversion to proven behaviour rather than a new mechanism.

**2. The map yields to stock dialogs.** When `QApplication::activeWindow()` is
a window other than the one the overlay is parented to, a stock dialog or menu
owns the screen: the map is hidden and restored when focus returns.

* `QWidget::hide()` is resolved **optionally** (`rs()`, never `R()`). If it is
  absent the shim logs so and skips this entirely — part 1 still applies.
* While hidden the shim keeps consuming frames, so the transport stays healthy
  and staleness detection keeps working. It simply never presents.
* On restore it re-raises **once** and forces one repaint of the live frame,
  so the map comes back current rather than stale.
* Counters: `map_hides`, `map_shows`.

This satisfies the stated requirement — *"if reliable z-order insertion is not
possible, hide the map while stock menu/dialog UI is active, then restore it on
return to video"* — without adding a required dependency.

### Honest limit

Part 2 detects a stock dialog only when it is a **separate active window**. If
GlassesUI's menu is instead a child widget inside the same top-level window,
`activeWindow()` does not change and the hide will not fire. Part 1 still
covers that case, because we no longer re-raise above it. Which of the two
applies on this device is a bench observation: watch `map_hides` during a menu
interaction.

---

## 3. What did not change

* **`bin/ascent_map_engine` is byte-identical** —
  `78cc0b3248cf22be23b0d79ff5b9ea7154fca2d6febd1b1a401d506d869e805a`.
  `ascent_surface.c` is linked into the shim only, so the engine could not move.
* **`bin/libascent_uart_mirror_tap.so` is byte-identical** to Phase 1.
* No engine source touched: paging, zoom, cache, transitions, negative cache,
  corrupt-tile handling, telemetry/render position consistency all unchanged.
* `src/ascent_frame.c` untouched — producer restart and remap handling is the
  same code, and the harness re-proves it end to end.
* No `/dev/fb0` path, no UART ownership, no new hard-required Qt symbol.
* `ovl_builds` behaviour unchanged: the overlay is still built once per genuine
  window change, and the rebuild cap still bounds it.
* GUI posting still bounded at `A_MAX_PENDING` = 2.

## 4. Qt symbols: what moved

| Symbol | Before | Now |
|---|---|---|
| `_ZN6QImage4bitsEv` | hard-required, called **once** | hard-required, called **once per frame** |
| `_ZN7QWidget4hideEv` | — | **optional**, for the z-order fallback |
| `_ZN7QWidget5raiseEv` | hard-required, called every 2 s | hard-required, called **once** at build (+ once on restore) |

No symbol was added to the hard-required set. Full accounting stays in
`QT_SYMBOL_SURFACE.md`.
