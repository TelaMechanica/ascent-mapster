/* test_render.c — drawing primitives, labels and the projection fix.
 * Links the PRODUCTION module. Run under ASan: any out-of-bounds write from a
 * label, symbol or off-screen object is a hard failure, not a judgement call.
 */
#include "atest.h"
#include <math.h>
#include "../src/ascent_render.h"

#define W 600
#define H 340
/* Guard bands either side of the canvas. ASan catches overflow, and the
 * guard check catches an overflow that happens to stay inside the allocation. */
#define GUARD 4096
static au32 *BLOCK, *PX;

static void reset(void){ for (au32 i=0;i<GUARD*2+W*H;i++) BLOCK[i]=0xDEADBEEF; }
static int guards_intact(void){
    for (au32 i=0;i<GUARD;i++) if (BLOCK[i]!=0xDEADBEEF) return 0;
    for (au32 i=0;i<GUARD;i++) if (BLOCK[GUARD+W*H+i]!=0xDEADBEEF) return 0;
    return 1;
}
static au32 npix(au32 c){ au32 n=0; for(au32 i=0;i<W*H;i++) if(PX[i]==c) n++; return n; }

int main(void)
{
    BLOCK = malloc((GUARD*2+W*H)*4);
    PX = BLOCK + GUARD;
    a_canvas cv = { PX, W, H };

    SUITE("Render: clipping and buffer safety");
    reset();
    a_px(&cv, -1, -1, 0x01); a_px(&cv, W, H, 0x01);
    a_px(&cv, -100000, 5, 0x01); a_px(&cv, 5, 100000, 0x01);
    a_px(&cv, W-1, H-1, 0xAB);
    CHECK(guards_intact(), "a_px clips every out-of-range coordinate");
    CHECK_EQI(npix(0xAB), 1, "the in-range pixel was written");

    reset();
    a_rect(&cv, -500, -500, 2000, 2000, 0x11);
    CHECK(guards_intact(), "a_rect spanning the whole plane stays in bounds");
    CHECK_EQI(npix(0x11), W*H, "...and fills the canvas exactly");
    reset();
    a_rect(&cv, 10, 10, -5, -5, 0x12);
    CHECK(guards_intact() && npix(0x12)==0, "negative rect dimensions draw nothing");
    reset();
    a_rect(&cv, 2000000000, 2000000000, 100, 100, 0x13);
    CHECK(guards_intact(), "rect at INT_MAX-ish coordinates is safe");

    reset();
    a_line(&cv, -100000, -100000, 100000, 100000, 9, 0x21);
    CHECK(guards_intact(), "a_line across the plane stays in bounds");
    a_line(&cv, 0,0,0,0, 200, 0x22);
    CHECK(guards_intact(), "a degenerate line with a huge pen is clamped");
    reset();
    a_dline(&cv, -50000, 10, 50000, 300, 5, 0x23);
    CHECK(guards_intact(), "a_dline is clipped identically");

    /* a_tri_fill: new in the aircraft-marker change. It writes per pixel over a
     * clipped bounding box, so the clipping and the winding rule are the two
     * things that can silently go wrong -- one overruns, the other draws nothing. */
    reset(); { a_canvas c={PX,W,H};
      a_tri_fill(&c, 10,10, 50,10, 10,50, 0x33u);
      CHECK(guards_intact(), "a_tri_fill stays in bounds");
      CHECK(npix(0x33u) > 700 && npix(0x33u) < 900,
            "a right triangle fills about half its box: %u", npix(0x33u));
      CHECK(PX[20*W+20]==0x33u, "a point inside is filled");
      CHECK(PX[45*W+45]!=0x33u, "a point outside the hypotenuse is not"); }

    reset(); { a_canvas c={PX,W,H};
      a_tri_fill(&c, 50,10, 10,10, 10,50, 0x34u);   /* same points, other winding */
      CHECK(npix(0x34u) > 700 && npix(0x34u) < 900,
            "winding order does not change the fill: %u", npix(0x34u)); }

    reset(); { a_canvas c={PX,W,H};
      a_tri_fill(&c, -4000,-4000, 9000,-4000, -4000,9000, 0x35u);
      CHECK(guards_intact(), "a triangle far larger than the canvas is clipped");
      CHECK(npix(0x35u) > 0, "and still fills the part that is on-canvas"); }

    reset(); { a_canvas c={PX,W,H};
      a_tri_fill(&c, 10,10, 20,20, 30,30, 0x36u);
      CHECK(guards_intact() && npix(0x36u)==0, "a degenerate triangle draws nothing"); }

    reset();
    a_circle(&cv, 0, 0, 100000, 3, 0x31);
    CHECK(guards_intact(), "a_circle with an absurd radius is clamped and clipped");
    a_circle(&cv, -500, -500, 40, 3, 0x32);
    CHECK(guards_intact(), "off-canvas circle is safe");
    a_circle(&cv, 300, 170, 20, 999, 0x33);
    CHECK(guards_intact(), "circle thickness greater than the radius is safe");
    reset();
    a_circle(&cv, 300, 170, 0, 3, 0x34);
    CHECK(guards_intact() && npix(0x34)==0, "zero-radius circle draws nothing");

    SUITE("Render: text safety");
    reset();
    { char big[8192]; memset(big,'W',sizeof big-1); big[sizeof big-1]=0;
      a_text(&cv, -3000, -3000, big, 4000, 8, 0x41, 0x42);
      CHECK(guards_intact(), "8 KB label at scale 8 far off-canvas: in bounds");
      a_text(&cv, W-4, H-4, big, 4000, 4, 0x43, 0);
      CHECK(guards_intact(), "8 KB label starting at the bottom-right corner: in bounds"); }
    reset();
    { /* every byte value must render safely, including control and high bytes */
      char s[257]; for (int i=0;i<256;i++) s[i]=(char)i; s[256]=0;
      a_text(&cv, 5, 5, s, 256, 2, 0x51, 0x52);
      CHECK(guards_intact(), "all 256 byte values render without an overflow"); }
    reset();
    a_text(&cv, 10, 10, NULL, 20, 2, 0x61, 0);
    a_text(&cv, 10, 10, "x", 0, 2, 0x61, 0);
    a_text(&cv, 10, 10, "x", -5, 2, 0x61, 0);
    a_text(&cv, 10, 10, "x", 5, 0, 0x61, 0);
    a_text(&cv, 10, 10, "x", 5, 10000, 0x61, 0);
    CHECK(guards_intact(), "NULL / zero / negative / extreme scale arguments are safe");
    CHECK_EQI(a_text_advance(2), 12, "advance at scale 2");

    SUITE("Render: symbols");
    for (int a = 0; a < A_AFF__COUNT; a++) {
        reset();
        a_draw_symbol(&cv, 300, 170, (a_affil)a, 'G');
        if (!guards_intact()) { CHECK(0, "symbol %d in bounds on-canvas", a); break; }
    }
    CHECK(guards_intact(), "every affiliation symbol draws in bounds on-canvas");
    { int ok = 1;
      int xs[] = {-5000,-100,-20,0,300,W,W+20,W+5000};
      int ys[] = {-5000,-100,-20,0,170,H,H+20,H+5000};
      for (unsigned i=0;i<sizeof xs/sizeof*xs;i++)
        for (unsigned j=0;j<sizeof ys/sizeof*ys;j++)
          for (int a=0;a<A_AFF__COUNT;a++){
            reset(); a_draw_symbol(&cv, xs[i], ys[j], (a_affil)a, 'A');
            if (!guards_intact()) { ok=0; printf("    aff %d at %d,%d\n",a,xs[i],ys[j]); }
          }
      CHECK(ok, "%d affiliations x 64 extreme positions all stay in bounds", A_AFF__COUNT); }
    reset();
    a_draw_symbol(&cv, 300, 170, A_AFF_GENERIC, 'G');
    { au32 generic = npix(a_sym_style_for(A_AFF_GENERIC).color);
      reset(); a_draw_symbol(&cv, 300, 170, A_AFF_FRIEND, 'G');
      au32 friend = npix(a_sym_style_for(A_AFF_FRIEND).color);
      CHECK(generic > 0 && friend > 0, "both generic and friendly symbols draw pixels");
      CHECK(generic != friend, "the generic marker is visually distinct from the friendly frame"); }

    SUITE("Render: heading vector projection (red-team F-PROJ-1)");
    {
        int dx, dy;
        a_heading_vector(0, 38.034, 48, &dx, &dy);
        CHECK(dx == 0 && dy == -48, "north -> straight up (%d,%d)", dx, dy);
        a_heading_vector(18000, 38.034, 48, &dx, &dy);
        CHECK(dx == 0 && dy == 48, "south -> straight down (%d,%d)", dx, dy);
        a_heading_vector(9000, 38.034, 48, &dx, &dy);
        CHECK(dy == 0 && dx == 48, "east -> straight right (%d,%d)", dx, dy);
        a_heading_vector(27000, 38.034, 48, &dx, &dy);
        CHECK(dy == 0 && dx == -48, "west -> straight left (%d,%d)", dx, dy);

        /* 45 deg true at 38.034 N must be drawn steeper than 45 deg on a
         * plate-carree map: displayed angle = atan(1/cos(lat)). */
        a_heading_vector(4500, 38.034, 100, &dx, &dy);
        double disp = atan2((double)dx, (double)-dy) * 180.0 / M_PI;
        double want = atan(1.0 / cos(38.034 * M_PI / 180.0)) * 180.0 / M_PI;
        CHECK_NEAR(disp, want, 1.0, "45 deg true displays at %.2f deg (expected %.2f)", disp, want);
        CHECK(disp > 45.0 + 4.0, "...which is measurably east of a naive 45 deg");

        /* the distortion must grow with latitude */
        a_heading_vector(4500, 60.0, 100, &dx, &dy);
        double disp60 = atan2((double)dx, (double)-dy) * 180.0 / M_PI;
        CHECK(disp60 > disp, "the effect grows with latitude (60N: %.2f > 38N: %.2f)", disp60, disp);
        CHECK_NEAR(disp60, 63.43, 1.0, "at 60 N, 45 deg true displays near 63.4 deg");

        /* length must be preserved at every course */
        int worst = 0;
        for (au32 cd = 0; cd < 36000; cd += 137) {
            a_heading_vector((au16)cd, 38.034, 48, &dx, &dy);
            int len2 = dx*dx + dy*dy;
            int d = len2 - 48*48; if (d < 0) d = -d;
            if (d > worst) worst = d;
        }
        CHECK(worst < 48*48/8, "vector length is preserved at all courses (worst dev %d)", worst);

        /* no crash or absurd output at the extremes */
        a_heading_vector(35999, 89.9, 48, &dx, &dy);
        CHECK(dx*dx+dy*dy <= 48*48*2, "near-pole latitude is clamped, not divergent");
        a_heading_vector(0, -38.034, 48, &dx, &dy);
        CHECK(dx == 0 && dy == -48, "southern hemisphere works");
        a_heading_vector(65535, 38.0, 48, &dx, &dy);
        CHECK(dx*dx+dy*dy <= 48*48*2, "out-of-range course centidegrees are wrapped");
    }

    SUITE("Render: full-canvas operations");
    reset();
    a_fill(&cv, 0x71);
    CHECK(guards_intact() && npix(0x71)==W*H, "a_fill covers exactly the canvas");

    free(BLOCK);
    return atest_report();
}
