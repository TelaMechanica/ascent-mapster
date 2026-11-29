/* Receiver-owned aircraft zoom policy. Pure bounded model shared by engine and
 * named configuration endpoint; no transport, UART, threads or persistence. */
#ifndef ASCENT_MAP_RC_CONTROL_H
#define ASCENT_MAP_RC_CONTROL_H
#define A_MRC_BANDS 8
#define A_MRC_FIELDS (13 + 3*A_MRC_BANDS)
typedef struct { unsigned v[A_MRC_FIELDS]; } a_mrc_config;
/* schema,revision,enabled,protocol(1 CRSF/2 MAV),channel,sys,comp,port,
 * hysteresis,interval_ms,band_count,zoom_min,zoom_max,(lo,hi,zoom)*8 */
static inline int a_mrc_valid(const a_mrc_config *c) {
    const unsigned *v=c->v;
    if(v[0]!=1 || !v[1] || v[1]>2147483647u || v[2]>1 || v[3]<1 || v[3]>2 ||
       v[4]<1 || v[4]>16 || !v[5] || v[5]>255 || !v[6] || v[6]>255 || v[7]>255 ||
       v[8]>2047 || v[9]>60000 || v[10]>A_MRC_BANDS || v[11]>22 || v[12]>22 || v[11]>v[12]) return 0;
    for(unsigned i=0;i<v[10];i++) {
        const unsigned *b=v+13+3*i;
        if(b[0]>b[1] || b[1]>2047 || b[2]>22) return 0;
    }
    return 1;
}
static inline int a_mrc_parse(a_mrc_config *c,const char *s) {
    unsigned i=0;
    while(*s) {
        while(*s==' ' || *s=='\n' || *s=='\r') s++;
        if(!*s) break;
        if(i>=A_MRC_FIELDS || *s<'0' || *s>'9') return 0;
        unsigned n=0;
        while(*s>='0' && *s<='9') { unsigned d=(unsigned)(*s++-'0'); if(n>(2147483647u-d)/10u) return 0; n=n*10+d; }
        if(*s && *s!=' ' && *s!='\n' && *s!='\r') return 0;
        c->v[i++]=n;
    }
    return i==A_MRC_FIELDS && a_mrc_valid(c);
}
typedef struct {
    unsigned revision;
    unsigned long long epoch,at;
    int last_value,last_zoom,raw,value,decision,state;
} a_mrc_control;
/* states: 0 off,1 waiting,2 stale,3 channel absent,4 sender mismatch,
 * 5 reserved (older engines required reapply),6 watching,7 no map,8 invalid config. */
static inline void a_mrc_reset(a_mrc_control *s,unsigned revision) {
    s->revision=revision; s->epoch=s->at=0;
    s->last_value=s->last_zoom=s->raw=s->value=s->decision=-1; s->state=0;
}
static inline int a_mrc_zoom(const a_mrc_config *c,int value) {
    unsigned v=(unsigned)(value<172?172:value>1811?1811:value);
    if(c->v[10]) {
        for(unsigned i=0;i<c->v[10];i++) { const unsigned *b=c->v+13+3*i; if(v>=b[0] && v<=b[1]) return (int)b[2]; }
        return -1;
    }
    /* Python round-to-even parity for the existing range mapping. */
    unsigned n=(v-172)*(c->v[12]-c->v[11]),q=n/1639,r=n%1639;
    if(2*r>1639 || (2*r==1639 && (q&1))) q++;
    return (int)(c->v[11]+q);
}
/* Returns a proposal. Commit only after the engine accepts a map request. */
static inline int a_mrc_step(a_mrc_control *s,const a_mrc_config *c,
    unsigned long long epoch,unsigned long long now,int input_state,int raw,int value,int map_ready) {
    /* A new stream invalidates prior decisions. Resume the saved binding only
     * when the parser supplies fresh input that matches its source and channel. */
    if(s->revision!=c->v[1] || s->epoch!=epoch) {
        a_mrc_reset(s,c->v[1]);
        s->epoch=epoch;
    }
    s->raw=raw; s->value=value; s->decision=-1;
    if(!c->v[2]) { s->state=0; return -1; }
    if(input_state) { s->state=input_state; s->last_value=s->last_zoom=-1; s->at=0; return -1; }
    s->decision=a_mrc_zoom(c,value);
    if(!map_ready) { s->state=7; return -1; }
    s->state=6;
    int delta=value-s->last_value; if(delta<0) delta=-delta;
    if((s->last_zoom>=0 && delta<(int)c->v[8]) || s->decision<0) return -1;
    if(s->decision==s->last_zoom) { s->last_value=value; return -1; }
    if(s->at && now-s->at<c->v[9]) return -1;
    return s->decision;
}
static inline void a_mrc_commit(a_mrc_control *s,int z,unsigned long long now) { s->last_zoom=z; s->last_value=s->value; s->at=now; }
#endif
