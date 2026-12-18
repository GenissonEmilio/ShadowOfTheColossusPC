#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "runtime/ps2_thread_load.h"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace ps2_load
{
    namespace
    {
        struct ThreadEntry
        {
            HANDLE handle = nullptr;
            uint64_t id = 0;
        };

        struct Registry
        {
            std::mutex mutex;
            std::array<ThreadEntry, kSlots> threads{};
            uint64_t nextId = 1;
        };
        Registry &registry()
        {
            // TLS destructors may run after a detached worker's owner is gone.
            static auto *value = new Registry;
            return *value;
        }

        struct Registration
        {
            Slot slot = kNone;
            HANDLE handle = nullptr;

            ~Registration() { bind(kNone); }

            void bind(Slot next)
            {
                if (next == slot)
                    return;

                auto &reg = registry();
                std::lock_guard lock(reg.mutex);
                if (handle)
                {
                    if (reg.threads[slot].handle == handle)
                        reg.threads[slot] = {};
                    CloseHandle(handle);
                }

                slot = next;
                handle = nullptr;
                if (slot != kNone)
                {
                    // Own a query-only handle for this thread instance. A
                    // sampler can never race thread ID reuse or handle closure.
                    handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId());
                    if (handle)
                        reg.threads[slot] = {handle, reg.nextId++};
                }
            }
        };

        uint64_t ticks(FILETIME value)
        {
            return (static_cast<uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
        }
    }

    void registerWindowsThread(Slot slot)
    {
        thread_local Registration registration;
        registration.bind(slot);
    }

    ThreadCpuTimes readWindowsThreadCpu()
    {
        auto &reg = registry();
        std::lock_guard lock(reg.mutex);
        ThreadCpuTimes result{};
        for (size_t i = 0; i < reg.threads.size(); ++i)
        {
            FILETIME created, exited, kernel, user;
            const auto &entry = reg.threads[i];
            if (entry.handle && GetThreadTimes(entry.handle, &created, &exited, &kernel, &user))
                result[i] = {entry.id, ticks(kernel) + ticks(user)};
        }
        return result;
    }

    std::optional<uint64_t> currentThreadCpuTicks()
    {
        FILETIME created, exited, kernel, user;
        if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
            return std::nullopt;
        return ticks(kernel) + ticks(user);
    }
}
