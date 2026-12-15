#include "../../PS2Recomp/ps2xRuntime/src/lib/native/vulkan/vk_android_texture_cache.h"

#include <cassert>

using namespace native_renderer::vulkan;

constexpr uint64_t MiB = 1024u * 1024u;
static_assert(androidTextureCacheBudget(0) == 192u * MiB);
static_assert(androidTextureCacheBudget(4096u * MiB) == 192u * MiB);
static_assert(androidTextureCacheBudget(4096u * MiB + 1u) == 256u * MiB);
static_assert(androidTextureCacheBudget(6144u * MiB) == 256u * MiB);
static_assert(androidTextureCacheBudget(6144u * MiB + 1u) == 384u * MiB);

int main()
{
    AndroidTextureCache cache(192);
    cache.replace(0, 192);
    assert(!cache.shouldTrim(120));
    cache.replace(0, 52);
    assert(!cache.shouldTrim(119));
    assert(cache.shouldTrim(120));
    cache.replace(52, 28);
    assert(!cache.atTarget());
    cache.replace(192, 140);
    assert(cache.atTarget());
    cache.finishTrim(120, 2);
    assert(!cache.shouldTrim(121));

    cache.replace(0, 25);
    assert(cache.shouldTrim(121));
    cache.replace(25, 9);
    cache.finishTrim(121, AndroidTextureCache::kMaxEvictions);
    assert(!cache.shouldTrim(128));
    assert(cache.shouldTrim(129)); // Continue the bounded drain below the initial threshold.
    cache.finishTrim(129, 2);
    assert(!cache.shouldTrim(130));

    cache.replace(9, 25);
    assert(cache.shouldTrim(130));
    cache.finishTrim(130, 0);
    assert(!cache.shouldTrim(193));
    assert(cache.shouldTrim(194));
    cache.reset();
    cache.replace(0, 193);
    assert(cache.shouldTrim(130));

    AndroidTextureEvictions candidates(200);
    candidates.consider(400, 200); // Currently drawn or uploaded.
    candidates.consider(401, 199);
    candidates.consider(402, 81);
    candidates.consider(403, 80); // Exactly 120 frames old.
    const auto eligible = candidates.oldestFirst();
    assert(eligible.size() == 1 && eligible.front().id == 403);

    AndroidTextureEvictions crowded(200);
    for (uint64_t id = 50; id > 0; --id)
        crowded.consider(id, id / 2);
    const auto oldest = crowded.oldestFirst();
    assert(oldest.size() == AndroidTextureCache::kMaxEvictions);
    for (size_t index = 0; index < oldest.size(); ++index)
        assert(oldest[index].id == index + 1);
}
