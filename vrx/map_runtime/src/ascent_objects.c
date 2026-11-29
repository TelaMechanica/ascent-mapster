#include "ascent_objects.h"
#include "ascent_geo.h"

void a_obj_init(a_objstore *s) { a_memset(s, 0, sizeof(*s)); }

/* ---------------------------------------------------------------- mission */

static a_object *mission_find(a_object *tbl, au32 cap, au16 seq)
{
    for (au32 i = 0; i < cap; i++)
        if (tbl[i].used && tbl[i].seq == seq) return &tbl[i];
    return ASCENT_NULL;
}

static a_object *mission_free(a_object *tbl, au32 cap)
{
    for (au32 i = 0; i < cap; i++) if (!tbl[i].used) return &tbl[i];
    return ASCENT_NULL;
}

static void mission_fill(a_object *o, au16 seq, au16 cmd, au8 frame,
                         double lat, double lon, float alt, au64 now)
{
    a_memset(o, 0, sizeof(*o));
    o->used = 1; o->kind = A_KIND_MISSION;
    o->seq = seq; o->command = cmd; o->frame = frame;
    o->lat = lat; o->lon = lon; o->alt = alt;
    o->updated_ms = now;
    o->expires_ms = 0;               /* mission items do not time out */
    o->affil = A_AFF_GENERIC;
}

void a_obj_mission_begin(a_objstore *s, au16 expected, au64 now_ms)
{
    a_memset(s->stage, 0, sizeof(s->stage));
    s->stage_n = 0;
    s->staging = 1;
    s->stage_expect = expected;
    s->stage_started_ms = now_ms;
}

void a_obj_mission_commit(a_objstore *s)
{
    if (!s->staging) return;
    a_memcpy(s->mission, s->stage, sizeof(s->mission));
    s->mission_n = s->stage_n;
    s->mission_generation++;
    s->staging = 0; s->stage_n = 0; s->stage_expect = 0;
    s->mission_commits++;
}

void a_obj_mission_abort(a_objstore *s)
{
    if (!s->staging) return;
    s->staging = 0; s->stage_n = 0; s->stage_expect = 0;
    s->mission_aborts++;
}

void a_obj_mission_clear(a_objstore *s)
{
    a_memset(s->mission, 0, sizeof(s->mission));
    s->mission_n = 0;
    s->mission_generation++;
    a_obj_mission_abort(s);
    s->mission_clears++;
}

int a_obj_mission_item(a_objstore *s, au16 seq, au16 command, au8 frame,
                       double lat, double lon, float alt, au64 now_ms)
{
    if (!a_sane_ll(lat, lon)) return -1;

    a_object *tbl = s->staging ? s->stage   : s->mission;
    au32     *cnt = s->staging ? &s->stage_n : &s->mission_n;

    a_object *o = mission_find(tbl, A_MISSION_CAP, seq);
    if (o) {                                  /* same seq -> same object */
        mission_fill(o, seq, command, frame, lat, lon, alt, now_ms);
        s->mission_updated++;
        return (int)(o - tbl);
    }
    o = mission_free(tbl, A_MISSION_CAP);
    if (!o) {                                 /* REJECT, never evict */
        s->mission_rejected_full++;
        return -1;
    }
    mission_fill(o, seq, command, frame, lat, lon, alt, now_ms);
    (*cnt)++;
    s->mission_added++;
    return (int)(o - tbl);
}

void a_obj_mission_tick(a_objstore *s, au64 now_ms)
{
    if (!s->staging) return;
    if (s->stage_expect && s->stage_n >= s->stage_expect) { a_obj_mission_commit(s); return; }
    if (now_ms - s->stage_started_ms >= A_MISSION_STAGE_TIMEOUT_MS) {
        /* Partial download. Commit what arrived rather than showing nothing;
         * the generation counter records that a replacement happened. */
        a_obj_mission_commit(s);
    }
}

/* --------------------------------------------------------------- external */

static a_object *ext_find(a_objstore *s, au64 hash, const char *prefix)
{
    for (au32 i = 0; i < A_EXT_CAP; i++) {
        a_object *o = &s->ext[i];
        if (!o->used) continue;
        /* Identity is the hash of the FULL uid. The stored prefix is compared
         * too so that a 64-bit hash collision cannot merge two objects. */
        if (o->uid_hash == hash && a_streq(o->uid, prefix)) return o;
    }
    return ASCENT_NULL;
}

static a_object *ext_slot(a_objstore *s, au64 now_ms)
{
    /* 1. a free slot */
    for (au32 i = 0; i < A_EXT_CAP; i++) if (!s->ext[i].used) return &s->ext[i];
    /* 2. reclaim the lowest-index expired slot */
    for (au32 i = 0; i < A_EXT_CAP; i++) {
        a_object *o = &s->ext[i];
        if (o->expires_ms && now_ms >= o->expires_ms) {
            s->ext_reclaimed_expired++;
            a_memset(o, 0, sizeof(*o));
            s->ext_n--;
            return o;
        }
    }
    /* 3. evict least-recently-updated; ties resolve to the lowest index */
    au32 best = 0;
    for (au32 i = 1; i < A_EXT_CAP; i++)
        if (s->ext[i].updated_ms < s->ext[best].updated_ms) best = i;
    s->ext_evicted_lru++;
    a_memset(&s->ext[best], 0, sizeof(s->ext[best]));
    s->ext_n--;
    return &s->ext[best];
}

int a_obj_ext_update(a_objstore *s, const char *uid, ausize uid_len,
                     const char *type, const char *label,
                     double lat, double lon, au64 ttl_ms, au64 now_ms)
{
    return a_obj_ext_update_team(s, uid, uid_len, type, label, 0,
                                 lat, lon, ttl_ms, now_ms);
}

int a_obj_ext_update_team(a_objstore *s, const char *uid, ausize uid_len,
                          const char *type, const char *label,
                          const char *team,
                          double lat, double lon, au64 ttl_ms, au64 now_ms)
{
    if (!uid || uid_len == 0) { s->ext_rejected++; return -1; }
    if (!a_sane_ll(lat, lon)) { s->ext_rejected++; return -1; }

    au64 hash = a_fnv1a(uid, uid_len);

    char prefix[A_UID_CAP];
    ausize copy = uid_len < A_UID_CAP - 1 ? uid_len : A_UID_CAP - 1;
    a_memcpy(prefix, uid, copy);
    prefix[copy] = 0;
    au8 truncated = (copy < uid_len);

    if (ttl_ms == 0) ttl_ms = A_EXT_DEFAULT_TTL_MS;
    if (ttl_ms < A_EXT_MIN_TTL_MS) ttl_ms = A_EXT_MIN_TTL_MS;
    if (ttl_ms > A_EXT_MAX_TTL_MS) ttl_ms = A_EXT_MAX_TTL_MS;

    a_object *o = ext_find(s, hash, prefix);
    int adding = 0;
    if (!o) { o = ext_slot(s, now_ms); adding = 1; a_memset(o, 0, sizeof(*o)); }

    o->used = 1; o->kind = A_KIND_EXTERNAL;
    o->lat = lat; o->lon = lon;
    o->uid_hash = hash;
    a_strlcpy(o->uid, prefix, A_UID_CAP);
    o->uid_truncated = truncated;
    a_strlcpy(o->type, type ? type : "", A_TYPE_CAP);
    /* Label falls back to the UID prefix, which is what the operator can at
     * least correlate with a TAK client. */
    a_strlcpy(o->label, (label && label[0]) ? label : o->uid, A_LABEL_CAP);
    o->affil = a_sym_affil(o->type);
    o->dim   = a_sym_dimension(o->type);
    /* A sender that stops supplying a team must stop being drawn as one, so
     * this is assigned on every update rather than only when present. */
    a_strlcpy(o->team, team ? team : "", A_TEAM_CAP);
    o->updated_ms = now_ms;
    o->expires_ms = now_ms + ttl_ms;

    if (truncated) s->uid_truncations++;
    if (adding) { s->ext_n++; s->ext_added++; } else s->ext_updated++;
    return (int)(o - s->ext);
}

int a_obj_ext_remove(a_objstore *s, const char *uid, ausize uid_len)
{
    if (!uid || !uid_len) return -1;
    char prefix[A_UID_CAP];
    ausize copy = uid_len < A_UID_CAP - 1 ? uid_len : A_UID_CAP - 1;
    a_memcpy(prefix, uid, copy); prefix[copy] = 0;
    a_object *o = ext_find(s, a_fnv1a(uid, uid_len), prefix);
    if (!o) return -1;
    a_memset(o, 0, sizeof(*o));
    s->ext_n--;
    return 0;
}

au32 a_obj_ext_clear(a_objstore *s, a_clear_scope scope)
{
    au32 gone = 0;
    for (au32 i = 0; i < A_EXT_CAP; i++) {
        a_object *o = &s->ext[i];
        if (!o->used) continue;
        if (scope != A_CLEAR_ALL) {
            /* 'a-' is the atom type space: a thing that is somewhere. A
             * dropped point is b-m-p-* and is not. The classifier is the same
             * one the symbology uses, so the map and this agree about what a
             * marker is. */
            int is_atom = (o->type[0] == 'a' || o->type[0] == 'A')
                       && o->type[1] == '-';
            if (scope == A_CLEAR_MARKERS  &&  is_atom) continue;
            if (scope == A_CLEAR_CONTACTS && !is_atom) continue;
        }
        a_memset(o, 0, sizeof(*o));
        s->ext_n--;
        gone++;
    }
    return gone;
}

au32 a_obj_expire(a_objstore *s, au64 now_ms)
{
    au32 dropped = 0;
    for (au32 i = 0; i < A_EXT_CAP; i++) {
        a_object *o = &s->ext[i];
        if (!o->used || !o->expires_ms) continue;
        if (now_ms >= o->expires_ms) {
            a_memset(o, 0, sizeof(*o));
            s->ext_n--; s->ext_expired++; dropped++;
        }
    }
    return dropped;
}

/* -------------------------------------------------------------- iteration */

au32 a_obj_count(const a_objstore *s) { (void)s; return A_MISSION_CAP + A_EXT_CAP; }

const a_object *a_obj_at(const a_objstore *s, au32 i)
{
    const a_object *o;
    if (i < A_MISSION_CAP)      o = &s->mission[i];
    else if (i < A_MISSION_CAP + A_EXT_CAP) o = &s->ext[i - A_MISSION_CAP];
    else return ASCENT_NULL;
    return o->used ? o : ASCENT_NULL;
}
