// SCUS-97472 native actor experiment. This file is linked only by the private QA build.
#include "wander.h"
#include "quadratus.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace sotc::lan::qa {
namespace {
using Fn = PS2Runtime::RecompiledFunction;
constexpr uint32_t Load = 0x01354b78, Wake = 0x001c9a40;
constexpr uint32_t Ai = 0x010cbf78, Play = 0x010cbf08;
constexpr uint32_t Pad = 0x0118d680, Group = 0x01465900;
constexpr uint32_t Stats[] = {0x011e3ee4, 0x011e3ee0, 0x01465e44};
constexpr uint32_t Geometry = 0x01341448, FirstObject = 0x0137c348;
constexpr uint32_t RequestDelete = 0x001c7548;
Fn load, wake, ai, play, firstObject, removeActor;
bool enabled;
WanderCamera cameraForBot;
WanderEncounter encounterForBot;
struct Pair {
    uint32_t host, bot, controls, wakes, previous, closeTicks, battleTicks, generation;
    std::array<uint8_t, 0x58> pad;
    std::array<uint32_t, 3> stats;
    bool initialized, placed;
} actors{};

template <typename T = uint32_t> T get(const uint8_t* ram, uint32_t p) {
    T value;
    std::memcpy(&value, ram + p, sizeof(value));
    return value;
}
template <typename T> void put(uint8_t* ram, uint32_t p, T value) {
    std::memcpy(ram + p, &value, sizeof(value));
}
bool valid(uint32_t p, uint32_t size) { return p >= 0x100000 && !(p & 3) && p <= PS2_RAM_SIZE - size; }
bool wander(const uint8_t* ram, uint32_t p) {
    return ram && valid(p, 0x1230) && ram[p + 8] == 9 && !(ram[p + 10] & 1) &&
           get<uint16_t>(ram, p + 0x400) == 2;
}
// Walk only the player group. An address by itself can be reused after a scene unload.
uint32_t member(const uint8_t* ram, uint32_t wanted = 0) {
    if (!ram) return 0;
    uint16_t i = get<uint16_t>(ram, Group);
    for (int n = 0; i && n < 32; ++n) {
        const uint32_t node = 0x21b900 + i * 24u;
        const uint32_t p = get(ram, node);
        if (!ram[node + 12] && (!wanted || p == wanted) && wander(ram, p)) return p;
        i = get<uint16_t>(ram, node + 14);
    }
    return 0;
}
void report(const uint8_t* ram, const char* event) {
    const auto a = actors.host, b = actors.bot;
    if (!wander(ram, a) || !wander(ram, b)) return;
    std::fprintf(stderr,
                 "[lan-wander] %s tick=%u wakes=%u first=%08x anchor=%08x "
                 "p1=%08x xyz=%.3f,%.3f,%.3f p2=%08x xyz=%.3f,%.3f,%.3f "
                 "sp=%08x/%08x part=%08x/%08x work=%08x/%08x matrices=%08x/%08x "
                 "raw=%08x/%08x effective=%08x/%08x boss=%d control=%u/%u ground=%08x/%08x\n",
                 event, actors.controls, actors.wakes, member(ram), get(ram, 0x1465ea4), a,
                 get<float>(ram, a + 0xa0), get<float>(ram, a + 0xa4), get<float>(ram, a + 0xa8), b,
                 get<float>(ram, b + 0xa0), get<float>(ram, b + 0xa4), get<float>(ram, b + 0xa8),
                 get(ram, a + 0x30), get(ram, b + 0x30), get(ram, a + 0x121c), get(ram, b + 0x121c),
                 get(ram, a + 0x1220), get(ram, b + 0x1220), get(ram, a + 0x1e8), get(ram, b + 0x1e8),
                 get(ram, a + 0x7f0), get(ram, b + 0x7f0), get(ram, a + 0x870), get(ram, b + 0x870),
                 get<int32_t>(ram, 0x1465ad0), get(ram, a + 0x9dc), get(ram, b + 0x9dc), get(ram, a + 0x150),
                 get(ram, b + 0x150));
}
void reportControl(const uint8_t* ram, uint32_t actor, unsigned player) {
    if (!wander(ram, actor)) return;
    const auto mode = get(ram, actor + 0x7e0);
    const auto name = valid(mode, 12) ? get(ram, mode + 8) : 0;
    const auto work = get(ram, actor + 0x1220);
    const auto active = valid(work, 0x80) ? get(ram, work + 0x70) : 0;
    std::fprintf(stderr,
                 "[lan-wander] state p=%u tick=%u mode=%.40s resume=%08x active=%u "
                 "copy=%u filter=%08x pause=%08x demo=%08x raw=%.3f,%.3f effective=%.3f,%.3f jump=%u/%u\n",
                 player, actors.controls,
                 name >= 0x100000 && name <= PS2_RAM_SIZE - 40 ? reinterpret_cast<const char*>(ram + name)
                                                               : "unknown",
                 get(ram, actor + 0x24), active, unsigned(ram[actor + 0xa54]), get(ram, actor + 0xa5c),
                 get(ram, 0x14657fc), get(ram, 0x1465d30), get<float>(ram, actor + 0x7f0),
                 get<float>(ram, actor + 0x7f8), get<float>(ram, actor + 0x870),
                 get<float>(ram, actor + 0x878), get(ram, actor + 0x814), get(ram, actor + 0x894));
}
void stageLoad(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    const auto ra = GPR_U32(c, 31), params = GPR_U32(c, 5);
    // initstage -> initlayout uses sp+40 for parameters and sp+d0 for vectors.
    // The other loader has a contiguous parameter block followed by the vectors.
    // A recursive load inherits the parent recipe before the cache write at 01354ce8.
    const bool inner = ra == 0x1354ce0;
    const bool layout =
        ra == 0x13604b8 || (inner && valid(params, 0xc0) && get(ram, params + 4) == params + 0x90);
    const uint32_t offset = layout ? 0x90 : 0x40;
    if ((!layout && !inner && ra != 0x1355c3c && ra != 0x1355e44) || !valid(params, offset + 0x30) ||
        get(ram, params + 4) != params + offset || get(ram, params + 8) != params + offset + 0x10 ||
        get(ram, params + 12) != params + offset + 0x20)
        return load(ram, c, rt);
    const R5900Context entry = *c;
    const auto size = offset + 0x30;
    std::array<uint8_t, 0xc0> recipe;
    std::memcpy(recipe.data(), ram + params, size);
    load(ram, c, rt);
    const auto p = GPR_U32(c, 2);
    if (c->pc != ra || !wander(ram, p)) return;
    if (actors.host == p && (secondWander(ram) || !enabled)) return;
    if (member(ram) != p) {
        std::fprintf(stderr, "[lan-wander] skipped non-primary actor=%08x group-first=%08x\n", p,
                     member(ram));
        return;
    }
    actors = {};
    actors.host = p;
    std::fprintf(stderr, "[lan-wander] load ra=%08x ref=%08x params=%08x p1=%08x boss=%u attract=%u\n", ra,
                 GPR_U32(&entry, 4), params, p, get(ram, 0x1465ad0), get(ram, 0x1465e38));
    if (!enabled || get(ram, 0x1465e38)) return;
    // The first title tableau has no streaming anchor or active encounter. It
    // discards its player before the opening and must never own a co-op actor.
    if (!get(ram, 0x1465ea4) && get(ram, 0x1465ad0) == 0xffffffffu) return;

    // Re-enter the native constructor before the caller releases its vectors. Never copy an
    // actor, borrow its coroutine, or overwrite the stage record's original return value.
    const R5900Context result = *c;
    std::array<uint8_t, 0xc0> after;
    std::memcpy(after.data(), ram + params, size);
    std::memcpy(ram + params, recipe.data(), size);
    put(ram, params + offset, get<float>(ram, params + offset) + 2.f);
    *c = entry;
    load(ram, c, rt);
    const auto other = GPR_U32(c, 2);
    const bool returned = c->pc == ra && GPR_U32(c, 29) == GPR_U32(&entry, 29);
    std::memcpy(ram + params, after.data(), size);
    *c = result;
    if (!returned || other == p || !member(ram, other) || !other) {
        std::fprintf(stderr, "[lan-wander] rejected second=%08x returned=%d\n", other, int(returned));
        return;
    }
    actors.bot = other;
    report(ram, "spawn");
}

struct Command {
    uint8_t x = 128, y = 128;
    uint32_t held = 0;
};

Command command(const uint8_t* ram, uint32_t camera) {
    // Standalone actor QA keeps its reproducible left/right input check.
    if (!encounterForBot) {
        const auto t = actors.controls % 300;
        Command diagnostic;
        diagnostic.x = t >= 30 && t < 70 ? 230 : t >= 165 && t < 205 ? 26 : 128;
        diagnostic.y = t >= 80 && t < 120 ? 28 : t >= 220 && t < 260 ? 228 : 128;
        return diagnostic;
    }
    const auto fight = encounterForBot(ram);
    if (fight.phase != Phase::Engaged || !fight.playable || !(fight.hp > 0) || !valid(fight.actor, 0xb0) ||
        !valid(camera, 0x200))
        return {};
    if (actors.generation != fight.generation) {
        actors.generation = fight.generation;
        actors.closeTicks = actors.battleTicks = 0;
    }

    const float dx = get<float>(ram, fight.actor + 0xa0) - get<float>(ram, actors.bot + 0xa0);
    const float dz = get<float>(ram, fight.actor + 0xa8) - get<float>(ram, actors.bot + 0xa8);
    const float range = std::hypot(dx, dz);
    // manager_sub_010CABA0 uses this same camera layout matrix. Columns
    // zero and two are screen right and backward on a horizontal surface.
    const auto matrix = get(ram, camera + 0x178);
    if (!valid(matrix, 0x40) || !std::isfinite(range)) return {};
    const float rx = get<float>(ram, matrix), rz = get<float>(ram, matrix + 8);
    const float bx = get<float>(ram, matrix + 32), bz = get<float>(ram, matrix + 40);
    const float rn = std::hypot(rx, rz), bn = std::hypot(bx, bz);
    if (!(rn > 0.05f && bn > 0.05f && rn < 1.1f && bn < 1.1f)) return {};
    Command drive;
    if (range > 0.25f) {
        drive.x = static_cast<uint8_t>(128 + std::lround(122.f * (dx * rx + dz * rz) / (range * rn)));
        drive.y = static_cast<uint8_t>(128 + std::lround(122.f * (dx * bx + dz * bz) / (range * bn)));
    }
    // Re-approach, leap, grip and tap Square twice. The guest resolves all
    // attachment, charge, collision and damage checks through the normal pad.
    if (range <= 13.f) {
        const auto t = actors.closeTicks++ % 150;
        if (t >= 8 && t < 15) drive.held |= 0x10u;
        if (t >= 10 && t < 133) drive.held |= 0x08u;
        if ((t >= 49 && t < 55) || (t >= 94 && t < 100)) drive.held |= 0x80u;
    } else
        actors.closeTicks = 0;
    if (++actors.battleTicks % 30 == 1 || drive.held != actors.previous)
        std::fprintf(stderr,
                     "[lan-wander] pursue generation=%u boss=%08x camera=%08x range=%.2f stick=%u,%u "
                     "held=%02x hp=%.2f\n",
                     fight.generation, fight.actor, camera, range, unsigned(drive.x), unsigned(drive.y),
                     drive.held, fight.hp);
    return drive;
}
struct ScopedPad {
    uint8_t* ram;
    std::array<uint8_t, 0x58> saved;
    explicit ScopedPad(uint8_t* r, uint32_t camera = 0) : ram(r) {
        std::memcpy(saved.data(), ram + Pad, saved.size());
        if (!camera && actors.controls) {
            std::memcpy(ram + Pad, actors.pad.data(), actors.pad.size());
            return;
        }
        const auto drive = command(ram, camera);
        const auto held = drive.held;
        const uint32_t pressed = held & ~actors.previous;
        put(ram, Pad, held);
        put(ram, Pad + 4, actors.previous);
        put(ram, Pad + 8, pressed);
        put(ram, Pad + 12, actors.previous & ~held);
        put(ram, Pad + 16, pressed);
        ram[Pad + 0x54] = drive.x;
        ram[Pad + 0x55] = drive.y;
        ram[Pad + 0x56] = ram[Pad + 0x57] = 128;
    }
    ~ScopedPad() { std::memcpy(ram + Pad, saved.data(), saved.size()); }
};
// The original intro moves only the first member from the layout origin.
// Wait through scripted shots. Issue one native placement once P1 has control.
void joinEncounter(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    const auto a = actors.host, b = actors.bot;
    if (actors.placed || !actors.initialized || get(ram, 0x1465ad0) != 1 || get(ram, 0x1465ea4) != a ||
        get(ram, a + 0x9dc) != 1 || !get(ram, b + 0x1220) || !rt->hasFunction(Geometry))
        return;
    const float x = get<float>(ram, a + 0xa0), y = get<float>(ram, a + 0xa4), z = get<float>(ram, a + 0xa8);
    const float dx = x - get<float>(ram, b + 0xa0), dz = z - get<float>(ram, b + 0xa8);
    if (!std::isfinite(x + y + z) || dx * dx + dz * dz < 10000.f) return;
    const auto sp = GPR_U32(c, 29);
    if ((sp & 15) || !valid(sp - 0x1000, 0x1000)) return;
    const auto frame = sp - 0x20;
    const std::array<float, 4> pos{x + 2.f, y + 0.35f, z, 1.f};
    std::memcpy(ram + frame, ram + a + 0x90, 16);
    std::memcpy(ram + frame + 16, pos.data(), 16);
    R5900Context local = *c;
    SET_GPR_U32(&local, 29, frame);
    SET_GPR_U32(&local, 4, b);
    SET_GPR_U32(&local, 5, frame);
    SET_GPR_U32(&local, 6, frame + 16);
    for (int i = 7; i <= 11; ++i)
        SET_GPR_U32(&local, i, 0);
    local.pc = Geometry;
    actors.placed = true;
    rt->lookupFunction(Geometry)(ram, &local, rt);
    report(ram, local.pc == GPR_U32(c, 31) ? "join" : "join-suspended");
}

// SCRPlayerGetWeapon normally equips the first member of the player group.
// Resolve only that call for the currently running second Wander.
void equipmentOwner(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    const auto ra = GPR_U32(c, 31);
    const bool bot = actors.bot && GPR_U32(c, 4) == Group && (ra == 0x13b4b4c || ra == 0x13b4c00) &&
                     get(ram, 0x1e1550) == actors.bot && secondWander(ram);
    firstObject(ram, c, rt);
    if (bot && c->pc == ra && GPR_U32(c, 2) == actors.host) SET_GPR_U32(c, 2, actors.bot);
}
void retire(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    const auto p = GPR_U32(c, 4);
    if (actors.bot && p == actors.host) {
        const auto bot = member(ram, actors.bot);
        actors = {};
        if (bot) {
            R5900Context local = *c;
            SET_GPR_U32(&local, 4, bot);
            removeActor(ram, &local, rt);
            std::fprintf(stderr, "[lan-wander] retire p1=%08x p2=%08x\n", p, bot);
        }
    } else if (actors.bot && p == actors.bot) {
        actors.bot = 0;
    }
    removeActor(ram, c, rt);
}
void update(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    if (!actors.bot || GPR_U32(c, 4) != actors.bot || !secondWander(ram)) return wake(ram, c, rt);
    joinEncounter(ram, c, rt);
    ScopedPad pad(ram);
    std::array<uint32_t, 3> host;
    for (unsigned i = 0; i < host.size(); ++i) {
        host[i] = get(ram, Stats[i]);
        if (actors.initialized) put(ram, Stats[i], actors.stats[i]);
    }
    wake(ram, c, rt);
    for (unsigned i = 0; i < host.size(); ++i) {
        actors.stats[i] = get(ram, Stats[i]);
        put(ram, Stats[i], host[i]);
    }
    actors.initialized = true;
    if (++actors.wakes == 1 || actors.wakes % 120 == 0) {
        report(ram, "wake");
        if (actors.placed) {
            reportControl(ram, actors.host, 1);
            reportControl(ram, actors.bot, 2);
        }
    }
}
void control(uint8_t* ram, R5900Context* c, PS2Runtime* rt) {
    const bool fromAi = c->pc == Ai;
    if (!actors.bot || GPR_U32(c, 4) != actors.bot || !secondWander(ram) ||
        (fromAi && GPR_U32(c, 31) != 0x1367b40))
        return (fromAi ? ai : play)(ram, c, rt);
    // st_controltarget passes the same camera in a1. Mirror DebugControl's tail call.
    if (fromAi) {
        SET_GPR_U32(c, 6, 0x1465964);
        c->f[12] = c->f[13];
        c->pc = Play;
        put(ram, actors.bot + 0x9dc, 1u);
    }
    if (cameraForBot) {
        const auto camera = cameraForBot(ram);
        if (valid(camera, 0x100)) SET_GPR_U32(c, 5, camera);
    }
    ScopedPad pad(ram, GPR_U32(c, 5));
    std::memcpy(actors.pad.data(), ram + Pad, actors.pad.size());
    actors.previous = get(ram, Pad);
    play(ram, c, rt);
    if (++actors.controls % 30 == 1) report(ram, "pad");
}
} // namespace

void setWanderEncounter(WanderEncounter encounter) { encounterForBot = encounter; }
void setWanderCamera(WanderCamera camera) { cameraForBot = camera; }
uint32_t firstWander(const uint8_t* ram) { return actors.host ? member(ram, actors.host) : member(ram); }
uint32_t secondWander(const uint8_t* ram) {
    return actors.bot && firstWander(ram) ? member(ram, actors.bot) : 0;
}
bool installWander(PS2Runtime& runtime) {
    const char* mode = std::getenv("SOTC_LAN_WANDER");
    if (!mode || (std::strcmp(mode, "1") && std::strcmp(mode, "trace"))) return false;
    if (!runtime.hasFunction(Load) || !runtime.hasFunction(Wake) || !runtime.hasFunction(Ai) ||
        !runtime.hasFunction(Play))
        return false;
    if (runtime.lookupFunction(Load) == stageLoad) return true;
    load = runtime.lookupFunction(Load);
    wake = runtime.lookupFunction(Wake);
    ai = runtime.lookupFunction(Ai);
    play = runtime.lookupFunction(Play);
    actors = {};
    enabled = !std::strcmp(mode, "1");
    if (enabled && runtime.hasFunction(RequestDelete)) {
        removeActor = runtime.lookupFunction(RequestDelete);
        if (removeActor != retire) runtime.registerFunction(RequestDelete, retire);
    }
    if (enabled && runtime.hasFunction(FirstObject)) {
        firstObject = runtime.lookupFunction(FirstObject);
        if (firstObject != equipmentOwner) runtime.registerFunction(FirstObject, equipmentOwner);
    }
    std::fprintf(stderr, "[lan-wander] mode=%s\n", mode);
    return runtime.registerFunction(Load, stageLoad) &&
           (!enabled || (runtime.registerFunction(Wake, update) && runtime.registerFunction(Ai, control) &&
                         runtime.registerFunction(Play, control)));
}
} // namespace sotc::lan::qa
