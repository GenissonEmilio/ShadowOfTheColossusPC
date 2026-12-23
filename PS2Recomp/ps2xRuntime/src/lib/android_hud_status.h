#pragma once
// Text the Android app shows over the game (frame counter, save state
// messages) with the phone's own font and size. raylib's bitmap font has a
// fixed pixel size, so on a phone it is tiny and jagged, and it has no accents.
//
// The app opts in by reading the text before the game starts. Launchers that
// never ask keep the text drawn by the runtime.

#include <atomic>
#include <mutex>
#include <string>

namespace ps2x::android
{
    class HudStatus
    {
    public:
        // Window thread: true when the app draws the text.
        bool shownByApp() const { return shownByApp_.load(std::memory_order_acquire); }

        // Window thread. Empty strings clear a line.
        void publish(const std::string &counter, const std::string &message)
        {
            std::lock_guard lock(mutex_);
            if (counter_ != counter) counter_ = counter;
            if (message_ != message) message_ = message;
        }

        // App thread: the counter, a line break, then the message.
        std::string read()
        {
            shownByApp_.store(true, std::memory_order_release);
            std::lock_guard lock(mutex_);
            return counter_ + '\n' + message_;
        }

    private:
        std::atomic<bool> shownByApp_{false};
        std::mutex mutex_;
        std::string counter_, message_;
    };

    inline HudStatus &hudStatus()
    {
        static HudStatus status;
        return status;
    }
}
