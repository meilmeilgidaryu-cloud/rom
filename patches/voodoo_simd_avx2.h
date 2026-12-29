/*
 * Compaq Voodoo3 3500 AVX2 scanout kernels.
 *
 * These kernels are deliberately isolated from the emulator's baseline
 * instruction set. GCC/Clang compile only the functions below for AVX2;
 * the callers remain baseline x86-64 and perform runtime CPU dispatch.
 *
 * The emulator's original arithmetic and lookup semantics are preserved.
 */
#ifndef COMPAQ_VOODOO3_SIMD_AVX2_H
#define COMPAQ_VOODOO3_SIMD_AVX2_H

#include <stddef.h>
#include <stdint.h>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#    include <immintrin.h>
#    if !defined(COMPAQ_VOODOO3_DISABLE_AVX2)
#        define COMPAQ_VOODOO3_HAVE_AVX2_KERNEL 1
#        define COMPAQ_VOODOO3_AVX2_TARGET __attribute__((target("avx2")))
#    else
#        define COMPAQ_VOODOO3_HAVE_AVX2_KERNEL 0
#        define COMPAQ_VOODOO3_AVX2_TARGET
#    endif
#else
#    define COMPAQ_VOODOO3_HAVE_AVX2_KERNEL 0
#    define COMPAQ_VOODOO3_AVX2_TARGET
#endif

/*
 * Return non-zero only when the current processor can execute AVX2.
 * This function itself is compiled for the baseline x86-64 ISA.
 */
static inline int
compaq_voodoo3_avx2_available(void)
{
#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
    return __builtin_cpu_supports("avx2") != 0;
#else
    return 0;
#endif
}

#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
/*
 * RGB565 palette lookup: eight 16-bit pixel indices are widened, gathered
 * from the 32-bit lookup table, then written as eight 32-bit host pixels.
 * Unaligned source and destination pointers are supported.
 */
COMPAQ_VOODOO3_AVX2_TARGET
static inline int
compaq_voodoo3_rgb565_lookup_avx2(uint32_t *dst, const uint8_t *src,
                                  int count, const uint32_t *palette)
{
    int x = 0;

    for (; x + 8 <= count; x += 8) {
        const __m128i packed = _mm_loadu_si128(
            (const __m128i *)(const void *)(src + (size_t)x * 2));
        const __m256i indices = _mm256_cvtepu16_epi32(packed);
        const __m256i pixels = _mm256_i32gather_epi32(
            (const int *)(const void *)palette, indices, 4);
        _mm256_storeu_si256((__m256i *)(void *)(dst + x), pixels);
    }

    return x;
}

/*
 * Expand the three-channel 565 CLUT mapping used by Banshee overlay scanout.
 * Each 16-bit pixel contributes one blue, green and red table index. The
 * table ranges are disjoint byte lanes, so OR exactly matches the upstream
 * SSSE3 XOR-combine implementation.
 */
COMPAQ_VOODOO3_AVX2_TARGET
static inline int
compaq_voodoo3_rgb565_lut_avx2(uint32_t *dst, const uint8_t *src,
                               int count, const uint32_t *lut, uint32_t alpha)
{
    const __m256i blue_mask = _mm256_set1_epi32(0x001f);
    const __m256i green_mask = _mm256_set1_epi32(0x003f);
    const __m256i green_base = _mm256_set1_epi32(32);
    const __m256i red_base = _mm256_set1_epi32(96);
    const __m256i alpha_bits = _mm256_set1_epi32((int)(alpha & 0xff000000u));
    int x = 0;

    for (; x + 8 <= count; x += 8) {
        const __m128i packed = _mm_loadu_si128(
            (const __m128i *)(const void *)(src + (size_t)x * 2));
        const __m256i color = _mm256_cvtepu16_epi32(packed);
        const __m256i blue_index = _mm256_and_si256(color, blue_mask);
        const __m256i green_index = _mm256_add_epi32(
            _mm256_and_si256(_mm256_srli_epi32(color, 5), green_mask), green_base);
        const __m256i red_index = _mm256_add_epi32(
            _mm256_srli_epi32(color, 11), red_base);
        const __m256i blue = _mm256_i32gather_epi32(
            (const int *)(const void *)lut, blue_index, 4);
        const __m256i green = _mm256_i32gather_epi32(
            (const int *)(const void *)lut, green_index, 4);
        const __m256i red = _mm256_i32gather_epi32(
            (const int *)(const void *)lut, red_index, 4);
        const __m256i rgb = _mm256_or_si256(_mm256_or_si256(blue, green), red);

        _mm256_storeu_si256((__m256i *)(void *)(dst + x),
                            _mm256_or_si256(rgb, alpha_bits));
    }

    return x;
}

/*
 * Expand RGB565 to the same 0xAARRGGBB bit layout as the existing Banshee
 * scanout fallback. This intentionally does not replicate low color bits:
 * it preserves the exact legacy bit-shift behavior for pixel parity.
 */
COMPAQ_VOODOO3_AVX2_TARGET
static inline int
compaq_voodoo3_rgb565_expand_avx2(uint32_t *dst, const uint8_t *src,
                                  int count, uint32_t alpha)
{
    const __m256i blue_mask = _mm256_set1_epi32(0x001f);
    const __m256i green_mask = _mm256_set1_epi32(0x07e0);
    const __m256i red_mask = _mm256_set1_epi32(0xf800);
    const __m256i alpha_bits = _mm256_set1_epi32((int)alpha);
    int x = 0;

    for (; x + 8 <= count; x += 8) {
        const __m128i packed = _mm_loadu_si128(
            (const __m128i *)(const void *)(src + (size_t)x * 2));
        const __m256i c = _mm256_cvtepu16_epi32(packed);
        const __m256i b = _mm256_slli_epi32(_mm256_and_si256(c, blue_mask), 3);
        const __m256i g = _mm256_slli_epi32(_mm256_and_si256(c, green_mask), 5);
        const __m256i r = _mm256_slli_epi32(_mm256_and_si256(c, red_mask), 8);
        const __m256i rgb = _mm256_or_si256(_mm256_or_si256(b, g), r);
        _mm256_storeu_si256((__m256i *)(void *)(dst + x),
                            _mm256_or_si256(rgb, alpha_bits));
    }

    return x;
}
/*
 * Four-sample bilinear video overlay interpolation. The math intentionally
 * mirrors banshee_overlay_bilinear(): 16-bit truncated coefficients,
 * 32-bit wrapping coefficient products, RGB-only output and the exact
 * integer-coordinate special case.
 */
COMPAQ_VOODOO3_AVX2_TARGET
static inline int
compaq_voodoo3_overlay_bilinear_avx2(uint32_t *dst, const uint32_t *line0,
                                     const uint32_t *line1, int count,
                                     uint32_t dudx, unsigned int y_coeff)
{
    const __m256i lanes = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i step = _mm256_set1_epi32((int)dudx);
    const __m256i one = _mm256_set1_epi32(1);
    const __m256i zero = _mm256_setzero_si256();
    const __m256i full = _mm256_set1_epi32(0x10000);
    const __m256i yv = _mm256_set1_epi32((int)y_coeff);
    const __m256i inv_y = _mm256_set1_epi32((int)(0x10000u - y_coeff));
    const __m256i byte_mask = _mm256_set1_epi32(0xff);
    const __m256i rgb_mask = _mm256_set1_epi32(0x00ffffff);
    int x = 0;

    for (; x + 8 <= count; x += 8) {
        const uint32_t base_pos = (uint32_t)x * dudx;
        const __m256i pos = _mm256_add_epi32(
            _mm256_set1_epi32((int)base_pos),
            _mm256_mullo_epi32(lanes, step));
        const __m256i index0 = _mm256_srli_epi32(pos, 20);
        const __m256i index1 = _mm256_add_epi32(index0, one);
        const __m256i x_coeff = _mm256_srli_epi32(
            _mm256_and_si256(pos, _mm256_set1_epi32(0x000fffff)), 4);
        const __m256i inv_x = _mm256_sub_epi32(full, x_coeff);

        /* Match the original uint32_t multiplication followed by >> 16. */
        const __m256i coefficient_mask = _mm256_set1_epi32(0xffff);
        const __m256i c0 = _mm256_and_si256(
            _mm256_srli_epi32(_mm256_mullo_epi32(inv_x, inv_y), 16), coefficient_mask);
        const __m256i c1 = _mm256_and_si256(
            _mm256_srli_epi32(_mm256_mullo_epi32(x_coeff, inv_y), 16), coefficient_mask);
        const __m256i c2 = _mm256_and_si256(
            _mm256_srli_epi32(_mm256_mullo_epi32(inv_x, yv), 16), coefficient_mask);
        const __m256i c3 = _mm256_and_si256(
            _mm256_srli_epi32(_mm256_mullo_epi32(x_coeff, yv), 16), coefficient_mask);

        const __m256i top0 = _mm256_i32gather_epi32(
            (const int *)(const void *)line0, index0, 4);
        const __m256i top1 = _mm256_i32gather_epi32(
            (const int *)(const void *)line0, index1, 4);
        const __m256i bottom0 = _mm256_i32gather_epi32(
            (const int *)(const void *)line1, index0, 4);
        const __m256i bottom1 = _mm256_i32gather_epi32(
            (const int *)(const void *)line1, index1, 4);

        const __m256i b0 = _mm256_and_si256(top0, byte_mask);
        const __m256i b1 = _mm256_and_si256(top1, byte_mask);
        const __m256i b2 = _mm256_and_si256(bottom0, byte_mask);
        const __m256i b3 = _mm256_and_si256(bottom1, byte_mask);
        const __m256i g0 = _mm256_and_si256(_mm256_srli_epi32(top0, 8), byte_mask);
        const __m256i g1 = _mm256_and_si256(_mm256_srli_epi32(top1, 8), byte_mask);
        const __m256i g2 = _mm256_and_si256(_mm256_srli_epi32(bottom0, 8), byte_mask);
        const __m256i g3 = _mm256_and_si256(_mm256_srli_epi32(bottom1, 8), byte_mask);
        const __m256i r0 = _mm256_and_si256(_mm256_srli_epi32(top0, 16), byte_mask);
        const __m256i r1 = _mm256_and_si256(_mm256_srli_epi32(top1, 16), byte_mask);
        const __m256i r2 = _mm256_and_si256(_mm256_srli_epi32(bottom0, 16), byte_mask);
        const __m256i r3 = _mm256_and_si256(_mm256_srli_epi32(bottom1, 16), byte_mask);

        const __m256i bsum = _mm256_add_epi32(
            _mm256_add_epi32(_mm256_mullo_epi32(b0, c0), _mm256_mullo_epi32(b1, c1)),
            _mm256_add_epi32(_mm256_mullo_epi32(b2, c2), _mm256_mullo_epi32(b3, c3)));
        const __m256i gsum = _mm256_add_epi32(
            _mm256_add_epi32(_mm256_mullo_epi32(g0, c0), _mm256_mullo_epi32(g1, c1)),
            _mm256_add_epi32(_mm256_mullo_epi32(g2, c2), _mm256_mullo_epi32(g3, c3)));
        const __m256i rsum = _mm256_add_epi32(
            _mm256_add_epi32(_mm256_mullo_epi32(r0, c0), _mm256_mullo_epi32(r1, c1)),
            _mm256_add_epi32(_mm256_mullo_epi32(r2, c2), _mm256_mullo_epi32(r3, c3)));

        __m256i pixel = _mm256_or_si256(
            _mm256_or_si256(_mm256_srli_epi32(bsum, 16),
                            _mm256_slli_epi32(_mm256_srli_epi32(gsum, 16), 8)),
            _mm256_slli_epi32(_mm256_srli_epi32(rsum, 16), 16));

        if (y_coeff == 0) {
            const __m256i exact_integer_x = _mm256_cmpeq_epi32(x_coeff, zero);
            const __m256i original_pixel = _mm256_and_si256(top0, rgb_mask);
            pixel = _mm256_blendv_epi8(pixel, original_pixel, exact_integer_x);
        }

        _mm256_storeu_si256((__m256i *)(void *)(dst + x), pixel);
    }

    return x;
}

/* AVX2 horizontal overlay scale: gather the source pixel selected by Dudx. */
COMPAQ_VOODOO3_AVX2_TARGET
static inline int
compaq_voodoo3_overlay_scale_h_avx2(uint32_t *dst, const uint32_t *src,
                                    int count, uint32_t dudx)
{
    const __m256i lanes = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i step = _mm256_set1_epi32((int)dudx);
    int x = 0;

    for (; x + 8 <= count; x += 8) {
        const uint32_t base_pos = (uint32_t)x * dudx;
        const __m256i pos = _mm256_add_epi32(
            _mm256_set1_epi32((int)base_pos),
            _mm256_mullo_epi32(lanes, step));
        const __m256i indices = _mm256_srli_epi32(pos, 20);
        const __m256i pixels = _mm256_i32gather_epi32(
            (const int *)(const void *)src, indices, 4);
        _mm256_storeu_si256((__m256i *)(void *)(dst + x), pixels);
    }

    return x;
}

#endif

/*
 * Baseline-safe dispatch wrappers return the number of pixels processed.
 * The caller handles the remaining tail with the existing scalar code.
 */
static inline int
compaq_voodoo3_rgb565_lookup(uint32_t *dst, const uint8_t *src, int count,
                             const uint32_t *palette)
{
#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
    if (count >= 8 && compaq_voodoo3_avx2_available())
        return compaq_voodoo3_rgb565_lookup_avx2(dst, src, count, palette);
#else
    (void)dst;
    (void)src;
    (void)count;
    (void)palette;
#endif
    return 0;
}

static inline int
compaq_voodoo3_rgb565_lut(uint32_t *dst, const uint8_t *src, int count,
                          const uint32_t *lut, uint32_t alpha)
{
#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
    if (count >= 8 && compaq_voodoo3_avx2_available())
        return compaq_voodoo3_rgb565_lut_avx2(dst, src, count, lut, alpha);
#else
    (void)dst;
    (void)src;
    (void)count;
    (void)lut;
    (void)alpha;
#endif
    return 0;
}

static inline int
compaq_voodoo3_rgb565_expand(uint32_t *dst, const uint8_t *src, int count,
                             uint32_t alpha)
{
#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
    if (count >= 8 && compaq_voodoo3_avx2_available())
        return compaq_voodoo3_rgb565_expand_avx2(dst, src, count, alpha);
#else
    (void)dst;
    (void)src;
    (void)count;
    (void)alpha;
#endif
    return 0;
}

static inline int
compaq_voodoo3_overlay_bilinear(uint32_t *dst, const uint32_t *line0,
                                const uint32_t *line1, int count,
                                uint32_t dudx, unsigned int y_coeff)
{
#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
    if (count >= 8 && compaq_voodoo3_avx2_available())
        return compaq_voodoo3_overlay_bilinear_avx2(
            dst, line0, line1, count, dudx, y_coeff);
#else
    (void)dst;
    (void)line0;
    (void)line1;
    (void)count;
    (void)dudx;
    (void)y_coeff;
#endif
    return 0;
}

static inline int
compaq_voodoo3_overlay_scale_h(uint32_t *dst, const uint32_t *src,
                               int count, uint32_t dudx)
{
#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
    if (count >= 8 && compaq_voodoo3_avx2_available())
        return compaq_voodoo3_overlay_scale_h_avx2(dst, src, count, dudx);
#else
    (void)dst;
    (void)src;
    (void)count;
    (void)dudx;
#endif
    return 0;
}

/*
 * Advance the eight packed 64-bit values used by the 3D JIT:
 *   [TMU0 S,T, TMU1 S,T, TMU0 W, TMU1 W, W, (pixel_count, texel_count)].
 * The final qword contains the two 32-bit counters in their native layout.
 */
COMPAQ_VOODOO3_AVX2_TARGET
static inline void
compaq_voodoo3_iter_stw_avx2(uint64_t state[8], const uint64_t step[8])
{
    const __m256i state_st = _mm256_loadu_si256((const __m256i *)(const void *)&state[0]);
    const __m256i step_st = _mm256_loadu_si256((const __m256i *)(const void *)&step[0]);
    const __m256i state_w_count = _mm256_loadu_si256((const __m256i *)(const void *)&state[4]);
    const __m256i step_w_count = _mm256_loadu_si256((const __m256i *)(const void *)&step[4]);

    _mm256_storeu_si256((__m256i *)(void *)&state[0], _mm256_add_epi64(state_st, step_st));
    _mm256_storeu_si256((__m256i *)(void *)&state[4], _mm256_add_epi64(state_w_count, step_w_count));
}

static inline void
compaq_voodoo3_iter_stw(uint64_t state[8], const uint64_t step[8])
{
#if COMPAQ_VOODOO3_HAVE_AVX2_KERNEL
    if (compaq_voodoo3_avx2_available()) {
        compaq_voodoo3_iter_stw_avx2(state, step);
        return;
    }
#endif
    for (int i = 0; i < 8; i++)
        state[i] += step[i];
}

#endif /* COMPAQ_VOODOO3_SIMD_AVX2_H */
