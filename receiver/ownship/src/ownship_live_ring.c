#include "ownship_live_ring.h"
#define MAX_RING_CHUNK 8192u
#define MAX_POLL_GAP_MS 500u

typedef struct { ownship_telemetry *telemetry; uint64_t timestamp; int *restart; int saw_restart; } drain_context;
static void drain(void *raw,const au8 *data,ausize n) {
    drain_context *ctx=raw;
    if(*ctx->restart) { ownship_telemetry_reset(ctx->telemetry); *ctx->restart=0; ctx->saw_restart=1; }
    ownship_telemetry_feed(ctx->telemetry,data,n,ctx->timestamp);
}
void ownship_live_ring_init(ownship_live_ring *live,const char *path) {
    a_ring_reader_init(&live->reader,path); live->previous_poll_ms=0;
}
void ownship_live_ring_detach(ownship_live_ring *live) {
    a_ring_reader_detach(&live->reader); live->previous_poll_ms=0;
}
void ownship_live_ring_poll(ownship_live_ring *live,ownship_telemetry *telemetry,uint64_t now) {
    a_ring_reader *reader=&live->reader;
    if(!reader->ok) {
        if(a_ring_reader_attach(reader)) live->previous_poll_ms=now;
        return; /* attach skips every byte written before this observation */
    }
    if(now<live->previous_poll_ms || now-live->previous_poll_ms>MAX_POLL_GAP_MS ||
       now-live->previous_poll_ms>=telemetry->state->stale_ms) {
        ownship_telemetry_reset(telemetry); ownship_live_ring_detach(live); return;
    }
    au64 captured_head=__atomic_load_n(&reader->hdr->wpos,__ATOMIC_ACQUIRE);
    int restarted=0; drain_context ctx={telemetry,live->previous_poll_ms,&restarted,0};
    ausize n=a_ring_read(reader,MAX_RING_CHUNK,&restarted,drain,&ctx);
    /* No unread earlier bytes may survive: their arrival time is unknown. */
    if(restarted || ctx.saw_restart || n>=MAX_RING_CHUNK || !reader->ok || reader->rpos<captured_head) {
        ownship_telemetry_reset(telemetry); ownship_live_ring_detach(live); return;
    }
    live->previous_poll_ms=now;
}
