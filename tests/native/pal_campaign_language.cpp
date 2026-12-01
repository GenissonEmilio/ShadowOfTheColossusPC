#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "ps2_stubs.h"
#include "runtime/native_renderer.h"

#include <array>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

void onSotcPalNativePreviewFrame(PS2Runtime &runtime);

void installSotcPalNativeComparison(PS2Runtime &) {}
static unsigned previewCalls = 0;
bool installSotcPalNativePreview(PS2Runtime &)
{
    ++previewCalls;
    return true;
}

namespace
{
    constexpr uint32_t kGamecoreEntry = 0x01355490u;
    constexpr uint32_t kBootChooseLanguage = 0x0138C2A8u;
    constexpr uint32_t kBootReturn = 0x01361954u;
    constexpr uint32_t kLanguageChosen = 0x01477F3Cu;
    constexpr uint32_t kMpegCreate = 0x01169D50u;
    constexpr uint32_t kMpegDemux = 0x0116EFC8u;
    constexpr uint32_t kMovieSkipCheck = 0x01168168u;
    constexpr uint32_t kPssCreateReturn = 0x01168658u;
    constexpr uint32_t kPssRefill = 0x01168720u;
    constexpr uint32_t kPssDemuxReturn = 0x0116875Cu;
    constexpr uint32_t kPssSkipReturn = 0x01168894u;
    constexpr uint32_t kPssFileSize = 0x0123AE74u;

    unsigned originalCalls = 0;
    unsigned demuxCalls = 0;
    uint32_t demuxInput = 0;
    uint32_t demuxConsumed = 0;
    bool skipMovie = false;

    void setTestEnvironment(const char *name, const char *value)
    {
#ifdef _WIN32
        const int result = _putenv_s(name, value ? value : "");
#else
        const int result = value ? setenv(name, value, 1) : unsetenv(name);
#endif
        assert(result == 0);
    }

    void original(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ++originalCalls;
        SET_GPR_U64(ctx, 2, 0);
        ctx->pc = GPR_U32(ctx, 31);
    }

    void originalMpegCreate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = GPR_U32(ctx, 31);
        ps2_stubs::sceMpegCreate(rdram, ctx, runtime);
    }

    void originalMpegDemux(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ++demuxCalls;
        demuxInput = GPR_U32(ctx, 6);
        assert(demuxConsumed <= demuxInput);
        SET_GPR_U32(ctx, 2, demuxConsumed);
        ctx->pc = GPR_U32(ctx, 31);
    }

    void originalMovieSkipCheck(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        SET_GPR_U32(ctx, 2, skipMovie ? 1u : 0u);
        ctx->pc = GPR_U32(ctx, 31);
    }

    void check(PS2Runtime &runtime, const char *language, bool capture, uint32_t expectedLanguage)
    {
        setTestEnvironment("SOTC_CAMPAIGN_PAL_LANGUAGE", language);
        setTestEnvironment("PS2X_MODULE_CAPTURE", capture ? "1" : nullptr);

        std::vector<uint8_t> ram(PS2_RAM_SIZE, 0x9A);
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 31, kBootReturn);
        const auto before = originalCalls;
        assert(runtime.callGuest(ram.data(), &ctx, kBootChooseLanguage, kBootReturn,
                                 kBootReturn - 8, PS2Runtime::GuestBranchKind::DirectCall, "JAL"));
        assert(ctx.pc == kBootReturn);
        assert(originalCalls == before + (expectedLanguage == 0));
        assert(GPR_U32(&ctx, 2) == (expectedLanguage != 0));

        std::array<uint32_t, 4> words{};
        std::memcpy(words.data(), ram.data() + kLanguageChosen - 4, sizeof(words));
        assert(words[0] == 0x9A9A9A9Au && words[3] == 0x9A9A9A9Au);
        assert(words[1] == (expectedLanguage ? 1u : 0x9A9A9A9Au));
        assert(words[2] == (expectedLanguage ? expectedLanguage : 0x9A9A9A9Au));
    }

    void checkPreview(PS2Runtime &runtime, const char *mode, bool capture, bool noDraw, bool hidden, bool expected,
                      bool haveMpegStub = true)
    {
        setTestEnvironment("SOTC_PAL_NATIVE_PREVIEW", mode);
        setTestEnvironment("PS2X_MODULE_CAPTURE", capture ? "1" : nullptr);
        setTestEnvironment("PS2X_GS_NODRAW", noDraw ? "1" : nullptr);
        setTestEnvironment("PS2X_HIDDEN_WINDOW", hidden ? "1" : nullptr);

        assert(runtime.registerFunction(kGamecoreEntry, original));
        assert(runtime.registerFunction(kMpegCreate, haveMpegStub ? originalMpegCreate : nullptr));
        ps2_game_overrides::applyMatching(runtime, "SCES_533.26", 0x00100010u, 0x5DC13BBCu, true);
        const auto entries = runtime.lookupFunction(kGamecoreEntry);
        assert(entries && entries != original);
        std::vector<uint8_t> ram(PS2_RAM_SIZE);
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 31, kBootReturn);
        const auto before = previewCalls;
        const auto originalBefore = originalCalls;
        entries(ram.data(), &ctx, &runtime);
        entries(ram.data(), &ctx, &runtime);
        assert(previewCalls == before + expected);
        assert(originalCalls == originalBefore + 2);
        assert(ctx.pc == kBootReturn);
        if (haveMpegStub)
        {
            const bool play = expected && mode && std::strcmp(mode, "play") == 0;
            assert((runtime.lookupFunction(kMpegCreate) != originalMpegCreate) == play);
        }
    }

    void checkPssHandoff(PS2Runtime &runtime)
    {
        checkPreview(runtime, "play", false, true, false, true);
        std::vector<uint8_t> ram(PS2_RAM_SIZE);
        R5900Context ctx{};
        const auto createMovie = [&](uint32_t bufferSize)
        {
            SET_GPR_U32(&ctx, 31, kBootReturn);
            SET_GPR_U32(&ctx, 4, 0x1000u);
            SET_GPR_U32(&ctx, 5, 0x4000u);
            SET_GPR_U32(&ctx, 6, bufferSize);
            assert(runtime.callGuest(ram.data(), &ctx, kMpegCreate, kBootReturn, kBootReturn - 8,
                                     PS2Runtime::GuestBranchKind::DirectCall, "JAL"));
            assert(ctx.pc == kBootReturn);
        };

        native_renderer::setShown(true);
        createMovie(0u);
        assert(GPR_U32(&ctx, 2) == 0u);
        assert(native_renderer::shown());

        for (int movie = 0; movie < 2; ++movie)
        {
            // Simulate a displayed native frame without requiring an OpenGL context.
            native_renderer::setShown(true);
            createMovie(0x1000u);
            assert(GPR_U32(&ctx, 2) != 0u);
            assert(!native_renderer::shown());
            onSotcPalNativePreviewFrame(runtime);
            assert(!native_renderer::shown());
            ps2_stubs::sceMpegDelete(ram.data(), &ctx, &runtime);
            onSotcPalNativePreviewFrame(runtime);
            assert(!native_renderer::shown());
        }
    }

    void checkPssStream(PS2Runtime &runtime)
    {
        assert(runtime.registerFunction(kGamecoreEntry, original));
        assert(runtime.registerFunction(kMpegCreate, originalMpegCreate));
        assert(runtime.registerFunction(kMpegDemux, originalMpegDemux));
        assert(runtime.registerFunction(kMovieSkipCheck, originalMovieSkipCheck));
        assert(runtime.registerFunction(kPssRefill, original));
        setTestEnvironment("SOTC_PAL_NATIVE_PREVIEW", nullptr);
        setTestEnvironment("PS2X_MODULE_CAPTURE", nullptr);
        ps2_game_overrides::applyMatching(runtime, "SCES_533.26", 0x00100010u, 0x5DC13BBCu, true);

        constexpr uint32_t decoder = 0x1000u;
        constexpr uint32_t size = 12u;
        std::vector<uint8_t> ram(PS2_RAM_SIZE);
        std::memcpy(ram.data() + kPssFileSize, &size, sizeof(size));
        R5900Context ctx{};
        const auto call = [&](uint32_t function, uint32_t returnPc)
        {
            SET_GPR_U32(&ctx, 31, returnPc);
            SET_GPR_U32(&ctx, 4, decoder);
            return runtime.callGuest(ram.data(), &ctx, function, returnPc, returnPc - 8,
                                     PS2Runtime::GuestBranchKind::DirectCall, "JAL");
        };
        assert(call(kGamecoreEntry, kBootReturn));
        SET_GPR_U32(&ctx, 29, decoder);
        SET_GPR_U32(&ctx, 5, 0x4000u);
        SET_GPR_U32(&ctx, 6, 0x1000u);
        assert(call(kMpegCreate, kPssCreateReturn));

        demuxConsumed = 8u;
        SET_GPR_U32(&ctx, 6, 8u);
        assert(call(kMpegDemux, kPssDemuxReturn));
        assert(GPR_U32(&ctx, 2) == 8u && demuxInput == 8u);

        // Reaching an already full decode queue leaves the input unconsumed.
        demuxConsumed = 0u;
        SET_GPR_U32(&ctx, 6, 8u);
        assert(call(kMpegDemux, kPssDemuxReturn));
        assert(GPR_U32(&ctx, 2) == 0u && demuxInput == 4u);
        assert(call(kMovieSkipCheck, kPssSkipReturn));
        assert(call(kMovieSkipCheck, kBootReturn));
        assert(!call(kMovieSkipCheck, kPssSkipReturn));
        assert(ctx.pc == kPssRefill && GPR_U32(&ctx, 29) == decoder);
        assert(GPR_U32(&ctx, 16) == 0x0123AE50u && GPR_U32(&ctx, 18) == 0x011A0000u);

        // Return from the next refill and preserve a Start press.
        SET_GPR_U32(&ctx, 6, 8u);
        assert(call(kMpegDemux, kPssDemuxReturn));
        assert(call(kMovieSkipCheck, kPssSkipReturn));
        skipMovie = true;
        assert(call(kMovieSkipCheck, kPssSkipReturn) && GPR_U32(&ctx, 2) == 1u);
        skipMovie = false;

        demuxConsumed = 4u;
        SET_GPR_U32(&ctx, 6, 8u);
        assert(call(kMpegDemux, kPssDemuxReturn));
        assert(demuxInput == 4u && GPR_U32(&ctx, 2) == 4u);
        const auto callsAtEnd = demuxCalls;
        SET_GPR_U32(&ctx, 6, 4u);
        assert(call(kMpegDemux, kPssDemuxReturn));
        assert(demuxCalls == callsAtEnd && GPR_U32(&ctx, 2) == 0u);
        assert(call(kMovieSkipCheck, kPssSkipReturn));
        assert(call(kMovieSkipCheck, kPssSkipReturn));
        ps2_stubs::sceMpegDelete(ram.data(), &ctx, &runtime);
    }
}

int main()
{
    auto runtime = std::make_unique<PS2Runtime>();
    assert(runtime->registerFunction(kGamecoreEntry, original));
    assert(runtime->registerFunction(kBootChooseLanguage, original));

    ps2_game_overrides::applyMatching(*runtime, "SCUS_974.72", 0x00100010u, 0x5DC13BBCu, true);
    assert(runtime->lookupFunction(kBootChooseLanguage) == original);
    ps2_game_overrides::applyMatching(*runtime, "SCES_533.26", 0x00100010u, 0x5DC13BBCu, true);
    assert(runtime->lookupFunction(kBootChooseLanguage) != original);

    check(*runtime, nullptr, false, 0);
    check(*runtime, "pt-BR", false, 0);
    check(*runtime, "fr", true, 0);
    check(*runtime, "en", false, 1);
    check(*runtime, "fr", false, 2);
    check(*runtime, "es", false, 3);
    check(*runtime, "de", false, 4);
    check(*runtime, "it", false, 5);

    checkPreview(*runtime, nullptr, false, false, false, false);
    checkPreview(*runtime, "invalid", false, false, true, false);
    checkPreview(*runtime, "compare", true, false, true, false);
    checkPreview(*runtime, "compare", false, false, true, true);
    checkPreview(*runtime, "present", false, false, true, false);
    checkPreview(*runtime, "present", false, true, false, false);
    checkPreview(*runtime, "present", false, true, true, true);
    checkPreview(*runtime, "play", false, true, false, true);
    checkPreview(*runtime, "play", false, true, true, true);
    checkPreview(*runtime, "play", false, false, false, false);
    checkPreview(*runtime, "play", true, true, false, false);
    checkPreview(*runtime, "play", false, true, false, false, false);
    checkPssHandoff(*runtime);
    checkPssStream(*runtime);
}
