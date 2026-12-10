#pragma once

#include "sotc_free_roam.h"
#include "runtime/ps2_stats.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gaius_blade_qa
{
using sotc_free_roam::inRam;
using sotc_free_roam::word;
using Point = std::array<float, 3>;

inline PS2Runtime::RecompiledFunction originalGripRay = nullptr;

inline void observeGripRay(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
{
    constexpr uint32_t playerGripReturn = 0x013CA41Cu;
    const auto geometry = GPR_U32(ctx, 4);
    const auto caller = GPR_U32(ctx, 31);
    originalGripRay(ram, ctx, runtime);
    if (caller != playerGripReturn || ctx->pc != caller || !inRam(geometry, 0x34u))
        return;
    const auto frame = ps2_stats::vblanks.load(std::memory_order_relaxed);
    const bool hit = GPR_U32(ctx, 2) != 0;
    static uint64_t nextMiss = 0;
    if (!hit && frame < nextMiss)
        return;
    if (!hit)
        nextMiss = frame + 30u;
    std::fprintf(stderr, "[gaius-grip] v=%llu hit=%u owner=%08x face=%08x kind=%u\n",
                 static_cast<unsigned long long>(frame), hit,
                 hit ? word(ram, geometry) : 0u, hit ? word(ram, geometry + 4u) : 0u,
                 hit ? word(ram, geometry + 0x30u) : 0u);
}

inline void install(PS2Runtime &runtime)
{
    constexpr uint32_t gripRay = 0x0137D238u;
    if (std::getenv("SOTC_QA_GAIUS_GRIP") && !originalGripRay && runtime.hasFunction(gripRay))
    {
        originalGripRay = runtime.lookupFunction(gripRay);
        runtime.registerFunction(gripRay, observeGripRay);
    }
}

inline bool point(const uint8_t *ram, uint32_t address, Point &result)
{
    if (!inRam(address, sizeof(result)))
        return false;
    std::memcpy(result.data(), ram + address, sizeof(result));
    return std::isfinite(result[0]) && std::isfinite(result[1]) && std::isfinite(result[2]);
}

inline bool handBladeAxis(const uint8_t *ram, uint32_t actor, Point &hilt, Point &tip)
{
    constexpr uint32_t hand = 20u;
    constexpr float length = 14.3f;
    const uint32_t matrices = word(ram, actor + 0x1E8u);
    if (!inRam(matrices, (hand + 1u) * 64u))
        return false;
    const uint32_t frame = matrices + hand * 64u;
    Point direction{};
    if (!point(ram, frame, direction) || !point(ram, frame + 48u, hilt))
        return false;
    const float scale = std::hypot(direction[0], direction[1], direction[2]);
    if (scale < 0.25f || scale > 4.f)
        return false;
    for (unsigned axis = 0; axis < 3; ++axis)
        tip[axis] = hilt[axis] + direction[axis] * length;
    return true;
}

struct Surface
{
    Point aim{};
    float score = 1e6f;
    uint32_t face{};
    uint32_t attribute{};
};

inline Surface approachSurface(const uint8_t *ram, uint32_t layout, uint32_t part,
                               const Point &player, float minimumLocalX)
{
    const uint32_t descriptor = word(ram, layout + 0x184u);
    const uint32_t header = inRam(descriptor, 0x24u) ? word(ram, descriptor + 0x20u) : 0u;
    if (!inRam(header, 0x38u) || part >= word(ram, header + 4u))
        return {};

    // GetCollisionDBVertexPoint's rigid path uses each part's own face table
    // and world matrix. Its shared/skinned path omits the blade's rigid faces.
    const uint32_t matrices = word(ram, layout + 0x15Cu);
    const uint32_t records = word(ram, header + 8u);
    if (!inRam(records, (part + 1u) * 0x90u) || !inRam(matrices, (part + 1u) * 64u))
        return {};
    const uint32_t record = records + part * 0x90u;
    const bool compact = ram[record + 8u] != 0;
    const uint32_t faceStride = compact ? 20u : 52u;
    const uint32_t vertexStride = compact ? 6u : 16u;
    const uint32_t faces = word(ram, record + 0x14u);
    const uint32_t faceCount = word(ram, record + 0x10u);
    const uint32_t attributes = word(ram, header + 0x34u);
    const uint32_t attributeCount = word(ram, header + 0x30u);
    if (faceCount > 4096u || attributeCount > 4096u ||
        !inRam(faces, faceCount * faceStride) || !inRam(attributes, attributeCount * 16u))
        return {};
    const uint32_t vertexCount = word(ram, record);
    const uint32_t vertices = word(ram, record + 4u);
    if (vertexCount > 8192u || !inRam(vertices, vertexCount * vertexStride))
        return {};
    std::array<float, 8> decoder{};
    if (compact)
    {
        const uint32_t decoderAddress = word(ram, record + 0xCu);
        if (!inRam(decoderAddress, sizeof(decoder)))
            return {};
        std::memcpy(decoder.data(), ram + decoderAddress, sizeof(decoder));
    }
    std::array<float, 16> matrix{};
    std::memcpy(matrix.data(), ram + matrices + part * 64u, sizeof(matrix));
    Surface best;
    for (uint32_t faceIndex = 0; faceIndex < faceCount; ++faceIndex)
    {
        const uint32_t face = faces + faceIndex * faceStride;
        const uint32_t attrIndex = compact ? word(ram, face) & 0xFFFFu : word(ram, face + 0x30u);
        if (attrIndex >= attributeCount)
            continue;
        const uint32_t attribute = word(ram, attributes + attrIndex * 16u);
        std::array<Point, 3> world{};
        std::array<float, 3> longitude{};
        unsigned count = 0;
        for (unsigned index = 0; index < world.size(); ++index)
        {
            const uint32_t vertex = compact ? word(ram, face + (index + 1u) * 2u) & 0xFFFFu
                                            : word(ram, face + index * 4u);
            if (vertex >= vertexCount)
                break;
            std::array<float, 4> local{0.f, 0.f, 0.f, 1.f};
            const uint32_t vertexAddress = vertices + vertex * vertexStride;
            if (compact)
            {
                std::array<int16_t, 3> encoded{};
                std::memcpy(encoded.data(), ram + vertexAddress, sizeof(encoded));
                for (unsigned axis = 0; axis < 3u; ++axis)
                    local[axis] = decoder[axis] + encoded[axis] * decoder[4u + axis] / 32768.f;
            }
            else
                std::memcpy(local.data(), ram + vertexAddress, sizeof(Point));
            longitude[index] = local[0];
            for (unsigned axis = 0; axis < 3u; ++axis)
                for (unsigned column = 0; column < 4u; ++column)
                    world[index][axis] += matrix[column * 4u + axis] * local[column];
            ++count;
        }
        if (count != world.size())
            continue;
        // Sample low points on each triangle towards its interior, so a tip at
        // floor level still gives Wander a target on the blade's surface.
        for (unsigned vertex = 0; vertex < world.size(); ++vertex)
        {
            if (longitude[vertex] < minimumLocalX)
                continue;
            Point aim{};
            for (unsigned axis = 0; axis < 3u; ++axis)
                aim[axis] = world[vertex][axis] * 0.7f + world[(vertex + 1u) % 3u][axis] * 0.15f +
                            world[(vertex + 2u) % 3u][axis] * 0.15f;
            const float height = aim[1] - player[1];
            if (height < -0.5f || height > 3.0f)
                continue;
            const float score = std::hypot(aim[0] - player[0], aim[2] - player[2]) +
                                std::abs(height - 0.65f) * 2.f + ((attribute & 4u) ? 0.f : 1.f);
            if (score < best.score)
                best = {aim, score, faceIndex, attribute};
        }
    }
    return best;
}

inline void reportSurface(uint32_t object, uint32_t part, uint64_t frame, const Surface &result)
{
    if (result.score < 1e6f)
        std::fprintf(stderr, "[qa-knight-blade] v=%llu object=%08x part=%u face=%u attr=%08x aim=(%.3f,%.3f,%.3f)\n",
                     static_cast<unsigned long long>(frame), object, part, result.face, result.attribute,
                     result.aim[0], result.aim[1], result.aim[2]);
}

inline void report(const uint8_t *ram, uint32_t actor, uint32_t player, uint64_t frame)
{
    static const bool enabled = std::getenv("SOTC_QA_KNIGHT_NODES");
    if (!enabled || sotc_free_roam::chosenBoss != 3u || !inRam(actor, 0x3ECu) || ram[actor + 8u] != 9u)
        return;
    Point wander{};
    if (!inRam(player, 0x724u) || !point(ram, player + 0xA0u, wander))
        return;
    const uint32_t contact = player + 0x90u + 0xC0u;
    const uint32_t kind = word(ram, contact + 0x30u);
    const uint32_t owner = word(ram, player + 0x90u + 0x124u) && kind >= 2u && kind <= 4u
        ? word(ram, contact) : 0u;
    const uint32_t face = owner ? word(ram, contact + 4u) : 0u;
    std::fprintf(stderr, "[qa-knight-contact] v=%llu owner=%08x kind=%u face=%08x attr=%08x\n",
                 static_cast<unsigned long long>(frame), owner, owner ? kind : 0u, face,
                 owner ? word(ram, player + 0x90u + 0x690u) : 0u);

    Point hilt{}, tip{};
    if (handBladeAxis(ram, actor, hilt, tip))
        std::fprintf(stderr, "[qa-knight-blade-axis] v=%llu hilt=(%.3f,%.3f,%.3f) tip=(%.3f,%.3f,%.3f)\n",
                     static_cast<unsigned long long>(frame), hilt[0], hilt[1], hilt[2], tip[0], tip[1], tip[2]);
    // The disc's rigid blade vertices are on hand part 20 and reach
    // +14.33 along its local X axis. Ignore faces around the grip itself.
    reportSurface(actor, 20u, frame, approachSurface(ram, actor + 0x90u, 20u, wander, 5.f));
}
}
