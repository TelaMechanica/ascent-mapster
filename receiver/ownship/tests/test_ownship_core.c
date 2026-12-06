#include "ownship_core.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    ownship_state s; char out[1024]; const time_t t=1767225600;
    assert(ownship_init(&s,"unit-fixture",NULL,5000,100));
    assert(!ownship_cot(&s,100,t,out,sizeof out));
    assert(ownship_selection(&s,1,"fixture-a"));
    assert(!ownship_clock_plausible(t-1));
    assert(!ownship_cot(&s,100,t-1,out,sizeof out));
    assert(ownship_cot(&s,100,t,out,sizeof out)>0);
    assert(strstr(out,"lat=\"0.0000000\" lon=\"0.0000000\""));
    assert(strstr(out,"NO FIX - 0,0 placeholder"));
    assert(strstr(out,"type=\"a-f-A-M-H-Q\""));
    assert(!ownship_position(&s,NAN,1,101));
    assert(!ownship_position(&s,0,0,101));
    assert(ownship_position(&s,1.25,-2.5,200));
    assert(ownship_cot(&s,201,t,out,sizeof out)>0);
    assert(strstr(out,"lat=\"1.2500000\" lon=\"-2.5000000\""));
    assert(ownship_selection(&s,1,"fixture-b"));
    assert(ownship_cot(&s,202,t,out,sizeof out)>0 && strstr(out,"NO FIX"));
    assert(ownship_selection(&s,0,NULL));
    assert(ownship_cot(&s,203,t,out,sizeof out)==0);
    assert(ownship_selection(&s,1,"fixture-b"));
    assert(ownship_cot(&s,5200,t,out,sizeof out)==0);
    assert(ownship_position(&s,3,4,5201));
    assert(ownship_cot(&s,5202,t,out,4)==-1);
    assert(ownship_selection(&s,1,"0000000000000001-0000000000000002-fixture"));
    assert(ownship_position(&s,3,4,5203));
    /* Even a transition back to the same aircraft invalidates old telemetry. */
    assert(ownship_selection(&s,1,"0000000000000001-0000000000000003-fixture"));
    assert(!s.has_fix);
    /* Startup can wait longer than the timeout for its first safe selection. */
    assert(ownship_init(&s,"unit-fixture",NULL,5000,100));
    assert(ownship_selection_at(&s,1,"first-generation",10000));
    assert(ownship_cot(&s,10001,t,out,sizeof out)>0 && strstr(out,"NO FIX"));
    assert(ownship_selection_at(&s,0,NULL,11000));
    assert(ownship_selection_at(&s,1,"first-generation",14999));
    assert(ownship_cot(&s,15000,t,out,sizeof out)==0); /* reconnect doesn't extend grace */
    assert(ownship_selection_at(&s,1,"second-generation",16000));
    assert(ownship_cot(&s,16001,t,out,sizeof out)>0 && strstr(out,"NO FIX"));
    assert(!ownship_init(&s,"unit<fixture>",NULL,5000,100));
    puts("ownship core tests passed");
    return 0;
}
