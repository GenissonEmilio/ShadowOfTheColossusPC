#include "runtime/host_menu.h"
#include "host_gamepad.h"
#include "runtime/desktop_input.h"
#include "runtime/desktop_video.h"
#include "runtime/native_tuning.h"
#include "runtime/ps2_pad.h"
#include "runtime/state_manager.h"
#if defined(PS2X_DESKTOP_VIDEO) && defined(__linux__) && !defined(__ANDROID__)
#include "arena_title.h"
#endif
#ifdef PS2X_DESKTOP_VIDEO
#include "runtime/native_renderer.h"
#endif

#include "raylib.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#if defined(PLATFORM_VITA)
#include <psp2/apputil.h>
#include <psp2/system_param.h>
#endif

namespace hostmenu
{
namespace
{
    Settings g_settings;
    std::atomic<bool> g_open{false};
    bool g_help = false;
    bool g_quit = false;
    bool g_quitArmed = false; // "Quit game" needs a second Cross
    std::atomic<bool> g_holdBlock{false}; // a button pressed in the menu is still held
    int g_tab = 0, g_item = 0;
    Rectangle g_tabRects[8]{};
    std::vector<std::pair<Rectangle, int>> g_rowRects;
    bool g_stateConfirm = false, g_stateConfirmYes = false;
    int g_stateConfirmItem = 0;
    Rectangle g_stateConfirmRects[2]{}; // cancel, confirm
    std::string g_stateMessage;
    double g_lastSelect = -1.0;
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    std::atomic<bool> g_quitConfirm{false};
    bool g_quitConfirmYes = false;
    Rectangle g_quitConfirmRects[2]{}; // cancel, quit
    bool g_menuChord = false, g_quitChord = false;
    bool g_selectClosePending = false;
#endif
#ifdef PS2X_DESKTOP_VIDEO
    std::atomic<bool> g_widescreenAvailable{false};
    bool g_campaignTranslationAvailable = false;
    enum CampaignPreference { AskForLanguage, FollowSystemLanguage, English, PortugueseBrazil, CampaignPreferenceCount };
    int g_campaignPreference = AskForLanguage;
    const char *const kCampaignLanguages[] = {"Choose on startup", "Automatic", "English", "Português (Brasil)"};
#endif

#if defined(PLATFORM_VITA)
    const char *kSettingsPath = "ux0:data/celosia/settings.cfg";
#else
    const char *kSettingsPath = "celosia_settings.cfg";
#endif
    constexpr double kDoubleTapSeconds = 0.35;

    // ---- Text -------------------------------------------------------------

    bool portuguese()
    {
        const int choice = g_settings.language.load();
        if (choice != 0)
            return choice == 1;
        static const bool systemPt = []
        {
#if defined(PLATFORM_VITA)
            SceAppUtilInitParam init{};
            SceAppUtilBootParam boot{};
            sceAppUtilInit(&init, &boot);
            int lang = 0;
            sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang);
            return lang == SCE_SYSTEM_PARAM_LANG_PORTUGUESE_PT || lang == SCE_SYSTEM_PARAM_LANG_PORTUGUESE_BR;
#else
            const char *lang = std::getenv("LANG");
            return lang && std::strncmp(lang, "pt", 2) == 0;
#endif
        }();
        return systemPt;
    }

    // English text -> Portuguese.
    const char *T(const char *en)
    {
        if (!portuguese())
            return en;
        static const struct
        {
            const char *en, *pt;
        } kTexts[] = {
            {"SETTINGS", "AJUSTES"},
            {"Video", "Vídeo"},
            {"Sound", "Som"},
            {"System", "Sistema"},
            {"About", "Sobre"},
            {"States", "Estados"},
            {"Quick state", "Estado rápido"},
            {"Empty", "Vazio"},
            {"Save", "Salvar"},
            {"Load", "Carregar"},
            {"Delete", "Excluir"},
            {"Cancel", "Cancelar"},
            {"Confirm", "Confirmar"},
            {"Quit game?", "Sair do jogo?"},
            {"Quit game", "Sair do jogo"},
            {"Arrows", "Setas"},
            {"Overwrite this state?", "Substituir este estado?"},
            {"Load this state?", "Carregar este estado?"},
            {"Delete this state?", "Excluir este estado?"},
            {"The selected state is empty.", "O estado selecionado está vazio."},
            {"Please wait for the current operation.", "Aguarde a operação atual terminar."},
            {"Loading replaces the current game position and progress. Your memory-card file is preserved.",
             "Carregar substitui a posição e o progresso atuais do jogo. O arquivo do cartão de memória é preservado."},
            {"This replaces the selected state with the current game session.",
             "Isto substitui o estado selecionado pela sessão atual do jogo."},
            {"This removes only the selected state file.", "Isto remove apenas o arquivo do estado selecionado."},
            {"Renderer", "Gráficos"},
            {"Quality", "Qualidade"},
            {"Debug", "Depuração"},
            {"Exact transparency", "Transparências precisas"},
            {"Show FPS", "Mostrar FPS"},
            {"Screen", "Tela"},
            {"Fullscreen", "Tela cheia"},
            {"Window resolution", "Resolução da janela"},
            {"FSR 1 upscaling", "Upscaling FSR 1"},
            {"Frame generation (2x)", "Geração de quadros (2x)"},
            {"The native renderer adds an interpolated frame when the display has room. The game keeps its base frame rate.",
             "O renderizador nativo gera um quadro intermediário quando há tempo para exibi-lo. O jogo mantém a taxa de quadros base."},
            {"Requires native renderer", "Requer renderizador nativo"},
            {"Change the PAL renderer in the launcher", "Altere o renderizador PAL no launcher"},
            {"Shows game frames and the video frame rate, including any generated frames.",
             "Mostra a taxa de quadros do jogo e a taxa de vídeo, incluindo quadros gerados."},
            {"Uses the current monitor's resolution in fullscreen. F11 also toggles this.",
             "Usa a resolução do monitor atual em tela cheia. F11 também alterna o modo."},
            {"Selects the game window size. Automatic lets you resize it freely. Fullscreen uses the monitor resolution.",
             "Escolhe o tamanho da janela do jogo. Automático permite redimensionar. A tela cheia usa a resolução do monitor."},
            {"Uses AMD FSR 1 to upscale the game picture when it is smaller than the display area. "
             "Lower the resolution in Quality to reduce rendering load. Sharp mode uses whole-pixel scaling.",
             "Usa AMD FSR 1 para ampliar a imagem do jogo quando ela é menor que a área de exibição. "
             "Reduza a resolução em Qualidade para aliviar a renderização. O modo Nítido usa escala inteira."},
            {"Synchronizes frame presentation with the monitor to reduce tearing.",
             "Sincroniza a apresentação dos quadros com o monitor para reduzir cortes na imagem."},
            {"Volume", "Volume"},
            {"Language", "Idioma"},
            {"Game language", "Idioma do jogo"},
            {"Choose on startup", "Escolher ao iniciar"},
            {"The change applies the next time you start the game.", "A mudança vale na próxima vez que você iniciar o jogo."},
            {"Arrows / Enter", "Setas / Enter"},
            {"Return to launcher", "Voltar ao launcher"},
            {"On", "Ligado"},
            {"Off", "Desligado"},
            {"Fit (4:3)", "Ajustar (4:3)"},
            {"Stretch", "Esticar"},
            {"Sharp (whole scale)", "Nítido (escala inteira)"},
            {"Widescreen (16:9)", "Tela larga (16:9)"},
            {"16:9 unavailable (showing 4:3)", "16:9 indisponível (imagem em 4:3)"},
            {"Choose 4:3, stretch, or whole-pixel scaling. Widescreen (16:9) is unavailable in this game.",
             "Escolha 4:3, tela esticada ou escala inteira. Tela larga (16:9) está indisponível neste jogo."},
            {"Automatic", "Automático"},
            {"Confirm again to return", "Confirme de novo para sair"},
            {"L/R: tab   D-pad: choose   X: change   Triangle: help   O: close",
             "L/R: aba   Direcional: escolher   X: mudar   Triângulo: ajuda   O: fechar"},
            {"Triangle / O: back", "Triângulo / O: voltar"},
            {"Tabs", "Abas"},
            {"Choose", "Escolher"},
            {"Change", "Mudar"},
            {"Help", "Ajuda"},
            {"Close", "Fechar"},
            {"Back", "Voltar"},
            {"Draws the effects that use the alpha test exactly like the PS2 (clouds, mist, shadows). "
             "Turning it off gains a few frames per second; some mist and edges look harder.",
             "Desenha os efeitos que usam o teste de alfa exatamente como o PS2 (nuvens, névoa, sombras). "
             "Desligar ganha alguns quadros por segundo; parte da névoa e das bordas fica mais dura."},
            {"Shows the game's frame rate in the corner of the screen.",
             "Mostra a taxa de quadros do jogo no canto da tela."},
            {"Fit keeps the original 4:3 view. Widescreen expands the view to 16:9. Both add bars when needed. "
             "Stretch fills the screen. Sharp uses the largest whole multiple of the original size.",
             "Ajustar mantém a visão original em 4:3. Tela larga amplia a visão para 16:9. Ambos usam faixas quando necessário. "
             "Esticar preenche a tela. Nítido usa o maior múltiplo inteiro do tamanho original."},
            {"Volume of the game's sound and music.", "Volume do som e da música do jogo."},
            {"Language of this menu. Automatic follows the system language.",
             "Idioma deste menu. Automático segue o idioma do sistema."},
            {"Closes the game. Unsaved progress is lost.", "Fecha o jogo. O progresso não salvo é perdido."},
            {"Shadow of the Colossus, recompiled to run natively.", "Shadow of the Colossus, recompilado para rodar nativamente."},
            {"celosia - port by HenryKun55", "celosia - port por HenryKun55"},
            {"Shadow of the Colossus (c) Sony Interactive Entertainment.", "Shadow of the Colossus (c) Sony Interactive Entertainment."},
            {"Built on PS2Recomp. Thanks to the sotc-pc project.", "Feito sobre o PS2Recomp. Obrigado ao projeto sotc-pc."},
        };
        for (const auto &t : kTexts)
            if (std::strcmp(t.en, en) == 0)
                return t.pt;
        return en;
    }

    // ---- Items ------------------------------------------------------------

    enum ItemId
    {
        kExactAlpha,
        kShowFps,
        kScreen,
#ifdef PS2X_DESKTOP_VIDEO
        kVSync,
        kFullscreen,
        kWindowResolution,
        kUpscaleFsr,
        kFrameGeneration,
#endif
        kVolume,
        kLanguage,
        kQuit,
#ifdef PS2X_DESKTOP_VIDEO
        kCampaignLanguage,
#endif
    };

    struct Item
    {
        ItemId id;
        const char *label;
        const char *help;
    };

    struct Tab
    {
        const char *label;
        const Item *items;
        int count;
    };

    const Item kVideoItems[] = {
        {kExactAlpha, "Exact transparency",
         "Draws the effects that use the alpha test exactly like the PS2 (clouds, mist, shadows). "
         "Turning it off gains a few frames per second; some mist and edges look harder."},
#ifdef PS2X_DESKTOP_VIDEO
        {kShowFps, "Show FPS", "Shows game frames and the video frame rate, including any generated frames."},
#else
        {kShowFps, "Show FPS", "Shows the game's frame rate in the corner of the screen."},
#endif
        {kScreen, "Screen",
         "Fit keeps the original 4:3 view. Widescreen expands the view to 16:9. Both add bars when needed. "
         "Stretch fills the screen. Sharp uses the largest whole multiple of the original size."},
#ifdef PS2X_DESKTOP_VIDEO
        {kVSync, "VSync", "Synchronizes frame presentation with the monitor to reduce tearing."},
        {kFullscreen, "Fullscreen", "Uses the current monitor's resolution in fullscreen. F11 also toggles this."},
        {kWindowResolution, "Window resolution",
         "Selects the game window size. Automatic lets you resize it freely. Fullscreen uses the monitor resolution."},
        {kUpscaleFsr, "FSR 1 upscaling",
         "Uses AMD FSR 1 to upscale the game picture when it is smaller than the display area. "
         "Lower the resolution in Quality to reduce rendering load. Sharp mode uses whole-pixel scaling."},
        {kFrameGeneration, "Frame generation (2x)",
         "The native renderer adds an interpolated frame when the display has room. The game keeps its base frame rate."},
#endif
    };
    const Item kSoundItems[] = {
        {kVolume, "Volume", "Volume of the game's sound and music."},
    };
    const Item kSystemItems[] = {
        {kLanguage, "Language", "Language of this menu. Automatic follows the system language."},
        {kQuit, "Return to launcher", "Closes the game. Unsaved progress is lost."},
#ifdef PS2X_DESKTOP_VIDEO
        {kCampaignLanguage, "Game language", "The change applies the next time you start the game."},
#endif
    };
    // The Quality, Renderer and Debug tabs list native_renderer::tuningItems()
    // (the same list as the Mac's F10 panel), each with a last "Defaults" row:
    // Quality the preset, resolution, filtering...; Debug what to draw at
    // all, the layers; Renderer the rest.
    constexpr int kQualityTab = 1, kRendererTab = 2, kDebugTab = 3, kStatesTab = 6;
    const Tab kTabs[] = {
        {"Video", kVideoItems, static_cast<int>(sizeof(kVideoItems) / sizeof(kVideoItems[0]))},
        {"Quality", nullptr, -1},
        {"Renderer", nullptr, -1},
        {"Debug", nullptr, -1},
        {"Sound", kSoundItems, 1},
        {"System", kSystemItems, 2},
        {"States", nullptr, -1},
        {"About", nullptr, 0},
    };
    constexpr int kTabCount = 8;
    int g_tabNow = 0; // the tab the renderer helpers below list

    // The list's items of a tuning tab.
    const std::vector<int> &tuningRows(int tab)
    {
        static std::vector<int> normal, dbg, quality;
        if (normal.empty() && dbg.empty())
        {
            const auto &items = native_renderer::tuningItems();
            for (int i = 0; i < static_cast<int>(items.size()); ++i)
                (items[i].debug ? dbg : (items[i].quality ? quality : normal)).push_back(i);
        }
        return tab == kDebugTab ? dbg : (tab == kQualityTab ? quality : normal);
    }

    bool isTuningTab(int tab) { return tab == kQualityTab || tab == kRendererTab || tab == kDebugTab; }

    int itemCount(int tab)
    {
#ifdef PS2X_DESKTOP_VIDEO
        if (kTabs[tab].items == kSystemItems && g_campaignTranslationAvailable)
            return static_cast<int>(sizeof(kSystemItems) / sizeof(kSystemItems[0]));
#endif
        if (tab == kStatesTab)
            return savestates::SlotCount * 3;
        return isTuningTab(tab) ? static_cast<int>(tuningRows(tab).size()) + 1 : kTabs[tab].count;
    }

    void stateAction(int item, bool confirmed = false)
    {
        if (savestates::busy())
        {
            // Keep the manager's live progress/result visible after this
            // operation completes instead of pinning a stale local warning.
            g_stateMessage.clear();
            return;
        }
        const int slot = item / 3, operation = item % 3;
        if (slot < 0 || slot >= savestates::SlotCount)
            return;
        const auto slots = savestates::slots();
        if (operation != 0 && !slots[slot].exists)
        {
            g_stateMessage = T("The selected state is empty.");
            return;
        }
        if (!confirmed && (operation != 0 || slots[slot].exists))
        {
            g_stateConfirm = true;
            g_stateConfirmYes = false;
            g_stateConfirmItem = item;
            return;
        }
        g_stateMessage.clear();
        const savestates::Action action = operation == 0 ? savestates::Action::Save :
                                          operation == 1 ? savestates::Action::Load : savestates::Action::Delete;
        savestates::request(action, slot);
    }

    // Row i of the current tuning tab -> the list's item (or -1: the reset row).
    int tuningIndex(int i)
    {
        const auto &rows = tuningRows(g_tabNow);
        return i < static_cast<int>(rows.size()) ? rows[i] : -1;
    }

#ifdef PS2X_DESKTOP_VIDEO
    bool isPalRendererSwitch(int index)
    {
        static const bool palPlay = [] {
            const char *mode = std::getenv("SOTC_PAL_NATIVE_PREVIEW");
            return mode && std::strcmp(mode, "play") == 0;
        }();
        return palPlay && index >= 0 && !g_widescreenAvailable.load(std::memory_order_relaxed) &&
               native_renderer::tuningItems()[index].toggle == &native_renderer::Tuning::showNative;
    }
#endif

    bool canChangeTuning(int index)
    {
#ifdef PS2X_DESKTOP_VIDEO
        // The PAL native path stops maintaining a drawable GS framebuffer
        // after handoff. The launcher can choose either renderer at startup.
        if (isPalRendererSwitch(index))
            return false;
        if (native_renderer::shown())
            return true;
        if (index < 0)
            return false;
        using native_renderer::Tuning;
        const auto toggle = native_renderer::tuningItems()[index].toggle;
        if (toggle == &Tuning::fxaa || toggle == &Tuning::frameCap30)
            return true;
        if (toggle == &Tuning::showNative && g_widescreenAvailable.load(std::memory_order_relaxed))
        {
            // Allow switching back after choosing the GS picture in the USA game.
            const char *mode = std::getenv("SOTC_NATIVE");
            return mode && std::atoi(mode) != 2;
        }
        return false;
#else
        (void)index;
        return true;
#endif
    }

    const char *rendererLabel(int i)
    {
        const int k = tuningIndex(i);
        if (k < 0)
            return portuguese() ? "Restaurar padrões" : "Reset to defaults";
        const auto &item = native_renderer::tuningItems()[k];
        return portuguese() ? item.labelPt : item.label;
    }

    const char *rendererHelp(int i)
    {
        const int k = tuningIndex(i);
#ifdef PS2X_DESKTOP_VIDEO
        if (isPalRendererSwitch(k))
            return T("Change the PAL renderer in the launcher");
#endif
        if (!canChangeTuning(k))
            return T("Requires native renderer");
        if (k < 0)
            return portuguese() ? "Volta todos os ajustes do renderer aos valores padrão." : "Puts every renderer adjustment back to its default.";
        const auto &item = native_renderer::tuningItems()[k];
        if (!native_renderer::tuningApplies(item))
        {
            // Said first: it changes nothing on this renderer.
            static std::string text;
            text = std::string(portuguese() ? "Sem efeito no renderer " : "No effect on the ") + native_renderer::backendName() +
                   (portuguese() ? " em uso. " : " renderer in use. ") + (portuguese() ? item.helpPt : item.help);
            return text.c_str();
        }
        return portuguese() ? item.helpPt : item.help;
    }

    std::string rendererValue(int i, bool enabled)
    {
        const int k = tuningIndex(i);
#ifdef PS2X_DESKTOP_VIDEO
        if (isPalRendererSwitch(k))
            return T("Change the PAL renderer in the launcher");
#endif
        if (!enabled)
            return T("Requires native renderer");
        if (k < 0)
            return "";
        const auto &item = native_renderer::tuningItems()[k];
        std::string v = native_renderer::tuningValueText(item, portuguese());
        if (v == "On" || v == "Off")
            v = T(v.c_str());
        if (!native_renderer::tuningApplies(item)) // listed, but this renderer ignores it
            v += portuguese() ? (item.backends == 1 ? " (só Metal)" : " (só OpenGL)") : (item.backends == 1 ? " (Metal only)" : " (OpenGL only)");
        return v;
    }

    const char *itemHelp(const Item &item)
    {
#ifdef PS2X_DESKTOP_VIDEO
        if (item.id == kScreen && !g_widescreenAvailable.load(std::memory_order_relaxed))
            return T("Choose 4:3, stretch, or whole-pixel scaling. Widescreen (16:9) is unavailable in this game.");
#endif
        return T(item.help);
    }

    std::string valueText(ItemId id)
    {
        switch (id)
        {
        case kExactAlpha: return T(g_settings.exactAlpha ? "On" : "Off");
        case kShowFps: return T(g_settings.showFps ? "On" : "Off");
#ifdef PS2X_DESKTOP_VIDEO
        case kVSync: return T(g_settings.vsync ? "On" : "Off");
        case kFullscreen: return T(g_settings.fullscreen ? "On" : "Off");
        case kUpscaleFsr: return T(g_settings.upscaleFsr ? "On" : "Off");
        case kFrameGeneration:
            return T(native_renderer::shown() ? (g_settings.frameGeneration ? "On" : "Off") : "Requires native renderer");
        case kWindowResolution:
        {
            const int resolution = g_settings.windowResolution.load();
            if (resolution == 0) return T("Automatic");
            const auto size = desktop_video::kWindowResolutions[resolution];
            return std::to_string(size.width) + " x " + std::to_string(size.height);
        }
#endif
        case kScreen:
        {
            static const char *modes[kScreenModeCount] = {"Fit (4:3)", "Stretch", "Sharp (whole scale)", "Widescreen (16:9)"};
            const int mode = std::clamp(g_settings.screenMode.load(), 0, kScreenModeCount - 1);
#ifdef PS2X_DESKTOP_VIDEO
            if (mode == kScreenWidescreen && !g_widescreenAvailable.load(std::memory_order_relaxed))
                return T("16:9 unavailable (showing 4:3)");
#endif
            return T(modes[mode]);
        }
        case kVolume:
        {
            const int v = g_settings.volume.load();
            return std::string(static_cast<size_t>(v), '|') + std::string(static_cast<size_t>(10 - v), '.') + "  " + std::to_string(v * 10) + "%";
        }
        case kLanguage:
        {
            static const char *langs[] = {"Automatic", "Português", "English"};
            return T(langs[std::clamp(g_settings.language.load(), 0, 2)]);
        }
#ifdef PS2X_DESKTOP_VIDEO
        case kCampaignLanguage: return T(kCampaignLanguages[g_campaignPreference]);
#endif
        case kQuit: return g_quitArmed ? T("Confirm again to return") : "";
        }
        return "";
    }

    // ---- Persistence --------------------------------------------------------

    void save()
    {
        FILE *f = std::fopen(kSettingsPath, "w");
        if (!f)
            return;
        std::fprintf(f, "exact_alpha=%d\nshow_fps=%d\nscreen=%d\nfullscreen=%d\nvolume=%d\nlanguage=%d\n", g_settings.exactAlpha ? 1 : 0,
                     g_settings.showFps ? 1 : 0, g_settings.screenMode.load(), g_settings.fullscreen ? 1 : 0,
                     g_settings.volume.load(), g_settings.language.load());
#ifdef PS2X_DESKTOP_VIDEO
        std::fprintf(f, "vsync=%d\nwindow_resolution=%d\nupscale_fsr=%d\n", g_settings.vsync ? 1 : 0,
                     g_settings.windowResolution.load(), g_settings.upscaleFsr ? 1 : 0);
        std::fprintf(f, "frame_generation=%d\n", g_settings.frameGeneration ? 1 : 0);
        std::fprintf(f, "campaign_language=%d\n", g_campaignPreference);
#endif
        const native_renderer::Tuning &t = native_renderer::tuning();
        for (const native_renderer::TuningItem &item : native_renderer::tuningItems())
        {
            double value = 0.0;
            if (item.toggle)
                value = t.*item.toggle ? 1.0 : 0.0;
            else if (item.mask) // hidden layers: 1 = hidden
                value = ((t.*item.mask >> item.bit) & 1u) ? 1.0 : 0.0;
            else
                value = static_cast<double>(t.*item.number);
            std::fprintf(f, "%s=%g\n", item.key, value);
        }
        std::fclose(f);
    }

    // Changes an item by +1/-1 (Cross and right = +1).
    void change(ItemId id, int dir)
    {
        switch (id)
        {
        case kExactAlpha: g_settings.exactAlpha = !g_settings.exactAlpha; break;
        case kShowFps: g_settings.showFps = !g_settings.showFps; break;
#ifdef PS2X_DESKTOP_VIDEO
        case kVSync: g_settings.vsync = !g_settings.vsync; break;
        case kFullscreen: g_settings.fullscreen = !g_settings.fullscreen; break;
        case kWindowResolution:
            g_settings.windowResolution = (g_settings.windowResolution + desktop_video::kWindowResolutionCount + dir)
                % desktop_video::kWindowResolutionCount;
            break;
        case kUpscaleFsr: g_settings.upscaleFsr = !g_settings.upscaleFsr; break;
        case kFrameGeneration:
            if (!native_renderer::shown()) return;
            g_settings.frameGeneration = !g_settings.frameGeneration;
            break;
#endif
        case kScreen:
        {
            int modeCount = kScreenModeCount;
#ifdef PS2X_DESKTOP_VIDEO
            if (!g_widescreenAvailable.load(std::memory_order_relaxed))
                modeCount = kScreenWidescreen;
#endif
            g_settings.screenMode = (g_settings.screenMode + modeCount + dir) % modeCount;
            break;
        }
        case kVolume: g_settings.volume = std::clamp(g_settings.volume + dir, 0, 10); break;
        case kLanguage: g_settings.language = (g_settings.language + 3 + dir) % 3; break;
#ifdef PS2X_DESKTOP_VIDEO
        case kCampaignLanguage:
            g_campaignPreference = (g_campaignPreference + CampaignPreferenceCount + dir) % CampaignPreferenceCount;
            break;
#endif
        case kQuit:
            if (dir > 0)
            {
                if (g_quitArmed)
                    g_quit = true;
                g_quitArmed = true;
            }
            return;
        }
        save();
    }

    // ---- Input --------------------------------------------------------------

    enum Button
    {
        kUp, kDown, kLeft, kRight, kCross, kCircle, kTriangle, kL1, kR1, kSelect,
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
        kStart, kL3, kR3,
#endif
        kButtonCount
    };

    bool g_down[kButtonCount] = {};
    bool g_prev[kButtonCount] = {};

    void readButtons()
    {
        std::memcpy(g_prev, g_down, sizeof(g_down));
        std::memset(g_down, 0, sizeof(g_down));
        const auto pad = ps2pad::readHostGamepad();
        if (pad.index >= 0)
        {
            g_down[kUp] = pad.buttons[GAMEPAD_BUTTON_LEFT_FACE_UP] || pad.axes[GAMEPAD_AXIS_LEFT_Y] < -0.6f;
            g_down[kDown] = pad.buttons[GAMEPAD_BUTTON_LEFT_FACE_DOWN] || pad.axes[GAMEPAD_AXIS_LEFT_Y] > 0.6f;
            g_down[kLeft] = pad.buttons[GAMEPAD_BUTTON_LEFT_FACE_LEFT] || pad.axes[GAMEPAD_AXIS_LEFT_X] < -0.6f;
            g_down[kRight] = pad.buttons[GAMEPAD_BUTTON_LEFT_FACE_RIGHT] || pad.axes[GAMEPAD_AXIS_LEFT_X] > 0.6f;
            g_down[kCross] = pad.buttons[GAMEPAD_BUTTON_RIGHT_FACE_DOWN];
            g_down[kCircle] = pad.buttons[GAMEPAD_BUTTON_RIGHT_FACE_RIGHT];
            g_down[kTriangle] = pad.buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP];
            g_down[kL1] = pad.buttons[GAMEPAD_BUTTON_LEFT_TRIGGER_1];
            g_down[kR1] = pad.buttons[GAMEPAD_BUTTON_RIGHT_TRIGGER_1];
            g_down[kSelect] = pad.buttons[GAMEPAD_BUTTON_MIDDLE_LEFT];
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
            g_down[kStart] = pad.buttons[GAMEPAD_BUTTON_MIDDLE_RIGHT];
            g_down[kL3] = pad.buttons[GAMEPAD_BUTTON_LEFT_THUMB];
            g_down[kR3] = pad.buttons[GAMEPAD_BUTTON_RIGHT_THUMB];
#endif
        }
        // Keyboard: arrows, Enter = Cross, Backspace = Circle, H = help, Q/E = tabs.
        g_down[kUp] |= IsKeyDown(KEY_UP);
        g_down[kDown] |= IsKeyDown(KEY_DOWN);
        g_down[kLeft] |= IsKeyDown(KEY_LEFT);
        g_down[kRight] |= IsKeyDown(KEY_RIGHT);
        g_down[kCross] |= IsKeyDown(KEY_ENTER);
        g_down[kCircle] |= IsKeyDown(KEY_BACKSPACE);
        g_down[kTriangle] |= IsKeyDown(KEY_H);
        g_down[kL1] |= IsKeyDown(KEY_Q);
        g_down[kR1] |= IsKeyDown(KEY_E);
    }

    bool pressed(Button b) { return g_down[b] && !g_prev[b]; }

    bool anyDown()
    {
        for (bool d : g_down)
            if (d)
                return true;
        return false;
    }

#if defined(PS2X_DESKTOP_VIDEO) && defined(__linux__) && !defined(__ANDROID__)
    std::atomic<bool> g_arenaOpen{false};
    bool g_arenaError = false;
    Rectangle g_arenaEntry{}, g_arenaCancel{}, g_arenaFight{};

    void closeArena()
    {
        g_arenaOpen = false;
        g_arenaError = false;
        g_holdBlock = true;
    }

    void updateArena()
    {
        if (!arena_title::visible())
        {
            g_arenaEntry = {};
            if (g_arenaOpen)
                closeArena();
            return;
        }
        const auto clicked = [](Rectangle box)
        {
            return IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), box);
        };
        if (!g_arenaOpen)
        {
            if (pressed(kRight) || clicked(g_arenaEntry))
                g_arenaOpen = true;
            return;
        }
        if (pressed(kCircle) || pressed(kLeft) || clicked(g_arenaCancel))
        {
            closeArena();
            return;
        }
        if (pressed(kCross) || clicked(g_arenaFight))
        {
            if (arena_title::prepareSession())
                g_quit = true;
            else
                g_arenaError = true;
        }
    }

    void drawArena(int width, int height)
    {
        if (!arena_title::visible())
            return;
        const int font = std::clamp(height / 34, 14, 36);
        const Color ink{16, 17, 18, 225}, parchment{233, 222, 190, 255}, border{184, 156, 106, 255};
        const auto button = [&](const char *label, Rectangle bounds)
        {
            const bool hover = CheckCollisionPointRec(GetMousePosition(), bounds);
            DrawRectangleRec(bounds, hover ? Color{75, 61, 39, 250} : ink);
            DrawRectangle(bounds.x, bounds.y, bounds.width, 1, border);
            DrawText(label, bounds.x + (bounds.width - MeasureText(label, font)) / 2,
                     bounds.y + (bounds.height - font) / 2, font, parchment);
        };
        if (!g_arenaOpen)
        {
            const char *label = "Arena  >";
            const int buttonWidth = MeasureText(label, font) + 2 * font;
            g_arenaEntry = {float(width - buttonWidth - font), float(height - 3 * font),
                            float(buttonWidth), float(font * 2)};
            button(label, g_arenaEntry);
            return;
        }

        DrawRectangle(0, 0, width, height, Color{0, 0, 0, 140});
        const int panelWidth = std::min(width - 2 * font, 22 * font);
        const int x = (width - panelWidth) / 2, y = (height - 8 * font) / 2;
        DrawRectangle(x, y, panelWidth, 8 * font, ink);
        DrawRectangle(x, y, panelWidth, 2, border);
        DrawText("Arena", x + font, y + font, font, parchment);
        DrawText(g_arenaError ? (portuguese() ? "Falha ao abrir a sessão" : "Unable to start the session")
                              : (portuguese() ? "Gaius • Bacia do Basalto" : "Gaius • Basalt Basin"),
                 x + font, y + 3 * font, font, parchment);
        const int buttonWidth = (panelWidth - 3 * font) / 2;
        g_arenaCancel = {float(x + font), float(y + 5 * font), float(buttonWidth), float(2 * font)};
        g_arenaFight = {float(x + buttonWidth + 2 * font), float(y + 5 * font), float(buttonWidth), float(2 * font)};
        button(portuguese() ? "<  Voltar" : "<  Back", g_arenaCancel);
        button(portuguese() ? "Lutar" : "Fight", g_arenaFight);
    }
#endif

#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    bool pressedChord(Button first, Button second, bool &latched)
    {
        if (!g_down[first] && !g_down[second])
            latched = false;
        if (latched || !g_down[first] || !g_down[second])
            return false;
        latched = true;
        return true;
    }

    void openQuitConfirmation()
    {
        g_quitConfirmYes = false;
        g_quitConfirmRects[0] = g_quitConfirmRects[1] = {};
        g_selectClosePending = false;
        g_lastSelect = -1.0;
        g_quitConfirm = true;
    }

    void updateQuitConfirmation(bool menuShortcut)
    {
        if (pressed(kCircle) || pressed(kTriangle) || IsKeyPressed(KEY_ESCAPE) || menuShortcut)
        {
            g_holdBlock = true;
            g_quitConfirm = false;
            return;
        }

        if (pressed(kLeft) || pressed(kUp))
            g_quitConfirmYes = false;
        if (pressed(kRight) || pressed(kDown))
            g_quitConfirmYes = true;

        bool activate = pressed(kCross);
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        {
            const Vector2 pointer = GetMousePosition();
            for (int choice = 0; choice < 2; ++choice)
                if (CheckCollisionPointRec(pointer, g_quitConfirmRects[choice]))
                {
                    g_quitConfirmYes = choice == 1;
                    activate = true;
                }
        }
        if (activate)
        {
            if (g_quitConfirmYes)
                g_quit = true;
            else
            {
                g_holdBlock = true;
                g_quitConfirm = false;
            }
        }
    }
#endif

    void close()
    {
        g_holdBlock = true; // until the closing button is released
        g_open = false;
        g_help = false;
        g_quitArmed = false;
        g_stateConfirm = false;
        g_lastSelect = -1.0;
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
        g_selectClosePending = false;
#endif
    }

    // ---- Drawing --------------------------------------------------------------

    // Draws `text` wrapped at maxWidth; returns the number of lines (none
    // drawn when `draw` is false).
    int drawWrapped(const char *text, int x, int y, int maxWidth, int size, Color color, int lineGap, bool draw = true)
    {
        std::string line, word;
        int lines = 0;
        auto flush = [&]
        {
            ++lines;
            if (draw)
                DrawText(line.c_str(), x, y, size, color);
            y += size + lineGap;
            line.clear();
        };
        for (const char *p = text;; ++p)
        {
            if (*p == ' ' || *p == '\0')
            {
                const std::string candidate = line.empty() ? word : line + " " + word;
                if (!line.empty() && MeasureText(candidate.c_str(), size) > maxWidth)
                {
                    flush();
                    line = word;
                }
                else
                    line = candidate;
                word.clear();
                if (*p == '\0')
                    break;
            }
            else
                word += *p;
        }
        if (!line.empty())
            flush();
        return lines;
    }

    enum class HintRow { Menu, States, Back };

    bool drawInputHints(HintRow row, int x, int y, int width, int fontSize, Color color)
    {
        using desktop_input::PromptStyle;
        const auto style = desktop_input::prompts().style;
        if (style == PromptStyle::PlayStation)
            return false;
        const bool keyboard = style == PromptStyle::Keyboard;
        struct Hint { const char *button; const char *action; Color badge; };
        const Color neutral{55, 67, 82, 255}, green{29, 111, 60, 255}, yellow{145, 99, 24, 255}, red{151, 47, 56, 255};
        auto draw = [&](std::initializer_list<Hint> hints)
        {
            auto badgeWidth = [&](const Hint &hint, int size)
            {
                if (!hint.button) return size;
                if (!keyboard && hint.button[1] == '\0') return size + 4;
                return MeasureText(hint.button, size) + 8;
            };
            auto hintWidth = [&](const Hint &hint, int size)
            {
                return badgeWidth(hint, size) + (hint.action ? 4 + MeasureText(T(hint.action), size) : 0);
            };
            auto widthAt = [&](int size)
            {
                int required = 0;
                for (const auto &hint : hints)
                    required += hintWidth(hint, size) + size / 2;
                return required - size / 2;
            };
            while (fontSize > 8 && widthAt(fontSize) > width)
                --fontSize;
            for (const auto &hint : hints)
            {
                const int badge = badgeWidth(hint, fontSize);
                const int height = fontSize + 4;
                if (!hint.button)
                {
                    const Color outline{240, 236, 226, 255}, selected{255, 198, 91, 255};
                    DrawRectangleRounded({float(x), float(y), float(badge), float(height)}, 0.65f, 5, outline);
                    DrawRectangleRounded({float(x + 1), float(y + 1), float(badge - 2), float(height - 2)}, 0.65f, 5, hint.badge);
                    DrawRectangleRounded({float(x + 2), float(y + 2), float(badge / 2 - 2), float(height / 2 - 2)}, 0.35f, 4, selected);
                    DrawRectangle(x + 1, y + height / 2, badge - 2, 1, outline);
                    DrawRectangle(x + badge / 2, y + 1, 1, height / 2, outline);
                }
                else if (!keyboard && hint.button[1] == '\0')
                    DrawCircle(x + badge / 2, y + height / 2, height / 2.0f, hint.badge);
                else
                {
                    DrawRectangleRounded({float(x), float(y), float(badge), float(height)}, 0.45f, 5, hint.badge);
                    if (keyboard)
                        DrawRectangle(x + 3, y + height - 2, badge - 6, 1, Color{193, 186, 175, 255});
                }
                if (hint.button)
                    DrawText(hint.button, x + (badge - MeasureText(hint.button, fontSize)) / 2, y + 2, fontSize, WHITE);
                if (hint.action)
                    DrawText(T(hint.action), x + badge + 4, y + 2, fontSize, color);
                x += hintWidth(hint, fontSize) + fontSize / 2;
            }
        };
        const char *activate = row == HintRow::States ? "Confirm" : "Change";
        if (keyboard && row == HintRow::Back)
            draw({{"H", nullptr, neutral}, {"Backspace", "Back", neutral}});
        else if (keyboard)
            draw({{"Q/E", "Tabs", neutral}, {T("Arrows"), "Choose", neutral},
                  {"Enter", nullptr, neutral}, {nullptr, activate, neutral}, {"H", "Help", neutral}, {"F1", "Close", neutral}});
        else if (row == HintRow::Back)
            draw({{"Y", nullptr, yellow}, {"B", "Back", red}});
        else
            draw({{"LB/RB", "Tabs", neutral}, {"D-pad", "Choose", neutral},
                  {"A", activate, green}, {"Y", "Help", yellow}, {"B", "Close", red}});
        return true;
    }

    void drawStates(int boxX, int boxY, int boxW, int boxH, int listY, int size, int small)
    {
        const int pad = size;
        const Color text{225, 228, 230, 255}, dim{150, 156, 162, 255}, accent{232, 196, 120, 255};
        if (g_help)
        {
            DrawText(T("States"), boxX + pad, listY, size, accent);
            const char *help = portuguese()
                ? "Estados retomam a sessão exatamente no ponto salvo e continuam compatíveis após atualizar o app se a edição do jogo for a mesma. F5 salva no espaço rápido; F8 carrega esse espaço diretamente. Use os cinco espaços manuais para manter outros pontos. Carregar pelo menu, substituir e excluir pedem confirmação. O cartão de memória continua separado: se ele mudar, estados anteriores podem deixar de ser compatíveis."
                : "States resume the session at its saved position and remain compatible after app updates with the same game edition. F5 saves the quick slot; F8 loads it directly. Keep other positions in the five manual slots. Menu loads, overwrites and deletions require confirmation. The memory card stays separate: changing it can make an older state incompatible.";
            drawWrapped(help, boxX + pad, listY + size * 2, boxW - 2 * pad, small, text, small / 3);
            if (!drawInputHints(HintRow::Back, boxX + pad, boxY + boxH - size * 3 / 2, boxW - 2 * pad, small, dim))
                DrawText(T("Triangle / O: back"), boxX + pad, boxY + boxH - size * 3 / 2, small, dim);
            return;
        }
        const auto slots = savestates::slots();
        const bool working = savestates::busy();
        const int statusY = boxY + boxH - size * 9 / 2;
        const int rowH = std::max(1, (statusY - size / 2 - listY) / savestates::SlotCount);
        const int labelSize = std::min(small, std::max(10, rowH * 9 / 20));
        const int metaSize = std::max(10, std::min(size / 2, rowH / 3));
        const int infoW = (boxW - 2 * pad) * 43 / 100;
        const int gap = std::max(3, size / 3);
        const int buttonW = (boxW - 2 * pad - infoW - gap * 3) / 3;
        for (int slot = 0; slot < savestates::SlotCount; ++slot)
        {
            const int y = listY + slot * rowH;
            if (g_item / 3 == slot)
                DrawRectangle(boxX + pad / 2, y, boxW - pad, rowH - 1, Color{255, 255, 255, 16});
            const std::string name = slot == 0 ? T("Quick state") : std::string("Slot ") + std::to_string(slot);
            DrawText(name.c_str(), boxX + pad, y + 2, labelSize, g_item / 3 == slot ? text : dim);
            std::string metadata = T("Empty");
            if (slots[slot].exists)
            {
                char bytes[32];
                std::snprintf(bytes, sizeof(bytes), "  %.1f MiB", static_cast<double>(slots[slot].bytes) / (1024.0 * 1024.0));
                metadata = slots[slot].modified + bytes;
            }
            int metadataSize = metaSize;
            while (metadataSize > 8 && MeasureText(metadata.c_str(), metadataSize) > infoW - gap)
                --metadataSize;
            DrawText(metadata.c_str(), boxX + pad, y + labelSize + 3, metadataSize, dim);
            for (int operation = 0; operation < 3; ++operation)
            {
                const int item = slot * 3 + operation;
                const int x = boxX + pad + infoW + gap + operation * (buttonW + gap);
                const bool enabled = !working && (operation == 0 || slots[slot].exists);
                const Rectangle rectangle{float(x), float(y + 2), float(buttonW), float(std::max(1, rowH - 5))};
                g_rowRects.push_back({rectangle, item});
                DrawRectangle(x, y + 2, buttonW, std::max(1, rowH - 5),
                              g_item == item ? Color{232, 196, 120, 45} : Color{255, 255, 255, 9});
                const char *label = T(operation == 0 ? "Save" : operation == 1 ? "Load" : "Delete");
                int font = small;
                while (font > 8 && MeasureText(label, font) > buttonW - gap)
                    --font;
                DrawText(label, x + (buttonW - MeasureText(label, font)) / 2, y + (rowH - font) / 2,
                         font, enabled ? (g_item == item ? accent : text) : Color{91, 96, 104, 255});
            }
        }
        DrawRectangle(boxX + pad, statusY - size / 3, boxW - 2 * pad, 1, Color{70, 80, 90, 255});
        const std::string status = g_stateMessage.empty() ? savestates::status() : g_stateMessage;
        const char *idle = portuguese() ? "F5: salvar rápido   F8: carregar rápido" : "F5: quick save   F8: quick load";
        int statusSize = small;
        const char *message = status.empty() ? idle : status.c_str();
        while (statusSize > 10 && drawWrapped(message, 0, 0, boxW - 2 * pad, statusSize, dim, statusSize / 4, false) *
               (statusSize + statusSize / 4) > size * 3)
            --statusSize;
        drawWrapped(message, boxX + pad, statusY, boxW - 2 * pad, statusSize, working ? accent : dim, statusSize / 4);
        const char *hint = portuguese() ? "Q/E: abas  Setas: espaço/ação  Enter/clique: escolher  H: ajuda  F1: fechar"
                                       : "Q/E: tabs  Arrows: slot/action  Enter/click: select  H: help  F1: close";
        int hintSize = small;
        while (hintSize > 8 && MeasureText(hint, hintSize) > boxW - 2 * pad) --hintSize;
        if (!drawInputHints(HintRow::States, boxX + pad, boxY + boxH - size, boxW - 2 * pad, small, dim))
            DrawText(hint, boxX + pad, boxY + boxH - size, hintSize, dim);

        if (g_stateConfirm)
        {
            DrawRectangle(boxX, boxY, boxW, boxH, Color{0, 0, 0, 205});
            const int width = boxW - 4 * pad, height = std::min(boxH - 2 * pad, size * 9);
            const int x = boxX + 2 * pad, y = boxY + (boxH - height) / 2;
            DrawRectangle(x, y, width, height, Color{20, 24, 30, 255});
            DrawRectangle(x, y, width, 2, accent);
            const int operation = g_stateConfirmItem % 3;
            const char *title = T(operation == 0 ? "Overwrite this state?" : operation == 1 ? "Load this state?" : "Delete this state?");
            drawWrapped(title, x + pad, y + pad, width - 2 * pad, small, accent, small / 4);
            const char *explanation = T(operation == 0 ? "This replaces the selected state with the current game session." :
                                        operation == 1 ? "Loading replaces the current game position and progress. Your memory-card file is preserved." :
                                                         "This removes only the selected state file.");
            drawWrapped(explanation, x + pad, y + size * 5 / 2, width - 2 * pad, small, text, small / 4);
            for (int choice = 0; choice < 2; ++choice)
            {
                const int buttonX = x + pad + choice * (width / 2 - pad / 2);
                const int buttonWidth = width / 2 - pad * 3 / 2;
                const int buttonY = y + height - size * 2;
                g_stateConfirmRects[choice] = Rectangle{float(buttonX), float(buttonY), float(buttonWidth), float(size * 3 / 2)};
                const bool selected = g_stateConfirmYes == (choice == 1);
                DrawRectangle(buttonX, buttonY, buttonWidth, size * 3 / 2,
                              selected ? Color{232, 196, 120, 45} : Color{255, 255, 255, 12});
                const char *label = T(choice == 0 ? "Cancel" : "Confirm");
                DrawText(label, buttonX + (buttonWidth - MeasureText(label, small)) / 2, buttonY + size / 4, small, selected ? accent : text);
            }
        }
    }
}

Settings &settings() { return g_settings; }
void saveSettings() { save(); }

#ifdef PS2X_DESKTOP_VIDEO
void enableWidescreen()
{
    g_widescreenAvailable.store(true, std::memory_order_relaxed);
}
#endif

void load()
{
#ifdef PS2X_DESKTOP_VIDEO
    g_widescreenAvailable.store(false, std::memory_order_relaxed);
#endif
    if (const char *open = std::getenv("PS2X_SETTINGS_OPEN")) // development: open at start on tab N
    {
        g_open = true;
        g_tab = std::clamp(std::atoi(open), 0, kTabCount - 1);
    }
    FILE *f = std::fopen(kSettingsPath, "r");
    if (!f)
        return;
    char key[64];
    float number = 0.0f;
    while (std::fscanf(f, " %63[^=]=%f", key, &number) == 2)
    {
        const int value = static_cast<int>(number);
        if (native_renderer::tuningRestore(key, number))
            continue;
        if (!std::strcmp(key, "exact_alpha")) g_settings.exactAlpha = value != 0;
        else if (!std::strcmp(key, "show_fps")) g_settings.showFps = value != 0;
        else if (!std::strcmp(key, "screen")) g_settings.screenMode = value >= 0 && value < kScreenModeCount ? value : kScreenFit;
        else if (!std::strcmp(key, "fullscreen")) g_settings.fullscreen = value != 0;
#ifdef PS2X_DESKTOP_VIDEO
        else if (!std::strcmp(key, "vsync")) g_settings.vsync = value != 0;
        else if (!std::strcmp(key, "window_resolution"))
            g_settings.windowResolution = std::clamp(value, 0, desktop_video::kWindowResolutionCount - 1);
        else if (!std::strcmp(key, "upscale_fsr")) g_settings.upscaleFsr = value != 0;
        else if (!std::strcmp(key, "frame_generation")) g_settings.frameGeneration = value != 0;
        else if (!std::strcmp(key, "campaign_language")) g_campaignPreference = std::clamp(value, 0, CampaignPreferenceCount - 1);
#endif
        else if (!std::strcmp(key, "volume")) g_settings.volume = std::clamp(value, 0, 10);
        else if (!std::strcmp(key, "language")) g_settings.language = std::clamp(value, 0, 2);
    }
    std::fclose(f);
}

#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
CampaignLanguage chooseCampaignLanguage(bool systemPortuguese)
{
    g_campaignTranslationAvailable = true;
    if (g_campaignPreference == AskForLanguage && !std::getenv("PS2X_HIDDEN_WINDOW"))
    {
        int selected = FollowSystemLanguage;
        while (g_campaignPreference == AskForLanguage)
        {
            if (WindowShouldClose())
                return CampaignLanguage::Cancel;
            ps2pad::pollGamepads();
            readButtons();
            if (pressed(kUp)) selected = selected == FollowSystemLanguage ? PortugueseBrazil : selected - 1;
            if (pressed(kDown)) selected = selected == PortugueseBrazil ? FollowSystemLanguage : selected + 1;
            const bool clicked = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
            const Vector2 mouse = GetMousePosition();
            const int width = GetScreenWidth(), height = GetScreenHeight();
            const int font = std::clamp(std::min(width, height) / 24, 12, 32);
            const int panelWidth = std::clamp(width - 16, 1, font * 24);
            const int left = (width - panelWidth) / 2, top = (height - font * 13) / 2;
            const Color gold{224, 195, 132, 255}, stone{33, 32, 26, 255};
            auto centered = [&](const char *text, int y, int size, Color color) {
                DrawText(text, (width - MeasureText(text, size)) / 2, y, size, color);
            };

            BeginDrawing();
            ClearBackground(Color{15, 16, 13, 255});
            centered(T("Game language"), top, font * 3 / 2, gold);
            for (int i = FollowSystemLanguage; i <= PortugueseBrazil; ++i)
            {
                const int y = top + font * (i * 2 + 1);
                const Rectangle row{float(left), float(y), float(panelWidth), float(font * 3 / 2)};
                if (clicked && CheckCollisionPointRec(mouse, row))
                {
                    selected = i;
                    g_campaignPreference = selected;
                }
                DrawRectangleRec(row, selected == i ? gold : stone);
                centered(T(kCampaignLanguages[i]), y + font / 4, font, selected == i ? stone : RAYWHITE);
            }
            centered(T("Arrows / Enter"), top + font * 9, font * 3 / 4, RAYWHITE);
            EndDrawing();
            if (pressed(kCross))
                g_campaignPreference = selected;
        }
        g_holdBlock = anyDown();
        save();
    }
    const bool translated = g_campaignPreference == PortugueseBrazil ||
                            (g_campaignPreference == FollowSystemLanguage && systemPortuguese);
    return translated ? CampaignLanguage::PortugueseBrazil : CampaignLanguage::Original;
}
#endif

bool isOpen()
{
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    if (g_quitConfirm)
        return true;
#endif
    return g_open;
}
bool quitRequested() { return g_quit; }
bool inputBlocked()
{
#if defined(PS2X_DESKTOP_VIDEO) && defined(__linux__) && !defined(__ANDROID__)
    if (g_arenaOpen)
        return true;
#endif
    return isOpen() || g_holdBlock;
}

void update()
{
    ps2pad::pollGamepads();
    readButtons();
    if (g_holdBlock && !anyDown()
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
        && !IsKeyDown(KEY_ESCAPE) && !IsMouseButtonDown(MOUSE_BUTTON_LEFT)
#endif
    )
        g_holdBlock = false;

    bool menuShortcut = IsKeyPressed(KEY_F1);
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    menuShortcut |= pressedChord(kSelect, kStart, g_menuChord);
    const bool quitShortcut = pressedChord(kL3, kR3, g_quitChord) || IsKeyPressed(KEY_F3);
    if (g_quitConfirm)
    {
        updateQuitConfirmation(menuShortcut);
        return;
    }
    if (quitShortcut)
    {
        openQuitConfirmation();
        return;
    }
#endif

    if (IsKeyPressed(KEY_F5)) savestates::request(savestates::Action::Save);
    if (IsKeyPressed(KEY_F8)) savestates::request(savestates::Action::Load);

    if (!g_open)
    {
        bool open = menuShortcut;
        bool selectPressed = pressed(kSelect);
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
        selectPressed &= !g_menuChord;
#endif
        if (selectPressed)
        {
            const double now = GetTime();
            open |= g_lastSelect >= 0.0 && now - g_lastSelect < kDoubleTapSeconds;
            g_lastSelect = open ? -1.0 : now;
        }
        if (open)
        {
#if defined(PS2X_DESKTOP_VIDEO) && defined(__linux__) && !defined(__ANDROID__)
            if (g_arenaOpen)
                closeArena();
#endif
            g_lastSelect = -1.0;
            g_open = true;
            g_help = false;
            g_item = std::min(g_item, std::max(itemCount(g_tab) - 1, 0));
        }
#if defined(PS2X_DESKTOP_VIDEO) && defined(__linux__) && !defined(__ANDROID__)
        else if (!g_holdBlock)
            updateArena();
#endif
        return;
    }

#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    // Keep a single Select press available to the Select+Start chord until release.
    if (pressed(kSelect) && !g_menuChord)
        g_selectClosePending = true;
    const bool selectClose = g_selectClosePending && !g_down[kSelect];
#else
    const bool selectClose = pressed(kSelect);
#endif
    if (menuShortcut || selectClose)
    {
        close();
        return;
    }
    if (g_stateConfirm)
    {
        if (pressed(kCircle) || pressed(kTriangle))
        {
            g_stateConfirm = false;
            return;
        }
        bool activate = pressed(kCross);
        if (pressed(kLeft) || pressed(kRight) || pressed(kUp) || pressed(kDown))
            g_stateConfirmYes = !g_stateConfirmYes;
#ifdef PS2X_DESKTOP_VIDEO
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        {
            const Vector2 pointer = GetMousePosition();
            for (int choice = 0; choice < 2; ++choice)
                if (CheckCollisionPointRec(pointer, g_stateConfirmRects[choice]))
                {
                    g_stateConfirmYes = choice == 1;
                    activate = true;
                }
        }
#endif
        if (activate)
        {
            g_stateConfirm = false;
            if (g_stateConfirmYes)
                stateAction(g_stateConfirmItem, true);
        }
        return;
    }
    if (g_help)
    {
        if (pressed(kTriangle) || pressed(kCircle))
            g_help = false;
        return;
    }
    if (pressed(kCircle))
    {
        close();
        return;
    }
    bool mouseActivate = false;
#ifdef PS2X_DESKTOP_VIDEO
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        const Vector2 pointer = GetMousePosition();
        for (int i = 0; i < kTabCount; ++i) {
            if (CheckCollisionPointRec(pointer, g_tabRects[i])) {
                g_tab = i; g_item = 0; g_quitArmed = false;
                return;
            }
        }
        for (const auto &row : g_rowRects) {
            if (CheckCollisionPointRec(pointer, row.first)) {
                if (g_item != row.second) g_quitArmed = false;
                g_item = row.second;
                mouseActivate = true;
                break;
            }
        }
    }
#endif
    const Tab &tab = kTabs[g_tab];
    if (pressed(kL1) || pressed(kR1))
    {
        g_tab = (g_tab + (pressed(kR1) ? 1 : kTabCount - 1)) % kTabCount;
        g_item = 0;
        g_quitArmed = false;
        return;
    }
    const int count = itemCount(g_tab);
    if (count == 0)
        return;
    if (g_tab == kStatesTab)
    {
        if (pressed(kUp) || pressed(kDown))
        {
            const int slot = (g_item / 3 + (pressed(kDown) ? 1 : savestates::SlotCount - 1)) % savestates::SlotCount;
            g_item = slot * 3 + g_item % 3;
        }
        if (pressed(kLeft) || pressed(kRight))
            g_item = (g_item / 3) * 3 + (g_item % 3 + (pressed(kRight) ? 1 : 2)) % 3;
        if (mouseActivate || pressed(kCross))
            stateAction(g_item);
        if (pressed(kTriangle))
            g_help = true;
        return;
    }
    if (pressed(kUp) || pressed(kDown))
    {
        g_item = (g_item + (pressed(kDown) ? 1 : count - 1)) % count;
        g_quitArmed = false;
    }
    if (isTuningTab(g_tab))
    {
        g_tabNow = g_tab;
        const int dir = (mouseActivate || pressed(kCross) || pressed(kRight)) ? 1 : (pressed(kLeft) ? -1 : 0);
        if (dir != 0)
        {
            const int k = tuningIndex(g_item);
            if (!canChangeTuning(k))
                return;
            if (k < 0)
#if defined(__ANDROID__)
                native_renderer::updateTuning([](native_renderer::Tuning &tuning) {
                    tuning = native_renderer::defaultTuning();
                });
#else
                native_renderer::tuning() = native_renderer::defaultTuning();
#endif
            else
                native_renderer::tuningStep(native_renderer::tuningItems()[k], dir);
            save();
        }
        if (pressed(kTriangle))
            g_help = true;
        return;
    }
    const ItemId id = tab.items[g_item].id;
    if (mouseActivate || pressed(kCross) || pressed(kRight))
        change(id, +1);
    else if (pressed(kLeft) && id != kQuit)
        change(id, -1);
    if (pressed(kTriangle))
        g_help = true;
}

namespace
{
    void drawFittedRowText(const char *value, int x, int y, int room, int size, Color color)
    {
        int font = size;
        while (font > 10 && MeasureText(value, font) > room) --font;
        std::string clipped = value;
        if (MeasureText(value, font) > room)
        {
            while (!clipped.empty() && MeasureText((clipped + "...").c_str(), font) > room)
            {
                size_t end = clipped.size() - 1;
                while (end > 0 && (static_cast<unsigned char>(clipped[end]) & 0xc0) == 0x80) --end;
                clipped.resize(end);
            }
            if (MeasureText("...", font) > room) return;
            clipped += "...";
        }
        DrawText(clipped.c_str(), x, y + (size - font) / 2, font, color);
    }
}

#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
namespace
{
    void drawQuitConfirmation(int screenWidth, int screenHeight)
    {
        const int size = std::clamp(std::min(screenWidth / 22, screenHeight / 16), 10, 32);
        const int width = std::min(screenWidth - size, size * 19), height = size * 8;
        const int x = (screenWidth - width) / 2, y = (screenHeight - height) / 2;
        const int small = std::max(9, size * 4 / 5);
        const Color accent{232, 196, 120, 255}, text{225, 228, 230, 255};

        DrawRectangle(0, 0, screenWidth, screenHeight, Color{0, 0, 0, 150});
        DrawRectangle(x, y, width, height, Color{20, 24, 30, 255});
        DrawRectangle(x, y, width, 2, accent);
        DrawText(T("Quit game?"), x + size, y + size, size, accent);
        drawWrapped(T("Closes the game. Unsaved progress is lost."), x + size, y + size * 5 / 2,
                    width - size * 2, small, text, small / 4);
        const int buttonWidth = (width - size * 5 / 2) / 2;
        const int buttonHeight = size * 3 / 2;
        const int buttonY = y + height - size - buttonHeight;
        for (int choice = 0; choice < 2; ++choice)
        {
            const int buttonX = x + size + choice * (buttonWidth + size / 2);
            g_quitConfirmRects[choice] = {float(buttonX), float(buttonY), float(buttonWidth), float(buttonHeight)};
            const bool selected = g_quitConfirmYes == (choice == 1);
            DrawRectangleRec(g_quitConfirmRects[choice], selected ? Color{232, 196, 120, 45} : Color{255, 255, 255, 12});
            const char *label = T(choice == 0 ? "Cancel" : "Quit game");
            DrawText(label, buttonX + (buttonWidth - MeasureText(label, small)) / 2,
                     buttonY + (buttonHeight - small) / 2, small, selected ? accent : text);
        }
    }
}
#endif

void draw(int screenWidth, int screenHeight)
{
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    if (g_quitConfirm)
    {
        drawQuitConfirmation(screenWidth, screenHeight);
        return;
    }
#endif
    if (!g_open)
    {
#if defined(PS2X_DESKTOP_VIDEO) && defined(__linux__) && !defined(__ANDROID__)
        drawArena(screenWidth, screenHeight);
#endif
        return;
    }
    const int size = std::max(10, screenHeight / 27 / 2 * 2); // ~20 px on the Vita
    const int small = std::max(10, size * 4 / 5);
    const int pad = size;
    const int boxW = std::min(screenWidth - 2 * pad, size * 34);
    const int boxH = std::min(screenHeight - 2 * pad, size * 20);
    const int boxX = (screenWidth - boxW) / 2, boxY = (screenHeight - boxH) / 2;
    const Color panel{12, 14, 18, 230}, line{70, 80, 90, 255}, text{225, 228, 230, 255}, dim{150, 156, 162, 255},
        accent{232, 196, 120, 255}, highlight{255, 255, 255, 28};

    DrawRectangle(0, 0, screenWidth, screenHeight, Color{0, 0, 0, 110});
    DrawRectangle(boxX, boxY, boxW, boxH, panel);
    DrawRectangle(boxX, boxY, boxW, 2, accent);
    DrawText(T("SETTINGS"), boxX + pad, boxY + pad * 2 / 3, size, accent);

    g_rowRects.clear();
    // Tabs (smaller when they do not fit the box)
    int tabX = boxX + pad;
    int tabY = boxY + pad * 2;
    int tabSize = size, tabGap = size * 3 / 2;
    {
        int total = 0;
        for (int i = 0; i < kTabCount; ++i)
            total += MeasureText(T(kTabs[i].label), size) + tabGap;
        if (total > boxW - 2 * pad)
        {
            tabGap = size;
            total = 0;
            for (int i = 0; i < kTabCount; ++i)
                total += MeasureText(T(kTabs[i].label), size) + tabGap;
            if (total > boxW - 2 * pad)
                tabSize = small;
        }
    }
    for (int i = 0; i < kTabCount; ++i)
    {
        const char *label = T(kTabs[i].label);
        const int w = MeasureText(label, tabSize);
        // The additional States tab must not push controls outside the menu
        // at smaller window sizes or with longer Portuguese labels.
        if (tabX > boxX + pad && tabX + w + size / 3 > boxX + boxW - pad)
        {
            tabX = boxX + pad;
            tabY += size * 7 / 4;
        }
        g_tabRects[i] = Rectangle{float(tabX - size/3), float(tabY - size/4), float(w + size*2/3), float(size*3/2)};
        if (i == g_tab)
            DrawRectangle(tabX - size / 3, tabY + size + size / 4, w + size * 2 / 3, 2, accent);
        DrawText(label, tabX, tabY, tabSize, i == g_tab ? text : dim);
        tabX += w + tabGap;
    }
    DrawRectangle(boxX + pad, tabY + size * 3 / 2 + 2, boxW - 2 * pad, 1, line);

    const Tab &tab = kTabs[g_tab];
    const int listY = tabY + size * 2 + size / 2;
    const int helpY = boxY + boxH - size * 5;
    const bool renderer = isTuningTab(g_tab);
    g_tabNow = g_tab;
    if (g_tab == kStatesTab)
    {
        drawStates(boxX, boxY, boxW, boxH, listY, size, small);
        return;
    }
    if (g_help && itemCount(g_tab) > 0)
    {
        DrawText(renderer ? rendererLabel(g_item) : T(tab.items[g_item].label), boxX + pad, listY, size, accent);
        drawWrapped(renderer ? rendererHelp(g_item) : itemHelp(tab.items[g_item]), boxX + pad, listY + size * 2, boxW - 2 * pad, small, text, small / 2);
        if (!drawInputHints(HintRow::Back, boxX + pad, boxY + boxH - size * 3 / 2, boxW - 2 * pad, small, dim))
            DrawText(T("Triangle / O: back"), boxX + pad, boxY + boxH - size * 3 / 2, small, dim);
        return;
    }
    if (itemCount(g_tab) == 0)
    {
        int y = listY;
        for (const char *l : {"Shadow of the Colossus, recompiled to run natively.", "celosia - port by HenryKun55", "",
                              "Shadow of the Colossus (c) Sony Interactive Entertainment.",
                              "Built on PS2Recomp. Thanks to the sotc-pc project."})
        {
            DrawText(T(l), boxX + pad, y, small, *l ? text : dim);
            y += small * 3 / 2;
        }
    }
    else
    {
        // Scrolls when the list is longer than the box (the Renderer tab).
        const int count = itemCount(g_tab);
        const int rows = std::max(1, (helpY - size - listY) / (size * 3 / 2));
        const int first = std::clamp(g_item - rows + 1, 0, std::max(0, count - rows));
        for (int i = first; i < count && i < first + rows; ++i)
        {
            const int y = listY + (i - first) * size * 3 / 2;
            g_rowRects.push_back({Rectangle{float(boxX + pad/2), float(y - size/4), float(boxW - pad), float(size*3/2)}, i});
            if (i == g_item)
                DrawRectangle(boxX + pad / 2, y - size / 4, boxW - pad, size * 3 / 2, highlight);
            const int valueX = boxX + boxW * 11 / 20;
            const bool enabled = !renderer || canChangeTuning(tuningIndex(i));
            drawFittedRowText(renderer ? rendererLabel(i) : T(tab.items[i].label), boxX + pad, y,
                              valueX - boxX - pad - size / 2, size, i == g_item && enabled ? text : dim);
            const std::string value = renderer ? rendererValue(i, enabled) : valueText(tab.items[i].id);
            drawFittedRowText(value.c_str(), valueX, y, boxX + boxW - pad - small - valueX,
                              size, i == g_item && enabled ? accent : dim);
        }
        if (first > 0)
            DrawText("^", boxX + boxW - pad, listY, small, dim);
        if (first + rows < count)
            DrawText("v", boxX + boxW - pad, listY + (rows - 1) * size * 3 / 2, small, dim);
        DrawRectangle(boxX + pad, helpY - size / 2, boxW - 2 * pad, 1, line);
        // The help in the space above the controls line, smaller when long.
        const char *help = renderer ? rendererHelp(g_item) : itemHelp(tab.items[g_item]);
        const int helpRoom = boxY + boxH - size * 3 / 2 - helpY;
        int helpSize = small;
        while (helpSize > 10 && drawWrapped(help, 0, 0, boxW - 2 * pad, helpSize, dim, helpSize / 3, false) * (helpSize + helpSize / 3) > helpRoom)
            helpSize -= 2;
        drawWrapped(help, boxX + pad, helpY, boxW - 2 * pad, helpSize, dim, helpSize / 3);
    }
    if (drawInputHints(HintRow::Menu, boxX + pad, boxY + boxH - size * 3 / 2, boxW - 2 * pad, small, dim))
        return;
#ifdef PS2X_DESKTOP_VIDEO
    const char *hint = portuguese() ? "Q/E: abas  Setas: item  Enter/clique: mudar  H: ajuda  F1: fechar"
                                   : "Q/E: tabs  Arrows: item  Enter/click: change  H: help  F1: close";
    DrawText(hint, boxX + pad, boxY + boxH - size * 3 / 2, small, dim);
#else
    DrawText(T("L/R: tab   D-pad: choose   X: change   Triangle: help   O: close"), boxX + pad, boxY + boxH - size * 3 / 2, small, dim);
#endif
}
}
