/* Real bounded decoder under ASan/UBSan; optional length-prefixed corpus stdin. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/ascent_portable_decode.h"

static const unsigned char png[] = {
0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x02,0x08,0x06,0x00,0x00,0x00,0x72,0xb6,0x0d,0x24,0x00,0x00,0x00,0x18,0x49,0x44,0x41,0x54,0x78,0x9c,0x05,0xc1,0x01,0x01,0x00,0x00,0x08,0xc3,0x20,0xde,0xdc,0xe6,0x13,0x44,0x72,0x23,0xa5,0x07,0x3d,0xe2,0x07,0x7b,0xac,0x9d,0x4e,0xe4,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,0x42,0x60,0x82};
static struct { unsigned pre; unsigned pixels[65536]; unsigned post; } output;
static unsigned checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr,"FAIL line %d: %s\n", __LINE__, #c); return 1; } } while(0)

static void reset(void)
{
    output.pre = 0xabcdef01; output.post = 0xabcdef02;
    for (unsigned i = 0; i < 65536; i++) output.pixels[i] = 0x12345678;
}
static int guards(void) { return output.pre == 0xabcdef01 && output.post == 0xabcdef02; }
static int untouched(void)
{
    for (unsigned i = 0; i < 65536; i++) if (output.pixels[i] != 0x12345678) return 0;
    return guards();
}
int main(int argc, char **argv)
{
    (void)argv;
    unsigned w = 77, h = 88;
    a_decode_budget b = {0};
    reset();
    CHECK(a_portable_decode(&b,png,sizeof(png),output.pixels,65536,&w,&h));
    CHECK(w == 2 && h == 2 && guards());
    CHECK(output.pixels[0] == 0xffff0000 && output.pixels[1] == 0x8000ff00);
    CHECK(output.pixels[256] == 0x000000ff && output.pixels[257] == 0xffffffff);
    CHECK(output.pixels[2] == 0x12345678 && output.pixels[258] == 0x12345678);
    CHECK(b.peak_bytes <= A_DECODE_MAX_MEMORY && b.allocations <= A_DECODE_MAX_ALLOCS);
    unsigned calls = b.allocations;
    for (unsigned n = 1; n < calls; n++) {
        b = (a_decode_budget){.allocation_limit=n}; reset(); w=77;h=88;
        CHECK(!a_portable_decode(&b,png,sizeof(png),output.pixels,65536,&w,&h));
        CHECK(w == 77 && h == 88 && untouched());
    }
    b = (a_decode_budget){.memory_limit=64}; reset();
    CHECK(!a_portable_decode(&b,png,sizeof(png),output.pixels,65536,&w,&h));
    CHECK(untouched() && b.peak_bytes <= 64);
    for (unsigned n = 0; n < sizeof(png); n++) {
        reset(); w=77;h=88;
        CHECK(!a_portable_decode(0,png,n,output.pixels,65536,&w,&h));
        CHECK(w == 77 && h == 88 && untouched());
    }
    reset();
    CHECK(!a_portable_decode(0,png,sizeof(png),output.pixels,511,&w,&h));
    CHECK(untouched());
    unsigned corpus = 0;
    if (argc > 1) {
        unsigned char *blob = malloc(A_DECODE_MAX_INPUT);
        CHECK(blob != 0);
        unsigned char length[4];
        while (fread(length,1,4,stdin) == 4) {
            unsigned size = length[0] | (unsigned)length[1]<<8 | (unsigned)length[2]<<16 | (unsigned)length[3]<<24;
            CHECK(size <= A_DECODE_MAX_INPUT);
            CHECK(fread(blob,1,size,stdin) == size);
            reset(); w=77;h=88;b=(a_decode_budget){0};
            CHECK(a_portable_decode(&b,blob,size,output.pixels,65536,&w,&h));
            CHECK(w > 0 && w <= 256 && h > 0 && h <= 256 && guards());
            CHECK(b.peak_bytes <= A_DECODE_MAX_MEMORY);
            unsigned allocations = b.allocations;
            for (unsigned n = 1; n < allocations; n++) {
                b=(a_decode_budget){.allocation_limit=n}; reset(); w=77;h=88;
                CHECK(!a_portable_decode(&b,blob,size,output.pixels,65536,&w,&h));
                CHECK(w == 77 && h == 88 && untouched());
            }
            /* Mutated JPEG entropy may remain a valid image. Check bounded
             * success or transactional failure, never assume every mutation fails. */
            for (unsigned n = 0; n < 16 && size; n++) {
                unsigned at = (n * 7919u + corpus * 17u) % size;
                blob[at] ^= (unsigned char)(1u << (n % 8));
                reset(); w=77;h=88;
                int ok = a_portable_decode(0,blob,size,output.pixels,65536,&w,&h);
                CHECK(guards());
                CHECK(ok ? w > 0 && w <= 256 && h > 0 && h <= 256 : w == 77 && h == 88 && untouched());
                blob[at] ^= (unsigned char)(1u << (n % 8));
            }
            corpus++;
        }
        free(blob);
    }
    printf("%u checks passed; %u corpus images; no failures\n",checks,corpus);
    return 0;
}
