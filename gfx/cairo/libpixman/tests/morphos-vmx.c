#include "pixman-private.h"
#include <exec/system.h>
#include <proto/exec.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint32_t state = 0x421891;
static unsigned failures;

static unsigned next_byte(void)
{
    state = state * 1664525u + 1013904223u;
    return state >> 24;
}

static unsigned mul(unsigned a, unsigned b)
{
    unsigned t = a * b + 128;
    return (t + (t >> 8)) >> 8;
}

static uint32_t pixel(void)
{
    unsigned a = next_byte();
    return a << 24 | mul(next_byte(), a) << 16 |
           mul(next_byte(), a) << 8 | mul(next_byte(), a);
}

static uint32_t reference(uint32_t src, uint32_t dst, unsigned mask, int kind)
{
    uint32_t out = 0;
    unsigned alpha = mul(src >> 24, mask);
    for (unsigned shift = 0; shift < 32; shift += 8) {
        unsigned s = mul((src >> shift) & 255, mask);
        unsigned d = (dst >> shift) & 255;
        unsigned v = kind == 1 ? s : kind == 2 ? s + d : s + mul(d, 255 - alpha);
        out |= (v > 255 ? 255 : v) << shift;
    }
    return out;
}

static void check(unsigned width, unsigned offset, int kind, int masked)
{
    enum { HEIGHT = 3, STRIDE = 80 };
    uint32_t src[STRIDE * HEIGHT + 8], dst[STRIDE * HEIGHT + 8];
    uint32_t expected[STRIDE * HEIGHT + 8];
    uint32_t mask_words[STRIDE * HEIGHT / 4];
    uint8_t *mask = (uint8_t *)mask_words;
    for (unsigned i = 0; i < STRIDE * HEIGHT + 8; ++i) {
        src[i] = pixel();
        dst[i] = expected[i] = pixel();
    }
    for (unsigned i = 0; i < sizeof(mask_words); ++i)
        mask[i] = next_byte();
    for (unsigned y = 0; y < HEIGHT; ++y)
        for (unsigned x = 0; x < width; ++x) {
            unsigned i = offset + y * STRIDE + x;
            expected[i] = reference(src[i], dst[i], masked ? mask[y * STRIDE + x] : 255, kind);
        }
    pixman_image_t *s = pixman_image_create_bits(PIXMAN_a8r8g8b8, width, HEIGHT, src + offset, STRIDE * 4);
    pixman_image_t *d = pixman_image_create_bits(PIXMAN_a8r8g8b8, width, HEIGHT, dst + offset, STRIDE * 4);
    pixman_image_t *m = masked ? pixman_image_create_bits(PIXMAN_a8, width, HEIGHT, mask_words, STRIDE) : NULL;
    if (!s || !d || (masked && !m)) {
        ++failures;
    } else {
        pixman_image_composite32(kind == 1 ? PIXMAN_OP_SRC : kind == 2 ? PIXMAN_OP_ADD : PIXMAN_OP_OVER,
                                 s, m, d, 0, 0, 0, 0, 0, 0, width, HEIGHT);
        if (memcmp(dst, expected, sizeof(dst))) {
            ++failures;
            printf("PIXMAN mismatch width=%u offset=%u kind=%d mask=%d\n", width, offset, kind, masked);
        }
    }
    if (m) pixman_image_unref(m);
    if (s) pixman_image_unref(s);
    if (d) pixman_image_unref(d);
}

static void bench(int kind)
{
    enum { WIDTH = 640, HEIGHT = 360, LOOPS = 30 };
    uint32_t *src = malloc(WIDTH * HEIGHT * 4), *dst = malloc(WIDTH * HEIGHT * 4);
    if (!src || !dst) { ++failures; free(src); free(dst); return; }
    for (unsigned i = 0; i < WIDTH * HEIGHT; ++i) { src[i] = pixel(); dst[i] = pixel(); }
    pixman_image_t *s = pixman_image_create_bits(PIXMAN_a8r8g8b8, WIDTH, HEIGHT, src, WIDTH * 4);
    pixman_image_t *d = pixman_image_create_bits(PIXMAN_a8r8g8b8, WIDTH, HEIGHT, dst, WIDTH * 4);
    if (s && d) {
        clock_t start = clock();
        for (int i = 0; i < LOOPS; ++i)
            pixman_image_composite32(kind == 1 ? PIXMAN_OP_SRC : kind == 2 ? PIXMAN_OP_ADD : PIXMAN_OP_OVER,
                                     s, NULL, d, 0, 0, 0, 0, 0, 0, WIDTH, HEIGHT);
        clock_t elapsed = clock() - start;
        uint32_t hash = 2166136261u;
        for (unsigned i = 0; i < WIDTH * HEIGHT; ++i) hash = (hash ^ dst[i]) * 16777619u;
        printf("PIXMAN bench kind=%d pixels=%u ticks=%lu ticks_per_second=%lu hash=%08lx\n",
               kind, WIDTH * HEIGHT * LOOPS, (unsigned long)elapsed, (unsigned long)CLOCKS_PER_SEC, (unsigned long)hash);
    } else ++failures;
    if (s) pixman_image_unref(s);
    if (d) pixman_image_unref(d);
    free(src); free(dst);
}

int main(int argc, char **argv)
{
    ULONG feature = 0, copied = NewGetSystemAttrsA(&feature, sizeof(feature), SYSTEMINFOTYPE_PPC_ALTIVEC, NULL);
    int expect_vmx = argc == 2 && !strcmp(argv[1], "vmx");
    if (argc != 2 || (!expect_vmx && strcmp(argv[1], "scalar"))) return 2;
    pixman_implementation_t *probe = _pixman_ppc_get_implementations(NULL);
    pixman_implementation_t *actual = get_implementation();
    int selected = 0;
    if (probe) {
        for (pixman_implementation_t *p = actual; p; p = p->fallback)
            if (p->combine_32[PIXMAN_OP_OVER] == probe->combine_32[PIXMAN_OP_OVER]) selected = 1;
        free(probe);
    }
    printf("PIXMAN query copied=%lu feature=%lu selected_vmx=%d expected_vmx=%d\n",
           (unsigned long)copied, (unsigned long)feature, selected, expect_vmx);
    if (selected != expect_vmx || copied != sizeof(feature) || !feature) ++failures;
    static const unsigned widths[] = {1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 31, 32, 33, 63};
    unsigned cases = 0;
    for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); ++w)
        for (unsigned offset = 0; offset < 4; ++offset)
            for (int kind = 0; kind < 3; ++kind)
                for (int masked = 0; masked < 2; ++masked) { check(widths[w], offset, kind, masked); ++cases; }
    for (int round = 0; round < 3; ++round)
        for (int kind = 0; kind < 3; ++kind) bench(kind);
    printf("PIXMAN summary cases=%u failures=%u\n", cases, failures);
    return failures ? 1 : 0;
}
