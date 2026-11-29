# Qualification and host integration

This document records what the Mapster host checks prove, what they do not, and
the open items before the widget is bench-ready. It is the standalone equivalent
of Tracker's qualification note.

## What the host checks cover

- The vendored host modules import and their ported unit tests pass
  (`tests/test_cot_parsing.py`, `test_kmz_overlay.py`, `test_map_composite.py`).
- The standalone-widget boundary holds: the AC+ authorization facade is gone and
  no `requires_product` / `authorize_execution` gate survives in the host sources
  (`tests/test_operation_dependencies.py`).
- The widget shell parses (`node --check widget/mapster.js`).
- The SDK preview package builds deterministically and validates/catalogs under
  the public ASCENT Control Widget SDK 0.1 as id `mapster`.
- The standalone bench bundle builds deterministically.

These use synthetic data only. **They do not** qualify hardware, on-VRX map
display, receiver output, standalone cold boot or the MAX receiver package on a
device.

## Open items (deferred, careful phases)

1. **Host route-wiring.** `host/widget_server.py` declares the map / CoT /
   RC-zoom / VRX-runtime route surface but returns `501` for all of it. The
   handlers must be lifted from `runtime/dev_harness.py` with their module
   singletons (map builder, CoT listener, RC-zoom controller, VRX runtime client).
2. **Full UI port.** The widget is a placeholder shell. `renderMaps()` and its
   panels (`runtime/www/app.js:8802`) must be ported onto the vendored Leaflet map.
3. **`runtime_readiness` dependency.** `map_rc_control` / `map_rc_source` import
   the host-side `runtime_readiness.target_key`, which is not vendored. Decide
   whether to vendor a standalone shim or provide it from the host.
4. **Receiver package on hardware.** `tools/build_max_receiver_package.py` /
   `verify_max_receiver_package.py` pin the MAX map-engine binaries by sha256
   (engine_version `1.2.2`); deployment and on-device display are separately
   validated and are not covered here.
5. **`install-max.sh`.** The MAX installer is a skeleton; the real guarded
   install/rollback is not written in this pass.
6. **Format compatibility path.** See `FORMAT_COMPATIBILITY.md`: the tested
   compatibility path for existing receiver runtimes and map packages is still
   required.

## Display profiles / Widget Layout

Host-side in AC+. Not part of the Mapster package. The MAPS "Widget Layout" tab is
a host hand-off.
