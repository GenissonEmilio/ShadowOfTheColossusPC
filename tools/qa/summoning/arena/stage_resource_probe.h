#pragma once

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace bacia_stage_resources
{
inline constexpr uint32_t managerEntry = 0x010FC428u;
inline PS2Runtime::RecompiledFunction originalManager = nullptr;

inline const uint8_t *ramSpan(const uint8_t *ram, uint32_t address, uint64_t size)
{
    uint32_t offset = address;
    if (Ps2IsUncachedRamMirrorAddress(address))
        offset &= PS2_RAM_MASK;
    else if (Ps2IsKseg01Address(address))
        offset = Ps2DirectMappedPhysicalAddress(address);

    return offset < PS2_RAM_SIZE && size <= PS2_RAM_SIZE - offset ? ram + offset : nullptr;
}

inline uint32_t word(const uint8_t *address)
{
    uint32_t value;
    std::memcpy(&value, address, sizeof(value));
    return value;
}

inline void inspectManagerEntry(const uint8_t *ram, const R5900Context *ctx)
{
    const uint32_t reference = GPR_U32(ctx, 5);
    uint32_t encoded = 0;
    uint32_t blob = 0;
    uint32_t owner = 0;
    int32_t count = 0;
    uint32_t table = 0;
    const char *invalid = nullptr;

    if (const auto *ref = ramSpan(ram, reference, sizeof(uint32_t)))
    {
        encoded = word(ref);
        const uint32_t distance = encoded & 0x3FFFFu;
        if (!distance)
            return;

        blob = reference - distance;
        if (const auto *blobData = ramSpan(ram, blob, sizeof(uint32_t)))
        {
            owner = word(blobData);
            // The addresses in this guest LUI/LW pair can be relocated at load time.
            const uint32_t sentinelBase = (word(ram + 0x010FC480u) & 0xFFFFu) << 16;
            const uint32_t sentinelAddress = sentinelBase + static_cast<int16_t>(word(ram + 0x010FC484u));
            const auto *sentinel = ramSpan(ram, sentinelAddress, sizeof(uint32_t));
            if (!owner || (sentinel && owner == word(sentinel)))
                return;

            if (const auto *ownerData = ramSpan(ram, owner, 0x14u))
            {
                count = static_cast<int32_t>(word(ownerData + 0xCu));
                table = word(ownerData + 0x10u);
                if (count <= 0 || (table && ramSpan(ram, table, static_cast<uint64_t>(count) * 12u)))
                    return;
                invalid = "table";
            }
            else
                invalid = "owner";
        }
        else
            invalid = "blob";
    }
    else
        invalid = "reference";

    static std::atomic<unsigned> reports{0};
    if (reports.fetch_add(1, std::memory_order_relaxed) < 32u)
        std::fprintf(stderr, "[arena-stage-resource] invalid=%s pc=%08x ra=%08x group=%08x "
                             "reference=%08x encoded=%08x blob=%08x owner=%08x count=%d table=%08x\n",
                     invalid, ctx->pc, GPR_U32(ctx, 31), GPR_U32(ctx, 4),
                     reference, encoded, blob, owner, count, table);
}

inline void observeManager(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (ram && ctx->pc == managerEntry)
        inspectManagerEntry(ram, ctx);
    originalManager(ram, ctx, runtime);
}

inline void install(PS2Runtime &runtime)
{
    if (!runtime.hasFunction(managerEntry))
        return;

    const auto manager = runtime.lookupFunction(managerEntry);
    if (manager != observeManager)
    {
        originalManager = manager;
        runtime.registerFunction(managerEntry, observeManager);
    }
}
}
