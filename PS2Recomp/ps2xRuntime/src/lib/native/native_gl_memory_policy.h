#pragma once

#include <cstdint>
#include <cstdlib>
#include <limits>

namespace native_renderer::detail
{
    inline constexpr uint64_t kGlMemoryMiB = 1024u * 1024u;
    inline constexpr uint64_t kGlCacheUnlimited = std::numeric_limits<uint64_t>::max();

    struct AndroidGlMemoryPolicy
    {
        uint64_t cacheBudget;
        uint64_t uploadBatchBytes;
        uint64_t uploadLimit;
    };

    inline uint64_t glMemoryOverride(const char *value, uint64_t fallback)
    {
        if (!value)
            return fallback;
        char *end = nullptr;
        const double bytes = std::strtod(value, &end) * kGlMemoryMiB;
        if (end == value || *end || !(bytes >= 0.0 && bytes < static_cast<double>(kGlCacheUnlimited)))
            return fallback;
        return static_cast<uint64_t>(bytes);
    }

    inline AndroidGlMemoryPolicy androidGlMemoryPolicy(uint64_t physicalBytes, const char *cacheMiB, const char *uploadMiB)
    {
        // MemTotal can be smaller than the advertised capacity due to reserved RAM.
        // Use the same conservative defaults if Android cannot report total RAM.
        const bool small = physicalBytes <= 4096u * kGlMemoryMiB;
        const uint64_t cache = glMemoryOverride(cacheMiB, small ? 192u * kGlMemoryMiB : 0u);
        const uint64_t batch = glMemoryOverride(uploadMiB, (small ? 16u : 64u) * kGlMemoryMiB);
        const uint64_t limit = batch <= kGlCacheUnlimited / 3u ? batch * 3u : kGlCacheUnlimited;
        return {cache ? cache : kGlCacheUnlimited, batch, limit};
    }

    constexpr bool androidGlCanStageUpload(uint64_t pending, uint64_t bytes, uint64_t limit)
    {
        // Larger resources still progress by taking the entire queue alone.
        return pending == 0 || (pending <= limit && bytes <= limit - pending);
    }
}
