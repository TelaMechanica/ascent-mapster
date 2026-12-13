# Migration decisions -- Mapster as a standalone widget

These decisions govern the Mapster migration. They are requirements for the
migration work, not a claim that the widget is already hardware-qualified or that
the full UI/route port is finished.

## Product shape

- Mapster is a **standalone ASCENT widget** named plain `mapster` (display
  "ASCENT Mapster"), structured like Tracker: its own loopback host server plus
  its own `widget/` UI. The base host (AC / AC+) only scans, moves, loads and
  unloads widgets.
- Mapster is **not** an AC+-gated extension. The prior "Mapster+" framing, the
  `requires_product = 'ascent-control-plus'` manifest and the
  `ascent_core.packages.authorize_execution` facade are removed. Base Ascent
  Control installs and runs it.
- Version `1.2.3`.

## Source of truth

- Modules are imported from the consolidated local tree
  (`ascent-consolidated-2026-10-05`). Where the legacy repo and the consolidated
  tree disagree, the **newest in-tree copy wins** -- it supersedes the stale
  `caddx_kmz` / `caddx_map_composite` copies carried in the old component.
- Receiver binaries are **not** committed as raw ELFs. The Ascent VRX Max receiver package
  keeps the hash-pinned external-input model: the builder reads reviewed binaries
  from a local device-tools directory and pins them by sha256.

## Scope kept host-side

- Display profiles and the Widget Layout tab stay in AC+. Mapster does not vendor
  `caddx_display_profiles.py`; the MAPS "Widget Layout" tab is a host hand-off.

## Privacy and provenance

- No personal account names, home paths or cloud-folder paths in published text,
  filenames or history. No real BBIDs / MAC addresses; protocol tests use
  synthetic fixtures.
- Binaries, captures and sealed assets are reviewed separately and are not
  blindly copied from the old tree.

## Deferred (careful, later phases)

- **Full UI port:** lift `renderMaps()` and its panels (reference
  `runtime/www/app.js:8802`) onto the vendored Leaflet map.
- **Host route-wiring:** lift the `/api/maps/*`, `/api/cot/*`, `/api/rc-zoom` and
  `/api/vrx-runtime/*` dispatch and handlers from `runtime/dev_harness.py` into
  `host/widget_server.py`.
