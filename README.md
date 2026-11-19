# Mapster+

Private source for the Mapster+ extension of ASCENT Control+. The current
source includes CoT handling, KMZ import, raster composition, and the AC+
authorization boundary. Legacy application and receiver integration remain in
the private AC+ repository.

## Host checks

Use the exact public ASCENT Control revision in `shared-core.json`. Set
`PYTHONPATH` to include that checkout, its `runtime/` directory and this
repository's `runtime/` directory. Run `python -m pytest tests`.

This source checkpoint has no standalone installer. The component requires
AC+ authorization for installation and execution.
