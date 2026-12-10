#include "camera.h"
#include "quadratus.h"
#include "wander.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_stats.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace sotc::lan::qa {
namespace {

constexpr uint32_t createCameraman = 0x0141cbb0;
constexpr uint32_t initManager = 0x0141d208;
constexpr uint32_t updateManager = 0x0141d280;
constexpr uint32_t getMainCamera = 0x0141d390;
constexpr uint32_t createContext = 0x01160d08;
constexpr uint32_t updateContext = 0x01160570;
constexpr uint32_t setStreamingAnchor = 0x0135df98;
constexpr uint32_t readRightAnalog = 0x01343010;
constexpr uint32_t updateCamera = 0x01162e30;
constexpr uint32_t updateGameCamera = 0x01424d58;
constexpr uint32_t manager = 0x011fb600;
constexpr uint32_t worldContext = 0x011fb620;
constexpr uint32_t streamingAnchor = 0x01465ea4;
constexpr uint32_t contextIndex = 0x0118fe4c;
constexpr uint32_t contextStack = 0x0122a8f0;
constexpr uint32_t slotCount = 5;

// Straight-line instructions already covered by the compiled functions. They
// must have no entries of their own. Keep native calls resumable across EE yields.
constexpr uint32_t afterCreateCameraman = updateManager + 4;
constexpr uint32_t afterCreateContext = updateManager + 8;
constexpr uint32_t afterAlternateContext = updateContext + 4;
constexpr uint32_t afterWorldContext = updateContext + 8;

template<uint32_t Address>
PS2Runtime::RecompiledFunction original = nullptr;

struct CameraState {
    bool showSecond = false;
    bool haveConstructor = false;
    std::array<uint32_t, 7> constructorArguments{};
    float constructorFov = 0.0f;
    uint32_t primary = 0;
    uint32_t second = 0;
    uint32_t secondContext = 0;
    uint32_t slot = 0;
    uint32_t secondTarget = 0;
    uint32_t completedTick = 0;
    uint32_t samples = 0;
    uint32_t secondAnalogReads = 0;
    uint32_t projectionFrame = 0;
    uint32_t cullCamera = 0;
    uint32_t firstCullCalls = 0;
    uint32_t secondCullCalls = 0;
    uint32_t displayedCamera = 0;
    uint32_t nextDisplayedCamera = 0;
    uint32_t alternateCamera = 0;
    uint32_t generation = 0;
    float secondYaw = 0.0f;
    float fallbackHeading = 0.0f;
    bool attached = false;
    bool targetRejected = false;
    bool fallback = false;
    bool reportedFallback = false;
    bool fallbackHeadingReady = false;
    bool building = false;
    bool updatingContext = false;
    bool allocationFailed = false;
    R5900Context saved{};
};
CameraState state;

bool valid(uint32_t address, uint32_t size) {
    return address >= 0x10000u && address <= PS2_RAM_SIZE - size;
}

template <typename T = uint32_t>
T read(const uint8_t* ram, uint32_t address) {
    T value{};
    if (valid(address, sizeof(value)))
        std::memcpy(&value, ram + address, sizeof(value));
    return value;
}

template <typename T>
void write(uint8_t* ram, uint32_t address, T value) {
    if (valid(address, sizeof(value)))
        std::memcpy(ram + address, &value, sizeof(value));
}

uint32_t slotAddress(uint32_t slot) { return manager + 8 + 4 * slot; }

uint32_t primaryCameraman(const uint8_t* ram) {
    const auto index = read(ram, manager);
    return index < slotCount ? read(ram, slotAddress(index)) : 0;
}

uint32_t cameraObject(const uint8_t* ram, uint32_t cameraman) {
    const auto camera = read(ram, cameraman);
    return valid(camera, 0x260) && read<uint8_t>(ram, camera + 8) == 0x11 ? camera : 0;
}

uint32_t secondWanderCamera(const uint8_t* ram) {
    if (!state.attached || !state.completedTick || !state.secondTarget ||
        read(ram, slotAddress(state.slot)) != state.second ||
        read(ram, state.second + 0x1c) != state.secondTarget ||
        secondWander(ram) != state.secondTarget ||
        primaryCameraman(ram) != state.primary ||
        read(ram, state.primary + 0x1c) != firstWander(ram) ||
        read(ram, state.primary + 4) >= 2)
        return 0;
    return cameraObject(ram, state.second);
}

void resetArena() {
    state.primary = state.second = state.secondContext = state.secondTarget = 0;
    state.completedTick = state.samples = state.secondAnalogReads = 0;
    state.cullCamera = state.displayedCamera = state.alternateCamera = state.generation = 0;
    state.firstCullCalls = state.secondCullCalls = 0;
    state.attached = state.targetRejected = false;
    state.fallback = state.reportedFallback = state.fallbackHeadingReady = false;
    state.allocationFailed = state.building = state.updatingContext = false;
}

void copyScissor(uint8_t* ram, uint32_t firstCamera, uint32_t secondCamera) {
    const auto firstClip = read(ram, firstCamera + 0x250);
    const auto secondClip = read(ram, secondCamera + 0x250);
    if (valid(firstClip, 0x1e0) && valid(secondClip, 0x1e0))
        std::memcpy(ram + secondClip + 0x1d0, ram + firstClip + 0x1d0, 0x10);
}

void attachCamera(uint8_t* ram, uint32_t slot, uint32_t target) {
    state.slot = slot;
    state.secondTarget = target;
    state.attached = true;
    state.targetRejected = false;
    state.fallback = state.reportedFallback = state.fallbackHeadingReady = false;
    write(ram, state.second + 0x1c, target);
    write(ram, slotAddress(slot), state.second);
    write(ram, manager + 4, read(ram, manager + 4) + 1u);
}

uint32_t freeSlot(const uint8_t* ram) {
    uint32_t slot = 0;
    while (slot < slotCount && read(ram, slotAddress(slot))) ++slot;
    return slot;
}

using Vector = std::array<float, 4>;

bool finitePosition(const Vector& vector) {
    return std::isfinite(vector[0]) && std::isfinite(vector[1]) && std::isfinite(vector[2]);
}

float distance(const Vector& a, const Vector& b) {
    return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

bool hasNativePose(const uint8_t* ram, uint32_t camera, const Vector& target) {
    const auto eye = read<Vector>(ram, camera + 0x1e0);
    const auto direction = read<Vector>(ram, camera + 0x1f0);
    // A ready third-person camera is local to its target and has a unit direction.
    const float length = distance(direction, {});
    return finitePosition(eye) && finitePosition(direction) && distance(eye, target) < 60.0f &&
           length > 0.8f && length < 1.2f;
}

bool followPose(uint8_t* ram, uint32_t camera, const Vector& target) {
    if (!finitePosition(target)) return false;
    if (!state.fallbackHeadingReady) {
        const auto first = cameraObject(ram, state.primary);
        const auto forward = read<Vector>(ram, first + 0x1f0);
        if (!finitePosition(forward) || std::hypot(forward[0], forward[2]) < 0.1f) return false;
        state.fallbackHeading = std::atan2(forward[0], forward[2]) + 0.65f;
        state.fallbackHeadingReady = true;
    }

    // This opt-in pose follows the live bot, with independent orbit input.
    // The retail camera object still builds the frustum, view and projection.
    state.fallbackHeading = std::remainder(state.fallbackHeading + 0.020f * state.secondYaw, 6.2831853f);
    const float x = std::sin(state.fallbackHeading);
    const float z = std::cos(state.fallbackHeading);
    constexpr float radius = 5.2f;
    constexpr float height = 2.4f;
    constexpr float targetHeight = 1.1f;
    const float length = std::hypot(radius, height - targetHeight);
    write(ram, camera + 0x1e0, Vector{target[0] - x * radius, target[1] + height, target[2] - z * radius, 1.0f});
    write(ram, camera + 0x1f0, Vector{x * radius / length, (targetHeight - height) / length, z * radius / length, 0.0f});
    write(ram, camera + 0x200, Vector{0.0f, 1.0f, 0.0f, 0.0f});
    if (!state.reportedFallback) {
        std::fprintf(stderr, "[lan-camera] generation=%u solver=fallback target=%08x camera=%08x\n",
                     state.generation, state.secondTarget, camera);
        state.reportedFallback = true;
    }
    return true;
}

void captureConstructor(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    if (ctx->pc == createCameraman && GPR_U32(ctx, 31) == 0x01344818u) {
        for (uint32_t i = 0; i < state.constructorArguments.size(); ++i)
            state.constructorArguments[i] = GPR_U32(ctx, 4 + i);
        state.constructorFov = ctx->f[12];
        state.haveConstructor = true;
    }
    original<createCameraman>(ram, ctx, runtime);
}

void resetManager(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    if (ctx->pc == initManager)
        resetArena();
    original<initManager>(ram, ctx, runtime);
}

void finishBuild(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    state.secondContext = GPR_U32(ctx, 2);
    *ctx = state.saved;
    state.building = false;

    const auto firstCamera = cameraObject(ram, state.primary);
    const auto secondCamera = cameraObject(ram, state.second);
    if (!firstCamera || !secondCamera || firstCamera == secondCamera || !valid(state.secondContext, 0x6a0) ||
        state.secondContext == worldContext || read(ram, slotAddress(state.slot)) ||
        secondWander(ram) != state.secondTarget) {
        state.second = 0;
        state.allocationFailed = true;
        std::fprintf(stderr, "[lan-camera] native camera allocation rejected\n");
        return original<updateManager>(ram, ctx, runtime);
    }

    // Seed the new camera with the current eye, direction and up vector. Each
    // camera then computes its own target motion, collision and matrices.
    std::memcpy(ram + secondCamera + 0x1e0, ram + firstCamera + 0x1e0, 0x30);
    copyScissor(ram, firstCamera, secondCamera);
    attachCamera(ram, state.slot, state.secondTarget);
    std::fprintf(stderr, "[lan-camera] create p1=%08x p2=%08x man1=%08x man2=%08x slot=%u context-alt=%08x\n",
                 firstCamera, secondCamera, state.primary, state.second, state.slot, state.secondContext);
    original<updateManager>(ram, ctx, runtime);
}

void startContext(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    state.second = GPR_U32(ctx, 2);
    SET_GPR_U32(ctx, 31, afterCreateContext);
    if (runtime->callGuest(ram, ctx, createContext, afterCreateContext, afterCreateCameraman,
                           PS2Runtime::GuestBranchKind::DirectCall, "LAN QA create camera context"))
        finishBuild(ram, ctx, runtime);
}

void tickManager(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    if (ctx->pc != updateManager || state.building || !state.haveConstructor)
        return original<updateManager>(ram, ctx, runtime);

    const auto primary = primaryCameraman(ram);
    const auto first = firstWander(ram);
    const auto second = secondWander(ram);
    const auto firstCamera = cameraObject(ram, primary);
    const auto encounter = quadratus(ram);
    const bool playable = encounter.playable && second && first && first != second && firstCamera &&
                          read(ram, primary + 0x1c) == first && read(ram, primary + 4) < 2;
    if (state.attached) {
        if (read(ram, slotAddress(state.slot)) != state.second) {
            state.attached = false;
            state.completedTick = 0;
        } else if (!playable || encounter.generation != state.generation ||
                   primary != state.primary || second != state.secondTarget) {
            write(ram, slotAddress(state.slot), 0u);
            const auto count = read(ram, manager + 4);
            if (count) write(ram, manager + 4, count - 1u);
            state.attached = false;
            state.completedTick = 0;
            state.displayedCamera = 0;
            return original<updateManager>(ram, ctx, runtime);
        } else {
            const auto previousTarget = read(ram, state.second + 0x1c);
            if (previousTarget != second && !state.targetRejected) {
                std::fprintf(stderr, "[lan-camera] native target fell back from p2=%08x to %08x\n",
                             second, previousTarget);
                state.targetRejected = true;
            }
            write(ram, state.second + 0x1c, second);
            copyScissor(ram, firstCamera, cameraObject(ram, state.second));
            return original<updateManager>(ram, ctx, runtime);
        }
    }
    if (!playable || state.allocationFailed || read(ram, manager + 4) >= slotCount)
        return original<updateManager>(ram, ctx, runtime);

    const auto hostPosition = read<Vector>(ram, first + 0xa0);
    const auto botPosition = read<Vector>(ram, second + 0xa0);
    if (!finitePosition(hostPosition) || !finitePosition(botPosition) || distance(hostPosition, botPosition) > 60.0f)
        return original<updateManager>(ram, ctx, runtime);

    const auto slot = freeSlot(ram);
    if (slot == slotCount)
        return original<updateManager>(ram, ctx, runtime);

    state.primary = primary;
    state.generation = encounter.generation;
    if (state.second && cameraObject(ram, state.second)) {
        attachCamera(ram, slot, second);
        return original<updateManager>(ram, ctx, runtime);
    }

    state.saved = *ctx;
    state.building = true;
    state.secondTarget = second;
    state.slot = slot;
    for (uint32_t i = 0; i < state.constructorArguments.size(); ++i)
        SET_GPR_U32(ctx, 4 + i, state.constructorArguments[i]);
    ctx->f[12] = state.constructorFov;
    SET_GPR_U32(ctx, 31, afterCreateCameraman);
    if (runtime->callGuest(ram, ctx, createCameraman, afterCreateCameraman, updateManager,
                           PS2Runtime::GuestBranchKind::DirectCall, "LAN QA create cameraman"))
        startContext(ram, ctx, runtime);
}

void anchor(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    // doit_cameraman keeps its own this pointer in s0 across the setter call.
    if (state.second && GPR_U32(ctx, 31) == 0x0141cd20u && GPR_U32(ctx, 16) == state.second) {
        ctx->pc = GPR_U32(ctx, 31);
        return;
    }
    original<setStreamingAnchor>(ram, ctx, runtime);
}

void rightAnalog(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    // The native gameplay camera keeps its cameraman in s3 at this call site.
    if (state.second && GPR_U32(ctx, 31) == 0x0141ead8u && GPR_U32(ctx, 19) == state.second) {
        // Turn and settle, then reverse on the next interval. The original
        // camera controller consumes these samples through its normal input path.
        const auto phase = state.secondAnalogReads++ % 240u;
        const float yaw = phase < 60 ? 0.62f : phase < 120 ? 0.0f : phase < 180 ? -0.62f : 0.0f;
        state.secondYaw = yaw;
        write(ram, GPR_U32(ctx, 4), yaw);
        write(ram, GPR_U32(ctx, 5), 0.0f);
        ctx->pc = GPR_U32(ctx, 31);
        return;
    }
    original<readRightAnalog>(ram, ctx, runtime);
}

void updateCameraObject(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    if (state.attached && ctx->pc == updateCamera && GPR_U32(ctx, 31) == 0x0141cd34u &&
        GPR_U32(ctx, 16) == state.second && read(ram, state.second + 0x1c) == state.secondTarget) {
        const auto camera = cameraObject(ram, state.second);
        const auto target = read<Vector>(ram, state.secondTarget + 0xa0);
        if (camera && finitePosition(target)) {
            state.fallback = !hasNativePose(ram, camera, target);
            if (!state.fallback || followPose(ram, camera, target)) ++state.completedTick;
        }
    }
    original<updateCamera>(ram, ctx, runtime);
}

void beginCameraFollow(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    if (state.attached && !state.completedTick && ctx->pc == updateGameCamera &&
        GPR_U32(ctx, 5) == state.second) {
        // The manager snapshots the already-selected target before updating.
        // Signal the first target change to the original gameplay controller.
        write(ram, state.second + 0x18, 0u);
    }
    original<updateGameCamera>(ram, ctx, runtime);
}

bool cullingCaller(uint32_t caller) {
    switch (caller) {
    case 0x013d004c: // simpleExecCharaGeometry
    case 0x013cf73c: case 0x013cf768: case 0x013cf914: case 0x013cf938: case 0x013cf950:
    case 0x013cf2d8: case 0x013cf400: case 0x013cf554: case 0x013cfd08: case 0x013cfd20:
    case 0x013cfddc: case 0x013cff4c:
        return true;
    default:
        return false;
    }
}

void selectCullCamera(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto caller = GPR_U32(ctx, 31);
    if (cullingCaller(caller)) {
        if (state.attached && caller == 0x013d004cu) {
            const auto actor = GPR_U32(ctx, 17);
            if (actor == state.secondTarget) ++state.secondCullCalls;
            if (actor == read(ram, state.primary + 0x1c)) ++state.firstCullCalls;
        }
        const auto secondary = state.showSecond ? secondWanderCamera(ram) : 0u;
        if (secondary && state.displayedCamera == secondary) {
            state.cullCamera = secondary;
            SET_GPR_U32(ctx, 2, secondary);
            ctx->pc = caller;
            return;
        }
        state.cullCamera = cameraObject(ram, primaryCameraman(ram));
    }
    original<getMainCamera>(ram, ctx, runtime);
}

void finishWorld(uint8_t* ram, R5900Context* ctx, PS2Runtime*) {
    state.updatingContext = false;
    state.displayedCamera = state.nextDisplayedCamera;
    ctx->pc = GPR_U32(&state.saved, 31);
    SET_GPR_U64(ctx, 31, GPR_U64(&state.saved, 31));
    ++state.projectionFrame;
    if (++state.samples != 1 && state.samples % 30 != 0) return;

    const auto main = cameraObject(ram, state.primary);
    const auto other = cameraObject(ram, state.second);
    const auto index = read(ram, contextIndex);
    const auto renderContext = index < 32 ? read(ram, contextStack + index * 4) : 0;
    const auto vector = [ram](uint32_t address, uint32_t i) { return read<float>(ram, address + i * 4); };
    const auto firstContext = state.showSecond ? state.secondContext : worldContext;
    const auto otherContext = state.showSecond ? worldContext : state.secondContext;
    std::fprintf(stderr,
        "[lan-camera] generation=%u sample=%u frame=%llu solver=%s world-camera=%08x alternate-camera=%08x render-context=%08x cull=%08x "
        "p1=%08x p2=%08x target1=%08x target2=%08x anchor=%08x analog2=%u "
        "p1-eye=%.3f,%.3f,%.3f p2-eye=%.3f,%.3f,%.3f p1-dir=%.5f,%.5f,%.5f p2-dir=%.5f,%.5f,%.5f "
        "p2-native-eye=%.3f,%.3f,%.3f p2-mode=%u wander-cull-p1=%u wander-cull-p2=%u\n",
        state.generation, state.projectionFrame,
        static_cast<unsigned long long>(ps2_stats::vif1Chains.load(std::memory_order_relaxed)),
        state.fallback ? "fallback" : "native",
        state.displayedCamera, state.alternateCamera,
        renderContext, state.cullCamera, main, other,
        read(ram, state.primary + 0x1c), read(ram, state.second + 0x1c), read(ram, streamingAnchor),
        state.secondAnalogReads, vector(firstContext + 0x140, 0), vector(firstContext + 0x140, 1),
        vector(firstContext + 0x140, 2), vector(otherContext + 0x140, 0), vector(otherContext + 0x140, 1),
        vector(otherContext + 0x140, 2), vector(firstContext + 0x150, 0), vector(firstContext + 0x150, 1),
        vector(firstContext + 0x150, 2), vector(otherContext + 0x150, 0), vector(otherContext + 0x150, 1),
        vector(otherContext + 0x150, 2), vector(state.second + 0x14b0, 0), vector(state.second + 0x14b0, 1),
        vector(state.second + 0x14b0, 2), read(ram, state.second + 0x1380), state.firstCullCalls, state.secondCullCalls);
}

void startWorld(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    *ctx = state.saved;
    if (state.showSecond)
        SET_GPR_U32(ctx, 5, cameraObject(ram, state.second));
    state.nextDisplayedCamera = GPR_U32(ctx, 5);
    SET_GPR_U32(ctx, 31, afterWorldContext);
    if (runtime->callGuest(ram, ctx, updateContext, afterWorldContext, afterAlternateContext,
                           PS2Runtime::GuestBranchKind::DirectCall, "LAN QA update displayed context"))
        finishWorld(ram, ctx, runtime);
}

void composeContexts(uint8_t* ram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto second = secondWanderCamera(ram);
    if (ctx->pc != updateContext || state.updatingContext || GPR_U32(ctx, 4) != worldContext ||
        GPR_U32(ctx, 31) != 0x01345250u || !second || !state.secondContext)
        return original<updateContext>(ram, ctx, runtime);

    state.saved = *ctx;
    state.updatingContext = true;
    SET_GPR_U32(ctx, 4, state.secondContext);
    if (!state.showSecond) SET_GPR_U32(ctx, 5, second);
    state.alternateCamera = GPR_U32(ctx, 5);
    SET_GPR_U32(ctx, 31, afterAlternateContext);
    if (runtime->callGuest(ram, ctx, updateContext, afterAlternateContext, updateContext,
                           PS2Runtime::GuestBranchKind::DirectCall, "LAN QA update alternate context"))
        startWorld(ram, ctx, runtime);
}

template<uint32_t Address>
bool hook(PS2Runtime& runtime, PS2Runtime::RecompiledFunction replacement) {
    original<Address> = runtime.lookupFunction(Address);
    return runtime.registerFunction(Address, replacement);
}

} // namespace

bool installCamera(PS2Runtime& runtime) {
    const char* mode = std::getenv("SOTC_LAN_CAMERA");
    if (!mode || (std::strcmp(mode, "p1") && std::strcmp(mode, "p2"))) return false;
    if (!runtime.hasFunction(updateManager)) return false;
    if (runtime.lookupFunction(updateManager) == tickManager) return true;

    for (const auto address : {createCameraman, initManager, getMainCamera, createContext,
                               updateContext, setStreamingAnchor, readRightAnalog, updateCamera, updateGameCamera})
        if (!runtime.hasFunction(address)) {
            std::fprintf(stderr, "[lan-camera] missing USA function %08x\n", address);
            return false;
        }
    for (const auto address : {afterCreateCameraman, afterCreateContext, afterAlternateContext, afterWorldContext})
        if (runtime.hasFunction(address)) {
            std::fprintf(stderr, "[lan-camera] unavailable QA continuation %08x\n", address);
            return false;
        }

    state = {};
    state.showSecond = !std::strcmp(mode, "p2");
    const bool installed = runtime.registerFunction(afterCreateCameraman, startContext) &&
                           runtime.registerFunction(afterCreateContext, finishBuild) &&
                           runtime.registerFunction(afterAlternateContext, startWorld) &&
                           runtime.registerFunction(afterWorldContext, finishWorld) &&
                           hook<createCameraman>(runtime, captureConstructor) &&
                           hook<initManager>(runtime, resetManager) &&
                           hook<getMainCamera>(runtime, selectCullCamera) &&
                           hook<updateContext>(runtime, composeContexts) &&
                           hook<setStreamingAnchor>(runtime, anchor) &&
                           hook<readRightAnalog>(runtime, rightAnalog) &&
                           hook<updateCamera>(runtime, updateCameraObject) &&
                           hook<updateGameCamera>(runtime, beginCameraFollow) &&
                           hook<updateManager>(runtime, tickManager);
    if (installed) {
        setWanderCamera(secondWanderCamera);
        std::fprintf(stderr, "[lan-camera] view=%s\n", mode);
    }
    return installed;
}

} // namespace sotc::lan::qa
