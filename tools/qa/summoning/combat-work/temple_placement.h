#pragma once

#include "sotc_free_roam.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <charconv>
#include <random>
#include <cstring>

namespace temple_placement {

constexpr uint32_t kPrivateOrigin = 0x000FFFF0u;

inline constexpr std::array<float, 3> knightAnchor{-311.81f, 46.46f, -188.68f};

inline bool matchesKnightAnchor(const std::array<float, 3> &position)
{
    return std::abs(position[0] - knightAnchor[0]) < 0.25f &&
           std::abs(position[1] - knightAnchor[1]) < 0.25f &&
           std::abs(position[2] - knightAnchor[2]) < 0.25f;
}

inline bool shrineDestination(std::array<float, 3> &destination)
{
    // Begin one unit above the floor sample from Wander by the altar.
    destination = {-300.01f, 12.31f, -278.04f};
    const char *overridePosition = std::getenv("SOTC_PRIVATE_SHRINE_ANCHOR");
    if (!overridePosition)
    {
        if (const char *seedText = std::getenv("SOTC_PRIVATE_SHRINE_RANDOM_SEED"))
        {
            uint32_t seed = 0u;
            const char *end = seedText + std::strlen(seedText);
            const auto parsed = std::from_chars(seedText, end, seed);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                return false;

            static constexpr std::array<std::array<float, 3>, 2> sites{{
                {-291.f, -1.83f, -236.f},
                {-295.f, -0.47f, -245.f},
            }};
            const size_t choice = std::mt19937(seed)() & 1u;
            destination = sites[choice];
            static bool announced = false;
            if (!announced) {
                announced = true;
                std::fprintf(stderr, "[temple-placement] random seed=%u site=%zu pos=(%.3f,%.3f,%.3f)\n",
                             seed, choice, destination[0], destination[1], destination[2]);
            }
        }
        return true;
    }
    char trailing = 0;
    return std::sscanf(overridePosition, "%f,%f,%f %c", &destination[0], &destination[1],
                       &destination[2], &trailing) == 3 &&
           std::isfinite(destination[0]) && std::isfinite(destination[1]) &&
           std::isfinite(destination[2]);
}

inline void beforeLoad(uint8_t *ram, R5900Context *ctx, PS2Runtime *)
{
    using sotc_free_roam::inRam;
    using sotc_free_roam::word;

    // initstage publishes the selected sheet and area here. initlayout's direct
    // loadObj caller builds a local transform, so the sheet stays intact.
    if (word(ram, 0x01466A9Cu) != 271u || word(ram, 0x01466AA0u) != 45u ||
        GPR_U32(ctx, 31) != 0x013604B8u)
        return;

    const uint32_t parameters = GPR_U32(ctx, 5);
    if (!inRam(parameters, 16u)) return;
    // initlayout supplies the world origin. Its helper at 0x01360068
    // supplies a local offset, a quaternion from GetQuaternionByDegEulerYXZ,
    // and scale from the 0x4C-byte layout row.
    const uint32_t originPointer = word(ram, parameters);
    const uint32_t translation = word(ram, parameters + 4u);
    const uint32_t orientation = word(ram, parameters + 8u);
    const uint32_t scalePointer = word(ram, parameters + 12u);
    if (!inRam(originPointer, 16u) || !inRam(translation, 16u) ||
        !inRam(orientation, 16u) || !inRam(scalePointer, 16u))
        return;

    std::array<float, 3> origin{}, local{}, scale{};
    std::array<float, 4> rotation{};
    std::memcpy(origin.data(), ram + originPointer, sizeof(origin));
    std::memcpy(local.data(), ram + translation, sizeof(local));
    std::memcpy(rotation.data(), ram + orientation, sizeof(rotation));
    std::memcpy(scale.data(), ram + scalePointer, sizeof(scale));
    if (std::getenv("SOTC_PRIVATE_SHIFT_STAGE_ORIGIN") && origin[0] == -300.f &&
        origin[1] == 0.f && origin[2] == -300.f)
    {
        std::array<float, 3> destination{};
        if (shrineDestination(destination))
        {
            const std::array<float, 4> shifted{
                origin[0] + destination[0] - (-311.807f),
                origin[1] + destination[1] - 46.464f,
                origin[2] + destination[2] - (-188.675f),
                1.f,
            };
            const uint32_t pointer = kPrivateOrigin;
            std::memcpy(ram + kPrivateOrigin, shifted.data(), sizeof(shifted));
            std::memcpy(ram + parameters, &pointer, sizeof(pointer));
            std::fprintf(stderr, "[temple-placement] translated stage origin=(%.3f,%.3f,%.3f)\n",
                         shifted[0], shifted[1], shifted[2]);
            return;
        }
    }
    const std::array<float, 3> world{origin[0] + local[0], origin[1] + local[1], origin[2] + local[2]};
    const bool match = matchesKnightAnchor(world);
    std::fprintf(stderr, "[temple-placement] layout record=%08x origin=(%.3f,%.3f,%.3f)"
                         " offset=(%.3f,%.3f,%.3f) rotation=(%.3f,%.3f,%.3f,%.3f)"
                         " scale=(%.3f,%.3f,%.3f) anchor=%d\n",
                 GPR_U32(ctx, 4), origin[0], origin[1], origin[2], local[0], local[1], local[2],
                 rotation[0], rotation[1], rotation[2], rotation[3], scale[0], scale[1], scale[2], int(match));
    std::array<float, 3> destination{};
    if (!match || !shrineDestination(destination)) return;
    for (size_t axis = 0; axis < local.size(); ++axis)
        local[axis] += destination[axis] - world[axis];
    std::memcpy(ram + translation, local.data(), sizeof(local));
    std::fprintf(stderr, "[temple-placement] applied layout xyz=(%.3f,%.3f,%.3f)\n",
                 destination[0], destination[1], destination[2]);
}

// Call on entry to SetObjectGeo (0x01341320) during an active Shrine probe.
inline void beforeScriptPosition(uint8_t *ram, R5900Context *ctx, PS2Runtime *)
{
    using sotc_free_roam::inRam;
    using sotc_free_roam::word;
    const uint32_t index = word(ram, 0x01465908u) & 0xffffu;
    if (!index) return;
    const uint32_t actor = word(ram, 0x0021B900u + index * 24u);
    if (actor != GPR_U32(ctx, 4) || !inRam(actor, 12u) || ram[actor + 8u] != 9u) return;
    const uint32_t translation = GPR_U32(ctx, 6);
    if (!inRam(translation, 16u)) return;
    std::array<float, 3> source{};
    std::memcpy(source.data(), ram + translation, sizeof(source));
    const bool match = matchesKnightAnchor(source);
    static unsigned observations = 0;
    const bool outsideWorld = std::abs(source[0]) > 10000.f ||
                              std::abs(source[1]) > 10000.f || std::abs(source[2]) > 10000.f;
    static bool reportedOutsideWorld = false;
    if (observations++ < 24u || match || (outsideWorld && !reportedOutsideWorld))
        std::fprintf(stderr, "[temple-placement] scripted caller=%08x pos=(%.3f,%.3f,%.3f) anchor=%d\n",
                     GPR_U32(ctx, 31), source[0], source[1], source[2], int(match));
    reportedOutsideWorld |= outsideWorld;
    std::array<float, 3> destination{};
    if (!match || !shrineDestination(destination)) return;
    // Only write to a local vector below this thread's current caller frame.
    const uint32_t stack = GPR_U32(ctx, 29);
    if (translation < stack || translation - stack >= 0x100u) return;
    std::memcpy(ram + translation, destination.data(), sizeof(destination));
    std::fprintf(stderr, "[temple-placement] applied scripted xyz=(%.3f,%.3f,%.3f)\n",
                 destination[0], destination[1], destination[2]);
}

} // namespace temple_placement
