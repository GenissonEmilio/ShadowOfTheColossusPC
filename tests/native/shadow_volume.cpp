// The side walls left by ShadowWalls keep the count of every pixel: whatever the
// mesh, each edge must end with the same net number of walls as the full prisms.
#include "../../game/overrides/sotc_shadow_volume.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>

namespace
{
    using Net = std::map<std::pair<uint32_t, uint32_t>, int>;

    void count(Net &net, uint32_t from, uint32_t to)
    {
        if (from < to)
            ++net[{from, to}];
        else if (to < from)
            --net[{to, from}];
    }

    void check(bool ok, const char *what)
    {
        if (ok)
            return;
        std::fprintf(stderr, "shadow_volume: %s\n", what);
        std::exit(1);
    }

    // Triangles index `places`; every corner is a vertex of its own, as in a strip join.
    size_t run(sotc::ShadowWalls &walls, const std::vector<std::array<uint32_t, 3>> &triangles, uint32_t places)
    {
        std::vector<uint32_t> placeOf;
        Net expected, actual;
        walls.begin(triangles.size() * 3u, triangles.size());
        for (const auto &t : triangles)
        {
            uint32_t points[3];
            for (int k = 0; k < 3; ++k)
            {
                const float at[3] = {float(t[k] % 7u) * 0.1f, float(t[k]) * -3.7f, float(places - t[k])};
                points[k] = walls.point(at, static_cast<uint32_t>(placeOf.size()));
                placeOf.push_back(t[k]);
            }
            for (int k = 0; k < 3; ++k)
            {
                walls.add(points[k], points[(k + 1) % 3]);
                count(expected, t[k], t[(k + 1) % 3]);
            }
        }
        size_t emitted = 0, needed = 0;
        walls.emit([&](uint32_t from, uint32_t to)
        {
            count(actual, placeOf.at(from), placeOf.at(to));
            ++emitted;
        });
        std::erase_if(expected, [](const auto &e) { return e.second == 0; });
        std::erase_if(actual, [](const auto &e) { return e.second == 0; });
        check(expected == actual, "an edge lost or gained walls");
        for (const auto &[edge, n] : expected)
            needed += static_cast<size_t>(std::abs(n));
        check(emitted == needed, "a cancelled wall was drawn");
        return emitted;
    }
}

int main()
{
    sotc::ShadowWalls walls;
    check(run(walls, {{0, 1, 2}}, 3) == 3, "one triangle has three walls");
    check(run(walls, {{0, 1, 2}, {2, 1, 3}}, 4) == 4, "a quad has four walls");
    check(run(walls, {{0, 1, 2}, {1, 2, 3}}, 4) == 6, "a fold keeps both walls of its edge");
    check(run(walls, {{0, 1, 2}, {0, 3, 1}, {1, 3, 2}, {2, 3, 0}}, 4) == 0, "a closed mesh has none");
    check(run(walls, {}, 0) == 0, "an empty mesh has none");

    std::mt19937 random(7);
    for (int round = 0; round < 300; ++round)
    {
        const uint32_t places = 3u + random() % 60u;
        std::vector<std::array<uint32_t, 3>> triangles(random() % 400u);
        for (auto &t : triangles)
            for (uint32_t &v : t)
                v = random() % places; // degenerate triangles too
        run(walls, triangles, places);
    }
    std::puts("shadow_volume: ok");
}
