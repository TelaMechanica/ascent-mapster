# ASCENT Mapster widget

Mapster is a standalone ASCENT widget for offline map building, overlay import,
situational-awareness (CoT) display and map delivery to a MAX receiver. The
monitor runs on the PC and serves its UI on loopback; the MAX receiver map engine
is delivered as a separate, hash-pinned qualification package.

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
  (`ascent-start.sh`). `install-max.sh` is a SKELETON installer in this build.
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
this repo), the guarded install/rollback (`receiver/install-max.sh` is a deliberate
skeleton), and the GlassesUI relaunch. Manage the receiver software in Ascent
Control. The Mapster receiver page manages the dataset and its display.

The standalone `GET /api/maps/software` reports whether the installed engine
matches the qualified MAX payload. The standalone `POST /api/maps/software/unload`
with an empty JSON object
removes the independently owned engine from the exact MAX qualification
layout. It stops the identified engine process and verifies the remaining
shared manifest. Shared bridge and overlay software, stored maps, and other
widget settings stay in place. Modified installations and concurrent deploys
are refused. The command is fixture-tested and still needs AC/AC+ wiring and
a receiver qualification run.

## Host checks

```
python -m pytest tests
node --check widget/mapster.js
python tools/build_sdk_preview.py mapster-sdk-preview.zip
python tools/build_mapster_widget.py mapster-standalone.zip   # from a committed revision
```

These use synthetic data and a fake runtime-bridge double. They do not qualify
hardware, on-VRX display or receiver output.
