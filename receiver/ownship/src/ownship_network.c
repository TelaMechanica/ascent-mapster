#define _DEFAULT_SOURCE
#include "ownship_network.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int send_one(void *ctx, unsigned index, uint32_t address, const void *packet, size_t size) {
    (void)ctx;
    int fd=socket(AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0);
    if (fd<0) return -1;
    struct ip_mreqn local={.imr_address={.s_addr=address},.imr_ifindex=(int)index};
    unsigned char ttl=1;
    struct sockaddr_in dest={.sin_family=AF_INET,.sin_port=htons(6969)};
    int ok=inet_pton(AF_INET,"239.2.3.1",&dest.sin_addr)==1 &&
           setsockopt(fd,IPPROTO_IP,IP_MULTICAST_IF,&local,sizeof local)==0 &&
           setsockopt(fd,IPPROTO_IP,IP_MULTICAST_TTL,&ttl,sizeof ttl)==0 &&
           sendto(fd,packet,size,0,(struct sockaddr *)&dest,sizeof dest)==(ssize_t)size;
    close(fd);
    return ok?0:-1;
}

int ownship_network_send(const void *packet, size_t size, ownship_fanout_result *out) {
    struct ifaddrs *list=NULL;
    ownship_interface entries[128]; size_t count=0;
    if (!out || getifaddrs(&list)!=0) return -1;
    for (struct ifaddrs *p=list;p && count<128;p=p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family!=AF_INET || !p->ifa_name) continue;
        const struct sockaddr_in *a=(const struct sockaddr_in *)p->ifa_addr;
        entries[count++]=(ownship_interface){.index=if_nametoindex(p->ifa_name),
            .address=a->sin_addr.s_addr,.up=(p->ifa_flags&IFF_UP)!=0,
            .multicast=(p->ifa_flags&IFF_MULTICAST)!=0,.loopback=(p->ifa_flags&IFF_LOOPBACK)!=0};
    }
    freeifaddrs(list);
    *out=ownship_fanout(entries,count,packet,size,send_one,NULL);
    return 0;
}
