#define _POSIX_C_SOURCE 200809L
#include "ownship_telemetry.h"
#include "ascent_ring.h"
#include "frames.h"
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct { ownship_telemetry *telemetry; uint64_t now; } context;
static void sink(void *raw,const au8 *data,ausize n) {
    context *c=raw; ownship_telemetry_feed(c->telemetry,data,n,c->now);
}
int main(void) {
    char path[]="/tmp/ascent-ownship-ring-test-XXXXXX"; int fd=mkstemp(path); assert(fd>=0); close(fd);
    a_ring_writer writer; a_ring_reader reader; ownship_state state; ownship_telemetry t;
    assert(a_ring_writer_open(&writer,path,1));
    assert(ownship_init(&state,"fixture-unit",NULL,5000,100)); ownship_telemetry_init(&t,&state);
    assert(ownship_selection(&state,1,"first")); a_ring_reader_init(&reader,path); assert(a_ring_reader_attach(&reader));
    au8 f[128]; int n=mk_crsf_gps(f,0xC8,10000000,-20000000,0,0,1000,10);
    a_ring_write(&writer,f,(ausize)n); int restarted=0; context ctx={&t,110};
    a_ring_read(&reader,8192,&restarted,sink,&ctx); assert(state.has_fix && state.lat==1.0);
    /* Switch in progress: old link produces another frame before new attachment. */
    ownship_selection(&state,0,NULL); ownship_telemetry_reset(&t); a_ring_reader_detach(&reader);
    a_ring_write(&writer,f,(ausize)n);
    assert(ownship_selection(&state,1,"second")); assert(a_ring_reader_attach(&reader));
    ctx.now=120; a_ring_read(&reader,8192,&restarted,sink,&ctx);
    assert(!state.has_fix); /* attach starts at live head, never replays old bytes */
    n=mk_crsf_gps(f,0xC8,30000000,-40000000,0,0,1000,10);
    a_ring_write(&writer,f,(ausize)n); ctx.now=130;
    a_ring_read(&reader,8192,&restarted,sink,&ctx); assert(state.has_fix && state.lat==3.0);
    a_ring_reader_detach(&reader); a_ring_writer_close(&writer); unlink(path);
    return 0;
}
