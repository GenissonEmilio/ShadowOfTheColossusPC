#include "route.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_stats.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace sotc::lan::qa {
namespace {

using GuestFunction = PS2Runtime::RecompiledFunction;
using Position = std::array<float, 4>;

constexpr uint32_t setActiveBoss = 0x013494D8;
constexpr uint32_t setGeometry = 0x013411D8;
constexpr uint32_t preloadArea = 0x013661F0;
constexpr uint32_t checkBossBoot = 0x0134A418;
constexpr uint32_t getActiveBoss = 0x0134A480;
constexpr uint32_t loadStage = 0x01366348;
constexpr uint32_t activeRecord = 0x01465AD4;
constexpr uint32_t attractMode = 0x01465E38;
constexpr uint32_t recordSize = 0xEC;
constexpr uint32_t beachArea = 35;
constexpr uint32_t encounterStage = 270;

GuestFunction originalSelection;
GuestFunction originalGeometry;
GuestFunction originalPreload;
GuestFunction originalBootCheck;
GuestFunction originalGetActiveBoss;

// The native Quadratus record places Wander at (-270, -97.4, -909),
// with the boss landmark at (-238.5, -79, -959.5). Begin the test on
// the beach between them so a short walk can reach the entrance trigger.
// Agro stays near its starting point from the same record.
constexpr Position wanderStart{-239.f, -95.5f, -945.f, 1.f};
constexpr Position agroStart{-257.6f, -96.6f, -890.5f, 1.f};
Position target = wanderStart;
bool areaRequested;
bool selected;
bool bootSeen;
bool controlSeen;
bool stageRequested;
uint64_t fieldReadyAt;

template <typename T = uint32_t>
T read(const uint8_t* ram, uint32_t address) {
    T value;
    std::memcpy(&value, ram + address, sizeof(value));
    return value;
}

bool inRam(uint32_t address, uint32_t size) {
    return address >= 0x100000 && (address & 3u) == 0 && address <= PS2_RAM_SIZE - size;
}

uint32_t firstBossRecord(const uint8_t* ram) {
    // These two relocated instructions in bossStatGetDeadBossNum resolve
    // the live table's address without assuming a fixed data segment.
    const auto upper = read(ram, 0x0134A38C);
    const auto lower = read(ram, 0x0134A398);
    if (upper >> 16 != 0x3C02 || lower >> 16 != 0x2442)
        return 0;
    const auto sheet = (upper << 16) + static_cast<int16_t>(lower & 0xFFFF);
    if (!inRam(sheet, 0x14) || read(ram, sheet + 0x0C) != 16)
        return 0;
    const auto records = read(ram, sheet + 0x10);
    return inRam(records, 16 * recordSize) ? records : 0;
}

uint32_t mammothStageRow(const uint8_t* ram) {
    constexpr uint32_t stageRowSize = 20;
    const auto upper = read(ram, 0x01365D1C);
    const auto lower = read(ram, 0x01365D28);
    if (upper >> 16 != 0x3C03 || lower >> 16 != 0x2463)
        return 0;
    const auto sheet = (upper << 16) + static_cast<int16_t>(lower & 0xFFFF);
    if (!inRam(sheet, 0x14) || read(ram, sheet + 0x0C) <= encounterStage)
        return 0;
    const auto rows = read(ram, sheet + 0x10);
    if (!inRam(rows, (encounterStage + 1) * stageRowSize))
        return 0;
    const auto row = rows + encounterStage * stageRowSize;
    const auto name = read(ram, row);
    constexpr char expected[] = "MAMMOTH_SWITCH";
    return inRam(name, sizeof(expected)) && std::memcmp(ram + name, expected, sizeof(expected)) == 0
               ? row : 0;
}

bool replaceStackPosition(uint8_t* ram, const R5900Context* context, unsigned index,
                          const Position& position) {
    const auto address = GPR_U32(context, index);
    const auto stack = GPR_U32(context, 29);
    if (!inRam(address, sizeof(position)) || (address & 15u) || address < stack ||
        address - stack > 0x80)
        return false;
    std::memcpy(ram + address, position.data(), sizeof(position));
    return true;
}

void selectQuadratus(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    constexpr uint32_t newGameReturn = 0x01350F10;
    if (GPR_U32(context, 31) == newGameReturn && !read(ram, attractMode)) {
        const auto first = firstBossRecord(ram);
        if (first && GPR_U32(context, 4) == first) {
            SET_GPR_U32(context, 4, first + recordSize);
            selected = true;
            std::fputs("[quadratus-route] native selection requested\n", stderr);
        }
    }
    originalSelection(ram, context, runtime);
}

void preloadQuadratusBeach(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    constexpr uint32_t openingPreloadReturn = 0x0135730C;
    constexpr uint32_t shrineArea = 45;
    if (!read(ram, attractMode) && GPR_U32(context, 31) == openingPreloadReturn &&
        GPR_U32(context, 4) == shrineArea && replaceStackPosition(ram, context, 5, {})) {
        SET_GPR_U32(context, 4, beachArea);
        areaRequested = true;
        std::fprintf(stderr, "[quadratus-route] native preload area=%u\n", beachArea);
    }
    originalPreload(ram, context, runtime);
}

void placeOpeningActors(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    constexpr uint32_t skipWanderReturn = 0x013523A8;
    constexpr uint32_t skipAgroReturn = 0x013523F8;
    constexpr uint32_t openingWanderReturn = 0x01352868;
    const auto caller = GPR_U32(context, 31);
    const bool isAgro = caller == skipAgroReturn;
    const auto actor = GPR_U32(context, 4);
    if (areaRequested && (caller == skipWanderReturn || isAgro || caller == openingWanderReturn) &&
        inRam(actor, 0xB0) && !read(ram, attractMode)) {
        const auto& position = isAgro ? agroStart : target;
        if (replaceStackPosition(ram, context, 6, position)) {
            std::fprintf(stderr, "[quadratus-route] native placement %s=%08x xyz=(%.3f,%.3f,%.3f)\n",
                         isAgro ? "agro" : "wander", actor, position[0], position[1], position[2]);
        }
    }
    originalGeometry(ram, context, runtime);
}

void requestBeachEncounter(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    constexpr uint32_t fieldStage = 0x0146595C;
    constexpr uint32_t world = 1;
    constexpr uint32_t controlTarget = 0x01465EA4;
    const auto wander = read(ram, controlTarget);
    if (selected && areaRequested && !stageRequested && !read(ram, attractMode) &&
        read(ram, fieldStage) == world && read(ram, 0x01465E48) == 1 &&
        read(ram, 0x011E0150) == 0 && inRam(wander, 0xAC) && ram[wander + 8] == 9) {
        const auto position = read<Position>(ram, wander + 0xA0);
        const auto first = firstBossRecord(ram);
        const auto row = mammothStageRow(ram);
        if (first && read(ram, activeRecord) == first + recordSize && row &&
            position[0] > -600.f && position[0] < 0.f && position[2] > -1200.f && position[2] < -600.f) {
            const auto frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
            if (!fieldReadyAt)
                fieldReadyAt = frame;
            if (read(ram, row + 0x10)) {
                stageRequested = true;
            } else if (frame - fieldReadyAt >= 120) {
                // The opening preloads area 35 before the new-game flow selects
                // Quadratus. Ask the original stage manager to load the encounter
                // for that existing field, as it would when entering the area later.
                // Its own script still decides when to start the cutscene and fight.
                stageRequested = true;
                R5900Context request = *context;
                SET_GPR_U32(&request, 4, encounterStage);
                SET_GPR_U32(&request, 5, beachArea);
                request.pc = loadStage;
                runtime->lookupFunction(loadStage)(ram, &request, runtime);
                std::fprintf(stderr, "[quadratus-route] native stage request stage=%u area=%u pc=%08x v0=%08x\n",
                             encounterStage, beachArea, request.pc, GPR_U32(&request, 2));
            }
        }
    }
    originalGetActiveBoss(ram, context, runtime);
}

void observeEncounter(uint8_t* ram, R5900Context* context, PS2Runtime* runtime) {
    originalBootCheck(ram, context, runtime);
    if (!selected || controlSeen || read(ram, attractMode))
        return;

    const auto first = firstBossRecord(ram);
    if (!first || read(ram, activeRecord) != first + recordSize)
        return;
    if (!bootSeen && GPR_U32(context, 2) == 1) {
        bootSeen = true;
        std::fputs("[quadratus-route] native boss boot accepted\n", stderr);
    }
    if (!bootSeen || read(ram, 0x01465E48) != 1 || read(ram, 0x011E0150) != 0)
        return;

    const auto groupIndex = read<uint16_t>(ram, 0x01465908);
    if (!groupIndex)
        return;
    const auto boss = read(ram, 0x0021B900 + 24u * groupIndex);
    if (!inRam(boss, 0x1224) || ram[boss + 8] != 9)
        return;
    const auto knight = read(ram, boss + 0x1220);
    if (!inRam(knight, 4))
        return;
    const auto work = read(ram, knight);
    if (!inRam(work, 0x48))
        return;
    const auto health = read<float>(ram, work + 0x44);
    if (!std::isfinite(health) || health <= 0)
        return;

    controlSeen = true;
    std::fprintf(stderr, "[quadratus-route] original encounter active boss=%08x hp=%.3f\n", boss, health);
}

bool readWaypoint() {
    const char* override = std::getenv("SOTC_QA_QUADRATUS_WAYPOINT");
    if (!override)
        return true;
    char trailing;
    return std::sscanf(override, "%f,%f,%f %c", &target[0], &target[1], &target[2], &trailing) == 3 &&
           target[0] >= -600.f && target[0] <= 0.f && target[1] >= -150.f && target[1] <= 100.f &&
           target[2] >= -1200.f && target[2] <= -600.f;
}

} // namespace

bool installRoute(PS2Runtime& runtime) {
    const char* enabled = std::getenv("SOTC_QA_QUADRATUS_ROUTE");
    if (!enabled || std::strcmp(enabled, "1") != 0)
        return true;
    if (!std::getenv("PS2X_MEMCARD_DIR") || !std::getenv("PS2X_STATE_DIR") ||
        std::getenv("PS2X_MODULE_CAPTURE") || !readWaypoint())
        return false;

    if (!runtime.hasFunction(setActiveBoss) || !runtime.hasFunction(setGeometry) ||
        !runtime.hasFunction(preloadArea) || !runtime.hasFunction(checkBossBoot) ||
        !runtime.hasFunction(getActiveBoss) || !runtime.hasFunction(loadStage))
        return false;

    const auto selection = runtime.lookupFunction(setActiveBoss);
    if (selection == selectQuadratus)
        return true;
    originalSelection = selection;
    originalGeometry = runtime.lookupFunction(setGeometry);
    originalPreload = runtime.lookupFunction(preloadArea);
    originalBootCheck = runtime.lookupFunction(checkBossBoot);
    originalGetActiveBoss = runtime.lookupFunction(getActiveBoss);
    return runtime.registerFunction(setActiveBoss, selectQuadratus) &&
           runtime.registerFunction(setGeometry, placeOpeningActors) &&
           runtime.registerFunction(preloadArea, preloadQuadratusBeach) &&
           runtime.registerFunction(checkBossBoot, observeEncounter) &&
           runtime.registerFunction(getActiveBoss, requestBeachEncounter);
}

} // namespace sotc::lan::qa
