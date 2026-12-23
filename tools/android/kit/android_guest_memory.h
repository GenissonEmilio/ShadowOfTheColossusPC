#pragma once

#include "ps2_runtime_macros.h"

namespace ps2_guest_memory
{
    template <typename Value>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::cold]]
#endif
    Value readSlow(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr);

    template <typename Value>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::cold]]
#endif
    void writeSlow(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, Value value);
}

#if defined(PS2X_ANDROID_GUEST_COMPILE) && PS2X_ANDROID_GUEST_COMPILE
namespace ps2_guest_memory
{
    // The first 32 MiB of KUSEG, its uncached mirror, and KSEG0/KSEG1
    // share the same offset once the segment bits below are cleared.
    inline constexpr uint32_t directRamOffsetMask = ~(PS2_KSEG0_BASE | PS2_EE_UNCACHED_RAM_MIRROR_BASE);

    template <typename Value>
    PS2_FORCE_INLINE Value read(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr)
    {
        const uint32_t offset = addr & directRamOffsetMask;
        if (PS2_EXPECT(offset <= PS2_RAM_SIZE - sizeof(Value), 1))
        {
            Value value;
            std::memcpy(&value, rdram + offset, sizeof(value));
            return value;
        }
        return readSlow<Value>(rdram, ctx, runtime, addr);
    }

    template <typename Value>
    PS2_FORCE_INLINE void write(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, Value value)
    {
        const uint32_t offset = addr & directRamOffsetMask;
        if (PS2_EXPECT(offset <= PS2_RAM_SIZE - sizeof(Value), 1))
            std::memcpy(rdram + offset, &value, sizeof(value));
        else
            writeSlow(rdram, ctx, runtime, addr, value);
    }
}

#undef READ8
#undef READ16
#undef READ32
#undef READ64
#undef READ128
#undef WRITE8
#undef WRITE16
#undef WRITE32
#undef WRITE64
#undef WRITE128

#define READ8(addr) ps2_guest_memory::read<uint8_t>(rdram, ctx, runtime, (uint32_t)(addr))
#define READ16(addr) ps2_guest_memory::read<uint16_t>(rdram, ctx, runtime, (uint32_t)(addr))
#define READ32(addr) ps2_guest_memory::read<uint32_t>(rdram, ctx, runtime, (uint32_t)(addr))
#define READ64(addr) ps2_guest_memory::read<uint64_t>(rdram, ctx, runtime, (uint32_t)(addr))
#define READ128(addr) ps2_guest_memory::read<__m128i>(rdram, ctx, runtime, (uint32_t)(addr) & ~0xFu)

#define WRITE8(addr, val)                                                              \
    do                                                                                 \
    {                                                                                  \
        const uint32_t _addr = (addr);                                                  \
        ps2_guest_memory::write(rdram, ctx, runtime, _addr, (uint8_t)(val));             \
    } while (0)
#define WRITE16(addr, val)                                                             \
    do                                                                                 \
    {                                                                                  \
        const uint32_t _addr = (addr);                                                  \
        ps2_guest_memory::write(rdram, ctx, runtime, _addr, (uint16_t)(val));            \
    } while (0)
#define WRITE32(addr, val)                                                             \
    do                                                                                 \
    {                                                                                  \
        const uint32_t _addr = (addr);                                                  \
        ps2_guest_memory::write(rdram, ctx, runtime, _addr, (uint32_t)(val));            \
    } while (0)
#define WRITE64(addr, val)                                                             \
    do                                                                                 \
    {                                                                                  \
        const uint32_t _addr = (addr);                                                  \
        ps2_guest_memory::write(rdram, ctx, runtime, _addr, (uint64_t)(val));            \
    } while (0)
#define WRITE128(addr, val)                                                            \
    do                                                                                 \
    {                                                                                  \
        const uint32_t _addr = (uint32_t)(addr) & ~0xFu;                                \
        const __m128i _value = (val);                                                   \
        ps2_guest_memory::write(rdram, ctx, runtime, _addr, _value);                     \
    } while (0)
#endif
