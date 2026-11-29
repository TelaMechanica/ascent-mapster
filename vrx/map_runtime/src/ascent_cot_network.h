/* Receiver-owned CoT membership reconciliation. No networking in this policy:
 * callbacks are local bind/join/close only, never packet or RF transmitters. */
#ifndef ASCENT_COT_NETWORK_H
#define ASCENT_COT_NETWORK_H
#include "ascent_types.h"
#define A_CNET_MAX 16
#define A_CNET_PORT 6969u
#define A_CNET_INTERVAL_MS 2000u
typedef struct { au32 index, addr, flags; } a_cnet_interface;
typedef struct {
    int (*open)(void *);
    void (*close)(void *, int);
    int (*join)(void *, int, const a_cnet_interface *, au32);
    void *user;
} a_cnet_ops;
typedef struct {
    int fd, enabled, config_valid, polled, enumeration_ok;
    au32 group, pin;
    a_cnet_interface desired[A_CNET_MAX];
    au8 joined[A_CNET_MAX];
    int n, joined_n;
    au64 next_poll, polls, enumeration_errors, bind_errors, join_errors, generations;
} a_cnet;

/* Little-endian Linux address layout, matching sockaddr_in and ip_mreqn. */
static int a_cnet_ipv4(const char *s, au32 *out)
{
    au32 v = 0;
    if (!s || !*s) return 0;
    for (int k = 0; k < 4; k++) {
        au32 octet = 0; int digits = 0;
        while (*s >= '0' && *s <= '9') {
            if (++digits > 3) return 0;
            octet = octet * 10 + (au32)(*s++ - '0');
        }
        if (!digits || octet > 255) return 0;
        v |= octet << (k * 8);
        if (k < 3 && *s++ != '.') return 0;
    }
    if (*s) return 0;
    *out = v; return 1;
}
static void a_cnet_init(a_cnet *s, const char *group, const char *pin)
{
    a_memset(s, 0, sizeof *s); s->fd = -1; s->config_valid = 1;
    if (!group) group = "239.2.3.1";
    if (!*group) return; /* explicit multicast opt-out; forwarding is separate */
    if (!a_cnet_ipv4(group, &s->group) || (s->group & 240u) != 224u) {
        s->config_valid = 0; return;
    }
    if (pin && *pin && (!a_cnet_ipv4(pin, &s->pin) || !s->pin ||
        (s->pin & 255u) >= 224u || (s->pin & 255u) == 127u)) {
        s->config_valid = 0; return; /* never turn a malformed pin into ANY */
    }
    s->enabled = 1;
}
static int a_cnet_eligible(const a_cnet *s, const a_cnet_interface *i)
{
    return i->index && i->index <= 2147483647u && i->addr &&
        (i->addr & 255u) != 127u && (i->addr & 255u) < 224u &&
        (i->flags & 1u) && !(i->flags & 8u) && (i->flags & 4096u) &&
        (!s->pin || s->pin == i->addr);
}
static int a_cnet_due(const a_cnet *s, au64 now)
{ return s->enabled && (!s->polled || now >= s->next_poll); }

/* One inventory entry per interface; a deterministic address represents aliases.
 * An incomplete/failed inventory NEVER tears down working memberships. */
static void a_cnet_poll(a_cnet *s, au64 now, const a_cnet_interface *ifs,
                       int n, int complete, const a_cnet_ops *ops)
{
    if (!a_cnet_due(s, now)) return;
    s->polled = 1; s->next_poll = now + A_CNET_INTERVAL_MS; s->polls++;
    a_cnet_interface wanted[A_CNET_MAX]; int count = 0;
    if (n < 0 || n > A_CNET_MAX || (n && !ifs)) complete = 0;
    for (int k = 0; complete && k < n; k++) {
        if (!a_cnet_eligible(s, &ifs[k])) continue;
        int j;
        for (j = 0; j < count && wanted[j].index != ifs[k].index; j++) {}
        if (j < count) {
            if (ifs[k].addr < wanted[j].addr) wanted[j] = ifs[k];
        } else wanted[count++] = ifs[k];
    }
    s->enumeration_ok = !!complete;
    if (!complete) { s->enumeration_errors++; return; }
    for (int k = 1; k < count; k++) {
        a_cnet_interface v = wanted[k]; int j = k;
        while (j && wanted[j-1].index > v.index) { wanted[j] = wanted[j-1]; j--; }
        wanted[j] = v;
    }
    int changed = count != s->n;
    for (int k = 0; !changed && k < count; k++)
        if (wanted[k].index != s->desired[k].index || wanted[k].addr != s->desired[k].addr) changed = 1;
    if (changed) {
        /* Closing our socket drops exactly our memberships, including stale
         * interface generations. No routes, interface flags or AP settings change. */
        if (s->fd >= 0) ops->close(ops->user, s->fd);
        s->fd = -1; s->n = count; s->joined_n = 0;
        a_memset(s->joined, 0, sizeof s->joined);
        a_memcpy(s->desired, wanted, (ausize)count * sizeof wanted[0]);
    }
    if (!count) return;
    if (s->fd < 0) {
        s->fd = ops->open(ops->user);
        if (s->fd < 0) { s->bind_errors++; return; }
        s->generations++;
    }
    for (int k = 0; k < count; k++) if (!s->joined[k]) {
        if (ops->join(ops->user, s->fd, &s->desired[k], s->group)) {
            s->joined[k] = 1; s->joined_n++;
        } else s->join_errors++;
    }
}
#endif
