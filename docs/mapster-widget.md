# ASCENT Mapster widget

Mapster builds maps offline, imports overlays and displays CoT tracks.
Its desktop monitor serves the UI on loopback. Receiver operations use
model-specific packages. Check the [receiver table](../README.md#desktop-and-receiver-features)
before selecting a payload.

## Components

- **`widget/`** -- the loopback UI with Leaflet, map estimate and build, stored maps,
  overlays, CoT, RC zoom, and receiver dataset controls.
- **`host/`** -- pure-stdlib map pipeline: tile build/compose (`caddx_map_tiles`,
  `caddx_map_composite`, `caddx_tile_image`), KMZ/KML import (`caddx_kmz`), GRG
  conversion, CoT reception (`caddx_cot`), MGRS (`caddx_mgrs`), aircraft feed
  (`caddx_map_feed`), RC-zoom (`caddx_rc_actions`, `map_rc_control`,
  `map_rc_source`, `native_rc_observer`), stored maps (`stored_map_names`,
  `mapster_storage`), VRX runtime (`caddx_vrx_runtime`), the map source catalogue
  (`host/map_sources/`) and the Windows map compositor (`host/device_tools/`).
- **`receiver/`** -- on-device start hook (`S99zascent`) and boot script
  (`ascent-start.sh`). `install-max.sh` stages and verifies the reviewed Ascent VRX Max files.
- **`vrx/map_runtime/`** -- the receiver map-engine SOURCE subtree (built
  binaries excluded).

## Running the monitor

```
python host/widget_server.py --port 0                     # builder only, no receiver
python host/widget_server.py --port 0 \
    --receiver 192.168.3.102 --ssh-key <managed Service Mode key>
```

The server prints its loopback URL and serves the widget shell plus a `/status`
probe and the map/CoT/RC-zoom/VRX-runtime routes, dispatched to `map_service`.

## Configured receiver

The widget binds to **one** receiver, named with `--receiver <ip>` (the standalone
equivalent of AC+'s Service-Mode-selected device). Map dataset operations run against
it over the vendored `ascent_runtime_bridge` client (`caddx_vrx_runtime`, TCP
`--vrx-port`, default 50140); the receiver-software reads the bridge does not carry
(storage `df`/`mount`, the overlay show-flag) use SSH with the managed Service Mode
key (`--ssh-key`). Options: `--vrx-port`, `--source-ip` (the PC address that faces
the receiver; auto-detected by routing when omitted), `--ssh-user`, `--ssh-port`,
`--ssh-key`, `--ssh`.

With **no** receiver configured, every receiver operation fails closed with the
honest `RECEIVER_REQUIRED`; a configured-but-unreachable receiver fails with the
bridge's own `BRIDGE_*` / `NO_CORRELATED_NETWORK_BINDING`. Nothing fakes success or
fabricates device state.

Because the standalone has no USB-ContainerId correlation, the socket's local source
address is the one that routes to the configured receiver. AC+ keeps the stricter
per-unit binding; here the operator has named the single receiver, so routing-based
selection is the documented trade-off.

### Engine / software-install boundary

This deploys map **datasets** to a receiver whose Mapster engine, runtime bridge and
overlay are **already installed** (the bridge must be listening). Installing that
software stays the **AC+ host's Widget Manager lifecycle**: it needs the private,
hash-pinned engine payload (`tools/build_max_receiver_package.py` — binaries not in
this repo), the file transaction in `receiver/install-max.sh`, and separate
runtime verification. AC+ integration of the transaction remains pending. The Mapster receiver page manages the dataset and its display.

The standalone `GET /api/maps/software` reports whether the installed engine
matches the qualified Ascent VRX Max payload. The standalone `POST /api/maps/software/unload`
with an empty JSON object
removes the independently owned engine from the exact Ascent VRX Max qualification
layout. It stops the identified engine process and verifies the remaining
shared manifest. Shared bridge and overlay software, stored maps, and other
widget settings stay in place. Modified installations and concurrent deploys
are refused. The command is fixture-tested and still needs AC/AC+ wiring and
a receiver qualification run.

## Ascent VRX receiver packages

Use `python -m tools.build_vrx_kit REFERENCE OUTPUT` from the repository
root with the reviewed receiver reference files and a new output directory.
The builder verifies all ten worker commands and eleven archives. Stock
installation and Industrial restoration use different payloads. The host
must identify the installed supervisor before offering an action. Preserve
shared components, Picker settings and existing datasets. Check the
microSD mount and available space before uploading maps.

A successful build establishes file identity. Physical qualification still
requires startup, display, RC zoom, independent removal and recovery on the
selected receiver.

## Host checks

```
python -m pytest tests
node --check widget/mapster.js
python tools/build_sdk_preview.py mapster-sdk-preview.zip
python tools/build_mapster_widget.py mapster-standalone.zip   # from a committed revision
```

These use synthetic data and a fake runtime-bridge double. They do not qualify
hardware, on-VRX display or receiver output.

## Ascent VRX shared startup

On the first-generation Ascent VRX, Mapster and Picker share a passive RC
input reader. The desktop package version and shared startup version are
independent. Startup 1.2.10 skips the Ground executable observed on 19.2.17.
Startup 1.2.11 recognizes that build and retains the 19.2.14 selection.

The receiver selects the reader when Ground starts. A successful package
import or an idle map engine does not prove that the reader started. Check
for fresh channel changes and a visible zoom change after a receiver restart.
The native display has its own startup and fallback path. If a map fails to
appear, check display status separately from the selected map and input.
