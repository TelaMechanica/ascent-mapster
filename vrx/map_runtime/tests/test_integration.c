/* test_integration.c — end-to-end pipeline on the PRODUCTION modules.
 *
 * Drives the same chain the engine runs, minus Qt and SQLite (which need the
 * VRX's own libraries and a map file):
 *
 *   UART mirror ring  ->  CRSF parser  ->  vehicle state
 *   UDP datagram      ->  MAVLink      ->  object store (mission partition)
 *   UDP datagram      ->  CoT          ->  object store (external partition)
 *                                       ->  renderer -> frame producer
 *                                       ->  frame consumer -> blit
 *
 * The point is to catch defects that only appear when the modules are wired
 * together - the class the previous review found - rather than per-module.
 */
#include "atest.h"
#include "frames.h"
#include "../src/ascent_cot.h"
#include "../src/ascent_objects.h"
#include "../src/ascent_render.h"
#include "../src/ascent_ring.h"
#include "../src/ascent_frame.h"
#include "../src/ascent_sys.h"

static a_objstore OBJ;
static a_crsf_parser CRSF;
static a_mav_parser  MAV;
static a_cot_stats   COTST;
static au64 NOW = 100000;
static double VLAT, VLON; static au16 VCRS; static int VVALID;

static void mav_pos(void *u,double la,double lo,au16 c,int cv,au8 s,au8 f,au32 m)
{ (void)u;(void)s;(void)f;(void)m; VLAT=la; VLON=lo; if(cv) VCRS=c; VVALID=1; }
static void mav_cnt(void *u,au16 n,au8 mt){ (void)u; if(!mt) a_obj_mission_begin(&OBJ,n,NOW); }
static void mav_clr(void *u,au8 mt){ (void)u; if(!mt) a_obj_mission_clear(&OBJ); }
static void mav_itm(void *u,au16 s,au16 c,au8 f,au8 mt,double la,double lo,float al)
{ (void)u;(void)mt; a_obj_mission_item(&OBJ,s,c,f,la,lo,al,NOW); }
static const a_mav_sink MSINK={mav_pos,mav_cnt,mav_clr,mav_itm,0};

static void cot_obj(void *u,const char*uid,ausize ul,const char*t,const char*cs,
                    double la,double lo,au64 ttl)
{ (void)u; a_obj_ext_update(&OBJ,uid,ul,t,cs,la,lo,ttl,NOW); }
static void cot_rm(void *u,const char*uid,ausize ul){ (void)u; a_obj_ext_remove(&OBJ,uid,ul); }
static const a_cot_sink CSINK={ .object=cot_obj, .remove=cot_rm, .user=0 };

static void ring_to_crsf(void *u,const au8*p,ausize n){ (void)u; a_crsf_feed(&CRSF,p,n); }

static au32 live_kind(int k){ au32 n=0; for(au32 i=0;i<a_obj_count(&OBJ);i++){
    const a_object*o=a_obj_at(&OBJ,i); if(o&&o->kind==k) n++; } return n; }

static char RPATH[256], FPATH[256];
static au8 F[4096], PL[64];

int main(void)
{
    snprintf(RPATH,sizeof RPATH,"/tmp/ascent_int_ring_%d.bin",(int)getpid());
    snprintf(FPATH,sizeof FPATH,"/tmp/ascent_int_frame_%d.bin",(int)getpid());
    a_crsf_init(&CRSF); a_mav_init(&MAV); a_obj_init(&OBJ);

    SUITE("Integration: UART mirror -> CRSF -> vehicle state");
    unlink(RPATH);
    a_ring_writer W; a_ring_reader R;
    CHECK(a_ring_writer_open(&W,RPATH,0),"tap side attaches to the ring");
    a_ring_reader_init(&R,RPATH);
    CHECK(a_ring_reader_attach(&R),"engine side attaches to the ring");
    {
        /* the tap mirrors whole write() bursts; frames straddle them */
        int total = 0;
        au8 stream[512];
        int n1 = mk_crsf_gps(stream, 0xC8, 380340000, 1285390000, 250, 9000, 1100, 11);
        int n2 = mk_crsf_other(stream+n1, 0xC8, 0x14, 10);
        int n3 = mk_crsf_gps(stream+n1+n2, 0xC8, 380350000, 1285400000, 260, 13500, 1100, 11);
        total = n1+n2+n3;
        /* split into awkward burst sizes, as a real UART write pattern would */
        int off = 0, sizes[] = {3, 11, 1, 20, 7, 40};
        for (int i = 0; off < total; i++) {
            int c = sizes[i % 6]; if (off + c > total) c = total - off;
            a_ring_write(&W, stream + off, (ausize)c);
            off += c;
            int rs = 0; a_ring_read(&R, 1<<16, &rs, ring_to_crsf, 0);
        }
        CHECK_EQI(CRSF.gps_updates, 2, "two GPS fixes reassembled across mirror bursts");
        CHECK_NEAR(CRSF.gps.lat, 38.0350000, 1e-7, "latest fix latitude");
        CHECK_EQI(CRSF.gps.course_cd, 13500, "latest fix course");
        CHECK_EQI(CRSF.frames_crc_ok, 3, "the non-GPS frame was validated too");
    }
    {
        /* tap restart mid-stream must not splice two streams together */
        au8 half[32];
        int n = mk_crsf_gps(half, 0xC8, 380360000, 1285410000, 0, 0, 1000, 9);
        a_ring_write(&W, half, 9);                 /* half a frame */
        int rs=0; a_ring_read(&R,1<<16,&rs,ring_to_crsf,0);
        a_ring_writer W2;
        CHECK(a_ring_writer_open(&W2,RPATH,0),"tap restarts (new epoch)");
        rs = 0; a_ring_read(&R,1<<16,&rs,ring_to_crsf,0);
        CHECK_EQI(rs,1,"engine is told to resync its byte-stream parser");
        a_crsf_resync(&CRSF);
        au64 before = CRSF.gps_updates;
        a_ring_write(&W2, half, (ausize)n);
        rs=0; a_ring_read(&R,1<<16,&rs,ring_to_crsf,0);
        CHECK_EQI(CRSF.gps_updates, before+1, "the post-restart frame decodes cleanly");
        a_ring_writer_close(&W2);
    }
    a_ring_writer_close(&W); a_ring_reader_detach(&R); unlink(RPATH);

    SUITE("Integration: MAVLink mission -> object store");
    {
        int t = 0;
        au8 mc[5]={0}; mc[0]=4; mc[2]=1; mc[3]=1;
        t += mk_mav_v2(F+t,0,1,1,A_MSG_MISSION_COUNT,mc,mav_trim(mc,5),0);
        for (int i=0;i<4;i++){
            mk_mission_item_int(PL,(au16)i,16,3,380400000+i*3000,1285400000,50.f,0,(au8)(i<3),0);
            t += mk_mav_v2(F+t,(au8)(1+i),1,1,A_MSG_MISSION_ITEM_INT,PL,mav_trim(PL,38),0);
        }
        a_mav_feed(&MAV,F,(ausize)t,&MSINK);
        a_obj_mission_tick(&OBJ,NOW);
        CHECK_EQI(live_kind(A_KIND_MISSION),4,"four mission items landed (all trimmed by the sender)");
        CHECK_EQI(MAV.crc_fail,0,"no CRC failures");
        CHECK_EQI(OBJ.mission_commits,1,"the mission was committed atomically at its announced count");
    }

    SUITE("Integration: CoT -> object store, alongside the mission");
    {
        const char *x =
          "<event version=\"2.0\" uid=\"ALPHA-2\" type=\"a-h-G-U-C\" "
          "time=\"2026-09-15T10:00:00Z\" stale=\"2026-09-15T10:00:30Z\">"
          "<point lat=\"38.0345\" lon=\"128.5395\"/>"
          "<detail><contact callsign=\"ALPHA-2\"/></detail></event>";
        a_cot_parse(x,strlen(x),&CSINK,&COTST);
        CHECK_EQI(live_kind(A_KIND_EXTERNAL),1,"CoT object stored");
        CHECK_EQI(live_kind(A_KIND_MISSION),4,"the mission is untouched by CoT traffic");
        const a_object *o=0;
        for(au32 i=0;i<a_obj_count(&OBJ);i++){const a_object*q=a_obj_at(&OBJ,i);
            if(q&&q->kind==A_KIND_EXTERNAL) o=q;}
        CHECK(o && o->affil==A_AFF_HOSTILE,"classified hostile");
        CHECK(o && strcmp(o->label,"ALPHA-2")==0,"callsign used as the label");
        CHECK(o && o->expires_ms==NOW+30000,"30 s TTL taken from (stale - time)");
    }
    {
        /* the same identity moving must move the SAME object - the behaviour
         * observed on the VRX, re-proven through the whole chain */
        const char *x2 =
          "<event uid=\"ALPHA-2\" type=\"a-h-G-U-C\" time=\"2026-09-15T10:00:10Z\" "
          "stale=\"2026-09-15T10:00:40Z\"><point lat=\"38.0400\" lon=\"128.5300\"/>"
          "<detail><contact callsign=\"ALPHA-2\"/></detail></event>";
        NOW += 10000;
        a_cot_parse(x2,strlen(x2),&CSINK,&COTST);
        CHECK_EQI(live_kind(A_KIND_EXTERNAL),1,"still ONE object after the update");
        const a_object *o=0;
        for(au32 i=0;i<a_obj_count(&OBJ);i++){const a_object*q=a_obj_at(&OBJ,i);
            if(q&&q->kind==A_KIND_EXTERNAL) o=q;}
        CHECK(o && o->lat>38.039 && o->lon<128.531,"it moved north and west");
    }
    {
        /* and now it goes stale */
        NOW += 40000;
        a_obj_expire(&OBJ,NOW);
        CHECK_EQI(live_kind(A_KIND_EXTERNAL),0,"the stale contact is dropped");
        CHECK_EQI(live_kind(A_KIND_MISSION),4,"mission items do not expire");
    }

    SUITE("Integration: render -> publish -> consume");
    unlink(FPATH);
    {
        a_frame_producer P; a_frame_consumer C;
        CHECK(a_frame_producer_open(&P,FPATH,0),"producer publishes");
        a_frame_consumer_init(&C,FPATH);
        CHECK(a_frame_consumer_attach(&C),"consumer attaches");

        /* restore a couple of objects to draw */
        a_obj_ext_update(&OBJ,"BRAVO",5,"a-f-G-U-C","BRAVO",38.0341,128.5391,0,NOW);
        a_obj_ext_update(&OBJ,"POI-1",5,"b-m-p-s-p-i","POI-1",38.0339,128.5389,0,NOW);

        au32 *dst = malloc((size_t)A_FRAME_BUF_BYTES);
        int ok = 1;
        for (int f = 0; f < 200; f++) {
            au32 *buf = a_frame_producer_begin(&P);
            a_canvas cv = { buf, A_FRAME_W, A_FRAME_H };
            a_fill(&cv, 0xFF202020);
            for (au32 i = 0; i < a_obj_count(&OBJ); i++) {
                const a_object *o = a_obj_at(&OBJ,i);
                if (!o) continue;
                int x = 300 + (int)((o->lon - 128.539) * 500000.0);
                int y = 170 - (int)((o->lat - 38.034) * 500000.0);
                if (o->kind == A_KIND_EXTERNAL) a_draw_symbol(&cv,x,y,o->affil,o->dim);
                else a_circle(&cv,x,y,10,3,0xFFFFFF00);
                a_text(&cv,x+18,y-8,o->label[0]?o->label:o->uid,22,2,0xFFFFFFFF,0xFF000000);
            }
            int dx,dy; a_heading_vector(VCRS,38.034,48,&dx,&dy);
            a_line(&cv,300,170,300+dx,170+dy,8,0xFFFF3030);
            a_frame_producer_publish(&P, a_now_ms());
            if (a_frame_consumer_take(&C,dst,(ausize)A_FRAME_BUF_BYTES) != A_FRAME_TAKE_OK) ok = 0;
        }
        CHECK(ok,"200 render/publish/consume round trips all succeeded");
        CHECK_EQI(C.torn_giveups,0,"no torn frame");
        CHECK_EQI(C.frames_taken,200,"every frame observed exactly once");
        free(dst);
        a_frame_consumer_detach(&C); a_frame_producer_close(&P);
    }
    unlink(FPATH);

    SUITE("Integration: hostile traffic cannot corrupt the picture");
    {
        a_obj_init(&OBJ); a_mav_init(&MAV);
        /* baseline: one real mission item and one real contact */
        mk_mission_item_int(PL,0,16,3,380400000,1285400000,50.f,0,1,0);
        int n = mk_mav_v2(F,0,1,1,A_MSG_MISSION_ITEM_INT,PL,38,0);
        a_mav_feed(&MAV,F,(ausize)n,&MSINK);
        const char *x = "<event uid=\"REAL\" type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/></event>";
        a_cot_parse(x,strlen(x),&CSINK,&COTST);
        au32 m0 = live_kind(A_KIND_MISSION), e0 = live_kind(A_KIND_EXTERNAL);
        CHECK(m0==1 && e0==1,"baseline: 1 mission item, 1 contact");

        /* 64 KB of MAVLink-shaped garbage with no valid CRC */
        static au8 junk[65536]; au64 s=99;
        for (unsigned i=0;i<sizeof junk;i++){ s=s*6364136223846793005ull+1;
            junk[i]=(au8)((i%7==0)?((s&1)?0xFD:0xFE):(s>>33)); }
        a_mav_feed(&MAV,junk,sizeof junk,&MSINK);
        CHECK_EQI(live_kind(A_KIND_MISSION),m0,"forged MAVLink added no waypoint");

        /* CoT with a hijack attempt in the uid */
        const char *h = "<event uid='lat=\"1.0\" lon=\"1.0\" Z' type=\"a-h-G\">"
                        "<point lat=\"38.0400\" lon=\"128.5400\"/></event>";
        a_cot_parse(h,strlen(h),&CSINK,&COTST);
        const a_object *o=0;
        for(au32 i=0;i<a_obj_count(&OBJ);i++){const a_object*q=a_obj_at(&OBJ,i);
            if(q&&q->kind==A_KIND_EXTERNAL&&q->affil==A_AFF_HOSTILE) o=q;}
        CHECK(o && o->lat>38.039,"the hijack event plotted at its own <point>, not the uid value");
        /* and the pre-existing friendly contact is untouched */
        int found_real=0;
        for(au32 i=0;i<a_obj_count(&OBJ);i++){const a_object*q=a_obj_at(&OBJ,i);
            if(q&&q->kind==A_KIND_EXTERNAL&&strcmp(q->uid,"REAL")==0) found_real=1;}
        CHECK(found_real,"the pre-existing contact survived");

        /* a flood of distinct contacts must not evict the mission */
        char u[32];
        for (int i=0;i<500;i++){ snprintf(u,sizeof u,"FLOOD%03d",i);
            a_obj_ext_update(&OBJ,u,strlen(u),"a-u-G",u,38.0+i*1e-5,128.5,0,NOW+i); }
        CHECK_EQI(live_kind(A_KIND_MISSION),m0,
                  "500 external objects did NOT evict the mission item (pre-fix: they could)");
        CHECK(live_kind(A_KIND_EXTERNAL)<=A_EXT_CAP,"external partition stayed within capacity");
    }

    return atest_report();
}
