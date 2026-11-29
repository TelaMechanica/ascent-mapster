#include "atest.h"
#include "../src/ascent_cot_network.h"
static int opens, closes, joins, bind_ok=1, join_ok=1;
static int op(void *u) { (void)u; opens++; return bind_ok?41:-1; }
static void cl(void *u,int fd) { (void)u; (void)fd; closes++; }
static int jo(void *u,int fd,const a_cnet_interface *i,au32 group)
{ (void)u;(void)fd;CHECK(i->index>0&&group!=0,"explicit interface and group"); joins++;return join_ok; }
static const a_cnet_ops OPS={op,cl,jo,0};
static a_cnet_interface nic(unsigned idx,const char *ip)
{ a_cnet_interface i={idx,0,4097};a_cnet_ipv4(ip,&i.addr);return i; }
int main(void)
{
    SUITE("Headless CoT membership lifecycle");
    a_cnet s; a_cnet_init(&s,0,0);
    CHECK(s.enabled&&s.config_valid,"enabled by default without a host");
    a_cnet_poll(&s,0,0,0,1,&OPS);
    CHECK_EQI(opens,0,"no interface at boot waits without binding");
    a_cnet_interface ifs[3]={nic(4,"192.168.3.102"),nic(9,"192.168.0.1"),nic(10,"10.1.2.3")};
    a_cnet_poll(&s,1999,ifs,1,1,&OPS);
    CHECK_EQI(opens,0,"bounded inventory cadence");
    a_cnet_poll(&s,2000,ifs,1,1,&OPS);
    CHECK_EQI(s.joined_n,1,"first interface joined");
    a_cnet_poll(&s,4000,ifs,2,1,&OPS);
    CHECK_EQI(s.joined_n,2,"AP appearing after startup joins independently of route");
    CHECK_EQI(closes,1,"topology change retires our old socket");
    int old_opens=opens,old_joins=joins;
    a_cnet_interface reverse[2]={ifs[1],ifs[0]};
    a_cnet_poll(&s,6000,reverse,2,1,&OPS);
    CHECK_EQI(opens,old_opens,"inventory order does not churn sockets");
    CHECK_EQI(joins,old_joins,"healthy membership is not rejoined");
    a_cnet_poll(&s,8000,0,0,0,&OPS);
    CHECK_EQI(s.joined_n,2,"failed enumeration preserves working memberships");
    CHECK(!s.enumeration_ok&&s.enumeration_errors==1,"enumeration failure observable");
    a_cnet_poll(&s,10000,ifs,A_CNET_MAX+1,1,&OPS);
    CHECK_EQI(s.joined_n,2,"oversized/incomplete snapshot cannot drop memberships");
    ifs[1].index=12;
    a_cnet_poll(&s,12000,ifs,2,1,&OPS);
    CHECK_EQI(s.joined_n,2,"same IP on a new interface generation rejoins");
    CHECK_EQI(s.desired[1].index,12,"new interface index retained");
    join_ok=0;a_cnet_poll(&s,14000,ifs+1,1,1,&OPS);
    CHECK_EQI(s.joined_n,0,"failed join never claims membership");
    CHECK_EQI(s.join_errors,1,"join error reported");
    old_opens=opens;join_ok=1;a_cnet_poll(&s,16000,ifs+1,1,1,&OPS);
    CHECK_EQI(s.joined_n,1,"failed join retried and recovered");
    CHECK_EQI(opens,old_opens,"join retry keeps unchanged socket");
    ifs[1].flags=4096;a_cnet_poll(&s,18000,ifs+1,1,1,&OPS);
    CHECK_EQI(s.n,0,"down interface removed");CHECK(s.fd<0,"no stale socket after interface down");
    ifs[1].flags=4097;bind_ok=0;a_cnet_poll(&s,20000,ifs+1,1,1,&OPS);
    CHECK(s.fd<0&&s.bind_errors==1,"bind failure is nonfatal and observable");
    bind_ok=1;a_cnet_poll(&s,22000,ifs+1,1,1,&OPS);
    CHECK_EQI(s.joined_n,1,"bind failure recovers without restart");

    a_cnet p;a_cnet_init(&p,0,"192.168.0.1");a_cnet_poll(&p,0,ifs,3,1,&OPS);
    CHECK_EQI(p.n,1,"explicit valid address pin joins only its interface");
    a_cnet_init(&p,0,"invalid");CHECK(!p.config_valid&&!p.enabled,"invalid pin fails closed rather than ANY");
    a_cnet_init(&p,"not-a-group",0);CHECK(!p.config_valid,"malformed group refused");
    a_cnet_init(&p,"192.168.0.1",0);CHECK(!p.config_valid,"unicast group refused");
    a_cnet_init(&p,"",0);CHECK(p.config_valid&&!p.enabled,"empty group explicitly disables mesh");
    a_cnet_init(&p,0,0);
    ifs[0]=nic(1,"127.0.0.1");ifs[1]=nic(2,"10.0.0.2");ifs[1].flags=1;
    a_cnet_poll(&p,0,ifs,2,1,&OPS);CHECK_EQI(p.n,0,"loopback and non-multicast links excluded");
    ifs[0]=nic(2,"10.0.0.3");ifs[1]=nic(2,"10.0.0.2");
    a_cnet_poll(&p,2000,ifs,2,1,&OPS);CHECK_EQI(p.n,1,"aliases cannot duplicate membership");
    CHECK_EQI(p.desired[0].addr,ifs[1].addr,"alias selection deterministic");
    au32 ip;
    const char *bad[]={"","1.2.3","1.2.3.4x","256.1.2.3","1..2.3","1.2.3.0000"," 1.2.3.4"};
    for(unsigned i=0;i<sizeof bad/sizeof bad[0];i++)CHECK(!a_cnet_ipv4(bad[i],&ip),"strict IPv4 parser");
    return atest_report();
}
