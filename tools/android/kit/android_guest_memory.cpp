#include "android_guest_memory.h"

namespace ps2_guest_memory
{
    template <typename Value>
    Value readSlow(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr)
    {
        // This includes the accelerated uncached window at 0x30100000.
        if (Ps2IsUncachedRamMirrorAddress(addr) || !PS2Runtime::isSpecialAddress(addr))
            return ps2_fast_memory::read<Value>(rdram, addr);

        if constexpr (sizeof(Value) == 1)
            return runtime->Load8(rdram, ctx, addr);
        else if constexpr (sizeof(Value) == 2)
            return runtime->Load16(rdram, ctx, addr);
        else if constexpr (sizeof(Value) == 4)
            return runtime->Load32(rdram, ctx, addr);
        else if constexpr (sizeof(Value) == 8)
            return runtime->Load64(rdram, ctx, addr);
        else
            return runtime->Load128(rdram, ctx, addr);
    }

    template <typename Value>
    void writeSlow(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, Value value)
    {
        if (Ps2IsUncachedRamMirrorAddress(addr) || !PS2Runtime::isSpecialAddress(addr))
        {
            constexpr const char *op = sizeof(Value) == 1 ? "WRITE8" : sizeof(Value) == 2 ? "WRITE16"
                                     : sizeof(Value) == 4 ? "WRITE32" : sizeof(Value) == 8 ? "WRITE64" : "WRITE128";
            uint64_t parts[2] = {};
            std::memcpy(parts, &value, sizeof(value));
            ps2TraceGuestWrite(rdram, addr, sizeof(Value), parts[0], parts[1], op, ctx);
            ps2_fast_memory::write(rdram, addr, value);
            return;
        }

        if constexpr (sizeof(Value) == 1)
            runtime->Store8(rdram, ctx, addr, value);
        else if constexpr (sizeof(Value) == 2)
            runtime->Store16(rdram, ctx, addr, value);
        else if constexpr (sizeof(Value) == 4)
            runtime->Store32(rdram, ctx, addr, value);
        else if constexpr (sizeof(Value) == 8)
            runtime->Store64(rdram, ctx, addr, value);
        else
            runtime->Store128(rdram, ctx, addr, value);
    }

    template uint8_t readSlow<uint8_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t);
    template uint16_t readSlow<uint16_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t);
    template uint32_t readSlow<uint32_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t);
    template uint64_t readSlow<uint64_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t);
    template __m128i readSlow<__m128i>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t);

    template void writeSlow<uint8_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t, uint8_t);
    template void writeSlow<uint16_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t, uint16_t);
    template void writeSlow<uint32_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t, uint32_t);
    template void writeSlow<uint64_t>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t, uint64_t);
    template void writeSlow<__m128i>(uint8_t *, R5900Context *, PS2Runtime *, uint32_t, __m128i);
}
