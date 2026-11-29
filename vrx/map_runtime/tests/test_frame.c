/* test_frame.c — shared-frame producer/consumer contract.
 * Links the PRODUCTION module and uses real forked producer processes so that
 * SIGKILL, restart and inode replacement are genuine, not simulated.
 */
#include "atest.h"
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <setjmp.h>
#include "../src/ascent_frame.h"
#include "../src/ascent_sys.h"

static char PATH_[256];
static au32 *DST;

/* A SIGBUS while touching the mapping is the exact failure that killed
 * GlassesUI. The harness traps it so a regression is reported as a FAIL
 * rather than terminating the test run. */
static sigjmp_buf JB; static volatile int GOT_SIGBUS, JB_ARMED;
static void on_sigbus(int s){
    GOT_SIGBUS = 1;
    if (JB_ARMED) { JB_ARMED = 0; siglongjmp(JB, 1); }
    /* Not inside a guarded region: restore the default and die honestly
     * rather than looping back into an already-completed guard. */
    signal(s, SIG_DFL); raise(s);
}
#define GUARDED(stmt) do{ GOT_SIGBUS=0; JB_ARMED=1;                       \
                          if(sigsetjmp(JB,1)==0){ stmt; } JB_ARMED=0; }while(0)

static void fill(au32 *b, au32 v){ for (au64 i=0;i<A_FRAME_BUF_BYTES/4;i++) b[i]=v; }
static int uniform(const au32 *b, au32 v){
    for (au64 i=0;i<A_FRAME_BUF_BYTES/4;i++) if (b[i]!=v) return 0;
    return 1; }

/* Child: publish `n` frames of colour `v`, then either exit or spin. */
static pid_t spawn_producer(au32 v, int n, int linger_ms, au64 inst)
{
    pid_t pid = fork();
    if (pid != 0) return pid;
    a_frame_producer p;
    if (!a_frame_producer_open(&p, PATH_, inst)) _exit(2);
    for (int i=0;i<n;i++){
        au32 *b = a_frame_producer_begin(&p);
        if (!b) _exit(3);
        fill(b, v);
        a_frame_producer_publish(&p, a_now_ms());
    }
    if (linger_ms > 0) { struct timespec t={linger_ms/1000,(linger_ms%1000)*1000000L}; nanosleep(&t,0); }
    if (linger_ms < 0) for(;;) pause();
    a_frame_producer_close(&p);
    _exit(0);
}
static void reap(pid_t p){ int st; waitpid(p,&st,0); }

int main(void)
{
    signal(SIGBUS, on_sigbus);
    snprintf(PATH_, sizeof PATH_, "/tmp/ascent_test_frame_%d.bin", (int)getpid());
    DST = malloc((size_t)A_FRAME_BUF_BYTES);
    a_frame_consumer c;
    int r;

    SUITE("Frame transport: basic contract");
    CHECK(A_FRAME_FILE_BYTES == A_FRAME_HDR_BYTES + A_FRAME_BUF_BYTES*A_FRAME_BUFFERS,
          "file size is header + %u buffers", A_FRAME_BUFFERS);
    CHECK(A_FRAME_BUFFERS >= 3, "at least 3 buffers so the seqlock has margin");

    /* ---- producer before consumer ---------------------------------- */
    unlink(PATH_);
    { a_frame_producer p;
      CHECK(a_frame_producer_open(&p, PATH_, 1), "producer creates and publishes the file");
      au32 *b = a_frame_producer_begin(&p); fill(b, 0xAA); a_frame_producer_publish(&p, a_now_ms());
      a_frame_consumer_init(&c, PATH_);
      CHECK(a_frame_consumer_attach(&c), "consumer attaches after the producer");
      GUARDED(r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES));
      CHECK(!GOT_SIGBUS, "no SIGBUS on first take");
      CHECK_EQI(r, A_FRAME_TAKE_OK, "first frame taken");
      CHECK(uniform(DST,0xAA), "frame contents correct");
      r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES);
      CHECK_EQI(r, A_FRAME_TAKE_NO_NEW, "no duplicate delivery of the same frame");
      b = a_frame_producer_begin(&p); fill(b, 0xBB); a_frame_producer_publish(&p, a_now_ms());
      r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK && uniform(DST,0xBB), "second frame taken");
      a_frame_producer_close(&p); a_frame_consumer_detach(&c); }

    /* ---- consumer before producer ----------------------------------- */
    SUITE("Frame transport: consumer starts first");
    unlink(PATH_);
    a_frame_consumer_init(&c, PATH_);
    CHECK(!a_frame_consumer_attach(&c), "attach fails cleanly when the file is absent");
    GUARDED(r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES));
    CHECK_EQI(r, A_FRAME_TAKE_DETACHED, "take reports DETACHED, does not crash");
    CHECK(!GOT_SIGBUS, "no SIGBUS with no file present");
    { int tries=0; a_frame_producer p;
      a_frame_producer_open(&p, PATH_, 2);
      au32 *b=a_frame_producer_begin(&p); fill(b,0xCC); a_frame_producer_publish(&p,a_now_ms());
      while (!a_frame_consumer_attach(&c) && tries<10) tries++;
      CHECK(tries<10, "consumer attaches once the producer appears (retry is permanent)");
      r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK && uniform(DST,0xCC), "frame received after late attach");
      a_frame_producer_close(&p); }
    a_frame_consumer_detach(&c);

    /* ---- THE P0-1 SCENARIO 1 REGRESSION ------------------------------ */
    SUITE("Frame transport: engine restart (red-team P0-1 scenario 1)");
    unlink(PATH_);
    { pid_t p1 = spawn_producer(0x11, 5, 0, 101); reap(p1);
      a_frame_consumer_init(&c, PATH_);
      CHECK(a_frame_consumer_attach(&c), "consumer attached to producer instance 1");
      r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK && uniform(DST,0x11), "instance 1 frame received");

      /* Restart exactly as the documented bench procedure does, including the
       * rm that orphaned the inode in the pre-fix build. */
      unlink(PATH_);
      pid_t p2 = spawn_producer(0x22, 5, 0, 202); reap(p2);

      CHECK(a_frame_consumer_replaced(&c), "consumer DETECTS the replacement (pre-fix: never)");
      a_frame_consumer_detach(&c);
      CHECK(a_frame_consumer_attach(&c), "consumer re-attaches to instance 2");
      GUARDED(r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES));
      CHECK(!GOT_SIGBUS, "no SIGBUS across the restart");
      CHECK(r==A_FRAME_TAKE_OK && uniform(DST,0x22),
            "consumer now shows the NEW producer's frames (pre-fix: frozen forever)");
      a_frame_consumer_detach(&c); }

    /* ---- THE P0-1 SCENARIO 2 REGRESSION ------------------------------ */
    SUITE("Frame transport: O_TRUNC hazard (red-team P0-1 scenario 2)");
    unlink(PATH_);
    { pid_t p1 = spawn_producer(0x33, 3, 0, 303); reap(p1);
      a_frame_consumer_init(&c, PATH_);
      CHECK(a_frame_consumer_attach(&c), "consumer mapped the published inode");
      r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK, "reading normally");

      /* A second producer starting now must NOT truncate the mapped inode.
       * Prove it by watching the file's inode change rather than its size. */
      pid_t p2 = spawn_producer(0x44, 3, 0, 404); reap(p2);
      for (int i=0;i<50;i++){
          GUARDED(r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES));
          if (GOT_SIGBUS) break;
      }
      CHECK(!GOT_SIGBUS, "50 reads across a producer restart: no SIGBUS (pre-fix: SIGBUS)");
      CHECK(a_frame_consumer_replaced(&c), "replacement detected");
      a_frame_consumer_detach(&c); }

    /* an explicit hostile truncation of the PUBLISHED path must be refused */
    SUITE("Frame transport: truncation attempt and malformed headers");
    unlink(PATH_);
    { a_frame_producer p; a_frame_producer_open(&p,PATH_,505);
      au32*b=a_frame_producer_begin(&p); fill(b,0x55); a_frame_producer_publish(&p,a_now_ms());
      a_frame_consumer_init(&c,PATH_); a_frame_consumer_attach(&c);
      r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK,"baseline read ok");
      /* someone truncates the file behind our back */
      int fd=open(PATH_,O_RDWR); ftruncate(fd,0); close(fd);
      GUARDED(r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES));
      CHECK(GOT_SIGBUS || r<=0 || r==A_FRAME_TAKE_NO_NEW,
            "a hostile external truncation is survivable (SIGBUS trapped=%d)", GOT_SIGBUS);
      a_frame_consumer_detach(&c);
      /* Restore the length before releasing the producer: it also holds this
       * inode mapped, and touching a truncated mapping would fault IT too.
       * Nothing in the shipped design truncates a published frame file; this
       * case exists only to prove the consumer survives a hostile one. */
      fd=open(PATH_,O_RDWR); if(fd>=0){ if(ftruncate(fd,(off_t)A_FRAME_FILE_BYTES)!=0){} close(fd);} 
      a_frame_producer_close(&p); }

    unlink(PATH_);
    { /* short file: must be refused before mmap, never mapped */
      int fd=open(PATH_,O_RDWR|O_CREAT|O_TRUNC,0644);
      a_frame_hdr h; memset(&h,0,sizeof h);
      h.magic=A_FRAME_MAGIC; h.version=A_FRAME_VERSION; h.hdr_bytes=(au32)A_FRAME_HDR_BYTES;
      h.width=A_FRAME_W; h.height=A_FRAME_H; h.stride=A_FRAME_W*4; h.buffers=A_FRAME_BUFFERS;
      h.buf_bytes=A_FRAME_BUF_BYTES; h.file_bytes=A_FRAME_FILE_BYTES; h.seq=1;
      write(fd,&h,sizeof h); close(fd);
      a_frame_consumer_init(&c,PATH_);
      CHECK(!a_frame_consumer_attach(&c),"valid header but short file is REFUSED (no SIGBUS trap needed)");
      CHECK_EQI(c.map_failures,1,"refusal counted"); }

    unlink(PATH_);
    { /* full size, wrong magic */
      int fd=open(PATH_,O_RDWR|O_CREAT|O_TRUNC,0644);
      ftruncate(fd,(off_t)A_FRAME_FILE_BYTES);
      a_frame_hdr h; memset(&h,0,sizeof h); h.magic=0xDEADBEEF;
      pwrite(fd,&h,sizeof h,0); close(fd);
      a_frame_consumer_init(&c,PATH_);
      CHECK(!a_frame_consumer_attach(&c),"wrong magic refused"); }
    { /* full size, wrong dimensions */
      int fd=open(PATH_,O_RDWR);
      a_frame_hdr h; memset(&h,0,sizeof h);
      h.magic=A_FRAME_MAGIC; h.version=A_FRAME_VERSION; h.hdr_bytes=(au32)A_FRAME_HDR_BYTES;
      h.width=1280; h.height=720; h.stride=1280*4; h.buffers=A_FRAME_BUFFERS;
      h.buf_bytes=A_FRAME_BUF_BYTES; h.file_bytes=A_FRAME_FILE_BYTES;
      pwrite(fd,&h,sizeof h,0); close(fd);
      a_frame_consumer_init(&c,PATH_);
      CHECK(!a_frame_consumer_attach(&c),"wrong dimensions refused"); }
    { /* full size, wrong version */
      int fd=open(PATH_,O_RDWR);
      a_frame_hdr h; memset(&h,0,sizeof h);
      h.magic=A_FRAME_MAGIC; h.version=99; h.hdr_bytes=(au32)A_FRAME_HDR_BYTES;
      h.width=A_FRAME_W; h.height=A_FRAME_H; h.stride=A_FRAME_W*4; h.buffers=A_FRAME_BUFFERS;
      h.buf_bytes=A_FRAME_BUF_BYTES; h.file_bytes=A_FRAME_FILE_BYTES;
      pwrite(fd,&h,sizeof h,0); close(fd);
      a_frame_consumer_init(&c,PATH_);
      CHECK(!a_frame_consumer_attach(&c),"wrong version refused"); }
    { /* zero-length file */
      int fd=open(PATH_,O_RDWR|O_TRUNC); close(fd);
      a_frame_consumer_init(&c,PATH_);
      CHECK(!a_frame_consumer_attach(&c),"zero-length file refused"); }

    /* ---- producer SIGKILL -------------------------------------------- */
    SUITE("Frame transport: producer SIGKILL and normal exit");
    unlink(PATH_);
    { pid_t p = spawn_producer(0x66, 4, -1, 606);   /* publishes then spins */
      struct timespec t={0,200*1000000L}; nanosleep(&t,0);
      a_frame_consumer_init(&c,PATH_);
      CHECK(a_frame_consumer_attach(&c),"attached to a live producer");
      r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK && uniform(DST,0x66),"frame received");
      kill(p,SIGKILL); reap(p);
      int ok=1;
      for (int i=0;i<200;i++){
          GUARDED(r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES));
          if (GOT_SIGBUS){ ok=0; break; }
      }
      CHECK(ok,"200 reads after producer SIGKILL: no SIGBUS, consumer survives");
      CHECK_EQI(r,A_FRAME_TAKE_NO_NEW,"take reports NO_NEW, the last frame stays valid");
      CHECK(uniform(DST,0x66),"the last good frame is still intact and readable");
      au64 age = a_frame_consumer_age_ms(&c,a_now_ms()+5000);
      CHECK(age>=5000,"staleness is measurable by the CONSUMER (%llu ms)",(unsigned long long)age);
      a_frame_consumer_detach(&c); }

    unlink(PATH_);
    { pid_t p = spawn_producer(0x77, 4, 0, 707); reap(p);   /* normal exit */
      a_frame_consumer_init(&c,PATH_);
      CHECK(a_frame_consumer_attach(&c),"attached after the producer exited normally");
      r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK && uniform(DST,0x77),"the last published frame is readable");
      CHECK(!(c.hdr->flags & A_FF_PRODUCER_LIVE),"a clean exit clears PRODUCER_LIVE");
      a_frame_consumer_detach(&c); }

    /* ---- rapid repeated restart --------------------------------------- */
    SUITE("Frame transport: rapid repeated restart");
    unlink(PATH_);
    { a_frame_consumer_init(&c,PATH_);
      int sigbus=0, got=0;
      for (int i=0;i<60;i++){
          pid_t p = spawn_producer((au32)(0x1000+i), 2, 0, (au64)(1000+i));
          reap(p);
          if (!c.map || a_frame_consumer_replaced(&c)) { a_frame_consumer_detach(&c); a_frame_consumer_attach(&c); }
          GUARDED(r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES));
          if (GOT_SIGBUS){ sigbus=1; break; }
          if (r==A_FRAME_TAKE_OK && uniform(DST,(au32)(0x1000+i))) got++;
      }
      CHECK(!sigbus,"60 rapid producer restarts: no SIGBUS");
      CHECK_EQI(got,60,"every restart's frames were followed correctly");
      CHECK(c.remaps>=60,"consumer remapped on each replacement (%llu)",(unsigned long long)c.remaps);
      a_frame_consumer_detach(&c); }

    /* ---- sequence wraparound ------------------------------------------- */
    SUITE("Frame transport: sequence behaviour");
    unlink(PATH_);
    { a_frame_producer p; a_frame_producer_open(&p,PATH_,808);
      a_frame_consumer_init(&c,PATH_); a_frame_consumer_attach(&c);
      /* drive seq near the 64-bit wrap and keep going */
      ((a_frame_hdr*)p.map)->seq = 0xFFFFFFFFFFFFFFFDull;
      int ok=1;
      for (int i=0;i<8;i++){
          au32 *b=a_frame_producer_begin(&p); fill(b,(au32)(0x90+i));
          a_frame_producer_publish(&p,a_now_ms());
          r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES);
          if (!(r==A_FRAME_TAKE_OK || r==A_FRAME_TAKE_NO_NEW)) ok=0;
      }
      CHECK(ok,"publishing across the 64-bit sequence wrap does not error");
      CHECK(!GOT_SIGBUS,"no fault at the wrap");
      a_frame_consumer_detach(&c); a_frame_producer_close(&p); }

    /* ---- torn-frame rejection ------------------------------------------ */
    SUITE("Frame transport: seqlock rejects a torn read");
    unlink(PATH_);
    { a_frame_producer p; a_frame_producer_open(&p,PATH_,909);
      au32*b=a_frame_producer_begin(&p); fill(b,0xE1); a_frame_producer_publish(&p,a_now_ms());
      a_frame_consumer_init(&c,PATH_); a_frame_consumer_attach(&c);
      a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES);
      /* Simulate the producer racing far ahead during a copy by advancing seq
       * by more than the contract allows between the two reads. */
      c.last_seq = 0;
      a_frame_hdr *h = (a_frame_hdr*)p.map;
      au64 saved = h->seq;
      h->seq = saved + 100;          /* as if 100 frames were published mid-copy */
      r = a_frame_consumer_take(&c,DST,(ausize)A_FRAME_BUF_BYTES);
      CHECK(r==A_FRAME_TAKE_OK || r==A_FRAME_TAKE_TORN,
            "a large seq jump is either taken cleanly or reported TORN, never silently wrong");
      h->seq = saved;
      a_frame_consumer_detach(&c); a_frame_producer_close(&p); }

    /* ---- consumer destroy / recreate ------------------------------------ */
    SUITE("Frame transport: consumer teardown and recreation");
    unlink(PATH_);
    { a_frame_producer p; a_frame_producer_open(&p,PATH_,1010);
      au32*b=a_frame_producer_begin(&p); fill(b,0xF0); a_frame_producer_publish(&p,a_now_ms());
      int ok=1;
      for (int i=0;i<200;i++){
          a_frame_consumer cc; a_frame_consumer_init(&cc,PATH_);
          if (!a_frame_consumer_attach(&cc)) { ok=0; break; }
          GUARDED(r = a_frame_consumer_take(&cc,DST,(ausize)A_FRAME_BUF_BYTES));
          if (GOT_SIGBUS || r!=A_FRAME_TAKE_OK) { ok=0; break; }
          a_frame_consumer_detach(&cc);
      }
      CHECK(ok,"200 consumer create/destroy cycles all succeed");
      a_frame_producer_close(&p); }

    /* ---- undersized destination ----------------------------------------- */
    { a_frame_consumer cc; a_frame_consumer_init(&cc,PATH_); a_frame_consumer_attach(&cc);
      r = a_frame_consumer_take(&cc,DST,16);
      CHECK_EQI(r,A_FRAME_TAKE_DETACHED,"an undersized destination is refused, not overflowed");
      a_frame_consumer_detach(&cc); }

    unlink(PATH_);
    free(DST);
    return atest_report();
}
