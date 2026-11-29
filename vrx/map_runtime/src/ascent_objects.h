/* ascent_objects.h — the map object store.
 *
 * Replaces the pre-fix `struct dyn_wp DWP[10]` shared by both waypoint
 * sources. Fixes from the red-team review:
 *
 *   F-WP-1 (P1-2)  `valid` was written 1 in two places and never written 0
 *                  anywhere, so nothing ever expired. CoT stale was never
 *                  parsed. Transient objects now carry an expiry.
 *   F-WP-2 (P1-3)  wp_slot_seq() fell back to `seq % 10` and wp_slot_uid() to
 *                  `return 9`, so a mission item could destroy a CoT hostile
 *                  marker and a mission item could vanish entirely. Mission
 *                  and external objects now live in SEPARATE partitions that
 *                  cannot address each other, and capacity handling is an
 *                  explicit, documented, deterministic policy.
 *   F-COT-2 (P2)   UIDs were truncated to 39 bytes and compared truncated, so
 *                  two distinct TAK contacts merged into one object and an
 *                  affiliation flipped from hostile to friendly. Identity is
 *                  now the 64-bit FNV-1a of the FULL uid plus the stored
 *                  prefix; truncation is recorded per object and counted.
 *
 * Capacity policy, stated once and enforced in code:
 *   MISSION  - REJECT the new item when full, and count it. Mission items are
 *              an ordered set; silently evicting item 3 to fit item 40 is
 *              worse than refusing item 40 and raising an overflow flag.
 *   EXTERNAL - reclaim EXPIRED entries first (lowest index first); if still
 *              full, evict the least-recently-updated (ties -> lowest index).
 *              Both are counted. Deterministic for a given input sequence.
 *
 * Mission generations exist so a later active-sync implementation can swap a
 * downloaded mission atomically. This build drives them PASSIVELY ONLY: it
 * never transmits. MISSION_COUNT opens a staging generation; the staging set
 * is committed when the expected count arrives or after a timeout, whichever
 * comes first. With no MISSION_COUNT observed, items commit immediately,
 * which preserves the pre-fix passive-observation behaviour.
 *
 * Nothing here allocates.
 */
#ifndef ASCENT_OBJECTS_H
#define ASCENT_OBJECTS_H
#include "ascent_types.h"
#include "ascent_symbols.h"

#define A_MISSION_CAP        64u
#define A_EXT_CAP            64u
#define A_UID_CAP            64u    /* 63 chars + NUL */
#define A_LABEL_CAP          48u    /* 47 chars + NUL */
#define A_TYPE_CAP           48u
/* TAK team name, e.g. "Cyan". Short by nature -- the palette is a fixed list
 * of colour words -- but sized with room rather than exactly, because a sender
 * is free to put anything in Group.name. */
#define A_TEAM_CAP           24u
#define A_EXT_DEFAULT_TTL_MS 300000ull   /* 5 min when the sender gives none */
#define A_EXT_MAX_TTL_MS   86400000ull   /* 24 h hard ceiling */
#define A_EXT_MIN_TTL_MS      1000ull
#define A_MISSION_STAGE_TIMEOUT_MS 10000ull

typedef enum { A_KIND_MISSION = 1, A_KIND_EXTERNAL = 2 } a_kind;

typedef struct {
    au8    used;
    au8    kind;
    double lat, lon;
    float  alt;
    au64   updated_ms;
    au64   expires_ms;        /* 0 == never expires (mission items) */

    /* mission identity */
    au16   seq;
    au16   command;
    au8    frame;

    /* external identity */
    au64   uid_hash;          /* FNV-1a over the FULL uid, not the prefix */
    char   uid[A_UID_CAP];
    au8    uid_truncated;
    char   label[A_LABEL_CAP];
    char   type[A_TYPE_CAP];
    a_affil affil;
    char   dim;
    /* TAK Group.name. Empty when the sender did not supply one, which is the
     * normal case for a non-TAK CoT producer. A contact WITH a team draws as a
     * team-coloured circle, the way ATAK draws it; a contact without one falls
     * back to the 2525 symbol derived from `type`. */
    char   team[A_TEAM_CAP];
} a_object;

typedef struct {
    a_object mission[A_MISSION_CAP];
    au32     mission_n;
    au32     mission_generation;

    a_object stage[A_MISSION_CAP];
    au32     stage_n;
    au8      staging;
    au16     stage_expect;
    au64     stage_started_ms;

    a_object ext[A_EXT_CAP];
    au32     ext_n;

    /* Every rejection and eviction is counted; nothing is silent. */
    au64 mission_added, mission_updated, mission_rejected_full;
    au64 mission_commits, mission_aborts, mission_clears;
    au64 ext_added, ext_updated, ext_evicted_lru, ext_reclaimed_expired;
    au64 ext_expired, uid_truncations, ext_rejected;
} a_objstore;

void a_obj_init(a_objstore *s);

/* ---- mission (passive) --------------------------------------------------- */
void a_obj_mission_begin (a_objstore *s, au16 expected, au64 now_ms);
int  a_obj_mission_item  (a_objstore *s, au16 seq, au16 command, au8 frame,
                          double lat, double lon, float alt, au64 now_ms);
void a_obj_mission_commit(a_objstore *s);
void a_obj_mission_abort (a_objstore *s);
void a_obj_mission_clear (a_objstore *s);
/* Commits a staging generation once complete or timed out. Call every tick. */
void a_obj_mission_tick  (a_objstore *s, au64 now_ms);

/* ---- external / CoT ------------------------------------------------------ */
/* uid/uid_len is the FULL identity as received. ttl_ms of 0 selects the
 * default. Returns the slot index, or -1 if the object was rejected. */
int  a_obj_ext_update(a_objstore *s, const char *uid, ausize uid_len,
                      const char *type, const char *label,
                      double lat, double lon, au64 ttl_ms, au64 now_ms);
/* As above, plus the TAK team. `team` may be NULL. Separate entry point rather
 * than a changed signature: a_obj_ext_update has four call sites including the
 * MAVLink path, and none of them has a team to pass. */
int  a_obj_ext_update_team(a_objstore *s, const char *uid, ausize uid_len,
                           const char *type, const char *label,
                           const char *team,
                           double lat, double lon, au64 ttl_ms, au64 now_ms);
int  a_obj_ext_remove(a_objstore *s, const char *uid, ausize uid_len);

/* ---- clearing externals -------------------------------------------------
 * WHY THIS EXISTS. A dropped TAK point carries whatever `stale` its sender
 * chose, and a route marker's is deliberately long -- it is meant to outlive
 * the moment. Flight 1's copilot drops five points to build a route; on
 * flight 2 they are noise, and with A_EXT_CAP at 64 they are also 8% of the
 * map's capacity held by something nobody wants to see. Waiting out
 * A_EXT_MAX_TTL_MS is not an answer: that is 24 hours.
 *
 * A power cycle already clears everything -- this store is RAM-only and
 * nothing is written to disk -- so this is for clearing WITHOUT one.
 *
 * `scope` picks what goes:
 *   A_CLEAR_ALL      every external object.
 *   A_CLEAR_MARKERS  dropped points and other non-atom CoT, leaving live
 *                    contacts alone. This is the one an operator wants
 *                    between flights: the route goes, the people stay.
 *   A_CLEAR_CONTACTS the inverse, for completeness.
 *
 * The split is on the CoT type space, which is the only honest discriminator
 * available: 'a-' is an atom (a thing that is somewhere -- a person, a
 * vehicle), everything else (b- bits, t- tasking, ...) is not. A dropped
 * marker is b-m-p-*. Returns how many were removed. */
typedef enum { A_CLEAR_ALL = 0, A_CLEAR_MARKERS, A_CLEAR_CONTACTS } a_clear_scope;
au32 a_obj_ext_clear(a_objstore *s, a_clear_scope scope);
/* Drop expired externals. Call every tick. Returns how many were dropped. */
au32 a_obj_expire(a_objstore *s, au64 now_ms);

/* ---- iteration ----------------------------------------------------------- */
au32 a_obj_count(const a_objstore *s);
const a_object *a_obj_at(const a_objstore *s, au32 index);

#endif
