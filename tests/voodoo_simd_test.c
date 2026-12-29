/*
 * Correctness and microbenchmark checks for the Compaq Voodoo3 AVX2 kernels.
 * Build with a baseline x86-64 compiler: AVX2 is function-targeted, not global.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN64)
#    define WIN32_LEAN_AND_MEAN
#    define NOMINMAX
#    include <windows.h>
#endif

#include "voodoo_simd_avx2.h"

#define PIXELS 65536

static uint32_t
palette_value(uint32_t i)
{
    uint32_t x = i * 1664525u + 1013904223u;
    x ^= x >> 16;
    return x ^ (i * 0x9e3779b9u);
}

static uint32_t
rgb565_reference(uint16_t c, uint32_t alpha)
{
    return ((uint32_t)(c & 0x001f) << 3) |
           ((uint32_t)(c & 0x07e0) << 5) |
           ((uint32_t)(c & 0xf800) << 8) | alpha;
}


#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("ssse3,no-avx")))
static int
rgb565_lut_ssse3(uint32_t *dst, const uint8_t *src, int count,
                 const uint32_t *lut, uint32_t alpha)
{
    const __m128i mask_b = _mm_set1_epi16(0x1f);
    const __m128i mask_g = _mm_set1_epi16(0x3f);
    const __m128i sub = _mm_set1_epi8(16);
    const __m128i a = _mm_set1_epi8((char)(alpha >> 24));
    __m128i table[8];
    int x;

    for (int i = 0; i < 8; i++) {
        const __m128i shift = _mm_cvtsi32_si128((i < 2) ? 0 : ((i < 6) ? 8 : 16));
        __m128i part[4];
        for (int j = 0; j < 4; j++)
            part[j] = _mm_srl_epi32(
                _mm_loadu_si128((const __m128i *)(const void *)&lut[(i * 16) + j * 4]), shift);
        table[i] = _mm_packus_epi16(_mm_packs_epi32(part[0], part[1]),
                                     _mm_packs_epi32(part[2], part[3]));
    }
    table[1] = _mm_xor_si128(table[1], table[0]);
    table[5] = _mm_xor_si128(table[5], table[4]);
    table[4] = _mm_xor_si128(table[4], table[3]);
    table[3] = _mm_xor_si128(table[3], table[2]);
    table[7] = _mm_xor_si128(table[7], table[6]);

    for (x = 0; x + 16 <= count; x += 16) {
        const __m128i c0 = _mm_loadu_si128((const __m128i *)(const void *)&src[x * 2]);
        const __m128i c1 = _mm_loadu_si128((const __m128i *)(const void *)&src[x * 2 + 16]);
        __m128i b = _mm_packus_epi16(_mm_and_si128(c0, mask_b), _mm_and_si128(c1, mask_b));
        __m128i g = _mm_packus_epi16(_mm_and_si128(_mm_srli_epi16(c0, 5), mask_g),
                                      _mm_and_si128(_mm_srli_epi16(c1, 5), mask_g));
        __m128i r = _mm_packus_epi16(_mm_srli_epi16(c0, 11), _mm_srli_epi16(c1, 11));
        __m128i index, bg, ra;

        b = _mm_xor_si128(_mm_shuffle_epi8(table[0], b),
                          _mm_shuffle_epi8(table[1], _mm_sub_epi8(b, sub)));
        r = _mm_xor_si128(_mm_shuffle_epi8(table[6], r),
                          _mm_shuffle_epi8(table[7], _mm_sub_epi8(r, sub)));
        index = g;
        g = _mm_shuffle_epi8(table[2], index);
        for (int i = 3; i < 6; i++) {
            index = _mm_sub_epi8(index, sub);
            g = _mm_xor_si128(g, _mm_shuffle_epi8(table[i], index));
        }

        bg = _mm_unpacklo_epi8(b, g);
        ra = _mm_unpacklo_epi8(r, a);
        _mm_storeu_si128((__m128i *)(void *)&dst[x], _mm_unpacklo_epi16(bg, ra));
        _mm_storeu_si128((__m128i *)(void *)&dst[x + 4], _mm_unpackhi_epi16(bg, ra));
        bg = _mm_unpackhi_epi8(b, g);
        ra = _mm_unpackhi_epi8(r, a);
        _mm_storeu_si128((__m128i *)(void *)&dst[x + 8], _mm_unpacklo_epi16(bg, ra));
        _mm_storeu_si128((__m128i *)(void *)&dst[x + 12], _mm_unpackhi_epi16(bg, ra));
    }
    return x;
}
#endif

static void
build_rgb565_lut(uint32_t lut[128])
{
    for (uint32_t i = 0; i < 32; i++)
        lut[i] = palette_value(i * 17u + 0x1234u) & 0xffu;
    for (uint32_t i = 0; i < 64; i++)
        lut[32 + i] = (palette_value(i * 31u + 0x2345u) & 0xffu) << 8;
    for (uint32_t i = 0; i < 32; i++)
        lut[96 + i] = (palette_value(i * 47u + 0x3456u) & 0xffu) << 16;
}

static void
rgb565_lut_scalar(uint32_t *dst, const uint8_t *src, int count,
                  const uint32_t *lut, uint32_t alpha)
{
    for (int x = 0; x < count; x++) {
        uint16_t value;
        memcpy(&value, src + (size_t)x * 2, sizeof(value));
        dst[x] = lut[value & 31] | lut[32 + ((value >> 5) & 63)] |
                 lut[96 + (value >> 11)] | (alpha & 0xff000000u);
    }
}

static int
check_rgb565_lut(void)
{
    uint16_t *src = (uint16_t *)malloc((PIXELS + 8) * sizeof(uint16_t));
    uint32_t *reference = (uint32_t *)malloc((PIXELS + 8) * sizeof(uint32_t));
    uint32_t *actual = (uint32_t *)malloc((PIXELS + 8) * sizeof(uint32_t));
    uint32_t lut[128];
    const uint32_t alphas[] = {0u, 0x12000000u, 0xff000000u};
    int failed = 0;

    if (!src || !reference || !actual) {
        fprintf(stderr, "allocation failed in RGB565 CLUT test\n");
        free(src); free(reference); free(actual);
        return 1;
    }
    build_rgb565_lut(lut);
    for (uint32_t i = 0; i < PIXELS; i++)
        src[i] = (uint16_t)i;

    for (size_t a = 0; a < sizeof(alphas) / sizeof(alphas[0]) && !failed; a++) {
        rgb565_lut_scalar(reference, (const uint8_t *)src, PIXELS, lut, alphas[a]);
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
        if (__builtin_cpu_supports("ssse3")) {
            const int done = rgb565_lut_ssse3(actual, (const uint8_t *)src, PIXELS, lut, alphas[a]);
            rgb565_lut_scalar(actual + done, (const uint8_t *)src + (size_t)done * 2,
                              PIXELS - done, lut, alphas[a]);
            if (memcmp(reference, actual, PIXELS * sizeof(uint32_t)) != 0) {
                fprintf(stderr, "SSSE3 RGB565 CLUT parity mismatch alpha=%08x\n", alphas[a]);
                failed = 1;
                break;
            }
        }
#endif
        if (compaq_voodoo3_avx2_available()) {
            const int done = compaq_voodoo3_rgb565_lut(actual, (const uint8_t *)src,
                                                       PIXELS, lut, alphas[a]);
            if (done != PIXELS || memcmp(reference, actual, PIXELS * sizeof(uint32_t)) != 0) {
                fprintf(stderr, "AVX2 RGB565 CLUT parity mismatch alpha=%08x done=%d\n", alphas[a], done);
                failed = 1;
            }
        }
    }

    if (!failed && compaq_voodoo3_avx2_available()) {
        for (int n = 1; n <= 65 && !failed; n++) {
            const uint8_t *odd_src = (const uint8_t *)src + 1;
            actual[0] = 0xa55aa55au;
            actual[n + 1] = 0x5aa55aa5u;
            const int done = compaq_voodoo3_rgb565_lut(actual + 1, odd_src, n, lut, 0xff000000u);
            if (done != (n & ~7)) {
                fprintf(stderr, "AVX2 CLUT tail mismatch n=%d done=%d\n", n, done);
                failed = 1;
                break;
            }
            rgb565_lut_scalar(actual + done + 1, odd_src + (size_t)done * 2,
                              n - done, lut, 0xff000000u);
            for (int x = 0; x < n; x++) {
                uint16_t value;
                memcpy(&value, odd_src + (size_t)x * 2, sizeof(value));
                const uint32_t expected = lut[value & 31] |
                    lut[32 + ((value >> 5) & 63)] | lut[96 + (value >> 11)] | 0xff000000u;
                if (actual[x + 1] != expected) {
                    fprintf(stderr, "unaligned CLUT mismatch n=%d x=%d\n", n, x);
                    failed = 1;
                    break;
                }
            }
            if (actual[0] != 0xa55aa55au || actual[n + 1] != 0x5aa55aa5u) {
                fprintf(stderr, "CLUT AVX2 output bounds failed\n");
                failed = 1;
            }
        }
    }

    free(src); free(reference); free(actual);
    return failed;
}

static int
check_fallback_dispatch(void)
{
    if (!compaq_voodoo3_avx2_available()) {
        uint16_t source[8] = {0, 1, 0x1234, 0x7bef, 0xffff, 0x8001, 0x07e0, 0xf800};
        uint32_t destination[8] = {0};
        static uint32_t palette[PIXELS];

        for (uint32_t i = 0; i < PIXELS; i++)
            palette[i] = palette_value(i);

        if (compaq_voodoo3_rgb565_lookup(destination, (const uint8_t *)source, 8, palette) != 0) {
            fprintf(stderr, "non-AVX2 lookup dispatch did not select scalar fallback\n");
            return 1;
        }
        if (compaq_voodoo3_rgb565_expand(destination, (const uint8_t *)source, 8, 0xff000000u) != 0) {
            fprintf(stderr, "non-AVX2 expand dispatch did not select scalar fallback\n");
            return 1;
        }
        if (compaq_voodoo3_rgb565_lut(destination, (const uint8_t *)source, 8, palette, 0xff000000u) != 0) {
            fprintf(stderr, "non-AVX2 CLUT dispatch did not select scalar fallback\n");
            return 1;
        }
        {
            uint32_t line0[16] = {0};
            uint32_t line1[16] = {0};
            if (compaq_voodoo3_overlay_bilinear(destination, line0, line1, 8, 0x100000u, 0x4000u) != 0) {
                fprintf(stderr, "non-AVX2 overlay dispatch did not select scalar fallback\n");
                return 1;
            }
        }
        {
            uint32_t source[16] = {0};
            if (compaq_voodoo3_overlay_scale_h(destination, source, 8, 0x100000u) != 0) {
                fprintf(stderr, "non-AVX2 scale dispatch did not select scalar fallback\n");
                return 1;
            }
        }
    }
    return 0;
}

static int
check_lookup(void)
{
    uint16_t *src = (uint16_t *)malloc((PIXELS + 8) * sizeof(uint16_t));
    uint32_t *palette = (uint32_t *)malloc(PIXELS * sizeof(uint32_t));
    uint32_t *actual = (uint32_t *)malloc((PIXELS + 8) * sizeof(uint32_t));
    int failed = 0;

    if (!src || !palette || !actual) {
        fprintf(stderr, "allocation failed in lookup test\n");
        free(src); free(palette); free(actual);
        return 1;
    }

    for (uint32_t i = 0; i < PIXELS; i++) {
        src[i] = (uint16_t)i;
        palette[i] = palette_value(i);
    }

    if (compaq_voodoo3_avx2_available()) {
        const int done = compaq_voodoo3_rgb565_lookup(
            actual, (const uint8_t *)src, PIXELS, palette);
        if (done != PIXELS) {
            fprintf(stderr, "lookup dispatch processed %d / %d pixels\n", done, PIXELS);
            failed = 1;
        }
        for (uint32_t i = 0; i < PIXELS && !failed; i++) {
            if (actual[i] != palette[i]) {
                fprintf(stderr, "lookup mismatch at %u: %08x != %08x\n",
                        i, actual[i], palette[i]);
                failed = 1;
            }
        }

        /* Odd-byte source/destination addresses and all AVX2 tail boundaries. */
        for (int n = 1; n <= 65 && !failed; n++) {
            memset(actual, 0, (size_t)(n + 2) * sizeof(uint32_t));
            const uint8_t *odd_src = (const uint8_t *)src + 1;
            const int done_odd = compaq_voodoo3_rgb565_lookup(
                actual + 1, odd_src, n, palette);
            for (int i = done_odd; i < n; i++) {
                uint16_t v;
                memcpy(&v, odd_src + (size_t)i * 2, sizeof(v));
                actual[i + 1] = palette[v];
            }
            for (int i = 0; i < n; i++) {
                uint16_t v;
                memcpy(&v, odd_src + (size_t)i * 2, sizeof(v));
                if (actual[i + 1] != palette[v]) {
                    fprintf(stderr, "unaligned lookup mismatch count=%d pixel=%d\n", n, i);
                    failed = 1;
                    break;
                }
            }
            if (done_odd != (n >= 8 ? (n & ~7) : 0)) {
                fprintf(stderr, "lookup tail count mismatch for %d: %d\n", n, done_odd);
                failed = 1;
            }
        }
    }

    free(src); free(palette); free(actual);
    return failed;
}

static int
check_expand(void)
{
    uint16_t *src = (uint16_t *)malloc((PIXELS + 8) * sizeof(uint16_t));
    uint32_t *actual = (uint32_t *)malloc((PIXELS + 8) * sizeof(uint32_t));
    const uint32_t alphas[] = {0u, 0xff000000u, 0x5a000000u, 0x12000000u};
    int failed = 0;

    if (!src || !actual) {
        fprintf(stderr, "allocation failed in expand test\n");
        free(src); free(actual);
        return 1;
    }
    for (uint32_t i = 0; i < PIXELS; i++)
        src[i] = (uint16_t)i;

    if (compaq_voodoo3_avx2_available()) {
        for (size_t a = 0; a < sizeof(alphas) / sizeof(alphas[0]) && !failed; a++) {
            const int done = compaq_voodoo3_rgb565_expand(
                actual, (const uint8_t *)src, PIXELS, alphas[a]);
            if (done != PIXELS) {
                fprintf(stderr, "expand dispatch processed %d / %d pixels\n", done, PIXELS);
                failed = 1;
                break;
            }
            for (uint32_t i = 0; i < PIXELS; i++) {
                const uint32_t expected = rgb565_reference((uint16_t)i, alphas[a]);
                if (actual[i] != expected) {
                    fprintf(stderr, "expand mismatch alpha=%08x pixel=%u: %08x != %08x\n",
                            alphas[a], i, actual[i], expected);
                    failed = 1;
                    break;
                }
            }
        }

        for (int n = 1; n <= 65 && !failed; n++) {
            const uint8_t *odd_src = (const uint8_t *)src + 1;
            const uint32_t alpha = 0xff000000u;
            memset(actual, 0, (size_t)(n + 2) * sizeof(uint32_t));
            const int done = compaq_voodoo3_rgb565_expand(actual + 1, odd_src, n, alpha);
            for (int i = done; i < n; i++) {
                uint16_t v;
                memcpy(&v, odd_src + (size_t)i * 2, sizeof(v));
                actual[i + 1] = rgb565_reference(v, alpha);
            }
            for (int i = 0; i < n; i++) {
                uint16_t v;
                memcpy(&v, odd_src + (size_t)i * 2, sizeof(v));
                if (actual[i + 1] != rgb565_reference(v, alpha)) {
                    fprintf(stderr, "unaligned expand mismatch count=%d pixel=%d\n", n, i);
                    failed = 1;
                    break;
                }
            }
            if (done != (n >= 8 ? (n & ~7) : 0)) {
                fprintf(stderr, "expand tail count mismatch for %d: %d\n", n, done);
                failed = 1;
            }
        }
    }

    free(src); free(actual);
    return failed;
}


#define BILINEAR_LINE_PIXELS 8192

static int
check_overlay_scale_h(void)
{
    static const int counts[] = {1, 7, 8, 9, 15, 16, 63, 64, 65, 127, 640};
    static const uint32_t steps[] = {
        0u, 1u, 0x00010000u, 0x00080000u, 0x000fffffu,
        0x00100000u, 0x00180000u, 0x002a0000u, 0x003fffffu
    };
    uint32_t *source = (uint32_t *)malloc(BILINEAR_LINE_PIXELS * sizeof(uint32_t));
    uint32_t *actual = (uint32_t *)malloc(642 * sizeof(uint32_t));
    uint32_t *expected = (uint32_t *)malloc(640 * sizeof(uint32_t));
    int failed = 0;

    if (!source || !actual || !expected) {
        fprintf(stderr, "allocation failed in horizontal overlay scale test\n");
        free(source); free(actual); free(expected);
        return 1;
    }
    for (uint32_t i = 0; i < BILINEAR_LINE_PIXELS; i++)
        source[i] = palette_value(i * 19u + 0x7351u);

    for (size_t si = 0; si < sizeof(steps) / sizeof(steps[0]) && !failed; si++) {
        for (size_t ci = 0; ci < sizeof(counts) / sizeof(counts[0]) && !failed; ci++) {
            const int count = counts[ci];
            const uint32_t dudx = steps[si];
            actual[0] = 0xa55aa55au;
            actual[count + 1] = 0x5aa55aa5u;
            const int done = compaq_voodoo3_overlay_scale_h(actual + 1, source, count, dudx);
            const int expected_done = compaq_voodoo3_avx2_available() ? (count & ~7) : 0;
            uint32_t src_x = 0;

            if (done != expected_done) {
                fprintf(stderr, "scale vector tail mismatch count=%d done=%d expected=%d\n",
                        count, done, expected_done);
                failed = 1;
                break;
            }
            for (int x = 0; x < count; x++) {
                expected[x] = source[src_x >> 20];
                src_x += dudx;
            }
            for (int x = done; x < count; x++) {
                const uint32_t pos = (uint32_t)x * dudx;
                actual[x + 1] = source[pos >> 20];
            }
            for (int x = 0; x < count; x++) {
                if (actual[x + 1] != expected[x]) {
                    fprintf(stderr, "scale mismatch count=%d dudx=%08x pixel=%d actual=%08x expected=%08x\n",
                            count, dudx, x, actual[x + 1], expected[x]);
                    failed = 1;
                    break;
                }
            }
            if (actual[0] != 0xa55aa55au || actual[count + 1] != 0x5aa55aa5u) {
                fprintf(stderr, "overlay scale AVX2 store crossed its output bounds\n");
                failed = 1;
            }
        }
    }

    free(source); free(actual); free(expected);
    return failed;
}

static void
benchmark_overlay_scale_h(void)
{
    enum { count = 640, iterations = 2000 };
    uint32_t *source = (uint32_t *)malloc(BILINEAR_LINE_PIXELS * sizeof(uint32_t));
    uint32_t dst[count];
    volatile uint32_t checksum = 0;
    const uint32_t dudx = 0x000a0000u;
    clock_t begin, end;
    double scalar_ms, simd_ms;

    if (!source) {
        fprintf(stderr, "overlay scale benchmark skipped: allocation failed\n");
        return;
    }
    for (uint32_t i = 0; i < BILINEAR_LINE_PIXELS; i++)
        source[i] = palette_value(i * 23u + 0x4567u);

    begin = clock();
    for (int it = 0; it < iterations; it++) {
        uint32_t src_x = 0;
        for (int x = 0; x < count; x++) {
            dst[x] = source[src_x >> 20];
            src_x += dudx;
        }
        checksum += dst[(it * 17) % count];
    }
    end = clock();
    scalar_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;

    begin = clock();
    for (int it = 0; it < iterations; it++) {
        const int done = compaq_voodoo3_overlay_scale_h(dst, source, count, dudx);
        if (done != count) {
            fprintf(stderr, "overlay scale benchmark expected full vector coverage, got %d pixels\n", done);
            break;
        }
        checksum += dst[(it * 17) % count];
    }
    end = clock();
    simd_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;

    printf("Overlay horizontal-scale benchmark (%d pixels, %d iterations): scalar %.2f ms, AVX2 %.2f ms, checksum %08x\n",
           count, iterations, scalar_ms, simd_ms, (uint32_t)checksum);
    if (simd_ms > 0.0)
        printf("Overlay scale speed ratio (scalar / AVX2): %.3fx\n", scalar_ms / simd_ms);

    free(source);
}


/* Scalar reference copied from the upstream overlay interpolation arithmetic. */
static void
overlay_reference_row(uint32_t *dst, const uint32_t *line0, const uint32_t *line1,
                      int count, uint32_t dudx, unsigned int y_coeff)
{
    uint32_t src_x = 0;
    uint32_t top[64][2];
    uint32_t bottom[64][2];
    uint16_t coeffs[4][64];

    for (int x = 0; x < count; x += 64) {
        int run = count - x;
        if (run > 64)
            run = 64;

        for (int i = 0; i < run; i++) {
            const uint32_t pos = src_x + (uint32_t)i * dudx;
            memcpy(top[i], &line0[pos >> 20], 8);
            memcpy(bottom[i], &line1[pos >> 20], 8);
        }
        for (int i = 0; i < 64; i++) {
            const uint32_t x_coeff = ((src_x + (uint32_t)i * dudx) & 0xfffff) >> 4;
            coeffs[0][i] = ((0x10000 - x_coeff) * (0x10000 - y_coeff)) >> 16;
            coeffs[1][i] = (x_coeff * (0x10000 - y_coeff)) >> 16;
            coeffs[2][i] = ((0x10000 - x_coeff) * y_coeff) >> 16;
            coeffs[3][i] = (x_coeff * y_coeff) >> 16;
        }
        for (int i = 0; i < run; i++) {
            uint32_t pixel = 0;
            for (int shift = 0; shift < 24; shift += 8) {
                const uint32_t sum =
                    ((top[i][0] >> shift) & 0xff) * coeffs[0][i] +
                    ((top[i][1] >> shift) & 0xff) * coeffs[1][i] +
                    ((bottom[i][0] >> shift) & 0xff) * coeffs[2][i] +
                    ((bottom[i][1] >> shift) & 0xff) * coeffs[3][i];
                pixel |= (sum >> 16) << shift;
            }
            dst[x + i] = pixel;
        }
        if (y_coeff == 0) {
            for (int i = 0; i < run; i++) {
                if ((((src_x + (uint32_t)i * dudx) & 0xfffff) >> 4) == 0)
                    dst[x + i] = top[i][0] & 0xffffff;
            }
        }
        src_x += 64 * dudx;
    }
}

static int
check_overlay_bilinear(void)
{
    static const int counts[] = {1, 7, 8, 9, 15, 16, 63, 64, 65, 127, 640};
    static const uint32_t steps[] = {
        0u, 1u, 0x00010000u, 0x00080000u, 0x000fffffu,
        0x00100000u, 0x00180000u, 0x002a0000u, 0x003fffffu
    };
    static const unsigned int y_coeffs[] = {0u, 1u, 0x1000u, 0x7fffu, 0x8000u, 0xffffu, 0x10000u};
    uint32_t *line0 = (uint32_t *)malloc(BILINEAR_LINE_PIXELS * sizeof(uint32_t));
    uint32_t *line1 = (uint32_t *)malloc(BILINEAR_LINE_PIXELS * sizeof(uint32_t));
    uint32_t *actual = (uint32_t *)malloc(642 * sizeof(uint32_t));
    uint32_t *expected = (uint32_t *)malloc(640 * sizeof(uint32_t));
    int failed = 0;

    if (!line0 || !line1 || !actual || !expected) {
        fprintf(stderr, "allocation failed in overlay bilinear test\n");
        free(line0); free(line1); free(actual); free(expected);
        return 1;
    }
    for (uint32_t i = 0; i < BILINEAR_LINE_PIXELS; i++) {
        line0[i] = palette_value(i * 17u + 0x1234u);
        line1[i] = palette_value(i * 31u + 0xabcdU);
    }

    for (size_t si = 0; si < sizeof(steps) / sizeof(steps[0]) && !failed; si++) {
        for (size_t yi = 0; yi < sizeof(y_coeffs) / sizeof(y_coeffs[0]) && !failed; yi++) {
            for (size_t ci = 0; ci < sizeof(counts) / sizeof(counts[0]) && !failed; ci++) {
                const int count = counts[ci];
                const uint32_t dudx = steps[si];
                const unsigned int y_coeff = y_coeffs[yi];
                actual[0] = 0xa55aa55au;
                actual[count + 1] = 0x5aa55aa5u;
                const int done = compaq_voodoo3_overlay_bilinear(
                    actual + 1, line0, line1, count, dudx, y_coeff);
                const int expected_done = compaq_voodoo3_avx2_available() ? (count & ~7) : 0;

                if (done != expected_done) {
                    fprintf(stderr, "overlay vector tail mismatch count=%d done=%d expected=%d\n",
                            count, done, expected_done);
                    failed = 1;
                    break;
                }

                overlay_reference_row(expected, line0, line1, count, dudx, y_coeff);
                for (int x = done; x < count; x++) {
                    /* The production caller uses this same scalar tail. */
                    const uint32_t pos = (uint32_t)x * dudx;
                    const uint32_t index = pos >> 20;
                    const uint32_t x_coeff = (pos & 0xfffff) >> 4;
                    uint32_t top[2];
                    uint32_t bottom[2];
                    uint16_t coeff[4];
                    uint32_t pixel = 0;

                    memcpy(top, &line0[index], sizeof(top));
                    memcpy(bottom, &line1[index], sizeof(bottom));
                    coeff[0] = ((0x10000 - x_coeff) * (0x10000 - y_coeff)) >> 16;
                    coeff[1] = (x_coeff * (0x10000 - y_coeff)) >> 16;
                    coeff[2] = ((0x10000 - x_coeff) * y_coeff) >> 16;
                    coeff[3] = (x_coeff * y_coeff) >> 16;
                    for (int shift = 0; shift < 24; shift += 8) {
                        const uint32_t sum =
                            ((top[0] >> shift) & 0xff) * coeff[0] +
                            ((top[1] >> shift) & 0xff) * coeff[1] +
                            ((bottom[0] >> shift) & 0xff) * coeff[2] +
                            ((bottom[1] >> shift) & 0xff) * coeff[3];
                        pixel |= (sum >> 16) << shift;
                    }
                    actual[x + 1] = (y_coeff == 0 && x_coeff == 0) ? (top[0] & 0xffffff) : pixel;
                }

                for (int x = 0; x < count; x++) {
                    if (actual[x + 1] != expected[x]) {
                        fprintf(stderr,
                                "overlay mismatch count=%d dudx=%08x y=%08x pixel=%d actual=%08x expected=%08x\n",
                                count, dudx, y_coeff, x, actual[x + 1], expected[x]);
                        failed = 1;
                        break;
                    }
                }
                if (actual[0] != 0xa55aa55au || actual[count + 1] != 0x5aa55aa5u) {
                    fprintf(stderr, "overlay AVX2 store crossed its output bounds\n");
                    failed = 1;
                }
            }
        }
    }

    free(line0); free(line1); free(actual); free(expected);
    return failed;
}

static void
benchmark_overlay_bilinear(void)
{
    enum { count = 640, iterations = 500 };
    uint32_t *line0 = (uint32_t *)malloc(BILINEAR_LINE_PIXELS * sizeof(uint32_t));
    uint32_t *line1 = (uint32_t *)malloc(BILINEAR_LINE_PIXELS * sizeof(uint32_t));
    uint32_t dst[ count ];
    volatile uint32_t checksum = 0;
    const uint32_t dudx = 0x000a0000u;
    const unsigned int y_coeff = 0x6500u;
    clock_t begin, end;
    double scalar_ms, simd_ms;

    if (!line0 || !line1) {
        fprintf(stderr, "overlay benchmark skipped: allocation failed\n");
        free(line0); free(line1);
        return;
    }
    for (uint32_t i = 0; i < BILINEAR_LINE_PIXELS; i++) {
        line0[i] = palette_value(i * 13u + 0x1357u);
        line1[i] = palette_value(i * 29u + 0x2468u);
    }

    begin = clock();
    for (int it = 0; it < iterations; it++) {
        overlay_reference_row(dst, line0, line1, count, dudx, y_coeff);
        checksum += dst[(it * 17) % count];
    }
    end = clock();
    scalar_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;

    begin = clock();
    for (int it = 0; it < iterations; it++) {
        const int done = compaq_voodoo3_overlay_bilinear(
            dst, line0, line1, count, dudx, y_coeff);
        if (done != count) {
            fprintf(stderr, "overlay benchmark expected full vector coverage, got %d pixels\n", done);
            break;
        }
        checksum += dst[(it * 17) % count];
    }
    end = clock();
    simd_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;

    printf("Overlay bilinear benchmark (%d pixels, %d iterations): scalar %.2f ms, AVX2 plus tail %.2f ms, checksum %08x\n",
           count, iterations, scalar_ms, simd_ms, (uint32_t)checksum);
    if (simd_ms > 0.0)
        printf("Overlay speed ratio (scalar / AVX2): %.3fx\n", scalar_ms / simd_ms);

    free(line0); free(line1);
}



#if defined(_WIN64)
/* Standalone VEX.256 iterator prototype harness; it is not called by the production emulator JIT. */
static void
jit_emit_u8(uint8_t *code, size_t *position, uint8_t value)
{
    code[(*position)++] = value;
}

static void
jit_emit_u32(uint8_t *code, size_t *position, uint32_t value)
{
    for (int shift = 0; shift < 32; shift += 8)
        jit_emit_u8(code, position, (uint8_t)(value >> shift));
}

static void
jit_emit_u64(uint8_t *code, size_t *position, uint64_t value)
{
    for (int shift = 0; shift < 64; shift += 8)
        jit_emit_u8(code, position, (uint8_t)(value >> shift));
}

static void
jit_emit_ymm_load_state(uint8_t *code, size_t *position, int ymm, int offset)
{
    jit_emit_u8(code, position, 0xc4);
    jit_emit_u8(code, position, 0x61);
    jit_emit_u8(code, position, 0x7e);
    jit_emit_u8(code, position, 0x6f);
    jit_emit_u8(code, position, (uint8_t)(0x87 | ((ymm & 7) << 3)));
    jit_emit_u32(code, position, (uint32_t)offset);
}

static void
jit_emit_ymm_store_state(uint8_t *code, size_t *position, int ymm, int offset)
{
    jit_emit_u8(code, position, 0xc4);
    jit_emit_u8(code, position, 0x61);
    jit_emit_u8(code, position, 0x7e);
    jit_emit_u8(code, position, 0x7f);
    jit_emit_u8(code, position, (uint8_t)(0x87 | ((ymm & 7) << 3)));
    jit_emit_u32(code, position, (uint32_t)offset);
}

static void
jit_emit_ymm_add_state(uint8_t *code, size_t *position, int ymm, int offset)
{
    jit_emit_u8(code, position, 0xc4);
    jit_emit_u8(code, position, 0x61);
    jit_emit_u8(code, position, (uint8_t)(0x05 | ((~ymm & 0x0f) << 3)));
    jit_emit_u8(code, position, 0xd4);
    jit_emit_u8(code, position, (uint8_t)(0x87 | ((ymm & 7) << 3)));
    jit_emit_u32(code, position, (uint32_t)offset);
}

static void
jit_emit_ymm_add_const_r10(uint8_t *code, size_t *position, int ymm, int offset)
{
    jit_emit_u8(code, position, 0xc4);
    jit_emit_u8(code, position, 0x41);
    jit_emit_u8(code, position, (uint8_t)(0x05 | ((~ymm & 0x0f) << 3)));
    jit_emit_u8(code, position, 0xd4);
    jit_emit_u8(code, position, (uint8_t)(0x82 | ((ymm & 7) << 3)));
    jit_emit_u32(code, position, (uint32_t)offset);
}

typedef void (*voodoo_jit_ymm_test_fn)(uint64_t *state);

static int
check_generated_ymm_prototype(void)
{
    _Alignas(32) uint64_t state[16];
    _Alignas(32) uint64_t round_and_unround[8] = {
        UINT64_C(0x2000), UINT64_C(0x2000), 0, 0,
        UINT64_C(0xffffffffffffe000), UINT64_C(0xffffffffffffe000), 0, 0
    };
    uint64_t expected[8];
    uint8_t *code;
    size_t position = 0;
    voodoo_jit_ymm_test_fn jit;

    if (!compaq_voodoo3_avx2_available())
        return 0;

    for (int i = 0; i < 8; i++) {
        state[i] = UINT64_C(0x1020304050607080) + (uint64_t)i * UINT64_C(0x111111111111111);
        state[8 + i] = UINT64_C(0x0102030405060708) + (uint64_t)i * UINT64_C(0x100010001);
        expected[i] = state[i] + state[8 + i];
    }

    code = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT,
                                   PAGE_EXECUTE_READWRITE);
    if (!code) {
        fprintf(stderr, "VirtualAlloc failed for generated AVX2 prototype test (error=%lu)\n",
                (unsigned long)GetLastError());
        return 1;
    }

    /* Win64 entry: save RDI, allocate the same 0x90-byte test frame, save XMM13/14. */
    jit_emit_u8(code, &position, 0x57);                         /*PUSH RDI*/
    jit_emit_u8(code, &position, 0x48); jit_emit_u8(code, &position, 0x81);
    jit_emit_u8(code, &position, 0xec); jit_emit_u32(code, &position, 0x90); /*SUB RSP,0x90*/
    jit_emit_u8(code, &position, 0xf3); jit_emit_u8(code, &position, 0x44);
    jit_emit_u8(code, &position, 0x0f); jit_emit_u8(code, &position, 0x7f);
    jit_emit_u8(code, &position, 0x6c); jit_emit_u8(code, &position, 0x24);
    jit_emit_u8(code, &position, 0x70);                        /*MOVDQU [RSP+112],XMM13*/
    jit_emit_u8(code, &position, 0xf3); jit_emit_u8(code, &position, 0x44);
    jit_emit_u8(code, &position, 0x0f); jit_emit_u8(code, &position, 0x7f);
    jit_emit_u8(code, &position, 0xb4); jit_emit_u8(code, &position, 0x24);
    jit_emit_u32(code, &position, 128);                        /*MOVDQU [RSP+128],XMM14*/

    jit_emit_u8(code, &position, 0x48); jit_emit_u8(code, &position, 0x89);
    jit_emit_u8(code, &position, 0xcf);                        /*MOV RDI,RCX*/
    jit_emit_u8(code, &position, 0x49); jit_emit_u8(code, &position, 0xba);
    jit_emit_u64(code, &position, (uint64_t)(uintptr_t)round_and_unround); /*MOV R10,imm64*/

    /* YMM13: TMU S/T; apply perspective round, pixel step, then remove the round. */
    jit_emit_ymm_load_state(code, &position, 13, 0);
    jit_emit_ymm_add_const_r10(code, &position, 13, 0);
    jit_emit_ymm_add_state(code, &position, 13, 64);
    jit_emit_ymm_add_const_r10(code, &position, 13, 32);
    jit_emit_ymm_store_state(code, &position, 13, 0);

    /* YMM14: TMU W/W and the packed global-W/pixel/texel counters. */
    jit_emit_ymm_load_state(code, &position, 14, 32);
    jit_emit_ymm_add_state(code, &position, 14, 96);
    jit_emit_ymm_store_state(code, &position, 14, 32);
    jit_emit_u8(code, &position, 0xc5); jit_emit_u8(code, &position, 0xf8);
    jit_emit_u8(code, &position, 0x77);                        /*VZEROUPPER*/

    /* Restore the two nonvolatile XMM low halves, including the disp32 slot at +128. */
    jit_emit_u8(code, &position, 0xf3); jit_emit_u8(code, &position, 0x44);
    jit_emit_u8(code, &position, 0x0f); jit_emit_u8(code, &position, 0x6f);
    jit_emit_u8(code, &position, 0x6c); jit_emit_u8(code, &position, 0x24);
    jit_emit_u8(code, &position, 0x70);                        /*MOVDQU XMM13,[RSP+112]*/
    jit_emit_u8(code, &position, 0xf3); jit_emit_u8(code, &position, 0x44);
    jit_emit_u8(code, &position, 0x0f); jit_emit_u8(code, &position, 0x6f);
    jit_emit_u8(code, &position, 0xb4); jit_emit_u8(code, &position, 0x24);
    jit_emit_u32(code, &position, 128);                        /*MOVDQU XMM14,[RSP+128]*/
    jit_emit_u8(code, &position, 0x48); jit_emit_u8(code, &position, 0x81);
    jit_emit_u8(code, &position, 0xc4); jit_emit_u32(code, &position, 0x90); /*ADD RSP,0x90*/
    jit_emit_u8(code, &position, 0x5f);                        /*POP RDI*/
    jit_emit_u8(code, &position, 0xc3);                        /*RET*/

    if (!FlushInstructionCache(GetCurrentProcess(), code, position)) {
        fprintf(stderr, "FlushInstructionCache failed for generated AVX2 prototype test\n");
        VirtualFree(code, 0, MEM_RELEASE);
        return 1;
    }

    jit = (voodoo_jit_ymm_test_fn)(void *)code;
    jit(state);

    for (int i = 0; i < 8; i++) {
        if (state[i] != expected[i]) {
            fprintf(stderr, "generated YMM JIT mismatch lane=%d actual=%016llx expected=%016llx\n",
                    i, (unsigned long long)state[i], (unsigned long long)expected[i]);
            VirtualFree(code, 0, MEM_RELEASE);
            return 1;
        }
    }

    VirtualFree(code, 0, MEM_RELEASE);
    printf("Generated Win64 AVX2 iterator prototype passed (YMM13/14, R10 const gather, +128 disp32 save/restore).\n");
    return 0;
}
#else
static int
check_generated_ymm_prototype(void)
{
    return 0;
}
#endif

static uint64_t
test_random64(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * UINT64_C(2685821657736338717);
}

static int
check_iter_stw(void)
{
    uint64_t state[8];
    uint64_t expected[8];
    uint64_t step[8];
    uint64_t random_state = UINT64_C(0x6a09e667f3bcc909);

    for (int trial = 0; trial < 100000; trial++) {
        for (int lane = 0; lane < 8; lane++) {
            state[lane] = test_random64(&random_state);
            step[lane] = test_random64(&random_state);
            expected[lane] = state[lane] + step[lane];
        }

        compaq_voodoo3_iter_stw(state, step);
        for (int lane = 0; lane < 8; lane++) {
            if (state[lane] != expected[lane]) {
                fprintf(stderr,
                        "3D JIT iterator mismatch trial=%d lane=%d actual=%016llx expected=%016llx\n",
                        trial, lane, (unsigned long long)state[lane],
                        (unsigned long long)expected[lane]);
                return 1;
            }
        }
    }

    /* Counter qword: low dword increments pixel_count, high dword remains zero. */
    {
        uint64_t packed_state[8] = {0};
        uint64_t packed_step[8] = {0};
        packed_state[7] = UINT64_C(0x00000000fffffffe);
        packed_step[7] = UINT64_C(0x0000000000000001);
        compaq_voodoo3_iter_stw(packed_state, packed_step);
        if (packed_state[7] != UINT64_C(0x00000000ffffffff)) {
            fprintf(stderr, "3D JIT packed pixel counter mismatch: %016llx\n",
                    (unsigned long long)packed_state[7]);
            return 1;
        }
        compaq_voodoo3_iter_stw(packed_state, packed_step);
        if (packed_state[7] != UINT64_C(0x0000000100000000)) {
            fprintf(stderr, "3D JIT packed counter carry mismatch: %016llx\n",
                    (unsigned long long)packed_state[7]);
            return 1;
        }
    }

    return 0;
}

static volatile uint64_t iterator_benchmark_sink;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((target("sse2,no-avx")))
#endif
static double
benchmark_iter_stw_sse2(uint64_t state[8], const uint64_t step[8], int iterations)
{
    const __m128i step0 = _mm_loadu_si128((const __m128i *)(const void *)&step[0]);
    const __m128i step1 = _mm_loadu_si128((const __m128i *)(const void *)&step[2]);
    const __m128i step2 = _mm_loadu_si128((const __m128i *)(const void *)&step[4]);
    const __m128i step3 = _mm_loadu_si128((const __m128i *)(const void *)&step[6]);
    __m128i s0 = _mm_loadu_si128((const __m128i *)(const void *)&state[0]);
    __m128i s1 = _mm_loadu_si128((const __m128i *)(const void *)&state[2]);
    __m128i s2 = _mm_loadu_si128((const __m128i *)(const void *)&state[4]);
    __m128i s3 = _mm_loadu_si128((const __m128i *)(const void *)&state[6]);
    const volatile uint64_t *observed = (const volatile uint64_t *)state;
    uint64_t checksum = 0;
    const clock_t begin = clock();

    for (int it = 0; it < iterations; it++) {
        s0 = _mm_add_epi64(s0, step0);
        s1 = _mm_add_epi64(s1, step1);
        s2 = _mm_add_epi64(s2, step2);
        s3 = _mm_add_epi64(s3, step3);
        _mm_storeu_si128((__m128i *)(void *)&state[0], s0);
        _mm_storeu_si128((__m128i *)(void *)&state[2], s1);
        _mm_storeu_si128((__m128i *)(void *)&state[4], s2);
        _mm_storeu_si128((__m128i *)(void *)&state[6], s3);
        /* Model the next pixel's shader reading the updated iterator state. */
        checksum += observed[0] ^ observed[1] ^ observed[2] ^ observed[3] ^
                    observed[4] ^ observed[5] ^ observed[6] ^ observed[7];
    }

    iterator_benchmark_sink = checksum;
    return 1000.0 * (double)(clock() - begin) / CLOCKS_PER_SEC;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((target("avx2")))
#endif
static double
benchmark_iter_stw_avx2(uint64_t state[8], const uint64_t step[8], int iterations)
{
    const __m256i step0 = _mm256_loadu_si256((const __m256i *)(const void *)&step[0]);
    const __m256i step1 = _mm256_loadu_si256((const __m256i *)(const void *)&step[4]);
    const volatile uint64_t *observed = (const volatile uint64_t *)state;
    uint64_t checksum = 0;
    const clock_t begin = clock();

    /*
     * Model the generated prototype sequence: reload the live iterator state for
     * each pixel, apply two 256-bit additions, store both vectors, then clear
     * AVX upper state before the next pixel's legacy SSE2 shading instructions.
     * The volatile reads model the following shading pass consuming that state.
     */
    for (int it = 0; it < iterations; it++) {
        const __m256i a0 = _mm256_loadu_si256((const __m256i *)(const void *)&state[0]);
        const __m256i a1 = _mm256_loadu_si256((const __m256i *)(const void *)&state[4]);
        const __m256i updated0 = _mm256_add_epi64(a0, step0);
        const __m256i updated1 = _mm256_add_epi64(a1, step1);
        _mm256_storeu_si256((__m256i *)(void *)&state[0], updated0);
        _mm256_storeu_si256((__m256i *)(void *)&state[4], updated1);
        _mm256_zeroupper();
        checksum += observed[0] ^ observed[1] ^ observed[2] ^ observed[3] ^
                    observed[4] ^ observed[5] ^ observed[6] ^ observed[7];
    }

    iterator_benchmark_sink = checksum;
    return 1000.0 * (double)(clock() - begin) / CLOCKS_PER_SEC;
}

static void
benchmark_iter_stw(void)
{
    enum { iterations = 500000 };
    _Alignas(32) uint64_t state_sse[8] = {
        0x100000001ull, 0x200000002ull, 0x300000003ull, 0x400000004ull,
        0x500000005ull, 0x600000006ull, 0x700000007ull, 1ull
    };
    _Alignas(32) uint64_t state_avx[8];
    _Alignas(32) uint64_t step[8] = {
        0x10001ull, 0x20002ull, 0x30003ull, 0x40004ull,
        0x50005ull, 0x60006ull, 0x70007ull, 1ull
    };
    volatile uint64_t checksum = 0;
    const double sse_ms = benchmark_iter_stw_sse2(state_sse, step, iterations);
    double avx_ms;

    checksum += state_sse[0] + state_sse[7];
    if (!compaq_voodoo3_avx2_available()) {
        printf("3D AVX2 iterator prototype benchmark: AVX2 unavailable; SSE2 reference %.2f ms\n", sse_ms);
        return;
    }

    memcpy(state_avx, (const void[]){
        0x100000001ull, 0x200000002ull, 0x300000003ull, 0x400000004ull,
        0x500000005ull, 0x600000006ull, 0x700000007ull, 1ull
    }, sizeof(state_avx));
    avx_ms = benchmark_iter_stw_avx2(state_avx, step, iterations);
    checksum += state_avx[0] + state_avx[7];

    if (memcmp(state_sse, state_avx, sizeof(state_sse)) != 0) {
        fprintf(stderr, "3D JIT SSE2/AVX2 iterator benchmark states diverged\n");
        return;
    }

    printf("3D JIT iterator update (%d pixels): SSE2 %.2f ms, AVX2+VZEROUPPER %.2f ms, checksum %016llx\n",
           iterations, sse_ms, avx_ms, (unsigned long long)checksum);
    if (avx_ms > 0.0)
        printf("3D JIT iterator speed ratio (SSE2 / AVX2): %.3fx\n", sse_ms / avx_ms);
}


static void
benchmark_rgb565_lut(void)
{
    enum { count = 640 * 480, iterations = 120 };
    uint16_t *src = (uint16_t *)malloc((size_t)count * sizeof(uint16_t));
    uint32_t *dst = (uint32_t *)malloc((size_t)count * sizeof(uint32_t));
    uint32_t lut[128];
    volatile uint32_t checksum = 0;
    clock_t begin, end;
    double scalar_ms, ssse3_ms = 0.0, avx2_ms = 0.0;

    if (!src || !dst) {
        fprintf(stderr, "RGB565 CLUT benchmark skipped: allocation failed\n");
        free(src); free(dst);
        return;
    }
    build_rgb565_lut(lut);
    for (int x = 0; x < count; x++)
        src[x] = (uint16_t)((x * 40503u + (x >> 3)) & 0xffffu);

    begin = clock();
    for (int it = 0; it < iterations; it++) {
        rgb565_lut_scalar(dst, (const uint8_t *)src, count, lut, 0xff000000u);
        checksum += dst[(it * 7919) % count];
    }
    end = clock();
    scalar_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
    if (__builtin_cpu_supports("ssse3")) {
        begin = clock();
        for (int it = 0; it < iterations; it++) {
            const int done = rgb565_lut_ssse3(dst, (const uint8_t *)src, count, lut, 0xff000000u);
            rgb565_lut_scalar(dst + done, (const uint8_t *)src + (size_t)done * 2,
                              count - done, lut, 0xff000000u);
            checksum += dst[(it * 7919) % count];
        }
        end = clock();
        ssse3_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;
    }
#endif

    if (compaq_voodoo3_avx2_available()) {
        begin = clock();
        for (int it = 0; it < iterations; it++) {
            const int done = compaq_voodoo3_rgb565_lut(dst, (const uint8_t *)src,
                                                       count, lut, 0xff000000u);
            rgb565_lut_scalar(dst + done, (const uint8_t *)src + (size_t)done * 2,
                              count - done, lut, 0xff000000u);
            checksum += dst[(it * 7919) % count];
        }
        end = clock();
        avx2_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;
    }

    printf("RGB565 CLUT conversion (%d x %d, %d iterations): scalar %.2f ms, SSSE3 %.2f ms, AVX2 triple-gather %.2f ms, checksum %08x\n",
           640, 480, iterations, scalar_ms, ssse3_ms, avx2_ms, (uint32_t)checksum);
    if (ssse3_ms > 0.0)
        printf("SSSE3 / scalar speed ratio: %.3fx\n", scalar_ms / ssse3_ms);
    if (avx2_ms > 0.0 && ssse3_ms > 0.0)
        printf("AVX2 / SSSE3 speed ratio: %.3fx\n", ssse3_ms / avx2_ms);

    free(src); free(dst);
}

static void
benchmark(void)
{
    enum { count = 640 * 480, iterations = 160 };
    uint16_t *src = (uint16_t *)malloc((size_t)count * sizeof(uint16_t));
    uint32_t *palette = (uint32_t *)malloc(PIXELS * sizeof(uint32_t));
    uint32_t *dst = (uint32_t *)malloc((size_t)count * sizeof(uint32_t));
    volatile uint32_t checksum = 0;
    clock_t begin, end;
    double scalar_ms, simd_ms;

    if (!src || !palette || !dst) {
        fprintf(stderr, "benchmark skipped: allocation failed\n");
        free(src); free(palette); free(dst);
        return;
    }
    for (int i = 0; i < count; i++)
        src[i] = (uint16_t)((i * 40503u + (i >> 3)) & 0xffffu);
    for (uint32_t i = 0; i < PIXELS; i++)
        palette[i] = palette_value(i);

    begin = clock();
    for (int it = 0; it < iterations; it++) {
        for (int i = 0; i < count; i++)
            dst[i] = palette[src[i]];
        checksum += dst[(it * 7919) % count];
    }
    end = clock();
    scalar_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;

    begin = clock();
    for (int it = 0; it < iterations; it++) {
        const int done = compaq_voodoo3_rgb565_lookup(
            dst, (const uint8_t *)src, count, palette);
        for (int i = done; i < count; i++)
            dst[i] = palette[src[i]];
        checksum += dst[(it * 7919) % count];
    }
    end = clock();
    simd_ms = 1000.0 * (double)(end - begin) / CLOCKS_PER_SEC;

    printf("RGB565 palette lookup benchmark (%d x %d, %d iterations): scalar %.2f ms, dispatched %.2f ms, checksum %08x\n",
           640, 480, iterations, scalar_ms, simd_ms, (uint32_t)checksum);
    if (simd_ms > 0.0)
        printf("Observed speed ratio (scalar / dispatched): %.3fx\n", scalar_ms / simd_ms);

    free(src); free(palette); free(dst);
}

int
main(void)
{
    printf("Compaq Voodoo3 AVX2 kernels: %s\n",
           compaq_voodoo3_avx2_available() ? "AVX2 available" : "AVX2 unavailable; scalar fallback");
    if (check_fallback_dispatch() || check_lookup() || check_expand() || check_rgb565_lut() || check_overlay_bilinear() || check_overlay_scale_h() || check_iter_stw() || check_generated_ymm_prototype()) {
        fprintf(stderr, "SIMD parity tests FAILED\n");
        return 1;
    }
    printf("SIMD parity tests passed (exhaustive 65,536 RGB565 values when AVX2 is available).\n");
    if (compaq_voodoo3_avx2_available()) {
        benchmark();
        benchmark_rgb565_lut();
        benchmark_overlay_bilinear();
        benchmark_overlay_scale_h();
        benchmark_iter_stw();
    }
    return 0;
}
