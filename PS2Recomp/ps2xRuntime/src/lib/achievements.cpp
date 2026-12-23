#include "runtime/achievements.h"

#if defined(__vita__)
namespace ps2x::achievements
{
    void start() {}
    void stop() {}
    void unlock(std::string_view, bool) {}
    void markCasual(std::string_view) {}
    void draw(bool) {}
}
#else

#include "achievement_progress.h"
#include "ps2_host_backend.h"
#include "runtime/achievement_recomp.h"
#include "runtime/host_menu.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace ps2x::achievements
{
namespace
{
    enum class Rarity { common, uncommon, rare, legendary };
    struct Badge
    {
        const char *id;
        Rarity rarity;
        int points;
        const char *english;
        const char *portuguese;
        const unsigned char *icon;
        int iconBytes;
    };

#include "achievement_catalog.inc"

    constexpr auto badgeCount = std::size(badges);
    constexpr const char *progressPath = "achievements.tsv";
    constexpr double toastSeconds = 4.25;

    struct Event
    {
        size_t badge;
        bool casual;
    };

    std::mutex eventMutex;
    std::condition_variable eventReady;
    std::thread progressThread;
    bool active = false;
    bool finishing = false;
    bool casualSession = false;
    std::array<bool, badgeCount> earnedThisSession{};
    std::array<bool, badgeCount> inProfile{};
    std::vector<Event> pending;
    std::vector<Event> outbound;
    std::vector<size_t> notifications;
    std::string casualReason;
    std::atomic<bool> framesHaveWork{false};

    std::vector<size_t> toastQueue;
    const Badge *shown = nullptr;
    Texture2D toastIcon{};
    Sound chime{};
    double toastEnds = 0;
#if defined(__ANDROID__)
    std::atomic<bool> androidOverlay{false};
    std::atomic<size_t> androidBadge{badgeCount};
#endif

    size_t findBadge(std::string_view id)
    {
        const auto match = std::find_if(std::begin(badges), std::end(badges), [id](const Badge& badge) {
            return badge.id == id;
        });
        return static_cast<size_t>(match - std::begin(badges));
    }

    void writeProgress()
    {
        std::vector<Event> events;
        for (;;)
        {
            {
                std::unique_lock lock(eventMutex);
                eventReady.wait(lock, [] { return finishing || !pending.empty(); });
                if (finishing && pending.empty())
                    return;
                pending.swap(events);
            }
            for (const auto &event : events)
            {
                if (inProfile[event.badge])
                    continue;
                const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                if (!detail::appendProgress(progressPath, badges[event.badge].id, now))
                {
                    std::fprintf(stderr, "[achievements] could not save %s\n", badges[event.badge].id);
                    continue;
                }
                inProfile[event.badge] = true;
                std::lock_guard lock(eventMutex);
                notifications.push_back(event.badge);
                framesHaveWork.store(true, std::memory_order_release);
            }
            events.clear();
        }
    }

    bool portuguese()
    {
        const int choice = hostmenu::settings().language.load(std::memory_order_relaxed);
        const char *system = std::getenv("LANG");
        return choice == 1 || (choice == 0 && system && std::string_view(system).starts_with("pt"));
    }

    Sound createChime()
    {
        constexpr int rate = 48000;
        constexpr int frames = rate * 2 / 3;
        constexpr float tau = 6.2831853f;
        constexpr std::array pitches{523.251f, 659.255f, 783.991f};
        std::vector<int16_t> samples(frames);
        for (int i = 0; i < frames; ++i)
        {
            const float time = static_cast<float>(i) / rate;
            float value = 0.0f;
            for (size_t note = 0; note < pitches.size(); ++note)
            {
                const float t = time - static_cast<float>(note) * 0.074f;
                if (t < 0.0f)
                    continue;
                const float phase = tau * pitches[note] * t;
                const float attack = std::min(t * 180.0f, 1.0f);
                value += attack * std::exp(-9.0f * t) * (std::sin(phase) + 0.18f * std::sin(phase * 2.01f));
            }
            const float tail = std::min((frames - i) / (rate * 0.064f), 1.0f);
            samples[i] = static_cast<int16_t>(value * tail * 3000.0f);
        }
        Wave wave{frames, rate, 16, 1, samples.data()};
        return LoadSoundFromWave(wave);
    }

    void beginToast(size_t badge, double now)
    {
        shown = &badges[badge];
        toastEnds = now + toastSeconds;
#if defined(__ANDROID__)
        if (androidOverlay.load(std::memory_order_acquire))
            androidBadge.store(badge, std::memory_order_release);
        else
#endif
        {
            if (toastIcon.id)
                UnloadTexture(toastIcon);
            const Image image = LoadImageFromMemory(".png", shown->icon, shown->iconBytes);
            toastIcon = image.data ? LoadTextureFromImage(image) : Texture2D{};
            if (image.data)
                UnloadImage(image);
            if (toastIcon.id)
                SetTextureFilter(toastIcon, TEXTURE_FILTER_BILINEAR);
        }
        if (IsAudioDeviceReady() && hostmenu::settings().volume.load(std::memory_order_relaxed) > 0)
        {
            if (!chime.frameCount)
                chime = createChime();
            if (chime.frameCount)
                PlaySound(chime);
        }
    }

    void clearToast()
    {
        shown = nullptr;
        if (toastIcon.id)
            UnloadTexture(toastIcon);
        toastIcon = {};
#if defined(__ANDROID__)
        androidBadge.store(badgeCount, std::memory_order_release);
#endif
    }

    void flushEvents()
    {
        std::vector<Event> events;
        std::string reason;
        {
            std::lock_guard lock(eventMutex);
            events.swap(outbound);
            reason.swap(casualReason);
            toastQueue.insert(toastQueue.end(), notifications.begin(), notifications.end());
            notifications.clear();
            framesHaveWork.store(false, std::memory_order_relaxed);
        }
        if (reason == "save_state")
            markExternalSaveLoaded();
        if (!reason.empty())
            markExternalCasual(reason.c_str());
        for (const auto &event : events)
            reportExternal(badges[event.badge].id, event.casual);
    }

    struct RarityStyle
    {
        const char *english;
        const char *portuguese;
        Color tint;
    };
    constexpr std::array<RarityStyle, 4> rarityStyle{{
        {"Common", "Comum", {190, 187, 177, 255}},
        {"Uncommon", "Incomum", {156, 202, 171, 255}},
        {"Rare", "Rara", {154, 194, 241, 255}},
        {"Legendary", "Lendária", {253, 215, 133, 255}},
    }};
}

void start()
{
    inProfile.fill(false);
    detail::readProgress(progressPath, [](std::string_view id, int64_t) {
        const size_t badge = findBadge(id);
        if (badge < badgeCount)
            inProfile[badge] = true;
    });
    earnedThisSession.fill(false);
    casualSession = finishing = false;
    active = true;
    startExternal();
    progressThread = std::thread(writeProgress);
}

void stop()
{
    {
        std::lock_guard lock(eventMutex);
        active = false;
        finishing = true;
    }
    eventReady.notify_one();
    if (progressThread.joinable())
        progressThread.join();
    flushEvents();
    stopExternal();
    clearToast();
    if (chime.frameCount)
        UnloadSound(chime);
    chime = {};
    toastQueue.clear();
}

void unlock(std::string_view id, bool casual)
{
    const size_t badge = findBadge(id);
    if (badge >= badgeCount)
        return;
    {
        std::lock_guard lock(eventMutex);
        if (!active || earnedThisSession[badge])
            return;
        earnedThisSession[badge] = true;
        const Event event{badge, casual || casualSession};
        pending.push_back(event);
        outbound.push_back(event);
        framesHaveWork.store(true, std::memory_order_release);
    }
    eventReady.notify_one();
}

void markCasual(std::string_view reason)
{
    std::lock_guard lock(eventMutex);
    if (!active || casualSession)
        return;
    casualSession = true;
    casualReason.assign(reason);
    framesHaveWork.store(true, std::memory_order_release);
}

#if defined(__ANDROID__)
const char *androidToast()
{
    // Java opts in before starting the game. Older launchers use the native toast.
    androidOverlay.store(true, std::memory_order_release);
    const auto badge = androidBadge.load(std::memory_order_acquire);
    return badge < badgeCount && !externalQuiet() ? badges[badge].id : nullptr;
}

bool drawsToast()
{
    return (shown || !toastQueue.empty()) && !androidOverlay.load(std::memory_order_acquire);
}
#endif

void draw(bool menuOpen)
{
    pollExternal();
    if (framesHaveWork.load(std::memory_order_acquire))
        flushEvents();
    if (externalQuiet())
    {
        toastQueue.clear();
        if (shown)
        {
            clearToast();
            if (chime.frameCount)
                StopSound(chime);
        }
        return;
    }
    if (menuOpen || (!shown && toastQueue.empty()))
        return;

    const double now = GetTime();
    if (now >= toastEnds)
    {
        if (toastQueue.empty())
        {
            clearToast();
            return;
        }
        beginToast(toastQueue.front(), now);
        toastQueue.erase(toastQueue.begin());
    }
#if defined(__ANDROID__)
    if (androidOverlay.load(std::memory_order_acquire))
        return;
#endif

    const int sw = GetScreenWidth();
    const int sh = GetScreenHeight();
    if (sw < 320 || sh < 200)
        return;
    const float scale = std::clamp(sh / 720.0f, 0.7f, 2.0f);
    const auto px = [scale](float value) { return static_cast<int>(value * scale); };
    const int width = std::min(px(390), sw - px(32));
    const int height = px(88);
    const int x = sw - width - px(18);
#if defined(__ANDROID__)
    const int y = px(104); // below the top touch controls
#else
    const int y = px(18);
#endif
    const float fade = std::clamp(static_cast<float>((toastEnds - now) / 0.28), 0.0f, 1.0f);
    const bool pt = portuguese();
    const RarityStyle &rarity = rarityStyle[static_cast<size_t>(shown->rarity)];
    DrawRectangle(x, y, width, height, Fade({16, 22, 26, 248}, fade));
    DrawRectangle(x, y, px(3), height, Fade(rarity.tint, fade));
    DrawRectangleLines(x, y, width, height, Fade({142, 117, 70, 255}, fade));
    const int icon = px(66);
    if (toastIcon.id)
        DrawTexturePro(toastIcon, {0, 0, static_cast<float>(toastIcon.width), static_cast<float>(toastIcon.height)},
                      {static_cast<float>(x + px(11)), static_cast<float>(y + px(11)), static_cast<float>(icon), static_cast<float>(icon)},
                      {0, 0}, 0, Fade(WHITE, fade));
    const int textX = x + px(87);
    DrawText(pt ? "CONQUISTA DESBLOQUEADA" : "ACHIEVEMENT UNLOCKED", textX, y + px(12), px(13), Fade(rarity.tint, fade));
    const char *name = pt ? shown->portuguese : shown->english;
    int fontSize = px(22);
    while (fontSize > 13 && MeasureText(name, fontSize) > width - px(96))
        --fontSize;
    DrawText(name, textX, y + px(32), fontSize, Fade({248, 237, 210, 255}, fade));
    DrawText(TextFormat("%s  ·  %d pts", pt ? rarity.portuguese : rarity.english, shown->points), textX,
             y + px(62), px(14), Fade({204, 199, 185, 255}, fade));
}
}
#endif
