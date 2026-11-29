# ASCENT Mapster widget

Mapster is a standalone ASCENT widget for offline map building, overlay import,
situational-awareness (CoT) display and map delivery to a MAX receiver. The
monitor runs on the PC and serves its UI on loopback; the MAX receiver map engine
is delivered as a separate, hash-pinned qualification package.

## Components

- **`widget/`** -- the loopback UI (shell + Leaflet). SKELETON in this build: the
  full map UI (source list, tile-area estimate/build, stored maps, KMZ/GRG import,
  CoT live view, RC-zoom, aircraft feed) is ported in a later phase from the
  AC/AC+ desktop (`runtime/www/app.js`, `renderMaps()`).
- **`host/`** -- pure-stdlib map pipeline: tile build/compose (`caddx_map_tiles`,
  `caddx_map_composite`, `caddx_tile_image`), KMZ/KML import (`caddx_kmz`), GRG
  conversion, CoT reception (`caddx_cot`), MGRS (`caddx_mgrs`), aircraft feed
  (`caddx_map_feed`), RC-zoom (`caddx_rc_actions`, `map_rc_control`,
  `map_rc_source`, `native_rc_observer`), stored maps (`stored_map_names`,
  `mapster_storage`), VRX runtime (`caddx_vrx_runtime`), the map source catalogue
  (`host/map_sources/`) and the Windows map compositor (`host/device_tools/`).
- **`receiver/`** -- on-device start hook (`S99zascent`) and boot script
  (`ascent-start.sh`). `install-max.sh` is a SKELETON installer in this build.
- **`vrx/map_runtime/`** -- the receiver map-engine SOURCE subtree (built
  binaries excluded).

## Running the monitor (skeleton)

```
python host/widget_server.py --port 0
```

The server prints its loopback URL and serves the widget shell plus a `/status`
probe. The map/CoT/RC-zoom/VRX-runtime routes are declared (`ROUTE_TABLE`) but
return `501 NOT_IMPLEMENTED` until the deferred route-wiring phase lifts the
handlers from `runtime/dev_harness.py`.

## Host checks

```
python -m pytest tests
node --check widget/mapster.js
python tools/build_sdk_preview.py mapster-sdk-preview.zip
python tools/build_mapster_widget.py mapster-standalone.zip   # from a committed revision
```

These use synthetic data. They do not qualify hardware, on-VRX display or
receiver output.
