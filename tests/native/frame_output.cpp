#include "native_backend.h"
#include "shared_presentation_slot.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/desktop_frame_pacing.h"

#include <array>
#include <cassert>
#include <cstdio>

using native_renderer::FrameRead;
using native_renderer::detail::FrameOutput;

int main()
{
    FrameOutput output;
    std::vector<uint8_t> pixels;
    uint32_t width = 0, height = 0;
    uint64_t seen = 0;
    assert(output.read(pixels, width, height, &seen) == FrameRead::Missing);

    int uploads = 0;
    for (int refresh = 0; refresh < 100; ++refresh)
    {
        if (refresh % 5 == 0)
        {
            const std::lock_guard lock(output.mutex);
            output.width = refresh < 50 ? 512 : 1024;
            output.height = 448;
            output.pixels.assign(output.width * output.height * 4u, static_cast<uint8_t>(refresh));
            ++output.revision;
        }
        const auto result = output.read(pixels, width, height, &seen);
        assert(width == (refresh < 50 ? 512u : 1024u) && height == 448);
        assert(pixels.size() == width * height * 4u);
        if (result == FrameRead::Updated)
        {
            assert(refresh % 5 == 0 && pixels[0] == refresh);
            pixels[0] = 255;
            ++uploads;
        }
        else
            assert(result == FrameRead::Unchanged && pixels[0] == 255);
    }
    // Diagnostics and screenshots may still request a fresh copy on demand.
    assert(output.read(pixels, width, height, nullptr) == FrameRead::Updated && pixels[0] == 95);
    assert(uploads == 20);
    std::puts("PASS: 20 frame copies for 100 host refreshes, including a resolution change");

    using desktop_video::presentationLimit;
    static_assert(presentationLimit(120, false, false, 2) == 132);
    static_assert(presentationLimit(100, false, false, 2) == 132);
    static_assert(presentationLimit(120, false, false, 1) == 60);
    static_assert(presentationLimit(120, true, false, 2) == 132);
    static_assert(presentationLimit(120, true, true, 2) == 30);
    static_assert(presentationLimit(60, false, false, 4) == 264);
    using desktop_video::androidSwapInterval;
    static_assert(androidSwapInterval(60, false, false) == 1);
    static_assert(androidSwapInterval(90, false, false) == 1);
    static_assert(androidSwapInterval(120, false, false) == 2);
    static_assert(androidSwapInterval(144, false, false) == 2);
    static_assert(androidSwapInterval(60, true, false) == 2);
    static_assert(androidSwapInterval(120, true, false) == 4);
    static_assert(androidSwapInterval(120, false, true) == 1);
    static_assert(androidSwapInterval(0, false, false) == 1);
    static_assert(!desktop_video::presentationStalled(99999u));
    static_assert(desktop_video::presentationStalled(100000u));
    using desktop_video::OpenGlVsyncRecovery;
    using desktop_video::softwareVsyncLimit;
    static_assert(softwareVsyncLimit(50, false, 1) == 50);
    static_assert(softwareVsyncLimit(144, false, 1) == 60);
    static_assert(softwareVsyncLimit(144, false, 2) == 144);
    static_assert(softwareVsyncLimit(360, false, 2) == 240);
    static_assert(softwareVsyncLimit(144, true, 2) == 30);
    OpenGlVsyncRecovery sync;
    assert(!sync.observe(600000u, 600000u, 37));
    sync.setRequested(true);
    assert(sync.hardware() && !sync.software());
    assert(!sync.observe(700000u, 95000u, 5));
    assert(!sync.observe(1500000u, 700000u, 0));
    assert(!sync.observe(2000000u, 150000u, 8));
    assert(!sync.observe(13000000u, 150000u, 8)); // Old stall has expired.
    assert(sync.observe(14000000u, 150000u, 8));
    sync.setRequested(true);
    assert(!sync.hardware() && sync.software()); // Keeps fallback until an explicit off/on.
    sync.setRequested(false);
    assert(!sync.hardware() && !sync.software());
    sync.setRequested(true);
    assert(sync.hardware());
    assert(sync.observe(15000000u, 603080u, 37));
    sync = {};
    sync.setRequested(true);
    for (uint64_t i = 0; i < 10; ++i)
        assert(!sync.observePicture(i * 85000u, 85000u, 5, 1, 3)); // Ordinary low frame rate.
    for (uint64_t i = 1; i < 4; ++i)
        assert(!sync.observePicture(i * 450000u, 450000u, 27, 1, 2));
    sync.resetPicture();
    for (uint64_t i = 1; i < 4; ++i)
        assert(!sync.observePicture(i * 450000u, 450000u, 27, 1, 2));
    assert(sync.observePicture(1800000u, 450000u, 27, 1, 2)); // HD 620: swaps continue.
    sync = {};
    sync.setRequested(true);
    assert(sync.observePicture(1292380u, 1292380u, 2, 17, 18)); // Iris Xe: final swaps stall.
    std::puts("PASS: OpenGL VSync recovery distinguishes isolated delays, blocked swaps, and repeated pictures");

    {
        // Android: 30 game pictures a second, 60 turns of the window loop.
        using desktop_video::FrameSource;
        using desktop_video::HeldPicture;
        using desktop_video::PanelPicture;
        HeldPicture panel;
        PanelPicture picture{{FrameSource::Native, 1}, 1, 2400, 1080, 0, false, false, false};
        assert(!panel.hold(picture, false)); // nothing on the panel yet
        unsigned drawn = 0;
        const auto turn = [&](bool overlay = false) {
            if (panel.hold(picture, overlay)) return;
            panel.presented(picture, overlay);
            ++drawn;
        };
        for (int i = 0; i < 60; ++i)
        {
            picture.frame.revision = 1 + i / 2;
            turn();
        }
        assert(drawn == 30); // each picture is drawn and swapped once
        // Whatever else is on the panel asks for a new swap.
        for (int change = 0; change < 7; ++change)
        {
            turn();
            drawn = 0;
            if (change == 0) ++picture.surface;
            if (change == 1) picture.width = 1080;
            if (change == 2) picture.height = 2400;
            if (change == 3) picture.screenMode = 1;
            if (change == 4) picture.sharpen = true;
            if (change == 5) picture.antialias = true;
            if (change == 6) picture.showFps = true;
            turn();
            turn();
            assert(drawn == 1);
        }
        drawn = 0;
        turn(true); // a menu or a notification is painted at every turn
        turn(true);
        turn(); // and painted over when it goes
        turn();
        assert(drawn == 3);
        panel.reset(); // back from the background
        turn();
        turn();
        assert(drawn == 4);
        drawn = 0;
        for (unsigned i = 0; i < 1 + HeldPicture::kMostTurns; ++i)
            turn();
        assert(drawn == 1); // an unchanged picture is still repainted now and then
        picture.frame = {FrameSource::Gs, 5};
        turn();
        turn();
        assert(drawn == 3); // films and the fallback picture are left as they were
    }
    std::puts("PASS: a picture already on the panel is not drawn again");

    using desktop_video::canBufferFrame;
    static_assert(canBufferFrame(12, 13, 11, 0, 25000));
    static_assert(!canBufferFrame(12, 13, 0, 0, 25000)); // no previously shown frame
    static_assert(!canBufferFrame(12, 13, 12, 0, 25000)); // already shown
    static_assert(!canBufferFrame(12, 13, 11, 12, 25000)); // precedes restored state
    static_assert(!canBufferFrame(12, 14, 11, 0, 25000)); // more than one frame behind
    static_assert(!canBufferFrame(12, 13, 11, 0, 25001)); // old frame after a pause

    struct SharedSlot
    {
        struct Size { int width, height; } target;
        bool sampled;
        bool leased;
    };
    // Slot 0 is still being sampled, slot 1 is still published. Reuse a
    // ready spare of the right size and leave the active reader untouched.
    constexpr std::array<SharedSlot, 4> slots{{
        {{640, 480}, true, false},
        {{640, 480}, false, false},
        {{512, 448}, false, false},
        {{640, 480}, false, false},
    }};
    using native_renderer::detail::readySharedSpare;
    const auto reusable = [](bool sampled) { return !sampled; };
    static_assert(readySharedSpare(slots, 1, 0, 640, 480, reusable) == 3);
    auto inUse = slots;
    inUse[3].leased = true;
    assert(readySharedSpare(inUse, 1, 0, 640, 480, reusable) == 2);
    inUse[2].sampled = true;
    assert(readySharedSpare(inUse, 1, 0, 640, 480, reusable) == -1);
    std::puts("PASS: shared frame spare skips published, leased and pending slots");

    // Plays a game at a steady rate through a display: the presenter's loop,
    // without a window. Returns the real and generated pictures of 10 seconds.
    struct Played { int real = 0, generated = 0, repeated = 0; };
    const auto play = [](double gameFps, double displayHz, int factor, auto gameSlow) {
        desktop_video::GeneratedPacing pacing;
        const double turn = 1e6 / displayHz;
        double published = 1e6;
        int frame = 0, taken = 0, shown = 0;
        Played played;
        for (double now = 1e6; now < 11e6; now += turn)
        {
            while (true)
            {
                const double next = published + 1e6 / gameFps * (gameSlow(frame) ? 2.0 : 1.0);
                if (next > now) break;
                published = next;
                ++frame;
            }
            if (!pacing.busy() && frame != taken)
            {
                const int frames = frame - taken;
                taken = frame;
                shown = 0;
                if (!pacing.begin(now, published, frames, factor)) { ++played.real; continue; }
            }
            if (!pacing.busy()) { ++played.repeated; continue; }
            const int step = pacing.next(now, turn);
            assert(step >= shown && step >= 1 && step <= factor);
            if (step == shown) ++played.repeated;
            else if (step == factor) ++played.real;
            else ++played.generated;
            shown = step;
        }
        return played;
    };
    const auto steady = [](int) { return false; };
    const auto near = [](int value, int wanted) { return std::abs(value - wanted) <= wanted / 50 + 2; };
    for (const int factor : {2, 3, 4})
    {
        // Room for every picture: each real frame brings factor - 1 more.
        for (const double fps : {30.0, 50.0, 59.94})
            for (const double hz : {fps * factor * 1.1, 288.0, 360.0})
            {
                const auto played = play(fps, hz, factor, steady);
                assert(near(played.real, static_cast<int>(fps * 10)));
                assert(near(played.generated, static_cast<int>(fps * 10 * (factor - 1))));
            }
        // The game missing vertical blanks (60 and 30 mixed) changes nothing.
        const auto mixed = play(60.0, 288.0, factor, [](int frame) { return frame % 5 == 0; });
        assert(near(mixed.real, 500) && near(mixed.generated, 500 * (factor - 1)));
    }
    // 60 FPS at 144 Hz: 2x fits; 3x and 4x fill every refresh, real ones kept.
    auto played = play(59.94, 143.88, 2, steady);
    assert(near(played.real, 599) && near(played.generated, 599));
    for (const int factor : {3, 4})
    {
        played = play(59.94, 143.88, factor, steady);
        assert(near(played.real, 599) && played.real + played.generated > 1380);
    }
    played = play(59.94, 60.0, 2, steady); // no room: the game as it is
    assert(near(played.real, 599) && played.generated < 12);
    // Neither do frames that end a little late or early now and then.
    for (const double fps : {58.0, 59.94, 60.0, 62.0})
        for (const int factor : {2, 4})
        {
            played = play(fps, 60.0, factor, [](int frame) { return frame % 50 == 0; });
            assert(played.real > 550);
        }
    desktop_video::GeneratedPacing stalled;
    assert(!stalled.begin(1e6, 1e6, 1, 2) && stalled.begin(1.02e6, 1.02e6, 1, 2) && stalled.busy());
    assert(!stalled.begin(2e6, 2e6, 1, 2) && !stalled.busy()); // a stall is not motion
    std::puts("PASS: 2x, 3x and 4x multiply the frames shown, up to the display's rate");

    using desktop_video::FrameSource;
    desktop_video::FrameCounts presentation;
    presentation.submit({});
    presentation.submit({FrameSource::Gs, 0});
    presentation.submit({FrameSource::Gs, 0});
    presentation.submit({FrameSource::Native, 1});
    presentation.submit({FrameSource::Generated, 2});
    presentation.submit({FrameSource::Generated, 2});
    presentation.submit({FrameSource::Native, 2});
    presentation.submit({FrameSource::Native, 2});
    assert(presentation.real == 3 && presentation.generated == 1 && presentation.repeated == 4);
    assert(presentation.shown() == 4);
    std::puts("PASS: midpoint holds and counts for real, generated, and repeated swaps");
}
