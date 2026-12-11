#pragma once

#include "sotc_free_roam.h"
#include "sotc_achievements.h"
#include "temple_placement.h"
#ifdef SOTC_QA_BACIA_BUILD
#include "../arena/native_floor.h"
#include "../arena/gaius_impact_trace.h"
#include "../arena/stage_resource_probe.h"
#include "gaius_blade_probe.h"
#endif

namespace temple_probe {

inline PS2Runtime::RecompiledFunction original;
inline bool requested = false;
inline uint64_t requestFrame = 0;
inline bool valusBaseline = false;
uint32_t encounterStage() { return valusBaseline ? 0xD9u : 0x10Fu; }
inline uint64_t nextObservation = 2460;
inline uint32_t stageRow = 0;
inline uint32_t encounterPartition = 0;
inline PS2Runtime::RecompiledFunction originalInit;
inline PS2Runtime::RecompiledFunction originalLoad;
inline uint32_t requestStatus = 0;
inline uint32_t stageLayoutRef = 0;
inline bool observedThreads = false;
inline PS2Runtime::RecompiledFunction originalTempAlloc;
inline unsigned allocAttempts = 0;
inline PS2Runtime::RecompiledFunction originalHeapInit;
inline PS2Runtime::RecompiledFunction originalOpeningEnd;
inline PS2Runtime::RecompiledFunction originalCollisionWork;
inline PS2Runtime::RecompiledFunction originalDeleteObject;
inline PS2Runtime::RecompiledFunction originalSetDeadBoss;

#ifdef SOTC_QA_BACIA_BUILD
inline PS2Runtime::RecompiledFunction originalAddSymbol;
inline PS2Runtime::RecompiledFunction originalSearchSymbol;
inline PS2Runtime::RecompiledFunction originalSoundSlotResume;
inline PS2Runtime::RecompiledFunction enableSoundInterrupts;
inline PS2Runtime::RecompiledFunction originalSubthreadWake;
inline PS2Runtime::RecompiledFunction originalObjectPartition;

bool directFieldRequested();

constexpr uint32_t symbolSearch = 0x001CBE70u;
constexpr uint32_t symbolResume = 0x001CBE98u;
constexpr uint32_t soundSlotResume = 0x001D6EC0u;

void finishSoundSlotScan(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    constexpr uint32_t slotBase = 0x0028C630u, stride = 0xE0u, slotCount = 48u;
    constexpr uint32_t maskBase = 0x0028C5F8u, enableInterrupts = 0x0010FB70u;
    const uint32_t index = GPR_U32(ctx, 6);
    const uint32_t stack = GPR_U32(ctx, 29);
    if (!stageRow || ctx->pc != soundSlotResume || GPR_U32(ctx, 31) != 0x001D6E94u ||
        !inRam(stack, 32u) || index >= slotCount || GPR_U32(ctx, 7) != slotBase + index * stride ||
        GPR_U32(ctx, 8) != index * stride || GPR_U32(ctx, 10) != slotBase ||
        GPR_U32(ctx, 14) != maskBase || GPR_U32(ctx, 9) != 1u ||
        GPR_S64(ctx, 13) != -9 || GPR_U32(ctx, 12) != 4u ||
        GPR_U64(ctx, 11) > 1u || (ctx->cop0_status & 0x10000u))
    {
        originalSoundSlotResume(rdram, ctx, runtime);
        return;
    }

    // Finish the remaining slots within the same native DIntr/EIntr section.
    uint32_t flags = 0;
    unsigned matches = 0;
    for (uint32_t i = index; i < slotCount; ++i)
    {
        const uint32_t slot = slotBase + i * stride;
        flags = READ32(slot);
        if (!(flags & 1u) || static_cast<int32_t>(READ32(slot + 12u)) != GPR_S64(ctx, 18))
            continue;
        SET_GPR_S32(ctx, 5, slot + 4u);
        const int32_t channel = static_cast<int32_t>(READ32(slot + 20u));
        SET_GPR_S32(ctx, 3, channel);
        if (channel != GPR_S64(ctx, 17) ||
            static_cast<int32_t>(READ32(slot + 36u)) != GPR_S64(ctx, 16))
            continue;
        ++matches;
        const uint32_t maskAddress = maskBase + (i / 24u) * 4u;
        const uint32_t mask = READ32(maskAddress);
        WRITE32(slot, flags & ~8u);
        WRITE32(maskAddress, mask | (1u << (i % 24u)));
        if (i < 24u)
            SET_GPR_VEC(ctx, 3, GPR_VEC(ctx, 0));
        SET_GPR_S32(ctx, 3, maskAddress);
        flags = mask;
    }

    SET_GPR_S32(ctx, 2, 0);
    SET_GPR_S32(ctx, 4, flags);
    SET_GPR_S32(ctx, 6, slotCount);
    SET_GPR_S32(ctx, 7, slotBase + slotCount * stride);
    SET_GPR_S32(ctx, 8, slotCount * stride);
    SET_GPR_U64(ctx, 16, READ64(stack));
    SET_GPR_U64(ctx, 17, READ64(stack + 8u));
    SET_GPR_U64(ctx, 18, READ64(stack + 16u));
    SET_GPR_U64(ctx, 31, READ64(stack + 24u));
    SET_GPR_S32(ctx, 29, stack + 32u);

    static unsigned reports = 0;
    if (reports++ < 4)
        std::fprintf(stderr, "[arena-audio] resumed slot scan index=%u matches=%u vblank=%llu\n",
                     index, matches, static_cast<unsigned long long>(ps2_stats::vblanks.load(std::memory_order_relaxed)));
    if (GPR_U64(ctx, 11))
    {
        ctx->pc = enableInterrupts;
        enableSoundInterrupts(rdram, ctx, runtime);
    }
    else
        ctx->pc = GPR_U32(ctx, 31);
}

void guardSoundSlotScan(PS2Runtime &runtime)
{
    constexpr uint32_t enableInterrupts = 0x0010FB70u;
    if (std::getenv("SOTC_PRIVATE_BACIA_AUDIO_GUARD") && runtime.hasFunction(soundSlotResume) &&
        runtime.hasFunction(enableInterrupts))
    {
        originalSoundSlotResume = runtime.lookupFunction(soundSlotResume);
        enableSoundInterrupts = runtime.lookupFunction(enableInterrupts);
        runtime.registerFunction(soundSlotResume, finishSoundSlotScan);
    }
}

void wakeArenaSubthread(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    const uint32_t object = GPR_U32(ctx, 4);
    const uint32_t caller = GPR_U32(ctx, 31);
    if (stageRow && (object == 0 || inRam(object, 0x40u)))
    {
        const unsigned type = object ? ram[object + 8u] : 0;
        const uint32_t dispatch = type >= 6u && type < 34u ? word(ram, 0x001E42C0u + (type - 6u) * 4u) : 0;
        // The wake dispatcher selects no coroutine record for these inputs.
        // Preserve its existing "ended" result without reading guest zero.
        if (!object || type < 6u || type >= 34u || dispatch == 0x001C9A80u)
        {
            static unsigned reports = 0;
            if (reports++ < 8)
                std::fprintf(stderr, "[arena-subthread] no coroutine object=%08x type=%u caller=%08x\n", object, type, caller);
            SET_GPR_U64(ctx, 2, 1u);
            ctx->pc = caller;
            return;
        }
        if (dispatch == 0x001C9A78u)
        {
            const uint32_t address = word(ram, object + 0x24u), stack = word(ram, object + 0x30u);
            static unsigned reports = 0;
            if (!word(ram, object + 0x3Cu) && (!inRam(stack, 0x2C0u) || !address) && reports++ < 8)
                std::fprintf(stderr, "[arena-subthread] malformed frame object=%08x type=%u resume=%08x sp=%08x caller=%08x\n",
                             object, type, address, stack, caller);
        }
    }
    originalSubthreadWake(ram, ctx, runtime);
}

void guardArenaSubthread(PS2Runtime &runtime)
{
    constexpr uint32_t wake = 0x001C9A40u;
    if (std::getenv("SOTC_PRIVATE_BACIA_COROUTINE_GUARD") && runtime.hasFunction(wake))
    {
        originalSubthreadWake = runtime.lookupFunction(wake);
        runtime.registerFunction(wake, wakeArenaSubthread);
    }
}

void createArenaObjectPartition(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    constexpr uint32_t objectAllocationReturn = 0x001C74CCu;
    const uint32_t size = GPR_U32(ctx, 5);
    if (stageRow && GPR_U32(ctx, 31) == objectAllocationReturn && size > PS2_RAM_SIZE)
    {
        // The normal object constructor already returns failure for a null
        // partition. Reject the impossible size before its signed bucket loop.
        static unsigned reports = 0;
        if (reports++ < 8)
            std::fprintf(stderr, "[arena-heap] rejected object partition size=%d creator=%08x heap=%08x\n",
                         GPR_S32(ctx, 5), GPR_U32(ctx, 6), GPR_U32(ctx, 4));
        SET_GPR_U64(ctx, 2, 0u);
        ctx->pc = objectAllocationReturn;
        return;
    }
    originalObjectPartition(ram, ctx, runtime);
}

void guardArenaObjectPartition(PS2Runtime &runtime)
{
    constexpr uint32_t create = 0x001B0450u;
    if (std::getenv("SOTC_PRIVATE_BACIA_AUDIO_GUARD") && runtime.hasFunction(create))
    {
        originalObjectPartition = runtime.lookupFunction(create);
        runtime.registerFunction(create, createArenaObjectPartition);
    }
}

uint32_t symbolBucket(const uint8_t *ram, uint32_t table, uint32_t key)
{
    using namespace sotc_free_roam;
    if (table != 0x00202658u)
        return 0;
    const uint32_t count = word(ram, table);
    const uint32_t slots = word(ram, table + 4u);
    if (!count || (count & (count - 1u)) || count > 0x10000u || !inRam(slots, count * 4u))
        return 0;
    return slots + (key & (count - 1u)) * 4u;
}

void observeSymbolInsertion(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    const uint32_t entry = GPR_U32(ctx, 5);
    const uint32_t key = inRam(entry, 16u) ? word(ram, entry) : 0;
    const uint32_t bucket = stageRow ? symbolBucket(ram, GPR_U32(ctx, 4), key) : 0;
    for (uint32_t node = bucket ? word(ram, bucket) : 0, remaining = 1024u;
         remaining && inRam(node, 16u); --remaining, node = word(ram, node + 12u))
    {
        if (node == entry)
        {
            std::fprintf(stderr, "[arena-symbols] duplicate insertion node=%08x key=%08x caller=%08x\n",
                         entry, key, GPR_U32(ctx, 31));
            // Re-inserting the same node would make the chain point to itself.
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
    }
    originalAddSymbol(ram, ctx, runtime);
}

void observeSymbolSearch(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    constexpr uint32_t moduleSymbolCaller = 0x001B5F54u;
    if (stageRow && GPR_U32(ctx, 31) == moduleSymbolCaller)
    {
        const uint32_t key = GPR_U32(ctx, 5);
        const uint32_t bucket = ctx->pc == symbolSearch ? symbolBucket(ram, GPR_U32(ctx, 4), key) : 0;
        const uint32_t first = ctx->pc == symbolResume ? GPR_U32(ctx, 4) : bucket ? word(ram, bucket) : 0;
        uint32_t marker = first;
        uint32_t length = 0;
        uint32_t span = 1;
        for (uint32_t node = first; inRam(node, 16u);)
        {
            if (static_cast<int32_t>(word(ram, node)) == GPR_S64(ctx, 5))
                break;
            node = word(ram, node + 12u);
            if (node == marker)
            {
                static unsigned reports = 0;
                if (reports++ < 4)
                    std::fprintf(stderr, "[arena-symbols] cyclic lookup key=%08x bucket=%08x node=%08x pc=%08x caller=%08x\n",
                                 key, bucket, node, ctx->pc, moduleSymbolCaller);
                SET_GPR_U64(ctx, 2, 0);
                ctx->pc = moduleSymbolCaller;
                return;
            }
            if (++length == span)
            {
                marker = node;
                length = 0;
                span *= 2u;
            }
        }
    }
    originalSearchSymbol(ram, ctx, runtime);
}

void observeSymbols(PS2Runtime &runtime)
{
    constexpr uint32_t add = 0x001CBD70u;
    if (std::getenv("SOTC_PRIVATE_BACIA_SYMBOLS") && runtime.hasFunction(add) &&
        runtime.hasFunction(symbolSearch) && runtime.hasFunction(symbolResume))
    {
        originalAddSymbol = runtime.lookupFunction(add);
        originalSearchSymbol = runtime.lookupFunction(symbolSearch);
        runtime.registerFunction(add, observeSymbolInsertion);
        runtime.registerFunction(symbolSearch, observeSymbolSearch);
        runtime.registerFunction(symbolResume, observeSymbolSearch);
    }
}
#endif

unsigned ordinal(uint32_t first, uint32_t record)
{
    using namespace sotc_free_roam;
    if (!first || record < first || record - first >= kBossCount * kRecordSize ||
        (record - first) % kRecordSize != 0)
        return 0;
    return 1u + (record - first) / kRecordSize;
}

void observeDefeat(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    const uint32_t entry = GPR_U32(ctx, 4);
    const auto &edition = sotc_achievements::usa;
    const auto event = sotc_achievements::findDefeat(edition, ram, GPR_U32(ctx, 31), entry);
    originalSetDeadBoss(ram, ctx, runtime);
    if (!event.id.empty() && ctx->pc == edition.bossDeathReturn && !(ram[event.flagAddress] & event.flagMask))
    {
        const unsigned boss = ordinal(bossRecords(ram), entry);
        if (boss && boss == chosenBoss)
            std::fprintf(stderr, "[arena-encounter] native defeat id=%u record=%08x vblank=%llu\n",
                         boss, entry, static_cast<unsigned long long>(ps2_stats::vblanks.load(std::memory_order_relaxed)));
    }
}

void deleteObjectAfterSoundFailure(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    constexpr uint32_t afterSequenceKickSE = 0x01169868u;
    if (stageRow && GPR_U32(ctx, 31) == afterSequenceKickSE && !GPR_U32(ctx, 4))
    {
        static unsigned reports = 0;
        if (reports++ < 4)
            std::fprintf(stderr, "[combat-qa] sound sequence had no object to delete at vblank=%llu\n",
                         static_cast<unsigned long long>(ps2_stats::vblanks.load(std::memory_order_relaxed)));
        ctx->pc = afterSequenceKickSE;
        return;
    }
    originalDeleteObject(ram, ctx, runtime);
}

void initNativeCollisionWork(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    const uint32_t status = inRam(requestStatus, 4) ? word(ram, requestStatus) : 0u;
    if (status == 0xDEAFu && word(ram, 0x01466A9Cu) == 271u &&
        GPR_U32(ctx, 31) == 0x010EFC0Cu && GPR_U32(ctx, 4) == 0x001E0C88u &&
        GPR_U32(ctx, 7) == 1 && word(ram, 0x001E0BF0u) * 4u > 350000u)
    {
        std::fprintf(stderr, "[temple-probe] try original non-garbage collision path ref=%08x root=%u\n",
                     GPR_U32(ctx, 5), word(ram, 0x001E0BF0u) * 4u);
        SET_GPR_U32(ctx, 7, 0);
    }
    originalCollisionWork(ram, ctx, runtime);
}

void openingEnd(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (GPR_U32(ctx, 31) == 0x013AB758u) {
        std::fprintf(stderr, "[temple-probe] opening end original=%u branch=1\n", GPR_U32(ctx, 4));
        SET_GPR_U32(ctx, 4, 1);
    }
    originalOpeningEnd(ram, ctx, runtime);
}

void initHeap(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    static const auto more = std::strtoul(std::getenv("SOTC_PRIVATE_GARBAGE_EXTRA"), nullptr, 0);
    constexpr uint32_t defaultGarbage = 0x00DAE000;
    if (GPR_U32(ctx, 31) == 0x001B3370 && GPR_U32(ctx, 6) == defaultGarbage && more && more <= 0x120000u)
    {
        std::fprintf(stderr, "[temple-probe] boost rootStart=%08x rootEnd=%08x garbage=%08x extra=%08lx\n",
                     GPR_U32(ctx, 4), GPR_U32(ctx, 5), defaultGarbage, more);
        SET_GPR_U32(ctx, 6, defaultGarbage + more);
    }
    originalHeapInit(ram, ctx, runtime);
}

uint32_t largestFreeBlock(const uint8_t *ram, uint32_t heap, bool report)
{
    using namespace sotc_free_roam;
    if (!inRam(heap, 12)) return 0;
    uint32_t current = (word(ram, heap + 8) & 0xFFFFFFu) * 4;
    uint32_t largest = 0, total = 0, count = 0;
    while (inRam(current, 28) && count++ < 4096)
    {
        const uint32_t bytes = (word(ram, current) & 0xFFFFFFu) * 4;
        const uint32_t next = (word(ram, current + 8) & 0xFFFFFFu) * 4;
        if (!(ram[current + 15] & 1))
        {
            largest = std::max(largest, bytes);
            total += bytes;
        }
        if (next <= current) break;
        current = next;
    }
    if (report)
        std::fprintf(stderr, "[temple-probe] heap=%08x gaps=%u free=%u largest=%u\n", heap, count, total, largest);
    return largest;
}

uint32_t reportHeap(const uint8_t *ram)
{
    return largestFreeBlock(ram, sotc_free_roam::word(ram, 0x001E0BF4u), true);
}

void tempAlloc(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const auto size = GPR_U32(ctx, 4);
    const auto caller = GPR_U32(ctx, 31);
    using namespace sotc_free_roam;
    static const bool redistribute = std::getenv("SOTC_PRIVATE_REDISTRIBUTE");
    static const char *const policy = std::getenv("SOTC_PRIVATE_REDISTRIBUTE_FOCUSED");
    const bool focused = policy != nullptr;
    const bool texture = focused && policy[0] == '4' && caller == 0x010FCBECu &&
        (size == 131632u || size == 8720u || size == 8744u);
    const bool smallCollision = focused && policy[0] >= '2' &&
        (size == 8840u || size == 8328u || size == 4904u || size == 4104u || size == 3544u);
    static uint32_t transferred = 0;
    constexpr uint32_t budget = 720000;
    constexpr uint32_t kNativeAlloc = 0x001B00F0;
    struct ResourceCaller { uint32_t ret, heapRegister, garbageRegister; };
    static constexpr ResourceCaller loaders[] = {
        {0x010FC8A4u, 17u, 19u}, // NMO
        {0x010FCA4Cu, 21u, 17u}, // NSO
        {0x010FCBECu, 21u, 18u}, // NTO
        {0x010FCD54u, 20u, 18u}, // COLRES
    };
    const auto *loader = std::find_if(std::begin(loaders), std::end(loaders),
                                      [caller](const ResourceCaller &item) { return item.ret == caller; });
    const uint32_t status = inRam(requestStatus, 4) ? word(ram, requestStatus) : 0u;
    const uint32_t flag = GPR_U32(ctx, 29) + 4u;
    const bool collisionWork = focused && policy[0] == '3' && caller == 0x0112066cu &&
        (status == 0xDEAEu || status == 0xDEAFu) &&
        (size == 131440u || size == 8240u || size == 3280u) &&
        inRam(flag, 4) && word(ram, flag) == 1;
    if (collisionWork && runtime->hasFunction(kNativeAlloc)) {
        const uint32_t heap = GPR_U32(ctx, 16);
        const uint32_t rootFree = word(ram, 0x001E0BF0u) * 4u;
        const auto *sema = runtime->eeScheduler().semaphore(word(ram, 0x001FD8B8u));
        if (heap == 0x001E0C88u && rootFree > size + 160000u && sema && sema->count > 0 && sema->waiters.empty()) {
            R5900Context allocation = *ctx;
            SET_GPR_U32(&allocation, 4, heap);
            SET_GPR_U32(&allocation, 5, size);
            SET_GPR_U32(&allocation, 6, 16);
            allocation.pc = kNativeAlloc;
            runtime->lookupFunction(kNativeAlloc)(ram, &allocation, runtime);
            const uint32_t ptr = GPR_U32(&allocation, 2);
            if (allocation.pc == caller && inRam(ptr, size)) {
                const uint32_t zero = 0;
                std::memcpy(ram + flag, &zero, sizeof(zero));
                std::fprintf(stderr, "[temple-probe] collision work size=%u ptr=%08x rootBefore=%u\n", size, ptr, rootFree);
                SET_GPR_U32(ctx, 2, ptr);
                ctx->pc = caller;
                return;
            }
        }
    }
    if (redistribute && status == 0xDEAEu &&
        loader != std::end(loaders) && size && size < budget - transferred &&
        (!focused || texture || (caller == 0x010FC8A4u && size < 40000u) ||
         (caller == 0x010FCD54u && (size == 196808u || smallCollision))) &&
        GPR_U32(ctx, loader->garbageRegister) == 1 && runtime->hasFunction(kNativeAlloc))
    {
        const uint32_t heap = GPR_U32(ctx, loader->heapRegister);
        const uint32_t rootFree = word(ram, 0x001E0BF0u) * 4u;
        const auto *sema = runtime->eeScheduler().semaphore(word(ram, 0x001FD8B8u));
        if (inRam(heap, 16) && heap != word(ram, 0x001E0BF4u) &&
            rootFree > size + 160000u && sema && sema->count > 0 && sema->waiters.empty())
        {
            R5900Context allocation = *ctx;
            SET_GPR_U32(&allocation, 4, heap);
            SET_GPR_U32(&allocation, 5, size);
            SET_GPR_U32(&allocation, 6, 16);
            allocation.pc = kNativeAlloc;
            runtime->lookupFunction(kNativeAlloc)(ram, &allocation, runtime);
            const uint32_t ptr = GPR_U32(&allocation, 2);
            if (allocation.pc == caller && inRam(ptr, size))
            {
                transferred += size;
                std::fprintf(stderr, "[temple-probe] normal resource caller=%08x heap=%08x size=%u moved=%u rootBefore=%u ptr=%08x\n",
                             caller, heap, size, transferred, rootFree, ptr);
                SET_GPR_U32(ctx, 2, ptr);
                SET_GPR_U64(ctx, loader->garbageRegister, 0);
                ctx->pc = caller;
                return;
            }
        }
    }
    static const bool arenaFallback = std::getenv("SOTC_PRIVATE_NATIVE_STAGE_ALLOC");
    const uint32_t garbageHeap = word(ram, 0x001E0BF4u);
    const bool nmo = caller == 0x010FC8A4u;
    const bool nto = caller == 0x010FCBECu;
    const auto frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
    const bool needsEncounterSpace = arenaFallback && stageRow && encounterPartition &&
        frame >= 4700u && (nmo || nto) && size && size < 0xE0000u &&
        ((nto && size == 5580u) || largestFreeBlock(ram, garbageHeap, false) < size + 48u);
    const uint32_t heapReg = nmo ? 17u : 21u;
    const uint32_t garbageReg = nmo ? 19u : 18u;
    const uint32_t originalHeap = (nmo || nto) ? GPR_U32(ctx, heapReg) : 0;
    uint32_t normalHeap = encounterPartition;
    static const bool allowFallbackOwner = std::getenv("SOTC_QA_BACIA_DUEL");
    if (allowFallbackOwner && needsEncounterSpace && originalHeap && originalHeap != garbageHeap &&
        largestFreeBlock(ram, normalHeap, false) < size + 48u)
    {
        normalHeap = originalHeap;
    }
    const uint32_t memoryBefore = word(ram, 0x001E0BF0u) * 4u;
    if (needsEncounterSpace && normalHeap != garbageHeap &&
        largestFreeBlock(ram, normalHeap, false) >= size + 48u &&
        runtime->hasFunction(kNativeAlloc))
    {
        // This is the game's normal resource allocator, entered in the live
        // guest context. If its semaphore yields, the scheduler resumes the
        // native call with its own stack, not a discarded copy of the thread.
        const uint64_t garbage = GPR_U64(ctx, garbageReg);
        SET_GPR_U64(ctx, garbageReg, 0u);
        SET_GPR_U32(ctx, heapReg, normalHeap);
        SET_GPR_U32(ctx, 4, normalHeap);
        SET_GPR_U32(ctx, 5, size);
        SET_GPR_U32(ctx, 6, 16u);
        ctx->pc = kNativeAlloc;
        runtime->lookupFunction(kNativeAlloc)(ram, ctx, runtime);
        if (ctx->pc != caller)
            return;
        const uint32_t pointer = GPR_U32(ctx, 2);
        if (!pointer)
        {
            SET_GPR_U64(ctx, garbageReg, garbage);
            SET_GPR_U32(ctx, heapReg, originalHeap);
        }
        static unsigned reports = 0;
        if (pointer || reports++ < 6u)
            std::fprintf(stderr, "[combat-qa] %s normal partition=%08x size=%u pointer=%08x rootBefore=%u\n",
                         nmo ? "NMO" : "NTO", normalHeap, size, pointer, memoryBefore);
        return;
    }
    originalTempAlloc(ram, ctx, runtime);
    if (requestStatus && GPR_U32(ctx, 2) == 0 && ++allocAttempts <= 6u)
    {
        reportHeap(ram);
        std::fprintf(stderr, "[temple-probe] attempt=%u caller=%08x resourceSize=%u result=%08x pc=%08x rootRemaining=%u\n",
                     allocAttempts, caller, size, GPR_U32(ctx, 2), ctx->pc,
                     sotc_free_roam::word(ram, 0x001E0BF0u) * 4u);
    }
}

void loadStage(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (GPR_U32(ctx, 5) == encounterStage() && stageRow && GPR_U32(ctx, 31) == 0x0136742Cu)
    {
        requestStatus = GPR_U32(ctx, 6);
        std::fprintf(stderr, "[temple-probe] sheet requested stage=%u guestStatusPtr=%08x\n", encounterStage(), requestStatus);
    }
    originalLoad(ram, ctx, runtime);
}

inline uint32_t layoutStack = 0;
inline PS2Runtime::RecompiledFunction originalLayoutObject;
inline PS2Runtime::RecompiledFunction originalScriptPosition;
inline PS2Runtime::RecompiledFunction originalLwsPosition;
void lwsPosition(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    const uint32_t caller = GPR_U32(ctx, 31);
    const uint32_t pos = GPR_U32(ctx, 6);
    if (stageRow && (caller == 0x0139D0D0u || caller == 0x0139D158u) && inRam(pos, 16u))
    {
        float xyz[4];
        std::memcpy(xyz, ram + pos, sizeof(xyz));
        std::fprintf(stderr, "[temple-track] ra=%08x object=%08x pos=(%.3f,%.3f,%.3f)\n",
                     caller, GPR_U32(ctx, 4), xyz[0], xyz[1], xyz[2]);
        const uint32_t stack = GPR_U32(ctx, 29);
        if (std::getenv("SOTC_PRIVATE_SHRINE_LWS") && pos >= stack && pos - stack < 0x60u)
        {
            std::array<float, 3> destination{};
            if (temple_placement::shrineDestination(destination))
            {
                xyz[0] += destination[0] - (-311.81f);
                xyz[1] += destination[1] - 46.46f;
                xyz[2] += destination[2] - (-188.68f);
                std::memcpy(ram + pos, xyz, sizeof(xyz));
                std::fprintf(stderr, "[temple-track] applied xyz=(%.3f,%.3f,%.3f)\n",
                             xyz[0], xyz[1], xyz[2]);
            }
        }
    }
    originalLwsPosition(ram, ctx, runtime);
}
void scriptPosition(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    if (stageRow)
        temple_placement::beforeScriptPosition(ram, ctx, runtime);
    originalScriptPosition(ram, ctx, runtime);
}
inline unsigned movedObjects = 0;

void placeObject(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    const uint32_t sp = GPR_U32(ctx, 29);
    constexpr uint32_t stageStack = 0x011F7140u;
    if (layoutStack && sp <= stageStack && stageStack - sp < 0x1000u &&
        word(ram, 0x01466A9Cu) == 271u &&
        GPR_U32(ctx, 31) == 0x013604B8u && movedObjects < 10u)
    {
        ++movedObjects;
        temple_placement::beforeLoad(ram, ctx, runtime);
    }
    originalLayoutObject(ram, ctx, runtime);
}

void initStage(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
#ifdef SOTC_QA_BACIA_BUILD
    const uint32_t area = GPR_U32(ctx, 6);
    if (directFieldRequested() && (area == 24u || area == 45u))
        std::fprintf(stderr, "[bacia-field-loader] init stage=%u area=%u kind=%u caller=%08x vblank=%llu\n",
                     GPR_U32(ctx, 5), area, GPR_U32(ctx, 8), GPR_U32(ctx, 31), static_cast<unsigned long long>(
                         ps2_stats::vblanks.load(std::memory_order_relaxed)));
#endif
    if (GPR_U32(ctx, 5) == encounterStage())
    {
        layoutStack = GPR_U32(ctx, 29);
        std::fprintf(stderr, "[temple-probe] initstage stage=%u area=%u group=%08x kind=%u\n",
                     encounterStage(), GPR_U32(ctx, 6), GPR_U32(ctx, 4), GPR_U32(ctx, 8));
    }
    originalInit(ram, ctx, runtime);
}

void exerciseEncounter(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint64_t frame)
{
    using namespace sotc_free_roam;
    static unsigned performed = 0;
    static const bool enabled = std::getenv("SOTC_PRIVATE_EXERCISE");
    if (!enabled || performed >= 2u || frame < (performed == 0u ? 2690u : 3400u) ||
        !stageRow || !word(ram, 0x01465908u))
        return;

    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    const uint32_t actor = word(ram, 0x0021B900u + index * 24u);
    if (!inRam(actor, 0x1230) || ram[actor + 8] != 9)
        return;

    if (performed == 0u && std::getenv("SOTC_PRIVATE_USE_SHRINE_GROUND"))
    {
        const uint32_t player = word(ram, 0x01465EA4u);
        if (inRam(player, 0xEC8u) && word(ram, player + 0xEC8u) == 0x01465878u &&
            word(ram, actor + 0xEC8u) == 0x01465878u)
        {
            std::memcpy(ram + actor + 0x400u, ram + player + 0x400u, 4);
            std::fprintf(stderr, "[temple-track] use shrine physics group=%08x\n",
                         word(ram, actor + 0x400u));
        }
    }

    const uint32_t address = performed == 0u ? 0x0139D6F0u : 0x0139D718u;
    if (!runtime->hasFunction(address))
        return;

    R5900Context command = *ctx;
    SET_GPR_U32(&command, 4, actor);
    command.pc = address;
    std::fprintf(stderr, "[temple-track] exercise stage motion=%u vblank=%llu\n",
                 performed, static_cast<unsigned long long>(frame));
    ++performed;
    runtime->lookupFunction(address)(ram, &command, runtime);
}

uint16_t halfword(const uint8_t *ram, uint32_t address)
{
    uint16_t value;
    std::memcpy(&value, ram + address, sizeof(value));
    return value;
}

uint32_t actualPlayer(const uint8_t *ram)
{
    using namespace sotc_free_roam;
    uint16_t index = halfword(ram, 0x01465900u);
    for (unsigned n = 0; index && n != 256u; ++n)
    {
        const uint32_t node = 0x0021B900u + index * 24u;
        const uint32_t actor = word(ram, node);
        if (!ram[node + 0xCu] && inRam(actor, 0x1230u) && !(halfword(ram, actor + 0xAu) & 1u) && ram[actor + 8u] == 9u)
            return actor;
        index = halfword(ram, node + 0xEu);
    }
    return 0;
}

void observeFromDoorway(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint64_t frame)
{
    using namespace sotc_free_roam;
    static const bool enabled = std::getenv("SOTC_PRIVATE_DOORWAY_VIEW");
    static const bool bootBattle = std::getenv("SOTC_PRIVATE_BOOT_BATTLE");
    static unsigned step = 0;
    static const uint64_t minimumFrame = std::getenv("SOTC_PRIVATE_DOORWAY_LATE_VIEW") ? 5800u : 0;
    if (!enabled || !stageRow || !word(ram, 0x01465908u) ||
        frame < std::max(minimumFrame, requestFrame + 180u) || step >= 2u)
        return;

    if (step == 0u)
    {
        constexpr uint32_t kSetGeometry = 0x01341320u;
        const uint32_t player = actualPlayer(ram);
        const uint32_t scratch = (GPR_U32(ctx, 29) - 32u) & ~15u;
        if (!inRam(player, 0x1230u) || !inRam(scratch, 32u) || !runtime->hasFunction(kSetGeometry))
            return;
        std::array<float, 4> position{-293.f, 1.5f, -257.f, 1.f};
        if (const char *anchor = std::getenv("SOTC_PRIVATE_WANDER_ANCHOR"))
        {
            std::array<float, 3> specified{};
            if (std::sscanf(anchor, "%f,%f,%f", &specified[0], &specified[1], &specified[2]) == 3 &&
                std::all_of(specified.begin(), specified.end(), [](float v) { return std::isfinite(v) && std::abs(v) < 1000.f; }))
                std::copy(specified.begin(), specified.end(), position.begin());
        }
        const std::array<float, 4> rotation{0.f, 0.f, 0.f, 1.f};
        std::memcpy(ram + scratch, rotation.data(), 16u);
        std::memcpy(ram + scratch + 16u, position.data(), 16u);
        R5900Context move = *ctx;
        SET_GPR_U32(&move, 29, scratch);
        SET_GPR_U32(&move, 4, player);
        SET_GPR_U32(&move, 5, scratch);
        SET_GPR_U32(&move, 6, scratch + 16u);
        move.pc = kSetGeometry;
        runtime->lookupFunction(kSetGeometry)(ram, &move, runtime);
        std::fprintf(stderr, "[temple-track] doorway move player=%08x pc=%08x\n", player, move.pc);
        ++step;
        return;
    }

    constexpr uint32_t kBattleStart = 0x01349A98u;
    if (!bootBattle || frame < requestFrame + 580u || !runtime->hasFunction(kBattleStart))
        return;
    const uint32_t first = bossRecords(ram);
    const uint32_t boss = word(ram, 0x01465AD4u);
    if (!first || boss != first + 2u * kRecordSize)
        return;

    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    const uint32_t actor = index ? word(ram, 0x0021B900u + index * 24u) : 0u;
    if (!inRam(actor, 0x1224u) || ram[actor + 8u] != 9u ||
        !word(ram, actor + 0xEB0u) || !inRam(word(ram, actor + 0x150u), 4u))
        return;

    ++step;
    const uint32_t flags = word(ram, boss + 0x50u);
    const uint32_t local = std::getenv("SOTC_PRIVATE_ORIGINAL_DEMO_FLAGS") ? flags : flags & ~5u;
    std::memcpy(ram + boss + 0x50u, &local, sizeof(local));
    R5900Context battle = *ctx;
    battle.pc = kBattleStart;
    std::fprintf(stderr, "[temple-track] request native battle flags=%08x frame=%llu\n",
                 flags, static_cast<unsigned long long>(frame));
    runtime->lookupFunction(kBattleStart)(ram, &battle, runtime);
    std::memcpy(ram + boss + 0x50u, &flags, sizeof(flags));
    std::fprintf(stderr, "[temple-track] native battle returned pc=%08x\n", battle.pc);
}

void reportActor(const uint8_t *ram)
{
    using namespace sotc_free_roam;
    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    if (!index) return;
    const uint32_t node = 0x0021B900u + index * 24;
    const uint32_t actor = word(ram, node);
    if (!inRam(actor, 0x1224u) || ram[actor + 8] != 9) return;
    float position[3];
    std::memcpy(position, ram + actor + 0xA0u, sizeof(position));
    const uint32_t ai = word(ram, actor + 0x1220);
    const uint32_t work = inRam(ai, 4) ? word(ram, ai) : 0u;
    const uint32_t parts = inRam(work, 0x58u) ? word(ram, work + 0x54) : 0u;
    float hp = 0;
    if (parts) std::memcpy(&hp, ram + work + 0x44, sizeof(hp));
    std::fprintf(stderr, "[temple-probe] actor=%08x pos=(%.2f,%.2f,%.2f) hp=%.2f parts=%u finder=%u ground=%08x groups=%08x\n",
                 actor, position[0], position[1], position[2], hp, parts,
                 word(ram, actor + 0xEB0u), word(ram, actor + 0x150u),
                 word(ram, actor + 0x400u));
}

void moveVisible(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    constexpr uint32_t move = 0x013411D8u;
    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    const uint32_t actor = index ? word(ram, 0x0021B900u + index * 24) : 0;
    const uint32_t player = word(ram, 0x01465EA4u);
    const uint32_t scratch = (GPR_U32(ctx, 29) - 32u) & ~15u;
    if (!inRam(actor, 0x1224) || ram[actor + 8] != 9 || !inRam(player, 0xb0) ||
        !inRam(scratch, 32) || !runtime->hasFunction(move))
        return;
    float at[4];
    std::memcpy(at, ram + player + 0xa0, sizeof(at));
    const uint32_t cameraIndex = word(ram, 0x0118FE4Cu);
    const uint32_t camera = cameraIndex < 12 ? word(ram, 0x0122A8F0u + cameraIndex * 4u) : 0;
    if (inRam(camera, 0x200u)) {
        float eye[4], direction[4];
        std::memcpy(eye, ram + camera + 0x1E0u, sizeof(eye));
        std::memcpy(direction, ram + camera + 0x1F0u, sizeof(direction));
        const float length = std::hypot(direction[0], direction[2]);
        if (length >= 0.5f && length <= 2.f) {
            at[0] = eye[0] + direction[0] * 37.f / length;
            at[2] = eye[2] + direction[2] * 37.f / length;
        }
        std::fprintf(stderr, "[temple-probe] camera eye=(%.2f,%.2f,%.2f) direction=(%.3f,%.3f,%.3f)\n",
                     eye[0], eye[1], eye[2], direction[0], direction[1], direction[2]);
    }
    at[3] = 1.0f;
    const float orientation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(ram + scratch, orientation, sizeof(orientation));
    std::memcpy(ram + scratch + 16u, at, sizeof(at));
    R5900Context local = *ctx;
    SET_GPR_U32(&local, 29, scratch);
    SET_GPR_U32(&local, 4, actor);
    SET_GPR_U32(&local, 5, scratch);
    SET_GPR_U32(&local, 6, scratch + 16u);
    local.pc = move;
    std::fprintf(stderr, "[temple-probe] preparing move at %.2f,%.2f,%.2f\n", at[0], at[1], at[2]);
    runtime->lookupFunction(move)(ram, &local, runtime);
    std::fprintf(stderr, "[temple-probe] move actor near Wander pos=(%.2f,%.2f,%.2f) returned pc=%08x\n",
                 at[0], at[1], at[2], local.pc);
}

void reportKnightNodes(const uint8_t *ram, uint32_t actor, uint64_t frame)
{
    using namespace sotc_free_roam;
    static const bool enabled = std::getenv("SOTC_QA_KNIGHT_NODES");
    if (!enabled || !inRam(actor, 0x1ECu) || ram[actor + 8] != 9)
        return;
    // GetCharacterClass returns actor+0x90. GetMotionNodePos with flag 1
    // reads the translation column of the 0x40-byte world matrix at +0x158.
    const uint32_t matrices = word(ram, actor + 0x1E8u);
    if (!inRam(matrices, 64u))
        return;
    std::fprintf(stderr, "[qa-knight-nodes] v=%llu", static_cast<unsigned long long>(frame));
    for (const auto &focus : std::array{
             std::pair{"elbow", 0x0139D040u}, std::pair{"neck", 0x0139D0D0u}})
    {
        const auto lo = static_cast<int16_t>(word(ram, focus.second + 4u) & 0xFFFFu);
        const uint32_t reference = ((word(ram, focus.second) & 0xFFFFu) << 16u) + lo;
        const auto def = inRam(reference, 4u) ? word(ram, reference) : 0u;
        const auto node = inRam(def, 12u) ? word(ram, def + 8u) : UINT32_MAX;
        if (node >= 128u || !inRam(matrices, (node + 1) * 64u))
            continue;
        std::array<float, 3> pos{};
        std::memcpy(pos.data(), ram + matrices + node * 64u + 48u, sizeof(pos));
        if (std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]))
            std::fprintf(stderr, " %s=%u:(%.2f,%.2f,%.2f)", focus.first, node, pos[0], pos[1], pos[2]);
    }
    for (const auto &focus : std::array{
             std::pair{"hand", 20u}, std::pair{"shoulder", 17u},
             std::pair{"head", 12u}, std::pair{"abdomen", 9u}})
    {
        const auto [name, node] = focus;
        if (!inRam(matrices, (node + 1u) * 64u))
            continue;
        std::array<float, 3> pos{};
        std::memcpy(pos.data(), ram + matrices + node * 64u + 48u, sizeof(pos));
        if (std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]))
            std::fprintf(stderr, " %s=%u:(%.2f,%.2f,%.2f)", name, node, pos[0], pos[1], pos[2]);
    }
    for (uint32_t slot = 0; slot < 8u; ++slot)
    {
        constexpr uint32_t effectPool = 0x011E6290u;
        const uint32_t effect = effectPool + slot * 0x78u;
        const uint32_t emitter = word(ram, effect + 0x20u);
        if (!word(ram, effect + 0xCu) || !inRam(emitter, 0x4Cu))
            continue;
        std::array<float, 3> pos{};
        std::memcpy(pos.data(), ram + emitter + 0x40u, sizeof(pos));
        if (std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]))
            std::fprintf(stderr, " weak=%u:(%.2f,%.2f,%.2f)", slot, pos[0], pos[1], pos[2]);
    }
    std::fputc('\n', stderr);
}

void reportCombat(const uint8_t *ram, uint64_t frame)
{
    using namespace sotc_free_roam;
    static const bool enabled = std::getenv("SOTC_PRIVATE_COMBAT_TELEMETRY");
    static uint64_t next = 0;
    static uint64_t previousFrame = 0;
    static const bool campaignRecording = std::getenv("SOTC_PRIVATE_CAMPAIGN_RECORDING");
    static const bool nativeField = std::getenv("SOTC_PRIVATE_BACIA_NATIVE_FIELD");
    if (frame < previousFrame)
        next = 0;
    previousFrame = frame;
    if (!enabled || (!stageRow && !campaignRecording && !nativeField) || frame < next || frame < 2150u)
        return;
    const uint32_t player = actualPlayer(ram);
    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    const uint32_t actor = index ? word(ram, 0x0021B900u + index * 24u) : 0;
    if (!inRam(player, 0x1230u))
        return;
    const uint32_t knight = inRam(actor, 0x1230u) ? word(ram, actor + 0x1220u) : 0;
    const uint32_t work = inRam(knight, 0x41BCu) ? word(ram, knight) : 0;
    const uint32_t cam = word(ram, 0x0118FE4Cu);
    const uint32_t camera = cam < 12 ? word(ram, 0x0122A8F0u + cam * 4u) : 0;
    float wander[3], direction[3]{}, health = 0;
    std::memcpy(wander, ram + player + 0xA0u, sizeof(wander));
    if (inRam(camera, 0x200u))
        std::memcpy(direction, ram + camera + 0x1F0u, sizeof(direction));
    if (inRam(work, 0x58u))
        std::memcpy(&health, ram + work + 0x44u, sizeof(health));
    const bool detailed = frame >= 5750u || (nativeField && health > 0.f);
    static float lastHp = -1.0f;
    if (!detailed && health == lastHp)
    {
        next = frame + 240;
        return;
    }
    lastHp = health;
    const bool trackBlade = detailed && chosenBoss == 3u && std::getenv("SOTC_QA_KNIGHT_NODES");
    next = frame + (trackBlade ? 10 : detailed ? 30 : 240);
    const uint32_t first = bossRecords(ram);
    const uint32_t boss = word(ram, 0x01465AD4u);
    const unsigned bossId = ordinal(first, boss);
    const uint32_t aliveBit = bossId ? word(ram, boss + 0x18u) : 0;
    const uint32_t bootBit = bossId ? word(ram, boss + 0x1Cu) : 0;
    const uint32_t flags = sotc_achievements::usa.gameFlags;
    const bool alive = aliveBit >= 0x28u && aliveBit <= 0x37u &&
                       (ram[flags + aliveBit / 8u] & (1u << (aliveBit % 8u)));
    const bool booted = bootBit >= 0x38u && bootBit <= 0x57u &&
                        (ram[flags + bootBit / 8u] & (1u << (bootBit % 8u)));
    std::fprintf(stderr, "[combat-qa] v=%llu wander=(%.2f,%.2f,%.2f) camera=(%.2f,%.2f,%.2f) hp=%.2f "
                 "knight=%08x flags=%08x record=%08x object=%08x boot=%u alive=%u\n",
                 static_cast<unsigned long long>(frame), wander[0], wander[1], wander[2], direction[0], direction[1],
                 direction[2], health, knight, inRam(knight, 0x41BCu) ? word(ram, knight + 0x41B0u) : 0,
                 boss, bossId ? word(ram, boss + 0xE8u) : 0, booted, alive);
    const uint32_t mode = word(ram, player + 0x7E0u);
    const uint32_t name = inRam(mode, 12u) ? word(ram, mode + 8u) : 0;
    float raw[3], effective[3];
    std::memcpy(raw, ram + player + 0x7F0u, sizeof(raw));
    std::memcpy(effective, ram + player + 0x870u, sizeof(effective));
    std::fprintf(stderr, "[combat-pad] v=%llu actual=%08x stream=%08x mode=%.*s raw=(%.2f,%.2f,%.2f) "
                         "effective=(%.2f,%.2f,%.2f) jump=%u/%u copy=%u filter=%08x pause=%08x ground=%08x control=%08x demo=%08x\n",
                 static_cast<unsigned long long>(frame), player, word(ram, 0x01465EA4u), 40,
                 inRam(name, 40u) ? reinterpret_cast<const char *>(ram + name) : "unknown",
                 raw[0], raw[1], raw[2], effective[0], effective[1], effective[2],
                 word(ram, player + 0x814u), word(ram, player + 0x894u), ram[player + 0xA54u],
                 word(ram, player + 0xA5Cu), word(ram, 0x014657FCu), word(ram, player + 0x150u),
                 word(ram, 0x01466460u), word(ram, 0x01465D30u));
    if (detailed)
    {
        constexpr uint32_t cameraTable = 0x011FB600u;
        const uint32_t cameraSlot = word(ram, cameraTable);
        const uint32_t director = cameraSlot < 16u ? word(ram, cameraTable + 8u + cameraSlot * 4u) : 0;
        const uint32_t cameraObject = inRam(director, 4u) ? word(ram, director) : 0;
        const uint32_t matrix = inRam(cameraObject, 0x180u) ? word(ram, cameraObject + 0x178u) : 0;
        const uint32_t quaternion = word(ram, player + 0x1CCu);
        if (inRam(matrix, 64u) && inRam(quaternion, 16u))
        {
            float m[12], q[4], gripHealth[2];
            std::memcpy(m, ram + matrix, sizeof(m));
            std::memcpy(q, ram + quaternion, sizeof(q));
            std::memcpy(gripHealth, ram + 0x011E3EE0u, sizeof(gripHealth));
            std::fprintf(stderr, "[combat-basis] v=%llu r=(%.5f,%.5f,%.5f) u=(%.5f,%.5f,%.5f) "
                                 "n=(%.5f,%.5f,%.5f) q=(%.5f,%.5f,%.5f,%.5f) parent=%08x grip=%.2f health=%.2f\n",
                         static_cast<unsigned long long>(frame), m[0], m[1], m[2], m[4], m[5], m[6],
                         -m[8], -m[9], -m[10], q[0], q[1], q[2], q[3],
                         word(ram, 0x014669C8u), gripHealth[0], gripHealth[1]);
        }
    }
    reportActor(ram);
    reportKnightNodes(ram, actor, frame);
#ifdef SOTC_QA_BACIA_BUILD
    gaius_blade_qa::report(ram, actor, player, frame);
#endif
}

void requestKnightStand(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint64_t frame)
{
    using namespace sotc_free_roam;
    static const bool enabled = std::getenv("SOTC_PRIVATE_KNIGHT_WAKE");
    static bool sent = false;
    if (!enabled || sent || !stageRow || frame < 5950u)
        return;
    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    const uint32_t actor = index ? word(ram, 0x0021B900u + index * 24u) : 0;
    if (!inRam(actor, 0x1230u) || !word(ram, actor + 0xEB0u) ||
        !inRam(word(ram, actor + 0x150u), 4u))
        return;
    const uint32_t work = word(ram, actor + 0x1220u);
    constexpr uint32_t stand = 0x0139D6F0u;
    if (!inRam(work, 0x41BCu) || !runtime->hasFunction(stand))
        return;
    sent = true;
    if (word(ram, work + 0x41B0u) & 1u)
    {
        std::fputs("[combat-qa] KNIGHT stand script is already active\n", stderr);
        return;
    }
    R5900Context wake = *ctx;
    SET_GPR_U32(&wake, 4, actor);
    wake.pc = stand;
    runtime->lookupFunction(stand)(ram, &wake, runtime);
    std::fprintf(stderr, "[combat-qa] KNIGHT stand requested at %llu flags=%08x returned PC=%08x\n",
                 static_cast<unsigned long long>(frame), word(ram, work + 0x41B0u), wake.pc);
}

void resumeNativeControls(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint64_t frame)
{
    using namespace sotc_free_roam;
    static const bool enabled = std::getenv("SOTC_PRIVATE_RESUME_NORMAL_PLAY");
    static bool returned = false;
    constexpr uint32_t clearGameMode = 0x01352B88u;
    constexpr uint32_t gameMode = 0x01465D30u;
    if (!enabled || returned || !stageRow || frame < 5900u || !(ram[0x011DF7D8u] & 4u) ||
        !runtime->hasFunction(clearGameMode))
        return;
    const uint32_t player = actualPlayer(ram);
    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    const uint32_t actor = index ? word(ram, 0x0021B900u + index * 24u) : 0;
    if (!player || !inRam(actor, 0x1230u) || !inRam(word(ram, actor + 0x150u), 4u) ||
        !inRam(word(ram, player + 0x150u), 4u))
        return;
    const uint32_t before = word(ram, gameMode);
    returned = true;
    if (!(before & 1u)) return;
    R5900Context finish = *ctx;
    SET_GPR_U32(&finish, 4, 1u);
    finish.pc = clearGameMode;
    runtime->lookupFunction(clearGameMode)(ram, &finish, runtime);
    std::fprintf(stderr, "[combat-qa] native end of demo flag before=%08x after=%08x v=%llu pc=%08x\n",
                 before, word(ram, gameMode), static_cast<unsigned long long>(frame), finish.pc);
}

void reserveEncounterPartition(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime,
                               uint32_t bytes, uint32_t &partition)
{
    using namespace sotc_free_roam;
    static const bool enabled = std::getenv("SOTC_PRIVATE_ENCOUNTER_PARTITION");
    constexpr uint32_t createPartition = 0x001B03E0u;
    constexpr uint32_t rootPartition = 0x001E0C88u;
    const auto rootBefore = word(ram, 0x001E0BF0u) * 4u;
    if (!enabled || partition || rootBefore < bytes + 260000u ||
        !runtime->hasFunction(createPartition))
        return;
    const auto *sema = runtime->eeScheduler().semaphore(word(ram, 0x001FD8B8u));
    if (!sema || sema->count <= 0 || !sema->waiters.empty())
        return;
    const uint32_t ret = GPR_U32(ctx, 31);
    R5900Context reserve = *ctx;
    SET_GPR_U32(&reserve, 4, rootPartition);
    SET_GPR_U32(&reserve, 5, bytes);
    reserve.pc = createPartition;
    runtime->lookupFunction(createPartition)(ram, &reserve, runtime);
    const uint32_t arena = GPR_U32(&reserve, 2);
    if (reserve.pc == ret && inRam(arena, bytes))
        partition = arena;
    std::fprintf(stderr, "[combat-qa] late native partition bytes=%u rootBefore=%u result=%08x pc=%08x\n",
                 bytes, rootBefore, partition, reserve.pc);
}

#ifdef SOTC_QA_BACIA_BUILD
inline PS2Runtime::RecompiledFunction originalGameflowSetPosition;
inline PS2Runtime::RecompiledFunction originalIntroGeometry;
inline PS2Runtime::RecompiledFunction originalIntroPreload;
inline PS2Runtime::RecompiledFunction originalPauseFieldCamera;
inline PS2Runtime::RecompiledFunction originalFieldGameModeClear;
inline PS2Runtime::RecompiledFunction originalFieldPlayerLoad;
inline PS2Runtime::RecompiledFunction originalFieldHorseLoad;
inline bool cardContinueSeen = false;
inline bool continueFieldReady = false;
inline bool directFieldCameraHeld = false;
inline bool nativeFieldResumeSelected = false;
inline constexpr uint32_t fieldStreamFocus = 0x01465990u;
inline std::array<float, 4> checkpointFieldFocus{};
inline bool checkpointFieldFocusValid = false;
inline unsigned fieldWaypoint = 0;
inline uint64_t fieldShoreArrival = 0;
constexpr std::array<float, 4> knightFieldShore{305.77f, 18.5f, -1302.26f, 1.f};
constexpr std::array<float, 4> knightFieldWander{344.08f, 48.70f, -1418.06f, 1.f};
constexpr std::array<float, 4> knightFieldAgro{339.f, 48.70f, -1420.f, 1.f};

bool skipShrineRequested()
{
    static const bool enabled = std::getenv("SOTC_PRIVATE_BACIA_SKIP_SHRINE");
    return enabled;
}

bool directFieldRequested()
{
    static const bool enabled = bacia_qa::independentArenaRequested() &&
                                std::getenv("SOTC_PRIVATE_BACIA_NATIVE_FIELD") &&
                                (std::getenv("SOTC_PRIVATE_BACIA_DIRECT_FIELD") || skipShrineRequested());
    return enabled;
}

bool placeNativeFieldPlayer(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime,
                            const std::array<float, 4> &position)
{
    using namespace sotc_free_roam;
    const uint32_t player = actualPlayer(ram);
    const uint32_t workspace = (GPR_U32(ctx, 29) - 64u) & ~15u;
    if (!inRam(player, 0x154u) || !inRam(workspace, 32u) ||
        !runtime->hasFunction(bacia_floor_qa::setGeometryAndUnparent))
        return false;

    // Reserve both arguments above the native callee's downward-growing stack.
    R5900Context move = *ctx;
    SET_GPR_U32(&move, 29, workspace);
    return bacia_floor_qa::moveActor(ram, &move, runtime, workspace, player, position, bacia_qa::playerRotation);
}

bool moveNativeFieldWaypoint(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint64_t frame)
{
    const auto &position = fieldWaypoint ? knightFieldWander : knightFieldShore;
    if (!placeNativeFieldPlayer(ram, ctx, runtime, position))
        return false;

    std::fprintf(stderr, "[bacia-field] waypoint=%u frame=%llu stage=%08x xyz=(%.2f,%.2f,%.2f)\n",
                 fieldWaypoint, static_cast<unsigned long long>(frame), sotc_free_roam::word(ram, 0x0146595Cu),
                 position[0], position[1], position[2]);
    if (!fieldWaypoint)
        fieldShoreArrival = frame;
    ++fieldWaypoint;
    return true;
}

bool requestDirectFieldStreaming(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime)
{
    using namespace sotc_free_roam;
    constexpr uint32_t stageManagerData = 0x014663A8u;
    constexpr uint32_t preloadArea = 0x01366120u;
    constexpr uint32_t knightArea = 24u;
    const uint32_t data = word(ram, stageManagerData);
    if (!inRam(data, 0x3Cu))
        return false;
    const uint32_t columns = word(ram, data + 0x34u);
    const uint32_t rows = word(ram, data + 0x38u);
    if (!columns || columns > 256u || rows > 256u || columns * rows <= knightArea)
        return false;

    uint32_t ignored = 0;
    return bacia_floor_qa::call(ram, ctx, runtime, preloadArea, {knightArea, 0u, 0u, 0u}, ignored);
}

bool forceFieldStreaming(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime)
{
    constexpr uint32_t forceLoad = 0x0135DF88u;
    uint32_t ignored = 0;
    return bacia_floor_qa::call(ram, ctx, runtime, forceLoad, {0u, 0u, 0u, 0u}, ignored);
}

void finishDirectFieldReturn(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    constexpr uint32_t cardContinueCameraReturn = 0x013575ACu;
    constexpr uint32_t shrineMovieCameraReturn = 0x0135495Cu;
    constexpr uint32_t cardRestoreCameraReturn = 0x013500C8u;
    constexpr uint32_t currentStage = 0x0146595Cu;
    constexpr uint32_t worldStage = 1u;
    const uint32_t caller = GPR_U32(ctx, 31);
    if (!continueFieldReady && GPR_U32(ctx, 4) == 0u &&
        chosenBoss == 3u && word(ram, currentStage) == worldStage)
    {
        const uint64_t frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
        if (!cardContinueSeen && caller == cardContinueCameraReturn)
        {
            cardContinueSeen = true;
            std::fprintf(stderr, "[bacia-direct-field] card continue stage=%u vblank=%llu\n",
                         worldStage, static_cast<unsigned long long>(frame));
            if (skipShrineRequested())
            {
                originalPauseFieldCamera(ram, ctx, runtime);
                directFieldCameraHeld = requestDirectFieldStreaming(ram, *ctx, *runtime);
                if (directFieldCameraHeld)
                {
                    std::memcpy(checkpointFieldFocus.data(), ram + fieldStreamFocus, sizeof(checkpointFieldFocus));
                    checkpointFieldFocusValid = true;
                }
                std::fprintf(stderr, "[bacia-direct-field] preload area=24 accepted=%u\n", directFieldCameraHeld);
                return;
            }
        }
        else if (cardContinueSeen && caller == cardRestoreCameraReturn && skipShrineRequested())
        {
            const bool moved = placeNativeFieldPlayer(ram, ctx, runtime, knightFieldShore);
            // The manager has been reset and cannot recalculate its area
            // focus until the next setup call. Preserve the location it
            // already calculated while the area-24 data was available.
            directFieldCameraHeld = moved && checkpointFieldFocusValid;
            if (directFieldCameraHeld)
            {
                std::memcpy(ram + fieldStreamFocus, checkpointFieldFocus.data(), sizeof(checkpointFieldFocus));
                SET_GPR_U32(ctx, 4, 1u);
            }
            const bool requestedLoad = directFieldCameraHeld && forceFieldStreaming(ram, *ctx, *runtime);
            std::fprintf(stderr, "[bacia-direct-field] checkpoint placement=%u focus=%u forceLoad=%u vblank=%llu\n",
                         moved, directFieldCameraHeld, requestedLoad, static_cast<unsigned long long>(frame));
        }
        else if (cardContinueSeen && caller == shrineMovieCameraReturn)
        {
            // st_jumphokoraflow has completed its final actor transforms.
            // Position Wander before the native camera release and fade.
            continueFieldReady = true;
            const bool moved = moveNativeFieldWaypoint(ram, ctx, runtime, frame);
            const bool requestedLoad = moved && forceFieldStreaming(ram, *ctx, *runtime);
            std::fprintf(stderr, "[bacia-direct-field] return complete vblank=%llu earlyPlacement=%u forceLoad=%u\n",
                         static_cast<unsigned long long>(frame), moved, requestedLoad);
        }
    }
    originalPauseFieldCamera(ram, ctx, runtime);
}

void selectNativeFieldResume(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    constexpr uint32_t initialGameflowRelease = 0x01351308u;
    constexpr uint32_t flowSelector = 0x011E0150u;
    constexpr uint32_t shrineReturn = 5u;
    constexpr uint32_t normalPlay = 0u;
    constexpr uint32_t worldStage = 0x0146595Cu;
    const bool initialRelease = GPR_U32(ctx, 31) == initialGameflowRelease && GPR_U32(ctx, 4) == 1u;
    if (initialRelease && cardContinueSeen && !continueFieldReady && chosenBoss == 3u &&
        word(ram, worldStage) == 1u)
    {
        const uint32_t bosses = bossRecords(ram);
        const uint32_t selector = word(ram, flowSelector);
        if (bosses && word(ram, 0x01465AD4u) == bosses + 2u * kRecordSize &&
            (selector == shrineReturn || selector == normalPlay))
        {
            const uint64_t frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
            const bool moved = moveNativeFieldWaypoint(ram, ctx, runtime, frame);
            if (moved)
            {
                // st_gameflow has restored the checkpoint and initialized its
                // camera and scripts. Choose its normal-play continuation.
                std::memcpy(ram + flowSelector, &normalPlay, sizeof(normalPlay));
                continueFieldReady = true;
                nativeFieldResumeSelected = true;
            }
            const bool requestedLoad = moved && forceFieldStreaming(ram, *ctx, *runtime);
            std::fprintf(stderr, "[bacia-direct-field] native resume selector=%u placement=%u forceLoad=%u vblank=%llu\n",
                         selector, moved, requestedLoad, static_cast<unsigned long long>(frame));
        }
        if (directFieldCameraHeld)
        {
            constexpr uint32_t pauseCamera = 0x0134A7C0u;
            uint32_t ignored = 0;
            bacia_floor_qa::call(ram, *ctx, *runtime, pauseCamera, {0u, 0u, 0u, 0u}, ignored);
            directFieldCameraHeld = false;
        }
    }
    originalFieldGameModeClear(ram, ctx, runtime);
}

void loadDirectFieldActor(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime,
                          PS2Runtime::RecompiledFunction original, uint32_t newSessionCaller)
{
    constexpr uint32_t shrineArea = 45u;
    constexpr uint32_t knightArea = 24u;
    if (sotc_free_roam::chosenBoss == 3u && GPR_U32(ctx, 31) == newSessionCaller &&
        GPR_U32(ctx, 4) == shrineArea)
    {
        SET_GPR_U32(ctx, 4, knightArea);
        std::fprintf(stderr, "[bacia-field-loader] startup actor callback=%08x area=%u\n",
                     newSessionCaller, knightArea);
    }
    original(ram, ctx, runtime);
}

void loadDirectFieldPlayer(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    loadDirectFieldActor(ram, ctx, runtime, originalFieldPlayerLoad, 0x01350D78u);
}

void loadDirectFieldHorse(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    loadDirectFieldActor(ram, ctx, runtime, originalFieldHorseLoad, 0x01350D80u);
}

void installDirectFieldEntry(PS2Runtime &runtime)
{
    constexpr uint32_t pauseCamera = 0x0134A7C0u;
    if (!directFieldRequested() || !runtime.hasFunction(pauseCamera))
        return;
    const auto original = runtime.lookupFunction(pauseCamera);
    if (original != finishDirectFieldReturn)
    {
        originalPauseFieldCamera = original;
        runtime.registerFunction(pauseCamera, finishDirectFieldReturn);
    }
    if (!skipShrineRequested())
        return;
    constexpr uint32_t loadPlayer = 0x013537A0u;
    constexpr uint32_t loadHorse = 0x01353A58u;
    if (!originalFieldPlayerLoad && runtime.hasFunction(loadPlayer) && runtime.hasFunction(loadHorse))
    {
        originalFieldPlayerLoad = runtime.lookupFunction(loadPlayer);
        originalFieldHorseLoad = runtime.lookupFunction(loadHorse);
        runtime.registerFunction(loadPlayer, loadDirectFieldPlayer);
        runtime.registerFunction(loadHorse, loadDirectFieldHorse);
    }
    constexpr uint32_t clearGameMode = 0x01352B88u;
    if (runtime.hasFunction(clearGameMode))
    {
        const auto clear = runtime.lookupFunction(clearGameMode);
        if (clear != selectNativeFieldResume)
        {
            originalFieldGameModeClear = clear;
            runtime.registerFunction(clearGameMode, selectNativeFieldResume);
        }
    }
}

bool coldFieldPoseArgument(uint8_t *ram, const R5900Context *ctx, unsigned reg,
                           const std::array<float, 4> &position)
{
    const uint32_t address = GPR_U32(ctx, reg);
    const uint32_t stack = GPR_U32(ctx, 29);
    if (!sotc_free_roam::inRam(address, 16u) || address < stack || address - stack > 0x80u ||
        (address & 15u))
        return false;
    std::memcpy(ram + address, position.data(), sizeof(position));
    return true;
}

void preloadColdKnightArea(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    constexpr uint32_t afterIntroPreload = 0x0135730Cu;
    if (sotc_free_roam::chosenBoss == 3u && GPR_U32(ctx, 31) == afterIntroPreload &&
        GPR_U32(ctx, 4) == 45u && coldFieldPoseArgument(ram, ctx, 5, {0.f, 0.f, 0.f, 0.f}))
    {
        SET_GPR_U32(ctx, 4, 24u);
        std::fputs("[bacia-cold-field] native preload area=24\n", stderr);
    }
    originalIntroPreload(ram, ctx, runtime);
}

void placeColdIntroActors(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    constexpr uint32_t afterWanderSkip = 0x013523A8u;
    constexpr uint32_t afterAgroSkip = 0x013523F8u;
    constexpr uint32_t afterNoSkip = 0x01352868u;
    const uint32_t caller = GPR_U32(ctx, 31);
    if (sotc_free_roam::chosenBoss == 3u &&
        (caller == afterWanderSkip || caller == afterAgroSkip || caller == afterNoSkip) &&
        sotc_free_roam::inRam(GPR_U32(ctx, 4), 0xB0u))
    {
        const bool player = caller != afterAgroSkip;
        if (coldFieldPoseArgument(ram, ctx, 6, player ? knightFieldWander : knightFieldAgro))
            std::fprintf(stderr, "[bacia-cold-field] intro actor=%08x ra=%08x\n", GPR_U32(ctx, 4), caller);
    }
    originalIntroGeometry(ram, ctx, runtime);
}

void placeColdFieldActors(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    constexpr uint32_t wanderReturn = 0x01356EB0u;
    constexpr uint32_t agroReturn = 0x01356ED8u;
    const uint32_t caller = GPR_U32(ctx, 31);
    const uint32_t actor = GPR_U32(ctx, 4);
    const auto boss = sotc_free_roam::bossRecords(ram);
    const bool knightSelected = boss &&
        sotc_free_roam::word(ram, 0x01465AD4u) == boss + 2u * sotc_free_roam::kRecordSize;
    std::fprintf(stderr, "[bacia-cold-field] position entry ra=%08x actor=%08x pick=%u knight=%u\n",
                 caller, actor, sotc_free_roam::chosenBoss, knightSelected);
    if ((caller == wanderReturn || caller == agroReturn) && sotc_free_roam::chosenBoss == 3u &&
        knightSelected &&
        sotc_free_roam::inRam(actor, 0xB0u))
    {
        // st_opflow has created the actors and will stream the field next.
        // Its position interface uses negated X and Z.
        const bool player = caller == wanderReturn;
        const auto &position = player ? knightFieldWander : knightFieldAgro;
        ctx->f[12] = -position[0];
        ctx->f[13] = position[1];
        ctx->f[14] = -position[2];
        std::fprintf(stderr, "[bacia-cold-field] actor=%08x kind=%s xyz=(%.2f,%.2f,%.2f)\n",
                     actor, player ? "wander" : "agro", position[0], position[1], position[2]);
    }
    originalGameflowSetPosition(ram, ctx, runtime);
}

void installColdFieldEntry(PS2Runtime &runtime)
{
    constexpr uint32_t setPosition = 0x013522A0u;
    constexpr uint32_t introGeometry = 0x013411D8u;
    constexpr uint32_t introPreload = 0x013661F0u;
    if (!bacia_qa::independentArenaRequested() || !std::getenv("SOTC_PRIVATE_BACIA_NATIVE_FIELD") ||
        !std::getenv("SOTC_PRIVATE_BACIA_COLD_FIELD") || !runtime.hasFunction(setPosition) ||
        !runtime.hasFunction(introGeometry) || !runtime.hasFunction(introPreload))
        return;
    const auto original = runtime.lookupFunction(setPosition);
    if (original != placeColdFieldActors)
    {
        originalGameflowSetPosition = original;
        originalIntroGeometry = runtime.lookupFunction(introGeometry);
        originalIntroPreload = runtime.lookupFunction(introPreload);
        runtime.registerFunction(setPosition, placeColdFieldActors);
        runtime.registerFunction(introGeometry, placeColdIntroActors);
        runtime.registerFunction(introPreload, preloadColdKnightArea);
        std::fputs("[bacia-cold-field] native stage entry hooks ready\n", stderr);
    }
}

void finishDirectArenaPresentation(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime)
{
    static bool presented = false;
    if (presented || !nativeFieldResumeSelected ||
        (!bacia_floor_qa::nativeReferenceReady && !bacia_qa::independentArenaActive.load(std::memory_order_acquire)))
        return;

    // The normal Shrine return clears these layers with its final cutscene.
    // Release them only when the direct entry has a valid native encounter.
    constexpr uint32_t loadingFlag = 0x001E1180u;
    constexpr uint32_t setLoading = 0x001C30D0u;
    constexpr uint32_t initializeFade = 0x0134DB40u;
    constexpr uint32_t nativeFadeParameters = 0x01465A40u;
    float targetAlpha{}, currentAlpha{};
    std::memcpy(&targetAlpha, ram + nativeFadeParameters + 0xCu, sizeof(targetAlpha));
    std::memcpy(&currentAlpha, ram + nativeFadeParameters + 0x10u, sizeof(currentAlpha));
    const uint32_t loadingBefore = sotc_free_roam::word(ram, loadingFlag);
    uint32_t ignored = 0;
    const bool loadingCleared = !loadingBefore ||
        bacia_floor_qa::call(ram, ctx, runtime, setLoading, {0u, 0u, 0u, 0u}, ignored);
    R5900Context fade = ctx;
    fade.f[12] = 0.f;
    const bool fadeCleared = bacia_floor_qa::call(ram, fade, runtime, initializeFade,
                                                  {nativeFadeParameters, 0u, 0u, 0u}, ignored);
    presented = loadingCleared && fadeCleared;
    std::fprintf(stderr, "[bacia-direct-field] presentation loading=%u->%u fadeCurrent=%.3f fadeTarget=%.3f overlayReset=%u\n",
                 loadingBefore, sotc_free_roam::word(ram, loadingFlag), currentAlpha, targetAlpha, presented);
}

bool routeNativeKnightField(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint64_t frame)
{
    using namespace sotc_free_roam;
    static const bool enabled = bacia_qa::independentArenaRequested() &&
                                std::getenv("SOTC_PRIVATE_BACIA_NATIVE_FIELD");
    if (!enabled || chosenBoss != 3u)
        return false;
    const bool directField = directFieldRequested();
    static const bool coldField = std::getenv("SOTC_PRIVATE_BACIA_COLD_FIELD");
    if ((directField && !continueFieldReady) || (!directField && coldField))
        return true;

    if ((!directField && frame < 5850u) || fieldWaypoint >= 2u || bacia_floor_qa::arenaTransferFrame ||
        (word(ram, 0x01465D30u) & 1u))
        return true;
    if (fieldWaypoint == 1u && frame < fieldShoreArrival + 360u)
        return true;

    // Use the native field streaming for area 24, where KNIGHT_SWITCH belongs.
    // These movements shorten the QA route. The battle itself uses player input.
    moveNativeFieldWaypoint(ram, ctx, runtime, frame);
    return true;
}
#endif

void activeBoss(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    using namespace sotc_free_roam;
    const uint64_t vblank = ps2_stats::vblanks.load(std::memory_order_relaxed);
#ifdef SOTC_QA_BACIA_BUILD
    bacia_floor_qa::probe(ram, ctx, runtime, vblank, actualPlayer(ram));
    finishDirectArenaPresentation(ram, *ctx, *runtime);
    if (routeNativeKnightField(ram, ctx, runtime, vblank))
    {
        reportCombat(ram, vblank);
        original(ram, ctx, runtime);
        return;
    }
#endif
    resumeNativeControls(ram, ctx, runtime, vblank);
    reportCombat(ram, vblank);
    requestKnightStand(ram, ctx, runtime, vblank);
    exerciseEncounter(ram, ctx, runtime, vblank);
    observeFromDoorway(ram, ctx, runtime, vblank);
    static const bool reposition = std::getenv("SOTC_PRIVATE_MOVE_ACTOR");
    static bool moved = false;
    if (reposition && stageRow && !moved && vblank >= (std::getenv("SOTC_PRIVATE_EARLY_MOVE") ? 2610u : 5350u) && word(ram, 0x01465908u))
    {
        moved = true;
        moveVisible(ram, ctx, runtime);
        reportActor(ram);
    }
    if (stageRow && vblank >= nextObservation && vblank < requestFrame + 5000u)
    {
        nextObservation = vblank + 240;
        std::fprintf(stderr, "[temple-probe] observe at %llu stageRefs=%08x bossGroup=%08x player=%08x fileStatus=%08x layout=%08x\n",
                     static_cast<unsigned long long>(vblank), word(ram, stageRow + 16),
                     word(ram, 0x01465908u), word(ram, 0x01465EA4u),
                     inRam(requestStatus, 4) ? word(ram, requestStatus) : 0,
                     inRam(stageLayoutRef, 4) ? word(ram, stageLayoutRef) : 0);
        reportActor(ram);
    }
    if (requestStatus && !observedThreads && vblank >= 2700u)
    {
        observedThreads = true;
        for (int id = 1; id <= 255; ++id)
        {
            const GuestThread *thread = runtime->eeScheduler().thread(id);
            if (thread)
                std::fprintf(stderr, "[temple-probe] thread=%d entry=%08x pc=%08x ra=%08x state=%d wait=%d\n",
                             id, thread->entry, thread->activeContext().pc,
                             GPR_U32(&thread->activeContext(), 31), static_cast<int>(thread->status),
                             static_cast<int>(thread->wait.reason));
        }
    }

    static const uint64_t requestAt =
        std::getenv("SOTC_PRIVATE_LATE_TEMPLE") ? 5650u :
        (std::getenv("SOTC_PRIVATE_EARLY_TEMPLE") ? 1650u : 2420u);
    static const bool waitForRoom = std::getenv("SOTC_PRIVATE_WAIT_FOR_ROOM");
    static uint64_t nextCheck = 0;
    static const bool campaignRecording = std::getenv("SOTC_PRIVATE_CAMPAIGN_RECORDING");
    if (!campaignRecording && !requested && ram && vblank >= requestAt && vblank >= nextCheck)
    {
        const uint32_t stageHi = word(ram, 0x01365D1Cu);
        const uint32_t stageLo = word(ram, 0x01365D28u);
        const uint32_t stageSheet = (stageHi << 16) + static_cast<int16_t>(stageLo & 0xFFFFu);
        const uint32_t boss = bossRecords(ram);
        const uint32_t player = word(ram, 0x01465EA4u);
        const uint32_t stageThreadGroup = word(ram, 0x01465958u);
        const uint32_t expectedBoss = boss + (valusBaseline ? 0u : 2u) * kRecordSize;
        if (boss && word(ram, 0x01465AD4u) == expectedBoss &&
            inRam(player, 0x130u) && ram[player + 8u] == 9 && inRam(stageThreadGroup, 4) &&
            (stageHi >> 16) == 0x3C03u && (stageLo >> 16) == 0x2463u && inRam(stageSheet, 0x14))
        {
            nextCheck = vblank + 180;
            const uint32_t largest = reportHeap(ram);
            if (waitForRoom && largest < 2640000u)
            {
                original(ram, ctx, runtime);
                return;
            }
            requested = true;
            requestFrame = vblank;
            nextObservation = vblank + 40;
            const uint32_t stage = encounterStage();
            const char *stageName = valusBaseline ? "MINOTOUR_A_SWITCH" : "KNIGHT_SWITCH";
            const auto nameBytes = static_cast<uint32_t>(std::strlen(stageName) + 1);
            constexpr uint32_t area = 45u;
            constexpr uint32_t loadStageRequest = 0x01366348u;
            constexpr uint32_t loadSegmentTask = 0x013673A0u;
            const uint32_t stageRows = word(ram, stageSheet + 16u);
            const uint32_t count = word(ram, stageSheet + 12u);
            const uint32_t name = inRam(stageRows, (stage + 1u) * 20u) ?
                                  word(ram, stageRows + stage * 20u) : 0u;
            if (count > stage && inRam(name, nameBytes) &&
                std::memcmp(ram + name, stageName, nameBytes) == 0 &&
                runtime->hasFunction(loadStageRequest) && runtime->hasFunction(loadSegmentTask))
            {
                uint32_t bytes = std::getenv("SOTC_QA_LARGER_PARTITION") ? 0xA0000u : 0x80000u;
                if (const char *size = std::getenv("SOTC_PRIVATE_ENCOUNTER_PARTITION_KIB"))
                {
                    char *end = nullptr;
                    const unsigned long kib = std::strtoul(size, &end, 10);
                    if (*end == '\0' && kib >= 512u && kib <= 1024u)
                        bytes = static_cast<uint32_t>(kib) * 1024u;
                }
                reserveEncounterPartition(ram, ctx, runtime, bytes, encounterPartition);
                stageRow = stageRows + stage * 20u;
                const uint32_t field = stageRow + 4;
                stageLayoutRef = field - (word(ram, field) & 0x3ffffu);
                float position[3];
                std::memcpy(position, ram + player + 0xa0u, sizeof(position));
                std::fprintf(stderr, "[temple-probe] queue stage=%u area=%u player=(%.2f,%.2f,%.2f) group=%08x ra=%08x\n",
                             stage, area, position[0], position[1], position[2], stageThreadGroup, GPR_U32(ctx, 31));
                R5900Context request = *ctx;
                SET_GPR_U32(&request, 4, stage);
                SET_GPR_U32(&request, 5, area);
                request.pc = loadStageRequest;
                runtime->lookupFunction(loadStageRequest)(ram, &request, runtime);
                std::fprintf(stderr, "[temple-probe] create returned pc=%08x v0=%08x\n",
                             request.pc, GPR_U32(&request, 2));
            }
            else
            {
                std::fprintf(stderr, "[temple-probe] rejected stage sheet=%08x count=%u namePointer=%08x\n",
                             stageSheet, count, name);
            }
        }
    }
    original(ram, ctx, runtime);
}

} // namespace temple_probe

#include "temple_spare_heap.h"

namespace temple_probe {

void install(PS2Runtime &runtime)
{
    constexpr uint32_t getBoss = 0x0134A480u;
    if (std::getenv("SOTC_PRIVATE_TEMPLE_PROBE") && runtime.hasFunction(getBoss))
    {
#ifdef SOTC_QA_BACIA_BUILD
        gaius_impact_qa::install(runtime);
        gaius_blade_qa::install(runtime);
        bacia_floor_qa::observeFinder(runtime);
        installColdFieldEntry(runtime);
        installDirectFieldEntry(runtime);
        if (std::getenv("SOTC_PRIVATE_BACIA_TRACE_RESOURCES"))
            bacia_stage_resources::install(runtime);
        observeSymbols(runtime);
        guardSoundSlotScan(runtime);
        guardArenaSubthread(runtime);
        guardArenaObjectPartition(runtime);
#endif
        valusBaseline = std::getenv("SOTC_PRIVATE_VALUS_BASELINE");
        constexpr uint32_t openingEndAddress = 0x01357678u;
        if (std::getenv("SOTC_PRIVATE_SKIP_OPENING") && runtime.hasFunction(openingEndAddress)) {
            originalOpeningEnd = runtime.lookupFunction(openingEndAddress);
            runtime.registerFunction(openingEndAddress, openingEnd);
        }
        constexpr uint32_t nativeCollision = 0x01120618u;
        if (std::getenv("SOTC_PRIVATE_NATIVE_COLLISION") && runtime.hasFunction(nativeCollision)) {
            originalCollisionWork = runtime.lookupFunction(nativeCollision);
            runtime.registerFunction(nativeCollision, initNativeCollisionWork);
        }
        if (std::getenv("SOTC_PRIVATE_SPARE_HEAP") && runtime.hasFunction(kHeapAlloc))
        {
            originalAlloc = runtime.lookupFunction(kHeapAlloc);
            runtime.registerFunction(kHeapAlloc, allocWithSpareHeap);
        }
        constexpr uint32_t heapInit = 0x001B04C0;
        if (std::getenv("SOTC_PRIVATE_GARBAGE_EXTRA") && runtime.hasFunction(heapInit))
        {
            originalHeapInit = runtime.lookupFunction(heapInit);
            runtime.registerFunction(heapInit, initHeap);
        }
        original = runtime.lookupFunction(getBoss);
        runtime.registerFunction(getBoss, activeBoss);
        constexpr uint32_t setDead = sotc_achievements::usa.setDeadBoss;
        if (sotc_free_roam::chosenBoss && runtime.hasFunction(setDead))
        {
            originalSetDeadBoss = runtime.lookupFunction(setDead);
            runtime.registerFunction(setDead, observeDefeat);
        }
        constexpr uint32_t alloc = 0x001B0170u;
        if (runtime.hasFunction(alloc))
        {
            originalTempAlloc = runtime.lookupFunction(alloc);
            runtime.registerFunction(alloc, tempAlloc);
        }
        constexpr uint32_t deleteObject = 0x001C7548u;
        bool isolateFailedSound = std::getenv("SOTC_PRIVATE_ENCOUNTER_PARTITION") != nullptr;
#ifdef SOTC_QA_BACIA_BUILD
        isolateFailedSound |= std::getenv("SOTC_PRIVATE_BACIA_AUDIO_GUARD") != nullptr;
#endif
        if (isolateFailedSound && runtime.hasFunction(deleteObject))
        {
            originalDeleteObject = runtime.lookupFunction(deleteObject);
            runtime.registerFunction(deleteObject, deleteObjectAfterSoundFailure);
        }
        constexpr uint32_t sheetLoad = 0x0115EEA0u;
        if (runtime.hasFunction(sheetLoad))
        {
            originalLoad = runtime.lookupFunction(sheetLoad);
            runtime.registerFunction(sheetLoad, loadStage);
        }
        constexpr uint32_t loadObj = 0x01354B78u;
        if (std::getenv("SOTC_PRIVATE_REPOSITION") && runtime.hasFunction(loadObj))
        {
            originalLayoutObject = runtime.lookupFunction(loadObj);
            runtime.registerFunction(loadObj, placeObject);
        }
        constexpr uint32_t kScriptPosition = 0x01341320u;
        if (std::getenv("SOTC_PRIVATE_REPOSITION") && runtime.hasFunction(kScriptPosition))
        {
            originalScriptPosition = runtime.lookupFunction(kScriptPosition);
            runtime.registerFunction(kScriptPosition, scriptPosition);
        }
        constexpr uint32_t kLwsPosition = 0x0137D060u;
        if (std::getenv("SOTC_PRIVATE_REPOSITION") && runtime.hasFunction(kLwsPosition))
        {
            originalLwsPosition = runtime.lookupFunction(kLwsPosition);
            runtime.registerFunction(kLwsPosition, lwsPosition);
        }
        constexpr uint32_t initialize = 0x013D02D8u;
        if (runtime.hasFunction(initialize))
        {
            originalInit = runtime.lookupFunction(initialize);
            runtime.registerFunction(initialize, initStage);
        }
    }
}

} // namespace temple_probe
