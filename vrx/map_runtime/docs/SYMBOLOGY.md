# Symbology

## This is not MIL-STD-2525

No part of this package implements or claims MIL-STD-2525. What it implements is
an **affiliation-indicative symbol set**: it conveys affiliation by frame shape
and colour, plus a single battle-dimension letter. There is no function-symbol
atlas, no modifier fields, no echelon, no status, no mobility.

Saying so precisely matters, because the previous build's defect was not that it
overclaimed — the note there was honest — but that the *implemented subset* drew
confident military frames for types it had not classified.

## The rule that replaced the defect

Affiliation is read **only** from `a-` (atom) types, and only when the
affiliation field is a single character followed by end-of-string or a hyphen.
Everything else is `GENERIC`, which draws a deliberately non-military marker.

This is what fixes the `b-m-p-s-p-i` case: the ordinary ATAK point-of-interest
marker is a `b-` type, carries no affiliation at all, and previously rendered as
a friendly unit frame because the classifier took "the character after the first
hyphen".

## The table

| Affiliation | CoT letter | Shape | Colour | Dashed |
|---|---|---|---|---|
| Friend | `f` | rectangle | `#40A8FF` blue | no |
| Assumed friend | `a` | rectangle | `#40A8FF` blue | **yes** |
| Neutral | `n` | square | `#40D060` green | no |
| Hostile | `h` | diamond | `#FF4040` red | no |
| Joker | `j` | diamond | `#FF4040` red | **yes** |
| Faker | `k` | diamond | `#FF4040` red | **yes** |
| Suspect | `s` | diamond | `#FF9030` **amber** | **yes** |
| Unknown | `u` | quatrefoil | `#FFD040` yellow | no |
| Pending | `p` | quatrefoil | `#FFD040` yellow | **yes** |
| None specified | `o` | quatrefoil | `#C0C0C0` grey | no |
| Other | `x` | quatrefoil | `#C0C0C0` grey | no |
| **Generic** (no affiliation in the type) | — | **ring + centre dot** | `#00E0E0` cyan | no |
| MAVLink mission waypoint | — | ring | `#FFFF00` yellow | no |

Three deliberate choices:

* **Suspect is amber, not red.** The previous build drew suspect and hostile
  identically. On a tactical display that is a material error: a suspect contact
  is not a confirmed hostile.
* **Joker and Faker are hostile-shaped.** They are hostile-acting. The previous
  build drew them friendly.
* **Dashed means "not confirmed"** — assumed, suspect, pending, joker, faker.

## Shape and colour cannot diverge

`a_sym_style_for()` is the single source of shape, colour and dash. The previous
build had two independent functions with *different* fall-throughs — `cot_symbol()`
fell through to FRIENDLY while `cot_color()` fell through to UNKNOWN — so eight
of fourteen realistic types drew a friendly frame in unknown-yellow.
`tests/test_symbols.c` asserts that no affiliation can produce a friendly shape
unless it is friendly, and that friendly-blue never appears on a non-rectangle.

## Known legibility limit

At 600×340 the friendly rectangle (28×20 px) and the neutral square (24×24 px)
are close in appearance, and colour is what separates them. That is recorded as
bench item 13 in `PROVEN_STATE.md` rather than guessed at from a desk.

## Battle dimension

The character after the second hyphen of an `a-` type, uppercased, drawn small
inside the frame — `G` ground, `A` air, `S` sea surface, `U` subsurface.

A cue is drawn **only when the type declared one**. The previous build drew `?`
inside every frame, including for types that structurally cannot have a
dimension.
