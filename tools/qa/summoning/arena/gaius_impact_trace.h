#pragma once

#include "sotc_free_roam.h"
#include "runtime/ps2_stats.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gaius_impact_qa
{
inline constexpr uint32_t oneBoneRay = 0x01450470u;
inline constexpr uint32_t clip = 0x0112D590u;
inline constexpr uint32_t equalityFilter = 0x01453168u;
inline constexpr uint32_t scriptKey = 0x010CC178u;
inline constexpr uint32_t rayReturn = 0x01450654u;
inline constexpr uint32_t keyReturn = 0x014506C8u;
inline constexpr uint32_t execBaseFunc = 0x01455FA8u;
inline constexpr uint32_t dispatchReturn = 0x01456078u;
inline constexpr uint32_t scriptRecordSize = 0x40u;
inline constexpr uint64_t plateMask = 0x7C00u;
inline constexpr uint64_t plateValue = 0x0C00u;

inline PS2Runtime::RecompiledFunction originalOneBoneRay = nullptr;
inline PS2Runtime::RecompiledFunction originalClip = nullptr;
inline PS2Runtime::RecompiledFunction originalScriptKey = nullptr;
inline PS2Runtime::RecompiledFunction originalExecBaseFunc = nullptr;

inline bool plateFilter(const uint8_t *ram, uint32_t address)
{
    std::array<uint64_t, 2> filter;
    if (!sotc_free_roam::inRam(address, sizeof(filter)))
        return false;
    std::memcpy(filter.data(), ram + address, sizeof(filter));
    return filter[0] == plateMask && filter[1] == plateValue;
}

struct BaseList
{
    uint32_t packed = 0;
    uint32_t segment = 0;
    uint32_t header = 0;
    uint32_t base = 0;
    uint32_t stride = 0;
    uint32_t first = 0;
};

inline BaseList resolveBaseList(const uint8_t *ram, uint32_t reference)
{
    using sotc_free_roam::inRam;
    using sotc_free_roam::word;
    BaseList list;
    if (!inRam(reference, 4u))
        return list;
    list.packed = word(ram, reference);
    const uint32_t offset = list.packed & 0x3FFFFu;
    if (!offset || offset > reference || !inRam(reference - offset, 4u))
        return list;
    list.segment = word(ram, reference - offset);
    if (!inRam(list.segment, 0x14u) || list.segment == word(ram, 0x001E0ED4u))
        return list;
    list.header = word(ram, list.segment + 8u);
    list.base = word(ram, list.segment + 0x10u);
    if (!inRam(list.header, 0x10u))
        return list;
    // Match the entry lookup in execSCRBaseFunc. Only the subsequent walk uses 0x40.
    list.stride = word(ram, list.header + 0xCu);
    const uint32_t index = (list.packed >> 18u) & 0xFFFu;
    const uint64_t first = list.base + uint64_t{index} * list.stride;
    if (first < PS2_RAM_SIZE && inRam(static_cast<uint32_t>(first), scriptRecordSize))
        list.first = static_cast<uint32_t>(first);
    return list;
}

inline void observeExecBaseFunc(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using sotc_free_roam::inRam;
    using sotc_free_roam::word;
    const uint32_t actor = GPR_U32(ctx, 4);
    const uint32_t activeIndex = word(ram, 0x01465908u) & 0xFFFFu;
    if (ctx->pc == execBaseFunc && activeIndex && activeIndex < 8192u &&
        actor == word(ram, 0x0021B900u + activeIndex * 24u))
    {
        const uint32_t reference = GPR_U32(ctx, 5);
        const uint32_t caller = GPR_U32(ctx, 31);
        const auto list = resolveBaseList(ram, reference);
        const auto frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
        static std::array<uint64_t, 3> nextSamples{};
        static std::array<uint32_t, 3> lastLists{};
        const unsigned sample = caller == 0x014553FCu ? 0u : caller == 0x0145541Cu ? 1u : 2u;
        if (frame >= nextSamples[sample] || list.first != lastLists[sample])
        {
            nextSamples[sample] = frame + 120u;
            lastLists[sample] = list.first;
            const uint32_t firstTarget = inRam(list.first, 4u) ? word(ram, list.first) : 0u;
            std::fprintf(stderr,
                         "[gaius-impact] v=%llu base-list actor=%08x caller=%08x ref=%08x packed=%08x "
                         "segment=%08x header=%08x base=%08x stride=%08x first=%08x first-target=%08x\n",
                         static_cast<unsigned long long>(frame), actor, caller, reference, list.packed,
                         list.segment, list.header, list.base, list.stride, list.first, firstTarget);
        }
    }
    originalExecBaseFunc(ram, ctx, runtime);
}

inline void observeOneBoneRay(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (GPR_U32(ctx, 31) == dispatchReturn && GPR_U64(ctx, 7) == plateMask && GPR_U64(ctx, 8) == plateValue)
    {
        const auto frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
        static uint64_t nextSample = 0;
        if (frame >= nextSample)
        {
            nextSample = frame + 6u;
            std::fprintf(stderr,
                         "[gaius-impact] v=%llu one-bone actor=%08x caller=%08x bone-ref=%08x reach=%.2f offset=(%.2f,%.2f,%.2f)\n",
                         static_cast<unsigned long long>(frame), GPR_U32(ctx, 4), GPR_U32(ctx, 31),
                         GPR_U32(ctx, 10), ctx->f[12], ctx->f[13], ctx->f[14], ctx->f[15]);
        }
    }
    originalOneBoneRay(ram, ctx, runtime);
}

inline void observeClip(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t caller = GPR_U32(ctx, 31);
    const uint32_t stack = GPR_U32(ctx, 29);
    if (caller != rayReturn || GPR_U32(ctx, 11) != equalityFilter ||
        !sotc_free_roam::inRam(stack, 4u) || !plateFilter(ram, sotc_free_roam::word(ram, stack)))
    {
        originalClip(ram, ctx, runtime);
        return;
    }

    const uint32_t geometry = GPR_U32(ctx, 4);
    const uint32_t start = GPR_U32(ctx, 5);
    const uint32_t end = GPR_U32(ctx, 6);
    const uint32_t group = GPR_U32(ctx, 7);
    std::array<float, 3> from{}, to{};
    const bool haveRay = sotc_free_roam::inRam(start, sizeof(from)) &&
                         sotc_free_roam::inRam(end, sizeof(to));
    if (haveRay)
    {
        std::memcpy(from.data(), ram + start, sizeof(from));
        std::memcpy(to.data(), ram + end, sizeof(to));
    }
    originalClip(ram, ctx, runtime);
    if (!haveRay || ctx->pc != caller)
        return;

    const auto frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
    const uint32_t hit = GPR_U32(ctx, 2);
    static uint64_t nextMiss = 0;
    static uint64_t nextHit = 0;
    auto &nextSample = hit ? nextHit : nextMiss;
    if (frame < nextSample)
        return;
    nextSample = frame + (hit ? 1u : 6u);
    std::fprintf(stderr,
                 "[gaius-impact] v=%llu clip caller=%08x group=%08x from=(%.2f,%.2f,%.2f) to=(%.2f,%.2f,%.2f) hit=%08x",
                 static_cast<unsigned long long>(frame), caller, group, from[0], from[1], from[2],
                 to[0], to[1], to[2], hit);
    if (hit && sotc_free_roam::inRam(geometry, 0x4Cu))
    {
        std::array<float, 3> point;
        std::memcpy(point.data(), ram + geometry + 0x40u, sizeof(point));
        std::fprintf(stderr, " object=%08x face=%08x kind=%u point=(%.2f,%.2f,%.2f)",
                     sotc_free_roam::word(ram, geometry), sotc_free_roam::word(ram, geometry + 4u),
                     sotc_free_roam::word(ram, geometry + 0x30u), point[0], point[1], point[2]);
    }
    std::fputc('\n', stderr);
}

inline void observeScriptKey(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t caller = GPR_U32(ctx, 31);
    const uint32_t stack = GPR_U32(ctx, 29);
    const bool matched = caller == keyReturn && sotc_free_roam::inRam(stack, 0x70u) &&
                         plateFilter(ram, stack + 0x60u);
    const uint32_t actor = GPR_U32(ctx, 4);
    const uint32_t key = GPR_U32(ctx, 5);
    originalScriptKey(ram, ctx, runtime);
    if (matched)
    {
        const auto frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
        static uint64_t nextSample = 0;
        if (frame >= nextSample)
        {
            nextSample = frame + 1u;
            std::fprintf(stderr, "[gaius-impact] v=%llu script-key actor=%08x key=%08x returned=%u\n",
                         static_cast<unsigned long long>(frame), actor, key, ctx->pc == caller ? 1u : 0u);
        }
    }
}

inline void install(PS2Runtime &runtime)
{
    if (!std::getenv("SOTC_QA_GAIUS_IMPACT") || originalOneBoneRay ||
        !runtime.hasFunction(oneBoneRay) || !runtime.hasFunction(clip) || !runtime.hasFunction(scriptKey))
        return;
    originalOneBoneRay = runtime.lookupFunction(oneBoneRay);
    originalClip = runtime.lookupFunction(clip);
    originalScriptKey = runtime.lookupFunction(scriptKey);
    runtime.registerFunction(oneBoneRay, observeOneBoneRay);
    runtime.registerFunction(clip, observeClip);
    runtime.registerFunction(scriptKey, observeScriptKey);
    if (runtime.hasFunction(execBaseFunc))
    {
        originalExecBaseFunc = runtime.lookupFunction(execBaseFunc);
        runtime.registerFunction(execBaseFunc, observeExecBaseFunc);
    }
}
}
