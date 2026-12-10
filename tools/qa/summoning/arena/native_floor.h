#pragma once

#include "sotc_free_roam.h"
#include "sotc_achievements.h"
#include "qa_placement.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string_view>
#include <vector>

namespace bacia_floor_qa
{
using sotc_free_roam::inRam;
using sotc_free_roam::word;

inline uint32_t observedFloor = 0;
inline uint64_t arenaTransferFrame = 0;
inline PS2Runtime::RecompiledFunction originalFindInObject = nullptr;
inline PS2Runtime::RecompiledFunction originalAddSurface = nullptr;
inline PS2Runtime::RecompiledFunction originalFindInGroup = nullptr;
inline PS2Runtime::RecompiledFunction originalLandingSurface = nullptr;
inline PS2Runtime::RecompiledFunction originalParentQuaternion = nullptr;
inline PS2Runtime::RecompiledFunction originalParentPose = nullptr;
inline constexpr std::array<float, 4> identityQuaternion{0.f, 0.f, 0.f, 1.f};

inline void readStaticFloorSupport(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime,
                                   PS2Runtime::RecompiledFunction original)
{
    const uint32_t result = GPR_U32(ctx, 4);
    const uint32_t support = GPR_U32(ctx, 5);
    const uint32_t caller = GPR_U32(ctx, 31);
    const bool arenaSupport = observedFloor && inRam(support, 0x34u) &&
                              word(ram, support) == observedFloor && inRam(result, 16u);
    original(ram, ctx, runtime);
    if (!arenaSupport || ctx->pc != caller)
        return;

    std::array<float, 4> orientation{};
    std::memcpy(orientation.data(), ram + result, sizeof(orientation));
    if (orientation != std::array<float, 4>{})
        return;

    // The rigid arena surface has unit rotation. Preserve the position and
    // supply a valid parent basis before the native root update combines it
    // with Wander's own orientation.
    std::memcpy(ram + result, identityQuaternion.data(), sizeof(identityQuaternion));
    static unsigned reports = 0;
    if (reports++ < 8u)
        std::fprintf(stderr, "[bacia-floor] normalized static support orientation kind=%u caller=%08x\n",
                     word(ram, support + 0x30u), caller);
}

inline void readParentQuaternion(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    readStaticFloorSupport(ram, ctx, runtime, originalParentQuaternion);
}

inline void readParentPose(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    readStaticFloorSupport(ram, ctx, runtime, originalParentPose);
}

inline void observeLandingSurface(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t result = GPR_U32(ctx, 4);
    const uint32_t caller = GPR_U32(ctx, 31);
    originalLandingSurface(ram, ctx, runtime);
    static unsigned reports = 0;
    if (observedFloor && ctx->pc == caller && GPR_U32(ctx, 2) && inRam(result, 8u) &&
        word(ram, result) == observedFloor && reports < 12u)
    {
        ++reports;
        std::fprintf(stderr, "[bacia-arena] native landing floor=%08x face=%08x caller=%08x\n",
                     observedFloor, word(ram, result + 4u), caller);
    }
}

inline void observeFindInGroup(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t finder = GPR_U32(ctx, 4);
    const uint32_t group = GPR_U32(ctx, 5);
    const uint32_t caller = GPR_U32(ctx, 31);
    const auto vblank = ps2_stats::vblanks.load(std::memory_order_relaxed);
    static uint64_t nextSample = 6320u;
    const bool sample = observedFloor && vblank >= nextSample && inRam(finder, 8u) &&
                        (caller == 0x010D4668u || caller == 0x010D46B0u);
    const uint32_t before = sample ? word(ram, finder) : 0;
    originalFindInGroup(ram, ctx, runtime);
    if (sample)
    {
        nextSample = vblank + 90u;
        std::fprintf(stderr,
                     "[bacia-finder] character group=%08x first_global=%08x entries=%u->%u capacity=%u vblank=%llu\n",
                     group, word(ram, 0x0118CB20u) + 0x64u, before, word(ram, finder), word(ram, finder + 4u),
                     static_cast<unsigned long long>(vblank));
    }
}

inline void observeFindInObject(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    const uint32_t finder = GPR_U32(ctx, 4);
    static unsigned reports = 0;
    if (observedFloor && GPR_U32(ctx, 5) == observedFloor && inRam(finder, 8u) && reports++ < 12u)
        std::fprintf(stderr, "[bacia-finder] object visited=%08x entries=%u capacity=%u caller=%08x\n",
                     observedFloor, word(ram, finder), word(ram, finder + 4u), GPR_U32(ctx, 31));
    originalFindInObject(ram, ctx, runtime);
}

inline void observeAddSurface(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    static unsigned reports = 0;
    if (observedFloor && GPR_U32(ctx, 5) == observedFloor && reports++ < 12u)
        std::fprintf(stderr, "[bacia-finder] surface candidate=%08x caller=%08x\n",
                     GPR_U32(ctx, 6), GPR_U32(ctx, 31));
    originalAddSurface(ram, ctx, runtime);
}

inline void observeFinder(PS2Runtime &runtime)
{
    constexpr uint32_t find = 0x01116958u;
    constexpr uint32_t add = 0x0112A250u;
    constexpr uint32_t group = 0x01124C88u;
    constexpr uint32_t landing = 0x010DC7C0u;
    constexpr uint32_t parentQuaternion = 0x01132098u;
    constexpr uint32_t parentPose = 0x01132270u;
    if ((std::getenv("SOTC_QA_BACIA_WALK") || bacia_qa::independentArenaRequested()) && runtime.hasFunction(find) &&
        runtime.hasFunction(add) && runtime.hasFunction(group))
    {
        originalFindInObject = runtime.lookupFunction(find);
        originalAddSurface = runtime.lookupFunction(add);
        originalFindInGroup = runtime.lookupFunction(group);
        runtime.registerFunction(find, observeFindInObject);
        runtime.registerFunction(add, observeAddSurface);
        runtime.registerFunction(group, observeFindInGroup);
    }
    if (bacia_qa::independentArenaRequested() && runtime.hasFunction(landing))
    {
        originalLandingSurface = runtime.lookupFunction(landing);
        runtime.registerFunction(landing, observeLandingSurface);
    }
    if (bacia_qa::independentArenaRequested() && runtime.hasFunction(parentQuaternion) &&
        runtime.hasFunction(parentPose))
    {
        originalParentQuaternion = runtime.lookupFunction(parentQuaternion);
        originalParentPose = runtime.lookupFunction(parentPose);
        runtime.registerFunction(parentQuaternion, readParentQuaternion);
        runtime.registerFunction(parentPose, readParentPose);
    }
}

struct Resource
{
    std::vector<uint32_t> pointers;
    std::vector<uint8_t> bytes;
};

inline Resource readResource(const char *path)
{
    std::ifstream file(path, std::ios::binary);
    std::array<char, 8> magic{};
    uint32_t size{}, count{};
    if (!file.read(magic.data(), magic.size()) || std::string_view(magic.data(), magic.size()) != "BFLOOR01" ||
        !file.read(reinterpret_cast<char *>(&size), 4) || !file.read(reinterpret_cast<char *>(&count), 4) ||
        size < 0x40u || size > 0x4000u || !count || count > 512u)
        return {};
    Resource resource{std::vector<uint32_t>(count), std::vector<uint8_t>(size)};
    if (!file.read(reinterpret_cast<char *>(resource.pointers.data()), count * 4u) ||
        !file.read(reinterpret_cast<char *>(resource.bytes.data()), size) ||
        file.peek() != std::char_traits<char>::eof())
        return {};
    uint32_t previous = 0;
    for (const uint32_t field : resource.pointers)
    {
        if (field <= previous || (field & 3u) || field > size - 4u || word(resource.bytes.data(), field) >= size)
            return {};
        previous = field;
    }
    return word(resource.bytes.data(), 0u) == 5u ? resource : Resource{};
}

inline void storeWord(uint8_t *ram, uint32_t address, uint32_t value)
{
    std::memcpy(ram + address, &value, sizeof(value));
}

inline bool call(uint8_t *ram, const R5900Context &parent, PS2Runtime &runtime, uint32_t function,
                 const std::array<uint32_t, 4> &args, uint32_t &result)
{
    if (!runtime.hasFunction(function))
        return false;
    R5900Context local = parent;
    const uint32_t expectedReturn = GPR_U32(&local, 31);
    for (size_t index = 0; index < args.size(); ++index)
        SET_GPR_U32(&local, 4u + index, args[index]);
    for (unsigned reg = 8u; reg <= 11u; ++reg)
        SET_GPR_U32(&local, reg, 0u);
    local.pc = function;
    runtime.lookupFunction(function)(ram, &local, &runtime);
    result = GPR_U32(&local, 2);
    if (local.pc != expectedReturn)
        std::fprintf(stderr, "[bacia-floor] native call %08x suspended at %08x\n", function, local.pc);
    return local.pc == expectedReturn;
}

inline bool ray(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime, uint32_t workspace, uint32_t object,
                uint32_t face, float x, float y, float z, bool expectHit)
{
    constexpr uint32_t clip = 0x0111B9F0u;
    const std::array<float, 4> from{x, y + 2.f, z, 1.f}, to{x, y - 2.f, z, 1.f};
    std::memset(ram + workspace, 0, 0x80u);
    std::memcpy(ram + workspace + 0x80u, from.data(), 16);
    std::memcpy(ram + workspace + 0x90u, to.data(), 16);
    storeWord(ram, workspace + 0xA0u, object);
    storeWord(ram, workspace + 0xA4u, 0x80000000u | face);
    uint32_t value = 0;
    if (!call(ram, ctx, runtime, clip, {workspace, workspace + 0x80u, workspace + 0x90u, workspace + 0xA0u}, value))
        return false;
    std::array<float, 3> impact{};
    std::memcpy(impact.data(), ram + workspace + 0x40u, sizeof(impact));
    const bool match = expectHit
        ? value == 1u && word(ram, workspace) == object &&
            std::abs(impact[0] - x) < 0.03f && std::abs(impact[1] - y) < 0.03f && std::abs(impact[2] - z) < 0.03f
        : value == 0u;
    std::fprintf(stderr, "[bacia-floor] ray=(%.2f,%.2f) face=%u hit=%u result=%08x y=%.6f match=%u\n",
                 x, z, face, value, word(ram, workspace), impact[1], match);
    return match;
}

inline void reportTriangle(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime,
                           uint32_t workspace, uint32_t object, uint32_t face)
{
    storeWord(ram, workspace + 0xA0u, object);
    storeWord(ram, workspace + 0xA4u, 0x80000000u | face);
    uint32_t ignored = 0;
    constexpr uint32_t vertices = 0x01125190u;
    constexpr uint32_t boundary = 0x011193C8u;
    if (!call(ram, ctx, runtime, vertices, {workspace, workspace + 0xA0u, 0u, 0u}, ignored))
        return;
    std::fprintf(stderr, "[bacia-floor] face=%u decoded", face);
    for (unsigned index = 0; index < 3u; ++index)
    {
        const uint32_t address = word(ram, workspace + index * 4u);
        std::array<float, 3> position{};
        if (inRam(address, sizeof(position)))
            std::memcpy(position.data(), ram + address, sizeof(position));
        std::fprintf(stderr, " %08x=(%.4f,%.4f,%.4f)", address, position[0], position[1], position[2]);
    }
    if (call(ram, ctx, runtime, boundary, {workspace, workspace + 0xA0u, 0u, 0u}, ignored))
    {
        std::array<float, 4> bounds{};
        std::memcpy(bounds.data(), ram + workspace, sizeof(bounds));
        std::fprintf(stderr, " sphere=(%.4f,%.4f,%.4f, r2 %.4f)", bounds[0], bounds[1], bounds[2], bounds[3]);
    }
    std::fputc('\n', stderr);
}

struct SpawnSurface
{
    float height{};
    std::array<uint8_t, 0x50> geometry{};
};

inline constexpr unsigned collisionGroupCount = 16u;

inline unsigned actorCollisionGroup(const uint8_t *ram, uint32_t actor, uint32_t manager)
{
    if (!inRam(actor, 0xECCu) || ram[actor + 8u] != 9u || !inRam(manager, 0xA4u))
        return collisionGroupCount;
    // The root dynamics Finder indexes its group table with the character's
    // signed selection. Resolve the resulting address into the manager's list.
    const uint32_t index = word(ram, actor + 0x400u) & 0xFFFFu;
    const uint32_t groups = word(ram, actor + 0xEC8u);
    if (index >= collisionGroupCount || !inRam(groups, (index + 1u) * 4u))
        return collisionGroupCount;
    const uint32_t group = groups + index * 4u;
    const uint32_t first = manager + 0x64u;
    return group >= first && group < first + collisionGroupCount * 4u
        ? (group - first) / 4u : collisionGroupCount;
}

inline bool rayFromGroup(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime, uint32_t workspace,
                         uint32_t object, uint32_t descriptor, float x, float y, float z, SpawnSurface *surface,
                         unsigned requiredGroup)
{
    constexpr uint32_t clipGroup = 0x0112D590u;
    const uint32_t manager = word(ram, 0x0118CB20u);
    if (!inRam(manager, 0xA4u))
        return false;
    const std::array<float, 4> from{x, y + 2.f, z, 1.f}, to{x, y - 2.f, z, 1.f};
    for (unsigned index = 0; index < collisionGroupCount; ++index)
    {
        const uint32_t group = manager + 0x64u + index * 4u;
        if ((requiredGroup != collisionGroupCount && index != requiredGroup) ||
            !word(ram, descriptor + 0x10u + index * 4u))
            continue;
        std::memset(ram + workspace, 0, 0x80u);
        std::memcpy(ram + workspace + 0x80u, from.data(), 16);
        std::memcpy(ram + workspace + 0x90u, to.data(), 16);
        uint32_t hit = 0;
        if (!call(ram, ctx, runtime, clipGroup, {workspace, workspace + 0x80u, workspace + 0x90u, group}, hit))
            return false;
        const uint32_t actual = word(ram, workspace);
        std::fprintf(stderr, "[bacia-floor] group ray=(%.1f,%.1f) index=%u result=%08x hit=%u\n",
                     x, z, index, actual, hit);
        if (hit && actual == object)
        {
            if (!surface)
                return true;
            std::memcpy(&surface->height, ram + workspace + 0x44u, sizeof(surface->height));
            const uint32_t kind = word(ram, workspace + 0x30u);
            std::fprintf(stderr, "[bacia-floor] native ray impact y=%.3f geometry=%u\n", surface->height, kind);
            if (kind != 2u || !std::isfinite(surface->height) || surface->height < to[1] || surface->height > from[1])
                return false;
            std::memcpy(surface->geometry.data(), ram + workspace, surface->geometry.size());
            return true;
        }
    }
    return false;
}

inline uint32_t activeColossus(const uint8_t *ram)
{
    const uint32_t index = word(ram, 0x01465908u) & 0xFFFFu;
    if (!index || index >= 8192u)
        return 0;
    const uint32_t actor = word(ram, 0x0021B900u + index * 24u);
    return inRam(actor, 0x1230u) && ram[actor + 8u] == 9u ? actor : 0;
}

inline bool selectedEncounterBooted(const uint8_t *ram)
{
    const uint32_t selected = sotc_free_roam::chosenBoss;
    const uint32_t records = sotc_free_roam::bossRecords(ram);
    const uint32_t active = word(ram, 0x01465AD4u);
    if (!records || !selected || selected > sotc_free_roam::kBossCount ||
        active != records + (selected - 1u) * sotc_free_roam::kRecordSize)
        return false;
    const uint32_t bit = word(ram, active + 0x1Cu);
    return bit >= 0x38u && bit <= 0x57u &&
           (ram[sotc_achievements::usa.gameFlags + bit / 8u] & (1u << (bit % 8u)));
}

inline constexpr uint32_t setGeometryAndUnparent = 0x01341448u;
inline constexpr uint32_t setLandingStatus = 0x010D8158u;

inline void reportSpawnSurface(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime, uint32_t workspace)
{
    constexpr uint32_t geometryPosition = 0x01131D80u;
    constexpr uint32_t previousPlanePoint = 0x01125178u;
    const uint32_t position = workspace + 0x50u;
    const uint32_t previous = workspace + 0x60u;
    uint32_t ignored = 0;
    if (!call(ram, ctx, runtime, geometryPosition, {position, workspace, 0u, 0u}, ignored) ||
        !call(ram, ctx, runtime, previousPlanePoint, {previous, workspace, position, 0u}, ignored))
        return;
    std::array<float, 3> now{}, last{};
    std::memcpy(now.data(), ram + position, sizeof(now));
    std::memcpy(last.data(), ram + previous, sizeof(last));
    std::fprintf(stderr, "[bacia-arena] support point=(%.3f,%.3f,%.3f) previous=(%.3f,%.3f,%.3f)\n",
                 now[0], now[1], now[2], last[0], last[1], last[2]);
}

inline bool moveActor(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint32_t workspace,
                      uint32_t actor, const std::array<float, 4> &position,
                      const std::array<float, 4> &rotation)
{
    std::memcpy(ram + workspace, rotation.data(), sizeof(rotation));
    std::memcpy(ram + workspace + 16u, position.data(), sizeof(position));
    uint32_t ignored = 0;
    return call(ram, *ctx, *runtime, setGeometryAndUnparent,
                {actor, workspace, workspace + 16u, 0u}, ignored);
}

inline bool moveToSpawn(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint32_t workspace,
                        uint32_t actor, const std::array<float, 3> &spawn, const SpawnSurface &surface,
                        const std::array<float, 4> &rotation, bool bindAtSpawn)
{
    const auto &origin = bacia_qa::independentArenaOrigin();
    const std::array<float, 4> position{origin[0] + spawn[0], surface.height + 0.5f,
                                        origin[2] + spawn[2], 1.f};
    const bool returned = moveActor(ram, ctx, runtime, workspace, actor, position, rotation);
    std::fprintf(stderr, "[bacia-arena] spawn actor=%08x xyz=(%.2f,%.2f,%.2f) returned=%u\n",
                 actor, position[0], position[1], position[2], returned);
    if (!returned || !bindAtSpawn)
        return returned;

    // Apply the same type-2 geometry pointer used by native landing. The
    // static floor has no motion between its current and previous transforms.
    std::memcpy(ram + workspace, surface.geometry.data(), surface.geometry.size());
    reportSpawnSurface(ram, *ctx, *runtime, workspace);
    R5900Context landing = *ctx;
    landing.f[12] = 1.f;
    uint32_t ignored = 0;
    const bool landed = call(ram, landing, *runtime, setLandingStatus, {actor, workspace, 0u, 0u}, ignored);
    const uint32_t ground = word(ram, actor + 0x150u);
    std::fprintf(stderr, "[bacia-arena] spawn landing actor=%08x ground=%08x floor=%08x returned=%u\n",
                 actor, ground, observedFloor, landed);
    return landed;
}

inline bool inArena(const uint8_t *ram, uint32_t actor)
{
    if (!inRam(actor, 0xB0u))
        return false;
    std::array<float, 3> position{};
    std::memcpy(position.data(), ram + actor + 0xA0u, sizeof(position));
    const auto &origin = bacia_qa::independentArenaOrigin();
    return std::abs(position[0] - origin[0]) < 40.f &&
           std::abs(position[1] - origin[1]) < 20.f &&
           std::abs(position[2] - origin[2]) < 40.f;
}

inline bool nativeReferenceReady = false;

inline void sampleFilteredImpactRay(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime,
                                     uint32_t scratch, uint32_t group, float x, float y, float z,
                                     const char *arena)
{
    constexpr uint32_t clip = 0x0112D590u;
    constexpr uint32_t impactFilter = 0x01453168u;
    const std::array<float, 4> from{x, y + 10.f, z, 1.f}, to{x, y - 10.f, z, 1.f};
    const std::array<uint64_t, 2> filter{0x7C00u, 0x0C00u};
    std::memset(ram + scratch, 0, 0xB0u);
    storeWord(ram, scratch, scratch + 0xA0u);
    std::memcpy(ram + scratch + 0x80u, from.data(), sizeof(from));
    std::memcpy(ram + scratch + 0x90u, to.data(), sizeof(to));
    std::memcpy(ram + scratch + 0xA0u, filter.data(), sizeof(filter));
    R5900Context ray = ctx;
    SET_GPR_U32(&ray, 29, scratch);
    SET_GPR_U32(&ray, 4, scratch + 0x10u);
    SET_GPR_U32(&ray, 5, scratch + 0x80u);
    SET_GPR_U32(&ray, 6, scratch + 0x90u);
    SET_GPR_U32(&ray, 7, group);
    SET_GPR_U32(&ray, 8, 0);
    SET_GPR_U32(&ray, 9, 0);
    SET_GPR_U32(&ray, 10, 0);
    SET_GPR_U32(&ray, 11, impactFilter);
    ray.pc = clip;
    runtime.lookupFunction(clip)(ram, &ray, &runtime);
    const bool hit = ray.pc == GPR_U32(&ctx, 31) && GPR_U32(&ray, 2);
    std::fprintf(stderr, "[gaius-surface] %s filtered-ray group=%08x x=%.1f z=%.1f hit=%u object=%08x\n",
                 arena, group, x, z, hit, hit ? word(ram, scratch + 0x10u) : 0u);
}

inline void verifyImpactSurface(uint8_t *ram, const R5900Context &ctx, PS2Runtime &runtime,
                                uint32_t boss, const std::array<float, 3> &center,
                                const char *arena, bool outside)
{
    constexpr uint32_t clip = 0x0112D590u;
    constexpr uint32_t impactFilter = 0x01453168u;
    const uint32_t manager = word(ram, 0x0118CB20u);
    const unsigned groupIndex = actorCollisionGroup(ram, boss, manager);
    const uint32_t stack = GPR_U32(&ctx, 29);
    if (groupIndex >= collisionGroupCount || stack < 0x00100600u ||
        !runtime.hasFunction(clip) || !runtime.hasFunction(impactFilter))
        return;
    const uint32_t scratch = (stack - 0x130u) & ~15u;
    if (!inRam(scratch, 0x130u))
        return;
    const auto [x, y, z] = center;
    const uint32_t group = manager + 0x64u + groupIndex * 4u;
    sampleFilteredImpactRay(ram, ctx, runtime, scratch, group, x + (outside ? 8.f : 0.f), y, z, arena);
}

inline bool encounterReady(uint8_t *ram, uint64_t vblank, uint32_t boss, bool nativeField)
{
    static bool sawEncounterDemo = false;
    static uint64_t normalPlayAt = 0;
    constexpr uint32_t gameMode = 0x01465D30u;
    const bool demo = word(ram, gameMode) & 1u;
    const bool encounterBooted = nativeField && boss && selectedEncounterBooted(ram);
    if (encounterBooted && demo)
        sawEncounterDemo = true;
    const bool nativeControl = !demo && (!nativeField || (encounterBooted && sawEncounterDemo));
    if (!nativeControl)
        normalPlayAt = 0;
    else if (!normalPlayAt)
        normalPlayAt = vblank;
    // Wait until the native encounter has returned control to Wander.
    return nativeControl && (!sotc_free_roam::chosenBoss || (boss && vblank >= normalPlayAt + 30u));
}

inline void probe(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime, uint64_t vblank, uint32_t player)
{
    static const char *path = std::getenv("SOTC_QA_BACIA_COLLISION");
    static const bool independent = bacia_qa::independentArenaRequested();
    static const bool nativeField = std::getenv("SOTC_PRIVATE_BACIA_NATIVE_FIELD");
    static const bool directNativeField = nativeField && std::getenv("SOTC_PRIVATE_BACIA_SKIP_SHRINE");
    static const bool nativeReference = directNativeField && std::getenv("SOTC_PRIVATE_GAIUS_NATIVE_REFERENCE");
    // Leave room to draw the full sword swing across the impact plate.
    static constexpr std::array<float, 3> duelEntrance{3.f, 0.f, 3.f};
    static constexpr std::array<float, 3> duelColossus{-22.f, 0.f, -13.f};
    const auto &playerStart = nativeField ? duelEntrance : bacia_qa::playerStart;
    const auto &colossusStart = nativeField ? duelColossus : bacia_qa::colossusStart;
    static const bool isolated = (std::getenv("SOTC_PRIVATE_CAMPAIGN_RECORDING") ||
                                  (std::getenv("SOTC_QA_BACIA_DUEL") && sotc_free_roam::chosenBoss)) &&
                                 bacia_qa::isolatedProfile();
    static const bool walk = independent || std::getenv("SOTC_QA_BACIA_WALK");
    static bool attempted = false;
    static bool contact = false;
    static bool bossContact = false;
    static uint32_t spawnWorkspace = 0;
    static SpawnSurface playerSurface{}, colossusSurface{};
    static bool reportedAfterTransfer = false;
    static bool checkedMove = false;
    if (!path || (!isolated && !independent) || (!directNativeField && vblank < 5850u) ||
        !inRam(player, 0x154u))
        return;
    const uint32_t ground = word(ram, player + 0x150u);
    const uint32_t boss = sotc_free_roam::chosenBoss && independent ? activeColossus(ram) : 0u;
    static const bool verifyPlate = nativeField && std::getenv("SOTC_PRIVATE_GAIUS_TRACE_PLATE");
    static uint64_t sampledPlateAt = 0;
    static bool checkedOutside = false;
    const bool landedInArena = nativeReferenceReady || bacia_qa::independentArenaActive.load(std::memory_order_acquire);
    if (verifyPlate && landedInArena && boss && sotc_free_roam::chosenBoss == 3u)
    {
        const auto center = nativeReferenceReady ? std::array{300.f, 48.f, -1400.f} : bacia_qa::independentArenaOrigin();
        const char *label = nativeReferenceReady ? "native" : "bacia";
        if (!sampledPlateAt)
        {
            verifyImpactSurface(ram, *ctx, *runtime, boss, center, label, false);
            sampledPlateAt = vblank;
        }
        else if (!checkedOutside && vblank > sampledPlateAt + 10u)
        {
            checkedOutside = true;
            verifyImpactSurface(ram, *ctx, *runtime, boss, center, label, true);
        }
    }
    if (nativeReference)
    {
        if (!nativeReferenceReady && encounterReady(ram, vblank, boss, nativeField))
        {
            nativeReferenceReady = true;
            std::fprintf(stderr, "[gaius-reference] native arena ready player=%08x colossus=%08x vblank=%llu\n",
                         player, boss, static_cast<unsigned long long>(vblank));
        }
        return;
    }

    if (independent && spawnWorkspace)
    {
        if (!arenaTransferFrame && encounterReady(ram, vblank, boss, nativeField))
        {
            const bool movedBoss = !boss || moveToSpawn(ram, ctx, runtime, spawnWorkspace, boss,
                                                        colossusStart, colossusSurface, bacia_qa::colossusRotation,
                                                        /*bindAtSpawn=*/true);
            // Wander's movement update can acquire the floor in his own
            // Finder group after the ordinary unparented move.
            const bool movedPlayer = movedBoss && moveToSpawn(ram, ctx, runtime, spawnWorkspace, player,
                                                               playerStart, playerSurface, bacia_qa::playerRotation,
                                                               /*bindAtSpawn=*/false);
            arenaTransferFrame = vblank;
            checkedMove = !movedPlayer;
            if (!movedPlayer)
                std::fputs("[bacia-arena] native transfer failed\n", stderr);
        }
        if (arenaTransferFrame && !checkedMove && vblank > arenaTransferFrame)
        {
            const bool arrived = inArena(ram, player) && (!sotc_free_roam::chosenBoss || inArena(ram, boss));
            if (!reportedAfterTransfer)
            {
                reportedAfterTransfer = true;
                std::fprintf(stderr, "[bacia-arena] after transfer player ground=%08x colossus ground=%08x vblank=%llu\n",
                             ground, boss ? word(ram, boss + 0x150u) : 0u, static_cast<unsigned long long>(vblank));
            }
            if (arrived || vblank >= arenaTransferFrame + 30u)
            {
                bacia_qa::independentArenaActive.store(arrived, std::memory_order_release);
                std::fprintf(stderr, "[bacia-arena] active=%u player=%08x colossus=%08x floor=%08x vblank=%llu\n",
                             arrived, player, boss, observedFloor, static_cast<unsigned long long>(vblank));
                checkedMove = true;
            }
        }
    }
    if (attempted)
    {
        if (walk && observedFloor && ground == observedFloor && !contact)
        {
            std::array<float, 3> position{};
            std::memcpy(position.data(), ram + player + 0xA0u, sizeof(position));
            std::fprintf(stderr, "[bacia-floor] Wander on native floor vblank=%llu object=%08x xyz=(%.2f,%.2f,%.2f)\n",
                         static_cast<unsigned long long>(vblank), ground, position[0], position[1], position[2]);
            contact = true;
        }
        if (walk && observedFloor && !bossContact && sotc_free_roam::chosenBoss)
        {
            const uint32_t colossus = independent ? boss : activeColossus(ram);
            if (colossus && word(ram, colossus + 0x150u) == observedFloor)
            {
                bossContact = true;
                std::fprintf(stderr, "[bacia-floor] colossus=%u on native floor object=%08x actor=%08x vblank=%llu\n",
                             sotc_free_roam::chosenBoss, observedFloor, colossus, static_cast<unsigned long long>(vblank));
            }
        }
        return;
    }
    if (!inRam(ground, 0x1A0u) || ram[ground + 8u] != 10u)
        return;
    const uint32_t descriptor = word(ram, ground + 0x20u + 0x17Cu);
    if (!inRam(descriptor, 0x50u))
        return;
    unsigned playerGroup = collisionGroupCount;
    unsigned colossusGroup = collisionGroupCount;
    if (independent)
    {
        const uint32_t manager = word(ram, 0x0118CB20u);
        playerGroup = actorCollisionGroup(ram, player, manager);
        if (sotc_free_roam::chosenBoss && !boss)
            return;
        colossusGroup = boss ? actorCollisionGroup(ram, boss, manager) : playerGroup;
        if (playerGroup == collisionGroupCount || colossusGroup == collisionGroupCount)
        {
            if (!attempted)
                std::fprintf(stderr, "[bacia-floor] unsupported Finder groups player=%u colossus=%u\n",
                             playerGroup, colossusGroup);
            attempted = true;
            return;
        }
    }
    const auto *semaphore = runtime->eeScheduler().semaphore(word(ram, 0x001FD8B8u));
    if (!semaphore || semaphore->count <= 0 || !semaphore->waiters.empty())
        return;
    attempted = true;
    if (independent && (!runtime->hasFunction(setGeometryAndUnparent) ||
        (boss && !runtime->hasFunction(setLandingStatus))))
    {
        std::fputs("[bacia-arena] native actor transfer unavailable\n", stderr);
        return;
    }
    const Resource resource = readResource(path);
    if (resource.bytes.empty())
    {
        std::fputs("[bacia-floor] invalid collision asset\n", stderr);
        return;
    }
    constexpr uint32_t normalHeap = 0x001E0C88u;
    constexpr uint32_t allocate = 0x001B00F0u;
    constexpr uint32_t createLayout = 0x010F1630u;
    constexpr uint32_t databaseOffset = 0x240u;
    const uint32_t bytes = databaseOffset + static_cast<uint32_t>(resource.bytes.size());
    uint32_t block = 0;
    if (!call(ram, *ctx, *runtime, allocate, {normalHeap, bytes, 16u, 0u}, block) ||
        !inRam(block, bytes) || (block & 15u))
    {
        std::fputs("[bacia-floor] could not reserve a guest resource\n", stderr);
        return;
    }
    const uint32_t config = block;
    const uint32_t desc = block + 0x80u;
    const uint32_t record = block + 0xD0u;
    const uint32_t name = block + 0x100u;
    const uint32_t translation = block + 0x110u;
    const uint32_t rotation = block + 0x120u;
    const uint32_t workspace = block + 0x180u;
    const uint32_t database = block + databaseOffset;
    std::memset(ram + block, 0, bytes);
    std::memcpy(ram + name, "Bacia QA", 9);
    std::memcpy(ram + desc, ram + descriptor, 0x50u);
    if (independent)
    {
        std::fprintf(stderr, "[bacia-floor] native Finder groups player=%u colossus=%u\n",
                     playerGroup, colossusGroup);
        storeWord(ram, desc + 0x10u + playerGroup * 4u, 1u);
        storeWord(ram, desc + 0x10u + colossusGroup * 4u, 1u);
    }
    if (std::getenv("SOTC_QA_BACIA_PRIORITY"))
    {
        int16_t oldPriority{};
        std::memcpy(&oldPriority, ram + desc + 0xCu, sizeof(oldPriority));
        if (oldPriority > std::numeric_limits<int16_t>::min())
        {
            const int16_t priority = static_cast<int16_t>(oldPriority - 1);
            std::memcpy(ram + desc + 0xCu, &priority, sizeof(priority));
            std::fprintf(stderr, "[bacia-finder] QA priority=%d reference=%d\n", priority, oldPriority);
        }
    }
    ram[desc + 0xEu] = 0; // Use the normal native allocation in InitCollisionWork.
    storeWord(ram, desc + 8u, record);
    storeWord(ram, record + 0x20u, database);
    storeWord(ram, config, name);
    storeWord(ram, config + 4u, 1u);
    storeWord(ram, config + 0x14u, desc);
    // Rigid parts use world transforms (0x04). The collision Finder reads
    // both inverse matrix arrays (0x10 and 0x20) for its segment endpoints.
    // The 0x02 matrix transforms the query midpoint for the part bounds.
    // Native landing and parenting also use the previous transform arrays
    // (0x40 and 0x80), even for an immobile rigid floor.
    storeWord(ram, config + 0x3Cu, independent ? 0xF6u : 0x36u);
    std::array<float, 3> origin{};
    if (independent)
        origin = bacia_qa::independentArenaOrigin();
    else if (walk)
        origin = bacia_qa::walkTestOrigin;
    const std::array<float, 4> location{origin[0], origin[1], origin[2], 1.f};
    std::memcpy(ram + translation, location.data(), 16u);
    storeWord(ram, config + 0x28u, translation);
    std::memcpy(ram + rotation, identityQuaternion.data(), sizeof(identityQuaternion));
    storeWord(ram, config + 0x30u, rotation);
    std::memcpy(ram + database, resource.bytes.data(), resource.bytes.size());
    for (const uint32_t field : resource.pointers)
        storeWord(ram, database + field, database + word(ram, database + field));

    uint32_t object = 0;
    const bool created = call(ram, *ctx, *runtime, createLayout, {normalHeap, 0u, config, 0u}, object);
    if (!created || !inRam(object, 0x220u) || ram[object + 8u] != 10u)
    {
        std::fprintf(stderr, "[bacia-floor] no native layout, result=%08x\n", object);
        return;
    }
    const uint32_t layout = object + 0x20u;
    const uint32_t work = word(ram, layout + 0x174u);
    std::fprintf(stderr, "[bacia-floor] object=%08x work=%08x resource=%08x registered=%u enabled=%u\n",
                 object, work, word(ram, layout + 0x184u), ram[layout + 0x1B8u], ram[layout + 0x1BBu]);
    if (!inRam(work, 0x90u) || word(ram, layout + 0x184u) != record)
        return;
    const uint32_t matrix = word(ram, layout + 0x15Cu);
    std::fprintf(stderr, "[bacia-floor] inverse matrices=%08x,%08x\n",
                 word(ram, layout + 0x164u), word(ram, layout + 0x168u));
    if (independent)
    {
        const uint32_t previous = word(ram, layout + 0x16Cu);
        const uint32_t previousScaled = word(ram, layout + 0x170u);
        std::fprintf(stderr, "[bacia-floor] previous matrices=%08x,%08x\n", previous, previousScaled);
        if (!inRam(previous, 64u) || !inRam(previousScaled, 64u))
            return;
    }
    if (inRam(matrix, 64u))
    {
        std::array<float, 16> transform{};
        std::memcpy(transform.data(), ram + matrix, sizeof(transform));
        std::fprintf(stderr, "[bacia-floor] world matrix diag=(%.6f,%.6f,%.6f,%.6f) origin=(%.6f,%.6f,%.6f)\n",
                     transform[0], transform[5], transform[10], transform[15],
                     transform[12], transform[13], transform[14]);
    }
    const auto [x, y, z] = origin;
    const uint32_t part = word(ram, database + 8u);
    if (!inRam(part, 0x90u))
        return;
    const uint32_t faces = word(ram, part + 0x10u);
    std::fprintf(stderr, "[bacia-floor] initialized faces=%u\n", faces);
    if (faces == 2u)
    {
        reportTriangle(ram, *ctx, *runtime, workspace, object, 0u);
        reportTriangle(ram, *ctx, *runtime, workspace, object, 1u);
        const bool first = ray(ram, *ctx, *runtime, workspace, object, 0u, x - 6.f, y, z + 16.f, true) ||
                           ray(ram, *ctx, *runtime, workspace, object, 1u, x - 6.f, y, z + 16.f, true);
        const bool other = ray(ram, *ctx, *runtime, workspace, object, 1u, x + 5.f, y, z - 14.f, true) ||
                           ray(ram, *ctx, *runtime, workspace, object, 0u, x + 5.f, y, z - 14.f, true);
        const bool outside = ray(ram, *ctx, *runtime, workspace, object, 0u, x + 80.f, y, z + 80.f, false) &&
                             ray(ram, *ctx, *runtime, workspace, object, 1u, x + 80.f, y, z + 80.f, false);
        const bool passed = first && other && outside;
        std::fprintf(stderr, "[bacia-floor] native triangle smoke passed=%u\n", passed);
        if (!passed)
            return;
    }
    const bool atPlayerStart = rayFromGroup(ram, *ctx, *runtime, workspace, object, desc,
                                          x + playerStart[0], y + playerStart[1], z + playerStart[2],
                                          independent ? &playerSurface : nullptr, playerGroup);
    const bool atColossusStart = rayFromGroup(ram, *ctx, *runtime, workspace, object, desc,
                                             x + colossusStart[0], y + colossusStart[1], z + colossusStart[2],
                                             independent ? &colossusSurface : nullptr, colossusGroup);
    std::fprintf(stderr, "[bacia-floor] group probes passed=%u\n", atPlayerStart && atColossusStart);
    if (atPlayerStart && atColossusStart)
    {
        observedFloor = object;
        if (independent)
            spawnWorkspace = workspace;
    }
}
} // namespace bacia_floor_qa
