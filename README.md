# Mapster+

Private source for the Mapster+ extension of ASCENT Control+. The current
source includes CoT handling, KMZ import, raster composition, and the AC+
authorization boundary. Legacy application and receiver integration remain in
the private AC+ repository.

## Host checks

Use the exact public ASCENT Control revision in `shared-core.json`. Set
`PYTHONPATH` to include that checkout, its `runtime/` directory and this
repository's `runtime/` directory. Run `python -m pytest tests`.

## Private host package build

Using the same pinned shared source and `PYTHONPATH`, build a private host
archive with `python tools/build_package.py /path/to/mapster-plus.zip`.
The recipe prints the archive hash and exact file hashes. The package plan
upgrades legacy Mapster in the existing `mapster` configuration namespace.
The archive still needs the AC+ install and receiver integration before use.

