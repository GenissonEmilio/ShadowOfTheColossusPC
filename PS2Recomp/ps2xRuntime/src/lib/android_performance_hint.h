#pragma once

// Android Dynamic Performance Framework: each busy thread tells the system
// how long its frame work took against a target, so the CPU governor raises
// the clocks a slow frame needs and lowers them when there is room, instead
// of guessing from utilization alone. API 33+, looked up at run time.
// SOTC_ANDROID_HINT=0 turns it off.
#if defined(__ANDROID__)
#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>

namespace ps2x::android::hint
{
    // A game frame every other 60 Hz vblank: the rate the emulator holds.
    inline constexpr int64_t kTargetNs = 33'333'333;

    struct Api
    {
        using GetManager = void *(*)();
        using Create = void *(*)(void *, const int32_t *, size_t, int64_t);
        using Report = int (*)(void *, int64_t);
        void *manager = nullptr;
        Create create = nullptr;
        Report report = nullptr;
    };

    inline const Api &api()
    {
        static const Api loaded = []
        {
            Api result;
            const char *setting = std::getenv("SOTC_ANDROID_HINT");
            if (setting && setting[0] == '0')
                return result;
            void *library = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
            if (!library)
                return result;
            const auto getManager = reinterpret_cast<Api::GetManager>(dlsym(library, "APerformanceHint_getManager"));
            result.create = reinterpret_cast<Api::Create>(dlsym(library, "APerformanceHint_createSession"));
            result.report = reinterpret_cast<Api::Report>(dlsym(library, "APerformanceHint_reportActualWorkDuration"));
            if (getManager && result.create && result.report)
                result.manager = getManager();
            return result;
        }();
        return loaded;
    }

    inline int64_t nowNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // The calling thread's session, made on first use.
    inline void reportWork(int64_t workNs)
    {
        thread_local void *session = nullptr;
        thread_local bool tried = false;
        if (!tried)
        {
            tried = true;
            const Api &calls = api();
            if (calls.manager)
            {
                const int32_t tid = static_cast<int32_t>(gettid());
                session = calls.create(calls.manager, &tid, 1, kTargetNs);
            }
        }
        if (session && workNs > 0)
            api().report(session, workNs);
    }

    // Time this thread spent waiting (not working) since its last frame.
    inline int64_t &idleNs()
    {
        thread_local int64_t idle = 0;
        return idle;
    }

    struct IdleScope
    {
        int64_t start = nowNs();
        ~IdleScope() { idleNs() += nowNs() - start; }
    };

    // Called once per frame on a thread whose frames include waits: reports
    // the interval since its previous frame minus the time it waited.
    inline void reportFrame()
    {
        thread_local int64_t previous = 0;
        const int64_t now = nowNs();
        if (previous)
        {
            const int64_t work = now - previous - idleNs();
            // A pause, a load or a menu is not frame work.
            if (work > 0 && now - previous < 4 * kTargetNs)
                reportWork(work);
        }
        idleNs() = 0;
        previous = now;
    }
}
#endif
