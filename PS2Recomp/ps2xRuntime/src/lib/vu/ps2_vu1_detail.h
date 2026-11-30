#ifndef PS2_VU1_DETAIL_H
#define PS2_VU1_DETAIL_H

#include <array>
#include <cstdint>
#if defined(USE_SSE2NEON) || defined(__aarch64__) || defined(__arm64__)
#include "sse2neon.h"
#else
#include <immintrin.h>
#endif

namespace vu1detail
{
    // The operand and flag-free result normalization use the same bit rules.
    // Subnormals become signed zero and Inf/NaN become signed FLT_MAX.
    inline std::array<float, 4> normalizeOperands4(const float *in)
    {
        const __m128i bits = _mm_loadu_si128(reinterpret_cast<const __m128i *>(in));
        const __m128i sign = _mm_and_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const __m128i exponent = _mm_and_si128(_mm_srli_epi32(bits, 23), _mm_set1_epi32(0xFF));
        const __m128i isZeroExp = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
        const __m128i isMaxExp = _mm_cmpeq_epi32(exponent, _mm_set1_epi32(0xFF));
        const __m128i finite = _mm_or_si128(_mm_andnot_si128(isZeroExp, bits), _mm_and_si128(isZeroExp, sign));
        const __m128i clamped = _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF));
        const __m128i result = _mm_or_si128(_mm_andnot_si128(isMaxExp, finite), _mm_and_si128(isMaxExp, clamped));
        std::array<float, 4> out;
        _mm_storeu_si128(reinterpret_cast<__m128i *>(out.data()), result);
        return out;
    }

    // Z/S/U/O for the flag-live, nonsticky writeback. FLT_MAX also reports
    // overflow under round-toward-zero, matching cheapFmacFlags' scalar path.
    inline std::array<uint32_t, 4> cheapFmacFlags4(const float *in)
    {
        const __m128i bits = _mm_loadu_si128(reinterpret_cast<const __m128i *>(in));
        const __m128i magnitude = _mm_and_si128(bits, _mm_set1_epi32(0x7FFFFFFF));
        const __m128i exponent = _mm_and_si128(_mm_srli_epi32(bits, 23), _mm_set1_epi32(0xFF));
        const __m128i zero = _mm_cmpeq_epi32(magnitude, _mm_setzero_si128());
        const __m128i zeroExp = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
        const __m128i maxExp = _mm_cmpeq_epi32(exponent, _mm_set1_epi32(0xFF));
        const __m128i maxFinite = _mm_cmpeq_epi32(magnitude, _mm_set1_epi32(0x7F7FFFFF));
        const __m128i z = _mm_and_si128(zeroExp, _mm_set1_epi32(1));
        const __m128i s = _mm_and_si128(_mm_srli_epi32(bits, 30), _mm_set1_epi32(2));
        const __m128i u = _mm_and_si128(_mm_andnot_si128(zero, zeroExp), _mm_set1_epi32(4));
        const __m128i o = _mm_and_si128(_mm_or_si128(maxExp, maxFinite), _mm_set1_epi32(8));
        std::array<uint32_t, 4> out;
        _mm_storeu_si128(reinterpret_cast<__m128i *>(out.data()),
                        _mm_or_si128(_mm_or_si128(z, s), _mm_or_si128(u, o)));
        return out;
    }
}

// Instruction field extraction helpers
static inline uint8_t DEST(uint32_t i) { return (uint8_t)((i >> 21) & 0xF); }
static inline uint8_t FT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static inline uint8_t FS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static inline uint8_t FD(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static inline uint8_t BC(uint32_t i) { return (uint8_t)(i & 0x3); }

// Lower instruction field helpers
static inline uint8_t LIT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static inline uint8_t LIS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static inline uint8_t LID(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static inline uint8_t VIT(uint32_t i) { return (uint8_t)((i >> 16) & 0xF); }
static inline uint8_t VIS(uint32_t i) { return (uint8_t)((i >> 11) & 0xF); }
static inline uint8_t VID(uint32_t i) { return (uint8_t)((i >> 6) & 0xF); }
static inline int16_t IMM11(uint32_t i) { return (int16_t)(int32_t)((int32_t)(i << 21) >> 21); }
static inline int16_t IMM15(uint32_t i)
{
    uint32_t lo11 = i & 0x7FF;
    uint32_t hi4 = (i >> 21) & 0xF;
    uint32_t raw = (hi4 << 11) | lo11;
    return (int16_t)(int32_t)((int32_t)(raw << 17) >> 17);
}

#endif
