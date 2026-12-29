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

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) && !defined(COMPAQ_VOODOO3_DISABLE_AVX2)
#    include <immintrin.h>
#    define COMPAQ_VOODOO3_HAVE_AVX2_KERNEL 1
#    define COMPAQ_VOODOO3_AVX2_TARGET __attribute__((target("avx2")))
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

#endif /* COMPAQ_VOODOO3_SIMD_AVX2_H */
