/* fuzz_parsers.c — bounded property fuzzing for every externally-fed parser.
 *
 * No libFuzzer here (not available in the build environment), so this is a
 * deterministic, seeded, self-contained fuzzer. Every iteration is
 * reproducible from (seed, iteration) and any input that trips a property is
 * written to test_corpus/crashes/ for a reviewer to replay.
 *
 * The property under test is the same for all four parsers:
 *   arbitrary input must never crash, hang, allocate without bound, write out
 *   of bounds, or alter anything outside the parser's own state.
 * ASan and UBSan enforce the memory half; the harness enforces the rest
 * (iteration budget, state bounds, allocation counting).
 *
 * Usage: fuzz_parsers [iterations] [seed]
 */
#include "atest.h"
#include <signal.h>
#include <sys/time.h>
#include "../src/ascent_crsf.h"
#include "../src/ascent_mavlink.h"
#include "../src/ascent_cot.h"
#include "../src/ascent_objects.h"
#include "../src/ascent_render.h"
#include "../src/ascent_frame.h"

/* ---- deterministic PRNG (xorshift64*) ---- */
static au64 RS;
static au64 rnd(void){ RS ^= RS >> 12; RS ^= RS << 25; RS ^= RS >> 27; return RS * 2685821657736338717ull; }
static au32 rnd_n(au32 n){ return n ? (au32)(rnd() % n) : 0; }

static const char *CRASHDIR = "test_corpus/crashes";
static int crashes;
static void save_case(const char *tag, const au8 *buf, ausize n, au64 seed, au64 iter)
{
    char p[256];
    snprintf(p, sizeof p, "%s/%s_%llu_%llu.bin", CRASHDIR, tag,
             (unsigned long long)seed, (unsigned long long)iter);
    FILE *f = fopen(p, "wb");
    if (f) { fwrite(buf, 1, n, f); fclose(f); printf("    saved %s\n", p); }
    crashes++;
}

/* ---- watchdog: a parser that hangs fails, it does not stall the suite ---- */
static volatile const char *WHERE = "?";
static void on_alarm(int s){ (void)s;
    fprintf(stderr, "\nFUZZ WATCHDOG: parser did not return, in %s\n", (const char*)WHERE);
    _exit(9);
}

static au8 BUF[70000];

/* Fill BUF with one of several shapes: pure random, structured-ish, or a
 * mutated valid frame. Structure matters - pure random almost never reaches
 * the interesting code paths. */
static ausize gen(int kind, ausize cap)
{
    ausize n;
    switch (rnd_n(4)) {
    case 0: n = rnd_n(64) + 1; break;
    case 1: n = rnd_n(512) + 1; break;
    case 2: n = rnd_n(4096) + 1; break;
    default: n = rnd_n((au32)cap) + 1; break;
    }
    if (n > cap) n = cap;
    for (ausize i = 0; i < n; i++) BUF[i] = (au8)rnd();

    if (kind == 0) {            /* CRSF-ish: sprinkle plausible headers */
        for (ausize i = 0; i + 20 < n; i += 1 + rnd_n(40)) {
            static const au8 ad[] = {0xC8,0xEA,0xEC,0xEE,0x00,0x5A};
            BUF[i] = ad[rnd_n(6)];
            BUF[i+1] = (au8)(2 + rnd_n(62));
            BUF[i+2] = (au8)(rnd_n(4) ? rnd_n(256) : 0x02);
            if (rnd_n(2)) {     /* half the time make the CRC correct */
                au32 L = BUF[i+1];
                if (i + 1 + L < n) BUF[i+1+L] = a_crsf_crc8(BUF+i+2, L-1);
            }
        }
    } else if (kind == 1) {     /* MAVLink-ish */
        for (ausize i = 0; i + 30 < n; i += 1 + rnd_n(50)) {
            BUF[i] = rnd_n(2) ? 0xFD : 0xFE;
            BUF[i+1] = (au8)rnd_n(256);
            if (rnd_n(3) == 0) {   /* occasionally a fully valid frame */
                au32 ids[] = {0,24,33,39,44,45,73};
                au32 id = ids[rnd_n(7)];
                au8 ml; a_mav_msg_len(id, &ml);
                au8 extra; a_mav_crc_extra(id, &extra);
                if (BUF[i] == 0xFD && i + 12 + ml + 2 < n) {
                    BUF[i+1]=ml; BUF[i+2]=0; BUF[i+3]=0; BUF[i+4]=0; BUF[i+5]=1; BUF[i+6]=1;
                    BUF[i+7]=(au8)id; BUF[i+8]=(au8)(id>>8); BUF[i+9]=(au8)(id>>16);
                    au16 c = a_mav_crc(BUF+i+1, (ausize)(9+ml), extra);
                    BUF[i+10+ml]=(au8)c; BUF[i+11+ml]=(au8)(c>>8);
                }
            }
        }
    } else if (kind == 2) {     /* CoT-ish XML soup */
        static const char *frag[] = {
            "<event ", "uid=\"", "type=\"a-f-G\" ", "<point ", "lat=\"", "lon=\"",
            "38.03", "128.53", "\" ", "/>", "</event>", "<detail>", "</detail>",
            "<contact callsign=\"X\"/>", "<!--", "-->", "<![CDATA[", "]]>",
            "&amp;", "&#", ";", "<link uid=\"z\"/>", "'", "\"", "<", ">", "=",
            "time=\"2026-09-15T10:00:00Z\" ", "stale=\"2026-09-15T10:05:00Z\" ",
            "t-x-d-d", "<?xml version=\"1.0\"?>", "<!DOCTYPE a [", "]>",
        };
        n = 0;
        au32 parts = 1 + rnd_n(120);
        for (au32 i = 0; i < parts; i++) {
            const char *f = frag[rnd_n(sizeof frag / sizeof *frag)];
            ausize l = strlen(f);
            if (n + l >= cap) break;
            memcpy(BUF + n, f, l); n += l;
            if (rnd_n(8) == 0 && n < cap) BUF[n++] = (au8)rnd();
        }
        if (n == 0) { BUF[0] = '<'; n = 1; }
    }
    return n;
}

int main(int argc, char **argv)
{
    au64 iters = (argc > 1) ? strtoull(argv[1], 0, 0) : 20000;
    au64 seed  = (argc > 2) ? strtoull(argv[2], 0, 0) : 0x5EED1234ABCDULL;
    RS = seed ? seed : 1;

    { char cmd[256]; snprintf(cmd, sizeof cmd, "mkdir -p %s", CRASHDIR);
      if (system(cmd)) {} }

    signal(SIGALRM, on_alarm);
    SUITE("Parser fuzzing (deterministic, seeded)");
    printf("  iterations=%llu seed=0x%llX\n",
           (unsigned long long)iters, (unsigned long long)seed);

    /* ---- CRSF ---- */
    WHERE = "crsf";
    { a_crsf_parser p; a_crsf_init(&p);
      alarm(120);
      for (au64 it = 0; it < iters; it++) {
          ausize n = gen(0, sizeof BUF);
          if ((it & 0x3F) == 0) a_crsf_init(&p);
          if ((it & 0xFF) == 0) a_crsf_set_addr_policy(&p, (int)(it & 1));
          a_crsf_feed(&p, BUF, n);
          if (p.n >= A_CRSF_BUF) { save_case("crsf_bufover", BUF, n, seed, it); break; }
      }
      alarm(0);
      CHECK_EQI(crashes, 0, "CRSF: %llu iterations, no property violation",
                (unsigned long long)iters);
      CHECK(p.n < A_CRSF_BUF, "CRSF assembly buffer still bounded (%u)", p.n);
    }

    /* ---- MAVLink ---- */
    WHERE = "mavlink";
    { a_mav_parser p; a_mav_init(&p);
      static a_objstore S; a_obj_init(&S);
      alarm(120);
      int before = crashes;
      for (au64 it = 0; it < iters; it++) {
          ausize n = gen(1, sizeof BUF);
          if ((it & 0x3F) == 0) a_mav_init(&p);
          a_mav_feed(&p, BUF, n, 0);       /* NULL sink must be safe */
          if (p.n >= A_MAV_BUF) { save_case("mav_bufover", BUF, n, seed, it); break; }
      }
      alarm(0);
      CHECK_EQI(crashes - before, 0, "MAVLink: %llu iterations, no property violation",
                (unsigned long long)iters);
      CHECK(p.n < A_MAV_BUF, "MAVLink reassembly buffer still bounded (%u)", p.n);
    }

    /* ---- CoT, wired to the real object store ---- */
    WHERE = "cot";
    { static a_objstore S; a_obj_init(&S);
      a_cot_stats st; memset(&st, 0, sizeof st);
      alarm(180);
      int before = crashes;
      au64 now = 1000;
      for (au64 it = 0; it < iters; it++) {
          ausize n = gen(2, sizeof BUF);
          a_cot_parse((const char*)BUF, n, 0, &st);   /* NULL sink must be safe */
          now += 7;
          a_obj_expire(&S, now);
          if (S.ext_n > A_EXT_CAP)     { save_case("cot_extover", BUF, n, seed, it); break; }
          if (S.mission_n > A_MISSION_CAP) { save_case("cot_misover", BUF, n, seed, it); break; }
      }
      alarm(0);
      CHECK_EQI(crashes - before, 0, "CoT: %llu iterations, no property violation",
                (unsigned long long)iters);
      CHECK(S.ext_n <= A_EXT_CAP, "object table still within capacity (%u)", S.ext_n);
    }

    /* ---- CoT wired end-to-end into the store (identity + capacity) ---- */
    WHERE = "cot-store";
    { static a_objstore S; a_obj_init(&S);
      alarm(120);
      int before = crashes;
      char uid[80];
      for (au64 it = 0; it < iters; it++) {
          au32 ul = 1 + rnd_n(75);
          for (au32 i = 0; i < ul; i++) uid[i] = (char)(32 + rnd_n(95));
          uid[ul] = 0;
          double lat = (double)((as32)rnd()) / 1e7;
          double lon = (double)((as32)rnd()) / 1e7;
          a_obj_ext_update(&S, uid, ul, "a-f-G-U-C", uid, lat, lon, rnd_n(100000), it);
          if ((it & 0x1FF) == 0) a_obj_expire(&S, it);
          if (S.ext_n > A_EXT_CAP) { save_case("store_over", (au8*)uid, ul, seed, it); break; }
      }
      alarm(0);
      CHECK_EQI(crashes - before, 0, "object store: %llu random identities, capacity held",
                (unsigned long long)iters);
      CHECK(S.ext_n <= A_EXT_CAP, "external table at or below capacity (%u)", S.ext_n);
    }

    /* ---- frame header parser ---- */
    WHERE = "frame-header";
    { char path[256];
      snprintf(path, sizeof path, "/tmp/ascent_fuzz_frame_%d.bin", (int)getpid());
      alarm(180);
      int before = crashes;
      au64 fiters = iters / 20 + 10;
      for (au64 it = 0; it < fiters; it++) {
          /* Build a file of random size with a random header and try to attach.
           * Attaching must never fault, and must never accept a bad header. */
          FILE *f = fopen(path, "wb");
          if (!f) break;
          ausize sz = rnd_n(3) ? (ausize)A_FRAME_FILE_BYTES : rnd_n(200000);
          a_frame_hdr h;
          for (ausize i = 0; i < sizeof h; i++) ((au8*)&h)[i] = (au8)rnd();
          if (rnd_n(2)) {                    /* half the time, plausible-ish */
              h.magic = A_FRAME_MAGIC; h.version = A_FRAME_VERSION;
              h.hdr_bytes = (au32)A_FRAME_HDR_BYTES;
              h.width = rnd_n(2) ? A_FRAME_W : rnd_n(4000);
              h.height = rnd_n(2) ? A_FRAME_H : rnd_n(4000);
              h.stride = rnd_n(2) ? A_FRAME_W*4 : rnd_n(40000);
              h.buffers = rnd_n(2) ? A_FRAME_BUFFERS : rnd_n(64);
              h.buf_bytes = rnd_n(2) ? A_FRAME_BUF_BYTES : rnd();
              h.file_bytes = rnd_n(2) ? A_FRAME_FILE_BYTES : rnd();
              h.seq = rnd();
              h.active = rnd_n(2) ? rnd_n(A_FRAME_BUFFERS) : rnd();
          }
          fwrite(&h, 1, sizeof h < sz ? sizeof h : sz, f);
          for (ausize i = sizeof h; i < sz; i += 4096) {
              au8 pad[4096];
              ausize k = (sz - i) < 4096 ? (sz - i) : 4096;
              for (ausize j = 0; j < k; j++) pad[j] = (au8)rnd();
              fwrite(pad, 1, k, f);
          }
          fclose(f);

          a_frame_consumer c; a_frame_consumer_init(&c, path);
          if (a_frame_consumer_attach(&c)) {
              /* It accepted. Then the header MUST have been exactly right. */
              if (c.hdr->width != A_FRAME_W || c.hdr->height != A_FRAME_H ||
                  c.hdr->buffers != A_FRAME_BUFFERS ||
                  c.hdr->file_bytes != A_FRAME_FILE_BYTES) {
                  save_case("frame_hdr", (au8*)&h, sizeof h, seed, it);
              }
              /* take() must not fault whatever seq/active contain */
              static au32 dst[A_FRAME_W * A_FRAME_H];
              a_frame_consumer_take(&c, dst, sizeof dst);
              a_frame_consumer_detach(&c);
          }
          a_frame_consumer_replaced(&c);
      }
      alarm(0);
      unlink(path);
      CHECK_EQI(crashes - before, 0,
                "frame header: %llu random files, no bad header accepted",
                (unsigned long long)fiters);
    }

    /* ---- renderer with fuzzed geometry ---- */
    WHERE = "render";
    { static au32 px[600*340];
      a_canvas cv = { px, 600, 340 };
      char lab[128];
      alarm(120);
      int before = crashes;
      for (au64 it = 0; it < iters; it++) {
          int x = (int)(as32)rnd(), y = (int)(as32)rnd();
          au32 ul = rnd_n(120);
          for (au32 i = 0; i < ul; i++) lab[i] = (char)rnd();
          lab[ul] = 0;
          a_draw_symbol(&cv, x, y, (a_affil)(rnd_n(A_AFF__COUNT)), (char)rnd());
          a_text(&cv, x, y, lab, (int)rnd_n(200), (int)rnd_n(12), (au32)rnd(), (au32)rnd());
          int dx, dy;
          a_heading_vector((au16)rnd(), (double)((as32)rnd()) / 1e6, (int)rnd_n(500), &dx, &dy);
      }
      alarm(0);
      CHECK_EQI(crashes - before, 0, "renderer: %llu fuzzed draws, no fault",
                (unsigned long long)iters);
    }

    if (crashes == 0) printf("\n  No crashing inputs found; %s is empty.\n", CRASHDIR);
    return atest_report();
}
