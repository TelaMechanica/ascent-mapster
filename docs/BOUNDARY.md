# Mapster boundary

ASCENT Mapster is a **standalone ASCENT widget**, not an edition-gated extension.
It is the same class of package as Tracker: a self-contained bundle with its own
loopback host server (`host/widget_server.py`) and its own widget UI (`widget/`).
The base host application (AC / AC+) only scans, moves, loads and unloads widgets;
it does not host Mapster's logic.

- **id:** `mapster`
- **display name:** `ASCENT Mapster`
- **version:** `0.1.0`

## What belongs to Mapster

CoT XML reception and parsing, KMZ/KML overlay import, GRG raster conversion /
flattening, raster map-tile building and composition, the map source catalogue
(`host/map_sources/`), MGRS conversion, the aircraft map feed, RC-zoom control,
the VRX runtime client, the stored-map registry, and the Ascent VRX Max receiver map engine
(delivered as a separately built, hash-pinned package, not raw binaries in this
repo). Their implementation, UI, host routes, tests and documentation live here.

## No AC+ gate

Mapster does **not** require Ascent Control+ for installation or execution. The
earlier "Mapster+" component wrapped every operation in
`ascent_core.packages.authorize_execution` behind a `requires_product =
'ascent-control-plus'` manifest; that authorization facade
(`mapster_plus_operations.py` / `mapster_plus_installation.py`) has been removed.
Mapster installs and runs as an ordinary standalone widget. Receiver access and
actual receiver readiness remain separate, per-device conditions wherever a
receiver is used -- those guards are unchanged and are not an edition gate.

## Host-side hand-off: Display profiles and Widget Layout

Display profiles and the Widget Layout tab stay **host-side in AC+**. Mapster does
not vendor `caddx_display_profiles.py`. The MAPS "Widget Layout" surface is a
hand-off to the host, not a Mapster-owned panel.

## Still true

The vendored host modules are extracted from a mixed legacy tree; integration and
on-device behaviour still require their own bench validation. A folder name or a
loaded-widget toggle does not complete that work. A flattened GRG output is an
ordinary tile dataset; retaining or displaying it does not require any special
edition.
