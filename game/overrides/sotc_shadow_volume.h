#pragma once

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace sotc
{
    // The side walls of a mesh's shadow volumes. Every triangle is extruded into a
    // closed prism, so two neighbours that face the same way put the same wall on
    // their shared edge twice, once outwards and once inwards. The stencil counts
    // +1 and -1 there: the pair changes nothing but covers the screen twice, and a
    // colossus has more than a thousand. Only the walls that do not cancel are kept,
    // each as many times as the count needs, so every pixel's count stays the same.
    class ShadowWalls
    {
    public:
        void begin(size_t vertices, size_t triangles)
        {
            m_points.clear();
            m_walls.clear();
            m_points.reserve(vertices);
            m_walls.reserve(triangles * 3u);
            reset(m_pointSlots, vertices);
            reset(m_wallSlots, triangles * 3u);
        }

        // Strip vertices posed at exactly the same place are the same point.
        // `vertex` is what the walls of this point refer to.
        uint32_t point(const float at[3], uint32_t vertex)
        {
            Point p{};
            std::memcpy(p.bits, at, sizeof(p.bits));
            p.vertex = vertex;
            const size_t mask = m_pointSlots.size() - 1u;
            for (size_t slot = mix((uint64_t{p.bits[0]} << 32 | p.bits[1]) ^ mix(p.bits[2])) & mask;; slot = (slot + 1u) & mask)
            {
                uint32_t &index = m_pointSlots[slot];
                if (!index)
                {
                    m_points.push_back(p);
                    index = static_cast<uint32_t>(m_points.size());
                    return index - 1u;
                }
                if (!std::memcmp(m_points[index - 1u].bits, p.bits, sizeof(p.bits)))
                    return index - 1u;
            }
        }

        // The wall under the edge a -> b of a prism's near face.
        void add(uint32_t a, uint32_t b)
        {
            if (a == b)
                return;
            const int32_t sign = a < b ? 1 : -1;
            if (a > b)
                std::swap(a, b);
            const size_t mask = m_wallSlots.size() - 1u;
            for (size_t slot = mix(uint64_t{a} << 32 | b) & mask;; slot = (slot + 1u) & mask)
            {
                uint32_t &index = m_wallSlots[slot];
                if (!index)
                {
                    m_walls.push_back({a, b, sign});
                    index = static_cast<uint32_t>(m_walls.size());
                    return;
                }
                Wall &wall = m_walls[index - 1u];
                if (wall.a == a && wall.b == b)
                {
                    wall.count += sign;
                    return;
                }
            }
        }

        // put(from, to) for every wall left, with the vertices given to point().
        template <typename Put>
        void emit(Put &&put) const
        {
            for (const Wall &wall : m_walls)
            {
                const uint32_t a = m_points[wall.a].vertex, b = m_points[wall.b].vertex;
                for (int32_t i = wall.count; i > 0; --i)
                    put(a, b);
                for (int32_t i = wall.count; i < 0; ++i)
                    put(b, a);
            }
        }

    private:
        struct Point
        {
            uint32_t bits[3], vertex;
        };
        struct Wall
        {
            uint32_t a, b;
            int32_t count;
        };

        static uint64_t mix(uint64_t x)
        {
            x *= 0x9E3779B97F4A7C15u;
            return x ^ (x >> 32);
        }

        // At most half full, so a search always ends.
        static void reset(std::vector<uint32_t> &slots, size_t entries)
        {
            size_t size = 16u;
            while (size < entries * 2u)
                size *= 2u;
            slots.assign(size, 0u);
        }

        std::vector<Point> m_points;
        std::vector<Wall> m_walls;
        std::vector<uint32_t> m_pointSlots, m_wallSlots; // index + 1, 0 is free
    };
}
