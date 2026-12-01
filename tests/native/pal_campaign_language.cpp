#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <array>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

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

    unsigned originalCalls = 0;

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

    void checkPreview(PS2Runtime &runtime, const char *mode, bool capture, bool noDraw, bool hidden, bool expected)
    {
        setTestEnvironment("SOTC_PAL_NATIVE_PREVIEW", mode);
        setTestEnvironment("PS2X_MODULE_CAPTURE", capture ? "1" : nullptr);
        setTestEnvironment("PS2X_GS_NODRAW", noDraw ? "1" : nullptr);
        setTestEnvironment("PS2X_HIDDEN_WINDOW", hidden ? "1" : nullptr);

        assert(runtime.registerFunction(kGamecoreEntry, original));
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
}
