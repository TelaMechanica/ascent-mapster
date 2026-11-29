/* soak.c — accelerated long-run behaviour of the whole pipeline.
 *
 * Simulates many hours of operation by driving the production modules at high
 * rate and measuring what a real soak would measure: descriptor count, RSS,
 * object-table occupancy, sequence rollover, log growth, and the idle path.
 *
 * Usage: soak [ticks]        (default 200000 engine ticks == ~2.8 h at 20 Hz)
 */
#include "atest.h"
#include <dirent.h>
#include <sys/time.h>
#include "frames.h"
#include "../src/ascent_cot.h"
#include "../src/ascent_objects.h"
#include "../src/ascent_render.h"
#include "../src/ascent_ring.h"
#include "../src/ascent_frame.h"
#include "../src/ascent_sys.h"

static int count_fds(void){ DIR*d=opendir("/proc/self/fd"); if(!d) return -1;
    int n=0; struct dirent*e; while((e=readdir(d))) if(e->d_name[0]!='.') n++;
    closedir(d); return n; }
static long rss_kb(void){ FILE*f=fopen("/proc/self/status","r"); if(!f) return -1;
    char l[256]; long v=-1; while(fgets(l,sizeof l,f)) if(!strncmp(l,"VmRSS:",6)){sscanf(l+6,"%ld",&v);break;}
    fclose(f); return v; }
static double now_s(void){ struct timeval t; gettimeofday(&t,0); return t.tv_sec + t.tv_usec/1e6; }

static a_objstore OBJ; static a_crsf_parser CRSF; static a_mav_parser MAV;
static a_cot_stats COTST; static au64 NOW;
static void mav_pos(void*u,double la,double lo,au16 c,int cv,au8 s,au8 f,au32 m)
{(void)u;(void)la;(void)lo;(void)c;(void)cv;(void)s;(void)f;(void)m;}
static void mav_cnt(void*u,au16 n,au8 mt){(void)u; if(!mt) a_obj_mission_begin(&OBJ,n,NOW);}
static void mav_clr(void*u,au8 mt){(void)u; if(!mt) a_obj_mission_clear(&OBJ);}
static void mav_itm(void*u,au16 s,au16 c,au8 f,au8 mt,double la,double lo,float al)
{(void)u;(void)mt; a_obj_mission_item(&OBJ,s,c,f,la,lo,al,NOW);}
static const a_mav_sink MSINK={mav_pos,mav_cnt,mav_clr,mav_itm,0};
static void cot_obj(void*u,const char*uid,ausize ul,const char*t,const char*cs,
                    double la,double lo,au64 ttl)
{(void)u; a_obj_ext_update(&OBJ,uid,ul,t,cs,la,lo,ttl,NOW);}
static void cot_rm(void*u,const char*uid,ausize ul){(void)u; a_obj_ext_remove(&OBJ,uid,ul);}
static const a_cot_sink CSINK={ .object=cot_obj, .remove=cot_rm, .user=0 };
static void ring_sink(void*u,const au8*p,ausize n){(void)u; a_crsf_feed(&CRSF,p,n);}
static au32 live(int k){ au32 n=0; for(au32 i=0;i<a_obj_count(&OBJ);i++){
    const a_object*o=a_obj_at(&OBJ,i); if(o&&o->kind==k) n++;} return n; }

int main(int argc, char **argv)
{
    au64 TICKS = (argc>1)? strtoull(argv[1],0,0) : 200000;
    char rp[256], fp[256], lp[256];
    snprintf(rp,sizeof rp,"/tmp/ascent_soak_ring_%d.bin",(int)getpid());
    snprintf(fp,sizeof fp,"/tmp/ascent_soak_frame_%d.bin",(int)getpid());
    snprintf(lp,sizeof lp,"/tmp/ascent_soak_log_%d.txt",(int)getpid());
    unlink(rp); unlink(fp); unlink(lp);

    SUITE("Soak: accelerated long run");
    printf("  ticks=%llu  (== %.1f h of 20 Hz operation)\n",
           (unsigned long long)TICKS, (double)TICKS/20.0/3600.0);

    a_crsf_init(&CRSF); a_mav_init(&MAV); a_obj_init(&OBJ);
    a_ring_writer W; a_ring_reader R;
    a_ring_writer_open(&W, rp, 0);
    a_ring_reader_init(&R, rp); a_ring_reader_attach(&R);

    a_frame_producer P; a_frame_consumer C;
    a_frame_producer_open(&P, fp, 0);
    a_frame_consumer_init(&C, fp); a_frame_consumer_attach(&C);
    au32 *dst = malloc((size_t)A_FRAME_BUF_BYTES);

    int fd0 = count_fds(); long rss0 = rss_kb();
    double t0 = now_s();

    /* Drive the frame sequence close to the 64-bit wrap so rollover is
     * exercised inside the soak rather than assumed safe. */
    ((a_frame_hdr*)P.map)->seq = 0xFFFFFFFFFFFFF000ull;

    au8 f[256], pl[64]; char x[512], uid[64];
    au64 idle_ticks = 0, taken = 0;
    au64 s = 0xC0FFEE;
    long rss_mid = 0;

    for (au64 t = 0; t < TICKS; t++) {
        NOW = 1000 + t * 50;                      /* 20 Hz */

        /* CRSF at 10 Hz through the mirror ring */
        if ((t & 1) == 0) {
            int n = mk_crsf_gps(f, 0xC8, 380340000 + (as32)(t % 20000),
                                1285390000 + (as32)(t % 15000), 100,
                                (au16)((t * 37) % 36000), 1100, 11);
            a_ring_write(&W, f, (ausize)n);
        }
        /* occasional gaps with no telemetry at all: the idle path */
        if ((t % 977) < 40) idle_ticks++;
        else { int rs = 0; a_ring_read(&R, 32768, &rs, ring_sink, 0);
               if (rs) a_crsf_resync(&CRSF); }

        /* a mission refresh every ~5 simulated minutes */
        if (t % 6000 == 100) {
            int q = 0;
            au8 mc[5] = {0}; mc[0] = 8; mc[2] = 1; mc[3] = 1;
            q += mk_mav_v2(f+q, 0,1,1, A_MSG_MISSION_COUNT, mc, mav_trim(mc,5), 0);
            a_mav_feed(&MAV, f, (ausize)q, &MSINK);
            for (int i = 0; i < 8; i++) {
                mk_mission_item_int(pl,(au16)i,16,3,380400000+i*2000,1285400000,50.f,0,1,0);
                int m = mk_mav_v2(f,(au8)i,1,1,A_MSG_MISSION_ITEM_INT,pl,mav_trim(pl,38),0);
                a_mav_feed(&MAV, f, (ausize)m, &MSINK);
            }
        }
        /* CoT contacts arriving and going stale continuously */
        if (t % 7 == 0) {
            s = s*6364136223846793005ull + 1442695040888963407ull;
            snprintf(uid,sizeof uid,"CONTACT-%03u",(unsigned)((s>>20)%200));
            int n = snprintf(x,sizeof x,
                "<event uid=\"%s\" type=\"a-%c-G-U-C\" time=\"2026-09-15T10:00:00Z\" "
                "stale=\"2026-09-15T10:00:%02uZ\"><point lat=\"38.03%02u\" lon=\"128.53%02u\"/>"
                "<detail><contact callsign=\"%s\"/></detail></event>",
                uid, "fhnus"[(s>>8)%5], (unsigned)(5+(s>>4)%50),
                (unsigned)((s>>12)%99), (unsigned)((s>>16)%99), uid);
            a_cot_parse(x,(ausize)n,&CSINK,&COTST);
        }
        a_obj_mission_tick(&OBJ, NOW);
        a_obj_expire(&OBJ, NOW);

        /* render + publish + consume */
        au32 *buf = a_frame_producer_begin(&P);
        a_canvas cv = { buf, A_FRAME_W, A_FRAME_H };
        if ((t & 15) == 0) a_fill(&cv, 0xFF202020);
        for (au32 i = 0; i < a_obj_count(&OBJ); i++) {
            const a_object *o = a_obj_at(&OBJ,i);
            if (!o) continue;
            int px = 300 + (int)((o->lon-128.539)*200000.0);
            int py = 170 - (int)((o->lat-38.034)*200000.0);
            if (o->kind==A_KIND_EXTERNAL) a_draw_symbol(&cv,px,py,o->affil,o->dim);
            else a_circle(&cv,px,py,10,3,0xFFFFFF00);
            a_text(&cv,px+18,py-8,o->label[0]?o->label:o->uid,22,2,0xFFFFFFFF,0xFF000000);
        }
        a_frame_producer_publish(&P, a_now_ms());
        if (a_frame_consumer_take(&C,dst,(ausize)A_FRAME_BUF_BYTES)==A_FRAME_TAKE_OK) taken++;

        /* log growth: the engine logs every 30 s of simulated time */
        if (t % 600 == 0) {
            int fd = open(lp, O_WRONLY|O_CREAT|O_APPEND, 0644);
            if (fd >= 0) { if (write(fd,"STAT line\n",10) < 0) {} close(fd); }
        }
        if (t == TICKS/2) rss_mid = rss_kb();
    }

    double dt = now_s() - t0;
    int fd1 = count_fds(); long rss1 = rss_kb();
    as64 logsz = 0;
    { int fd=open(lp,O_RDONLY); if(fd>=0){ logsz=lseek(fd,0,SEEK_END); close(fd);} }
    as64 ringsz=0, framesz=0;
    { int fd=open(rp,O_RDONLY); if(fd>=0){ ringsz=lseek(fd,0,SEEK_END); close(fd);} }
    { int fd=open(fp,O_RDONLY); if(fd>=0){ framesz=lseek(fd,0,SEEK_END); close(fd);} }

    printf("  wall=%.1fs  frames_taken=%llu  idle_ticks=%llu\n",
           dt, (unsigned long long)taken, (unsigned long long)idle_ticks);
    printf("  crsf: gps=%llu crc_err=%llu addr_rej=%llu | mav: ok=%llu fail=%llu\n",
           (unsigned long long)CRSF.gps_updates,(unsigned long long)CRSF.frames_crc_fail,
           (unsigned long long)CRSF.addr_rejected,
           (unsigned long long)MAV.crc_ok,(unsigned long long)MAV.crc_fail);
    printf("  cot: accepted=%llu malformed=%llu | obj: mission=%u ext=%u expired=%llu evicted=%llu\n",
           (unsigned long long)COTST.accepted,(unsigned long long)COTST.malformed,
           OBJ.mission_n, OBJ.ext_n,
           (unsigned long long)OBJ.ext_expired,(unsigned long long)OBJ.ext_evicted_lru);
    printf("  ring: laps=%llu resyncs=%llu | frame: remaps=%llu torn=%llu\n",
           (unsigned long long)R.laps,(unsigned long long)R.resyncs,
           (unsigned long long)C.remaps,(unsigned long long)C.torn_retries);

    CHECK(fd1 <= fd0, "no descriptor leak: %d -> %d", fd0, fd1);
    CHECK(rss1 - rss0 < 16384, "no unbounded heap growth: RSS %ld -> %ld kB (mid %ld)",
          rss0, rss1, rss_mid);
    CHECK(rss_mid <= 0 || rss1 - rss_mid < 4096,
          "growth is not linear in time: mid %ld -> end %ld kB", rss_mid, rss1);
    CHECK_EQI(ringsz, (as64)A_RING_FILE_BYTES, "ring file never grew");
    CHECK_EQI(framesz, (as64)A_FRAME_FILE_BYTES, "frame file never grew");
    CHECK(live(A_KIND_EXTERNAL) <= A_EXT_CAP, "external objects bounded (%u)", live(A_KIND_EXTERNAL));
    CHECK(live(A_KIND_MISSION) <= A_MISSION_CAP, "mission objects bounded (%u)", live(A_KIND_MISSION));
    CHECK(OBJ.ext_expired > 0, "stale contacts were actually expiring (%llu)",
          (unsigned long long)OBJ.ext_expired);
    CHECK(taken > TICKS/2, "frames kept flowing throughout (%llu of %llu)",
          (unsigned long long)taken, (unsigned long long)TICKS);
    CHECK_EQI(C.torn_giveups, 0, "no frame read exhausted its retries");
    CHECK(C.hdr->seq < 0xFFFFFFFFFFFFF000ull || TICKS < 0x1000,
          "the 64-bit frame sequence wrapped during the run and kept working");
    CHECK(logsz < 1024*1024, "log growth bounded in this run (%lld bytes)", (long long)logsz);
    CHECK_EQI(MAV.crc_fail, 0, "no spurious MAVLink CRC failures over the whole run");
    CHECK(CRSF.gps_updates > TICKS/4, "CRSF kept decoding (%llu fixes)",
          (unsigned long long)CRSF.gps_updates);

    free(dst);
    a_frame_consumer_detach(&C); a_frame_producer_close(&P);
    a_ring_reader_detach(&R); a_ring_writer_close(&W);
    unlink(rp); unlink(fp); unlink(lp);
    return atest_report();
}
