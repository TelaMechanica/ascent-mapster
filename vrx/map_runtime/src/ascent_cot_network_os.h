/* Read-only Linux interface inventory and receive socket adapter. */
#ifndef ASCENT_COT_NETWORK_OS_H
#define ASCENT_COT_NETWORK_OS_H
#include "ascent_sys.h"
#include "ascent_cot_network.h"
#ifdef ASCENT_HOSTED
#include <ifaddrs.h>
#include <netinet/in.h>
#include <net/if.h>
#else
/* glibc AArch64 ABI, checked against the toolchain headers and target ELF.
 * Only list/name/flags/address are read; no interface mutation is exposed. */
struct ifaddrs {
    struct ifaddrs *ifa_next; char *ifa_name; unsigned int ifa_flags;
    void *ifa_addr, *ifa_netmask, *ifa_broad_or_dst, *ifa_data;
};
extern int getifaddrs(struct ifaddrs **);
extern void freeifaddrs(struct ifaddrs *);
extern unsigned int if_nametoindex(const char *);
_Static_assert(sizeof(struct ifaddrs) == 56, "ifaddrs ABI size");
_Static_assert(__builtin_offsetof(struct ifaddrs, ifa_addr) == 24, "ifaddrs ABI offset");
#endif
struct a_cnet_sockaddr { au16 family, port; au32 addr; au8 zero[8]; };
struct a_cnet_mreqn { au32 group, address; int index; };
#ifdef ASCENT_LEGACY_COT_PACKET
extern int *__errno_location(void);
static int a_cnet_kernel_mc_errno;
#endif
static int a_cnet_open_os(void *user)
{
    (void)user;
    int fd = socket(AF_INET, SOCK_DGRAM, 0), one = 1, zero = 0;
    if (fd < 0) return -1;
    /* IP_MULTICAST_ALL=0 prevents another process's joins from defeating our
     * explicit interface/group selection. Linux option 49 exists on target 4.9. */
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) ||
        setsockopt(fd, IPPROTO_IP, 49, &zero, sizeof zero)) { close(fd); return -1; }
    struct a_cnet_sockaddr a = {0}; a.family = AF_INET;
    a.port = (au16)((A_CNET_PORT << 8) | (A_CNET_PORT >> 8));
    if (bind(fd, (const void *)&a, sizeof a)) { close(fd); return -1; }
    return fd;
}
static void a_cnet_close_os(void *user, int fd) { (void)user; close(fd); }
static int a_cnet_join_os(void *user, int fd, const a_cnet_interface *i, au32 group)
{
    (void)user;
    struct a_cnet_mreqn req = {group, i->addr, (int)i->index};
#ifdef ASCENT_LEGACY_COT_PACKET
    int result=setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &req, sizeof req);
    if(result) {
        int error=*__errno_location();
        a_cnet_kernel_mc_errno=error;
    }
    return result==0;
#else
    return setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &req, sizeof req) == 0;
#endif
}
static void a_cnet_poll_os(a_cnet *s, au64 now)
{
    if (!a_cnet_due(s, now)) return;
    const a_cnet_ops ops = {a_cnet_open_os, a_cnet_close_os, a_cnet_join_os, 0};
    struct ifaddrs *list = 0;
    a_cnet_interface entries[A_CNET_MAX]; int n = 0, complete = 1, seen = 0;
    if (getifaddrs(&list)) { a_cnet_poll(s, now, 0, 0, 0, &ops); return; }
    for (struct ifaddrs *p = list; p; p = p->ifa_next) {
        if (++seen > 256) { complete = 0; break; }
        if (!p->ifa_addr || !p->ifa_name) continue;
        au16 family; a_memcpy(&family,p->ifa_addr,sizeof family);
        if (family != AF_INET || !(p->ifa_flags & 1u) ||
            (p->ifa_flags & 8u) || !(p->ifa_flags & 4096u)) continue;
        struct a_cnet_sockaddr a; a_memcpy(&a,p->ifa_addr,sizeof a);
        a_cnet_interface v = {if_nametoindex(p->ifa_name), a.addr, p->ifa_flags};
        if (!v.index) { complete = 0; break; }
        if (!a_cnet_eligible(s, &v)) continue;
        int k;
        for (k = 0; k < n && entries[k].index != v.index; k++) {}
        if (k < n) { if (v.addr < entries[k].addr) entries[k] = v; }
        else if (n < A_CNET_MAX) entries[n++] = v;
        else { complete = 0; break; }
    }
    freeifaddrs(list);
    a_cnet_poll(s, now, entries, n, complete, &ops);
}
#endif
