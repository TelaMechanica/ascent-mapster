/* ascent_cot_pb.c — TAK Protocol v1 ("mesh") protobuf CoT decoder.
 *
 * WHY THIS EXISTS. The engine shipped an XML-only scanner, and current ATAK
 * does not send XML on the mesh. Measured on 2026-10-10 against ATAK-CIV
 * 5.8.0.5: every position report from a live handset is a TAK protobuf
 * datagram beginning 0xbf 0x01 0xbf. The XML scanner walks the buffer looking
 * for '<', finds none, and emits nothing — so a correctly received, perfectly
 * valid position report produced no object and no error. Silence that looks
 * like "nobody is transmitting".
 *
 * THE WIRE FORMAT, which is not a guess:
 *
 *   datagram   : 0xbf <varint version> 0xbf <TakMessage>
 *   TakMessage : 1 takControl, 2 cotEvent
 *   CotEvent   : 1 type, 2 access, 3 qos, 4 opex, 5 uid, 6 sendTime,
 *                7 startTime, 8 staleTime, 9 how, 10 lat, 11 lon, 12 hae,
 *                13 ce, 14 le, 15 detail
 *   Detail     : 1 xmlDetail, 2 contact, 3 group, 4 precisionLocation,
 *                5 status, 6 takv, 7 track
 *   Contact    : 1 endpoint, 2 callsign
 *   Group      : 1 name (the TEAM COLOUR, e.g. "Cyan"), 2 role
 *
 * lat and lon are fixed64 doubles at fields 10 and 11. The host-side decoder
 * in this project previously tried to FIND them by scanning for any pair of
 * doubles in a plausible range; on a real message that matches lat, lon, hae,
 * ce and le, so it reported the message ambiguous and dropped it. Named
 * fields are not a guess, and the values are still range-checked here before
 * they are believed.
 *
 * SAFETY. This parses hostile network input inside a -nostdlib binary. Every
 * read is bounds-checked against an explicit end pointer, varints are capped
 * at ten bytes, submessage lengths are checked against the bytes actually
 * remaining, and nesting is a fixed three levels walked iteratively. There is
 * no allocation, no copy of the datagram, and no requirement that the buffer
 * be NUL-terminated.
 */
#include "ascent_cot.h"
#include "ascent_geo.h"

#define WT_VARINT 0
#define WT_I64    1
#define WT_LEN    2
#define WT_I32    5

/* A bounded cursor over one protobuf message. */
typedef struct { const au8 *p, *end; } pbs;

/* One field header plus its payload, already bounds-checked. */
typedef struct {
    au32 field;
    au32 wire;
    au64 varint;          /* WT_VARINT */
    const au8 *data;      /* WT_LEN: payload start */
    ausize len;           /* WT_LEN: payload length */
    au64 bits64;          /* WT_I64 */
} pbf;

static int pb_varint(pbs *s, au64 *out)
{
    au64 v = 0;
    int shift = 0;
    /* Ten bytes is the maximum for a 64-bit varint. A longer run is malformed
     * and must terminate rather than shift forever. */
    for (int i = 0; i < 10; i++) {
        if (s->p >= s->end) return 0;
        au8 b = *s->p++;
        if (shift < 64) v |= ((au64)(b & 0x7Fu)) << shift;
        shift += 7;
        if (!(b & 0x80u)) { *out = v; return 1; }
    }
    return 0;
}

/* Reads one field. Returns 0 at clean end-of-message or on anything
 * malformed; the caller cannot tell those apart and does not need to, because
 * both mean "stop". */
static int pb_next(pbs *s, pbf *f)
{
    if (s->p >= s->end) return 0;
    au64 key;
    if (!pb_varint(s, &key)) return 0;
    f->field = (au32)(key >> 3);
    f->wire  = (au32)(key & 7u);
    if (f->field == 0) return 0;          /* field 0 is not legal */
    f->data = 0; f->len = 0; f->varint = 0; f->bits64 = 0;

    switch (f->wire) {
    case WT_VARINT:
        return pb_varint(s, &f->varint);
    case WT_I64: {
        if ((ausize)(s->end - s->p) < 8u) return 0;
        au64 v = 0;
        for (int i = 7; i >= 0; i--) v = (v << 8) | s->p[i];   /* little-endian */
        f->bits64 = v;
        s->p += 8;
        return 1;
    }
    case WT_I32:
        if ((ausize)(s->end - s->p) < 4u) return 0;
        s->p += 4;
        return 1;
    case WT_LEN: {
        au64 len;
        if (!pb_varint(s, &len)) return 0;
        if (len > (au64)(s->end - s->p)) return 0;   /* claims more than exists */
        f->data = s->p;
        f->len  = (ausize)len;
        s->p   += (ausize)len;
        return 1;
    }
    default:
        return 0;                                    /* groups: not emitted by TAK */
    }
}

/* IEEE-754 bits to double, without type-punning through a pointer cast. */
static double pb_double(au64 bits)
{
    double d;
    a_memcpy(&d, &bits, sizeof d);
    return d;
}

int a_cot_is_takproto(const char *buf, ausize n)
{
    const au8 *b = (const au8 *)buf;
    /* 0xbf, a version varint, then 0xbf again. Only the three-byte form with a
     * single-byte version is emitted in practice, but the version is read as a
     * varint so a future two-byte version is recognised rather than refused. */
    if (n < 4u || b[0] != A_TAKPROTO_MAGIC) return 0;
    pbs s = { b + 1, b + n };
    au64 version;
    if (!pb_varint(&s, &version)) return 0;
    if (s.p >= s.end || *s.p != A_TAKPROTO_MAGIC) return 0;
    return 1;
}

void a_cot_parse_takproto(const char *buf, ausize n,
                          const a_cot_sink *sink, a_cot_stats *st)
{
    a_cot_stats dummy;
    if (!st) { a_memset(&dummy, 0, sizeof dummy); st = &dummy; }
    if (!buf || !n) return;
    if (n > A_COT_MAX_DOC) { st->oversize++; return; }
    if (!a_cot_is_takproto(buf, n)) { st->malformed++; return; }

    const au8 *b = (const au8 *)buf;
    pbs hdr = { b + 1, b + n };
    au64 version;
    if (!pb_varint(&hdr, &version)) { st->malformed++; return; }
    /* hdr.p now sits on the second magic byte; the message follows it. */
    const au8 *msg = hdr.p + 1;
    if (msg >= b + n) { st->malformed++; return; }

    st->events_seen++;

    /* ---- TakMessage: find cotEvent (field 2) --------------------------- */
    pbs top = { msg, b + n };
    pbf f;
    const au8 *ev = 0; ausize ev_len = 0;
    while (pb_next(&top, &f)) {
        if (f.field == 2 && f.wire == WT_LEN) { ev = f.data; ev_len = f.len; break; }
    }
    if (!ev) { st->malformed++; return; }

    /* ---- CotEvent ------------------------------------------------------ */
    const char *type = 0;     ausize type_len = 0;
    const char *uid  = 0;     ausize uid_len  = 0;
    const au8  *detail = 0;   ausize detail_len = 0;
    double lat = 0, lon = 0;
    int have_lat = 0, have_lon = 0;
    au64 send_ms = 0, stale_ms = 0;

    pbs e = { ev, ev + ev_len };
    while (pb_next(&e, &f)) {
        switch (f.field) {
        case 1:  if (f.wire == WT_LEN) { type = (const char *)f.data; type_len = f.len; } break;
        case 5:  if (f.wire == WT_LEN) { uid  = (const char *)f.data; uid_len  = f.len; } break;
        case 6:  if (f.wire == WT_VARINT) send_ms  = f.varint; break;
        case 8:  if (f.wire == WT_VARINT) stale_ms = f.varint; break;
        case 10: if (f.wire == WT_I64) { lat = pb_double(f.bits64); have_lat = 1; } break;
        case 11: if (f.wire == WT_I64) { lon = pb_double(f.bits64); have_lon = 1; } break;
        case 15: if (f.wire == WT_LEN) { detail = f.data; detail_len = f.len; } break;
        default: break;
        }
    }

    if (!uid_len)              { st->rejected_no_uid++;   return; }
    if (!have_lat || !have_lon){ st->rejected_no_point++; return; }
    if (!a_sane_ll(lat, lon))  { st->rejected_range++;    return; }

    /* ---- the CoT delete convention, same as the XML path --------------- */
    if (type_len >= 7 && type[0]=='t' && type[1]=='-' && type[2]=='x' &&
        type[3]=='-' && type[4]=='d' && type[5]=='-' && type[6]=='d') {
        if (sink && sink->remove) sink->remove(sink->user, uid, uid_len);
        st->deletes++;
        return;
    }

    /* ---- Detail: callsign and team ------------------------------------- */
    char callsign[A_COT_ATTR_CAP]; callsign[0] = 0;
    char team[A_COT_ATTR_CAP];     team[0] = 0;
    char typebuf[A_COT_ATTR_CAP];  typebuf[0] = 0;

    if (type_len) {
        ausize c = type_len < A_COT_ATTR_CAP - 1 ? type_len : A_COT_ATTR_CAP - 1;
        a_memcpy(typebuf, type, c); typebuf[c] = 0;
        if (c < type_len) st->attr_truncated++;
    }

    if (detail) {
        pbs d = { detail, detail + detail_len };
        const au8 *xml = 0; ausize xml_len = 0;
        while (pb_next(&d, &f)) {
            if (f.wire != WT_LEN) continue;
            if (f.field == 1) { xml = f.data; xml_len = f.len; }
            else if (f.field == 2) {            /* Contact */
                pbs c = { f.data, f.data + f.len };
                pbf g;
                while (pb_next(&c, &g))
                    if (g.field == 2 && g.wire == WT_LEN) {
                        ausize k = g.len < A_COT_ATTR_CAP - 1 ? g.len : A_COT_ATTR_CAP - 1;
                        a_memcpy(callsign, g.data, k); callsign[k] = 0;
                        if (k < g.len) st->attr_truncated++;
                    }
            } else if (f.field == 3) {          /* Group: name is the team colour */
                pbs c = { f.data, f.data + f.len };
                pbf g;
                while (pb_next(&c, &g))
                    if (g.field == 1 && g.wire == WT_LEN) {
                        ausize k = g.len < A_COT_ATTR_CAP - 1 ? g.len : A_COT_ATTR_CAP - 1;
                        a_memcpy(team, g.data, k); team[k] = 0;
                        if (k < g.len) st->attr_truncated++;
                    }
            }
        }
        /* Many senders — ATAK among them — put the legacy <detail> XML in
         * field 1 and leave Contact empty. Read the callsign out of it rather
         * than reporting a contact with no name. */
        if (!callsign[0] && xml && xml_len)
            a_cot_callsign_from_xml((const char *)xml, xml_len,
                                    callsign, sizeof callsign);
    }

    /* TTL is RELATIVE — (stale - send) — for the same reason as the XML path:
     * it must not depend on the VRX wall clock, which on this class of device
     * is frequently wrong. Both are already milliseconds here. */
    au64 ttl = 0;
    if (stale_ms > send_ms) ttl = stale_ms - send_ms;

    if (sink && sink->object_ex)
        sink->object_ex(sink->user, uid, uid_len, typebuf,
                        callsign[0] ? callsign : 0,
                        team[0] ? team : 0, lat, lon, ttl);
    else if (sink && sink->object)
        sink->object(sink->user, uid, uid_len, typebuf,
                     callsign[0] ? callsign : 0, lat, lon, ttl);
    st->accepted++;
}
