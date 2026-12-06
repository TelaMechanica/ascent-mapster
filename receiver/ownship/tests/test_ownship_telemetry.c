#include "ownship_telemetry.h"
#include "frames.h"
#include <assert.h>
#include <string.h>

int main(void) {
    ownship_state s; ownship_telemetry t; au8 f[128], payload[32]={0};
    assert(ownship_init(&s,"unit-fixture",NULL,5000,100));
    ownship_telemetry_init(&t,&s);
    assert(ownship_selection(&s,1,"fixture-a"));
    int n=mk_crsf_gps(f,0xC8,10000000,-20000000,0,0,1000,10);
    ownship_telemetry_feed(&t,f,5,101); assert(!s.has_fix);
    ownship_telemetry_feed(&t,f+5,(size_t)n-5,102); assert(s.has_fix && s.lat==1.0 && s.lon==-2.0);
    ownship_telemetry_reset(&t); assert(!s.has_fix);
    /* CRC-invalid input cannot restore the old aircraft's position. */
    f[n-1]^=0xff; ownship_telemetry_feed(&t,f,n,103); assert(!s.has_fix);
    ownship_telemetry_reset(&t);
    /* GLOBAL_POSITION_INT at integer coordinates, with valid MAVLink CRC. */
    payload[4]=0x80; payload[5]=0x96; payload[6]=0x98; /* 10000000, little endian */
    payload[8]=0x00; payload[9]=0xd3; payload[10]=0xce; payload[11]=0xfe; /* -20000000 */
    n=mk_mav_v1(f,1,1,1,A_MSG_GLOBAL_POSITION_INT,payload,28);
    ownship_telemetry_feed(&t,f,n,104); assert(s.has_fix && s.lat==1.0 && s.lon==-2.0);
    return 0;
}
