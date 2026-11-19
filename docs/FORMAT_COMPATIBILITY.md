# Existing map format compatibility finding

The existing tile builder, import validator and raster compositor use SQLite table names ATAK_metadata and ATAK_catalog. They are format identifiers, not merely UI branding. Existing tests and already-created map packages depend on them. The shared host backend and UI also mix advanced integration with ordinary map workflows.

Operator direction places all ATAK references and integration in Mapster+. Therefore direct copying or cosmetic renaming of these modules into the public package is blocked. Do not rename existing map tables in place, discard stored maps, claim compatibility without tests, or hide the literals through string concatenation to bypass package checks.

Implementation work required: define a neutral base map metadata/schema contract, retain existing-format read/conversion support within Mapster+, and establish an explicit tested compatibility path for existing receiver runtimes and map packages. Under the operator amendment of 2026-11-01, KMZ/KML import and GRG flattening belong to Mapster+. Keep the compositor and its conversion-specific dependencies within the private component; ordinary output tile datasets remain usable by the base renderer. Preserve the original source and datasets locally. This finding does not authorize a hardware or format migration silently.

Acceptance: generated base maps retain projection/zoom/tile semantics; imported legacy packages remain unchanged; conversion is explicit and produces a separate package; both readers are tested against their supported schemas; extension removal leaves user datasets intact; public source/dependency/package closure contains no advanced integration implementation or legacy table identifiers.
