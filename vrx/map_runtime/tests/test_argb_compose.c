#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../src/ascent_argb_compose.h"

static unsigned checks;
#define CHECK(x) do { ++checks; assert(x); } while (0)

static unsigned rng = 0x8495ab12u;
static unsigned random32(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* Floating-point reference from the source-over equations, independent of
 * the implementation's integer normalization and its fast paths. */
static au32 reference(au32 s, au32 d)
{
    double sa = (s >> 24) / 255.0, da = (d >> 24) / 255.0;
    double alpha = sa + da * (1.0 - sa);
    if (sa == 0) return d;
    au32 out = (au32)floor(alpha * 255.0 + 0.5) << 24;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        double color = (((s >> shift) & 255u) * sa +
                        ((d >> shift) & 255u) * da * (1.0-sa)) / alpha;
        out |= (au32)floor(color + 0.5) << shift;
    }
    return out;
}

int main(void)
{
    CHECK(a_argb_source_over(0x00000000, 0x80445566) == 0x80445566);
    CHECK(a_argb_source_over(0x80ff0000, 0x00000000) == 0x80ff0000);
    CHECK(a_argb_source_over(0x80ff0000, 0xff0000ff) == 0xff80007f);
    CHECK(a_argb_source_over(0xffffffff, 0x12345678) == 0xffffffff);
    for (unsigned i = 0; i < 100000; ++i) {
        au32 s = random32(), d = random32();
        au32 actual = a_argb_source_over(s, d), expected = reference(s, d);
        for (unsigned shift = 0; shift < 32; shift += 8) {
            int diff = (int)((actual >> shift) & 255u) - (int)((expected >> shift) & 255u);
            CHECK(diff >= -1 && diff <= 1);
        }
    }

    /* Different padded strides, sentinels around the allocations, clipping,
     * two overlapping layers, movement and restoration from clean base. */
    au32 memory[42], clean[50], widget[12];
    for (unsigned i=0; i<42; ++i) memory[i] = 0xdeadbeef;
    for (unsigned i=0; i<50; ++i) clean[i] = 0xabcabcab;
    for (unsigned i=0; i<12; ++i) widget[i] = 0x80ff0000;
    a_argb_view dst = {memory+1, 6, 5, 32, 160};
    a_argb_view base = {clean+1, 6, 5, 36, 180};
    a_argb_view src = {widget, 3, 3, 16, 48};
    for (unsigned y=0; y<5; ++y)
        for (unsigned x=0; x<6; ++x) clean[1+y*9+x] = 0xff0000ff;
    CHECK(a_argb_restore(&dst, &base, (a_argb_rect){0,0,6,5}));
    CHECK(a_argb_compose(&dst, &src, -1, 1));
    CHECK(memory[1+1*8] == 0xff80007f);
    CHECK(memory[1+1*8+2] == 0xff0000ff);
    CHECK(a_argb_compose(&dst, &src, 1, 2));
    CHECK(memory[1+2*8+1] == a_argb_source_over(0x80ff0000, 0xff80007f));
    CHECK(a_argb_restore(&dst, &base, (a_argb_rect){-1,1,3,3}));
    CHECK(a_argb_restore(&dst, &base, (a_argb_rect){1,2,3,3}));
    for (unsigned y=0; y<5; ++y) {
        for (unsigned x=0; x<6; ++x) CHECK(memory[1+y*8+x] == 0xff0000ff);
        CHECK(memory[1+y*8+6] == 0xdeadbeef);
        CHECK(memory[1+y*8+7] == 0xdeadbeef);
    }
    CHECK(memory[0] == 0xdeadbeef && memory[41] == 0xdeadbeef);
    au32 snapshot[42]; memcpy(snapshot, memory, sizeof memory);
    a_argb_view bad = src;
    bad.capacity_bytes--;
    CHECK(!a_argb_compose(&dst, &bad, 0, 0));
    bad = src; bad.stride_bytes = 11;
    CHECK(!a_argb_compose(&dst, &bad, 0, 0));
    bad = src; bad.width = 1921;
    CHECK(!a_argb_compose(&dst, &bad, 0, 0));
    bad = src; bad.pixels = (au32 *)((au8 *)widget+1);
    CHECK(!a_argb_compose(&dst, &bad, 0, 0));
    bad = src; bad.pixels = dst.pixels;
    CHECK(!a_argb_compose(&dst, &bad, 0, 0));
    CHECK(!a_argb_restore(&dst, &dst, (a_argb_rect){0,0,6,5}));
    bad = base; bad.height = 4;
    CHECK(!a_argb_restore(&dst, &bad, (a_argb_rect){0,0,6,5}));
    CHECK(a_argb_compose(&dst, &src, 2147483647, 2147483647));
    CHECK(a_argb_compose(&dst, &src, (-2147483647-1), (-2147483647-1)));
    CHECK(a_argb_restore(&dst, &base, (a_argb_rect){2147483647,0,0xffffffff,5}));
    CHECK(!memcmp(snapshot, memory, sizeof memory));
    printf("PASS argb composition: %u checks\n", checks);
    return 0;
}
