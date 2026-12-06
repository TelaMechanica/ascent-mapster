#include "ownship_config.h"
#include <assert.h>
#include <string.h>
int main(void) {
    ownship_config c;
    const char *good="version=1\nenabled=1\nserial=fixture-unit\ncallsign=Player One\nstale_seconds=30\nring=tx\n";
    assert(ownship_parse_config(good,strlen(good),&c));
    assert(c.enabled && c.stale_ms==30000 && !c.ring_rx && !strcmp(c.callsign,"Player One"));
    const char *dup="version=1\nenabled=1\nenabled=0\nserial=fixture-unit\ncallsign=x\nstale_seconds=30\nring=tx\n";
    assert(!ownship_parse_config(dup,strlen(dup),&c));
    const char *bad="version=1\nenabled=1\nserial=fixture-unit\ncallsign=<bad>\nstale_seconds=30\nring=tx\n";
    assert(!ownship_parse_config(bad,strlen(bad),&c));
    return 0;
}
