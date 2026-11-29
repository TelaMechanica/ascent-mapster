/* test_vis_policy.c -- the map must not vanish while the aircraft is flying.
 *
 * Reported from the bench: "map disappears when you arm or disarm. Also
 * intermittently appears and disappears while flying. Very frustrating."
 *
 * The cause was not a leak or a latch -- both of those were real, were found and
 * were fixed. It was the detector working exactly as designed on an input it was
 * never meant to classify: it infers "a stock menu opened" from a sudden rise in
 * visible widgets, and arming puts the stock arm-state furniture up in one
 * batch, which is the same shape.
 */
#include "atest.h"
#include "../src/ascent_vis_policy.h"

static a_vis_input base(void)
{
    a_vis_input in;
    memset(&in, 0, sizeof in);
    in.baseline_set = 1;
    in.ref = 60;
    in.foreign = 60;
    in.now_ms = 100000;
    in.manual = A_VIS_MANUAL_AUTO;
    return in;
}

static a_vis_output run(a_vis_input in)
{
    a_vis_output out;
    memset(&out, 0, sizeof out);
    a_vis_decide(&in, &out);
    return out;
}

/* ---- the reported bug ---------------------------------------------------- */

static void test_arming_burst_no_longer_hides_the_map(void)
{
    a_vis_input in = base();
    in.foreign = 60 + 40;            /* the arm-state furniture, all at once */
    in.flight_known = 1; in.armed = 1; in.flight_age_ms = 200;
    a_vis_output out = run(in);
    CHECK_EQI(out.visible, 1, "out.visible");
    CHECK_EQI(out.armed_gate, 1, "out.armed_gate");
    CHECK_EQI(out.stock_open, 0, "out.stock_open");
}

static void test_the_reference_follows_while_armed(void)
{
    /* Without this the arm-time burst is still above the reference at disarm and
     * reads as a menu that had been open for the whole flight. */
    a_vis_input in = base();
    in.foreign = 140;
    in.flight_known = 1; in.armed = 1; in.flight_age_ms = 100;
    CHECK_EQI((int)run(in).ref, 140, "(int)run(in).ref");
}

static void test_a_small_burst_in_flight_is_also_ignored(void)
{
    a_vis_input in = base();
    in.foreign = 60 + A_VIS_OPEN_DELTA_DEF;   /* exactly at the threshold */
    in.flight_known = 1; in.armed = 1; in.flight_age_ms = 0;
    CHECK_EQI(run(in).visible, 1, "run(in).visible");
}

/* ---- unknown armed state must NOT mean armed ----------------------------- */

static void test_no_flight_reading_falls_back_to_the_heuristic(void)
{
    a_vis_input in = base();
    in.foreign = 60 + 40;
    in.flight_known = 0;                 /* nothing published at all */
    a_vis_output out = run(in);
    CHECK_EQI(out.visible, 0, "out.visible");            /* heuristic hides, as before */
    CHECK_EQI(out.armed_gate, 0, "out.armed_gate");
}

static void test_a_stale_reading_falls_back_to_the_heuristic(void)
{
    a_vis_input in = base();
    in.foreign = 60 + 40;
    in.flight_known = 1; in.armed = 1;
    in.flight_age_ms = A_VIS_FLIGHT_STALE_MS + 1;   /* two missed heartbeats */
    a_vis_output out = run(in);
    CHECK_EQI(out.visible, 0, "out.visible");
    CHECK_EQI(out.armed_gate, 0, "out.armed_gate");
    CHECK_EQI(a_vis_armed_now(&in), 0, "a_vis_armed_now(&in)");
}

static void test_a_fresh_disarmed_reading_uses_the_heuristic(void)
{
    a_vis_input in = base();
    in.foreign = 60 + 40;
    in.flight_known = 1; in.armed = 0; in.flight_age_ms = 50;
    CHECK_EQI(run(in).visible, 0, "run(in).visible");
}

static void test_exactly_at_the_staleness_edge_is_still_trusted(void)
{
    a_vis_input in = base();
    in.flight_known = 1; in.armed = 1;
    in.flight_age_ms = A_VIS_FLIGHT_STALE_MS;
    CHECK_EQI(a_vis_armed_now(&in), 1, "a_vis_armed_now(&in)");
}

/* ---- the heuristic itself is unchanged ----------------------------------- */

static void test_a_menu_still_hides_the_map_on_the_ground(void)
{
    a_vis_input in = base();
    in.foreign = 60 + A_VIS_OPEN_DELTA_DEF;
    a_vis_output out = run(in);
    CHECK_EQI(out.visible, 0, "out.visible");
    CHECK_EQI(out.stock_open, 1, "out.stock_open");
}

static void test_closing_the_menu_shows_the_map_again(void)
{
    a_vis_input in = base();
    in.stock_open = 1;
    in.foreign = in.ref + A_VIS_CLOSE_SLACK_DEF;
    a_vis_output out = run(in);
    CHECK_EQI(out.visible, 1, "out.visible");
    CHECK_EQI(out.stock_open, 0, "out.stock_open");
}

static void test_slow_drift_never_accumulates_into_a_hide(void)
{
    a_vis_input in = base();
    au64 ref = 60;
    for (int cycle = 0; cycle < 40; cycle++) {
        in.ref = ref;
        in.foreign = ref + 3;            /* the per-cycle residue */
        a_vis_output out = run(in);
        CHECK_EQI(out.visible, 1, "out.visible");
        ref = out.ref;
    }
}

/* ---- the five-second stopgap -------------------------------------------- */

static void test_the_backstop_is_five_seconds_and_is_enforced(void)
{
    CHECK_EQI((int)A_VIS_MAX_HIDE_MS_DEF, 5000, "(int)A_VIS_MAX_HIDE_MS_DEF");

    a_vis_input in = base();
    in.stock_open = 1;
    in.foreign = 200;                     /* still way above the reference */
    in.open_since_ms = 100000;

    in.now_ms = 100000 + 4999;            /* just inside */
    a_vis_output out = run(in);
    CHECK_EQI(out.visible, 0, "out.visible");
    CHECK_EQI(out.resync, 0, "out.resync");

    in.now_ms = 100000 + 5001;            /* just outside */
    out = run(in);
    CHECK_EQI(out.visible, 1, "out.visible");
    CHECK_EQI(out.resync, 1, "out.resync");
}

static void test_the_backstop_is_overridable_without_a_rebuild(void)
{
    a_vis_input in = base();
    in.stock_open = 1; in.foreign = 200;
    in.open_since_ms = 1000; in.now_ms = 1000 + 7000;
    in.max_hide_ms = 30000;
    CHECK_EQI(run(in).resync, 0, "run(in).resync");
}

/* ---- the manual escape hatch -------------------------------------------- */

static void test_manual_hide_and_show_beat_every_inference(void)
{
    a_vis_input in = base();
    in.flight_known = 1; in.armed = 1; in.flight_age_ms = 0;
    in.manual = A_VIS_MANUAL_HIDE;
    CHECK_EQI(run(in).visible, 0, "run(in).visible");         /* armed does not override the operator */

    in = base();
    in.foreign = 500;                     /* a menu is unmistakably open */
    in.manual = A_VIS_MANUAL_SHOW;
    CHECK_EQI(run(in).visible, 1, "run(in).visible");
}

static void test_auto_is_the_default_and_the_resting_state(void)
{
    CHECK_EQI(A_VIS_MANUAL_AUTO, 0, "A_VIS_MANUAL_AUTO");       /* a zeroed struct is AUTO */
    a_vis_input in;
    memset(&in, 0, sizeof in);
    CHECK_EQI(in.manual, A_VIS_MANUAL_AUTO, "in.manual");
}

/* ---- learning ------------------------------------------------------------ */

static void test_nothing_hides_while_the_baseline_is_still_being_learned(void)
{
    a_vis_input in = base();
    in.baseline_set = 0;
    in.foreign = 500;
    CHECK_EQI(run(in).visible, 1, "run(in).visible");
}

int main(void)
{
    SUITE("vis_policy");
    test_arming_burst_no_longer_hides_the_map();
    test_the_reference_follows_while_armed();
    test_a_small_burst_in_flight_is_also_ignored();
    test_no_flight_reading_falls_back_to_the_heuristic();
    test_a_stale_reading_falls_back_to_the_heuristic();
    test_a_fresh_disarmed_reading_uses_the_heuristic();
    test_exactly_at_the_staleness_edge_is_still_trusted();
    test_a_menu_still_hides_the_map_on_the_ground();
    test_closing_the_menu_shows_the_map_again();
    test_slow_drift_never_accumulates_into_a_hide();
    test_the_backstop_is_five_seconds_and_is_enforced();
    test_the_backstop_is_overridable_without_a_rebuild();
    test_manual_hide_and_show_beat_every_inference();
    test_auto_is_the_default_and_the_resting_state();
    test_nothing_hides_while_the_baseline_is_still_being_learned();
    return atest_report();
}
