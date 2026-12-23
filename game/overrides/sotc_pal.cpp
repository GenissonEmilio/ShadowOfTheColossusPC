#include "sotc_rumble.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/native_renderer.h"
#include "sotc_achievements.h"
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
#include "sotc_bow_aim.h"
#include "sotc_progressive_scan.h"
#include "sotc_option_input.h"
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

void installSotcPalNativeComparison(PS2Runtime &runtime);
bool installSotcPalNativePreview(PS2Runtime &runtime);

#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
namespace ps2_stubs
{
    bool mpegPlaybackActive();
    void notifyMpegCdStreamStart(PS2Runtime *runtime);
    void notifyMpegCdStreamEof(PS2Runtime *runtime);
}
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
    constexpr uint32_t kPalMpegCreate = 0x01169D50u;
    constexpr uint32_t kPalMpegDemux = 0x0116EFC8u;
    constexpr uint32_t kPalMovieSkipCheck = 0x01168168u;
    constexpr uint32_t kPalPssAfterCreate = 0x01168658u;
    constexpr uint32_t kPalPssRefill = 0x01168720u;
    constexpr uint32_t kPalPssAfterDemux = 0x0116875Cu;
    constexpr uint32_t kPalPssAfterSkipCheck = 0x01168894u;
    constexpr uint32_t kPalPssChunkRemaining = 0x0123AE50u;
    constexpr uint32_t kPalPssFileSize = 0x0123AE74u;
    constexpr uint32_t kPalPssInputBase = 0x011A0000u;

    PS2Runtime::RecompiledFunction g_mpegCreate = nullptr;
    PS2Runtime::RecompiledFunction g_mpegDemux = nullptr;
    PS2Runtime::RecompiledFunction g_movieSkipCheck = nullptr;
    struct PalPssPlayback
    {
        uint32_t decoder = 0;
        uint32_t remaining = 0;
        bool refillAfterPicture = false;
    };
    PalPssPlayback g_pss;
    bool g_palPssInstalled = false;
    enum class NativePresentation { Inactive, Benchmark, Play, Movie };
    NativePresentation g_nativePresentation = NativePresentation::Inactive;

    void mpegCreate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t decoder = GPR_U32(ctx, 4);
        const bool palPss = g_palPssInstalled && GPR_U32(ctx, 31) == kPalPssAfterCreate;
        g_mpegCreate(rdram, ctx, runtime);
        runtime->eeScheduler().leaveIfTransferred();
        if (palPss)
        {
            g_pss = {};
            if (GPR_U32(ctx, 2) != 0u)
            {
                uint32_t fileSize = 0;
                std::memcpy(&fileSize, getMemPtr(rdram, kPalPssFileSize), sizeof(fileSize));
                if (fileSize != 0u)
                {
                    g_pss = {decoder, fileSize, false};
                    ps2_stubs::notifyMpegCdStreamStart(runtime);
                }
            }
        }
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

    void mpegDemux(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (g_pss.decoder == 0u || GPR_U32(ctx, 4) != g_pss.decoder ||
            GPR_U32(ctx, 31) != kPalPssAfterDemux)
        {
            g_mpegDemux(rdram, ctx, runtime);
            return;
        }

        g_pss.refillAfterPicture = false;
        // strFileRead pads the rest of the last chunk and keeps returning zeros
        // after the file. Feed exactly the direct-file size to the decoder.
        if (g_pss.remaining == 0u)
        {
            SET_GPR_U64(ctx, 2, 0u);
            ctx->pc = GPR_U32(ctx, 31);
            return;
        }
        const uint32_t requested = GPR_U32(ctx, 6);
        const uint32_t available = std::min(requested, g_pss.remaining);
        SET_GPR_U32(ctx, 6, available);
        g_mpegDemux(rdram, ctx, runtime);
        runtime->eeScheduler().leaveIfTransferred();
        if (GPR_S32(ctx, 2) > 0)
        {
            g_pss.remaining -= std::min(GPR_U32(ctx, 2), available);
            if (g_pss.remaining == 0u)
                ps2_stubs::notifyMpegCdStreamEof(runtime);
        }
    }

    void movieSkipCheck(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t decoder = GPR_U32(ctx, 4);
        const uint32_t caller = GPR_U32(ctx, 31);
        g_movieSkipCheck(rdram, ctx, runtime);
        runtime->eeScheduler().leaveIfTransferred();
        if (caller != kPalPssAfterSkipCheck || decoder != g_pss.decoder ||
            g_pss.remaining == 0u || GPR_U32(ctx, 2) != 0u)
            return;

        // The guest normally refills from an IPU callback. The desktop decoder
        // bypasses that device. Reuse playPss's fill loop after each picture,
        // with the same stack and the registers it expects at that label.
        if (g_pss.refillAfterPicture)
        {
            SET_GPR_U32(ctx, 16, kPalPssChunkRemaining);
            SET_GPR_U32(ctx, 18, kPalPssInputBase);
            ctx->pc = kPalPssRefill;
        }
        g_pss.refillAfterPicture = true;
    }

    void installMpegCreate(PS2Runtime &runtime)
    {
        if (const auto original = runtime.lookupFunction(kPalMpegCreate); original != mpegCreate)
        {
            g_mpegCreate = original;
            runtime.registerFunction(kPalMpegCreate, mpegCreate);
        }
    }

    void installPalPssPlayback(PS2Runtime &runtime)
    {
        if (std::getenv("PS2X_MODULE_CAPTURE") || !runtime.hasFunction(kPalMpegCreate) ||
            !runtime.hasFunction(kPalMpegDemux) || !runtime.hasFunction(kPalMovieSkipCheck) ||
            !runtime.hasFunction(kPalPssRefill))
            return;

        installMpegCreate(runtime);
        if (const auto original = runtime.lookupFunction(kPalMpegDemux); original != mpegDemux)
        {
            g_mpegDemux = original;
            runtime.registerFunction(kPalMpegDemux, mpegDemux);
        }
        if (const auto original = runtime.lookupFunction(kPalMovieSkipCheck); original != movieSkipCheck)
        {
            g_movieSkipCheck = original;
            runtime.registerFunction(kPalMovieSkipCheck, movieSkipCheck);
        }
        g_palPssInstalled = true;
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
            installMpegCreate(runtime);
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
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
            installPalPssPlayback(*runtime);
#endif
            startNativePreview(*runtime);
        }
        g_gamecoreEntry(rdram, ctx, runtime);
    }

    void applyPalOverrides(PS2Runtime &runtime)
    {
        sotc_rumble::install<sotc_rumble::pal>(runtime);
        if (!runtime.hasFunction(kPalGamecoreEntry))
            return;

        g_gamecoreEntered = false;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
        g_nativePresentation = NativePresentation::Inactive;
        g_pss = {};
        g_palPssInstalled = false;
        if (!std::getenv("PS2X_MODULE_CAPTURE"))
        {
            sotc_bow_aim::install<sotc_bow_aim::pal>(runtime);
            sotc_progressive_scan::install<sotc_progressive_scan::pal>(runtime);
            sotc_option_input::install<sotc_option_input::pal>(runtime);
        }
#endif
        g_gamecoreEntry = runtime.lookupFunction(kPalGamecoreEntry);
        runtime.registerFunction(kPalGamecoreEntry, enterGamecore);
        sotc_achievements::install<sotc_achievements::pal>(runtime);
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
