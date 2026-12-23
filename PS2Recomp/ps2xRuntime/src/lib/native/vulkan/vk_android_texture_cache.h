#pragma once

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>

namespace native_renderer::vulkan
{
    constexpr uint64_t androidTextureCacheBudget(uint64_t physicalBytes)
    {
        constexpr uint64_t MiB = 1024u * 1024u;
        if (physicalBytes <= 4096u * MiB)
            return 192u * MiB;
        if (physicalBytes <= 6144u * MiB)
            return 256u * MiB;
        return 384u * MiB;
    }

    class AndroidTextureCache
    {
    public:
        static constexpr uint64_t kMinUnusedFrames = 120;
        static constexpr size_t kMaxEvictions = 16;

        constexpr explicit AndroidTextureCache(uint64_t budget) : m_budget(budget) {}

        constexpr void replace(uint64_t previousBytes, uint64_t newBytes)
        {
            assert(previousBytes <= m_residentBytes);
            m_residentBytes -= previousBytes;
            m_residentBytes += newBytes;
        }

        constexpr void reset()
        {
            m_residentBytes = 0;
            m_nextTrim = 0;
            m_draining = false;
        }

        constexpr bool shouldTrim(uint64_t frame)
        {
            if (m_residentBytes > m_budget)
                m_draining = true;
            else if (atTarget())
                m_draining = false;
            return m_draining && frame >= kMinUnusedFrames && frame >= m_nextTrim;
        }

        constexpr bool atTarget() const { return m_residentBytes <= m_budget - m_budget / 8u; }

        constexpr void finishTrim(uint64_t frame, size_t released)
        {
            const bool batchFull = released == kMaxEvictions;
            m_draining = !atTarget() && (batchFull || m_residentBytes > m_budget);
            m_nextTrim = m_draining ? frame + (batchFull ? 8u : 64u) : 0;
        }

    private:
        uint64_t m_budget;
        uint64_t m_residentBytes = 0;
        uint64_t m_nextTrim = 0;
        bool m_draining = false;
    };

    class AndroidTextureEvictions
    {
    public:
        struct Candidate
        {
            uint64_t used;
            uint64_t id;

            bool operator<(const Candidate &other) const
            {
                return used < other.used || (used == other.used && id < other.id);
            }
        };

        explicit AndroidTextureEvictions(uint64_t frame)
            : m_frame(frame) {}

        void consider(uint64_t id, uint64_t used)
        {
            if (m_frame < AndroidTextureCache::kMinUnusedFrames || used > m_frame - AndroidTextureCache::kMinUnusedFrames)
                return;
            // A small max heap retains only the oldest candidates without
            // sorting the whole cache or allocating memory during a trim.
            const Candidate candidate{used, id};
            if (m_count < m_candidates.size())
            {
                m_candidates[m_count++] = candidate;
                std::push_heap(m_candidates.begin(), m_candidates.begin() + m_count);
            }
            else if (candidate < m_candidates.front())
            {
                std::pop_heap(m_candidates.begin(), m_candidates.end());
                m_candidates.back() = candidate;
                std::push_heap(m_candidates.begin(), m_candidates.end());
            }
        }

        std::span<const Candidate> oldestFirst()
        {
            std::sort_heap(m_candidates.begin(), m_candidates.begin() + m_count);
            return {m_candidates.data(), m_count};
        }

    private:
        uint64_t m_frame;
        std::array<Candidate, AndroidTextureCache::kMaxEvictions> m_candidates{};
        size_t m_count = 0;
    };
}
