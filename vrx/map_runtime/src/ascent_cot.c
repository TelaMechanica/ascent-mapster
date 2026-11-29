#include "ascent_cot.h"
#include "ascent_geo.h"

/* ------------------------------------------------------------------ utils */

static int ws(char c){ return c==' '||c=='\t'||c=='\r'||c=='\n'; }
static int name_start(char c){ return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_'||c==':'; }
static int name_char(char c){ return name_start(c)||(c>='0'&&c<='9')||c=='-'||c=='.'; }

static int ci_eq(const char *a, ausize alen, const char *lit)
{
    ausize i = 0;
    for (; i < alen && lit[i]; i++) {
        char x = a[i], y = lit[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return i == alen && lit[i] == 0;
}

ausize a_cot_unescape(const char *s, ausize n, char *out, ausize cap)
{
    ausize o = 0;
    if (!cap) return 0;
    for (ausize i = 0; i < n && o + 1 < cap; i++) {
        if (s[i] != '&') { out[o++] = s[i]; continue; }
        /* Bounded lookahead only: no entity expansion, no external entities,
         * no DTD. A billion-laughs payload is inert here by construction. */
        ausize j = i + 1, lim = (i + 12 < n) ? i + 12 : n;
        while (j < lim && s[j] != ';') j++;
        if (j >= lim || s[j] != ';') { out[o++] = '&'; continue; }
        ausize elen = j - i - 1;
        const char *e = s + i + 1;
        char rep = 0;
        if      (ci_eq(e, elen, "amp"))  rep = '&';
        else if (ci_eq(e, elen, "lt"))   rep = '<';
        else if (ci_eq(e, elen, "gt"))   rep = '>';
        else if (ci_eq(e, elen, "quot")) rep = '"';
        else if (ci_eq(e, elen, "apos")) rep = '\'';
        else if (elen >= 2 && e[0] == '#') {
            unsigned long v = 0; int ok = 1;
            if (e[1] == 'x' || e[1] == 'X') {
                if (elen < 3) ok = 0;
                for (ausize k = 2; k < elen && ok; k++) {
                    char c = e[k]; int d;
                    if (c>='0'&&c<='9') d = c-'0';
                    else if (c>='a'&&c<='f') d = c-'a'+10;
                    else if (c>='A'&&c<='F') d = c-'A'+10;
                    else { ok = 0; break; }
                    v = v*16 + (unsigned long)d; if (v > 0x10FFFF) { ok = 0; }
                }
            } else {
                for (ausize k = 1; k < elen && ok; k++) {
                    char c = e[k];
                    if (c<'0'||c>'9') { ok = 0; break; }
                    v = v*10 + (unsigned long)(c-'0'); if (v > 0x10FFFF) { ok = 0; }
                }
            }
            rep = (ok && v >= 0x20 && v < 0x7F) ? (char)v : '?';
        }
        else rep = '?';
        out[o++] = rep;
        i = j;
    }
    out[o] = 0;
    return o;
}

int a_cot_parse_iso8601(const char *s, ausize n, as64 *epoch_out)
{
    /* YYYY-MM-DDTHH:MM:SS[.frac][Z|+hh:mm|-hh:mm] ; offsets other than Z are
     * accepted and applied. */
    int Y,Mo,D,H,Mi,S;
    ausize i = 0;
    #define D2(v) do{ if(i+1>=n) return 0; if(s[i]<'0'||s[i]>'9'||s[i+1]<'0'||s[i+1]>'9') return 0; \
                      (v)=(s[i]-'0')*10+(s[i+1]-'0'); i+=2; }while(0)
    if (n < 19) return 0;
    if (s[0]<'0'||s[0]>'9'||s[1]<'0'||s[1]>'9'||s[2]<'0'||s[2]>'9'||s[3]<'0'||s[3]>'9') return 0;
    Y = (s[0]-'0')*1000+(s[1]-'0')*100+(s[2]-'0')*10+(s[3]-'0'); i = 4;
    if (s[i++] != '-') return 0;
    D2(Mo);
    if (s[i++] != '-') return 0;
    D2(D);
    if (i >= n || (s[i] != 'T' && s[i] != 't' && s[i] != ' ')) return 0;
    i++;
    D2(H);
    if (i >= n || s[i++] != ':') return 0;
    D2(Mi);
    if (i >= n || s[i++] != ':') return 0;
    D2(S);
    #undef D2
    if (Mo<1||Mo>12||D<1||D>31||H>23||Mi>59||S>60) return 0;

    if (i < n && s[i] == '.') { i++; while (i < n && s[i]>='0' && s[i]<='9') i++; }

    as64 off = 0;
    if (i < n && (s[i]=='Z'||s[i]=='z')) i++;
    else if (i < n && (s[i]=='+'||s[i]=='-')) {
        int sign = (s[i]=='-') ? -1 : 1; i++;
        if (i+4 > n) return 0;
        int oh = (s[i]-'0')*10+(s[i+1]-'0'); i += 2;
        if (i<n && s[i]==':') i++;
        if (i+2 > n) return 0;
        int om = (s[i]-'0')*10+(s[i+1]-'0'); i += 2;
        if (oh>23||om>59) return 0;
        off = sign * (oh*3600 + om*60);
    }
    while (i < n && ws(s[i])) i++;
    if (i != n) return 0;

    /* days_from_civil (Howard Hinnant). Valid for the whole proleptic
     * Gregorian range; no libc, no time zone database. */
    as64 y = Y; int m = Mo, d = D;
    y -= (m <= 2);
    as64 era = (y >= 0 ? y : y - 399) / 400;
    au64 yoe = (au64)(y - era * 400);
    au64 doy = (au64)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    au64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    as64 days = era * 146097 + (as64)doe - 719468;

    *epoch_out = days * 86400 + H * 3600 + Mi * 60 + S - off;
    return 1;
}

/* ------------------------------------------------------- element scanning */

typedef struct {
    const char *p; ausize n, i;
} scan;

typedef struct {
    const char *name; ausize name_len;
    const char *val;  ausize val_len;
} attr;

/* Reads the next attribute inside a tag. Returns 1 on success, 0 at the end
 * of the tag, -1 on malformed input (caller aborts the tag). Quoted values
 * are consumed as opaque spans - this is the property that kills F-COT-1. */
static int next_attr(scan *s, attr *a, int *self_closing)
{
    while (s->i < s->n && ws(s->p[s->i])) s->i++;
    if (s->i >= s->n) return -1;
    if (s->p[s->i] == '/') {
        s->i++;
        if (s->i < s->n && s->p[s->i] == '>') { *self_closing = 1; s->i++; return 0; }
        return -1;
    }
    if (s->p[s->i] == '>') { s->i++; return 0; }
    if (!name_start(s->p[s->i])) return -1;

    a->name = s->p + s->i;
    while (s->i < s->n && name_char(s->p[s->i])) s->i++;
    a->name_len = (ausize)(s->p + s->i - a->name);

    while (s->i < s->n && ws(s->p[s->i])) s->i++;
    if (s->i >= s->n || s->p[s->i] != '=') return -1;
    s->i++;
    while (s->i < s->n && ws(s->p[s->i])) s->i++;
    if (s->i >= s->n || (s->p[s->i] != '"' && s->p[s->i] != '\'')) return -1;
    char q = s->p[s->i++];
    a->val = s->p + s->i;
    while (s->i < s->n && s->p[s->i] != q) s->i++;
    if (s->i >= s->n) return -1;                 /* unterminated value */
    a->val_len = (ausize)(s->p + s->i - a->val);
    s->i++;
    return 1;
}

typedef struct {
    int    open;
    char   uid[A_COT_ATTR_CAP];  ausize uid_len;
    char   type[A_COT_ATTR_CAP];
    char   callsign[A_COT_ATTR_CAP];
    char   link_uid[A_COT_ATTR_CAP]; ausize link_uid_len;
    double lat, lon;
    int    have_point, bad_number, out_of_range;
    as64   t_time, t_stale; int have_time, have_stale;
} evstate;

static void store(char *dst, ausize cap, const char *v, ausize vlen,
                  ausize *out_len, a_cot_stats *st)
{
    if (vlen > cap - 1) { if (st) st->attr_truncated++; }
    ausize got = a_cot_unescape(v, vlen, dst, cap);
    if (out_len) *out_len = got;
}

static void emit(evstate *e, const a_cot_sink *sink, a_cot_stats *st)
{
    st->events_seen++;

    /* CoT delete. The target is the uid in <link>, falling back to the event
     * uid when the sender did not include one. */
    ausize tl = a_strnlen(e->type, A_COT_ATTR_CAP);
    if (tl >= 7 && e->type[0]=='t' && e->type[1]=='-' && e->type[2]=='x' &&
        e->type[3]=='-' && e->type[4]=='d' && e->type[5]=='-' && e->type[6]=='d') {
        const char *u = e->link_uid_len ? e->link_uid : e->uid;
        ausize      ul = e->link_uid_len ? e->link_uid_len : e->uid_len;
        if (ul && sink && sink->remove) sink->remove(sink->user, u, ul);
        st->deletes++;
        return;
    }

    if (!e->uid_len)     { st->rejected_no_uid++;     return; }
    if (!e->have_point)  { st->rejected_no_point++;   return; }
    if (e->bad_number)   { st->rejected_bad_number++; return; }
    if (!a_sane_ll(e->lat, e->lon)) { st->rejected_range++; return; }

    /* TTL is RELATIVE: (stale - time). Independent of the local clock. */
    au64 ttl = 0;
    if (e->have_time && e->have_stale && e->t_stale > e->t_time) {
        as64 d = e->t_stale - e->t_time;
        if (d > 0) ttl = (au64)d * 1000ull;
    }
    /* object_ex when the consumer offers it, so both wire formats deliver the
     * same shape. The XML path has no team today -- <__group> is not read --
     * so it passes NULL rather than inventing one. */
    if (sink && sink->object_ex)
        sink->object_ex(sink->user, e->uid, e->uid_len, e->type,
                        e->callsign, 0, e->lat, e->lon, ttl);
    else if (sink && sink->object)
        sink->object(sink->user, e->uid, e->uid_len, e->type,
                     e->callsign, e->lat, e->lon, ttl);
    st->accepted++;
}

/* callsign="..." out of a legacy <detail> blob.
 *
 * Deliberately NOT the general attribute scanner above: this runs on the
 * xmlDetail string of a protobuf message, which is a detail FRAGMENT and not
 * a well-formed document, so there is no <event> element for that scanner to
 * anchor on. The value is taken as an opaque quoted span, exactly as
 * next_attr() does, so a value can never be re-read as markup (F-COT-1). */
ausize a_cot_callsign_from_xml(const char *s, ausize n, char *out, ausize cap)
{
    if (!s || !n || !out || cap < 2) return 0;
    out[0] = 0;
    const char *k = "callsign=";
    ausize klen = 9;
    for (ausize i = 0; i + klen + 1 < n; i++) {
        if (s[i] != 'c') continue;
        ausize j = 0;
        while (j < klen && s[i + j] == k[j]) j++;
        if (j < klen) continue;
        ausize q = i + klen;
        char quote = s[q];
        if (quote != '"' && quote != '\'') continue;
        q++;
        ausize start = q;
        while (q < n && s[q] != quote) q++;
        if (q >= n) return 0;                    /* unterminated: no value */
        return a_cot_unescape(s + start, q - start, out, cap);
    }
    return 0;
}

void a_cot_parse(const char *buf, ausize n, const a_cot_sink *sink, a_cot_stats *st)
{
    a_cot_stats dummy;
    if (!st) { a_memset(&dummy, 0, sizeof(dummy)); st = &dummy; }
    if (!buf || !n) return;

    /* WHICH WIRE FORMAT IS THIS? Current ATAK sends TAK Protocol protobuf on
     * the mesh, and this scanner used to walk it looking for '<', find none,
     * and emit nothing -- a valid position report producing neither an object
     * nor an error. The framing is unambiguous, so it is simply checked. */
    if (a_cot_is_takproto(buf, n)) { a_cot_parse_takproto(buf, n, sink, st); return; }
    if (n > A_COT_MAX_DOC) { st->oversize++; n = A_COT_MAX_DOC; }

    scan s = { buf, n, 0 };
    evstate e; a_memset(&e, 0, sizeof(e));

    while (s.i < s.n) {
        if (buf[s.i] != '<') { s.i++; continue; }

        /* comments / CDATA / processing instructions / DOCTYPE: skipped as
         * opaque spans so their contents can never be parsed as markup. */
        if (s.i + 4 <= s.n && buf[s.i+1]=='!' && buf[s.i+2]=='-' && buf[s.i+3]=='-') {
            ausize j = s.i + 4;
            while (j + 3 <= s.n && !(buf[j]=='-'&&buf[j+1]=='-'&&buf[j+2]=='>')) j++;
            s.i = (j + 3 <= s.n) ? j + 3 : s.n;
            continue;
        }
        if (s.i + 9 <= s.n && a_memcmp(buf + s.i, "<![CDATA[", 9) == 0) {
            ausize j = s.i + 9;
            while (j + 3 <= s.n && !(buf[j]==']'&&buf[j+1]==']'&&buf[j+2]=='>')) j++;
            s.i = (j + 3 <= s.n) ? j + 3 : s.n;
            continue;
        }
        if (s.i + 2 <= s.n && (buf[s.i+1]=='?' || buf[s.i+1]=='!')) {
            ausize j = s.i + 2;
            while (j < s.n && buf[j] != '>') j++;
            s.i = (j < s.n) ? j + 1 : s.n;
            continue;
        }
        if (s.i + 2 <= s.n && buf[s.i+1]=='/') {          /* closing tag */
            ausize j = s.i + 2;
            const char *nm = buf + j;
            while (j < s.n && name_char(buf[j])) j++;
            ausize nl = (ausize)(buf + j - nm);
            while (j < s.n && buf[j] != '>') j++;
            s.i = (j < s.n) ? j + 1 : s.n;
            if (e.open && ci_eq(nm, nl, "event")) {
                emit(&e, sink, st);
                a_memset(&e, 0, sizeof(e));
            }
            continue;
        }

        /* opening tag */
        ausize j = s.i + 1;
        if (j >= s.n || !name_start(buf[j])) { s.i++; continue; }
        const char *tn = buf + j;
        while (j < s.n && name_char(buf[j])) j++;
        ausize tnl = (ausize)(buf + j - tn);
        s.i = j;

        int is_event = ci_eq(tn, tnl, "event");
        int is_point = ci_eq(tn, tnl, "point");
        int is_contact = ci_eq(tn, tnl, "contact");
        int is_link  = ci_eq(tn, tnl, "link");

        if (is_event) {
            if (e.open) { emit(&e, sink, st); }   /* unterminated previous */
            a_memset(&e, 0, sizeof(e));
            e.open = 1;
        }

        int self_closing = 0, r;
        attr a;
        while ((r = next_attr(&s, &a, &self_closing)) == 1) {
            if (is_event) {
                if (ci_eq(a.name, a.name_len, "uid"))
                    store(e.uid, A_COT_ATTR_CAP, a.val, a.val_len, &e.uid_len, st);
                else if (ci_eq(a.name, a.name_len, "type"))
                    store(e.type, A_COT_ATTR_CAP, a.val, a.val_len, ASCENT_NULL, st);
                else if (ci_eq(a.name, a.name_len, "time"))
                    e.have_time = a_cot_parse_iso8601(a.val, a.val_len, &e.t_time);
                else if (ci_eq(a.name, a.name_len, "stale"))
                    e.have_stale = a_cot_parse_iso8601(a.val, a.val_len, &e.t_stale);
            } else if (is_point && e.open) {
                if (ci_eq(a.name, a.name_len, "lat")) {
                    if (a_parse_double(a.val, a.val_len, &e.lat)) e.have_point |= 1;
                    else e.bad_number = 1;
                } else if (ci_eq(a.name, a.name_len, "lon")) {
                    if (a_parse_double(a.val, a.val_len, &e.lon)) e.have_point |= 2;
                    else e.bad_number = 1;
                }
            } else if (is_contact && e.open) {
                if (ci_eq(a.name, a.name_len, "callsign"))
                    store(e.callsign, A_COT_ATTR_CAP, a.val, a.val_len, ASCENT_NULL, st);
            } else if (is_link && e.open) {
                if (ci_eq(a.name, a.name_len, "uid") && !e.link_uid_len)
                    store(e.link_uid, A_COT_ATTR_CAP, a.val, a.val_len, &e.link_uid_len, st);
            }
        }
        if (r < 0) {                       /* malformed tag: abandon document */
            st->malformed++;
            if (e.open) a_memset(&e, 0, sizeof(e));
            return;
        }
        if (is_event && self_closing) {    /* <event .../> has no point */
            emit(&e, sink, st);
            a_memset(&e, 0, sizeof(e));
        }
    }
    /* A document that ends without </event> is malformed; fail closed. */
    if (e.open) st->malformed++;
}
