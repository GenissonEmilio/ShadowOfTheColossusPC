#pragma once

#if defined(__linux__) && !defined(__ANDROID__)
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace arena_title
{
    using Clock = std::chrono::steady_clock;
    inline std::atomic<Clock::duration::rep> lastTitleDraw{0};
    inline std::filesystem::path pendingSession;

    inline bool child()
    {
        return std::getenv("SOTC_QA_ARENA_TITLE_CHILD") != nullptr;
    }

    inline bool enabled()
    {
        const char *root = std::getenv("SOTC_QA_ARENA_TITLE_ROOT");
        const char *input = std::getenv("SOTC_QA_ARENA_TITLE_CHILD_INPUT");
        if (child() || !root || !*root || !input || !*input || std::getenv("PS2X_MODULE_CAPTURE"))
            return false;

        for (const char *name : {"SOTC_QA_ARENA_TITLE_CARD", "SOTC_QA_BACIA_MESH", "SOTC_QA_BACIA_COLLISION"})
        {
            const char *file = std::getenv(name);
            std::error_code error;
            if (!file || !std::filesystem::is_regular_file(file, error) || !std::ifstream(file, std::ios::binary))
                return false;
        }
        std::error_code error;
        constexpr uintmax_t rawCardBytes = 16384u * 528u;
        return std::filesystem::file_size(std::getenv("SOTC_QA_ARENA_TITLE_CARD"), error) == rawCardBytes;
    }

    inline void markTitleDraw()
    {
        lastTitleDraw.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    }

    inline bool visible()
    {
        const auto last = lastTitleDraw.load(std::memory_order_relaxed);
        return last != 0 && Clock::now().time_since_epoch() - Clock::duration(last) < std::chrono::milliseconds(180);
    }

    inline bool prepareSession()
    {
        if (!enabled())
            return false;
        std::error_code error;
        const auto root = std::filesystem::absolute(std::getenv("SOTC_QA_ARENA_TITLE_ROOT"), error);
        if (error)
            return false;
        std::filesystem::create_directories(root, error);
        if (error)
            return false;
        std::string name = (root / "gaius-XXXXXX").string();
        if (!mkdtemp(name.data()))
            return false;

        const std::filesystem::path session(name);
        const auto cards = session / "memcards";
        if (std::filesystem::create_directory(cards, error) &&
            std::filesystem::create_directory(session / "savestates", error) &&
            std::filesystem::copy_file(std::getenv("SOTC_QA_ARENA_TITLE_CARD"), cards / "Mcd001.ps2", error))
        {
            pendingSession = session;
            return true;
        }
        std::filesystem::remove_all(session, error);
        return false;
    }
}
#endif
