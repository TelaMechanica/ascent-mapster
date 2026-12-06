#include "ownship_fanout.h"

ownship_fanout_result ownship_fanout(const ownship_interface *interfaces, size_t n,
                                     const void *packet, size_t size, ownship_emit emit, void *ctx) {
    ownship_fanout_result result={0,0,0};
    if (!interfaces || !packet || !size || size>4096 || !emit || n>1024) return result;
    for (size_t i=0;i<n;i++) {
        const ownship_interface *p=&interfaces[i];
        if (!p->index || !p->address || !p->up || !p->multicast || p->loopback) continue;
        int duplicate=0;
        for (size_t j=0;j<i;j++)
            if (interfaces[j].index==p->index && interfaces[j].address==p->address &&
                interfaces[j].up && interfaces[j].multicast && !interfaces[j].loopback) duplicate=1;
        if (duplicate) continue;
        ++result.eligible;
        if (emit(ctx,p->index,p->address,packet,size)==0) ++result.sent;
        else ++result.failed;
    }
    return result;
}
