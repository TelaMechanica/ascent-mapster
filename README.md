# ASCENT Mapster

Mapster is a standalone ASCENT widget for building offline maps and displaying
overlays and CoT tracks. It runs its own desktop interface in ASCENT Control
and ASCENT Control+. See [widget boundaries](docs/BOUNDARY.md).

## Desktop and receiver features

Import Mapster to select an area, estimate tile size, build an offline map,
and add KMZ, KML or GRG overlays. These tools work without a connected receiver.
Use the sidebar to return to Mapster.

To send a map or select a stored map, connect a compatible receiver and load
the matching runtime in Widget Manager. Importing the desktop package alone
does not install anything on the receiver.

| Receiver | What this repository provides |
|---|---|
| Ascent VRX | Component archive, inventory checks and separate stock and Industrial installation paths. Receiver qualification remains open. |
| Ascent VRX Pro | The shared hardware catalog identifies this model. This revision has no dedicated receiver package for it. |
| Ascent VRX Max WF | Separate receiver package and startup scripts. A bench run on firmware 19.2.17 verified ten stored-map changes through AC+. It did not verify the picture on the display. |
| Ascent VRX Max HF | The shared catalog identifies the HF variant separately. The WF bench result does not qualify HF. |

See [qualification and host integration](docs/qualification-and-host-integration.md)
for package requirements, build commands and the limits of the bench results.

## Layout

- `widget/` -- the Mapster UI (map builder, overlay/CoT, RC-zoom, deploy) + vendored Leaflet.
- `host/` -- pure-stdlib map pipeline (tiles, compose, KMZ/GRG, CoT, MGRS, feed,
  RC-zoom, stored maps, VRX runtime), the map source catalogue and the Windows
  map compositor. `host/widget_server.py` is the standalone monitor.
- `receiver/` -- receiver installation, inventory and startup scripts.
- `vrx/map_runtime/` -- receiver map-engine SOURCE subtree (built binaries excluded).
- `tools/` -- SDK preview, standalone bundle and receiver package builders.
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
SDK 0.1. The Ascent VRX Max receiver qualification package is built and verified separately
and keeps the hash-pinned external-binary model (no raw ELFs in this repo):

```
python tools/build_max_receiver_package.py DEVICE_TOOLS mapster-max-1.2.2-qualification.zip
python tools/verify_max_receiver_package.py mapster-max-1.2.2-qualification.zip
```

These checks use synthetic data. They do not qualify hardware, on-VRX display or
receiver output.
