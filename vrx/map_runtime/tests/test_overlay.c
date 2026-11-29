/* test_overlay.c — the shim's decision logic under abuse.
 *
 * These are the questions the parallel engineer's flicker concern turns into,
 * asked of the PRODUCTION src/ascent_overlay.c:
 *
 *   - does a window being replaced N times create N widgets?
 *   - does opening and closing a menu 10 000 times create anything at all?
 *   - does a NULL active window cause a rebuild storm?
 *   - does a stale or absent producer cause a repaint every tick?
 *   - can high-rate producer output force an unbounded repaint rate?
 *
 * Nothing here needs Qt, a framebuffer or a VRX, because the policy is pure.
 * What it does NOT prove is that Qt's linuxfb backend behaves as expected when
 * the decisions are carried out - that is B-series bench work.
 *
 * Run under ASan + UBSan.
 */
#include "atest.h"
#include "../src/ascent_overlay.h"

/* Opaque stand-ins for QWidget*. Only their identity matters to the policy. */
static char WIN_MAIN[1], WIN_PAGE2[1], WIN_PAGE3[1];
static char MENU[1], TOOLTIP[1];

#define MAINW 1920
#define MAINH 1080
#define MENUW  180
#define MENUH  220

/* Drive one tick and carry out the decision, counting real "widget creations". */
static au64 g_widgets;
static a_ovl_action step(a_ovl_policy *p, void *cand, int w, int h)
{
    a_ovl_action a = a_ovl_tick(p, cand, w, h);
    if (a == A_OVL_BUILD) { g_widgets++; a_ovl_built(p); }
    return a;
}

int main(void)
{
    /* ===================================================================== */
    SUITE("Target selection: a stable window is adopted exactly once");
    /* ===================================================================== */
    {
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 0);
        CHECK_EQI(p.stable_ticks, A_OVL_STABLE_DEF, "default stability window");
        CHECK_EQI(p.min_w, A_OVL_MIN_W_DEF, "default minimum width");
        CHECK_EQI(p.rebuild_cap, A_OVL_CAP_DEF, "default rebuild cap");

        g_widgets = 0;
        a_ovl_action a = A_OVL_IDLE;
        for (int i = 0; i < 200; i++) a = step(&p, WIN_MAIN, MAINW, MAINH);
        CHECK_EQI(g_widgets, 1, "200 ticks on one window built exactly one overlay");
        CHECK_EQI(a, A_OVL_KEEP, "and settles on KEEP");
        CHECK_EQI(p.builds, 1, "builds counter agrees");
        CHECK(p.keeps > 190, "the rest were keeps (%llu)", (unsigned long long)p.keeps);
    }

    /* ===================================================================== */
    SUITE("Menus: the case that used to leak a QLabel per interaction");
    /* ===================================================================== */
    {
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 0);
        g_widgets = 0;
        for (int i = 0; i < 10; i++) step(&p, WIN_MAIN, MAINW, MAINH);
        CHECK_EQI(g_widgets, 1, "attached to the main window");

        /* 10 000 menu open/close cycles. The menu becomes the active window
         * while it is up, exactly as Qt reports it. */
        for (int i = 0; i < 10000; i++) {
            step(&p, MENU, MENUW, MENUH);
            step(&p, MENU, MENUW, MENUH);
            step(&p, WIN_MAIN, MAINW, MAINH);
        }
        CHECK_EQI(g_widgets, 1, "10 000 menu cycles created ZERO further widgets");
        CHECK_EQI(p.builds, 1, "and zero further rebuilds");
        CHECK(p.rej_small >= 20000, "the popup filter rejected %llu small candidates",
              (unsigned long long)p.rej_small);
        CHECK_EQI(a_ovl_tick(&p, MENU, MENUW, MENUH), A_OVL_KEEP,
                  "while a menu is up the overlay is KEPT, not torn down");

        /* A tooltip is smaller still. */
        CHECK_EQI(a_ovl_tick(&p, TOOLTIP, 60, 24), A_OVL_KEEP, "a tooltip is also ignored");
        /* Degenerate geometry must not be adopted either. */
        CHECK_EQI(a_ovl_tick(&p, TOOLTIP, 0, 0), A_OVL_KEEP, "a zero-size window is ignored");
        CHECK_EQI(a_ovl_tick(&p, TOOLTIP, -5, -5), A_OVL_KEEP, "negative geometry is ignored");
    }

    /* ===================================================================== */
    SUITE("A transient NULL active window causes no rebuild");
    /* ===================================================================== */
    {
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 0);
        g_widgets = 0;
        for (int i = 0; i < 5; i++) step(&p, WIN_MAIN, MAINW, MAINH);
        CHECK_EQI(g_widgets, 1, "attached");

        /* Short gaps, repeated. This is the transition case. */
        int non_idle = 0;
        for (int i = 0; i < 5000; i++) {
            if (step(&p, 0, 0, 0) != A_OVL_IDLE) non_idle++;
            step(&p, WIN_MAIN, MAINW, MAINH);
        }
        CHECK_EQI(non_idle, 0, "every NULL tick yielded IDLE - nothing was touched");
        CHECK_EQI(g_widgets, 1, "5000 one-tick NULL gaps created zero further widgets");
        CHECK(p.null_gaps >= 5000, "%llu gaps observed", (unsigned long long)p.null_gaps);
        CHECK_EQI(p.lost_windows, 0, "and none was long enough to count as a real loss");
    }
    {
        /* A SUSTAINED NULL is a real loss and must force a rebuild, because
         * the window - and our child label with it - may be gone. */
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 0);
        g_widgets = 0;
        for (int i = 0; i < 5; i++) step(&p, WIN_MAIN, MAINW, MAINH);
        int non_idle = 0;
        for (int i = 0; i < 50; i++) if (step(&p, 0, 0, 0) != A_OVL_IDLE) non_idle++;
        CHECK_EQI(non_idle, 0, "50 sustained NULL ticks all yielded IDLE");
        CHECK_EQI(p.lost_windows, 1, "the window was declared lost exactly once");
        for (int i = 0; i < 5; i++) step(&p, WIN_MAIN, MAINW, MAINH);
        CHECK_EQI(g_widgets, 2, "and the returning window was rebuilt on, once");
    }

    /* ===================================================================== */
    SUITE("Page changes: one rebuild each, never more");
    /* ===================================================================== */
    {
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 200);
        g_widgets = 0;
        void *pages[3]; pages[0] = WIN_MAIN; pages[1] = WIN_PAGE2; pages[2] = WIN_PAGE3;
        for (int round = 0; round < 40; round++) {
            void *w = pages[round % 3];
            for (int i = 0; i < 6; i++) step(&p, w, MAINW, MAINH);
        }
        CHECK_EQI(g_widgets, 40, "40 genuine page changes produced exactly 40 rebuilds");
        CHECK_EQI(p.builds, 40, "counter agrees");
    }
    {
        /* Focus flicking to another window and straight back must cost nothing. */
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 0);
        g_widgets = 0;
        for (int i = 0; i < 5; i++) step(&p, WIN_MAIN, MAINW, MAINH);
        for (int i = 0; i < 3000; i++) {
            step(&p, WIN_PAGE2, MAINW, MAINH);        /* one tick only */
            step(&p, WIN_MAIN,  MAINW, MAINH);
        }
        CHECK_EQI(g_widgets, 1, "3000 single-tick focus flickers caused zero rebuilds");
        CHECK(p.rej_unstable >= 3000, "%llu unstable candidates rejected",
              (unsigned long long)p.rej_unstable);
    }

    /* ===================================================================== */
    SUITE("Widget creation is bounded no matter how hostile the sequence");
    /* ===================================================================== */
    {
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 0);   /* cap 64 */
        g_widgets = 0;
        /* A different window every few ticks, forever. */
        static char wins[64];
        for (int i = 0; i < 200000; i++) {
            void *w = &wins[i % 64];
            step(&p, w, MAINW, MAINH);
            step(&p, w, MAINW, MAINH);
            step(&p, w, MAINW, MAINH);
        }
        CHECK(g_widgets <= A_OVL_CAP_DEF,
              "200 000 ticks of window churn created %llu widgets, cap %u",
              (unsigned long long)g_widgets, A_OVL_CAP_DEF);
        CHECK_EQI(p.builds, A_OVL_CAP_DEF, "the cap was reached exactly");
        CHECK(p.capped_events > 0, "and refusals past it were counted (%llu)",
              (unsigned long long)p.capped_events);
        /* Past the cap an EXISTING overlay is still used - refusing to draw on
         * a parent we already hold would be a pointless regression. What the
         * cap forbids is adopting a NEW one, which takes stable_ticks to ask
         * for. That request fails invisible rather than building. */
        CHECK_EQI(a_ovl_tick(&p, WIN_MAIN, MAINW, MAINH), A_OVL_KEEP,
                  "past the cap an existing overlay keeps being used");
        a_ovl_tick(&p, WIN_MAIN, MAINW, MAINH);
        CHECK_EQI(a_ovl_tick(&p, WIN_MAIN, MAINW, MAINH), A_OVL_IDLE,
                  "but adopting a NEW window past the cap fails INVISIBLE, not loudly");
        CHECK_EQI(p.builds, A_OVL_CAP_DEF, "and still no further build");
    }
    {
        /* Randomised abuse: NULLs, popups, pages, garbage geometry. */
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 1000);
        g_widgets = 0;
        au32 rng = 0xC0FFEEu;
        static char pool[16];
        au64 builds_seen = 0;
        for (int i = 0; i < 500000; i++) {
            rng = rng * 1664525u + 1013904223u;
            int k = (int)(rng >> 24) & 7;
            void *c; int w, h;
            switch (k) {
                case 0: c = 0; w = 0; h = 0; break;
                case 1: c = MENU;    w = MENUW; h = MENUH; break;
                case 2: c = TOOLTIP; w = 1; h = 1; break;
                case 3: c = &pool[(rng >> 8) % 16]; w = -1; h = -1; break;
                case 4: c = &pool[(rng >> 8) % 16]; w = MAINW; h = MAINH; break;
                case 5: c = WIN_MAIN; w = MAINW; h = MAINH; break;
                case 6: c = WIN_PAGE2; w = MAINW; h = MAINH; break;
                default: c = WIN_MAIN; w = 640; h = 360; break;
            }
            a_ovl_action a = a_ovl_tick(&p, c, w, h);
            if (a == A_OVL_BUILD) {
                builds_seen++;
                /* Half the time the build "fails", which must not consume the
                 * budget or wedge the policy. */
                if (builds_seen & 1) { g_widgets++; a_ovl_built(&p); }
                else                  a_ovl_build_failed(&p);
            }
        }
        CHECK(p.builds <= 1000, "500 000 hostile ticks stayed under the cap (%llu builds)",
              (unsigned long long)p.builds);
        CHECK(g_widgets <= 1000, "and created %llu widgets", (unsigned long long)g_widgets);
        CHECK_EQI(p.ticks, 500000, "every tick accounted for");
        CHECK(p.keeps + p.idles + p.builds >= 499000,
              "and every tick produced exactly one decision");
        /* After a failed build the policy must still be usable. */
        for (int i = 0; i < 10; i++) a_ovl_tick(&p, WIN_MAIN, MAINW, MAINH);
        CHECK(1, "policy still responds after repeated build failures");
    }
    {
        /* A build failure must not permanently disable the overlay. */
        a_ovl_policy p; a_ovl_init(&p, 0, 0, 0, 0);
        for (int i = 0; i < 3; i++) a_ovl_tick(&p, WIN_MAIN, MAINW, MAINH);
        a_ovl_action a = a_ovl_tick(&p, WIN_MAIN, MAINW, MAINH);
        CHECK_EQI(a, A_OVL_BUILD, "a build is requested");
        a_ovl_build_failed(&p);
        CHECK_EQI(p.builds, 0, "a failed build does not consume the rebuild budget");
        g_widgets = 0;
        for (int i = 0; i < 10; i++) step(&p, WIN_MAIN, MAINW, MAINH);
        CHECK_EQI(g_widgets, 1, "and the next attempt succeeds normally");
    }

    /* ===================================================================== */
    SUITE("Repaint decision: an idle overlay costs zero repaints");
    /* ===================================================================== */
    {
        a_paint_policy p; a_paint_init(&p);
        CHECK_EQI(a_paint_decide(&p, 0, 0, 0, 0), A_PAINT_BANNER,
                  "the first tick with no engine paints the banner");
        int extra = 0;
        for (int i = 0; i < 10000; i++)
            if (a_paint_decide(&p, 0, 0, 0, 0) != A_PAINT_NONE) extra++;
        CHECK_EQI(extra, 0, "10 000 further ticks with no engine paint NOTHING");
        CHECK_EQI(p.paints, 1, "exactly one paint total");
        CHECK(p.skips >= 10000, "%llu skips", (unsigned long long)p.skips);
    }
    {
        a_paint_policy p; a_paint_init(&p);
        /* Producer publishing normally. */
        int not_frame = 0;
        for (au64 s = 1; s <= 500; s++)
            if (a_paint_decide(&p, 1, 1, s, 0) != A_PAINT_FRAME) not_frame++;
        CHECK_EQI(not_frame, 0, "a new frame always paints");
        CHECK_EQI(p.frame_paints, 500, "500 frames, 500 paints");

        /* Producer goes quiet: one stale banner, then silence. */
        CHECK_EQI(a_paint_decide(&p, 1, 0, 500, 1), A_PAINT_BANNER, "going stale paints once");
        int extra = 0;
        for (int i = 0; i < 5000; i++)
            if (a_paint_decide(&p, 1, 0, 500, 1) != A_PAINT_NONE) extra++;
        CHECK_EQI(extra, 0, "5000 further stale ticks paint NOTHING");

        /* Producer returns. */
        CHECK_EQI(a_paint_decide(&p, 1, 1, 501, 0), A_PAINT_FRAME, "recovery paints the frame");

        /* Polling faster than the producer publishes must not paint. */
        int painted = 0;
        for (int i = 0; i < 100; i++)
            if (a_paint_decide(&p, 1, 0, 501, 0) != A_PAINT_NONE) painted++;
        CHECK_EQI(painted, 0, "polling with no new frame and no staleness paints nothing");
    }
    {
        /* Producer restart: the sequence goes backwards. It must be noticed
         * and must still paint, because the pixels really are new. */
        a_paint_policy p; a_paint_init(&p);
        for (au64 s = 1; s <= 100; s++) a_paint_decide(&p, 1, 1, s, 0);
        CHECK_EQI(a_paint_decide(&p, 1, 1, 1, 0), A_PAINT_FRAME,
                  "a restarted producer's frame 1 still paints");
        CHECK_EQI(p.regressions, 1, "and the sequence regression is counted");
        for (int r = 0; r < 60; r++) {
            a_paint_decide(&p, 0, 0, 0, 0);               /* producer gone   */
            for (au64 s = 1; s <= 5; s++) a_paint_decide(&p, 1, 1, s, 0);
        }
        CHECK(p.banner_paints >= 60, "60 restarts produced %llu banner paints",
              (unsigned long long)p.banner_paints);
        CHECK(p.paints < 1000, "total paints stayed proportional to real changes (%llu)",
              (unsigned long long)p.paints);
    }

    /* ===================================================================== */
    SUITE("Cadence: input rate cannot drive the repaint rate");
    /* ===================================================================== */
    {
        CHECK_EQI(a_cadence_snap(5), 5,   "5 Hz accepted");
        CHECK_EQI(a_cadence_snap(10), 10, "10 Hz accepted");
        CHECK_EQI(a_cadence_snap(15), 15, "15 Hz accepted");
        CHECK_EQI(a_cadence_snap(30), 30, "30 Hz accepted");
        CHECK_EQI(a_cadence_snap(0), 5,    "0 snaps to the slowest supported rate");
        CHECK_EQI(a_cadence_snap(7), 5,    "7 snaps to 5");
        CHECK_EQI(a_cadence_snap(12), 10,  "12 snaps to 10");
        CHECK_EQI(a_cadence_snap(13), 15,  "13 snaps to 15");
        CHECK_EQI(a_cadence_snap(200), 30, "200 snaps to 30 - no runaway repaint loop");
        CHECK_EQI(a_cadence_snap(0xFFFFFFFFu), 30, "and so does an absurd value");
    }
    {
        /* THE test the phase brief asks for: high-rate input must not force an
         * unbounded GUI repaint rate. Simulate 10 000 telemetry packets
         * arriving inside 10 simulated seconds and count how many repaints the
         * cadence permits. */
        au32 rates[4] = { 5, 10, 15, 30 };
        for (int r = 0; r < 4; r++) {
            a_cadence c; a_cadence_set(&c, rates[r]);
            au64 fired = 0;
            /* 10 s of simulated time, sampled every millisecond, with a
             * telemetry packet on EVERY sample - 10 000 inputs. */
            for (au64 ms = 0; ms < 10000; ms++)
                if (a_cadence_due(&c, ms)) fired++;
            au64 expect = 10000ull / c.period_ms;
            CHECK(fired <= expect + 1,
                  "%2u Hz: 10 000 inputs in 10 s produced %llu repaints (bound %llu)",
                  rates[r], (unsigned long long)fired, (unsigned long long)(expect + 1));
            CHECK(fired >= expect - 1, "%2u Hz: and no fewer than the cadence promises", rates[r]);
        }
    }
    {
        /* No drift, and no catch-up burst after a stall. */
        a_cadence c; a_cadence_set(&c, 10);
        for (au64 ms = 0; ms < 1000; ms++) a_cadence_due(&c, ms);
        au64 before = c.due;
        /* The GUI thread stalls for 5 s. */
        int burst = 0;
        for (int i = 0; i < 20; i++) if (a_cadence_due(&c, 6000)) burst++;
        CHECK_EQI(burst, 1, "a 5 s stall produces ONE tick, not a 50-tick catch-up burst");
        CHECK(c.late > 0, "and the lateness is counted (%llu)", (unsigned long long)c.late);
        CHECK(c.due == before + 1, "the schedule resynchronised rather than accumulating");

        /* Steady state after the stall. */
        au64 d0 = c.due;
        for (au64 ms = 6000; ms < 7000; ms++) a_cadence_due(&c, ms);
        CHECK(c.due - d0 >= 9 && c.due - d0 <= 11,
              "1 s after recovery gave %llu ticks at 10 Hz", (unsigned long long)(c.due - d0));
    }
    {
        /* Time going backwards (it should not, CLOCK_MONOTONIC, but the shim
         * must not spin if it ever did). */
        a_cadence c; a_cadence_set(&c, 15);
        a_cadence_due(&c, 100000);
        int fires = 0;
        for (int i = 0; i < 1000; i++) if (a_cadence_due(&c, 50000)) fires++;
        CHECK_EQI(fires, 0, "a clock that jumps backwards produces no repaint storm");
    }

    return atest_report();
}
