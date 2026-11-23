# Mapster

Private source for the Mapster widget for ASCENT Control+. The current
source includes CoT handling, KMZ import, raster composition, and the AC+
authorization boundary. Legacy application and receiver integration remain in
the private AC+ repository.

## Host checks

Use the exact public ASCENT Control revision in `shared-core.json`. Set
`PYTHONPATH` to include that checkout, its `runtime/` directory and this
repository's `runtime/` directory. Run `python -m pytest tests`.

## Private host package build

Using the same pinned shared source and `PYTHONPATH`, build a private host
archive with `python tools/build_package.py /path/to/mapster-0.1.2.zip`.
The recipe prints the archive hash and exact file hashes. The package plan
upgrades legacy Mapster in the existing `mapster` configuration namespace.
The archive still needs the AC+ install and receiver integration before use.


## MAX receiver qualification package

The MAX package is separate from the PC widget archive. Build it from the
reviewed device-tools directory with
`python tools/build_max_receiver_package.py DEVICE_TOOLS mapster-max-1.2.2-qualification.zip`.
The builder pins all input files, including both startup scripts.

With the pinned shared core on `PYTHONPATH`, verify the ZIP with
`python tools/verify_max_receiver_package.py mapster-max-1.2.2-qualification.zip`.
The verifier checks the complete archive and each member. These tools operate
offline. Receiver deployment and physical display require separate checks.
