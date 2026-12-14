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
display, receiver output, standalone cold boot or the Ascent VRX Max receiver package on a
device.

## Receiver integration

The standalone host serves its map, CoT, RC-zoom, storage, and VRX runtime
routes. The widget UI exposes map building and dataset deployment. Test fixtures
cover these routes with synthetic inputs and a simulated receiver bridge.

Dataset deployment requires a loaded receiver runtime. The private Mapster bench
draft includes the standalone desktop ZIP and separate Ascent VRX Max receiver ZIP. Its
`ascent-mapster-sdk-bench-7b23bf4.zip` asset collects the desktop and receiver
packages for Windows AC+ publish 4031, built from `7b23bf4`, along with the three
SDK lifecycle descriptors and a checksum inventory. The matching standalone
ZIP is `ascent-mapster-bench-7950c61.zip`, available separately and inside the
kit. Its Show and Hide controls preserve the receiver lifecycle state.
The Windows host verified the Hide broker with a synthetic receiver reply.
Physical visibility and persistence still require bench evidence.
Use `python tools/verify_bench_kit.py KIT.zip --sha256 RELEASE_SHA256` to check
the outer release digest and every inventoried file before staging. The
4031 kit SHA-256 is
`013c8591c7474a3673c4f7e4429c59db75369cd6eeca1c0b04a703aca506bf6c`.
For Windows AC+ 4033 use `ascent-mapster-bench-a247adf.zip`, included in
the portable 4033 build and available separately in the private draft.
Its receiver tabs follow the reviewed view's receiver binding. The
receiver payloads and descriptors from the 4031 kit also apply to 4033.
Import the desktop ZIP for local tile building. Use the selected receiver's Load action in Widget Manager
for receiver features. A desktop import alone does not load a receiver.

An earlier Ascent VRX Max bench build verified deployment, slot selection and recovery on
a software reboot. The 4031 kit has Windows host and package verification.
Physical overlay visibility, Ascent VRX Max Update and cold boot, and Ascent VRX receiver
qualification remain open. See [format compatibility](FORMAT_COMPATIBILITY.md)
for the map package and receiver runtime contract.

## Display profiles / Widget Layout

Host-side in AC+. Not part of the Mapster package. The MAPS "Widget Layout" tab is
a host hand-off.

## Ascent VRX receiver component archive

Run `python tools/build_classic_receiver_package.py NATIVE_GND485 classic-components.zip`
with the preserved revision 12 files from the Industrial qualification tree.
Run `python tools/verify_classic_receiver_package.py classic-components.zip`
with the AC Widget SDK on Python’s module search path to check the exact archive.
The builder checks the Mapster engine, bridge, and shared reference hashes.
The archive contains the engine, bridge, and a component inventory. Picker
binaries and the shared launchers remain outside it. The inventory records
the legacy shared hashes for comparison during integration.

This archive supplies components for offline integration. AC+ 4031 registers
separate Ascent VRX stock and Industrial lifecycle adapters. The adapters check
ownership and the exact receiver state before applying a lifecycle operation.

The Ascent VRX supervisor candidate in `receiver/classic-supervisor.sh` retains
the shared launcher behavior and honors the per-widget Mapster unload marker.
A host fixture verifies that it stops the map engine without restarting
Picker or the bridge, and restarts the engine when the marker clears.
The archive builder does not deploy this candidate.

The offline install planner accepts a complete, receiver-bound inventory from
its caller. It reports missing Mapster components only when all shared files
match, including the marker-aware supervisor. It declines the historical
combined supervisor, missing shared files and different installed component
hashes. This is a planning check. The caller must still prove device identity
and inventory freshness and verify the result of each receiver transaction.

The offline supervisor upgrade planner accepts only the exact revision 12
launcher, manifest and checksum list. It produces a coordinated set of three
replacement files, labels the result as an unqualified lifecycle candidate,
and preserves the other payload checksums. A receiver adapter must still
apply and verify the set as one transaction.

The offline unload planner uses the same verified inventory and emits a removal
candidate only for the Ascent VRX Mapster engine. The shared bridge stays in
place for Picker. The receiver adapter must set the supervisor's unload marker
and verify the engine has stopped before removing its executable.

The offline status classifier requires an inventory, a marker observation and
an engine process observation for the same receiver. It reports Loaded when
the reviewed engine and bridge files are present, the engine is running and
the marker is absent. It reports Unloaded after marker creation, engine
shutdown and executable removal. Partial states remain unverified. The
caller supplies the fresh observations and verifies process ownership.

The read-only Ascent VRX inventory probe in `host/mapster_classic_inventory.py`
reports the expected file hashes, explicit absences, the unload marker and
whether a process runs the expected engine path. It rejects multiple matching
processes and a deleted engine still in use. Its parser rejects duplicate,
incomplete and malformed snapshots. AC+ must bind the probe to the selected
receiver through its verified Service Mode session.

From the Mapster root, run
`python -m tools.build_classic_status_program classic-status.zip` to build the
read-only worker and print its archive and command pins for AC's reviewed runner.
The worker archive is distinct from the Ascent VRX receiver component archive.

The Ascent VRX unload worker requires the marker-aware supervisor and its
matching control records. It creates the unload marker, waits for the engine
to stop, removes the engine and verifies the new checksum list. The marker
directory must already exist. A host fixture checks rollback after a failed
checksum replacement, preservation of Picker files, and an idempotent retry.
The worker has yet to be registered in AC+ or qualified on Ascent VRX hardware.

Build the Ascent VRX unload worker with
`python -m tools.build_classic_status_program classic-unload.zip --action unload`.
The archive includes the worker's inventory module dependency. Its exact
command approval is separate from the status worker's read-only approval.

The Ascent VRX restore command accepts a staged engine and exact loaded control
records. It verifies the unloaded state, restores the engine and records,
then clears the marker so the supervisor can start the engine. The receiver
adapter must stage these files through the verified session and confirm the
engine starts. Host tests cover tampered staging, rollback and retry.

Build the reviewed reload worker with
`python -m tools.build_classic_status_program classic-load.zip --action load`.
Build the matching staging ZIP with
`python -m tools.build_classic_restore_payload NATIVE_GND485 classic-restore.zip`.
The staging ZIP contains the exact Ascent VRX engine and the two loaded control
records. The builder prints archive and per-file hashes for AC's release payload
verifier.

To prepare an Ascent VRX Industrial revision 12 migration, run
`python -m tools.build_classic_restore_payload NATIVE_GND485 classic-migration.zip --migration`.
The staging ZIP contains the marker-aware supervisor and its matching manifest
and checksum list. It changes no Picker binaries or map data. The legacy
supervisor must be verified stopped before switching these records. A
receiver with an old supervisor still running cannot honor the unload marker.
This archive does not deploy or activate the supervisor.

The migration command refuses an enabled runtime, a supervisor lock or an
active lease. It verifies the legacy and staged records, backs up all three
control files, and verifies the replacement against the shared payload before
returning success. A failed replacement restores the original files. The
command leaves activation to the receiver adapter.

On interruption, keep the staging files and the transaction intact. Inspect
the receiver again and verify inactivity before explicitly retrying the same
migration. The worker recognizes only its own transition link. It checks
both generations of control files, the original backup for a mixed state,
and the shared payload before recovery. It refuses other locks, unknown files
and changed payloads. An already completed switch needs no second replacement.
The worker uses atomic symbolic link creation with `ln -sT`. It serializes
attempts with `flock` when available. Without it, a killed process leaves a
volatile guard until reboot. Never remove that guard to force a retry.
Confirm the receiver supports these operations before live qualification.

The activation archive retains its historical migration module as a frozen
input in `tools/compat` for the two imported path constants. Only the separate
migration archive runs the updated switch command.

Build the reviewed migration worker with
`python -m tools.build_classic_status_program classic-migrate.zip --action migrate`.
Use `classic-migration.zip` for the separate staged control files. The
migration command has its own approval and leaves the runtime stopped.

The activation worker checks the exact migrated control records and shared
payload, then invokes the verified supervisor. It requires the supervisor
lease and the expected Mapster, Picker, overlay and bridge processes before
returning success. A failed startup attempts to stop the runtime it enabled.
Visible output still requires a receiver display check.

Build the independently approved activation worker with
`python -m tools.build_classic_status_program classic-activate.zip --action activate`.
Run it only after the migration receipt confirms that the replacement records
match the installed payload.

For stock Ascent VRX integration, generate a Mapster-only supervisor with
`python -m tools.build_classic_mapster_only_supervisor native-start.sh`.
It starts the map engine and shared bridge, and the unload marker suppresses
only the engine. Host tests exercise startup, unload and reload with no
Picker executables present. The stock lifecycle also includes verified startup
attachment and restoration paths. Physical overlay and startup qualification
still require a stock Ascent VRX receiver.

Build the stock Ascent VRX runtime ZIP with
`python -m tools.build_classic_stock_payload NATIVE_GND485 classic-mapster-stock.zip`.
It contains Mapster, the independent supervisor and the shared integration
dependencies. Its manifest and startup checksum list cover the same runtime
files. It contains no Picker executables. The builder emits the pins for AC's
release payload verifier. The ZIP does not change receiver startup files.

The stock staging worker verifies every member, then creates the runtime in
a new directory. It accepts an exact inactive staging retry and preserves
unrelated or existing widget installations. It leaves the runtime disabled
and writes no vendor boot or GUI launcher files.

Build the stock staging and activation workers with the reviewed worker
builder using `--action install` and `--action activate_stock`. Stock
activation requires the verified Mapster engine and bridge to be running.
It does not require Picker components. Activation starts the current
runtime but leaves persistent boot and display integration to a separate
receiver step.

Use the reviewed worker builder's `--action unload_stock` and
`--action reload_stock` options for the Mapster-only runtime. The stock
commands verify stock-specific control hashes and preserve the shared bridge.
Reload requires the exact engine, manifest and checksum list from the stock
ZIP staged in the receiver's reload directory.

The stock Ascent VRX boot attachment worker uses the Industrial launcher only
when the current vendor launcher and staged runtime match the reviewed
hashes. It preserves the stock launcher before replacing it with a
syntax-checked copy, and rejects an unknown launcher or invalid backup.
The receipt requests a reboot for verification. It neither reboots the
receiver nor verifies physical display output.

For passive Ascent VRX RC observation, generate the Ground launcher with
`python -m tools.build_classic_observer_launcher STOCK_GROUND_LAUNCHER fpv_gnd_run.observer.sh`.
The builder requires the exact Industrial stock launcher and reproduces the
reviewed observer launcher byte-for-byte, including its stock fallback. The
launcher uses the vendor shell's function syntax. This host step does not
replace or restart the Ground process.

The Ascent VRX observer attachment worker verifies the Ground executable,
UART wrapper and tap before deriving the reviewed startup edit on the
receiver. It preserves the exact stock launcher and checks the edited
launcher with the receiver shell before replacement. An unknown Ground
binary or launcher is rejected. The edit takes effect on the next Ground
launch and does not restart the current process.

For a contract check, build the catalog preview with
`python tools/build_sdk_preview.py mapster-sdk-preview.zip --sdk-cli PATH/TO/AC/tools/widget_sdk.py`.
The builder checks the installed SDK contract and validates the candidate
before writing the requested ZIP. The preview remains a declarative catalog
entry. The AC+ desktop view and receiver workers use their separately
reviewed package paths.

`release/classic-industrial-lifecycle.json` declares the Ascent VRX Industrial
Load, Update, Unload and Status adapters. Run the AC+ SDK
`receiver-lifecycle` command to validate it. The integration suite checks
the descriptor against the private host registry when that checkout is
available. Public CI checks the declarative preview against the public SDK.

The release directory also includes `max-lifecycle.json` and
`classic-stock-lifecycle.json`. Ascent VRX Max Update accepts the exact Industrial
bridge predecessor. Stock Ascent VRX Update adds the passive RC startup hook
to a verified earlier stock installation. The descriptors declare host
adapters. The host still checks the receiver identity, state and package
hashes before accepting any operation.

The stock startup restore worker requires the verified unloaded control
records and an absent Mapster engine. It restores only the known display
and Ground startup edits from verified backups. A foreign launcher blocks
the operation before replacement. A failed second replacement restores the
first. Running vendor processes continue until their next launch.

Build the stock launcher restore worker with
`python -m tools.build_classic_status_program classic-stock-detach.zip --action detach_stock`.
The companion stock activation worker accepts an existing enable file when
the verified supervisor lock and lease are absent. This lets the adapter
start the runtime after a reboot with the vendor launchers restored.

## Ascent VRX Max WF 19.2.17 receiver recovery

Receiver package 1.2.3 updates the Ascent VRX Max map engine and launcher on a receiver with an existing managed installation. The upgrade checks the original files against their recorded digests, preserves a rollback copy and verifies the replacement manifest. The launcher starts an already-installed, enabled Ownship service when the map engine is ready. The optional service is supplied separately.

To reproduce the archive on a host with the reviewed inputs, run the following commands from the repository root. The build tool lists each required input path and SHA-256 value. Supply the public desktop SDK checkout on the Python import path for verification.

```sh
python3 tools/build_max_receiver_package.py /path/to/reviewed-inputs /tmp/mapster-max-1.2.3.zip
PYTHONPATH=/path/to/ascent-control python3 tools/verify_max_receiver_package.py /tmp/mapster-max-1.2.3.zip
```

The receiver qualification archive has SHA-256 `fea8f474538f8e309744f02386e61332fc127b29105d49b86daecf015e82352c`. An operator confirmed map display and RC operation on one Ascent VRX Max WF running 19.2.17. Other models, other firmware and Wi-Fi delivery latency need separate measurements.
