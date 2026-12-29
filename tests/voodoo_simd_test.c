/*
 * Correctness and microbenchmark checks for the Compaq Voodoo3 AVX2 kernels.
 * Build with a baseline x86-64 compiler: AVX2 is function-targeted, not global.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
    if (check_fallback_dispatch() || check_lookup() || check_expand()) {
        fprintf(stderr, "SIMD parity tests FAILED\n");
        return 1;
    }
    printf("SIMD parity tests passed (exhaustive 65,536 RGB565 values when AVX2 is available).\n");
    if (compaq_voodoo3_avx2_available())
        benchmark();
    return 0;
}
