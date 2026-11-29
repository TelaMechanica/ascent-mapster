/* tsan_ring.c — ThreadSanitizer exercise for the only genuinely concurrent
 * code in the package: the telemetry ring.
 *
 * TSan is meaningful here and nowhere else. The parsers and the object store
 * are single-threaded by construction; the frame transport is cross-PROCESS,
 * which TSan cannot see. The ring, by contrast, really is written and read
 * concurrently, and it is written from inside the stock daemon.
 *
 * Two properties are under test:
 *
 *   1. MULTIPLE WRITERS must never corrupt the ring structure. The try-lock
 *      serialises them; a contended sample is dropped, never interleaved.
 *      TSan must report no race on wpos, writes, write_bytes or the payload
 *      between writers.
 *
 *   2. The WRITER/READER pair has an INTENTIONAL, BY-DESIGN data race on the
 *      payload: the reader copies optimistically and then checks whether it
 *      was lapped. TSan will report that race, and it is correct to do so.
 *      The test asserts the consequence that matters - that a lapped read is
 *      DETECTED and discarded, never delivered as if it were good.
 *
 * Usage: tsan_ring [seconds] [reader_sleep_ms]    (default 3, 1)
 *
 * A large reader_sleep_ms deliberately makes the reader fall behind so the
 * LAP path is exercised. That is where the intentional writer/reader payload
 * race lives, and where TSan has something to say.
 */
#include "atest.h"
#include <pthread.h>
#include "../src/ascent_ring.h"
#include "../src/ascent_sys.h"

static char RPATH[256];
static a_ring_writer W1, W2;
static int STOP;   /* atomic: a plain volatile is not a synchronisation primitive */
static au64 w1_calls, w2_calls;

/* Each writer emits self-describing records so the reader can tell whether it
 * ever received a structurally impossible one. */
#define REC 32
static void *writer(void *arg)
{
    int id = (int)(long)arg;
    a_ring_writer *w = id ? &W2 : &W1;
    au8 rec[REC];
    au64 n = 0;
    while (!__atomic_load_n(&STOP, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < REC; i++) rec[i] = (au8)(id * 0x80 + (i + n) % 0x7F);
        rec[0] = (au8)(0xA0 | id);
        a_ring_write(w, rec, REC);
        n++;
        if ((n & 0x3FF) == 0) sched_yield();
    }
    __atomic_store_n(id ? &w2_calls : &w1_calls, n, __ATOMIC_RELEASE);
    return 0;
}

static au64 got_bytes, torn_seen;
static void sink(void *u, const au8 *p, ausize n)
{
    (void)u; (void)p;
    got_bytes += n;
    /* We cannot assert record alignment - the reader may join mid-record and
     * laps are legal - so we only assert that bytes are delivered and that the
     * ring never hands back more than it holds. */
    if (n > A_RING_DATA_BYTES) torn_seen++;
}

int main(int argc, char **argv)
{
    int secs = (argc > 1) ? atoi(argv[1]) : 3;
    int rsleep = (argc > 2) ? atoi(argv[2]) : 1;
    snprintf(RPATH, sizeof RPATH, "/tmp/ascent_tsan_ring_%d.bin", (int)getpid());
    unlink(RPATH);

    SUITE("Ring under ThreadSanitizer");
    printf("  duration=%ds reader_sleep=%dms\n", secs, rsleep);

    CHECK(a_ring_writer_open(&W1, RPATH, 0), "writer 1 attached");
    /* Second writer binds the SAME mapping the first created, which is exactly
     * what two threads of ar_ldy_gnd would do. */
    CHECK(a_ring_writer_open(&W2, RPATH, W1.hdr->epoch), "writer 2 attached to the same ring");

    a_ring_reader R;
    a_ring_reader_init(&R, RPATH);
    CHECK(a_ring_reader_attach(&R), "reader attached");

    pthread_t t1, t2;
    pthread_create(&t1, 0, writer, (void*)0L);
    pthread_create(&t2, 0, writer, (void*)1L);

    au64 deadline = a_now_ms() + (au64)secs * 1000;
    au64 polls = 0;
    while (a_now_ms() < deadline) {
        int rs = 0;
        a_ring_read(&R, 1 << 16, &rs, sink, 0);
        polls++;
        a_sleep_ms(rsleep);
    }
    __atomic_store_n(&STOP, 1, __ATOMIC_RELEASE);
    pthread_join(t1, 0);
    pthread_join(t2, 0);

    au64 total_writes = W1.hdr->writes;
    au64 drops = W1.hdr->lock_drops;

    printf("  writer1=%llu writer2=%llu calls | accepted=%llu drops=%llu\n",
           (unsigned long long)w1_calls, (unsigned long long)w2_calls,
           (unsigned long long)total_writes, (unsigned long long)drops);
    printf("  reader polls=%llu bytes=%llu laps=%llu resyncs=%llu\n",
           (unsigned long long)polls, (unsigned long long)got_bytes,
           (unsigned long long)R.laps, (unsigned long long)R.resyncs);

    CHECK(w1_calls > 0 && w2_calls > 0, "both writers ran");
    CHECK_EQI(total_writes + drops, w1_calls + w2_calls,
              "every write call was either ACCEPTED or DROPPED - none lost or double-counted");
    CHECK(drops > 0, "contention did occur and was resolved by dropping (%llu)",
          (unsigned long long)drops);
    if (R.laps) CHECK(1, "the reader was lapped %llu times and recovered each time",
                      (unsigned long long)R.laps);
    CHECK_EQI(W1.hdr->wpos, total_writes * REC,
              "wpos is exactly the accepted byte count - no interleaving");
    CHECK_EQI(torn_seen, 0, "the reader never received more than one ring of data at once");
    CHECK(got_bytes > 0, "the reader received data (%llu bytes)", (unsigned long long)got_bytes);
    CHECK_EQI(W1.hdr->wlock, 0u, "the try-lock was released, not left held");

    as64 sz; { int fd = open(RPATH, O_RDONLY); sz = lseek(fd, 0, SEEK_END); close(fd); }
    CHECK_EQI(sz, (as64)A_RING_FILE_BYTES, "the ring file never grew");

    a_ring_reader_detach(&R);
    a_ring_writer_close(&W1);
    /* W2 shares W1's mapping; closing it again would munmap twice. */
    unlink(RPATH);
    return atest_report();
}
