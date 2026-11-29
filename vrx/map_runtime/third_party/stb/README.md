# Pinned optional JPEG/PNG decoder

Unmodified `stb_image.h` v2.30 from upstream commit
`a7d4c2175630e1ea5b6f8dd00ab96fed0b97b96d`:
https://github.com/nothings/stb/blob/a7d4c2175630e1ea5b6f8dd00ab96fed0b97b96d/stb_image.h

SHA256: `594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3`.
MIT license selected; retained in the original header and `LICENSE-MIT.txt`.
`UPSTREAM.json` records provenance. No local edits to the upstream header.

The optional wrapper is `../../codecs/ascent_stb_decode.c`. Only JPEG and PNG
memory input is compiled; stdio, HDR, floating-point conversion, SIMD and thread
locals are disabled. It uses the production image-header gate and fixed tile
stride. Input <=1 MiB, dimensions <=256, live requested allocation bytes
including wrapper headers <=4 MiB, and at most4096 successful allocation attempts
per decode. PNG chunk bounds/CRCs and a complete container are checked first;
JPEG must end with EOI. Allocation caps do not account for libc-internal heap
overhead. Input/dimension limits bound work but are not a measured real-time
deadline.

Output is straight-alpha `0xAARRGGBB`, matching the existing tile renderer.
16-bit PNG samples reduce to their high byte; no gamma/ICC color management is
added. Failure leaves destination and dimensions untouched. Upstream does not
detect every possible corruption; CRCs apply to PNG, not JPEG entropy. A valid
but altered JPEG may decode. Mutation checks verify safe bounded success or
transactional failure, rather than assuming every altered byte must fail.

The wrapper serializes upstream global state with a nonblocking admission gate;
concurrent callers are refused, not queued. The engine's existing single decode
worker remains the caller. The wrapper owns all temporary allocations and frees
remaining allocations on every return from the codec. It never opens a file,
socket, device or display.

MAX still selects Qt by default. `ASCENT_PORTABLE_TILES` selects the alternative
callback at both dataset-open paths; it does not select a display backend,
platform install path or RC UART. The isolated build helper uses the extracted
stock libc plus cross-compiler headers and performs an ELF closure audit. It is
not a complete vendor SDK or a qualified receiver deployment package.

Update policy: pin/review an exact upstream revision, preserve licensing,
rerun generated-format/reference/failure tests, real corpus/sanitizer checks,
and stock-library audit. No claim of exhaustive security or hardware
qualification follows from these tests.
