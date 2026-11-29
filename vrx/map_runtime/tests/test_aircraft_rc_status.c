/* Exercise the production status publisher, not a reconstructed JSON model. */
#include <netinet/in.h>
#include <dlfcn.h>
#define MAPSTATUS_PATH "/tmp/ascent_aircraft_rc_unit_status"
#define main a_engine_main
#define _start a_engine_entry
#include "../src/ascent_map_engine.c"
#undef main
#undef _start
#include "atest.h"
#include "frames.h"
int main(void) {
    SUITE("Aircraft RC atomic engine status");
    NOW=a_now_ms();a_aircraft_rc_reset(&AIR_RC);
    au8 f[256];au16 ch[16];for(int j=0;j<16;j++)ch[j]=(au16)(172+j*100);
    int n=mk_crsf_rc(f,0xc8,ch);aircraft_rc_sink(0,f,n);
    map_status_publish();
    int fd=open(MAPSTATUS_PATH,O_RDONLY);char doc[4096];
    assize count=read(fd,doc,sizeof doc-1);close(fd);
    CHECK(count>0,"production publisher writes coherent document");
    if(count>0){doc[count]=0;
      CHECK(strstr(doc,"rc_crsf_ch7=772\n")!=0,"CH7 key and ticks exact");
      CHECK(strstr(doc,"rc_crsf_ch16=1672\n")!=0,"last CRSF field complete");
      CHECK(strstr(doc,"rc_mav_ch18=0\n")!=0,"all MAV fields fit publish bound");
      CHECK(strstr(doc,"published_ms=")!=0,"publication monotonic time carried");
      CHECK(strstr(doc,"publisher_pid=")!=0,"publisher identity carried");
    }
    fd=open(MAPSTATUS_PATH ".new",O_RDONLY);CHECK(fd<0,"atomic temporary renamed away");if(fd>=0)close(fd);
    a_aircraft_rc_reset(&AIR_RC);NOW+=201;map_status_publish();
    fd=open(MAPSTATUS_PATH,O_RDONLY);count=read(fd,doc,sizeof doc-1);close(fd);
    if(count>0){doc[count]=0;CHECK(strstr(doc,"rc_crsf_seen=0\n")!=0,"restart invalidates published input");}
    unlink(MAPSTATUS_PATH);
    return atest_report();
}
