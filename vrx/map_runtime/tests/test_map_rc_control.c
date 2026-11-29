/* Real parser -> receiver controller -> existing tile zoom mutation. No host. */
#include <netinet/in.h>
#include <dlfcn.h>
#define A_MAP_RC_CONFIG_PATH "/tmp/ascent_map_rc_control_fixture.conf"
#define main a_engine_main
#define _start a_engine_entry
#include "../src/ascent_map_engine.c"
#undef main
#undef _start
#include "atest.h"
#include "frames.h"
static unsigned selected_channel=12;
static void config(unsigned revision,unsigned enabled,unsigned protocol) {
    a_mrc_config c={{1,1,1,1,12,1,1,0,30,500,3,0,0,172,600,12,601,1300,15,1301,1811,18}};
    c.v[1]=revision;c.v[2]=enabled;c.v[3]=protocol;c.v[4]=selected_channel;
    FILE *f=fopen(A_MAP_RC_CONFIG_PATH,"w");
    for(unsigned i=0;i<A_MRC_FIELDS;i++) fprintf(f,"%s%u",i?" ":"",c.v[i]);
    fclose(f);
}
static void step_poll(void) { NOW+=1000;aircraft_zoom_poll(); }
static void crsf(int channel,int value) {
    au16 ch[16];au8 f[64];for(int j=0;j<16;j++)ch[j]=992;ch[channel-1]=(au16)value;
    int n=mk_crsf_rc(f,0xc8,ch); a_aircraft_rc_feed(&AIR_RC,f,n,NOW+1000);step_poll();
}
static void mav(int message,int value,int system,int port) {
    au8 f[256],pl[64];memset(pl,0,sizeof pl);
    int count=message==65?18:8;
    for(int j=0;j<count;j++){int v=j==11?value:1500;pl[4+2*j]=(au8)v;pl[5+2*j]=(au8)(v>>8);}
    pl[message==65?40:20]=(au8)(message==65?18:port);
    int n=mk_mav_v2(f,1,(au8)system,1,(au32)message,pl,message==65?42:22,0);
    a_aircraft_rc_feed(&AIR_RC,f,n,NOW+1000);step_poll();
}
int main(void) {
    SUITE("Receiver-owned Mapster RC zoom CH12");
    NOW=10000;a_aircraft_rc_reset(&AIR_RC);a_mrc_reset(&MRC,0);
    memset(&TILES,0,sizeof TILES);TILES.zmin=12;TILES.zmax=18;TILES.zmask=(1u<<12)|(1u<<15)|(1u<<18);
    config(1,1,1);
    crsf(12,172);CHECK_EQI(MRC.raw,172,"CH12 low exact ticks");CHECK_EQI(TILES.req_zoom,12,"low requests12");
    crsf(12,992);CHECK_EQI(TILES.req_zoom,15,"center requests15");
    crsf(12,1811);CHECK_EQI(TILES.req_zoom,18,"high requests18");
    crsf(7,172);CHECK_EQI(MRC.raw,992,"CH7 cannot substitute for CH12");CHECK_EQI(TILES.req_zoom,15,"selected CH12 center wins");
    NOW+=2001;aircraft_zoom_poll();CHECK_EQI(MRC.state,2,"stale explicit");
    crsf(12,992);CHECK_EQI(MRC.last_zoom,15,"same value resumes after stale");
    a_aircraft_rc_reset(&AIR_RC);step_poll();
    CHECK_EQI(MRC.state,1,"new stream waits for fresh input");
    CHECK_EQI(TILES.req_zoom,15,"new stream without input preserves zoom");
    crsf(12,172);CHECK_EQI(MRC.state,6,"new stream resumes watching headlessly");
    CHECK_EQI(TILES.req_zoom,12,"fresh input controls zoom without reapply");
    CHECK_EQI(MRC.revision,1,"saved binding revision unchanged after reconnect");
    /* A new process reads persisted enabled configuration without ASCENT. */
    a_mrc_reset(&MRC,0);crsf(12,1811);CHECK_EQI(TILES.req_zoom,18,"headless saved enabled resumes");
    config(3,0,1);crsf(12,172);CHECK_EQI(MRC.state,0,"saved disabled remains off");CHECK_EQI(TILES.req_zoom,18,"off does not mutate");
    config(4,1,2);mav(65,1000,1,0);CHECK_EQI(MRC.raw,1000,"MAV raw microseconds");CHECK_EQI(MRC.value,172,"MAV normalized low");CHECK_EQI(TILES.req_zoom,12,"MAV low");
    mav(65,1500,1,0);CHECK_EQI(MRC.value,992,"MAV normalized center");CHECK_EQI(TILES.req_zoom,15,"MAV center");
    mav(65,2000,1,0);CHECK_EQI(TILES.req_zoom,18,"MAV high");
    a_aircraft_rc_reset(&AIR_RC);
    mav(65,1000,42,0);CHECK_EQI(MRC.state,4,"foreign sender explicit");
    CHECK_EQI(TILES.req_zoom,18,"new epoch does not bypass sender identity");
    mav(65,1000,1,0);CHECK_EQI(TILES.req_zoom,12,"configured MAV sender resumes headlessly");
    mav(35,1000,1,0);CHECK_EQI(MRC.state,3,"RAW35 cannot invent CH12 from8 channels");
    config(5,1,1);step_poll();CHECK(MRC.state!=6,"MAV cannot substitute for absent/stale CRSF");
    FILE *bad=fopen(A_MAP_RC_CONFIG_PATH,"w");fputs("1 2 broken",bad);fclose(bad);step_poll();CHECK_EQI(MRC.state,8,"invalid config never executes");
    /* Every user-selectable channel, not a CH12 special case. */
    for(int channel=1;channel<=16;channel++) {
        selected_channel=(unsigned)channel;config(10+(unsigned)channel,1,1);
        crsf(channel,172);CHECK_EQI(TILES.req_zoom,12,"selected channel low");
        crsf(channel,992);CHECK_EQI(TILES.req_zoom,15,"selected channel center");
        crsf(channel,1811);CHECK_EQI(TILES.req_zoom,18,"selected channel high");
    }
    unlink(A_MAP_RC_CONFIG_PATH);
    return atest_report();
}
