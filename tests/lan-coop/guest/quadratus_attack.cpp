#include "quadratus_attack.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "quadratus.h"
#include "wander.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace sotc::lan::qa {
namespace {

constexpr std::uint32_t kSetupArrow = 0x0136CDE0u;
constexpr std::uint32_t kBowReleaseReturn = 0x013B378Cu;
constexpr std::uint32_t kSendAttack = 0x010CC8C0u;
constexpr std::uint32_t kSwordRayReturn = 0x013B09BCu;
constexpr std::uint32_t kGetWeapon = 0x013B4B28u;
constexpr std::uint32_t kInitialWeaponReturn = 0x013B20B4u;
constexpr std::uint32_t kCurrentSubthread = 0x001E1550u;

PS2Runtime::RecompiledFunction setupArrowOriginal = nullptr;
PS2Runtime::RecompiledFunction sendAttackOriginal = nullptr;
PS2Runtime::RecompiledFunction getWeaponOriginal = nullptr;

bool inRam(std::uint32_t address, std::uint32_t size)
{
    return address >= 0x00100000u && (address & 3u) == 0 && address <= PS2_RAM_SIZE - size;
}

template <typename T = std::uint32_t>
T read(const std::uint8_t* ram, std::uint32_t address)
{
    T value;
    std::memcpy(&value, ram + address, sizeof(value));
    return value;
}

unsigned origin(const std::uint8_t* ram, std::uint32_t actor)
{
    if (!actor)
        return 0;
    if (actor == firstWander(ram))
        return 1;
    if (actor == secondWander(ram))
        return 2;
    return 0;
}

void setupArrow(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto actor = GPR_U32(ctx, 4);
    const auto direction = GPR_U32(ctx, 6);
    const auto arena = quadratus(ram);
    if (arena.phase == Phase::Engaged && GPR_U32(ctx, 31) == kBowReleaseReturn &&
        origin(ram, actor) && inRam(direction, 16u)) {
        const auto aim = read<std::array<float, 4>>(ram, direction);
        if (std::isfinite(aim[0]) && std::isfinite(aim[1]) && std::isfinite(aim[2])) {
            std::fprintf(stderr, "[lan:quadratus-attack] event=arrow_release_requested generation=%u "
                "actor=%08x weapon=%u direction=%.5f,%.5f,%.5f\n",
                arena.generation, actor, GPR_U32(ctx, 5), aim[0], aim[1], aim[2]);
        }
    }
    setupArrowOriginal(ram, ctx, runtime);
}

void sendAttack(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto target = GPR_U32(ctx, 5);
    const auto attacker = GPR_U32(ctx, 4);
    const auto caller = GPR_U32(ctx, 31);
    const auto arena = quadratus(ram);
    if (arena.phase == Phase::Engaged && target && arena.actor == target) {
        const bool sword = caller == kSwordRayReturn && origin(ram, attacker);
        const bool arrow = caller == 0x0136BB64u || caller == 0x0136BBD4u ||
            caller == 0x0136BC08u || caller == 0x0136BD00u;
        if (sword || arrow) {
            const auto fighter = sword ? quadratusFighter(ram, attacker) : QuadratusFighter{};
            std::fprintf(stderr, "[lan:quadratus-attack] event=%s_collision generation=%u "
                "source=%08x boss=%08x parent=%08x kind=%u\n",
                sword ? "sword" : "arrow", arena.generation, attacker, target, fighter.parent, GPR_U32(ctx, 7));
        }
    }
    sendAttackOriginal(ram, ctx, runtime);
}

void getWeapon(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto actor = read(ram, kCurrentSubthread);
    const auto caller = GPR_U32(ctx, 31);
    getWeaponOriginal(ram, ctx, runtime);
    if (caller == kInitialWeaponReturn && ctx->pc == caller && origin(ram, actor)) {
        const auto fighter = quadratusFighter(ram, actor);
        if (fighter.work)
            std::fprintf(stderr, "[lan:quadratus-attack] event=starting_weapon actor=%08x work=%08x equipped=%d requested=%d\n",
                actor, fighter.work, fighter.equipped, fighter.requestedWeapon);
    }
}

} // namespace

QuadratusFighter quadratusFighter(const std::uint8_t* ram, std::uint32_t actor)
{
    if (!ram || !inRam(actor, 0x1224u) || ram[actor + 8] != 9 ||
        (ram[actor + 0xAu] & 1u) || read<std::uint16_t>(ram, actor + 0x400u) != 2)
        return {};
    const auto work = read(ram, actor + 0x1220u);
    if (!inRam(work, 0x1C90u))
        return {};

    // LayoutClass + 0xC0 is the parent GeometryPointer for a character.
    // GetGeometryPointerObject returns its first word for these native types.
    const auto geometry = actor + 0xE0u;
    const auto kind = read(ram, geometry + 0x30u);
    std::uint32_t parent = 0;
    if (read(ram, actor + 0x144u) && kind >= 1 && kind <= 10 && kind != 6 && kind != 7)
        parent = read(ram, geometry);

    return {actor, work, read<std::int32_t>(ram, work + 0x70u),
        read<std::int32_t>(ram, work + 0x7Cu), inRam(parent, 0xCu) ? parent : 0,
        read(ram, work + 0x190u) != 0};
}

bool installQuadratusAttack(PS2Runtime& runtime)
{
    if (setupArrowOriginal)
        return true;
    if (!runtime.hasFunction(kSetupArrow) || !runtime.hasFunction(kSendAttack) || !runtime.hasFunction(kGetWeapon))
        return false;
    setupArrowOriginal = runtime.lookupFunction(kSetupArrow);
    sendAttackOriginal = runtime.lookupFunction(kSendAttack);
    getWeaponOriginal = runtime.lookupFunction(kGetWeapon);
    return runtime.registerFunction(kSetupArrow, setupArrow) &&
        runtime.registerFunction(kSendAttack, sendAttack) && runtime.registerFunction(kGetWeapon, getWeapon);
}

} // namespace sotc::lan::qa
