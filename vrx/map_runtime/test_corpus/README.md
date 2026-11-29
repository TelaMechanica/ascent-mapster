# Test corpus

Replayable inputs for the production parsers. `tests/test_corpus_replay.c`
replays every file here and asserts the documented outcome, so the corpus is
load-bearing: change a parser's behaviour on any of these and the suite fails.

Regenerate the synthetic files with:
```sh
gcc -O1 -std=gnu11 -D_GNU_SOURCE -DASCENT_HOSTED -o /tmp/mkcorpus \
    tests/make_corpus.c src/ascent_crsf.c src/ascent_mavlink.c src/ascent_geo.c
( cd . && /tmp/mkcorpus )
```

---

## Provenance — read this first

| Class | Meaning |
|---|---|
| **SYNTHETIC** | Constructed by `tests/make_corpus.c`. Nothing here was captured from a device. |
| **REAL CAPTURE** | Bytes recorded from physical hardware, with the date and conditions recorded. |

**Every file currently in this corpus is SYNTHETIC. There are no real captures.**

That is a gap, and it is deliberate that it is stated rather than papered over:
the reviewed package contained no capture either, and this build environment has
no hardware. A real CRSF sample is produced by **step B2** of
`BENCH_TEST_PLAN.md` and should be added here, labelled REAL CAPTURE with the
date, the airframe, the UART direction and the address byte observed.

The synthetic CRSF and MAVLink frames are built using the **production** CRC
routines (`a_crsf_crc8`, `a_mav_crc`). That means a frame here is accepted for
the same arithmetic reason a device frame would be — but it also means these
files cannot independently verify the MAVLink `CRC_EXTRA` table, because the
generator and the parser share it. See `PROVEN_STATE.md` item 7.

---

## CRSF — all SYNTHETIC

| File | Contains | Expected |
|---|---|---|
| `crsf_gps_valid.bin` | addr 0xC8, 38.0340 N 128.5390 E, 90.00°, 25 km/h, 100 m, 11 sats | accepted |
| `crsf_gps_negative_latlon.bin` | −33.86, −58.37 (Buenos Aires), 270° | accepted, signs preserved |
| `crsf_gps_zero_zero.bin` | 0/0, 0 satellites — the GPS-less bench airframe | rejected |
| `crsf_gps_bad_crc.bin` | valid frame, last byte flipped | rejected |
| `crsf_gps_illegal_address.bin` | address 0x5A, CRC valid | rejected under STRICT, accepted under `ADDR_ANY` |
| `crsf_invalid_lengths.bin` | length 0x00 and 0xFF | rejected |
| `crsf_gps_truncated.bin` | a valid frame minus its last byte | not acted on, not a line error |
| `crsf_multi_frame.bin` | four GPS frames back to back | four accepted |
| `crsf_junk_then_valid.bin` | 37 junk bytes then a valid frame | one accepted |

## MAVLink — all SYNTHETIC

| File | Contains | Expected |
|---|---|---|
| `mav_v1_gps_raw_int.bin` | v1 GPS_RAW_INT, full 30-byte payload | 1 position |
| `mav_v2_gps_raw_int_full.bin` | v2, untrimmed 52-byte payload | 1 position |
| `mav_v2_gps_raw_int_trimmed.bin` | v2, sender-trimmed | 1 position |
| `mav_v2_mission_item_int_full.bin` | untrimmed, frame 3, cmd 16 | 1 item |
| `mav_v2_mission_item_int_trimmed.bin` | **trimmed to 35 bytes** | 1 item — *dropped entirely by the pre-fix build* |
| `mav_v2_mission_item_int_frame0_trimmed.bin` | `MAV_FRAME_GLOBAL`, trims to 34 | 1 item — *unreachable in the pre-fix build* |
| `mav_v1_mission_item.bin` | v1 MISSION_ITEM, float coordinates | 1 item |
| `mav_v2_bad_crc.bin` | valid frame, CRC corrupted | rejected |
| `mav_v2_signed.bin` | signed v2, 13-byte trailing signature | 1 position, signature skipped |
| `mav_v2_unsupported_msg.bin` | message 30 (ATTITUDE) | ignored, counted unknown |
| `mav_v2_truncated.bin` | a valid frame minus three bytes | not acted on |
| `mav_v2_mission_download_sequence.bin` | HEARTBEAT + MISSION_COUNT(5) + 5 items, TAKEOFF..LAND, realistically trimmed | 1 count + 5 items, 0 CRC failures |

## CoT — all SYNTHETIC

| File | Contains | Expected |
|---|---|---|
| `cot_atak_pli.xml` | a realistic ATAK PLI with `__group`, `status`, `takv`, `track`, `contact`, `precisionlocation` | 1 object, callsign `ALPHA-2`, TTL 120 s |
| `cot_hostile.xml` | `a-h-G-U-C-I` | 1 object, hostile |
| `cot_poi_marker.xml` | `b-m-p-s-p-i`, the ordinary ATAK marker | 1 object, classified **GENERIC** — *drew a friendly frame in the pre-fix build* |
| `cot_delete.xml` | `t-x-d-d` with `<link uid="HOSTILE-1">` | 1 remove targeting `HOSTILE-1`, 0 objects |
| `cot_attr_hijack.xml` | uid value containing `lat="9.9999" lon="9.9999"` | 1 object at **38.0340 / 128.5390**, from `<point>` — *the pre-fix build plotted it at 9.9999* |
| `cot_multi_event.xml` | three `<event>` elements in one datagram | 3 objects — *the pre-fix build saw only the first* |
| `cot_bad_number.xml` | `lat="not-a-number"` | rejected — *the pre-fix build plotted it at latitude 0* |
| `cot_truncated.xml` | missing `</event>` | rejected, fails closed |
| `cot_entities.xml` | `&amp; &lt; &gt; &#65; &#x42;` in a callsign | decoded to `A&B <1> AB` |
| `cot_long_uid.xml` | a 66-character UID | accepted; identity uses the full UID |

## Frame headers — all SYNTHETIC

| File | Expected |
|---|---|
| `frame_header_valid.bin` | attach succeeds |
| `frame_header_bad_magic.bin` | refused |
| `frame_header_wrong_dims.bin` | refused |
| `frame_header_wrong_version.bin` | refused |

## SQLite tile databases — all SYNTHETIC

Produced by Python's `sqlite3` module using the **genuine** ATAK/OSMdroid schema
(`tiles(key integer primary key, provider text, tile BLOB)` plus `ATAK_catalog`,
`ATAK_metadata`, `android_metadata`), so `tests/test_sqlite.c` exercises real
b-tree traversal, real record headers and a real overflow-page chain.

| File | Contains | Expected |
|---|---|---|
| `sqlite_tiles_ok.sqlite` | 6 tiles at z15 x56165.. y9458; five 64-byte blobs and **one 200 KB blob that spans overflow pages** | all six read, contents byte-exact |
| `sqlite_no_tiles.sqlite` | a valid database with no `tiles` table | refused at open |
| `sqlite_bad_magic.sqlite` | header magic corrupted | refused at open |
| `sqlite_bad_pagesize.sqlite` | page size 7 (not a power of two) | refused at open |
| `sqlite_bad_cellptrs.sqlite` | page 1 cell-pointer array set to 0xFFF0 | refused at open |
| `sqlite_empty.sqlite` | zero bytes | refused at open |
| `sqlite_bad_reserved.sqlite` | reserved-space byte 250 — *legal in the format*, but it shifts the page maths | **opens**, then yields an incomplete tile set. Fails closed, no over-read. |
| `sqlite_truncated.sqlite` | truncated to one third; page 1 intact | **opens**, then yields an incomplete tile set. Fails closed, no over-read. |
| `sqlite_scrambled_pages.sqlite` | b-tree pages overwritten with garbage | opens; 4008 lookups all fail closed with no out-of-bounds access |

The last three are the important ones: refusing them at open would be *wrong*,
because the file format genuinely permits what they contain. The property under
test is that a malformed database produces "tile not found", never a partial or
out-of-bounds read. `test_sqlite.c` additionally flips one byte at a time across
the first 8 KB of the good database — 1171 variants — and asserts that none of
them causes an out-of-bounds access, with ASan as the judge.

## `crashes/`

Inputs saved by `tests/fuzz_parsers.c` when a property was violated.
`test_corpus_replay` replays everything found here, so a fixed crash cannot
quietly reappear.

**Currently empty** — 240 000 fuzz iterations across six seeds found nothing.
`RUN_TESTS.sh` fails if this directory is ever non-empty.
