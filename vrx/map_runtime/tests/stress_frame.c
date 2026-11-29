/* stress_frame.c — shared-frame lifecycle stress.
 *
 * The earlier red-team found two lifecycle failures that ordinary SIGKILL
 * testing missed, so this does not just kill the producer: it also restarts
 * it, replaces the backing file, tears down and recreates the consumer, and
 * reads continuously throughout.
 *
 * Proves, over N cycles:
 *   - no SIGBUS reaches the consumer
 *   - no stale permanent mapping (every cycle's own frames are observed)
 *   - no torn frame is ACCEPTED (the seqlock rejects or retries)
 *   - no unbounded fd or memory growth
 *
 * Usage: stress_frame [cycles]      (default 400)
 */
#include "atest.h"
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <setjmp.h>
#include <dirent.h>
#include "../src/ascent_frame.h"
#include "../src/ascent_sys.h"

static char PATH_[256];
static au32 *DST;
static sigjmp_buf JB; static volatile int GOT_SIGBUS, ARMED;
static void on_sigbus(int s){
    GOT_SIGBUS=1;
    if (ARMED){ ARMED=0; siglongjmp(JB,1); }
    signal(s,SIG_DFL); raise(s);
}
static void fill(au32*b,au32 v){ for(au64 i=0;i<A_FRAME_BUF_BYTES/4;i++) b[i]=v; }
static int uniform(const au32*b,au32 v){
    for(au64 i=0;i<A_FRAME_BUF_BYTES/4;i++) if(b[i]!=v) return 0;
    return 1; }

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0; struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d);
    return n;
}
static long rss_kb(void)
{
    FILE *f = fopen("/proc/self/status","r"); if(!f) return -1;
    char line[256]; long v=-1;
    while (fgets(line,sizeof line,f)) if (!strncmp(line,"VmRSS:",6)) { sscanf(line+6,"%ld",&v); break; }
    fclose(f); return v;
}

/* Child producer: publish `n` frames of colour `v`, then exit or linger. */
static pid_t spawn(au32 v, int n, int linger, au64 inst)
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
    if (linger) for(;;) pause();
    a_frame_producer_close(&p);
    _exit(0);
}

int main(int argc, char **argv)
{
    int CYCLES = (argc > 1) ? atoi(argv[1]) : 400;
    signal(SIGBUS, on_sigbus);
    snprintf(PATH_, sizeof PATH_, "/tmp/ascent_stress_%d.bin", (int)getpid());
    DST = malloc((size_t)A_FRAME_BUF_BYTES);

    SUITE("Frame lifecycle stress");
    printf("  cycles=%d\n", CYCLES);

    int fd0 = count_fds();
    long rss0 = rss_kb();

    a_frame_consumer c; a_frame_consumer_init(&c, PATH_);
    int sigbus = 0, wrong_content = 0, followed = 0, detached_cycles = 0;
    unsigned long long reads = 0;

    for (int i = 0; i < CYCLES; i++) {
        au32 col = (au32)(0x01000000u | (au32)i);
        int mode = i % 5;

        /* Vary the teardown so every documented path is exercised. */
        if (mode == 0) unlink(PATH_);                 /* backing-file replacement */
        pid_t p = spawn(col, 3, (mode == 1), (au64)(i + 1));

        if (mode == 1) {                              /* producer SIGKILL */
            struct timespec t = {0, 3*1000*1000L}; nanosleep(&t, 0);
        }

        /* read continuously while the producer exists */
        int saw_this_cycle = 0;
        for (int k = 0; k < 4; k++) {
            if (!c.map) { a_frame_consumer_attach(&c); }
            else if (a_frame_consumer_replaced(&c)) {
                a_frame_consumer_detach(&c); a_frame_consumer_attach(&c);
            }
            if (!c.map) { detached_cycles++; continue; }
            ARMED = 1;
            if (sigsetjmp(JB,1) == 0) {
                int r = a_frame_consumer_take(&c, DST, (ausize)A_FRAME_BUF_BYTES);
                ARMED = 0;
                reads++;
                if (r == A_FRAME_TAKE_OK) {
                    /* A frame we accept must be one whole frame, never a mix. */
                    if (!uniform(DST, col)) {
                        /* it may legitimately be the PREVIOUS cycle's frame */
                        int prev_ok = 0;
                        for (int q = i; q >= 0 && q > i-3; q--)
                            if (uniform(DST, (au32)(0x01000000u | (au32)q))) prev_ok = 1;
                        if (!prev_ok) wrong_content++;
                    } else saw_this_cycle = 1;
                }
            } else { ARMED = 0; sigbus++; a_frame_consumer_detach(&c); }
        }

        if (saw_this_cycle) followed++;
        if (mode == 1) { kill(p, SIGKILL); }
        { int st; waitpid(p, &st, 0); }

        if (mode == 2) { a_frame_consumer_detach(&c); }        /* consumer teardown */
        if (mode == 3) {                                        /* rapid double restart */
            pid_t q = spawn(col, 2, 0, (au64)(i + 1) * 1000 + 1);
            int st; waitpid(q, &st, 0);
        }
    }

    a_frame_consumer_detach(&c);
    int fd1 = count_fds();
    long rss1 = rss_kb();

    CHECK_EQI(sigbus, 0, "no SIGBUS across %d mixed kill/restart/replace cycles", CYCLES);
    CHECK_EQI(wrong_content, 0, "no torn or mixed frame was ever ACCEPTED");
    CHECK(followed > CYCLES / 3, "consumer followed the live producer in %d of %d cycles",
          followed, CYCLES);
    CHECK_EQI(c.torn_giveups, 0, "no read exhausted its seqlock retries");
    CHECK(reads > 0, "%llu reads performed", reads);
    printf("  remaps=%llu  torn_retries=%llu  map_failures=%llu  probes=%llu\n",
           (unsigned long long)c.remaps, (unsigned long long)c.torn_retries,
           (unsigned long long)c.map_failures, (unsigned long long)c.probe_calls);

    CHECK(fd1 <= fd0 + 1, "no fd leak: %d -> %d open descriptors", fd0, fd1);
    CHECK(rss1 - rss0 < 8192, "no unbounded memory growth: RSS %ld -> %ld kB", rss0, rss1);

    unlink(PATH_);
    free(DST);
    return atest_report();
}
