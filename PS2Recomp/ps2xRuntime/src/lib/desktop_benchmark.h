#pragma once

#include "runtime/ps2_stats.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <vector>

namespace desktop_benchmark
{
    inline bool stopReached()
    {
        static const auto stopVBlank = [] {
            const char *value = std::getenv("SOTC_BENCHMARK_STOP_VBLANK");
            return value ? std::strtoull(value, nullptr, 10) : 0ULL;
        }();
        return stopVBlank && ps2_stats::vblanks.load(std::memory_order_relaxed) >= stopVBlank;
    }

    // One writer per presentation path. The caller joins its writer thread before
    // destroying the trace. Keep filesystem I/O outside the measured route.
    class Trace
    {
    public:
        explicit Trace(const char *renderer)
            : renderer_(renderer)
        {
#if defined(_WIN32)
            const auto *path = ::_wgetenv(L"SOTC_BENCHMARK_TRACE");
#else
            const auto *path = std::getenv("SOTC_BENCHMARK_TRACE");
#endif
            if (path && *path)
            {
                path_ = path;
                samples_.reserve(maxSamples);
            }
        }

        Trace(const Trace &) = delete;
        Trace &operator=(const Trace &) = delete;

        void record(uint64_t host, uint64_t real, uint64_t generated, uint64_t repeated, bool native = true)
        {
            if (path_.empty() || overflow_)
                return;
            if (samples_.size() == maxSamples)
            {
                overflow_ = true;
                return;
            }
            samples_.push_back({ps2_stats::nowUs(), ps2_stats::vblanks.load(std::memory_order_relaxed),
                                ps2_stats::vif1Submissions.load(std::memory_order_relaxed),
                                host, real, generated, repeated, native});
        }

        ~Trace()
        {
            if (samples_.empty())
                return;
            if (overflow_)
            {
                std::fputs("[benchmark] presentation trace capacity exceeded\n", stderr);
                return;
            }
#if defined(_WIN32)
            std::FILE *file = ::_wfopen(path_.c_str(), L"w");
#else
            std::FILE *file = std::fopen(path_.c_str(), "w");
#endif
            if (!file)
            {
                std::fputs("[benchmark] could not open presentation trace\n", stderr);
                return;
            }
            bool ok = std::fputs("renderer,time_us,vblank,submissions,host,real,generated,repeated,native\n", file) >= 0;
            for (const auto &sample : samples_)
            {
                if (!ok)
                    break;
                ok = std::fprintf(file, "%s,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%d\n", renderer_,
                                  static_cast<unsigned long long>(sample.time),
                                  static_cast<unsigned long long>(sample.vblank),
                                  static_cast<unsigned long long>(sample.submissions),
                                  static_cast<unsigned long long>(sample.host),
                                  static_cast<unsigned long long>(sample.real),
                                  static_cast<unsigned long long>(sample.generated),
                                  static_cast<unsigned long long>(sample.repeated), sample.native) >= 0;
            }
            const int closeResult = std::fclose(file);
            if (!ok || closeResult != 0)
                std::fputs("[benchmark] could not write presentation trace\n", stderr);
        }

    private:
        struct Sample
        {
            uint64_t time, vblank, submissions, host, real, generated, repeated;
            bool native;
        };

        static constexpr size_t maxSamples = 131072;
        std::filesystem::path path_;
        const char *renderer_;
        std::vector<Sample> samples_;
        bool overflow_ = false;
    };
}
