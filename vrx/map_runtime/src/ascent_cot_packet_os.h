/* Legacy-only receive provider, used only while all multicast joins fail.
 * No transmission, packet membership, promiscuous flags, routes or driver I/O. */
#ifndef ASCENT_COT_PACKET_OS_H
#define ASCENT_COT_PACKET_OS_H
#include "ascent_sys.h"
#include "ascent_cot_network.h"
#include "ascent_cot_packet.h"
#ifndef ASCENT_HOSTED
extern int *__errno_location(void);
#endif
struct a_cotp_ll {
    au16 family, protocol;as32 index;au16 hardware;au8 type, address_size;au8 address[8];
};
struct a_cotp_bpf { au16 code;au8 yes,no;au32 value; };
struct a_cotp_bpf_program { au16 count;const struct a_cotp_bpf *code; };
_Static_assert(sizeof(struct a_cotp_ll)==20,"packet address ABI");
_Static_assert(__builtin_offsetof(struct a_cotp_ll,index)==4,"packet index ABI");
_Static_assert(sizeof(struct a_cotp_bpf)==8,"classic packet filter ABI");
_Static_assert(sizeof(struct a_cotp_bpf_program)==16,"packet filter program ABI");
typedef struct {
    a_cotp parser;
    a_cnet_interface interfaces[A_CNET_MAX];
    int fd[A_CNET_MAX],n,enabled,last_errno;
    unsigned round,last_address_length,last_packet_type;
    au64 retry_at,opens,open_errors,received,rejected_direction,receive_errors;
} a_cotp_net;
static void a_cotp_net_init(a_cotp_net *s)
{
    a_memset(s,0,sizeof *s);
    for(unsigned i=0;i<A_CNET_MAX;i++) s->fd[i]=-1;
}
static int a_cotp_open(unsigned index)
{
    /* Linux ETH_P_IP in network byte order on the qualified little-endian ABI. */
    int fd=socket(17,SOCK_DGRAM|SOCK_NONBLOCK,0x0008);
    if(fd<0) return -1;
    const struct a_cotp_bpf code[]={
        {0x30,0,0,0},{0x54,0,0,0xf0},{0x15,0,5,0x40},
        {0x30,0,0,9},{0x15,0,3,17},{0x20,0,0,16},
        {0x15,0,1,0xef020301u},{0x06,0,0,65535},{0x06,0,0,0}
    };
    const struct a_cotp_bpf_program filter={9,code};
    struct a_cotp_ll address={0};address.family=17;address.protocol=0x0008;address.index=(as32)index;
    int buffer=131072;
    if(setsockopt(fd,SOL_SOCKET,26,&filter,sizeof filter)||
       setsockopt(fd,SOL_SOCKET,8,&buffer,sizeof buffer)||
       bind(fd,(const void*)&address,sizeof address)) {
        int error=*__errno_location();close(fd);*__errno_location()=error;return -1;
    }
    return fd;
}
static void a_cotp_close_all(a_cotp_net *s)
{
    for(unsigned i=0;i<A_CNET_MAX;i++) {
        if(s->fd[i]>=0) close(s->fd[i]);
        s->fd[i]=-1;
    }
    s->n=0;
    a_memset(s->parser.fragments,0,sizeof s->parser.fragments);
}
static void a_cotp_sync(a_cotp_net *s,const a_cnet *network,int join_errno,au64 now)
{
    int enabled=network->enabled&&network->config_valid&&network->group==0x010302efu&&
                network->n>0&&network->n<=A_CNET_MAX&&network->joined_n==0&&
                network->join_errors>0&&join_errno!=0;
    s->enabled=enabled;
    /* A failed inventory cannot establish that all previously selected
     * interfaces disappeared. Keep the last bound receive set until a complete
     * observation; explicit disable/config changes still close immediately. */
    if(!network->enumeration_ok && network->enabled && network->config_valid &&
       network->group==0x010302efu && s->n && network->joined_n==0) {
        s->enabled=1;return;
    }
    if(!enabled) { if(s->n) a_cotp_close_all(s);return; }
    /* Preserve established sockets on an incomplete interface enumeration. */
    if(!network->enumeration_ok) return;
    int changed=s->n!=network->n;
    for(int i=0;!changed&&i<s->n;i++)
        if(s->interfaces[i].index!=network->desired[i].index||
           s->interfaces[i].addr!=network->desired[i].addr) changed=1;
    if(changed) {
        a_cotp_close_all(s);s->n=network->n;s->retry_at=0;
        a_memcpy(s->interfaces,network->desired,(ausize)s->n*sizeof s->interfaces[0]);
    }
    if(now<s->retry_at) return;
    s->retry_at=now+2000;
    for(int i=0;i<s->n;i++) if(s->fd[i]<0) {
        s->fd[i]=a_cotp_open(s->interfaces[i].index);
        if(s->fd[i]>=0) { s->opens++;s->last_errno=0; }
        else { s->open_errors++;s->last_errno=*__errno_location(); }
    }
}
static unsigned a_cotp_sockets(const a_cotp_net *s)
{
    unsigned count=0;
    for(int i=0;i<s->n;i++) if(s->fd[i]>=0) count++;
    return count;
}
static void a_cotp_drain(a_cotp_net *s,au64 now,au8 *buffer,ausize capacity,
                         unsigned budget,a_cotp_sink sink,void *user)
{
    if(!s->enabled||!s->n) return;
    unsigned start=s->round++%(unsigned)s->n;
    for(unsigned slot=0;slot<(unsigned)s->n&&budget;slot++) {
        unsigned i=(start+slot)%(unsigned)s->n;
        if(s->fd[i]<0) continue;
        while(budget) {
            struct a_cotp_ll from={0};unsigned length=sizeof from;
            assize got=recvfrom(s->fd[i],buffer,capacity,MSG_DONTWAIT,(void*)&from,&length);
            if(got<=0) {
                if(got<0&&*__errno_location()!=11&&*__errno_location()!=4) {
                    s->receive_errors++;s->last_errno=*__errno_location();close(s->fd[i]);s->fd[i]=-1;
                }
                break;
            }
            budget--;s->received++;s->last_address_length=length;s->last_packet_type=from.type;
            /* Accept only ingress host/broadcast/multicast frames on this exact
             * bound interface. Never treat outgoing or promiscuous copies as CoT. */
            /* Linux returns offsetof(sll_addr)+sll_halen, normally 18 for
             * Ethernet, rather than the padded 20-byte sizeof(sockaddr_ll). */
            unsigned header=__builtin_offsetof(struct a_cotp_ll,address);
            if(length<header||length>sizeof from||from.address_size>sizeof from.address||
               length<header+from.address_size||from.family!=17||from.protocol!=0x0008||
               from.index!=(as32)s->interfaces[i].index||from.type>2) {
                s->rejected_direction++;continue;
            }
            a_cotp_feed(&s->parser,s->interfaces[i].index,now,buffer,(ausize)got,sink,user);
        }
    }
}
#endif
