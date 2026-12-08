#pragma once

#include "runtime/native_renderer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace native_renderer::vulkan
{
    // Only merged ranges are stored. Gaps are individually ordered triangles.
    struct AlphaGroup
    {
        uint32_t first, end;
    };

    struct AlphaBounds
    {
        double left = 0, right = 0, bottom = 0, top = 0;
        bool valid = false;

        bool overlaps(const AlphaBounds &other) const
        {
            return left <= other.right && other.left <= right && bottom <= other.top && other.bottom <= top;
        }

        void include(const AlphaBounds &other)
        {
            left = std::min(left, other.left);
            right = std::max(right, other.right);
            bottom = std::min(bottom, other.bottom);
            top = std::max(top, other.top);
        }
    };

    // Match the absolute position-error bound used by the OpenGL alpha path.
    // Around cancellation it scales with the sum of absolute products.
    inline constexpr double AlphaPositionError = 0x1p-18;
    inline constexpr float AlphaPositionLimit = 0x1p32f;

    inline bool validAlphaPositionInput(float value)
    {
        // Retain the NaN and infinity check in builds with fast math.
        return (std::bit_cast<uint32_t>(value) & 0x7fffffffu) <= std::bit_cast<uint32_t>(AlphaPositionLimit);
    }

    inline uint32_t appendDisjointAlphaGroups(const uint8_t *vertices, const uint8_t *indices,
                                              uint32_t triangles, const float *clip, uint32_t width, uint32_t height,
                                              std::vector<AlphaGroup> &groups)
    {
        if (triangles < 2 || !width || !height)
            return 0;

        std::array<std::array<double, 4>, 3> rows;
        for (uint32_t component = 0; component < rows.size(); ++component)
        {
            const uint32_t row = component == 2 ? 3 : component;
            for (uint32_t column = 0; column < 4; ++column)
            {
                const float value = clip[column * 4 + row];
                if (!validAlphaPositionInput(value))
                    return 0;
                rows[component][column] = value;
            }
        }

        const double padX = 2.0 / width, padY = 2.0 / height;
        const auto project = [&](uint32_t index) -> AlphaBounds {
            std::array<float, 3> position;
            std::memcpy(position.data(), vertices + size_t(index) * sizeof(Vertex), position.size() * sizeof(float));
            if (!std::all_of(position.begin(), position.end(), validAlphaPositionInput))
                return {};

            double coord[3], margin[3];
            for (uint32_t component = 0; component < rows.size(); ++component)
            {
                const auto &row = rows[component];
                const double x = row[0] * position[0], y = row[1] * position[1], z = row[2] * position[2];
                const double magnitude = std::abs(x) + std::abs(y) + std::abs(z) + std::abs(row[3]);
                if (magnitude > AlphaPositionLimit)
                    return {};
                coord[component] = x + y + z + row[3];
                margin[component] = AlphaPositionError * (magnitude + 1.0);
            }

            // The projected vertices enclose the clipped triangle when w is
            // safely positive. Leave near-plane cases to the ordered path.
            const double minW = coord[2] - margin[2];
            if (minW < 0.2)
                return {};
            const double invW = 1.0 / coord[2], invMinW = 1.0 / minW;
            const double x = coord[0] * invW, y = coord[1] * invW;
            const double dx = (margin[0] + std::abs(x) * margin[2]) * invMinW +
                              AlphaPositionError * (std::abs(x) + 1.0) + padX;
            const double dy = (margin[1] + std::abs(y) * margin[2]) * invMinW +
                              AlphaPositionError * (std::abs(y) + 1.0) + padY;
            return {x - dx, x + dx, y - dy, y + dy, true};
        };

        // A small direct-mapped cache covers shared vertices in adjacent indexed
        // triangles without clearing a mesh-sized array on each draw.
        struct CachedVertex
        {
            uint32_t index = UINT32_MAX;
            AlphaBounds bounds;
        };
        std::array<CachedVertex, 16> cache;
        const auto vertexBounds = [&](uint32_t vertex) {
            if (!indices)
                return project(vertex);
            uint32_t index;
            std::memcpy(&index, indices + size_t(vertex) * sizeof(index), sizeof(index));
            auto &cached = cache[index % cache.size()];
            if (cached.index != index)
                cached = {index, project(index)};
            return cached.bounds;
        };

        std::array<AlphaBounds, 8> disjoint;
        uint32_t runFirst = 0, runSize = 0, saved = 0;
        const auto flush = [&] {
            if (runSize > 1)
            {
                groups.push_back({runFirst, runFirst + runSize});
                saved += runSize - 1;
            }
            runSize = 0;
        };
        AlphaBounds previousSecond, previousThird;
        for (uint32_t triangle = 0; triangle < triangles; ++triangle)
        {
            const uint32_t first = triangle * 3u;
            // Expanded strips repeat the last two positions of the previous
            // triangle. Other vertex attributes can differ in the triangle list.
            const bool reuseStripVertices = [&] {
                if (indices || !previousThird.valid)
                    return false;
                const auto *vertex = vertices + size_t(first) * sizeof(Vertex);
                constexpr size_t positionBytes = 3 * sizeof(float);
                return std::memcmp(vertex, vertex - 2 * sizeof(Vertex), positionBytes) == 0 &&
                       std::memcmp(vertex + sizeof(Vertex), vertex - sizeof(Vertex), positionBytes) == 0;
            }();
            auto bounds = reuseStripVertices ? previousSecond : vertexBounds(first);
            const auto second = bounds.valid ? (reuseStripVertices ? previousThird : vertexBounds(first + 1u)) : AlphaBounds{};
            const auto third = second.valid ? vertexBounds(first + 2u) : AlphaBounds{};
            if (!indices)
            {
                previousSecond = second;
                previousThird = third;
            }
            if (!third.valid)
            {
                flush();
                continue;
            }
            bounds.include(second);
            bounds.include(third);
            if (runSize == disjoint.size() ||
                std::any_of(disjoint.begin(), disjoint.begin() + runSize, [&](const auto &other) { return bounds.overlaps(other); }))
                flush();
            if (!runSize)
                runFirst = triangle;
            disjoint[runSize++] = bounds;
        }
        flush();
        return saved;
    }

    // In an expanded strip the first position often repeats the preceding
    // triangle's second position. Their projected bounds must overlap there,
    // or an invalid projection already forces a break. Split at those boundaries
    // so isolated triangles need no projection and cannot change the phase plan.
    inline uint32_t appendStripAlphaGroups(const uint8_t *vertices, uint32_t triangles, const float *clip,
                                          uint32_t width, uint32_t height, std::vector<AlphaGroup> &groups)
    {
        uint32_t saved = 0, first = 0;
        for (uint32_t end = 1; end <= triangles; ++end)
        {
            const auto *next = vertices + size_t(end) * 3u * sizeof(Vertex);
            if (end != triangles && std::memcmp(next, next - 2 * sizeof(Vertex), 3 * sizeof(float)) != 0)
                continue;
            if (end - first > 1)
            {
                const auto start = groups.size();
                saved += appendDisjointAlphaGroups(vertices + size_t(first) * 3u * sizeof(Vertex), nullptr,
                                                   end - first, clip, width, height, groups);
                for (auto i = start; i < groups.size(); ++i)
                {
                    groups[i].first += first;
                    groups[i].end += first;
                }
            }
            first = end;
        }
        return saved;
    }

    template <typename Emit>
    void recordPairedAlphaPhases(uint32_t triangles, std::span<const AlphaGroup> merged, Emit emit)
    {
        if (merged.empty())
        {
            emit(false, 0, 3);
            for (uint32_t triangle = 1; triangle < triangles; ++triangle)
                emit((triangle & 1u) != 0, (triangle - 1u) * 3u, 6);
            emit((triangles & 1u) != 0, (triangles - 1u) * 3u, 3);
            return;
        }

        const auto groupEnd = [&merged](uint32_t first) {
            if (merged.empty() || merged.front().first != first)
                return first + 1u;
            const uint32_t end = merged.front().end;
            merged = merged.subspan(1);
            return end;
        };
        uint32_t previous = 0;
        uint32_t next = groupEnd(0);
        emit(false, 0, next * 3u);
        bool depth = true;
        while (next < triangles)
        {
            const uint32_t end = groupEnd(next);
            emit(depth, previous * 3u, (end - previous) * 3u);
            previous = next;
            next = end;
            depth = !depth;
        }
        emit(depth, previous * 3u, (triangles - previous) * 3u);
    }
}
