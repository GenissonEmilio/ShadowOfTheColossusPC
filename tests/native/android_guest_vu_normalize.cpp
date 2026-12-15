#include "ps2_runtime_macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{
    uint32_t normalizeReference(uint32_t bits)
    {
        const uint32_t sign = bits & 0x80000000u;
        const uint32_t exponent = bits & 0x7F800000u;
        if (exponent == 0u)
            return sign;
        if (exponent == 0x7F800000u)
            return sign | 0x7F7FFFFFu;
        return bits;
    }

    [[gnu::noinline]] bool checkVector(const std::array<uint32_t, 4> &inputs)
    {
        __m128 vector;
        std::memcpy(&vector, inputs.data(), sizeof(vector));
        const __m128 normalized = ps2VuNormalize(vector);
        std::array<uint32_t, 4> actual;
        std::memcpy(actual.data(), &normalized, sizeof(normalized));

        for (std::size_t lane = 0; lane < inputs.size(); ++lane)
        {
            const uint32_t expected = normalizeReference(inputs[lane]);
            if (actual[lane] != expected)
            {
                std::fprintf(stderr, "VU normalization failed for lane %zu, 0x%08x: expected 0x%08x, got 0x%08x\n",
                             lane, inputs[lane], expected, actual[lane]);
                return false;
            }
        }
        return true;
    }
}

int main()
{
    const std::array edgeCases{
        std::array{0x00000000u, 0x80000000u, 0x00000001u, 0x80000001u},
        std::array{0x007FFFFFu, 0x807FFFFFu, 0x00800000u, 0x80800000u},
        std::array{0x3F800000u, 0xBF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu},
        std::array{0x7F800000u, 0xFF800000u, 0x7F800001u, 0xFF800001u},
        std::array{0x7FC0C0DEu, 0xFFC0C0DEu, 0x7FFFFFFFu, 0xFFFFFFFFu},
    };
    for (const auto &vector : edgeCases)
    {
        if (!checkVector(vector))
            return 1;
    }

    // Include every exponent, sign, and the boundaries of the mantissa.
    constexpr std::array mantissas{0u, 1u, 0x003FFFFFu, 0x007FFFFFu};
    for (uint32_t exponent = 0; exponent < 256u; ++exponent)
    {
        for (uint32_t sign : {0u, 0x80000000u})
        {
            std::array<uint32_t, 4> vector;
            for (std::size_t lane = 0; lane < vector.size(); ++lane)
                vector[lane] = sign | (exponent << 23) | mantissas[lane];
            if (!checkVector(vector))
                return 1;
        }
    }

    std::puts("VU normalization passed 2,068 bit patterns");
    return 0;
}
