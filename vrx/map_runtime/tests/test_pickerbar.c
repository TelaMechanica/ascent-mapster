/* test_pickerbar.c -- VTX Picker bar: bounded parse + screen-pass draw.
 *
 * Links the PRODUCTION module (src/ascent_pickerbar.c) against the real render
 * primitives (src/ascent_render.c), exactly as the shipped AArch64 engine/shim
 * do. No Qt, no framebuffer, no VRX. Run under ASan + UBSan.
 *
 * Control-file cell format: `cell <active 0|1> <icon|-> <nickname...>`.
 */
#include "atest.h"
#include "../src/ascent_pickerbar.h"

#define FW 600u
#define FH 340u
#define ACCENT 0xFFFF2D9Bu

static au64 nonzero(const au32 *v, au32 n){ au64 c=0; for(au32 i=0;i<n;i++) if(v[i]) c++; return c; }
static au64 count_col(const au32 *v, au32 n, au32 col){ au64 c=0; for(au32 i=0;i<n;i++) if(v[i]==col) c++; return c; }
static au32 at(const au32 *v, au32 w, int x, int y){ return v[(au32)y*w+(au32)x]; }

int main(void)
{
    a_pbar_store S;

    SUITE("runtime owner heartbeat");
    {
        const char *t="owner_tick FFFFFFF0\nshow 1\ncell 1 - Hawk Alpha\n";
        a_pbar_parse(&S,t,strlen(t));
        CHECK(a_pbar_owner_fresh(&S,20),"heartbeat survives 32-bit clock wrap");
        CHECK(!a_pbar_owner_fresh(&S,4000),"stale owner cannot authorize display");
        a_pbar_parse(&S,"show 1\n",7);
        CHECK(!a_pbar_owner_fresh(&S,20),"legacy content has no live owner");
    }

    SUITE("pickerbar parse: directives, icon token, rest-of-line nickname");
    {
        au32 n = a_pbar_parse(&S, "cell 1 skull Hawk\n", 0);
        CHECK_EQI(n, 0, "len=0 parses nothing");

        const char *t =
            "# the fleet bar\n"
            "show 1\n"
            "theme 1\n"
            "orient 1\n"
            "accent FF00CCFF\n"
            "geom 100 600 800 120\n"
            "cell 0 eye Hawk Alpha\n"     /* icon + nickname-with-space        */
            "cell 1 skull Night Owl\n";   /* active + icon                     */
        n = a_pbar_parse(&S, t, strlen(t));
        CHECK_EQI(n, 2, "two cells parsed");
        CHECK_EQI(S.show, 1, "visible");
        CHECK_EQI(S.theme, 1, "theme light");
        CHECK_EQI(S.orient, 1, "orient vertical");
        CHECK_EQI(S.accent, 0xFF00CCFFul, "accent parsed");
        CHECK_EQI(S.gx, 100, "geom x");
        CHECK_EQI(S.cell[0].active, 0, "cell0 not active");
        CHECK_EQI(S.cell[0].icon, A_PICON_EYE, "cell0 icon eye");
        CHECK(strcmp(S.cell[0].name, "Hawk Alpha") == 0, "cell0 name keeps the space");
        CHECK_EQI(S.cell[1].active, 1, "cell1 active");
        CHECK_EQI(S.cell[1].icon, A_PICON_SKULL, "cell1 icon skull");
        CHECK(strcmp(S.cell[1].name, "Night Owl") == 0, "cell1 name");
    }

    SUITE("pickerbar parse: icon names, '-' = none, defaults");
    {
        CHECK_EQI(a_pbar_icon_id("bomb"), A_PICON_BOMB, "bomb");
        CHECK_EQI(a_pbar_icon_id("link"), A_PICON_LINK, "link = wifi bars");
        CHECK_EQI(a_pbar_icon_id("wifi"), A_PICON_LINK, "wifi alias");
        CHECK_EQI(a_pbar_icon_id("lightning"), A_PICON_BOLT, "lightning = bolt");
        CHECK_EQI(a_pbar_icon_id("-"), A_PICON_NONE, "dash = none");
        CHECK_EQI(a_pbar_icon_id("wobble"), A_PICON_NONE, "unknown = none");
        a_pbar_parse(&S, "cell 0 - Plain\n", strlen("cell 0 - Plain\n"));
        CHECK_EQI(S.cell[0].icon, A_PICON_NONE, "'-' cell has no icon");
        CHECK(strcmp(S.cell[0].name, "Plain") == 0, "'-' cell keeps name");
        CHECK_EQI(S.accent, (long long)ACCENT, "default accent is magenta");
    }

    SUITE("pickerbar parse: caps and malformed input are safe");
    {
        const char *many =
            "cell 0 - a\ncell 0 - b\ncell 0 - c\ncell 0 - d\ncell 0 - e\n"
            "cell 0 - f\ncell 0 - g\ncell 0 - h\ncell 0 - i\ncell 0 - j\n";
        au32 n = a_pbar_parse(&S, many, strlen(many));
        CHECK_EQI(n, (long long)A_PBAR_MAX_CELLS, "cell count capped");

        const char *lng = "cell 1 bomb ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789\n";
        n = a_pbar_parse(&S, lng, strlen(lng));
        CHECK_EQI(n, 1, "one long cell");
        CHECK(strlen(S.cell[0].name) <= A_PBAR_MAX_NAME, "name truncated to the cap");

        const char *bad =
            "cell x - nope\n"         /* active not 0/1 -> skipped       */
            "wiggle 1 2 3\n"          /* unknown directive -> skipped    */
            "geom 900 900 800 800\n"  /* x+w > 1000 -> rejected          */
            "cell 1 - Good\n";
        n = a_pbar_parse(&S, bad, strlen(bad));
        CHECK_EQI(n, 1, "only the one valid cell");
        CHECK(strcmp(S.cell[0].name, "Good") == 0, "the valid cell survived");
        CHECK_EQI(S.gw, 840, "bad geom left the default w");
    }

    SUITE("pickerbar draw: confined to its rect, active cell gets the accent");
    {
        au32 *view = calloc((size_t)FW * FH, 4);
        a_canvas cv = { view, FW, FH };

        const char *t0 = "show 1\ntheme 0\ncell 0 eye A\ncell 1 skull B\ncell 0 bomb C\n";
        a_pbar_parse(&S, t0, strlen(t0));
        S.cell[1].active = 1;
        a_pbar_draw(&S, &cv, FW, FH, 0);

        CHECK(nonzero(view, FW * FH) > 0, "the bar drew something");
        CHECK_EQI((long long)at(view, FW, 0, 0), 0, "top-left corner untouched");
        au64 accent_active = count_col(view, FW * FH, ACCENT);
        CHECK(accent_active > 20, "active cell paints the accent (left bar + border)");

        for (au32 i = 0; i < FW * FH; i++) view[i] = 0;
        S.cell[1].active = 0;
        a_pbar_draw(&S, &cv, FW, FH, 0);
        CHECK_EQI((long long)count_col(view, FW * FH, ACCENT), 0,
                  "no active cell -> no accent pixels");
        CHECK(nonzero(view, FW * FH) > 0, "cells + icons still drew");

        for (au32 i = 0; i < FW * FH; i++) view[i] = 0;
        S.show = 0;
        a_pbar_draw(&S, &cv, FW, FH, 0);
        CHECK_EQI((long long)nonzero(view, FW * FH), 0, "show=0 draws nothing");

        free(view);
    }

    SUITE("pickerbar draw: vertical orientation renders");
    {
        au32 *view = calloc((size_t)FW * FH, 4);
        a_canvas cv = { view, FW, FH };
        const char *tv = "orient 1\ngeom 60 120 300 560\n"
                         "cell 0 eye A\ncell 1 bomb B\ncell 0 link C\n";
        a_pbar_parse(&S, tv, strlen(tv));
        a_pbar_draw(&S, &cv, FW, FH, 0);
        CHECK(nonzero(view, FW * FH) > 0, "vertical bar drew");
        CHECK(count_col(view, FW * FH, ACCENT) > 20, "vertical active cell accented");
        free(view);
    }

    SUITE("pickerbar: baked glyph styles");
    {
        CHECK_EQI(a_pbar_icon_style_id("vector"), A_PBAR_STYLE_VECTOR, "vector = 0");
        CHECK(a_pbar_icon_style_id("military") != A_PBAR_STYLE_VECTOR, "military resolves to a baked style");
        CHECK(a_pbar_icon_style_id("sadgirl") != A_PBAR_STYLE_VECTOR, "sadgirl resolves");
        CHECK_EQI(a_pbar_icon_style_id("nope"), A_PBAR_STYLE_VECTOR, "unknown style -> vector");

        const char *t = "iconstyle military\ngeom 20 400 960 250\n"
                        "cell 0 skull X\ncell 1 bomb Y\ncell 0 link Z\n";
        a_pbar_parse(&S, t, strlen(t));
        CHECK(S.iconstyle != A_PBAR_STYLE_VECTOR, "iconstyle parsed from the control file");

        au32 *view = calloc((size_t)FW * FH, 4);
        a_canvas cv = { view, FW, FH };
        a_pbar_draw(&S, &cv, FW, FH, 0);   /* baked blit must not overrun (ASan) */
        CHECK(nonzero(view, FW * FH) > 0, "baked-style bar drew");
        free(view);
    }

    SUITE("pickerbar: pending cell blinks (switch cooldown)");
    {
        au32 *view = calloc((size_t)FW * FH, 4);
        a_canvas cv = { view, FW, FH };
        const char *t = "geom 20 400 960 250\ncell 0 - A\ncell 2 - B\ncell 0 - C\n";
        a_pbar_parse(&S, t, strlen(t));
        CHECK_EQI(S.cell[1].active, A_PBAR_CELL_PENDING, "state 2 parsed as pending");
        a_pbar_draw(&S, &cv, FW, FH, 0);              /* blink phase ON */
        au64 on = count_col(view, FW * FH, ACCENT);
        for (au32 i = 0; i < FW * FH; i++) view[i] = 0;
        a_pbar_draw(&S, &cv, FW, FH, 300);            /* blink phase OFF */
        au64 off = count_col(view, FW * FH, ACCENT);
        CHECK(on > 0, "pending outline drawn on the ON phase");
        CHECK(on > off, "pending cell blinks (fewer accent pixels on the OFF phase)");
        free(view);
    }

    SUITE("pickerbar draw: tiny frame is a no-op, never an overrun");
    {
        au32 tiny[20 * 12];
        for (int i = 0; i < 20 * 12; i++) tiny[i] = 0;
        a_canvas cv = { tiny, 20, 12 };
        const char *tt = "cell 1 bomb X\ncell 0 - Y\n";
        a_pbar_parse(&S, tt, strlen(tt));
        a_pbar_draw(&S, &cv, 20, 12, 0);
        CHECK_EQI((long long)nonzero(tiny, 20 * 12), 0, "too-small frame draws nothing");
    }


    SUITE("receiver-owned advisory banner");
    {
        au32 *view=calloc(FW*FH,sizeof(au32));a_canvas cv={view,FW,FH};
        const char *t="geom 0 0 1000 200\ncooldown 12\ncell 1 - ALPHA\ncell 0 - BRAVO\n";
        a_pbar_parse(&S,t,strlen(t));CHECK_EQI(S.cooldown_s,12,"advisory parsed independently of cells");
        a_pbar_draw(&S,&cv,FW,FH,100);
        int text=0;for(int y=58;y<68;y++)for(au32 x=0;x<FW;x++)if(view[y*FW+x]==0xfff2f2f6u)text++;
        CHECK(text>0,"cooldown text is physically rasterized in the bar banner");
        const char *bad="cooldown 301\ncell 0 - ALPHA\n";a_pbar_parse(&S,bad,strlen(bad));
        CHECK_EQI(S.cooldown_s,0,"malformed duration cannot persist previous banner");free(view);
    }
    return atest_report();
}
