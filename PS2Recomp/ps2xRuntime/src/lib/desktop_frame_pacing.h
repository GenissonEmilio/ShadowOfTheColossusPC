#pragma once

#include <algorithm>
#include <cstdint>

namespace desktop_video
{
    constexpr int presentationLimit(int refreshRate, bool vsync, bool cap30, bool frameGeneration)
    {
        if (cap30)
            return 30;
        if (vsync)
            return refreshRate + std::max(5, refreshRate / 10);
        if (frameGeneration)
            return std::clamp(refreshRate, 60, 240);
        return 60;
    }

    // Android: refreshes per swap. Present at 60 (30 with the cap) on a
    // faster display, never below that rate; frame generation keeps every
    // refresh up to 120 Hz.
    constexpr int androidSwapInterval(int displayHz, bool cap30, bool frameGeneration)
    {
        if (displayHz <= 0)
            return 1;
        const int target = cap30 ? 30 : frameGeneration ? 120 : 60;
        return std::max(1, displayHz / target);
    }

    // Windows OpenGL can stall in the final drawing stage while the guest
    // continues submitting frames. Only change pacing for this play session.
    class OpenGlVsyncRecovery
    {
    public:
        constexpr void setRequested(bool requested)
        {
            if (!requested)
                *this = {};
            requested_ = requested;
        }

        constexpr bool hardware() const { return requested_ && !software_; }
        constexpr bool software() const { return software_; }

        constexpr bool observe(uint64_t nowUs, uint64_t durationUs, uint64_t guestSubmissions)
        {
            if (!hardware() || durationUs < 100000u || guestSubmissions < 2)
                return false;
            const bool repeated = previousStallUs_ && nowUs - previousStallUs_ <= 10000000u;
            previousStallUs_ = nowUs;
            software_ = durationUs >= 250000u || repeated;
            return software_;
        }

        // A driver can throttle the render context through the window
        // context's sampling fence while swaps themselves still run on time.
        constexpr bool observePicture(uint64_t nowUs, uint64_t durationUs, uint64_t swaps,
                                      uint64_t guestSubmissions, uint64_t guestVblanks)
        {
            if (!hardware())
                return false;
            if (swaps <= 4 && durationUs >= 250000u && guestSubmissions >= 4)
                return observe(nowUs, durationUs, guestSubmissions);
            const bool repeating = durationUs >= 250000u && swaps >= 8 &&
                guestSubmissions > 0 && guestSubmissions <= 4 && guestVblanks > 0 && guestVblanks <= 10;
            slowPictures_ = repeating ? slowPictures_ + 1 : 0;
            software_ = slowPictures_ >= 4;
            return software_;
        }

        constexpr void resetPicture() { slowPictures_ = 0; }

    private:
        unsigned slowPictures_ = 0;
        uint64_t previousStallUs_ = 0;
        bool requested_ = false;
        bool software_ = false;
    };

    constexpr int softwareVsyncLimit(int refreshRate, bool cap30, bool frameGeneration)
    {
        return cap30 ? 30 : std::clamp(refreshRate, 1, frameGeneration ? 240 : 60);
    }

    // A midpoint needs a separate swap from the endpoint. Count observed host
    // swaps so a 60 Hz source can interpolate on a 120 Hz display.
    constexpr uint64_t midpointHold(uint64_t swaps, double period, bool consecutive)
    {
        return consecutive && swaps >= 2 && period > 0.0 && period <= 0.080 ? swaps / 2 : 0;
    }

    constexpr bool presentationStalled(uint64_t durationUs) { return durationUs >= 100000u; }

    void updatePresentation(bool vsync, bool cap30, bool frameGeneration, bool visible);

#if defined(_WIN32) && !defined(__linux__)
    bool focusedOpenGlVsync();
    bool watchOpenGlVsync();
    void observeOpenGlVsyncDelay(uint64_t nowUs, uint64_t durationUs, uint64_t guestSubmissions);
    void observeOpenGlVsyncPicture(uint64_t nowUs, uint64_t durationUs, uint64_t swaps,
                                  uint64_t guestSubmissions, uint64_t guestVblanks);
    void resetOpenGlVsyncPicture();
#endif

    // A catch-up frame can cushion the next host swap if it is new to the
    // presenter, immediately precedes the latest frame and is still fresh.
    constexpr bool canBufferFrame(uint64_t previous, uint64_t latest, uint64_t shown, uint64_t restored, uint64_t ageUs)
    {
        return shown != 0 && previous > std::max(shown, restored) && latest > previous &&
               latest - previous == 1 && ageUs <= 25000u;
    }

    enum class FrameSource { Blank, Gs, Native, Generated };

    struct PresentedFrame
    {
        FrameSource source{};
        uint64_t revision = 0;

        bool operator==(const PresentedFrame &) const = default;
    };

    struct FrameCounts
    {
        uint64_t real = 0;
        uint64_t generated = 0;
        uint64_t repeated = 0;

        uint64_t shown() const { return real + generated; }

        void submit(PresentedFrame frame)
        {
            if (frame == last || frame.source == FrameSource::Blank)
                ++repeated;
            else if (frame.source == FrameSource::Generated)
                ++generated;
            else
                ++real;
            last = frame;
        }

    private:
        PresentedFrame last{};
    };

    // Everything a swapped picture depends on besides what is drawn over it.
    struct PanelPicture
    {
        PresentedFrame frame{};
        unsigned surface = 0; // a new window surface starts empty
        int width = 0, height = 0;
        int screenMode = 0;
        bool sharpen = false, antialias = false, showFps = false;

        bool operator==(const PanelPicture &) const = default;
    };

    // Android: the game makes about 30 pictures a second and the window loop
    // turns 60 times. The picture already on the panel stays there by itself,
    // so the second draw and swap of it only heat the phone.
    class HeldPicture
    {
    public:
        // A repaint now and then (about four a second) covers whatever the
        // comparison does not know about.
        static constexpr unsigned kMostTurns = 15;

        // True: nothing to draw this turn.
        constexpr bool hold(const PanelPicture &next, bool overlay)
        {
            if (!clean_ || overlay || turns_ >= kMostTurns || next.frame.source != FrameSource::Native || !(next == last_))
                return false;
            ++turns_;
            return true;
        }

        // An overlay drawn on top has to be painted over once it is gone.
        constexpr void presented(const PanelPicture &picture, bool overlay)
        {
            last_ = picture;
            clean_ = !overlay;
            turns_ = 0;
        }

        constexpr void reset() { clean_ = false; }

    private:
        PanelPicture last_{};
        unsigned turns_ = 0;
        bool clean_ = false;
    };
}
