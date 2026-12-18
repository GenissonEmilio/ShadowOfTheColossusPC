#pragma once

// Known waits belong to the wall-clock frame timeline. They are not CPU time.
// Windows and Linux/Android can sample OS-accounted CPU time by thread.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#if !defined(_WIN32) && defined(__linux__)
#include <mutex>
#include <pthread.h>
#include <time.h>
#endif

namespace ps2_load
{
    enum Slot : int
    {
        kNone = -1,
        kGame = 0,
        kVu1,
        kGif,
        kGs,
        kRender,
        kHost,
        kBuild,
        kAudio,
        kIop,
        kPresent,
        kSave,
        kSlots
    };
    inline constexpr const char *kNames[kSlots] = {
        "game", "vu1", "gif", "gs", "render", "host",
        "build", "audio", "iop", "present", "save"
    };

    inline std::atomic<uint64_t> waitUs[kSlots]{};
    inline std::atomic<uint64_t> gsGlLockWaitUs{0};

    struct ThreadCpuTime
    {
        uint64_t registrationId = 0;
        uint64_t cpuTicks = 0; // 100 ns on every platform
    };

    using ThreadCpuTimes = std::array<ThreadCpuTime, kSlots>;
    inline constexpr bool hasThreadCpuClock =
#if defined(_WIN32) || defined(__linux__)
        true;
#else
        false;
#endif

    // Samples from different registration instances must never be subtracted.
    inline std::optional<int> threadCpuPercent(ThreadCpuTime before, ThreadCpuTime after, double wallUs)
    {
        if (!before.registrationId || before.registrationId != after.registrationId ||
            before.cpuTicks > after.cpuTicks || !std::isfinite(wallUs) || wallUs <= 0.0)
            return std::nullopt;
        const double percent = (after.cpuTicks - before.cpuTicks) * 10.0 / wallUs;
        return static_cast<int>(std::min(percent, 100.0) + 0.5);
    }

#if defined(_WIN32)
    void registerWindowsThread(Slot slot);
    ThreadCpuTimes readWindowsThreadCpu();
    std::optional<uint64_t> currentThreadCpuTicks();
    inline ThreadCpuTimes readThreadCpu() { return readWindowsThreadCpu(); }
#elif defined(__linux__)
    namespace detail
    {
        struct ThreadEntry
        {
            clockid_t clock{};
            uint64_t id = 0;
        };
        struct Registry
        {
            std::mutex mutex;
            std::array<ThreadEntry, kSlots> threads{};
            uint64_t nextId = 1;
        };
        inline Registry &registry()
        {
            // The resource builder can outlive the runtime (detached worker);
            // TLS teardown must not race destruction of the process registry.
            static auto *value = new Registry;
            return *value;
        }
        inline std::optional<uint64_t> readClock(clockid_t clock)
        {
            timespec value{};
            if (clock_gettime(clock, &value) != 0 || value.tv_sec < 0 ||
                value.tv_nsec < 0 || value.tv_nsec >= 1000000000L)
                return std::nullopt;
            return static_cast<uint64_t>(value.tv_sec) * 10000000u +
                   static_cast<uint64_t>(value.tv_nsec) / 100u;
        }
        struct Registration
        {
            Slot slot = kNone;
            uint64_t id = 0;

            ~Registration() { bind(kNone); }
            void bind(Slot next)
            {
                if (slot == next)
                    return;
                auto &reg = registry();
                std::lock_guard lock(reg.mutex);
                if (id && reg.threads[slot].id == id)
                    reg.threads[slot] = {};
                slot = next;
                id = 0;
                if (slot != kNone)
                {
                    clockid_t clock{};
                    if (pthread_getcpuclockid(pthread_self(), &clock) == 0)
                    {
                        id = reg.nextId++;
                        reg.threads[slot] = {clock, id};
                    }
                }
            }
        };
        inline void registerPosixThread(Slot slot)
        {
            thread_local Registration registration;
            registration.bind(slot);
        }
    }
    inline ThreadCpuTimes readThreadCpu()
    {
        auto &reg = detail::registry();
        std::lock_guard lock(reg.mutex);
        ThreadCpuTimes result{};
        for (size_t i = 0; i < reg.threads.size(); ++i)
        {
            const auto &entry = reg.threads[i];
            // The thread's TLS destructor acquires this same mutex and clears
            // the clock before exit; a sampler cannot mistake a reused TID
            // for this registration.
            if (entry.id)
                if (const auto ticks = detail::readClock(entry.clock))
                    result[i] = {entry.id, *ticks};
        }
        return result;
    }
    inline std::optional<uint64_t> currentThreadCpuTicks()
    {
        return detail::readClock(CLOCK_THREAD_CPUTIME_ID);
    }
#else
    inline ThreadCpuTimes readThreadCpu() { return {}; }
    inline std::optional<uint64_t> currentThreadCpuTicks() { return std::nullopt; }
#endif

    inline thread_local int t_slot = kNone;
    inline void setThreadSlot(Slot slot)
    {
        if (t_slot == slot)
            return;
        t_slot = slot;
#if defined(_WIN32)
        registerWindowsThread(slot);
#elif defined(__linux__)
        detail::registerPosixThread(slot);
#endif
    }

    struct ScopedSlot
    {
        Slot previous = static_cast<Slot>(t_slot);
        explicit ScopedSlot(Slot slot) { setThreadSlot(slot); }
        ~ScopedSlot() { setThreadSlot(previous); }
        ScopedSlot(const ScopedSlot &) = delete;
        ScopedSlot &operator=(const ScopedSlot &) = delete;
    };

    // Counts its lifetime as waiting for the calling thread's slot.
    struct Wait
    {
        int slot = t_slot;
        std::chrono::steady_clock::time_point start = slot != kNone ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        ~Wait()
        {
            if (slot != kNone)
                waitUs[slot].fetch_add(static_cast<uint64_t>(
                                           std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()),
                                       std::memory_order_relaxed);
        }
    };
}
