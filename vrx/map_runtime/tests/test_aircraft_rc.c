#include "atest.h"
#include "frames.h"
#include "../src/ascent_aircraft_rc.h"
int main(void) {
    SUITE("Aircraft RC RX mirror observation");
    a_aircraft_rc s; memset(&s,0,sizeof s); a_aircraft_rc_reset(&s);
    au8 f[256], pl[64]; au16 ch[16]; for(int j=0;j<16;j++)ch[j]=(au16)(172+j*100);
    int n=mk_crsf_gps(f,0xc8,380000000,1280000000,0,0,1000,8);
    a_aircraft_rc_feed(&s,f,n,10); CHECK_EQI(s.crsf_seen,0,"GPS does not create RC");
    n=mk_crsf_rc(f,0xc8,ch); a_aircraft_rc_feed(&s,f,7,20);
    CHECK_EQI(s.crsf_seen,0,"partial RC not current");
    a_aircraft_rc_feed(&s,f+7,n-7,21);
    CHECK_EQI(s.crsf_seen,1,"CRSF packed channels observed");
    CHECK_EQI(s.crsf.rc.ch[6],772,"CH7 keeps CRSF units");
    CHECK_EQI(s.crsf_at,21,"channel acceptance timestamps frame");
    memset(pl,0,sizeof pl); for(int j=0;j<18;j++){pl[4+j*2]=0xdc;pl[5+j*2]=5;}
    pl[40]=18;
    n=mk_mav_v2(f,1,42,7,A_MSG_RC_CHANNELS,pl,42,0);
    a_aircraft_rc_feed(&s,f,n,30);
    CHECK_EQI(s.mav_seen,1,"MAV RC65 observed"); CHECK_EQI(s.mav.rc_count,18,"18 channels");
    CHECK_EQI(s.mav.rc[6],1500,"MAV microseconds retained");
    CHECK_EQI(s.mav.rc_sysid,42,"system retained"); CHECK_EQI(s.mav.rc_compid,7,"component retained");
    CHECK_EQI(s.mav.rc_port,0,"RC65 explicit port0");
    au64 updates=s.mav.rc_updates; f[n-1]^=1; a_aircraft_rc_feed(&s,f,n,35);
    CHECK_EQI(s.mav.rc_updates,updates,"bad CRC does not refresh RC");
    memset(pl,0,sizeof pl);pl[4]=0xff;pl[5]=0xff;pl[20]=2;
    n=mk_mav_v1(f,2,43,8,A_MSG_RC_CHANNELS_RAW,pl,22);
    a_aircraft_rc_feed(&s,f,n,40);
    CHECK_EQI(s.mav.rc_count,8,"RAW35 does not fabricate16 channels");
    CHECK_EQI(s.mav.rc_port,2,"RAW35 port distinct"); CHECK_EQI(s.mav.rc[0],65535,"unavailable sentinel retained");
    CHECK_EQI(s.mav.rc_sysid,43,"latest sender distinct not merged");
    au64 epoch=s.epoch; a_aircraft_rc_reset(&s);
    CHECK_EQI(s.crsf_seen,0,"restart invalidates CRSF");CHECK_EQI(s.mav_seen,0,"restart invalidates MAV");
    CHECK_EQI(s.epoch,epoch+1,"source epoch changes");
    CHECK_EQI(a_mav_crc_extra(A_MSG_RC_CHANNELS,pl),1,"RC65 CRC known");CHECK_EQI(pl[0],118,"official RC65 CRC118");
    a_mav_crc_extra(A_MSG_RC_CHANNELS_RAW,pl);CHECK_EQI(pl[0],244,"official RAW35 CRC244");
    return atest_report();
}
