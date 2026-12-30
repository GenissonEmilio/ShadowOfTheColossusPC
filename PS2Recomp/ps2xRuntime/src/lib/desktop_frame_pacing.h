#pragma once

#include <algorithm>
#include <cstdint>

namespace desktop_video
{
    // Host loop turns a second. With frame generation (`factor` pictures for
    // each real one, 1: off) there have to be enough for every picture, with
    // some to spare: the game's clock and this one drift past each other.
    constexpr int generationTurns(int factor) { return factor * 66; }

    constexpr int presentationLimit(int refreshRate, bool vsync, bool cap30, int factor)
    {
        if (cap30)
            return 30;
        if (vsync)
            return refreshRate + std::max(5, refreshRate / 10);
        if (factor > 1)
            return std::max(std::clamp(refreshRate, 60, 240), generationTurns(factor));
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

    constexpr int softwareVsyncLimit(int refreshRate, bool cap30, int factor)
    {
        return cap30 ? 30 : std::clamp(refreshRate, 1, factor > 1 ? 240 : 60);
    }

    // Which picture of a pair of real frames each swap shows. Between two real
    // frames come factor - 1 generated ones, at equal steps; the pair ends with
    // the newer real frame, which is never left out. When the display has
    // fewer swaps than pictures (3x of 60 FPS at 144 Hz) every swap still gets
    // a new one, evenly picked. Times are host microseconds.
    class GeneratedPacing
    {
    public:
        // A longer wait between two real frames is a stall, not motion.
        static constexpr double kLongestPeriod = 100000.0;

        constexpr void reset() { *this = {}; }

        // The presenter took a new real frame that the game finished at
        // `arrival`, `frames` after the last one taken: the ones skipped count
        // for the game's rate, or a late presenter would take it for a slow
        // game and go on being late. False: show it as it is, there is
        // nothing to put before.
        constexpr bool begin(double now, double arrival, uint64_t frames, int factor)
        {
            const double elapsed = arrival - arrival_;
            const double interval = elapsed / static_cast<double>(std::max<uint64_t>(frames, 1u));
            const bool known = arrival_ > 0.0 && elapsed > 0.0 && elapsed <= kLongestPeriod;
            arrival_ = arrival;
            shown_ = factor_ = 0;
            if (!known)
            {
                period_ = 0.0;
                return false;
            }
            period_ = period_ > 0.0 ? period_ + (interval - period_) / 8.0 : interval;
            if (factor < 2)
                return false;
            factor_ = factor;
            start_ = now;
            late_ = frames > 1;
            return true;
        }

        // The picture for this swap: n of `factor`, where `factor` is the real
        // frame. `turn` is the time between two swaps.
        constexpr int next(double now, double turn)
        {
            if (!busy())
                return factor_;
            // Swaps left before the game's next frame is expected.
            const double left = (arrival_ + period_ - now) / turn;
            // Never more than the display has for a frame: at 60 FPS on 60 Hz a
            // generated one would push the next real one out. After one was
            // left out, catch up first.
            int most = static_cast<int>(period_ / turn + 0.75);
            if (late_ && most < factor_)
                most = 1;
            const int swaps = std::max(1, std::min(most, static_cast<int>(left + 0.95)));
            const int missing = factor_ - shown_;
            if (missing > swaps)
                shown_ = factor_ - ((swaps - 1) * missing + swaps / 2) / swaps;
            else if (missing == swaps || shown_ == 0 || now + turn / 2.0 >= start_ + shown_ * period_ / factor_)
                ++shown_;
            return shown_;
        }

        constexpr bool busy() const { return shown_ < factor_; }
        constexpr int factor() const { return factor_; }

    private:
        double arrival_ = 0.0, period_ = 0.0, start_ = 0.0;
        int factor_ = 0, shown_ = 0;
        bool late_ = false;
    };

    constexpr bool presentationStalled(uint64_t durationUs) { return durationUs >= 100000u; }

    void updatePresentation(bool vsync, bool cap30, int factor, bool visible);
    // The time one host loop turn takes at best, in microseconds.
    double presentationTurnUs();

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
