# Map format compatibility finding

The tile builder, import validator and raster compositor use SQLite table names
`ATAK_metadata` and `ATAK_catalog`. These are **format identifiers**, not UI
branding. Existing tests and already-created map packages depend on them.

Because Mapster is now a standalone widget that owns the whole map pipeline
(build, import, convert, composite), there is no base/extension split to preserve
here: the format identifiers travel with Mapster's own modules. The constraints
that remain are about **not breaking existing datasets**, not about edition
boundaries:

- Do not rename existing map tables in place.
- Do not discard stored maps or claim compatibility without tests.
- Do not hide the literals through string concatenation to bypass package checks.

Implementation work still required (deferred): keep existing-format read/convert
support, and establish an explicit, tested compatibility path for existing
receiver runtimes and already-built map packages.

Acceptance: generated base maps retain projection / zoom / tile semantics;
imported legacy packages remain byte-unchanged; GRG conversion is explicit and
produces a separate package; both readers are tested against their supported
schemas; removing the widget leaves user datasets intact. This finding does not
authorize a silent hardware or format migration.
