#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/native_renderer.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

void installSotcPalNativeComparison(PS2Runtime &runtime);
bool installSotcPalNativePreview(PS2Runtime &runtime);

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
namespace ps2_stubs { bool mpegPlaybackActive(); }
#endif

namespace
{
    constexpr uint32_t kPalSyncPath = 0x001BBD78u;
    constexpr uint32_t kPalGamecoreEntry = 0x01355490u;
    constexpr uint32_t kPalBootChooseLanguage = 0x0138C2A8u;
    constexpr uint32_t kPalLanguageChosen = 0x01477F3Cu;
    constexpr uint32_t kPalChosenLanguage = 0x01477F40u;
    PS2Runtime::RecompiledFunction g_syncPath = nullptr;
    PS2Runtime::RecompiledFunction g_gamecoreEntry = nullptr;
    PS2Runtime::RecompiledFunction g_bootChooseLanguage = nullptr;
    bool g_gamecoreEntered = false;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    constexpr uint32_t kPalMpegCreate = 0x01169D50u; // playPss calls the host MPEG stub here.
    PS2Runtime::RecompiledFunction g_mpegCreate = nullptr;
    enum class NativePresentation { Inactive, Benchmark, Play, Movie };
    NativePresentation g_nativePresentation = NativePresentation::Inactive;

    void mpegCreate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_mpegCreate(rdram, ctx, runtime);
        if (g_nativePresentation == NativePresentation::Play && ps2_stubs::mpegPlaybackActive())
        {
            // The movie transfers decoded guest frames through the GS. Enable
            // those transfers before returning to the PSS player.
            if (native_renderer::shown())
            {
                native_renderer::setShown(false);
                std::cerr << "[sotc:pal-native] using GS for PSS playback\n";
            }
            g_nativePresentation = NativePresentation::Movie;
        }
    }
#endif

    void startNativePreview(PS2Runtime &runtime)
    {
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
        const char *requested = std::getenv("SOTC_PAL_NATIVE_PREVIEW");
        if (!requested || std::getenv("PS2X_MODULE_CAPTURE"))
            return;
        const std::string_view mode = requested;
        const bool play = mode == "play";
        const bool benchmark = mode == "present";
        if (mode != "compare" && !play && !benchmark)
            return;
        if (play || benchmark)
        {
            const char *noDraw = std::getenv("PS2X_GS_NODRAW");
            if (!noDraw || std::strcmp(noDraw, "1") != 0)
            {
                std::cerr << "[sotc:pal-native] native presentation requires PS2X_GS_NODRAW=1\n";
                return;
            }
            if (benchmark)
            {
                const char *hidden = std::getenv("PS2X_HIDDEN_WINDOW");
                if (!hidden || std::strcmp(hidden, "1") != 0)
                {
                    std::cerr << "[sotc:pal-native] benchmark presentation requires a hidden window\n";
                    return;
                }
            }
        }
        if ((play && !runtime.hasFunction(kPalMpegCreate)) || !installSotcPalNativePreview(runtime))
        {
            std::cerr << "[sotc:pal-native] native renderer unavailable; using GS\n";
            return;
        }
        if (play)
        {
            if (const auto original = runtime.lookupFunction(kPalMpegCreate); original != mpegCreate)
            {
                g_mpegCreate = original;
                runtime.registerFunction(kPalMpegCreate, mpegCreate);
            }
            g_nativePresentation = NativePresentation::Play;
        }
        else if (benchmark)
            g_nativePresentation = NativePresentation::Benchmark;
#else
        (void)runtime;
#endif
    }

    uint32_t guestLanguageCode(std::string_view language)
    {
        if (language == "en") return 1;
        if (language == "fr") return 2;
        if (language == "es") return 3;
        if (language == "de") return 4;
        if (language == "it") return 5;
        return 0;
    }

    void bootChooseLanguage(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Use native startup during module capture so the launcher preference
        // cannot change the guest state used to compile any language.
        const char *preference = std::getenv("SOTC_CAMPAIGN_PAL_LANGUAGE");
        const uint32_t language = preference && !std::getenv("PS2X_MODULE_CAPTURE")
            ? guestLanguageCode(preference) : 0;
        if (!language)
        {
            g_bootChooseLanguage(rdram, ctx, runtime);
            return;
        }

        // Match bootChooseLangScript's successful memory-card branch in RAM.
        // The guest applies this code before loading localized assets and
        // separately reads its usual display mode from the card.
        constexpr uint32_t chosen = 1;
        std::memcpy(getMemPtr(rdram, kPalLanguageChosen), &chosen, sizeof(chosen));
        std::memcpy(getMemPtr(rdram, kPalChosenLanguage), &language, sizeof(language));
        SET_GPR_U64(ctx, 2, chosen);
        ctx->pc = GPR_U32(ctx, 31);
        std::cerr << "[campaign-language] " << preference << '\n';
    }

    void syncPath(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_gamecoreEntered && GPR_U32(ctx, 4) == 0u)
        {
            auto &memory = runtime->memory();
            memory.processPendingTransfers();
            // This also waits for GIF packet work dispatched by the VU1
            // worker. The caller's guest timeout measures PS2 work and would
            // otherwise expire while the host workers are still processing it.
            memory.syncVu1();
        }
        // Keep the game's VIF/DMA status, timeout and error handling. Polls
        // (a0 != 0) must stay nonblocking.
        g_syncPath(rdram, ctx, runtime);
    }

    void enterGamecore(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_gamecoreEntered)
        {
            g_gamecoreEntered = true;
            runtime->eeScheduler().enableHostClockSync();
            std::cerr << "[sotc] PAL GAMECORE entered\n";
            startNativePreview(*runtime);
        }
        g_gamecoreEntry(rdram, ctx, runtime);
    }

    void applyPalOverrides(PS2Runtime &runtime)
    {
        if (!runtime.hasFunction(kPalGamecoreEntry))
            return;

        g_gamecoreEntered = false;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
        g_nativePresentation = NativePresentation::Inactive;
#endif
        g_gamecoreEntry = runtime.lookupFunction(kPalGamecoreEntry);
        runtime.registerFunction(kPalGamecoreEntry, enterGamecore);
        installSotcPalNativeComparison(runtime);
        if (runtime.hasFunction(kPalBootChooseLanguage))
        {
            if (const auto original = runtime.lookupFunction(kPalBootChooseLanguage); original != bootChooseLanguage)
            {
                g_bootChooseLanguage = original;
                runtime.registerFunction(kPalBootChooseLanguage, bootChooseLanguage);
            }
        }
        if (runtime.hasFunction(kPalSyncPath))
        {
            g_syncPath = runtime.lookupFunction(kPalSyncPath);
            runtime.registerFunction(kPalSyncPath, syncPath);
        }
    }
}

void onSotcPalNativePreviewFrame(PS2Runtime &runtime)
{
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    if (g_nativePresentation == NativePresentation::Inactive)
        return;
    if (g_nativePresentation == NativePresentation::Movie)
    {
        // sceMpegDelete closes the active decoder. Discard this handoff since
        // syncFrame may have just submitted draws recorded before the movie.
        if (!ps2_stubs::mpegPlaybackActive())
            g_nativePresentation = NativePresentation::Play;
        return;
    }
    if (g_nativePresentation == NativePresentation::Play &&
        (native_renderer::shown() || ps2_stubs::mpegPlaybackActive()))
        return;

    // Wait for the submitted model frame. The shared output can still refer
    // to an earlier 2D frame while the OpenGL worker draws the first 3D one.
    std::string error;
    if (!native_renderer::stateBarrier(error))
    {
        std::cerr << "[sotc:pal-native] preview handoff deferred: " << error << '\n';
        return;
    }
    if (!native_renderer::sharedFrameReady())
    {
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0;
        if (!native_renderer::latestFrame(pixels, width, height) || width == 0 || height == 0)
            return;
    }

    // Publish a native frame before switching. The earlier language and video
    // menus and outstanding VIF/GIF work still use the compatibility renderer.
    runtime.memory().processPendingTransfers();
    runtime.memory().syncVu1();
    native_renderer::setShown(true);
    std::cerr << (g_nativePresentation == NativePresentation::Play
        ? "[sotc:pal-native] presenting native PAL\n"
        : "[sotc:pal-native] presenting native preview\n");
    if (g_nativePresentation == NativePresentation::Benchmark)
        g_nativePresentation = NativePresentation::Inactive;
#else
    (void)runtime;
#endif
}

PS2_REGISTER_GAME_OVERRIDE("Shadow of the Colossus (PAL)", "SCES_533.26", 0x00100010u, 0x5DC13BBCu, applyPalOverrides)
