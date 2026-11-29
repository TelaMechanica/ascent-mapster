/* ascent_cot.h — Cursor-on-Target XML scanner.
 *
 * Fixes from the red-team review:
 *   F-COT-1 (P2)  xml_attr() was a raw substring scan with no element context
 *                 and no awareness of quoting, so an attribute VALUE could
 *                 supply the coordinates. Proven: an event whose uid was
 *                 'lat="9.9999" lon="9.9999" X' plotted at 9.9999/9.9999
 *                 instead of its own <point>. This is now a real element
 *                 scanner: attribute values are skipped as opaque quoted
 *                 spans and can never be re-read as markup.
 *   F-COT-4 (P2)  strtod()'s end pointer was discarded, so lat="not-a-number"
 *                 was accepted as latitude 0. Now a strict parser that must
 *                 consume the whole value.
 *   F-COT-5 (P2)  only the first object in a datagram was seen and anything
 *                 >= 4095 bytes was silently dropped. Now every <event> in
 *                 the buffer is emitted and the limit is a documented 64 KiB.
 *   F-WP-1  (P1)  <event stale> was never read. The TTL is now derived as
 *                 (stale - time), a RELATIVE duration, deliberately: it does
 *                 not depend on the VRX wall clock being correct, which on
 *                 this class of device it frequently is not.
 *
 * Also handles the CoT delete convention (type "t-x-d-d"), which the pre-fix
 * parser ignored, so a deleted contact stayed on the map forever.
 *
 * The scanner never copies the document and never allocates. It operates on
 * the caller's buffer with an explicit length and does not require NUL
 * termination.
 */
#ifndef ASCENT_COT_H
#define ASCENT_COT_H
#include "ascent_types.h"

#define A_COT_MAX_DOC   65536u   /* one UDP datagram */

/* TAK Protocol v1 "mesh" framing: 0xbf <varint version> 0xbf <TakMessage>.
 * Current ATAK sends this, not XML, so an XML-only engine sees a valid
 * position report as a buffer with no '<' in it and emits nothing. */
#define A_TAKPROTO_MAGIC 0xbfu
#define A_COT_ATTR_CAP    256u   /* longest attribute value we retain */

typedef struct {
    /* uid is the FULL identity with an explicit length; the object store
     * hashes all of it, so long TAK UIDs cannot alias (F-COT-2). */
    void (*object)(void *user, const char *uid, ausize uid_len,
                   const char *type, const char *callsign,
                   double lat, double lon, au64 ttl_ms);
    void (*remove)(void *user, const char *uid, ausize uid_len);

    /* OPTIONAL, and additive on purpose. Five call sites implement this sink
     * and one of them runs on hardware, so the existing `object` signature is
     * left exactly as it was. When a consumer sets `object_ex` it is called
     * INSTEAD of `object` and carries the fields the plain CoT base schema has
     * no place for -- today that is the TAK team, which is what decides
     * whether a contact draws as a team-coloured circle or a 2525 symbol.
     * `team` is NULL when the sender did not supply one. */
    void (*object_ex)(void *user, const char *uid, ausize uid_len,
                      const char *type, const char *callsign,
                      const char *team, double lat, double lon, au64 ttl_ms);
    void *user;
} a_cot_sink;

typedef struct {
    au64 events_seen, accepted, deletes;
    au64 rejected_no_point, rejected_bad_number, rejected_range;
    au64 rejected_no_uid, malformed, oversize, attr_truncated;
} a_cot_stats;

/* Parses every <event> in buf[0..n). Safe for arbitrary bytes: unterminated
 * tags, unbalanced quotes, NUL bytes, comments, CDATA and processing
 * instructions all terminate scanning cleanly rather than reading past n. */
/* Dispatches on the framing: a TAK Protocol datagram goes to the protobuf
 * decoder, anything else is scanned as XML. One entry point, so no caller has
 * to know which wire format a sender chose. */
void a_cot_parse(const char *buf, ausize n,
                 const a_cot_sink *sink, a_cot_stats *st);

/* 1 when buf carries the TAK Protocol v1 mesh framing. */
int a_cot_is_takproto(const char *buf, ausize n);

/* The protobuf path, exposed for tests. Field numbers are from the TAK source
 * (commoncommo/core/impl/protobuf/{cotevent,detail,contact,group}.proto), not
 * inferred from a capture. */
void a_cot_parse_takproto(const char *buf, ausize n,
                          const a_cot_sink *sink, a_cot_stats *st);

/* callsign="..." out of a legacy <detail> blob. ATAK leaves Contact empty and
 * puts the whole XML in Detail.xmlDetail, so this is the path a real handset
 * actually takes, not a fallback for odd senders. */
ausize a_cot_callsign_from_xml(const char *s, ausize n, char *out, ausize cap);

/* Exposed for tests. Parses "YYYY-MM-DDTHH:MM:SS[.frac][Z]" to epoch seconds.
 * Returns 1 on success. Rejects out-of-range fields. */
int a_cot_parse_iso8601(const char *s, ausize n, as64 *epoch_out);

/* Exposed for tests. Decodes the five XML predefined entities and numeric
 * character references in the ASCII range; anything else becomes '?'. */
ausize a_cot_unescape(const char *s, ausize n, char *out, ausize cap);

#endif
