#define _POSIX_C_SOURCE 200809L
#include "ownship_live_ring.h"
#include "frames.h"
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>

int main(void) {
    char path[]="/tmp/ownship-live-ring-XXXXXX"; int fd=mkstemp(path); assert(fd>=0); close(fd);
    a_ring_writer writer; ownship_live_ring live; ownship_state state; ownship_telemetry telemetry;
    assert(a_ring_writer_open(&writer,path,1));
    assert(ownship_init(&state,"fixture-unit",NULL,1000,100));
    assert(ownship_selection_at(&state,1,"selection-one",100));
    ownship_telemetry_init(&telemetry,&state); ownship_live_ring_init(&live,path);
    ownship_live_ring_poll(&live,&telemetry,100); /* attaches at current head */
    au8 frame[128]; int n=mk_crsf_gps(frame,0xC8,10000000,-20000000,0,0,1000,10);
    a_ring_write(&writer,frame,(ausize)n); ownship_live_ring_poll(&live,&telemetry,200);
    assert(state.has_fix && state.last_fix_ms==100); /* conservative receipt time */
    /* Writer stops after adding a frame. A reader pause must discard that frame. */
    a_ring_write(&writer,frame,(ausize)n); ownship_live_ring_poll(&live,&telemetry,2000);
    assert(!state.has_fix && !live.reader.ok && state.last_fix_ms==100);
    ownship_live_ring_poll(&live,&telemetry,2100); ownship_live_ring_poll(&live,&telemetry,2200);
    assert(!state.has_fix && state.last_fix_ms==100);
    a_ring_write(&writer,frame,(ausize)n); ownship_live_ring_poll(&live,&telemetry,2300);
    assert(state.has_fix && state.last_fix_ms==2200);
    ownship_live_ring_detach(&live); a_ring_writer_close(&writer); unlink(path);
    return 0;
}
