#include "quadratus.h"
#include "wander.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "../../../game/overrides/sotc_achievements.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace sotc::lan::qa {
namespace {

using sotc_achievements::readWord;
using sotc_achievements::validRamRange;
constexpr auto& layout = sotc_achievements::usa;

constexpr std::uint32_t kSavedBossIndex = 0x011DF840u;
constexpr std::uint32_t kActiveBossIndex = 0x01465AD0u;
constexpr std::uint32_t kActiveBossRecord = 0x01465AD4u;
constexpr std::uint32_t kBossGroup = 0x01465908u;
constexpr std::uint32_t kGroupNodes = 0x0021B900u;
constexpr std::uint32_t kCurrentSubthread = 0x001E1550u;
constexpr std::uint32_t kControlTarget = 0x01465EA4u;
constexpr std::uint32_t kDemoBarVisibility = 0x01465A68u;
constexpr std::uint32_t kSystemPause = 0x014657FCu;
constexpr std::uint32_t kPauseDisabledCount = 0x01465BC4u;
constexpr std::uint32_t kPlayerControlFlags = 0x01465D30u;
constexpr std::uint32_t kBattleControlEnabled = 0x01465E48u;

constexpr std::uint32_t kEntryStride = 0xECu;
constexpr std::uint32_t kMaxBossHp = 0x40u;
constexpr std::uint32_t kBossHp = 0x44u;
constexpr std::uint32_t kCharacterDamage = 0x290u;
constexpr std::uint32_t kGeometrySize = 0x40u;

constexpr std::uint32_t kInitBossWork = 0x01376840u;
constexpr std::uint32_t kBossPreProcess = 0x01377700u;
constexpr std::uint32_t kCheckDamageLetter = 0x01166C98u;
constexpr std::uint32_t kApplyWeakPointDamage = 0x01377480u;
constexpr std::uint32_t kWeakPointDamageReturn = 0x01377910u;

struct DamageLetter {
    std::uint32_t attacker = 0;
    std::uint32_t attackValue = 0;
    std::array<std::uint8_t, kGeometrySize> geometry{};
};

struct EncounterObservation {
    QuadratusSample sample;
    std::uint32_t work = 0;
    bool nativeZeroHp = false;
    DamageLetter letter;
};

EncounterObservation encounter;
std::uint32_t nextGeneration = 0;
Role processRole = Role::Off;
PS2Runtime::RecompiledFunction initBossWorkOriginal = nullptr;
PS2Runtime::RecompiledFunction bossPreProcessOriginal = nullptr;
PS2Runtime::RecompiledFunction checkDamageLetterOriginal = nullptr;
PS2Runtime::RecompiledFunction applyWeakPointDamageOriginal = nullptr;
PS2Runtime::RecompiledFunction setDeadBossOriginal = nullptr;

template <typename T>
T read(const std::uint8_t* ram, std::uint32_t address)
{
    T value;
    std::memcpy(&value, ram + address, sizeof(value));
    return value;
}

const char* processLabel()
{
    return processRole == Role::Host ? "host" : "guest";
}

std::uint32_t selectedRecord(const std::uint8_t* ram)
{
    // _gameWorkChk(8) drives the active record cache. Check both so a pending
    // stage change cannot report a previous record as the current encounter.
    if (!sotc_achievements::campaignMode(layout, ram) ||
        readWord(ram, kSavedBossIndex) != 1 || readWord(ram, kActiveBossIndex) != 1)
        return 0;

    const auto hi = readWord(ram, layout.bossSheetHi);
    const auto lo = readWord(ram, layout.bossSheetLo);
    if ((hi >> 16) != 0x3C04u || (lo >> 16) != 0x2484u)
        return 0;
    const auto sheet = (hi & 0xFFFFu) * 0x10000u + static_cast<std::int16_t>(lo & 0xFFFFu);
    constexpr std::uint32_t bossCount = 16;
    if (!validRamRange(sheet, 0x14u) || readWord(ram, sheet + 0xCu) != bossCount)
        return 0;

    const auto first = readWord(ram, sheet + 0x10u);
    const auto entry = readWord(ram, kActiveBossRecord);
    return validRamRange(first, bossCount * kEntryStride) && entry == first + kEntryStride ? entry : 0;
}

bool gameFlag(const std::uint8_t* ram, std::uint32_t index)
{
    // Flag storage ends at the game work array.
    return index < 0x280u && (ram[layout.gameFlags + index / 8] & (1u << (index % 8))) != 0;
}

bool alive(const std::uint8_t* ram, std::uint32_t record)
{
    if (!record)
        return false;
    const auto flag = readWord(ram, record + 0x18u);
    return flag >= 0x28u && flag <= 0x37u && gameFlag(ram, flag);
}

bool booted(const std::uint8_t* ram, std::uint32_t record)
{
    // bossStatBootChk follows record + 0xE8 to gStatGetGObjAdrs, then reads
    // the boot flag selected by record + 0x1C.
    const auto stage = readWord(ram, record + 0xE8u);
    return validRamRange(stage, 0x10u) && readWord(ram, stage + 0xCu) != 0 &&
        gameFlag(ram, readWord(ram, record + 0x1Cu));
}

std::uint32_t bossActor(const std::uint8_t* ram)
{
    auto index = read<std::uint16_t>(ram, kBossGroup);
    // The native group iterator skips deletion-marked nodes and objects. Bound
    // the read-only traversal so corrupt links cannot stall the EE thread.
    for (unsigned visited = 0; index && visited < 128; ++visited) {
        const auto node = kGroupNodes + 24u * index;
        const auto actor = readWord(ram, node);
        if (!ram[node + 0xCu] && validRamRange(actor, 0x1224u) &&
            !(read<std::uint16_t>(ram, actor + 0xAu) & 1u))
            return ram[actor + 8u] == 9 ? actor : 0;
        index = read<std::uint16_t>(ram, node + 0xEu);
    }
    return 0;
}

std::uint32_t bossWork(const std::uint8_t* ram, std::uint32_t actor)
{
    // GetSCRCharaAIWorkPtr follows the per-actor work allocated by the script.
    const auto slot = readWord(ram, actor + 0x1220u);
    return validRamRange(slot, 4u) ? readWord(ram, slot) : 0;
}

bool readHp(const std::uint8_t* ram, std::uint32_t work, float& hp, float& maximum)
{
    if (!validRamRange(work, 0xF0u))
        return false;
    hp = read<float>(ram, work + kBossHp);
    maximum = read<float>(ram, work + kMaxBossHp);
    return std::isfinite(hp) && std::isfinite(maximum) && maximum > 0 && hp >= 0 && hp <= maximum;
}

bool playerControl(const std::uint8_t* ram)
{
    const auto wander = firstWander(ram);
    // Match st_gameflow's pause eligibility and st_controltarget's local actor.
    return wander && wander == readWord(ram, kControlTarget) &&
        readWord(ram, wander + 0x9DCu) == 1 &&
        1.0f - read<float>(ram, kDemoBarVisibility) == 1.0f &&
        !readWord(ram, kSystemPause) && !readWord(ram, kPauseDisabledCount) &&
        !(readWord(ram, kPlayerControlFlags) & 1u) && readWord(ram, kBattleControlEnabled);
}

void initBossWork(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto actor = GPR_U32(ctx, 5);
    if (actor && actor == bossActor(ram) && alive(ram, selectedRecord(ram)))
        resetQuadratus();
    initBossWorkOriginal(ram, ctx, runtime);
}

void bossPreProcess(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto record = selectedRecord(ram);
    const auto work = GPR_U32(ctx, 4);
    const auto actor = readWord(ram, kCurrentSubthread);
    float hp = 0;
    float maximum = 0;
    const bool matches = alive(ram, record) && actor && actor == bossActor(ram) &&
        work == bossWork(ram, actor) && readHp(ram, work, hp, maximum);
    if (matches && (encounter.sample.actor != actor || encounter.work != work || encounter.sample.record != record)) {
        resetQuadratus();
        encounter.sample = {actor, record, ++nextGeneration, hp, maximum, Phase::Approach};
        encounter.work = work;
    }
    if (matches && hp > 0 && booted(ram, record) && playerControl(ram) && encounter.sample.phase == Phase::Approach) {
        encounter.sample.phase = Phase::Engaged;
        std::fprintf(stderr, "[lan:quadratus] role=%s event=engaged generation=%u boss=%08x hp=%.9g max_hp=%.9g\n",
            processLabel(), encounter.sample.generation, actor, hp, maximum);
    }

    bossPreProcessOriginal(ram, ctx, runtime);
    if (matches)
        encounter.letter = {};
}

void checkDamageLetter(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto target = GPR_U32(ctx, 4);
    if (!target || target != encounter.sample.actor || encounter.sample.phase != Phase::Engaged) {
        checkDamageLetterOriginal(ram, ctx, runtime);
        return;
    }
    const auto payload = GPR_U32(ctx, 5);
    const auto sample = quadratus(ram);

    DamageLetter delivered;
    if (sample.actor == target && validRamRange(payload, 0x20u + kGeometrySize) && readWord(ram, payload) == 1) {
        // CheckDamageLetter's direct-attack payload identifies the sender. The
        // target's ordinary damage class keeps the geometry and power only.
        delivered.attacker = readWord(ram, payload + 0x10u);
        delivered.attackValue = readWord(ram, payload + 0x14u);
        std::memcpy(delivered.geometry.data(), ram + payload + 0x20u, delivered.geometry.size());
    }

    checkDamageLetterOriginal(ram, ctx, runtime);
    if (sample.actor != target || sample.generation != encounter.sample.generation)
        return;
    // A later dispatch supersedes the prior attribution, including mail
    // without a verifiable player sender.
    encounter.letter = {};
    const auto damage = target + kCharacterDamage;
    if (delivered.attacker && readWord(ram, damage) == 3 &&
        readWord(ram, damage + 0x5Cu) == delivered.attackValue &&
        std::memcmp(ram + damage + 0x10u, delivered.geometry.data(), delivered.geometry.size()) == 0)
        encounter.letter = delivered;
}

unsigned playerNumber(const std::uint8_t* ram, std::uint32_t attacker)
{
    if (!attacker)
        return 0;
    if (attacker == firstWander(ram))
        return processRole == Role::Host ? 1 : 2;
    if (attacker == secondWander(ram))
        return processRole == Role::Host ? 2 : 1;
    return 0;
}

void applyWeakPointDamage(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto sample = quadratus(ram);
    const auto work = GPR_U32(ctx, 5);
    const auto part = GPR_U32(ctx, 6);
    const bool tracked = sample.phase == Phase::Engaged && sample.actor && sample.hp > 0 &&
        GPR_U32(ctx, 4) == sample.actor && work == encounter.work && GPR_U32(ctx, 31) == kWeakPointDamageReturn;
    unsigned player = 0;
    std::uint32_t attacker = 0;
    if (tracked) {
        const auto letter = std::exchange(encounter.letter, {});
        const auto damage = sample.actor + kCharacterDamage;
        if (letter.attacker && readWord(ram, damage) == 3 &&
            readWord(ram, damage + 0x5Cu) == letter.attackValue &&
            std::memcmp(ram + damage + 0x10u, letter.geometry.data(), letter.geometry.size()) == 0) {
            attacker = letter.attacker;
            player = playerNumber(ram, attacker);
        }
    }

    applyWeakPointDamageOriginal(ram, ctx, runtime);
    if (!tracked || ctx->pc != kWeakPointDamageReturn || encounter.sample.generation != sample.generation)
        return;

    float hp = 0;
    float maximum = 0;
    if (!readHp(ram, work, hp, maximum) || maximum != sample.maxHp || hp >= sample.hp)
        return;
    encounter.sample.hp = hp;
    encounter.nativeZeroHp = hp == 0;
    if (player == 1)
        ++encounter.sample.p1Hits;
    if (player == 2)
        ++encounter.sample.p2Hits;
    std::fprintf(stderr, "[lan:quadratus] role=%s event=weak_point_hit generation=%u boss=%08x "
        "player=%u attacker=%08x part=%03x hp_before=%.9g hp_after=%.9g\n",
        processLabel(), sample.generation, sample.actor, player, attacker,
        validRamRange(part, 4u) ? readWord(ram, part) : 0u, sample.hp, hp);
}

void setDeadBoss(std::uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime)
{
    const auto entry = GPR_U32(ctx, 4);
    const auto defeat = sotc_achievements::findDefeat(layout, ram, GPR_U32(ctx, 31), entry);
    auto& sample = encounter.sample;
    const bool tracked = sample.phase == Phase::Engaged && encounter.nativeZeroHp &&
        entry == sample.record && defeat.id == "colossus_02";
    setDeadBossOriginal(ram, ctx, runtime);
    if (!tracked || ctx->pc != layout.bossDeathReturn || (ram[defeat.flagAddress] & defeat.flagMask))
        return;

    sample.phase = Phase::Defeated;
    sample.actor = 0;
    sample.hp = 0;
    encounter.work = 0;
    encounter.letter = {};
    std::fprintf(stderr, "[lan:quadratus] role=%s event=defeated generation=%u p1_hits=%u p2_hits=%u\n",
        processLabel(), sample.generation, sample.p1Hits, sample.p2Hits);
    if (processRole == Role::Host && sample.p1Hits && sample.p2Hits)
        std::fprintf(stderr, "[lan:quadratus] role=host event=both_players_damaged_defeated_boss generation=%u\n",
            sample.generation);
}

} // namespace

QuadratusSample quadratus(const std::uint8_t* ram)
{
    if (!ram || processRole == Role::Off)
        return {};

    auto sample = encounter.sample;
    if (sample.phase == Phase::Defeated)
        return sample;

    const auto record = selectedRecord(ram);
    if (!alive(ram, record))
        return {};
    if (!sample.actor || record != sample.record || sample.actor != bossActor(ram) ||
        encounter.work != bossWork(ram, sample.actor) || !readHp(ram, encounter.work, sample.hp, sample.maxHp))
        return {.record = record, .phase = Phase::Approach};

    sample.playable = sample.phase == Phase::Engaged && sample.hp > 0 &&
        booted(ram, record) && playerControl(ram);
    return sample;
}

void resetQuadratus()
{
    encounter = {};
}

bool installQuadratus(PS2Runtime& runtime, Role role)
{
    if (role == Role::Off)
        return false;
    if (processRole != Role::Off)
        return processRole == role;

    using Function = PS2Runtime::RecompiledFunction;
    const struct {
        std::uint32_t address;
        Function hook;
        Function& original;
    } hooks[] = {
        {kInitBossWork, initBossWork, initBossWorkOriginal},
        {kBossPreProcess, bossPreProcess, bossPreProcessOriginal},
        {kCheckDamageLetter, checkDamageLetter, checkDamageLetterOriginal},
        {kApplyWeakPointDamage, applyWeakPointDamage, applyWeakPointDamageOriginal},
        {layout.setDeadBoss, setDeadBoss, setDeadBossOriginal},
    };
    for (const auto& hook : hooks) {
        if (!runtime.hasFunction(hook.address))
            return false;
        hook.original = runtime.lookupFunction(hook.address);
    }
    for (const auto& hook : hooks)
        runtime.registerFunction(hook.address, hook.hook);

    processRole = role;
    setWanderEncounter(quadratus);
    return true;
}

} // namespace sotc::lan::qa
