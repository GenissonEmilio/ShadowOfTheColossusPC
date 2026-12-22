#pragma once
// LAN co-op, SCUS-97472 only: a second Wander on the host's game for the
// guest's controller (pad port 2, see runtime/coop.h).
//
// The second Wander comes from the game's own constructor. When the stage
// loader builds the first Wander, its recipe (loadObj's arguments and
// parameter block) is kept; once that Wander has control outside the title,
// loadObj runs once more with it, two units to the side. (Building it inside
// the loader, as PR #101's experiment did, stalled some save loads, and a save
// loaded over the title's Wander does not run the loader at all.) Life, grip,
// oxygen and the sword's charge are globals of "the player", so they are
// swapped around the second Wander's sub-thread slice and its control, where
// its script, attacks, damage handler and HUD-free logic run. Its control
// goes through CharaCtrlPlayableControl with the guest's pad in place of the
// first pad, and it uses the host's camera (one shared picture).
//
// The second Wander cannot die: its life stops at a small floor, so a fall
// or a colossus knocks it down without starting the game over. The first
// Wander dies as in the original game.
//
// The Wander's body is an alias layout object of the stage, posed with the
// first Wander's bone palette; the guest Wander draws it again with its own
// (modelDisp below).
//
// SOTC_COOP_WANDER=0 turns it off; =1 adds it even without a guest (tests).
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#if !defined(PLATFORM_VITA)
#include "runtime/coop.h"
#include "runtime/state_manager.h"
#include "runtime/native_renderer.h"
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace sotc_coop_wander
{
#if !defined(PLATFORM_VITA)
    using Fn = PS2Runtime::RecompiledFunction;

    constexpr uint32_t kLoadObj = 0x01354B78u;       // stage object constructor
    constexpr uint32_t kWake = 0x001C9A40u;          // isysWakeupSubThread (a0 = object)
    constexpr uint32_t kAiControl = 0x010CBF78u;     // CharaCtrlAIControl
    constexpr uint32_t kPlayControl = 0x010CBF08u;   // CharaCtrlPlayableControl
    constexpr uint32_t kFirstObject = 0x0137C348u;   // first member of an object group
    constexpr uint32_t kRequestDelete = 0x001C7548u; // isysRequestDeleteObj
    constexpr uint32_t kPlace = 0x01341448u;         // sets an actor's rotation and position
    constexpr uint32_t kAddPlayerHp = 0x013582D8u, kSetPlayerHp = 0x01358258u;
    constexpr uint32_t kRiddenHorseInput = 0x01394F18u; // the ridden horse reads its rider's pad (a0 = horse)

    constexpr uint32_t kPad = 0x0118D680u; // padManagerData[0]: +0 held, +4 previous,
                                           // +8 pressed, +C released, +10 repeat, +54 LX LY RX RY
    constexpr uint32_t kPlayerGroup = 0x01465900u;
    constexpr uint32_t kHorseGroup = 0x01465904u;
    constexpr uint32_t kGroupFirst = 0x001C7110u; // the first node of an object group (a0), +0 the object
    constexpr uint32_t kControlled = 0x01465EA4u; // SetSeamlessStageControlObject
    constexpr uint32_t kAttract = 0x01465E38u;
    constexpr uint32_t kModelDisp = 0x01097118u;   // modelDisp (a0 instance, a1 matrix)
    constexpr uint32_t kModelClipSkin = 0x01098450u; // modelClipSkin (a0 instance, a1 matrix)
    constexpr uint32_t kModelClipSolid = 0x01098840u; // modelClipSolid (the same)
    constexpr uint32_t kUpdateCamera = 0x01162E30u; // update_camera_obj (a0 camera, eye at +0x1E0)
    constexpr uint32_t kCameraObject = 0x01073660u; // the game camera (eye +0x1E0, forward +0x1F0, up +0x200)
    constexpr uint32_t kCameraBytes = 0x800u;
    // The parts of the camera object its update derives from the eye and axes
    // (eye copies, axes, view and world matrices).
    constexpr std::array<std::pair<uint32_t, uint32_t>, 3> kCameraViews{{{0x20u, 0x80u}, {0x1E0u, 0x390u}, {0x740u, 0x780u}}};
    // The guest camera's turn per guest frame at full stick (about 2 turns of
    // 180 degrees a second at 30 guest frames a second).
    constexpr float kTurnStep = 0.09f;
    constexpr uint32_t kTitleActive = 0x01466DB4u; // set while titlemenu runs (opening, backdrop, menu)
    constexpr uint32_t kBoss = 0x01465AD0u;
    constexpr uint32_t kCurrentThread = 0x001E1550u;
    constexpr uint32_t kGameFWork = 0x01465B70u; // entries 11 and 12: maximum life and grip
    // life, grip, oxygen and the sword's charge (attack power, which
    // nico_player1's updatePowerWork raises or clears every frame and its
    // attack reads)
    constexpr std::array<uint32_t, 4> kStats{0x011E3EE4u, 0x011E3EE0u, 0x01465E44u, 0x011E3EE8u};
    constexpr float kLifeFloor = 1.0f;
    constexpr float kRegroupDistance = 150.0f; // the guest Wander rejoins the host's beyond this

    struct Hooks
    {
        Fn load, wake, ai, play, firstObject, requestDelete, addHp, setHp, modelDisp, camera, clipSkin, clipSolid, groupFirst,
            riddenInput;
    };
    inline Hooks &hooks()
    {
        static Hooks h{};
        return h;
    }

    struct Actors
    {
        uint32_t host = 0, guest = 0;
        std::array<uint32_t, kStats.size()> stats{};
        bool statsReady = false;
        // The guest's pad as the game keeps it, made once per control tick.
        uint32_t held = 0, previous = 0;
        std::array<uint8_t, 4> sticks{0x80, 0x80, 0x80, 0x80};
        bool inSlice = false;
        bool placed = false;
        bool tried = false; // one build per first Wander
        uint32_t ready = 0; // its slices in control so far
        uint32_t slices = 0;
        // The Wanders' body matrices as modelDisp last drew them (row
        // vectors, translation in the last row): the head follows its body.
        std::array<float, 16> hostBody{}, guestBody{};
        bool hostBodySeen = false, guestBodySeen = false;
        uint32_t headChain = 0; // the host head's chain at its last drawing
        bool guestView = false; // the frame being drawn uses the guest's camera
        std::array<uint32_t, 16> aliases{}; // the host body's alias instances seen drawn
        float viewYaw = 0.0f, viewPitch = 0.0f; // the guest's turn of its camera (right stick)
        // The camera object as each camera's last update left it (its eye,
        // axes and the matrices derived from them, which the controls read).
        std::array<uint8_t, kCameraBytes> hostCamera{}, guestCamera{};
        bool hostCameraReady = false, guestCameraReady = false;
        // The guest's horse, built from the first horse's recipe once the
        // guest Wander stands.
        uint32_t horse = 0;
        bool horseTried = false;
        uint32_t horseReady = 0;
    };
    // How the stage loader built the first Wander.
    struct Recipe
    {
        uint32_t wander = 0;          // the Wander it built
        std::array<uint32_t, 6> args{}; // a0-a3, t0, t1
        uint32_t offset = 0;          // the three vectors' offset in the block
        std::array<uint8_t, 0xC0> block{};
    };
    // The last few, by Wander: a save can be loaded over a Wander built
    // before the latest one (the title's opening builds another).
    inline std::array<Recipe, 4> &recipes()
    {
        static std::array<Recipe, 4> r;
        return r;
    }
    inline const Recipe *recipeOf(uint32_t wander)
    {
        for (const Recipe &r : recipes())
            if (wander && r.wander == wander)
                return &r;
        return nullptr;
    }
    inline void keep(const Recipe &taken)
    {
        auto &all = recipes();
        for (Recipe &r : all)
            if (r.wander == taken.wander)
            {
                r = taken;
                return;
            }
        std::move_backward(all.begin(), all.end() - 1, all.end());
        all[0] = taken;
    }
    // The latest horse the stage loader built, other than the guest's.
    inline Recipe &horseRecipe()
    {
        static Recipe r;
        return r;
    }
    inline Actors &actors()
    {
        static Actors a;
        return a;
    }

    template <typename T = uint32_t>
    T get(const uint8_t *ram, uint32_t address)
    {
        T value;
        std::memcpy(&value, ram + address, sizeof(value));
        return value;
    }
    template <typename T>
    void put(uint8_t *ram, uint32_t address, T value)
    {
        std::memcpy(ram + address, &value, sizeof(value));
    }
    inline bool valid(uint32_t address, uint32_t size)
    {
        return address >= 0x00100000u && !(address & 3u) && address <= PS2_RAM_SIZE - size;
    }
    // A live Wander: character type 9, class 2 (GetCharacterClass, GAMEUTIL_is_player_obj).
    inline bool isWander(const uint8_t *ram, uint32_t p)
    {
        return ram && valid(p, 0x1230u) && ram[p + 8u] == 9u && !(ram[p + 10u] & 1u) &&
               get<uint16_t>(ram, p + 0x400u) == 2u;
    }
    // Agro: the chara kind after the Wander's.
    inline bool isHorse(const uint8_t *ram, uint32_t p)
    {
        return ram && valid(p, 0x1230u) && ram[p + 8u] == 9u && !(ram[p + 10u] & 1u) &&
               get<uint16_t>(ram, p + 0x400u) == 3u;
    }
    // Walk only the player group: an address alone can be reused after a stage unloads.
    inline uint32_t member(const uint8_t *ram, uint32_t wanted = 0)
    {
        uint16_t i = get<uint16_t>(ram, kPlayerGroup);
        for (int n = 0; i && n < 32; ++n)
        {
            const uint32_t node = 0x0021B900u + i * 24u;
            const uint32_t p = get(ram, node);
            if (!ram[node + 12u] && (!wanted || p == wanted) && isWander(ram, p))
                return p;
            i = get<uint16_t>(ram, node + 14u);
        }
        return 0;
    }
    inline uint32_t guestWander(const uint8_t *ram)
    {
        const Actors &a = actors();
        return a.guest && member(ram, a.host) ? member(ram, a.guest) : 0;
    }

    inline int mode()
    {
        static const int value = []
        {
            const char *text = std::getenv("SOTC_COOP_WANDER");
            return text && *text ? std::atoi(text) : -1; // -1: with a guest
        }();
        return value;
    }
    inline bool wanted()
    {
        if (mode() >= 0)
            return mode() == 1;
        return coop::role() == coop::Role::Host && coop::connected();
    }

    // The guest's buttons in the game's order (the first pad byte is the high
    // part, pressed bits set): L2 1, R2 2, L1 4, R1 8 (grab), triangle 10
    // (jump), circle 20, cross 40, square 80 (attack), select 100, L3 200,
    // R3 400, start 800, up 1000, right 2000, down 4000, left 8000.
    inline void readGuestPad(Actors &a)
    {
        const coop::Pad pad = coop::role() == coop::Role::Host ? coop::remotePad() : coop::Pad{};
        const uint16_t raw = static_cast<uint16_t>(((pad.buttons & 0xFFu) << 8) | (pad.buttons >> 8));
        a.previous = a.held;
        // The guest cannot open the host's pause menu or skip its scenes.
        a.held = static_cast<uint16_t>(~raw) & ~0x0900u;
        a.sticks = {pad.lx, pad.ly, pad.rx, pad.ry};
    }

    // The guest's pad in padManagerData[0] while the guest Wander runs.
    struct GuestPad
    {
        uint8_t *ram;
        std::array<uint8_t, 0x58> saved;
        GuestPad(uint8_t *r, const Actors &a) : ram(r)
        {
            std::memcpy(saved.data(), ram + kPad, saved.size());
            put(ram, kPad, a.held);
            put(ram, kPad + 4u, a.previous);
            put(ram, kPad + 8u, a.held & ~a.previous);
            put(ram, kPad + 12u, a.previous & ~a.held);
            put(ram, kPad + 16u, a.held & ~a.previous);
            std::memcpy(ram + kPad + 0x54u, a.sticks.data(), a.sticks.size());
        }
        ~GuestPad() { std::memcpy(ram + kPad, saved.data(), saved.size()); }
    };

    // The guest Wander's life, grip, oxygen and sword charge in the player's
    // globals while it runs (its slice and its control); the host's are put
    // back after.
    struct GuestStats
    {
        uint8_t *ram;
        Actors &a;
        std::array<uint32_t, kStats.size()> host{};
        bool active;
        GuestStats(uint8_t *r, Actors &actors) : ram(r), a(actors), active(!actors.inSlice)
        {
            if (!active)
                return;
            if (!a.statsReady)
                seedStats(ram, a);
            for (size_t i = 0; i < kStats.size(); ++i)
            {
                host[i] = get(ram, kStats[i]);
                put(ram, kStats[i], a.stats[i]);
            }
            a.inSlice = true;
        }
        ~GuestStats()
        {
            if (!active)
                return;
            a.inSlice = false;
            for (size_t i = 0; i < kStats.size(); ++i)
            {
                a.stats[i] = get(ram, kStats[i]);
                put(ram, kStats[i], host[i]);
            }
        }
        static void seedStats(const uint8_t *ram, Actors &a);
    };

    inline void report(const uint8_t *ram, const char *event)
    {
        const Actors &a = actors();
        if (!isWander(ram, a.host) || !isWander(ram, a.guest))
            return;
        std::fprintf(stderr,
                     "[coop-wander] %s slice=%u p1=%08x %.2f,%.2f,%.2f life=%.1f p2=%08x %.2f,%.2f,%.2f life=%.1f "
                     "charge=%.0f/%.0f controlled=%08x boss=%d held=%04x\n",
                     event, a.slices, a.host, get<float>(ram, a.host + 0xA0u), get<float>(ram, a.host + 0xA4u),
                     get<float>(ram, a.host + 0xA8u), get<float>(ram, kStats[0]), a.guest,
                     get<float>(ram, a.guest + 0xA0u), get<float>(ram, a.guest + 0xA4u),
                     get<float>(ram, a.guest + 0xA8u), a.statsReady ? std::bit_cast<float>(a.stats[0]) : -1.0f,
                     get<float>(ram, kStats[3]), a.statsReady ? std::bit_cast<float>(a.stats[3]) : -1.0f,
                     get(ram, kControlled), get<int32_t>(ram, kBoss), a.held);
    }

    // loadObj: keep the recipe of the first Wander of the player group.
    inline void stageLoad(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        const uint32_t ra = GPR_U32(c, 31), params = GPR_U32(c, 5);
        // initstage -> initlayout keeps the parameters at sp+40 and the
        // vectors at sp+d0; the other loader has the vectors right after the
        // parameters. A recursive load inherits its parent's recipe.
        const bool inner = ra == 0x01354CE0u;
        const bool layout = ra == 0x013604B8u ||
                            (inner && valid(params, 0xC0u) && get(ram, params + 4u) == params + 0x90u);
        const uint32_t offset = layout ? 0x90u : 0x40u;
        if (mode() == 0 || (!layout && !inner && ra != 0x01355C3Cu && ra != 0x01355E44u) ||
            !valid(params, offset + 0x30u) || get(ram, params + 4u) != params + offset ||
            get(ram, params + 8u) != params + offset + 0x10u || get(ram, params + 12u) != params + offset + 0x20u)
            return h.load(ram, c, rt);

        Recipe taken;
        taken.offset = offset;
        std::memcpy(taken.block.data(), ram + params, offset + 0x30u);
        const int regs[] = {4, 5, 6, 7, 8, 9};
        for (size_t k = 0; k < taken.args.size(); ++k)
            taken.args[k] = GPR_U32(c, regs[k]);
        h.load(ram, c, rt);
        const uint32_t p = GPR_U32(c, 2);
        if (c->pc == ra && isHorse(ram, p) && p != actors().horse &&
            (horseRecipe().wander != p || inner))
        {
            taken.wander = p;
            horseRecipe() = taken;
            return;
        }
        // The innermost call built it; the outer ones hand back the node's copy.
        if (c->pc != ra || !isWander(ram, p) || member(ram) != p || actors().guest == p || (recipeOf(p) && !inner))
            return;
        taken.wander = p;
        keep(taken);
    }

    // Run the stage loader once more with a recipe, the object placed at x,
    // y, z. The loader's node keeps the object it built (+8): it is cleared
    // for the call, or the loader hands back the first one.
    inline uint32_t spawn(uint8_t *ram, R5900Context *c, PS2Runtime *rt, const Recipe &r, float x, float y, float z)
    {
        const uint32_t sp = GPR_U32(c, 29) & ~15u;
        const uint32_t frame = sp - 0x400u; // well below the caller's frame
        if (!valid(frame - 0x1000u, 0x1400u))
            return 0;
        const uint32_t size = r.offset + 0x30u;
        std::memcpy(ram + frame, r.block.data(), size);
        put(ram, frame + 4u, frame + r.offset);
        put(ram, frame + 8u, frame + r.offset + 0x10u);
        put(ram, frame + 12u, frame + r.offset + 0x20u);
        put(ram, frame + r.offset, x);
        put(ram, frame + r.offset + 4u, y);
        put(ram, frame + r.offset + 8u, z);
        R5900Context local = *c;
        const int regs[] = {4, 5, 6, 7, 8, 9};
        for (size_t k = 0; k < r.args.size(); ++k)
            SET_GPR_U32(&local, regs[k], r.args[k]);
        SET_GPR_U32(&local, 5, frame);
        SET_GPR_U32(&local, 29, frame - 0x10u);
        constexpr uint32_t kBack = 0x01354CE0u; // as the loader's own recursive call
        SET_GPR_U32(&local, 31, kBack);
        local.pc = kLoadObj;
        const uint32_t node = r.args[0];
        const bool cached = valid(node, 12u) && get(ram, node + 8u) == r.wander;
        if (cached)
            put(ram, node + 8u, 0u);
        hooks().load(ram, &local, rt);
        if (cached)
            put(ram, node + 8u, r.wander);
        const uint32_t built = GPR_U32(&local, 2);
        return local.pc == kBack && built != r.wander ? built : 0u;
    }

    // The guest's horse, beside the guest Wander a few seconds after it.
    inline void buildHorse(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Actors &a = actors();
        const Recipe &r = horseRecipe();
        // On unless SOTC_COOP_HORSE=0.
        static const bool wantedHorse = []
        {
            const char *text = std::getenv("SOTC_COOP_HORSE");
            return !text || std::atoi(text) != 0;
        }();
        if (!wantedHorse || a.horseTried || !a.guest || !r.wander || !isHorse(ram, r.wander) || ++a.horseReady < 180u)
            return;
        a.horseTried = true;
        const uint32_t q = a.guest;
        const uint32_t horse = spawn(ram, c, rt, r, get<float>(ram, q + 0xA0u) + 3.0f, get<float>(ram, q + 0xA4u) + 0.35f,
                                     get<float>(ram, q + 0xA8u));
        if (!isHorse(ram, horse))
        {
            std::fprintf(stderr, "[coop-wander] no second horse (returned %08x)\n", horse);
            return;
        }
        a.horse = horse;
        std::fprintf(stderr, "[coop-wander] second horse %08x beside %08x (first %08x)\n", horse, q, r.wander);
    }

    // Build the guest Wander from the first one's recipe, beside it.
    inline void build(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Actors &a = actors();
        const uint32_t p = member(ram);
        const Recipe *found = recipeOf(p);
        if (a.host != p)
            a = {}; // a new first Wander (save loaded, retry)
        a.host = p;
        // Only once the first Wander has had control for a second: a save
        // loading over it still moves it into place, and a second Wander made
        // before that stalls the load.
        if (a.tried || !found || !wanted() || get(ram, kAttract) || get(ram, kTitleActive) ||
            get(ram, kControlled) != p || get(ram, p + 0x9DCu) != 1u)
        {
            a.ready = 0;
            return;
        }
        if (++a.ready < 60u)
            return;
        const Recipe &r = *found;
        a.tried = true;
        // Two units to the side of the first Wander, where it is now.
        const uint32_t other = spawn(ram, c, rt, r, get<float>(ram, p + 0xA0u) + 2.0f, get<float>(ram, p + 0xA4u) + 0.35f,
                                     get<float>(ram, p + 0xA8u));
        if (!other || other == p || !member(ram, other) || member(ram) != p)
        {
            std::fprintf(stderr, "[coop-wander] no second Wander (actor %08x, first %08x)\n", other, member(ram));
            return;
        }
        a.guest = other;
        std::fprintf(stderr, "[coop-wander] second Wander %08x beside %08x\n", other, p);
    }

    // Seed the guest Wander's life and grip at the saved maxima.
    inline void GuestStats::seedStats(const uint8_t *ram, Actors &a)
    {
        for (size_t i = 0; i < kStats.size(); ++i)
            a.stats[i] = get(ram, kStats[i]);
        const uint32_t maxima = get(ram, kGameFWork);
        if (valid(maxima, 13u * 4u))
        {
            const float life = get<float>(ram, maxima + 11u * 4u), grip = get<float>(ram, maxima + 12u * 4u);
            if (life > 0.0f && life <= 570.0f)
                a.stats[0] = std::bit_cast<uint32_t>(life);
            if (grip > 0.0f && grip <= 700.0f)
                a.stats[1] = std::bit_cast<uint32_t>(grip);
        }
        if (!(std::bit_cast<float>(a.stats[0]) > kLifeFloor))
            a.stats[0] = std::bit_cast<uint32_t>(100.0f);
        a.stats[3] = 0u; // no charge yet
        a.statsReady = true;
    }

    // Bring the guest Wander next to the host's once the host has control:
    // the opening places only the first member, before the guest has its horse.
    inline void regroup(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Actors &a = actors();
        const uint32_t p = a.host, q = a.guest;
        // A guest with its own horse keeps up by itself, and may ride far.
        if (get(ram, kControlled) != p || get(ram, p + 0x9DCu) != 1u || !get(ram, q + 0x1220u) || a.horse ||
            !rt->hasFunction(kPlace))
            return;
        const float x = get<float>(ram, p + 0xA0u), y = get<float>(ram, p + 0xA4u), z = get<float>(ram, p + 0xA8u);
        const float dx = x - get<float>(ram, q + 0xA0u), dz = z - get<float>(ram, q + 0xA8u);
        const float far = a.placed ? kRegroupDistance : 100.0f;
        if (!std::isfinite(x + y + z) || dx * dx + dz * dz < far * far)
            return;
        const uint32_t sp = GPR_U32(c, 29);
        if ((sp & 15u) || !valid(sp - 0x1000u, 0x1000u))
            return;
        const uint32_t frame = sp - 0x20u;
        const std::array<float, 4> position{x + 2.0f, y + 0.35f, z, 1.0f};
        std::memcpy(ram + frame, ram + p + 0x90u, 16);
        std::memcpy(ram + frame + 16u, position.data(), 16);
        R5900Context local = *c;
        SET_GPR_U32(&local, 29, frame);
        SET_GPR_U32(&local, 4, q);
        SET_GPR_U32(&local, 5, frame);
        SET_GPR_U32(&local, 6, frame + 16u);
        for (int i = 7; i <= 11; ++i)
            SET_GPR_U32(&local, i, 0);
        local.pc = kPlace;
        a.placed = true;
        rt->lookupFunction(kPlace)(ram, &local, rt);
        report(ram, "regroup");
    }

    // The guest's gauges for its picture: the game draws only the host's.
    inline void sendStatus(const uint8_t *ram, const Actors &a)
    {
        if (coop::role() != coop::Role::Host || !a.statsReady)
            return;
        coop::Status status;
        status.shown = true;
        status.life = std::bit_cast<float>(a.stats[0]);
        status.grip = std::bit_cast<float>(a.stats[1]);
        status.charge = std::bit_cast<float>(a.stats[3]);
        const uint32_t maxima = get(ram, kGameFWork);
        if (valid(maxima, 13u * 4u))
        {
            status.lifeMax = get<float>(ram, maxima + 11u * 4u);
            status.gripMax = get<float>(ram, maxima + 12u * 4u);
        }
        // Whole units: a change below that is not worth a message.
        for (float *v : {&status.life, &status.lifeMax, &status.grip, &status.gripMax, &status.charge})
            *v = std::isfinite(*v) ? std::round(*v) : 0.0f;
        coop::submitStatus(status);
    }

    // A loaded state brings back the game's memory as it was saved, with or
    // without a second Wander: take the Wanders from the player group again.
    // The guest's life and grip, kept here, carry over.
    inline void afterStateLoad(uint8_t *ram)
    {
        static uint64_t seen = 0;
        const uint64_t loads = savestates::loads();
        if (loads == seen)
            return;
        seen = loads;
        Actors &a = actors();
        Actors kept = a;
        a = {};
        a.stats = kept.stats;
        a.statsReady = kept.statsReady;
        if (isHorse(ram, kept.horse) && kept.horse != horseRecipe().wander)
        {
            a.horse = kept.horse;
            a.horseTried = true;
        }
        const uint32_t controlled = get(ram, kControlled);
        a.host = member(ram, controlled) ? controlled : member(ram);
        uint16_t i = get<uint16_t>(ram, kPlayerGroup);
        for (int n = 0; i && n < 32 && a.host; ++n)
        {
            const uint32_t node = 0x0021B900u + i * 24u;
            const uint32_t p = get(ram, node);
            if (!ram[node + 12u] && p != a.host && isWander(ram, p))
            {
                a.guest = p;
                a.tried = a.placed = true;
                break;
            }
            i = get<uint16_t>(ram, node + 14u);
        }
        std::fprintf(stderr, "[coop-wander] state loaded: first %08x, second %08x\n", a.host, a.guest);
    }

    // While the frames alternate, a Wander runs with its own player's camera
    // in the camera object: the game steers it relative to that camera.
    struct OwnCamera
    {
        uint8_t *ram;
        std::array<uint8_t, kCameraBytes> saved;
        bool active;
        OwnCamera(uint8_t *r, const std::array<uint8_t, kCameraBytes> &own, bool ready) : ram(r), active(ready)
        {
            if (!active)
                return;
            for (const auto &[from, to] : kCameraViews)
            {
                std::memcpy(saved.data() + from, ram + kCameraObject + from, to - from);
                std::memcpy(ram + kCameraObject + from, own.data() + from, to - from);
            }
        }
        ~OwnCamera()
        {
            if (active)
                for (const auto &[from, to] : kCameraViews)
                    std::memcpy(ram + kCameraObject + from, saved.data() + from, to - from);
        }
    };
    inline bool splitting(const Actors &a) { return a.hostCameraReady && a.guestCameraReady; }

    // The guest Wander's sub-thread slice runs with its own life, grip,
    // oxygen and pad.
    inline void wake(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        Actors &a = actors();
        afterStateLoad(ram);
        if (!a.guest && !a.inSlice && GPR_U32(c, 4) == member(ram))
            build(ram, c, rt);
        if (!a.guest || GPR_U32(c, 4) != a.guest || a.inSlice || !guestWander(ram))
        {
            OwnCamera view(ram, a.hostCamera, splitting(a) && a.guest && GPR_U32(c, 4) == a.host);
            return h.wake(ram, c, rt);
        }
        regroup(ram, c, rt);
        buildHorse(ram, c, rt);
        {
            GuestStats stats(ram, a);
            GuestPad pad(ram, a);
            OwnCamera view(ram, a.guestCamera, splitting(a));
            h.wake(ram, c, rt);
        }
        sendStatus(ram, a);
        if (++a.slices == 1 || a.slices % 600 == 0)
            report(ram, "slice");
    }

    // st_controltarget sends the Wanders the camera does not follow through
    // the AI control. Give the guest Wander the playable control with its pad.
    inline void control(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        Actors &a = actors();
        const bool fromAi = c->pc == kAiControl;
        if (!a.guest || GPR_U32(c, 4) != a.guest || !guestWander(ram) ||
            (fromAi && GPR_U32(c, 31) != 0x01367B40u))
        {
            OwnCamera view(ram, a.hostCamera, splitting(a) && a.guest && GPR_U32(c, 4) == a.host);
            return (fromAi ? h.ai : h.play)(ram, c, rt);
        }
        if (fromAi)
        {
            // DebugControl's tail call into the playable control, with the same camera in a1.
            SET_GPR_U32(c, 6, 0x01465964u);
            c->f[12] = c->f[13];
            c->pc = kPlayControl;
            put(ram, a.guest + 0x9DCu, 1u);
        }
        readGuestPad(a);
        GuestStats stats(ram, a);
        GuestPad pad(ram, a);
        OwnCamera view(ram, a.guestCamera, splitting(a));
        h.play(ram, c, rt);
    }

    // SCRPlayerGetWeapon equips the first member of the player group: give
    // the guest Wander its own sword and bow.
    inline void firstObject(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        const Actors &a = actors();
        const uint32_t ra = GPR_U32(c, 31);
        const bool guest = a.guest && GPR_U32(c, 4) == kPlayerGroup && (ra == 0x013B4B4Cu || ra == 0x013B4C00u) &&
                           get(ram, kCurrentThread) == a.guest && guestWander(ram);
        h.firstObject(ram, c, rt);
        if (guest && c->pc == ra && GPR_U32(c, 2) == a.host)
            SET_GPR_U32(c, 2, a.guest);
    }

    // modelDisp (a0 instance, a1 matrix). The Wander's body is not in its own
    // model: the stage loads alias layout objects whose model instances pose
    // with the Wander's bone palette (instance +0xC, the chain that uploads
    // it). The guest Wander has no such aliases, so each one is drawn once
    // more with the guest's palette chain in place of the host's.
    // a * b for 4x4 row-vector matrices.
    inline std::array<float, 16> multiply(const std::array<float, 16> &a, const std::array<float, 16> &b)
    {
        std::array<float, 16> m{};
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k)
                for (int i = 0; i < 4; ++i)
                    m[r * 4 + k] += a[r * 4 + i] * b[i * 4 + k];
        return m;
    }

    // The inverse of an affine row-vector matrix (3x3 part and translation).
    inline bool invertAffine(const std::array<float, 16> &m, std::array<float, 16> &out)
    {
        const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
        const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
        if (!(std::fabs(det) > 1e-8f))
            return false;
        const float s = 1.0f / det;
        out = {(e * i - f * h) * s, (c * h - b * i) * s, (b * f - c * e) * s, 0.0f,
               (f * g - d * i) * s, (a * i - c * g) * s, (c * d - a * f) * s, 0.0f,
               (d * h - e * g) * s, (b * g - a * h) * s, (a * e - b * d) * s, 0.0f,
               0.0f, 0.0f, 0.0f, 1.0f};
        for (int k = 0; k < 3; ++k)
            out[12 + k] = -(m[12] * out[k] + m[13] * out[4 + k] + m[14] * out[8 + k]);
        return true;
    }

    // The first block of a Wander's palette chain: a DMA "next" tag and 15
    // quadwords, the body's transform.
    constexpr uint32_t kBodyBlockTag = 0x2000000Fu;
    constexpr size_t kBodyBlockBytes = 15u * 16u;

    // modelDisp once more for the guest Wander: the same instance, with its
    // palette chain and matrix swapped in for the call.
    inline void drawAgain(uint8_t *ram, R5900Context *c, PS2Runtime *rt, uint32_t chain, const float *matrix)
    {
        Hooks &h = hooks();
        const uint32_t instance = GPR_U32(c, 4);
        const uint32_t matrixAddress = GPR_U32(c, 5) & PS2_RAM_MASK & ~0xFu;
        const R5900Context entry = *c;
        h.modelDisp(ram, c, rt);
        if (c->pc != GPR_U32(&entry, 31))
            return; // came back early (to resume later): no second drawing
        const R5900Context after = *c;
        *c = entry;
        const uint32_t hostChain = get(ram, instance + 0xCu);
        std::array<uint8_t, 64> saved;
        if (matrix)
        {
            std::memcpy(saved.data(), ram + matrixAddress, saved.size());
            std::memcpy(ram + matrixAddress, matrix, saved.size());
        }
        if (chain)
            put(ram, instance + 0xCu, chain);
        h.modelDisp(ram, c, rt);
        put(ram, instance + 0xCu, hostChain);
        if (matrix)
            std::memcpy(ram + matrixAddress, saved.data(), saved.size());
        *c = after;
    }

    inline void modelDisp(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        Actors &a = actors();
        const uint32_t instance = GPR_U32(c, 4);
        if (!a.guest || !a.host || !instance)
            return h.modelDisp(ram, c, rt);
        const uint32_t hostModel = get(ram, a.host + 0x1D4u), guestModel = get(ram, a.guest + 0x1D4u);
        const uint32_t hostChain = hostModel ? get(ram, hostModel + 0xCu) : 0u;
        const uint32_t guestChain = guestModel ? get(ram, guestModel + 0xCu) : 0u;
        const uint32_t matrixAddress = GPR_U32(c, 5) & PS2_RAM_MASK & ~0xFu;
        if (instance == hostModel || instance == guestModel)
        {
            auto &body = instance == hostModel ? a.hostBody : a.guestBody;
            std::memcpy(body.data(), ram + matrixAddress, sizeof(float) * body.size());
            (instance == hostModel ? a.hostBodySeen : a.guestBodySeen) = true;
            return h.modelDisp(ram, c, rt);
        }
        // The head and hair are another object of the host Wander (+0xD98),
        // with their own bones, drawn from their own instance. The guest
        // Wander has none: draw the host's again, moved from the host's
        // body onto the guest's.
        const uint32_t head = get(ram, a.host + 0xD98u);
        if (head && instance >= head && instance < head + 0x8000u && GPR_U32(c, 31) == 0x010F3E1Cu &&
            a.hostBodySeen && a.guestBodySeen)
        {
            std::array<float, 16> inverse, matrix;
            std::memcpy(matrix.data(), ram + matrixAddress, sizeof(float) * matrix.size());
            // The DMA reads the chain after modelDisp returns, so the guest's
            // copy goes in the head's other buffer (the previous frame's, done
            // with and rewritten by the game before its next use): its tag
            // keeps pointing at that buffer's bones, one frame old.
            const uint32_t headChain = get(ram, instance + 0xCu) & PS2_RAM_MASK & ~0xFu;
            const uint32_t spare = a.headChain;
            a.headChain = headChain;
            // The bones are in camera space, each block a "ret" tag and 4x4
            // matrices, the root first. The guest's head is the host's moved
            // by the change from the host's root to the guest's.
            const auto bones = [&](uint32_t chain) -> uint32_t {
                if (!chain || get(ram, chain) != kBodyBlockTag)
                    return 0;
                const uint32_t block = get(ram, chain + 4u) & PS2_RAM_MASK & ~0xFu;
                return block && (get(ram, block) >> 28 & 7u) == 6u ? block : 0u;
            };
            const uint32_t headBones = bones(headChain), spareBones = bones(spare);
            const uint32_t hostBones = bones(hostChain & PS2_RAM_MASK & ~0xFu);
            const uint32_t guestBones = bones(guestChain & PS2_RAM_MASK & ~0xFu);
            const uint32_t count = headBones ? get(ram, headBones) & 0xFFFFu : 0u;
            std::array<float, 16> hostRoot, guestRoot, inverseRoot;
            if (spare && spare != headChain && headBones && spareBones && hostBones && guestBones &&
                count == (get(ram, spareBones) & 0xFFFFu) && invertAffine(a.hostBody, inverse))
            {
                std::memcpy(hostRoot.data(), ram + hostBones + 16u, 64);
                std::memcpy(guestRoot.data(), ram + guestBones + 16u, 64);
                if (invertAffine(hostRoot, inverseRoot))
                {
                    const std::array<float, 16> delta = multiply(inverseRoot, guestRoot);
                    // The spare chain: the current head's first block and bones, moved.
                    std::memcpy(ram + spare + 16u, ram + headChain + 16u, kBodyBlockBytes);
                    for (uint32_t q = 0; q < count; ++q)
                        std::memcpy(ram + spareBones + 16u + q * 16u, ram + headBones + 16u + q * 16u, 16);
                    for (uint32_t q = 0; q + 4 <= count; q += 4)
                    {
                        std::array<float, 16> bone;
                        std::memcpy(bone.data(), ram + headBones + 16u + q * 16u, 64);
                        if (bone[3] != 0.0f || bone[7] != 0.0f || bone[11] != 0.0f || bone[15] != 1.0f)
                            continue;
                        const std::array<float, 16> moved = multiply(bone, delta);
                        std::memcpy(ram + spareBones + 16u + q * 16u, moved.data(), 64);
                    }
                    const std::array<float, 16> moved = multiply(multiply(matrix, inverse), a.guestBody);
                    return drawAgain(ram, c, rt, spare, moved.data());
                }
            }
            return h.modelDisp(ram, c, rt);
        }
        if (!hostChain || !guestChain || get(ram, instance + 0xCu) != hostChain)
            return h.modelDisp(ram, c, rt);
        if (std::find(a.aliases.begin(), a.aliases.end(), instance) == a.aliases.end())
            if (auto free = std::find(a.aliases.begin(), a.aliases.end(), 0u); free != a.aliases.end())
                *free = instance;
        return drawAgain(ram, c, rt, guestChain, nullptr);
    }

    // modelClipSkin (a0 instance, a1 its matrix; f0 below zero: not seen).
    // The guest Wander's body and head are drawn with the host's (modelDisp),
    // so in the guest's frames the host's are kept when the guest's would be
    // seen: clipped once more from the guest's place.
    template <bool Skin>
    inline void modelClip(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        Actors &a = actors();
        const R5900Context before = *c;
        const Fn clip = Skin ? h.clipSkin : h.clipSolid;
        clip(ram, c, rt);
        if (!a.guestView || !a.guest || !a.host || c->f[0] >= 0.0f)
            return;
        const uint32_t instance = GPR_U32(&before, 4);
        const uint32_t head = get(ram, a.host + 0xD98u);
        if (instance != get(ram, a.host + 0x1D4u) && !(head && instance >= head && instance < head + 0x8000u) &&
            std::find(a.aliases.begin(), a.aliases.end(), instance) == a.aliases.end())
            return;
        const uint32_t matrix = GPR_U32(&before, 5) & PS2_RAM_MASK & ~0xFu;
        if (!valid(matrix, 64u))
            return;
        std::array<float, 3> saved;
        std::memcpy(saved.data(), ram + matrix + 48u, sizeof(saved));
        for (int k = 0; k < 3; ++k)
            put(ram, matrix + 48u + 4u * k,
                saved[k] + get<float>(ram, a.guest + 0xA0u + 4u * k) - get<float>(ram, a.host + 0xA0u + 4u * k));
        *c = before;
        clip(ram, c, rt);
        std::memcpy(ram + matrix + 48u, saved.data(), sizeof(saved));
    }

    // The node of an object in a group, or 0.
    inline uint32_t nodeOf(const uint8_t *ram, uint32_t group, uint32_t object)
    {
        uint16_t i = get<uint16_t>(ram, group);
        for (int n = 0; i && n < 32; ++n)
        {
            const uint32_t node = 0x0021B900u + i * 24u;
            if (get(ram, node) == object && !ram[node + 12u])
                return node;
            i = get<uint16_t>(ram, node + 14u);
        }
        return 0;
    }

    // The game finds "the player" and "the horse" as the first members of
    // their groups. The guest's horse runs with the guest Wander as its
    // player, and the guest Wander with that horse as its horse.
    inline void groupFirst(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        const Actors &a = actors();
        const uint32_t group = GPR_U32(c, 4);
        h.groupFirst(ram, c, rt);
        if (!a.horse || !a.guest || (group != kPlayerGroup && group != kHorseGroup))
            return;
        const uint32_t thread = get(ram, kCurrentThread);
        const uint32_t node = GPR_U32(c, 2) & PS2_RAM_MASK;
        if (!node || !valid(node, 4u))
            return;
        uint32_t other = 0;
        if (group == kPlayerGroup && thread == a.horse && get(ram, node) == a.host)
            other = nodeOf(ram, kPlayerGroup, a.guest);
        else if (group == kHorseGroup && (thread == a.guest || a.inSlice) && get(ram, node) != a.horse)
            other = nodeOf(ram, kHorseGroup, a.horse);
        if (other)
            SET_GPR_U32(c, 2, other);
    }

    // The guest Wander leaves with the host's (stage unload, game over).
    inline void requestDelete(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        Actors &a = actors();
        const uint32_t p = GPR_U32(c, 4);
        if (a.guest && p == a.host)
        {
            const uint32_t guest = member(ram, a.guest);
            const uint32_t horse = isHorse(ram, a.horse) ? a.horse : 0u;
            a = {};
            if (coop::role() == coop::Role::Host)
                coop::submitStatus({}); // no gauges until the guest stands again
            if (horse)
            {
                R5900Context local = *c;
                SET_GPR_U32(&local, 4, horse);
                h.requestDelete(ram, &local, rt);
            }
            if (guest)
            {
                R5900Context local = *c;
                SET_GPR_U32(&local, 4, guest);
                h.requestDelete(ram, &local, rt);
                std::fprintf(stderr, "[coop-wander] removed %08x with %08x\n", guest, p);
            }
        }
        else if (a.guest && p == a.guest)
            a.guest = 0;
        else if (a.horse && p == a.horse)
            a.horse = 0;
        h.requestDelete(ram, c, rt);
    }

    // The guest Wander's life never reaches zero: no game over from its side.
    inline void addHp(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        if (actors().inSlice)
        {
            const float life = get<float>(ram, kStats[0]);
            if (std::isfinite(c->f[12]) && life + c->f[12] < kLifeFloor)
                c->f[12] = std::fmin(0.0f, kLifeFloor - life);
        }
        hooks().addHp(ram, c, rt);
    }
    inline void setHp(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        if (actors().inSlice && !(c->f[12] >= kLifeFloor))
            c->f[12] = kLifeFloor;
        hooks().setHp(ram, c, rt);
    }

    // While a guest watches, every other frame is drawn with the guest's
    // camera: the host's camera moved by the step from the host's Wander to
    // the guest's, so it looks the same way and the host's controls keep
    // their directions. The window shows the host's frames and the guest gets
    // the others (native_renderer::frameView). Each player sees about half
    // the frames. SOTC_COOP_GUEST_CAMERA=0 sends the host's picture instead.
    inline void updateCamera(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        Hooks &h = hooks();
        Actors &a = actors();
        static const bool enabled = []
        {
            const char *text = std::getenv("SOTC_COOP_GUEST_CAMERA");
            return !text || std::atoi(text) != 0;
        }();
        const uint32_t camera = GPR_U32(c, 4) & PS2_RAM_MASK;
        const bool split = enabled && (coop::wantsVideo() || mode() == 2) &&
                           native_renderer::frameViewsShown.load(std::memory_order_relaxed) && guestWander(ram) &&
                           isWander(ram, a.host) && valid(camera + 0x1E0u, 16u) && !get(ram, kAttract);
        // The renderer ends a frame after the next frame's camera is set: the
        // tag it reads then is the one for the frame it ends.
        native_renderer::frameView.store(a.guestView ? 1u : 0u, std::memory_order_relaxed);
        a.guestView = split && !a.guestView;
        if (!guestWander(ram))
            a.viewYaw = a.viewPitch = 0.0f;
        if (!a.guestView)
        {
            h.camera(ram, c, rt);
            a.hostCameraReady = split && camera == kCameraObject;
            if (a.hostCameraReady)
                std::memcpy(a.hostCamera.data(), ram + kCameraObject, a.hostCamera.size());
            else
                a.guestCameraReady = false;
            return;
        }
        std::array<float, 3> eye;
        std::memcpy(eye.data(), ram + camera + 0x1E0u, sizeof(eye));
        std::array<float, 3> moved = eye;
        for (int k = 0; k < 3; ++k)
            moved[k] += get<float>(ram, a.guest + 0xA0u + 4u * k) - get<float>(ram, a.host + 0xA0u + 4u * k);
        if (!std::isfinite(moved[0] + moved[1] + moved[2]))
            return h.camera(ram, c, rt);
        // The guest's right stick turns its camera around the guest Wander:
        // yaw about the world's up axis, pitch about the camera's side.
        const auto axis = [](uint8_t v)
        {
            const float f = (v - 128.0f) / 128.0f;
            return std::fabs(f) < 0.25f ? 0.0f : f;
        };
        // Right turns the view right; up looks up (the eye goes down).
        a.viewYaw = std::remainder(a.viewYaw - axis(a.sticks[2]) * kTurnStep, 6.2831853f);
        a.viewPitch = std::clamp(a.viewPitch - axis(a.sticks[3]) * kTurnStep, -0.8f, 0.45f);
        std::array<uint8_t, 0x20> axes; // forward (+0x1F0) and up (+0x200)
        std::memcpy(axes.data(), ram + camera + 0x1F0u, axes.size());
        if (a.viewYaw != 0.0f || a.viewPitch != 0.0f)
        {
            using V = std::array<float, 3>;
            const auto load = [&](uint32_t at) { return V{get<float>(ram, at), get<float>(ram, at + 4u), get<float>(ram, at + 8u)}; };
            const auto store = [&](uint32_t at, const V &v) { for (int k = 0; k < 3; ++k) put(ram, at + 4u * k, v[k]); };
            // Rodrigues: v turned by angle about the unit axis k.
            const auto turn = [](const V &v, const V &k, float angle)
            {
                const float co = std::cos(angle), si = std::sin(angle);
                const float d = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
                const V x{k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0]};
                V out;
                for (int i = 0; i < 3; ++i)
                    out[i] = v[i] * co + x[i] * si + k[i] * d * (1.0f - co);
                return out;
            };
            const V pivot{get<float>(ram, a.guest + 0xA0u), get<float>(ram, a.guest + 0xA4u) + 1.2f, get<float>(ram, a.guest + 0xA8u)};
            V offset{moved[0] - pivot[0], moved[1] - pivot[1], moved[2] - pivot[2]};
            V forward = load(camera + 0x1F0u), up = load(camera + 0x200u);
            const V vertical{0.0f, 1.0f, 0.0f};
            offset = turn(offset, vertical, a.viewYaw);
            forward = turn(forward, vertical, a.viewYaw);
            up = turn(up, vertical, a.viewYaw);
            V side{forward[1] * up[2] - forward[2] * up[1], forward[2] * up[0] - forward[0] * up[2], forward[0] * up[1] - forward[1] * up[0]};
            const float length = std::sqrt(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
            if (length > 1e-4f)
            {
                for (float &v : side)
                    v /= length;
                offset = turn(offset, side, a.viewPitch);
                forward = turn(forward, side, a.viewPitch);
                up = turn(up, side, a.viewPitch);
            }
            for (int k = 0; k < 3; ++k)
                moved[k] = pivot[k] + offset[k];
            if (std::isfinite(moved[0] + moved[1] + moved[2] + forward[0] + forward[1] + forward[2] + up[0] + up[1] + up[2]))
            {
                store(camera + 0x1F0u, forward);
                store(camera + 0x200u, up);
            }
            else
                moved = eye;
        }
        std::memcpy(ram + camera + 0x1E0u, moved.data(), sizeof(moved));
        h.camera(ram, c, rt);
        a.guestCameraReady = camera == kCameraObject;
        if (a.guestCameraReady)
            std::memcpy(a.guestCamera.data(), ram + kCameraObject, a.guestCamera.size());
        // The camera's own state keeps following the host.
        std::memcpy(ram + camera + 0x1E0u, eye.data(), sizeof(eye));
        std::memcpy(ram + camera + 0x1F0u, axes.data(), axes.size());
    }

    // The guest Wander rides its own horse: give that horse the guest's pad
    // when it reads its rider's sticks and buttons.
    inline void riddenInput(uint8_t *ram, R5900Context *c, PS2Runtime *rt)
    {
        const Actors &a = actors();
        if (!a.guest || !a.horse || GPR_U32(c, 4) != a.horse || get(ram, a.guest + 0x9E0u) != a.horse ||
            !isHorse(ram, a.horse))
            return hooks().riddenInput(ram, c, rt);
        GuestPad pad(ram, a);
        hooks().riddenInput(ram, c, rt);
    }

    // After the other overrides, which may own some of these addresses.
    inline void install(PS2Runtime &runtime)
    {
        if (mode() == 0)
            return;
        const uint32_t needed[] = {kLoadObj, kWake, kAiControl, kPlayControl, kFirstObject,
                                   kRequestDelete, kAddPlayerHp, kSetPlayerHp, kModelDisp, kModelClipSkin, kModelClipSolid};
        for (uint32_t address : needed)
            if (!runtime.hasFunction(address))
                return;
        if (runtime.lookupFunction(kLoadObj) == stageLoad)
            return;
        Hooks &h = hooks();
        h.load = runtime.lookupFunction(kLoadObj);
        h.wake = runtime.lookupFunction(kWake);
        h.ai = runtime.lookupFunction(kAiControl);
        h.play = runtime.lookupFunction(kPlayControl);
        h.firstObject = runtime.lookupFunction(kFirstObject);
        h.requestDelete = runtime.lookupFunction(kRequestDelete);
        h.addHp = runtime.lookupFunction(kAddPlayerHp);
        h.setHp = runtime.lookupFunction(kSetPlayerHp);
        runtime.registerFunction(kLoadObj, stageLoad);
        runtime.registerFunction(kWake, wake);
        runtime.registerFunction(kAiControl, control);
        runtime.registerFunction(kPlayControl, control);
        runtime.registerFunction(kFirstObject, firstObject);
        runtime.registerFunction(kRequestDelete, requestDelete);
        runtime.registerFunction(kAddPlayerHp, addHp);
        runtime.registerFunction(kSetPlayerHp, setHp);
        h.modelDisp = runtime.lookupFunction(kModelDisp);
        runtime.registerFunction(kModelDisp, modelDisp);
        if (runtime.hasFunction(kGroupFirst))
        {
            h.groupFirst = runtime.lookupFunction(kGroupFirst);
            runtime.registerFunction(kGroupFirst, groupFirst);
        }
        h.clipSkin = runtime.lookupFunction(kModelClipSkin);
        runtime.registerFunction(kModelClipSkin, modelClip<true>);
        h.clipSolid = runtime.lookupFunction(kModelClipSolid);
        runtime.registerFunction(kModelClipSolid, modelClip<false>);
        if (runtime.hasFunction(kRiddenHorseInput))
        {
            h.riddenInput = runtime.lookupFunction(kRiddenHorseInput);
            runtime.registerFunction(kRiddenHorseInput, riddenInput);
        }
        if (runtime.hasFunction(kUpdateCamera))
        {
            h.camera = runtime.lookupFunction(kUpdateCamera);
            runtime.registerFunction(kUpdateCamera, updateCamera);
        }
    }
#else
    inline void install(PS2Runtime &) {}
#endif
} // namespace sotc_coop_wander
