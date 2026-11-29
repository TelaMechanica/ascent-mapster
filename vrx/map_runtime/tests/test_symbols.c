/* test_symbols.c — affiliation classification. Links the PRODUCTION module. */
#include "atest.h"
#include "../src/ascent_symbols.h"

static const char *shape_name(a_shape s){
    switch(s){case A_SHAPE_CIRCLE:return "CIRCLE(generic)";case A_SHAPE_RECT:return "RECT(friend)";
    case A_SHAPE_SQUARE:return "SQUARE(neutral)";case A_SHAPE_DIAMOND:return "DIAMOND(hostile)";
    default:return "QUATREFOIL(unknown)";} }

int main(void)
{
    SUITE("CoT affiliation classification (red-team P1-4 / F-COT-3)");

    struct { const char *type; a_affil aff; a_shape shape; const char *why; } T[] = {
      {"a-f-G-U-C", A_AFF_FRIEND,  A_SHAPE_RECT,       "friend"},
      {"a-h-G",     A_AFF_HOSTILE, A_SHAPE_DIAMOND,    "hostile"},
      {"a-s-G",     A_AFF_SUSPECT, A_SHAPE_DIAMOND,    "suspect (distinct from hostile by colour+dash)"},
      {"a-n-G",     A_AFF_NEUTRAL, A_SHAPE_SQUARE,     "neutral"},
      {"a-u-G",     A_AFF_UNKNOWN, A_SHAPE_QUATREFOIL, "unknown"},
      {"a-p-G",     A_AFF_PENDING, A_SHAPE_QUATREFOIL, "pending is NOT friendly"},
      {"a-a-G",     A_AFF_ASSUMED, A_SHAPE_RECT,       "assumed friend"},
      {"a-j-G",     A_AFF_JOKER,   A_SHAPE_DIAMOND,    "JOKER is hostile-acting, not friendly"},
      {"a-k-G",     A_AFF_FAKER,   A_SHAPE_DIAMOND,    "FAKER is hostile-acting, not friendly"},
      {"a-o-G",     A_AFF_NONE,    A_SHAPE_QUATREFOIL, "none-specified is NOT friendly"},
      {"a-x-G",     A_AFF_OTHER,   A_SHAPE_QUATREFOIL, "other is NOT friendly"},
      {"b-m-p-s-p-i",A_AFF_GENERIC,A_SHAPE_CIRCLE,     "ATAK point-of-interest: no affiliation at all"},
      {"t-x-takp-v", A_AFF_GENERIC,A_SHAPE_CIRCLE,     "tasking type carries no affiliation"},
      {"r-c-c",      A_AFF_GENERIC,A_SHAPE_CIRCLE,     "reply type carries no affiliation"},
      {"c-l-e",      A_AFF_GENERIC,A_SHAPE_CIRCLE,     "capability type carries no affiliation"},
      {"a-f-A-M-F-Q",A_AFF_FRIEND, A_SHAPE_RECT,       "friendly air track"},
      {"A-H-G",      A_AFF_HOSTILE,A_SHAPE_DIAMOND,    "uppercase type"},
      {"a-z-G",      A_AFF_UNKNOWN,A_SHAPE_QUATREFOIL, "unrecognised 'a-' affiliation -> unknown"},
      {"a-foo-G",    A_AFF_UNKNOWN,A_SHAPE_QUATREFOIL, "multi-char affiliation field is malformed -> unknown"},
      {"",           A_AFF_GENERIC,A_SHAPE_CIRCLE,     "empty type"},
      {"a",          A_AFF_GENERIC,A_SHAPE_CIRCLE,     "bare 'a'"},
      {"a-",         A_AFF_GENERIC,A_SHAPE_CIRCLE,     "'a-' with nothing after it"},
    };
    int no_false_friendly = 1;
    for (unsigned i=0;i<sizeof(T)/sizeof(T[0]);i++){
        a_affil a = a_sym_affil(T[i].type);
        a_sym_style s = a_sym_style_for(a);
        CHECK(a==T[i].aff && s.shape==T[i].shape, "%-12s -> %-8s %-20s  (%s)",
              T[i].type[0]?T[i].type:"(empty)", a_sym_affil_name(a), shape_name(s.shape), T[i].why);
        /* The pre-fix defect: anything unrecognised rendered as a FRIENDLY frame. */
        if (s.shape==A_SHAPE_RECT && a!=A_AFF_FRIEND && a!=A_AFF_ASSUMED) no_false_friendly = 0;
    }
    CHECK(no_false_friendly, "NO type renders as a friendly frame unless it IS friendly");
    CHECK(a_sym_affil(NULL)==A_AFF_GENERIC, "NULL type is safe");

    SUITE("Shape and colour cannot diverge");
    {
        /* The pre-fix bug was two independent fall-throughs. Verify one
         * function produces both, and that the pairing is consistent. */
        int consistent = 1;
        for (int a=0; a<A_AFF__COUNT; a++){
            a_sym_style s1 = a_sym_style_for((a_affil)a);
            a_sym_style s2 = a_sym_style_for((a_affil)a);
            if (s1.shape!=s2.shape || s1.color!=s2.color || s1.dashed!=s2.dashed) consistent=0;
            /* a friendly-blue colour must never appear on a non-friendly shape */
            if (s1.color==0xFF40A8FF && s1.shape!=A_SHAPE_RECT) consistent=0;
            /* a hostile-red colour must never appear on a non-diamond */
            if (s1.color==0xFFFF4040 && s1.shape!=A_SHAPE_DIAMOND) consistent=0;
        }
        CHECK(consistent, "every affiliation has one stable, self-consistent style");
        CHECK(a_sym_style_for(A_AFF_SUSPECT).color != a_sym_style_for(A_AFF_HOSTILE).color,
              "SUSPECT is visually distinct from HOSTILE (pre-fix they were identical)");
        CHECK(a_sym_style_for(A_AFF_SUSPECT).dashed == 1, "SUSPECT is drawn dashed");
        CHECK(a_sym_style_for(A_AFF_HOSTILE).dashed == 0, "HOSTILE is drawn solid");
        CHECK(a_sym_style_for(A_AFF_ASSUMED).dashed == 1, "ASSUMED FRIEND is drawn dashed");
        CHECK(a_sym_style_for(A_AFF_GENERIC).shape == A_SHAPE_CIRCLE,
              "the generic fallback is a non-military circle, not a military frame");
    }

    SUITE("Battle dimension");
    CHECK(a_sym_dimension("a-f-G-U-C")=='G', "ground dimension from an 'a-' type");
    CHECK(a_sym_dimension("a-h-A-M-F")=='A', "air dimension");
    CHECK(a_sym_dimension("a-f-S")=='S', "sea dimension");
    CHECK(a_sym_dimension("a-f-g")=='G', "lowercase dimension uppercased");
    CHECK(a_sym_dimension("a-f")==0, "no dimension present");
    CHECK(a_sym_dimension("a-f-")==0, "empty dimension");
    CHECK(a_sym_dimension("b-m-p-s-p-i")==0,
          "a non-affiliation type yields NO dimension cue (pre-fix it produced 'p')");
    CHECK(a_sym_dimension("a-f-9")==0, "non-letter dimension rejected");
    CHECK(a_sym_dimension(NULL)==0, "NULL is safe");

        /* ---- TAK teams ---------------------------------------------------- */
    /* A contact with a team draws as a team-coloured circle, which is how ATAK
     * draws one. The fourteen names are from ATAK's own squad_values array. */
    {
        au32 c = 0;
        CHECK(a_sym_team_color("Cyan", &c) && c == 0xFF00FFFFu,
              "Cyan is the team colour on the wire from a real handset");
        CHECK(a_sym_team_color("Dark Blue", &c) && c == 0xFF000080u,
              "a two-word team name matches");
        CHECK(a_sym_team_color("darkblue", &c) && c == 0xFF000080u,
              "and matches without the space");
        CHECK(a_sym_team_color("DARK BLUE", &c) && c == 0xFF000080u,
              "and regardless of case");
        /* All fourteen must resolve; a missing one silently demotes a team
         * member to a 2525 symbol, which looks like a decode failure. */
        static const char *ALL[] = { "White","Yellow","Orange","Magenta","Red",
            "Maroon","Purple","Dark Blue","Blue","Cyan","Teal","Green",
            "Dark Green","Brown" };
        int n = 0;
        for (unsigned i = 0; i < sizeof ALL / sizeof ALL[0]; i++)
            if (a_sym_team_color(ALL[i], &c)) n++;
        CHECK_EQI(n, 14, "every ATAK team name resolves to a colour");

        /* An unknown name gets NO colour. Inventing one would draw a contact
         * in a shade that means a different team to the operator. */
        CHECK(!a_sym_team_color("Chartreuse", &c), "an unknown team has no colour");
        CHECK(!a_sym_team_color("", &c), "an empty team has no colour");
        CHECK(!a_sym_team_color(0, &c), "a null team has no colour");
    }

return atest_report();
}
