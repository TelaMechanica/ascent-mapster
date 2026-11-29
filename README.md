# ASCENT Mapster

Mapster is a **standalone ASCENT widget** for offline map building, overlay
import, situational-awareness (CoT) display and map delivery to a MAX receiver.
It is the same class of package as Tracker: a self-contained bundle with its own
loopback host server and its own `widget/` UI. The base host application
(Ascent Control / Ascent Control+) only scans, moves, loads and unloads widgets.

- **id:** `mapster` · **display name:** `ASCENT Mapster` · **version:** `0.1.0`
- Mapster is **not** an AC+-gated extension. See [docs/BOUNDARY.md](docs/BOUNDARY.md).

## What it does

On the PC you pick a map area (Leaflet picker, basemap, lat/lon or MGRS, zoom and a
size budget), **estimate** and **build** an offline tile package, import **KMZ/KML and
GRG overlays**, and take in **CoT (TAK)** tracks for situational awareness, with
RC-driven zoom. The finished map is then **deployed to a MAX receiver** to render on
the goggles screen.

Host-local work — area pick, estimate, build, overlay and CoT ingest, compose — runs
standalone. Receiver-facing operations (deploy, on-goggles render, stored-map select,
VRX status/runtime) require a connected receiver: they are wired but **not
hardware-qualified** in this build, and the MAX install recipe
(`receiver/install-max.sh`) is still a skeleton. See
[docs/qualification-and-host-integration.md](docs/qualification-and-host-integration.md).

## Layout

- `widget/` -- the Mapster UI (map builder, overlay/CoT, RC-zoom, deploy) + vendored Leaflet.
- `host/` -- pure-stdlib map pipeline (tiles, compose, KMZ/GRG, CoT, MGRS, feed,
  RC-zoom, stored maps, VRX runtime), the map source catalogue and the Windows
  map compositor. `host/widget_server.py` is the standalone monitor.
- `receiver/` -- MAX on-device start hook and boot script (`install-max.sh` is a
  skeleton this build).
- `vrx/map_runtime/` -- receiver map-engine SOURCE subtree (built binaries excluded).
- `tools/` -- SDK preview, standalone bundle and MAX receiver package builders.
- `tests/` -- host tests for the map pipeline, server routes and new modules.

## Host checks

```
python -m pip install -r host/requirements.txt
python -m pytest tests
node --check widget/mapster.js
python tools/build_sdk_preview.py mapster-sdk-preview.zip
python tools/build_mapster_widget.py mapster-standalone.zip    # from a committed revision
```

The SDK preview validates and catalogs under the public ASCENT Control Widget
SDK 0.1. The MAX receiver qualification package is built and verified separately
and keeps the hash-pinned external-binary model (no raw ELFs in this repo):

```
python tools/build_max_receiver_package.py DEVICE_TOOLS mapster-max-1.2.2-qualification.zip
python tools/verify_max_receiver_package.py mapster-max-1.2.2-qualification.zip
```

These checks use synthetic data. They do not qualify hardware, on-VRX display or
receiver output.
