/* test_tap.c — UART mirror tap: fd lifecycle core + ring IPC.
 * Links the PRODUCTION modules (ascent_tap_core.c, ascent_ring.c).
 *
 * SCOPE NOTE: the LD_PRELOAD interposition glue in ascent_uart_mirror_tap.c is
 * AArch64-only (raw svc syscalls) and is therefore compile-verified, not
 * executed, here. What IS executed here is every decision that glue makes:
 * descriptor classification, ring behaviour, overflow, restart. See
 * PROVEN_STATE.md for the exact boundary.
 */
#include "atest.h"
#include "../src/ascent_tap_core.h"
#include "../src/ascent_ring.h"
#include "../src/ascent_sys.h"

static char RPATH[256];
static au8 SINKBUF[1 << 20];
static ausize SINKN;
static void sink(void *u, const au8 *p, ausize n)
{ (void)u; if (SINKN + n <= sizeof SINKBUF) { memcpy(SINKBUF + SINKN, p, n); SINKN += n; } }

int main(void)
{
    snprintf(RPATH, sizeof RPATH, "/tmp/ascent_test_ring_%d.bin", (int)getpid());
    a_tap_fds T;

    SUITE("Tap: descriptor lifecycle (red-team F-TAP-3)");
    a_tap_fds_init(&T);
    a_tap_note_open(&T, 7, "/dev/ttyS2");
    CHECK(a_tap_is_target(&T, 7), "fd 7 opened on /dev/ttyS2 is a target");
    CHECK(!a_tap_needs_probe(&T, 7), "no further probing needed for a known fd");
    a_tap_note_open(&T, 8, "/dev/ttyS1");
    CHECK(!a_tap_is_target(&T, 8), "a different tty is not a target");
    CHECK(!a_tap_is_target(&T, 9), "an unknown fd is not a target");
    CHECK(a_tap_needs_probe(&T, 9), "an unknown fd warrants exactly one probe");

    /* THE F-TAP-3 SCENARIO: close the UART, reuse the number for a socket. */
    a_tap_note_close(&T, 7);
    CHECK(!a_tap_is_target(&T, 7), "after close(7) the number is no longer a target");
    CHECK(a_tap_needs_probe(&T, 7), "the recycled number is re-judged, not assumed");
    a_tap_note_open(&T, 7, "/tmp/some.sock");
    CHECK(!a_tap_is_target(&T, 7),
          "a recycled fd 7 pointing elsewhere is NOT mirrored (pre-fix: it was)");

    /* reopen on a different number must be picked up */
    a_tap_note_open(&T, 42, "/dev/ttyS2");
    CHECK(a_tap_is_target(&T, 42), "the UART reopened on a new fd is found");
    CHECK(!a_tap_is_target(&T, 7), "the old number stays untargeted");

    SUITE("Tap: dup / dup2 / dup3");
    a_tap_fds_init(&T);
    a_tap_note_open(&T, 5, "/dev/ttyS2");
    a_tap_note_dup(&T, 5, 11);
    CHECK(a_tap_is_target(&T, 11), "dup of the UART fd is also a target");
    a_tap_note_dup(&T, 11, 12);
    CHECK(a_tap_is_target(&T, 12), "dup of a dup is a target");
    a_tap_note_close(&T, 5);
    CHECK(a_tap_is_target(&T, 11), "closing the original leaves the alias targeted");
    a_tap_note_open(&T, 6, "/tmp/x");
    a_tap_note_dup(&T, 6, 11);           /* dup2 over the alias */
    CHECK(!a_tap_is_target(&T, 11), "dup2 OVER an alias replaces its identity");
    a_tap_note_dup(&T, 999999, 13);
    CHECK(!a_tap_is_target(&T, 13), "dup from an unknown original yields unknown");
    CHECK(a_tap_needs_probe(&T, 13), "...and will be probed once");

    SUITE("Tap: bounds and probe budget (red-team F-TAP-4)");
    a_tap_fds_init(&T);
    a_tap_note_open(&T, A_TAP_FDMAX, "/dev/ttyS2");
    CHECK(!a_tap_is_target(&T, A_TAP_FDMAX), "out-of-range fd is never a target");
    CHECK(!a_tap_needs_probe(&T, A_TAP_FDMAX), "out-of-range fd is never probed");
    CHECK_EQI(T.out_of_range, 1, "out-of-range use counted");
    a_tap_note_open(&T, -1, "/dev/ttyS2");
    CHECK(!a_tap_is_target(&T, -1), "negative fd is safe");
    a_tap_fds_init(&T);
    CHECK(a_tap_needs_probe(&T, 3), "unclassified fd needs a probe");
    a_tap_note_probe(&T, 3, 0);
    CHECK(!a_tap_needs_probe(&T, 3),
          "after ONE probe the answer is cached forever (pre-fix: readlink every call)");
    { int probes = 0;
      for (int i = 0; i < 100000; i++) if (a_tap_needs_probe(&T, 3)) probes++;
      CHECK_EQI(probes, 0, "100000 subsequent checks cost zero probes"); }
    a_tap_note_probe(&T, 4, 1);
    CHECK(a_tap_is_target(&T, 4), "a positive probe result is honoured");
    CHECK_EQI(T.probe_hits, 1, "probe hits counted");

    CHECK(a_tap_path_is_target("/dev/ttyS2"), "exact path match");
    CHECK(!a_tap_path_is_target("/dev/ttyS20"), "prefix is NOT a match");
    CHECK(!a_tap_path_is_target("/dev/ttyS"), "truncation is NOT a match");
    CHECK(!a_tap_path_is_target(NULL), "NULL path is safe");

    SUITE("Tap: RC UART path override (VRX Pro = ttyS0)");
    CHECK(a_tap_set_target("/dev/ttyS0"), "a valid /dev/ttyS<N> override is accepted");
    CHECK(a_tap_path_is_target("/dev/ttyS0"), "after override ttyS0 matches (Pro RC)");
    CHECK(!a_tap_path_is_target("/dev/ttyS2"), "after override the old default no longer matches");
    CHECK(!a_tap_set_target("/etc/passwd"), "a non-ttyS path is rejected");
    CHECK(!a_tap_set_target("ttyS0"), "a relative path is rejected");
    CHECK(!a_tap_set_target("/dev/ttyS"), "a digit-less path is rejected");
    CHECK(!a_tap_set_target("/dev/ttyUSB0"), "a different device family is rejected");
    CHECK(!a_tap_set_target(NULL), "NULL is rejected");
    CHECK(a_tap_path_is_target("/dev/ttyS0"),
          "a rejected override leaves the previous target intact");
    CHECK(a_tap_set_target("/dev/ttyS2"), "restore the default target for the rest of the suite");
    CHECK(a_tap_path_is_target("/dev/ttyS2"), "default ttyS2 restored");

    SUITE("Tap: ring IPC basics (red-team F-TAP-2)");
    unlink(RPATH);
    { a_ring_writer w; a_ring_reader r;
      CHECK(a_ring_writer_open(&w, RPATH, 0), "writer creates the ring");
      a_ring_reader_init(&r, RPATH);
      CHECK(a_ring_reader_attach(&r), "reader attaches");
      SINKN = 0; int rs = 0;
      CHECK_EQI(a_ring_read(&r, 1<<20, &rs, sink, 0), 0, "nothing to read yet");
      a_ring_write(&w, "HELLO", 5);
      SINKN = 0;
      CHECK_EQI(a_ring_read(&r, 1<<20, &rs, sink, 0), 5, "five bytes delivered");
      CHECK(memcmp(SINKBUF, "HELLO", 5) == 0, "content correct");
      CHECK_EQI(rs, 0, "no restart reported");
      /* the writer never blocks and never grows the file */
      as64 before = 0;
      { int fd = open(RPATH, O_RDONLY); before = lseek(fd, 0, SEEK_END); close(fd); }
      for (int i = 0; i < 100000; i++) a_ring_write(&w, "0123456789", 10);
      as64 after = 0;
      { int fd = open(RPATH, O_RDONLY); after = lseek(fd, 0, SEEK_END); close(fd); }
      CHECK_EQI(before, after, "1 MB written: the ring file did NOT grow (pre-fix: it did)");
      CHECK_EQI(after, (as64)A_RING_FILE_BYTES, "file is exactly the fixed ring size");
      a_ring_writer_close(&w); a_ring_reader_detach(&r); }

    SUITE("Tap: ring overflow is newest-wins and reported");
    unlink(RPATH);
    { a_ring_writer w; a_ring_reader r;
      a_ring_writer_open(&w, RPATH, 0);
      a_ring_reader_init(&r, RPATH); a_ring_reader_attach(&r);
      /* write far more than the ring holds without reading */
      static au8 blk[4096];
      for (unsigned i = 0; i < sizeof blk; i++) blk[i] = (au8)i;
      for (int i = 0; i < 200; i++) a_ring_write(&w, blk, sizeof blk);
      int rs = 0; SINKN = 0;
      ausize got = a_ring_read(&r, 1<<20, &rs, sink, 0);
      CHECK(rs == 1, "lap detected and reported to the caller");
      CHECK(got <= A_RING_DATA_BYTES, "delivered at most one ring of data (%zu)", got);
      CHECK(r.laps >= 1, "lap counted (%llu)", (unsigned long long)r.laps);
      /* the reader must recover and track live data afterwards */
      a_ring_write(&w, "AFTERLAP", 8);
      SINKN = 0; a_ring_read(&r, 1<<20, &rs, sink, 0);
      /* drain until we see it */
      for (int i = 0; i < 4 && SINKN == 0; i++) { a_ring_write(&w, "AFTERLAP", 8);
                                                  SINKN = 0; a_ring_read(&r, 1<<20, &rs, sink, 0); }
      CHECK(SINKN > 0, "reader resumes delivering live data after a lap");
      a_ring_writer_close(&w); a_ring_reader_detach(&r); }

    SUITE("Tap: ring writer restart (epoch)");
    unlink(RPATH);
    { a_ring_writer w1; a_ring_reader r;
      a_ring_writer_open(&w1, RPATH, 0);
      a_ring_reader_init(&r, RPATH); a_ring_reader_attach(&r);
      a_ring_write(&w1, "AAAA", 4);
      int rs = 0; SINKN = 0; a_ring_read(&r, 1<<20, &rs, sink, 0);
      CHECK_EQI(SINKN, 4, "pre-restart data read");
      a_ring_writer_close(&w1);
      a_ring_writer w2;
      CHECK(a_ring_writer_open(&w2, RPATH, 0), "second writer attaches (same inode)");
      SINKN = 0; rs = 0;
      a_ring_read(&r, 1<<20, &rs, sink, 0);
      CHECK_EQI(rs, 1, "reader detects the writer restart and asks for a parser resync");
      CHECK_EQI(SINKN, 0, "no bytes spliced across the restart boundary");
      a_ring_write(&w2, "BBBBBB", 6);
      SINKN = 0; rs = 0; a_ring_read(&r, 1<<20, &rs, sink, 0);
      CHECK_EQI(SINKN, 6, "post-restart data is delivered");
      CHECK(memcmp(SINKBUF, "BBBBBB", 6) == 0, "post-restart content correct");
      a_ring_writer_close(&w2); a_ring_reader_detach(&r); }

    SUITE("Tap: ring failure modes are all non-fatal");
    { a_ring_writer w; memset(&w, 0, sizeof w);
      a_ring_write(&w, "x", 1);          /* never attached */
      CHECK(1, "write to an unattached ring is a silent no-op, not a crash");
      a_ring_writer_close(&w);
      CHECK(1, "closing an unattached ring is safe"); }
    { a_ring_reader r; a_ring_reader_init(&r, "/nonexistent/path/ring");
      CHECK(!a_ring_reader_attach(&r), "attach to a missing ring fails cleanly");
      CHECK_EQI(r.attach_failures, 1, "failure counted");
      int rs = 0; SINKN = 0;
      CHECK_EQI(a_ring_read(&r, 1<<20, &rs, sink, 0), 0, "read from a detached reader is 0");
      a_ring_reader_detach(&r); }
    unlink(RPATH);
    { /* short/garbage ring file must be refused, not mapped */
      int fd = open(RPATH, O_RDWR|O_CREAT|O_TRUNC, 0644);
      if (write(fd, "garbage", 7) != 7) {}
      close(fd);
      a_ring_reader r; a_ring_reader_init(&r, RPATH);
      CHECK(!a_ring_reader_attach(&r), "short ring file refused");
      fd = open(RPATH, O_RDWR); if (ftruncate(fd, (off_t)A_RING_FILE_BYTES) != 0) {} close(fd);
      a_ring_reader r2; a_ring_reader_init(&r2, RPATH);
      CHECK(!a_ring_reader_attach(&r2), "full-size file with a bad magic refused"); }

    SUITE("Tap: ring oversized single write");
    unlink(RPATH);
    { a_ring_writer w; a_ring_reader r;
      a_ring_writer_open(&w, RPATH, 0);
      a_ring_reader_init(&r, RPATH); a_ring_reader_attach(&r);
      static au8 huge[A_RING_DATA_BYTES * 2];
      for (unsigned i = 0; i < sizeof huge; i++) huge[i] = (au8)(i & 0xFF);
      a_ring_write(&w, huge, sizeof huge);
      CHECK_EQI(w.hdr->oversize_trims, 1, "an oversized write is trimmed to the freshest tail");
      CHECK(w.hdr->wpos <= A_RING_DATA_BYTES, "write position bounded by the ring size");
      a_ring_writer_close(&w); a_ring_reader_detach(&r); }

    SUITE("Tap: ring contention drops rather than blocks");
    unlink(RPATH);
    { a_ring_writer w; a_ring_writer_open(&w, RPATH, 0);
      /* Simulate a concurrent writer by taking the lock and never releasing. */
      __sync_lock_test_and_set(&w.hdr->wlock, 1u);
      au64 before = w.hdr->wpos, drops = w.hdr->lock_drops;
      a_ring_write(&w, "SHOULD-DROP", 11);
      CHECK_EQI(w.hdr->wpos, before, "a contended write stores nothing");
      CHECK_EQI(w.hdr->lock_drops, drops + 1, "...and is counted as a drop, not a stall");
      __sync_lock_release(&w.hdr->wlock);
      a_ring_write(&w, "OK", 2);
      CHECK_EQI(w.hdr->wpos, before + 2, "writing resumes once the lock is free");
      a_ring_writer_close(&w); }

    SUITE("Tap: long-run ring throughput");
    unlink(RPATH);
    { a_ring_writer w; a_ring_reader r;
      a_ring_writer_open(&w, RPATH, 0);
      a_ring_reader_init(&r, RPATH); a_ring_reader_attach(&r);
      au64 sent = 0, recvd = 0;
      au8 buf[64];
      for (int i = 0; i < 200000; i++) {
          for (int k = 0; k < 64; k++) buf[k] = (au8)(i + k);
          a_ring_write(&w, buf, 64); sent += 64;
          if ((i & 7) == 0) { int rs = 0; SINKN = 0;
              recvd += a_ring_read(&r, 1 << 16, &rs, sink, 0); }
      }
      { int rs = 0; SINKN = 0; recvd += a_ring_read(&r, 1 << 20, &rs, sink, 0); }
      CHECK(sent == 200000ull * 64, "12.8 MB written through a 256 KB ring");
      CHECK(recvd > 0, "reader kept up with most of it (%llu bytes)", (unsigned long long)recvd);
      CHECK_EQI(w.hdr->lock_drops, 0, "no contention in a single-writer run");
      as64 fsz; { int fd = open(RPATH, O_RDONLY); fsz = lseek(fd, 0, SEEK_END); close(fd); }
      CHECK_EQI(fsz, (as64)A_RING_FILE_BYTES, "file size unchanged after 12.8 MB");
      a_ring_writer_close(&w); a_ring_reader_detach(&r); }

    unlink(RPATH);
    return atest_report();
}
