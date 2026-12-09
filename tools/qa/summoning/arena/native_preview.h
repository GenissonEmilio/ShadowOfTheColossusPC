#pragma once

#include "runtime/native_renderer.h"
#include "qa_placement.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace bacia_qa
{
struct MeshVertex
{
    float position[3];
    float normal[3];
    float uv[2];
    uint8_t colour[4];
};
static_assert(sizeof(MeshVertex) == 36);

constexpr std::size_t materialCount = 3;
using Mesh = std::array<std::vector<native_renderer::Vertex>, materialCount>;

struct Material
{
    const char *name;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t levels = 0;
    std::vector<uint8_t> pixels;
};

inline const char *nameOverride(const char *variable, const char *fallback)
{
    const char *name = std::getenv(variable);
    return name && *name ? name : fallback;
}

inline std::array<Material, materialCount> materials{{
    {nameOverride("SOTC_QA_BACIA_FLOOR_NTO", std::getenv("SOTC_PRIVATE_BACIA_SKIP_SHRINE")
        ? "slow_hw_stone_ground_01" : "mk_dryground01_mip")},
    {nameOverride("SOTC_QA_BACIA_ROCK_NTO", "mk_pose_wall_mip")},
    {nameOverride("SOTC_QA_BACIA_WALL_NTO", "slow_mk_world_wall_mip01")},
}};
inline constexpr uint64_t meshBase = 0x424153414C540020ull;
inline constexpr uint64_t texturedMeshBase = meshBase + materialCount;
inline constexpr uint64_t textureBase = 0x424153414C542000ull;

inline bool enabled()
{
    static const bool isolated =
        (std::getenv("SOTC_FREE_ROAM_BOSS") || std::getenv("SOTC_PRIVATE_CAMPAIGN_RECORDING")) &&
        std::getenv("PS2X_HIDDEN_WINDOW") && std::getenv("PS2X_MEMCARD_DIR") && std::getenv("PS2X_STATE_DIR");
    return isolated && std::getenv("SOTC_QA_BACIA_MESH");
}

inline std::string_view textureName(const uint8_t *ram, uint32_t header)
{
    const uint32_t offset = header & 0x1FFFFFFu;
    constexpr uint32_t nameBytes = 30u;
    if (offset < nameBytes)
        return {};
    const auto *name = reinterpret_cast<const char *>(ram + offset - nameBytes);
    for (uint32_t n = 0; n < nameBytes; ++n)
    {
        const char c = name[n];
        if (c == 0)
            return n ? std::string_view(name, n) : std::string_view{};
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return {};
    }
    return {name, nameBytes};
}

template<class Decode>
void observeTexture(const uint8_t *ram, uint32_t header, uint32_t width, uint32_t height, Decode decode)
{
    if (!enabled())
        return;
    const std::string_view name = textureName(ram, header);
    if (name.empty())
        return;
    static const bool catalog = std::getenv("SOTC_QA_BACIA_TEXTURE_CATALOG") != nullptr;
    static std::unordered_set<std::string> seen;
    if (catalog && seen.size() < 1024 && seen.emplace(name).second)
        std::fprintf(stderr, "[bacia-tex] catalog %.*s %ux%u\n", static_cast<int>(name.size()), name.data(), width, height);

    for (std::size_t role = 0; role < materials.size(); ++role)
    {
        auto &material = materials[role];
        if (name != material.name || !material.pixels.empty())
            continue;
        uint32_t levels = 0;
        std::vector<uint8_t> original;
        if (!decode(original, levels) || !levels)
            return;
        material.width = width;
        material.height = height;
        material.levels = levels;
        material.pixels = std::move(original);
        std::fprintf(stderr, "[bacia-tex] original role=%zu name=%s size=%ux%u levels=%u\n",
                     role, material.name, width, height, levels);
    }
}

inline Mesh readMesh(const char *path)
{
    std::ifstream file(path, std::ios::binary);
    std::array<char, 8> magic{};
    std::array<uint32_t, materialCount> counts{};
    if (!file.read(magic.data(), magic.size()) || std::string_view(magic.data(), magic.size()) != "BASALT02" ||
        !file.read(reinterpret_cast<char *>(counts.data()), sizeof(counts)))
        return {};
    uint64_t total = 0;
    for (const uint32_t count : counts)
    {
        total += count;
        if (!count || total > 65535u || count % 3u)
            return {};
    }
    Mesh mesh;
    for (std::size_t role = 0; role < counts.size(); ++role)
    {
        auto &vertices = mesh[role];
        vertices.reserve(counts[role]);
        for (uint32_t index = 0; index < counts[role]; ++index)
        {
            MeshVertex entry{};
            if (!file.read(reinterpret_cast<char *>(&entry), sizeof(entry)))
                return {};
            for (const float coord : entry.position)
                if (!std::isfinite(coord) || std::abs(coord) > 128.f)
                    return {};
            for (const float coord : entry.uv)
                if (!std::isfinite(coord) || std::abs(coord) > 128.f)
                    return {};
            const auto &n = entry.normal;
            const float normSquared = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
            if (!std::isfinite(normSquared) || std::abs(normSquared - 1.f) > 1e-3f || entry.colour[3] != 128u)
                return {};
            const auto &p = entry.position;
            const auto &c = entry.colour;
            vertices.push_back({p[0], p[1], p[2], n[0], n[1], n[2], entry.uv[0], entry.uv[1], c[0], c[1], c[2], c[3]});
        }
    }
    return file.peek() == std::char_traits<char>::eof() ? mesh : Mesh{};
}

inline bool isLegacyTerrain(const float transform[16])
{
    return independentArenaActive.load(std::memory_order_acquire) &&
           transform[13] < independentArenaOrigin()[1] - 30.f;
}

inline unsigned draw(uint64_t frame, uint64_t vblank, const float camera[16])
{
    if (!enabled())
        return 0;
    const bool independent = independentArenaActive.load(std::memory_order_acquire);
    if (independentArenaRequested() ? !independent : vblank < 6000u)
        return 0;
    static uint64_t drawnFrame = UINT64_MAX;
    if (drawnFrame == frame)
        return 0;
    drawnFrame = frame;

    static const auto mesh = readMesh(std::getenv("SOTC_QA_BACIA_MESH"));
    const auto &origin = independent ? independentArenaOrigin() :
        (std::getenv("SOTC_QA_BACIA_WALK") ? walkTestOrigin : previewOrigin);
    float clip[16];
    std::copy(camera, camera + 16, clip);
    for (unsigned row = 0; row < 4u; ++row)
        clip[12u + row] += camera[row] * origin[0] + camera[4u + row] * origin[1] + camera[8u + row] * origin[2];

    static unsigned reported = 0;
    unsigned draws = 0;
    for (std::size_t role = 0; role < mesh.size(); ++role)
    {
        const auto &vertices = mesh[role];
        if (vertices.empty())
            continue;
        const auto &material = materials[role];
        const bool textured = !material.pixels.empty();
        const uint64_t meshId = (textured ? texturedMeshBase : meshBase) + role;
        native_renderer::DrawState state;
        if (textured)
        {
            state.texture = textureBase + role;
            if (!native_renderer::hasTexture(state.texture))
                native_renderer::uploadTexture(state.texture, material.width, material.height,
                                               material.pixels.data(), material.levels);
            state.maxLod = static_cast<float>(material.levels - 1u);
            if (!(reported & (1u << role)))
            {
                reported |= 1u << role;
                std::fprintf(stderr, "[bacia-tex] drawing original role=%zu name=%s vertices=%zu\n",
                             role, material.name, vertices.size());
            }
        }
        if (!native_renderer::hasMesh(meshId))
        {
            if (textured)
            {
                auto neutral = vertices;
                for (auto &vertex : neutral)
                    vertex.r = vertex.g = vertex.b = 128;
                native_renderer::uploadMesh(meshId, neutral.data(), static_cast<uint32_t>(neutral.size()));
            }
            else
                native_renderer::uploadMesh(meshId, vertices.data(), static_cast<uint32_t>(vertices.size()));
        }
        state.blend = native_renderer::Blend::Opaque;
        state.order = 4;
        native_renderer::draw(meshId, clip, state);
        ++draws;
    }
    return draws;
}
} // namespace bacia_qa
