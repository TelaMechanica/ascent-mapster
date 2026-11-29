/* Receive-only IPv4 -> standard ATAK UDP payload. No OS/network mutations.
 * Four fragment assemblies, 3s lifetime, strict overlap rejection/checksums. */
#ifndef ASCENT_COT_PACKET_H
#define ASCENT_COT_PACKET_H
#include "ascent_types.h"
#define A_COTP_SLOTS 4
#define A_COTP_BYTES 65515u
#define A_COTP_LIFETIME 3000u
typedef void (*a_cotp_sink)(void *, const au8 *, ausize);
typedef struct {
    au8 used, poison, first;
    au32 iface, source;
    au16 id;
    au64 born;
    au32 covered, end, maximum, limit;
    au8 bytes[A_COTP_BYTES], present[(A_COTP_BYTES+7)/8];
} a_cotp_fragment;
typedef struct {
    a_cotp_fragment fragments[A_COTP_SLOTS];
    au64 frames, accepted, rejected, fragment_frames, overlaps, expired, evicted;
} a_cotp;
static au16 a_cotp_be16(const au8 *p) { return (au16)(((au16)p[0]<<8)|p[1]); }
static au32 a_cotp_be32(const au8 *p)
{ return ((au32)p[0]<<24)|((au32)p[1]<<16)|((au32)p[2]<<8)|p[3]; }
static au32 a_cotp_sum(au32 sum,const au8 *p,ausize n)
{
    while(n>=2) { sum+=a_cotp_be16(p);p+=2;n-=2; }
    if(n) sum+=(au32)*p<<8;
    return sum;
}
static au16 a_cotp_fold(au32 sum)
{
    while(sum>>16) sum=(sum&65535u)+(sum>>16);
    return (au16)sum;
}
static int a_cotp_udp(a_cotp *s,au32 source,const au8 *p,ausize n,a_cotp_sink sink,void *user)
{
    if(n<8||a_cotp_be16(p+2)!=6969u) { s->rejected++;return 0; }
    unsigned bytes=a_cotp_be16(p+4);
    if(bytes<8||bytes>n) { s->rejected++;return 0; }
    if(a_cotp_be16(p+6)) {
        au32 sum=(source>>16)+(source&65535u)+0xef02u+0x0301u+17u+bytes;
        if(a_cotp_fold(a_cotp_sum(sum,p,bytes))!=65535u) { s->rejected++;return 0; }
    }
    if(bytes==8) { s->rejected++;return 0; }
    s->accepted++;
    if(sink) sink(user,p+8,bytes-8);
    return 1;
}
static void a_cotp_init(a_cotp *s) { a_memset(s,0,sizeof *s); }
static int a_cotp_feed(a_cotp *s,au32 iface,au64 now,const au8 *p,ausize n,
                       a_cotp_sink sink,void *user)
{
    s->frames++;
    if(!iface||n<20||(p[0]>>4)!=4) { s->rejected++;return 0; }
    unsigned ihl=(p[0]&15u)*4u,total=a_cotp_be16(p+2),flags=a_cotp_be16(p+6);
    au32 source=a_cotp_be32(p+12);
    if(ihl<20||ihl>n||total<ihl||total>n||!p[8]||p[9]!=17||
       a_cotp_be32(p+16)!=0xef020301u||!source||(source>>24)>=224u||
       (source>>24)==127u||(flags&0x8000u)||
       a_cotp_fold(a_cotp_sum(0,p,ihl))!=65535u) { s->rejected++;return 0; }
    unsigned offset=(flags&8191u)*8u,more=(flags&0x2000u)!=0,bytes=total-ihl;
    if(!offset&&!more) return a_cotp_udp(s,source,p+ihl,bytes,sink,user);
    s->fragment_frames++;
    if((flags&0x4000u)||!bytes||(more&&(bytes&7u))||
       offset>A_COTP_BYTES||bytes>A_COTP_BYTES-offset) { s->rejected++;return 0; }
    a_cotp_fragment *slot=0,*free_slot=0,*oldest=&s->fragments[0];
    au16 id=a_cotp_be16(p+4);
    for(unsigned k=0;k<A_COTP_SLOTS;k++) {
        a_cotp_fragment *f=&s->fragments[k];
        if(f->used&&(now<f->born||now-f->born>A_COTP_LIFETIME)) { f->used=0;s->expired++; }
        if(!f->used&&!free_slot) free_slot=f;
        if(f->used&&f->iface==iface&&f->source==source&&f->id==id) slot=f;
        if(f->born<oldest->born) oldest=f;
    }
    if(!slot) {
        slot=free_slot?free_slot:oldest;
        if(!free_slot) s->evicted++;
        a_memset(slot,0,sizeof *slot);
        slot->used=1;slot->iface=iface;slot->source=source;slot->id=id;slot->born=now;
    }
    if(slot->poison) { s->rejected++;return 0; }
    unsigned end=offset+bytes;
    if((slot->first&&end>slot->limit)||(!offset&&slot->maximum>65535u-ihl)||
       (slot->end&&end>slot->end)||(!more&&((slot->end&&slot->end!=end)||slot->maximum>end))) {
        slot->poison=1;s->rejected++;return 0;
    }
    for(unsigned j=offset;j<end;j++) {
        if(slot->present[j/8]&(1u<<(j&7u))) {
            slot->poison=1;s->overlaps++;s->rejected++;return 0;
        }
    }
    for(unsigned j=offset;j<end;j++) slot->present[j/8]|=(au8)(1u<<(j&7u));
    a_memcpy(slot->bytes+offset,p+ihl,bytes);slot->covered+=bytes;
    if(end>slot->maximum) slot->maximum=end;
    if(!offset) { slot->first=1;slot->limit=65535u-ihl; }
    if(!more) slot->end=end;
    if(slot->first&&slot->end&&slot->covered==slot->end) {
        slot->used=0;
        return a_cotp_udp(s,slot->source,slot->bytes,slot->end,sink,user);
    }
    return 0;
}
#endif
