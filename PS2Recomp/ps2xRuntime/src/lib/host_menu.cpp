#include "runtime/host_menu.h"
#include "host_gamepad.h"
#include "host_status.h"
#include "native/native_backend.h"
#include "host_ui.h"
#include "runtime/desktop_input.h"
#include "runtime/desktop_video.h"
#include "runtime/native_tuning.h"
#include "runtime/ps2_pad.h"
#include "runtime/state_manager.h"
#ifdef PS2X_DESKTOP_VIDEO
#include "runtime/coop.h"
#endif
#ifdef PS2X_DESKTOP_VIDEO
#include "runtime/native_renderer.h"
#endif

#include "raylib.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#if defined(PLATFORM_VITA)
#include <psp2/apputil.h>
#include <psp2/system_param.h>
#endif

namespace desktop_input
{
    // Declared here because the header is an input of the compiled game code,
    // and changing it would make every player recompile.
    PromptStyle menuPromptStyle();
}

namespace hostmenu
{
namespace
{
    Settings g_settings;
    std::atomic<bool> g_open{false};
    bool g_help = false;
    bool g_quit = false;
    bool g_quitArmed = false; // "Quit game" needs a second Cross
    bool g_leaveArmed = false; // so does leaving a multiplayer session
    std::atomic<bool> g_holdBlock{false}; // a button pressed in the menu is still held
    enum TabId { kQualityTab, kEffectsTab, kDisplayTab, kStatesTab, kSystemTab, kDebugTab, kTabCount };
    int g_tab = 0, g_item = 0;
    int g_firstRow = 0;        // scrolling
    bool g_revealItem = true;  // scroll to g_item: the keys moved it, not the mouse
    int g_dragItem = -1;       // the slider the mouse holds
    Vector2 g_pointer{-1.0f, -1.0f};
    enum FpsPosition { kFpsTopLeft, kFpsTopRight, kFpsBottomLeft, kFpsBottomCentre, kFpsBottomRight, kFpsPositionCount };
    int g_fpsPosition = kFpsTopLeft;
#ifdef PS2X_DESKTOP_VIDEO
    std::atomic<int> g_generationFactor{2}; // while Settings::frameGeneration is on
#endif

    // What the last draw put on screen, for the mouse.
    struct RowRect
    {
        Rectangle area;
        int item;
        Rectangle previous{}, track{}; // a choice's left arrow, a slider's line
        std::vector<Rectangle> choices{}; // the preset's buttons
    };
    Rectangle g_tabRects[kTabCount]{};
    Rectangle g_resumeRect{}, g_quitRect{};
    std::vector<RowRect> g_rowRects;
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
            {"Game options", "Opções do jogo"},
            {"Graphics quality", "Qualidade gráfica"},
            {"Graphics effects", "Efeitos gráficos"},
            {"Display and sound", "Tela e som"},
            {"Save states", "Estados salvos"},
            {"System", "Sistema"},
            {"Display", "Tela"},
            {"Frame counter", "Contador de FPS"},
            {"Sound", "Som"},
            {"About", "Sobre"},
            {"Resume", "Continuar"},
            {"Custom", "Personalizado"},
            {"Reset this page", "Restaurar esta página"},
            {"Puts the settings of this page back to their defaults.", "Volta os ajustes desta página aos valores padrão."},
            {"FPS position", "Posição do FPS"},
            {"Where the frame counter is shown.", "Onde o contador de quadros aparece."},
            {"Top left", "Superior esquerda"},
            {"Top right", "Superior direita"},
            {"Bottom left", "Inferior esquerda"},
            {"Bottom centre", "Inferior centro"},
            {"Bottom right", "Inferior direita"},
            {"Click", "Clique"},
            {"Quick state", "Estado rápido"},
            {"Empty", "Vazio"},
            {"Save", "Salvar"},
            {"Load", "Carregar"},
            {"Delete", "Excluir"},
            {"Cancel", "Cancelar"},
            {"Confirm", "Confirmar"},
            {"Quit game?", "Sair do jogo?"},
            {"Quit game", "Sair do jogo"},
            {"Multiplayer", "Multijogador"},
            {"The LAN session. Host or join from Multiplayer in the game's title menu; confirm twice here to leave.",
             "A sessão na rede local. Hospede ou entre pelo Multiplayer no menu do título do jogo; confirme duas vezes aqui para sair."},
            {"Confirm again to leave", "Confirme de novo para sair"},
            {"Hosting", "Hospedando"},
            {"Joined", "Conectado a"},
            {"Connecting", "Conectando"},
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
            {"Debug", "Depuração"},
            {"Exact transparency", "Transparências precisas"},
            {"Show FPS", "Mostrar FPS"},
            {"Screen mode", "Modo de tela"},
            {"Fullscreen", "Tela cheia"},
            {"Window resolution", "Resolução da janela"},
            {"VSync", "Sincronização vertical"},
            {"Upscaling (FSR)", "Upscaling (FSR)"},
            {"Frame generation", "Geração de quadros"},
            {"Disabled", "Desabilitado"},
            {"Multiplies the frames shown: with 2x, 60 FPS become 120 and 50 become 100. With VSync the total stops at the monitor's refresh rate. Adds some input delay.",
             "Multiplica os quadros exibidos: em 2x, 60 FPS viram 120 e 50 viram 100. Com a sincronização vertical, o total vai até a taxa do monitor. Aumenta um pouco o atraso dos comandos."},
            {"Requires native renderer", "Requer renderizador nativo"},
            {"Not available with Vulkan yet. With this on, the next start of the game uses OpenGL.",
             "Ainda não funciona com Vulkan. Com esta opção ligada, o jogo usa OpenGL na próxima vez que abrir."},
            {"Change the PAL renderer in the launcher", "Altere o renderizador PAL no launcher"},
            {"Shows game frames and the video frame rate, including any generated frames.",
             "Mostra a taxa de quadros do jogo e a taxa de vídeo, incluindo quadros gerados."},
            {"Uses the current monitor's resolution in fullscreen. F11 also toggles this.",
             "Usa a resolução do monitor atual em tela cheia. F11 também alterna o modo."},
            {"Selects the game window size. Automatic lets you resize it freely. Fullscreen uses the monitor resolution.",
             "Escolhe o tamanho da janela do jogo. Automático permite redimensionar. A tela cheia usa a resolução do monitor."},
            {"Uses AMD FSR 1 to upscale the game picture when it is smaller than the display area. "
             "Lower the resolution in Graphics quality to reduce rendering load. Sharp mode uses whole-pixel scaling.",
             "Usa AMD FSR 1 para ampliar a imagem do jogo quando ela é menor que a área de exibição. "
             "Reduza a resolução em Qualidade gráfica para aliviar a renderização. O modo Nítido usa escala inteira."},
            {"Synchronizes frame presentation with the monitor to reduce tearing.",
             "Sincroniza a apresentação dos quadros com o monitor para reduzir cortes na imagem."},
            {"Volume", "Volume"},
            {"Menu language", "Idioma do menu"},
            {"Game language", "Idioma do jogo"},
            {"Choose on startup", "Escolher ao iniciar"},
            {"The change applies the next time you start the game.", "A mudança vale na próxima vez que você iniciar o jogo."},
            {"Arrows / Enter", "Setas / Enter"},
            {"On", "Ligado"},
            {"Off", "Desligado"},
            {"Fit (4:3)", "Ajustar (4:3)"},
            {"Stretch", "Esticar"},
            {"Sharp (whole scale)", "Nítido (escala inteira)"},
            {"Adaptive widescreen", "Tela larga adaptável"},
            {"Widescreen unavailable (showing 4:3)", "Tela larga indisponível (imagem em 4:3)"},
            {"Choose 4:3, stretch, or whole-pixel scaling. Adaptive widescreen is unavailable in this game.",
             "Escolha 4:3, tela esticada ou escala inteira. Tela larga adaptável está indisponível neste jogo."},
            {"Automatic", "Automático"},
            {"Confirm again to quit", "Confirme de novo para sair"},
            {"Page", "Página"},
            {"D-pad", "Direcional"},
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
            {"Fit keeps the original 4:3 view. Widescreen adapts the camera to the display aspect. "
             "Stretch fills the screen. Sharp uses the largest whole multiple of the original size.",
             "Ajustar mantém a visão original em 4:3. Tela larga adapta a câmera à proporção da tela. "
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
        kFpsPosition,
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
        kMultiplayer,
#endif
    };

    struct Item
    {
        ItemId id;
        const char *label;
        const char *help;
    };

    const Item kItems[] = {
        {kExactAlpha, "Exact transparency",
         "Draws the effects that use the alpha test exactly like the PS2 (clouds, mist, shadows). "
         "Turning it off gains a few frames per second; some mist and edges look harder."},
#ifdef PS2X_DESKTOP_VIDEO
        {kShowFps, "Show FPS", "Shows game frames and the video frame rate, including any generated frames."},
#else
        {kShowFps, "Show FPS", "Shows the game's frame rate in the corner of the screen."},
#endif
        {kFpsPosition, "FPS position", "Where the frame counter is shown."},
        {kScreen, "Screen mode",
         "Fit keeps the original 4:3 view. Widescreen adapts the camera to the display aspect. "
         "Stretch fills the screen. Sharp uses the largest whole multiple of the original size."},
#ifdef PS2X_DESKTOP_VIDEO
        {kVSync, "VSync", "Synchronizes frame presentation with the monitor to reduce tearing."},
        {kFullscreen, "Fullscreen", "Uses the current monitor's resolution in fullscreen. F11 also toggles this."},
        {kWindowResolution, "Window resolution",
         "Selects the game window size. Automatic lets you resize it freely. Fullscreen uses the monitor resolution."},
        {kUpscaleFsr, "Upscaling (FSR)",
         "Uses AMD FSR 1 to upscale the game picture when it is smaller than the display area. "
         "Lower the resolution in Graphics quality to reduce rendering load. Sharp mode uses whole-pixel scaling."},
        {kFrameGeneration, "Frame generation",
         "Multiplies the frames shown: with 2x, 60 FPS become 120 and 50 become 100. With VSync the total stops at the monitor's refresh rate. Adds some input delay."},
        {kMultiplayer, "Multiplayer",
         "The LAN session. Host or join from Multiplayer in the game's title menu; confirm twice here to leave."},
        {kCampaignLanguage, "Game language", "The change applies the next time you start the game."},
#endif
        {kVolume, "Volume", "Volume of the game's sound and music."},
        {kLanguage, "Menu language", "Language of this menu. Automatic follows the system language."},
        {kQuit, "Quit game", "Closes the game. Unsaved progress is lost."},
    };
    const Item &itemOf(int id)
    {
        return *std::find_if(std::begin(kItems), std::end(kItems), [id](const Item &item) { return item.id == id; });
    }

    // The graphics adjustments come from native_renderer::tuningItems(), the
    // list of the F10 panel. Its texts are for development; the player reads
    // these, with the names the Android menu uses.
    struct TuningText
    {
        const char *key;
        const char *label, *labelPt;
        const char *help, *helpPt;
    };
    const TuningText kTuningTexts[] = {
#ifdef PS2X_DESKTOP_VIDEO
        {"quality_preset", "Preset", "Predefinição",
         "Sets the whole page at once. Low suits weak or integrated GPUs, Original is the PS2's picture and Ultra asks for a strong GPU.",
         "Ajusta a página inteira de uma vez. Baixo é para GPUs fracas ou integradas, Original é a imagem do PS2 e Ultra pede uma GPU forte."},
        {"render_scale", "Resolution", "Resolução",
         "Size of the picture the game draws. It is the setting that weighs most on the GPU: lower it first if the game is slow.",
         "Tamanho da imagem que o jogo desenha. É o ajuste que mais pesa na GPU: se o jogo estiver lento, reduza este primeiro."},
        {"texture_filter", "Texture filtering", "Filtro de texturas",
         "Anisotropic keeps the ground and walls sharp in the distance. Costs little on most GPUs.",
         "O anisotrópico mantém o chão e as paredes nítidos ao longe. Custa pouco na maioria das GPUs."},
        {"model_detail", "Model detail (LOD)", "Detalhe dos modelos (LOD)",
         "Shows more detailed models at a distance. Game's choice is the PS2's behaviour.",
         "Mostra modelos mais detalhados à distância. Escolha do jogo é como no PS2."},
        {"water_detail", "Water detail", "Detalhe da água",
         "Sharpness of the reflections and of what is seen through the water.",
         "Nitidez dos reflexos e do que se vê através da água."},
        {"bloom_rounds", "Bloom blur passes", "Passes do borrão do bloom",
         "More passes make the glow wider and softer.", "Mais passes deixam o brilho mais largo e suave."},
        {"bloom_spread", "Bloom spread", "Espalhamento do bloom",
         "How much each pass after the first widens the glow.", "Quanto cada passe depois do primeiro alarga o brilho."},
#endif
        {"fxaa", "Anti-aliasing (FXAA)", "Suavização de bordas (FXAA)",
         "Softens jagged edges in the final picture.", "Suaviza o serrilhado das bordas na imagem final."},
        {"bloom", "Bloom", "Bloom", "The glow around bright light and sky.", "O brilho em volta da luz forte e do céu."},
        {"bloom_strength", "Bloom intensity", "Intensidade do bloom",
         "Multiplies the game's own strength, which changes with the scene. 1 is the PS2's.",
         "Multiplica a força do próprio jogo, que muda conforme a cena. 1 é a do PS2."},
        {"vertex_fog", "Distance fog", "Névoa à distância", "Fades what is far into the colour of the air.", "Apaga o que está longe na cor do ar."},
        {"fog_amount", "Fog intensity", "Intensidade da névoa", "Multiplies the game's fog. 1 is the PS2's.", "Multiplica a névoa do jogo. 1 é a do PS2."},
        {"smooth_fog", "Smooth fog", "Névoa suave",
         "Works the fog out for each pixel, without creases on large walls and ceilings.",
         "Calcula a névoa em cada pixel, sem vincos em paredes e tetos grandes."},
        {"glow", "Glow", "Brilho", "The glowing layer of the cutscenes.", "A camada brilhante das cenas."},
        {"feedback", "Motion trails", "Rastro de movimento",
         "The last frame laid over the new one, as in the eagle's flight and the title screen.",
         "O quadro anterior por cima do novo, como no voo da águia e na tela-título."},
        {"cap30", "Limit to 30 FPS", "Limitar a 30 FPS",
         "Steady 30 FPS instead of a mix of 30 and 60, or of 20 and 30.",
         "30 FPS estáveis em vez de uma mistura de 30 e 60, ou de 20 e 30."},
    };

    struct Row
    {
        enum Kind { Setting, Tuning, Reset } kind;
        int id = 0;                    // ItemId, or the index in tuningItems()
        const char *heading = nullptr; // a title above the row
        bool child = false;            // depends on the switch above it
    };

    struct Tab
    {
        const char *label;
        ui::Icon icon;
    };
    const Tab kTabs[kTabCount] = {
        {"Graphics quality", ui::Icon::Quality}, {"Graphics effects", ui::Icon::Effects}, {"Display and sound", ui::Icon::Display},
        {"Save states", ui::Icon::States}, {"System", ui::Icon::System}, {"Debug", ui::Icon::Debug},
    };

    bool isTuningTab(int tab) { return tab == kQualityTab || tab == kEffectsTab || tab == kDebugTab; }

    std::vector<Row> rowsOf(int tab)
    {
        std::vector<Row> rows;
        const auto &tuning = native_renderer::tuningItems();
        const auto isCap30 = [](const native_renderer::TuningItem &item) { return item.toggle == &native_renderer::Tuning::frameCap30; };
        if (isTuningTab(tab))
        {
            for (int i = 0; i < static_cast<int>(tuning.size()); ++i)
            {
                const auto &item = tuning[i];
                const int home = item.debug ? kDebugTab : (item.quality ? kQualityTab : kEffectsTab);
                // What this renderer ignores is only of interest in Debug.
                if (home != tab || isCap30(item) || (tab != kDebugTab && !native_renderer::tuningApplies(item)))
                    continue;
                using native_renderer::Tuning;
                rows.push_back({Row::Tuning, i, nullptr,
                                item.number == &Tuning::bloomStrength || item.number == &Tuning::bloomRounds || item.number == &Tuning::bloomSpread ||
                                    item.number == &Tuning::vertexFogAmount || item.toggle == &Tuning::smoothFog});
            }
            if (tab == kEffectsTab)
                rows.push_back({Row::Setting, kExactAlpha});
            rows.push_back({Row::Reset});
        }
        else if (tab == kDisplayTab)
        {
            rows.push_back({Row::Setting, kScreen, "Display"});
#ifdef PS2X_DESKTOP_VIDEO
            for (const ItemId id : {kFullscreen, kWindowResolution, kVSync, kUpscaleFsr, kFrameGeneration})
                rows.push_back({Row::Setting, id});
#endif
            for (int i = 0; i < static_cast<int>(tuning.size()); ++i)
                if (isCap30(tuning[i]))
                    rows.push_back({Row::Tuning, i});
            rows.push_back({Row::Setting, kShowFps, "Frame counter"});
            rows.push_back({Row::Setting, kFpsPosition, nullptr, true});
            rows.push_back({Row::Setting, kVolume, "Sound"});
        }
        else if (tab == kSystemTab)
        {
#ifdef PS2X_DESKTOP_VIDEO
            rows.push_back({Row::Setting, kMultiplayer});
            if (g_campaignTranslationAvailable)
                rows.push_back({Row::Setting, kCampaignLanguage});
#endif
            rows.push_back({Row::Setting, kLanguage});
            rows.push_back({Row::Setting, kQuit});
        }
        return rows;
    }

    int itemCount(int tab)
    {
        return tab == kStatesTab ? savestates::SlotCount * 3 : static_cast<int>(rowsOf(tab).size());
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

    const TuningText *textOf(const native_renderer::TuningItem &item)
    {
        const auto *found = std::find_if(std::begin(kTuningTexts), std::end(kTuningTexts),
                                         [&](const TuningText &text) { return std::strcmp(text.key, item.key) == 0; });
        return found == std::end(kTuningTexts) ? nullptr : found;
    }

    // The switch a row depends on is on.
    bool parentOn(const Row &row)
    {
        if (!row.child)
            return true;
        if (row.kind == Row::Setting)
            return g_settings.showFps;
        const auto &item = native_renderer::tuningItems()[row.id];
        const auto &tuning = native_renderer::tuning();
        using native_renderer::Tuning;
        return item.number == &Tuning::vertexFogAmount || item.toggle == &Tuning::smoothFog ? tuning.vertexFog : tuning.bloom;
    }

    bool available(const Row &row)
    {
        if (row.kind == Row::Tuning)
            return canChangeTuning(row.id);
        if (row.kind == Row::Reset)
            return canChangeTuning(-1);
#ifdef PS2X_DESKTOP_VIDEO
        if (row.id == kFrameGeneration)
            return native_renderer::shown();
#endif
        return true;
    }

    bool rowEnabled(const Row &row) { return available(row) && parentOn(row); }

    const char *rowLabel(const Row &row)
    {
        if (row.kind == Row::Reset)
            return T("Reset this page");
        if (row.kind == Row::Setting)
            return T(itemOf(row.id).label);
        const auto &item = native_renderer::tuningItems()[row.id];
        if (const TuningText *text = textOf(item))
            return portuguese() ? text->labelPt : text->label;
        return portuguese() ? item.labelPt : item.label;
    }

    const char *rowHelp(const Row &row)
    {
#ifdef PS2X_DESKTOP_VIDEO
        if (row.kind == Row::Tuning && isPalRendererSwitch(row.id))
            return T("Change the PAL renderer in the launcher");
#endif
        if (!available(row))
            return T("Requires native renderer");
        if (row.kind == Row::Reset)
            return T("Puts the settings of this page back to their defaults.");
        if (row.kind == Row::Setting)
        {
#ifdef PS2X_DESKTOP_VIDEO
            if (row.id == kScreen && !g_widescreenAvailable.load(std::memory_order_relaxed))
                return T("Choose 4:3, stretch, or whole-pixel scaling. Adaptive widescreen is unavailable in this game.");
#endif
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
            if (row.id == kFrameGeneration && native_renderer::detail::vulkanActive())
                return T("Not available with Vulkan yet. With this on, the next start of the game uses OpenGL.");
#endif
            return T(itemOf(row.id).help);
        }
        const auto &item = native_renderer::tuningItems()[row.id];
        const TuningText *text = textOf(item);
        const char *help = text ? (portuguese() ? text->helpPt : text->help) : (portuguese() ? item.helpPt : item.help);
        if (native_renderer::tuningApplies(item))
            return help;
        static std::string without;
        without = std::string(portuguese() ? "Sem efeito no renderer " : "No effect on the ") + native_renderer::backendName() +
                  (portuguese() ? " em uso. " : " renderer in use. ") + help;
        return without.c_str();
    }

    enum class Control { Switch, Choice, Slider, Presets, Action };

    Control controlOf(const Row &row)
    {
        if (row.kind == Row::Reset)
            return Control::Action;
        if (row.kind == Row::Tuning)
        {
            const auto &item = native_renderer::tuningItems()[row.id];
            if (!item.number)
                return Control::Switch;
#ifdef PS2X_DESKTOP_VIDEO
            if (item.number == &native_renderer::Tuning::preset)
                return Control::Presets;
#endif
            return native_renderer::tuningChoices(item) > 0 ? Control::Choice : Control::Slider;
        }
        switch (row.id)
        {
        case kExactAlpha:
        case kShowFps:
#ifdef PS2X_DESKTOP_VIDEO
        case kVSync:
        case kFullscreen:
        case kUpscaleFsr:
#endif
            return Control::Switch;
        case kVolume: return Control::Slider;
        case kQuit:
#ifdef PS2X_DESKTOP_VIDEO
        case kMultiplayer:
#endif
            return Control::Action;
        default: return Control::Choice;
        }
    }

    // The presets offered, from the lightest to the heaviest.
    constexpr int kPresetButtons[] = {native_renderer::kPresetLow, native_renderer::kPresetMedium, native_renderer::kPresetBalanced,
                                      native_renderer::kPresetEnhanced, native_renderer::kPresetDesktopUltra};
    constexpr int kPresetButtonCount = static_cast<int>(std::size(kPresetButtons));
    const char *presetName(int button)
    {
        static const char *const en[] = {"Low", "Original", "Balanced", "Enhanced", "Ultra"};
        static const char *const pt[] = {"Baixo", "Original", "Equilibrado", "Aprimorado", "Ultra"};
        return (portuguese() ? pt : en)[button];
    }

    template <class Change>
    void editTuning(Change &&change)
    {
#if defined(__ANDROID__)
        native_renderer::updateTuning(change);
#else
        change(native_renderer::tuning());
#endif
    }

    void resetTab(int tab)
    {
        const auto defaults = native_renderer::defaultTuning();
        const auto &items = native_renderer::tuningItems();
        editTuning([&](native_renderer::Tuning &tuning)
        {
            for (const Row &row : rowsOf(tab))
            {
                if (row.kind != Row::Tuning)
                    continue;
                const auto &item = items[row.id];
                if (item.toggle)
                    tuning.*item.toggle = defaults.*item.toggle;
                else if (item.mask)
                    tuning.*item.mask = (tuning.*item.mask & ~(1u << item.bit)) | (defaults.*item.mask & (1u << item.bit));
                else
                    tuning.*item.number = defaults.*item.number;
            }
        });
        if (tab == kEffectsTab)
            g_settings.exactAlpha = true;
    }

    // A slider's place from 0 to 1.
    float sliderPlace(const Row &row)
    {
        if (row.kind == Row::Setting)
            return g_settings.volume / 10.0f;
        const auto &item = native_renderer::tuningItems()[row.id];
        return std::clamp((native_renderer::tuning().*item.number - item.min) / (item.max - item.min), 0.0f, 1.0f);
    }

    void setSlider(const Row &row, float place)
    {
        place = std::clamp(place, 0.0f, 1.0f);
        if (row.kind == Row::Setting)
        {
            g_settings.volume = static_cast<int>(std::lround(place * 10));
            return;
        }
        const auto &item = native_renderer::tuningItems()[row.id];
        const float value = std::clamp(std::round((item.min + place * (item.max - item.min)) / item.step) * item.step, item.min, item.max);
        if (native_renderer::tuning().*item.number == value)
            return;
        editTuning([&](native_renderer::Tuning &tuning) { tuning.*item.number = value; });
        native_renderer::tuningChanged(item);
    }

    std::string valueText(ItemId id)
    {
        switch (id)
        {
        case kExactAlpha: return T(g_settings.exactAlpha ? "On" : "Off");
        case kShowFps: return T(g_settings.showFps ? "On" : "Off");
        case kFpsPosition:
        {
            static const char *positions[kFpsPositionCount] = {"Top left", "Top right", "Bottom left", "Bottom centre", "Bottom right"};
            return T(positions[g_fpsPosition]);
        }
#ifdef PS2X_DESKTOP_VIDEO
        case kVSync: return T(g_settings.vsync ? "On" : "Off");
        case kFullscreen: return T(g_settings.fullscreen ? "On" : "Off");
        case kUpscaleFsr: return T(g_settings.upscaleFsr ? "On" : "Off");
        case kFrameGeneration:
        {
            const int factor = frameGenerationFactor();
            return factor > 1 ? std::to_string(factor) + "x" : T("Disabled");
        }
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
            static const char *modes[kScreenModeCount] = {"Fit (4:3)", "Stretch", "Sharp (whole scale)", "Adaptive widescreen"};
            const int mode = std::clamp(g_settings.screenMode.load(), 0, kScreenModeCount - 1);
#ifdef PS2X_DESKTOP_VIDEO
            if (mode == kScreenWidescreen && !g_widescreenAvailable.load(std::memory_order_relaxed))
                return T("Widescreen unavailable (showing 4:3)");
#endif
            return T(modes[mode]);
        }
        case kVolume: return std::to_string(g_settings.volume * 10) + "%";
        case kLanguage:
        {
            static const char *langs[] = {"Automatic", "Português", "English"};
            return T(langs[std::clamp(g_settings.language.load(), 0, 2)]);
        }
#ifdef PS2X_DESKTOP_VIDEO
        case kCampaignLanguage: return T(kCampaignLanguages[g_campaignPreference]);
#endif
        case kQuit: return g_quitArmed ? T("Confirm again to quit") : "";
#ifdef PS2X_DESKTOP_VIDEO
        case kMultiplayer:
        {
            if (g_leaveArmed)
                return T("Confirm again to leave");
            const std::string peer = coop::peerName();
            switch (coop::role())
            {
            case coop::Role::Off: return T("Off");
            case coop::Role::Host:
                if (coop::connected())
                    return T("Hosting") + std::string(": ") + peer;
                return T("Hosting") + std::string(" ") + coop::localAddress();
            case coop::Role::Guest:
                return coop::connected() ? T("Joined") + std::string(": ") + peer : T("Connecting");
            }
            return "";
        }
#endif
        }
        return "";
    }

    // ---- Persistence --------------------------------------------------------

    void save()
    {
        FILE *f = std::fopen(kSettingsPath, "w");
        if (!f)
            return;
        std::fprintf(f, "fps_position=%d\n", g_fpsPosition);
        std::fprintf(f, "exact_alpha=%d\nshow_fps=%d\nscreen=%d\nfullscreen=%d\nvolume=%d\nlanguage=%d\n", g_settings.exactAlpha ? 1 : 0,
                     g_settings.showFps ? 1 : 0, g_settings.screenMode.load(), g_settings.fullscreen ? 1 : 0,
                     g_settings.volume.load(), g_settings.language.load());
#ifdef PS2X_DESKTOP_VIDEO
        std::fprintf(f, "vsync=%d\nwindow_resolution=%d\nupscale_fsr=%d\n", g_settings.vsync ? 1 : 0,
                     g_settings.windowResolution.load(), g_settings.upscaleFsr ? 1 : 0);
        std::fprintf(f, "frame_generation=%d\n", g_settings.frameGeneration ? frameGenerationFactor() : 0);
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

#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    void openQuitConfirmation()
    {
        g_quitConfirmYes = false;
        g_quitConfirmRects[0] = g_quitConfirmRects[1] = {};
        g_selectClosePending = false;
        g_lastSelect = -1.0;
        g_quitConfirm = true;
    }
#endif

    // Changes an item by +1/-1 (Cross and right = +1).
    void change(ItemId id, int dir)
    {
        switch (id)
        {
        case kExactAlpha: g_settings.exactAlpha = !g_settings.exactAlpha; break;
        case kShowFps: g_settings.showFps = !g_settings.showFps; break;
        case kFpsPosition: g_fpsPosition = (g_fpsPosition + kFpsPositionCount + dir) % kFpsPositionCount; break;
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
        {
            // Off, 2x, 3x, 4x
            const int place = (frameGenerationFactor() - 1 + kMostGeneration + dir) % kMostGeneration;
            setFrameGeneration(place ? place + 1 : 0);
        }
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
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
                openQuitConfirmation();
#else
                if (g_quitArmed)
                    g_quit = true;
                g_quitArmed = true;
#endif
            }
            return;
#ifdef PS2X_DESKTOP_VIDEO
        case kMultiplayer:
            if (dir > 0 && coop::role() != coop::Role::Off)
            {
                if (g_leaveArmed)
                {
                    coop::leave();
                    g_leaveArmed = false;
                }
                else
                    g_leaveArmed = true;
            }
            return;
#endif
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

    // Pressed, or held long enough to repeat: long lists and fine sliders.
    bool stepped(Button b)
    {
        static double next[kButtonCount] = {};
        const double now = GetTime();
        if (pressed(b))
        {
            next[b] = now + 0.4;
            return true;
        }
        if (!g_down[b] || now < next[b])
            return false;
        next[b] = now + 0.06;
        return true;
    }

    bool anyDown()
    {
        for (bool d : g_down)
            if (d)
                return true;
        return false;
    }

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
        g_quitArmed = g_leaveArmed = false;
        g_stateConfirm = false;
        g_dragItem = -1;
        g_lastSelect = -1.0;
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
        g_selectClosePending = false;
#endif
    }

    // ---- Drawing --------------------------------------------------------------

    using ui::Face;
    constexpr Color kPanelTop{36, 32, 25, 246}, kPanelBottom{29, 26, 22, 246}, kRowTop{48, 41, 32, 255}, kRowBottom{40, 34, 28, 255},
        kRowLine{104, 85, 59, 255}, kChosenTop{228, 201, 146, 255}, kChosenBottom{199, 164, 104, 255}, kChosenLine{239, 215, 163, 255},
        kPickedTop{66, 55, 40, 255}, kPickedBottom{54, 45, 34, 255}, kTrack{104, 88, 65, 255};

    // Sizes are given for a 720-line window.
    struct Scale
    {
        float factor;
        int operator()(float units) const { return static_cast<int>(std::lround(units * factor)); }
        int font(float units) const { return std::max(8, (*this)(units)); }
        float line() const { return std::max(1.0f, std::floor(factor)); }
    };

    Scale menuScale(int width, int height)
    {
        return {std::max(0.35f, std::min({width / 920.0f, height / 668.0f, std::max(1.0f, height / 800.0f)}))};
    }

    // Draws `text` wrapped at maxWidth; returns the number of lines (none
    // drawn when `draw` is false).
    int drawWrapped(const char *text, int x, int y, int maxWidth, int size, Color color, bool draw = true)
    {
        std::string line, word;
        int lines = 0;
        auto flush = [&]
        {
            if (draw)
                ui::text(Face::Regular, line.c_str(), x, y + lines * size * 7 / 5, size, color);
            ++lines;
            line.clear();
        };
        for (const char *p = text;; ++p)
        {
            if (*p != ' ' && *p != '\0')
            {
                word += *p;
                continue;
            }
            const std::string candidate = line.empty() ? word : line + " " + word;
            if (!line.empty() && ui::measure(Face::Regular, candidate.c_str(), size) > maxWidth)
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
        if (!line.empty())
            flush();
        return lines;
    }

    // Wrapped text made smaller until it fits the height.
    void drawParagraph(const char *text, int x, int y, int width, int height, int size, Color color)
    {
        while (size > 8 && drawWrapped(text, 0, 0, width, size, color, false) * size * 7 / 5 > height)
            --size;
        drawWrapped(text, x, y, width, size, color);
    }

    // One line made smaller, then cut, until it fits the width.
    void drawFitted(Face face, const char *value, int x, int y, int room, int size, Color color, float align = 0.0f)
    {
        int font = size;
        while (font > 8 && ui::measure(face, value, font) > room) --font;
        std::string shown = value;
        if (ui::measure(face, value, font) > room)
        {
            while (!shown.empty() && ui::measure(face, (shown + "…").c_str(), font) > room)
            {
                size_t end = shown.size() - 1;
                while (end > 0 && (static_cast<unsigned char>(shown[end]) & 0xc0) == 0x80) --end;
                shown.resize(end);
            }
            shown += "…";
        }
        const int spare = std::max(0, room - ui::measure(face, shown.c_str(), font));
        ui::text(face, shown.c_str(), x + static_cast<int>(spare * align), y + (size - font) / 2, font, color);
    }

    enum class Look { Plain, Picked, Chosen, Disabled };

    void drawSurface(Rectangle area, const Scale &px, Look look)
    {
        const bool chosen = look == Look::Chosen, picked = look == Look::Picked;
        ui::surface(area, px.factor * 9, chosen ? kChosenTop : picked ? kPickedTop : kRowTop,
                    chosen ? kChosenBottom : picked ? kPickedBottom : kRowBottom,
                    chosen ? kChosenLine : picked ? ui::kGold : look == Look::Disabled ? ui::kDivider : kRowLine, px.line());
    }

    void drawButton(Rectangle area, const char *label, const Scale &px, Look look)
    {
        drawSurface(area, px, look);
        const int size = px.font(16);
        drawFitted(Face::Medium, label, static_cast<int>(area.x) + px(6), static_cast<int>(area.y + (area.height - size) / 2),
                   static_cast<int>(area.width) - px(12), size,
                   look == Look::Chosen ? ui::kOnGold : look == Look::Disabled ? ui::kDisabled : ui::kCream, 0.5f);
    }

    // A question over the screen; `rects` receives the two buttons.
    void drawDialog(int screenWidth, int screenHeight, const char *title, const char *body, const char *confirm, bool yes, Rectangle (&rects)[2])
    {
        const Scale px{std::max(0.55f, std::min(menuScale(screenWidth, screenHeight).factor, screenHeight / 230.0f))};
        const int pad = px(24);
        const int width = std::min(screenWidth - px(16), px(480)), inner = width - 2 * pad;
        const int bodySize = px.font(16);
        const int bodyHeight = drawWrapped(body, 0, 0, inner, bodySize, ui::kMuted, false) * bodySize * 7 / 5;
        const int height = pad + px(28) + px(14) + bodyHeight + px(18) + px(44) + pad;
        const int x = (screenWidth - width) / 2, y = (screenHeight - height) / 2;
        DrawRectangle(0, 0, screenWidth, screenHeight, Color{0, 0, 0, 150});
        Color top = kPanelTop, bottom = kPanelBottom;
        top.a = bottom.a = 255; // over the menu's own text
        ui::surface({float(x), float(y), float(width), float(height)}, px.factor * 14, top, bottom, ui::kDivider, px.line());
        drawFitted(Face::Serif, title, x + pad, y + pad, inner, px.font(25), ui::kCream);
        drawWrapped(body, x + pad, y + pad + px(42), inner, bodySize, ui::kMuted);
        const int gap = px(10), buttonWidth = (inner - gap) / 2;
        for (int choice = 0; choice < 2; ++choice)
        {
            rects[choice] = {float(x + pad + choice * (buttonWidth + gap)), float(y + height - pad - px(44)), float(buttonWidth), float(px(44))};
            drawButton(rects[choice], choice == 0 ? T("Cancel") : confirm, px, yes == (choice == 1) ? Look::Chosen : Look::Plain);
        }
    }

    enum class HintRow { Menu, States, Back };

    void drawInputHints(HintRow row, int x, int y, int width, const Scale &px)
    {
        using desktop_input::PromptStyle;
        const auto style = desktop_input::menuPromptStyle();
        const bool keyboard = style == PromptStyle::Keyboard, playStation = style == PromptStyle::PlayStation;
        struct Hint { const char *button; const char *action; int icon = -1; };
        const auto face = [&](const char *xbox, ui::Icon icon, const char *action)
        { return Hint{xbox, action, playStation ? static_cast<int>(icon) : -1}; };
        const char *activate = row == HintRow::States ? "Confirm" : "Change";
        std::vector<Hint> hints;
        if (keyboard && row == HintRow::Back)
            hints = {{"H", nullptr}, {"Backspace", "Back"}};
        else if (keyboard)
            hints = {{"Q", nullptr}, {"E", "Page"}, {"Arrows", "Choose"}, {"Enter", nullptr}, {"Click", activate}, {"H", "Help"}, {"F1", "Close"}};
        else if (row == HintRow::Back)
            hints = {face("B", ui::Icon::PadCircle, "Back")};
        else
            hints = {{playStation ? "L1" : "LB", nullptr}, {playStation ? "R1" : "RB", "Page"}, {"D-pad", "Choose"},
                     face("A", ui::Icon::PadCross, activate), face("Y", ui::Icon::PadTriangle, "Help"), face("B", ui::Icon::PadCircle, "Close")};

        int size = px.font(13);
        const auto badgeWidth = [&](const Hint &hint)
        { return hint.icon >= 0 ? size * 7 / 4 : std::max(size * 7 / 4, ui::measure(Face::Medium, T(hint.button), size) + size); };
        const auto hintWidth = [&](const Hint &hint)
        { return badgeWidth(hint) + (hint.action ? size / 2 + ui::measure(Face::Regular, T(hint.action), size) + size * 5 / 4 : size / 3); };
        const auto total = [&]
        {
            int sum = -size;
            for (const Hint &hint : hints) sum += hintWidth(hint);
            return sum;
        };
        while (size > 8 && total() > width)
            --size;
        for (const Hint &hint : hints)
        {
            const int badge = badgeWidth(hint), height = size * 7 / 4;
            const Rectangle area{float(x), float(y), float(badge), float(height)};
            ui::surface(area, size * (keyboard ? 0.4f : 0.9f), kRowTop, kRowBottom, kRowLine, px.line());
            if (hint.icon >= 0)
                ui::icon(static_cast<ui::Icon>(hint.icon), x + (badge - size) / 2.0f, y + (height - size) / 2.0f, static_cast<float>(size), ui::kCream);
            else
                ui::text(Face::Medium, T(hint.button), x + (badge - ui::measure(Face::Medium, T(hint.button), size)) / 2, y + (height - size) / 2, size, ui::kCream);
            if (hint.action)
                ui::text(Face::Regular, T(hint.action), x + badge + size / 2, y + (height - size) / 2, size, ui::kMuted);
            x += hintWidth(hint);
        }
    }

    // The part of the panel beside the list of pages.
    struct Content
    {
        Scale px;
        int x, y, width, height; // the list; the help and the keys are below it
        int helpY, helpHeight, hintY;
    };

    void drawHelpPage(const Content &at, const char *title, const char *help)
    {
        const Scale &px = at.px;
        drawFitted(Face::Medium, title, at.x, at.y + px(4), at.width, px.font(19), ui::kGold);
        drawParagraph(help, at.x, at.y + px(42), at.width, at.hintY - at.y - px(54), px.font(17), ui::kCream);
        drawInputHints(HintRow::Back, at.x, at.hintY, at.width, px);
    }

    void drawStates(const Content &at)
    {
        const Scale &px = at.px;
        if (g_help)
        {
            drawHelpPage(at, T("Save states"), portuguese()
                ? "Estados retomam a sessão exatamente no ponto salvo e continuam compatíveis após atualizar o app se a edição do jogo for a mesma. F5 salva no espaço rápido; F8 carrega esse espaço diretamente. Use os cinco espaços manuais para manter outros pontos. Carregar pelo menu, substituir e excluir pedem confirmação. Ao carregar um estado, o jogo mantém os dados atuais do cartão de memória."
                : "States resume the session at its saved position and remain compatible after app updates with the same game edition. F5 saves the quick slot; F8 loads it directly. Keep other positions in the five manual slots. Menu loads, overwrites and deletions require confirmation. Loading a state keeps the current data on the memory card.");
            return;
        }
        const auto slots = savestates::slots();
        const bool working = savestates::busy();
        const int gap = px(8), pitch = at.height / savestates::SlotCount, cardHeight = pitch - gap;
        const int infoWidth = at.width * 38 / 100, buttonWidth = (at.width - infoWidth - gap * 4) / 3;
        for (int slot = 0; slot < savestates::SlotCount; ++slot)
        {
            const int y = at.y + slot * pitch;
            drawSurface({float(at.x), float(y), float(at.width), float(cardHeight)}, px, g_item / 3 == slot ? Look::Picked : Look::Plain);
            const std::string name = slot == 0 ? T("Quick state") : std::string("Slot ") + std::to_string(slot);
            const int left = at.x + px(14), room = infoWidth - px(14);
            drawFitted(Face::Medium, name.c_str(), left, y + cardHeight / 2 - px(20), room, px.font(17), ui::kCream);
            std::string metadata = T("Empty");
            if (slots[slot].exists)
            {
                char bytes[32];
                std::snprintf(bytes, sizeof(bytes), " · %.0f MB", static_cast<double>(slots[slot].bytes) / (1024.0 * 1024.0));
                metadata = slots[slot].modified + bytes;
            }
            drawFitted(Face::Regular, metadata.c_str(), left, y + cardHeight / 2 + px(4), room, px.font(13), slots[slot].exists ? ui::kGold : ui::kMuted);
            for (int operation = 0; operation < 3; ++operation)
            {
                const int item = slot * 3 + operation;
                const Rectangle area{float(at.x + infoWidth + gap + operation * (buttonWidth + gap)), float(y + (cardHeight - px(38)) / 2),
                                     float(buttonWidth), float(px(38))};
                g_rowRects.push_back({area, item});
                const bool enabled = !working && (operation == 0 || slots[slot].exists);
                drawButton(area, T(operation == 0 ? "Save" : operation == 1 ? "Load" : "Delete"), px,
                           !enabled ? (g_item == item ? Look::Picked : Look::Disabled) : g_item == item ? Look::Chosen : Look::Plain);
            }
        }
        const std::string status = g_stateMessage.empty() ? savestates::status() : g_stateMessage;
        const char *idle = portuguese() ? "F5 salva e F8 carrega o estado rápido durante o jogo." : "F5 saves and F8 loads the quick state during play.";
        drawParagraph(status.empty() ? idle : status.c_str(), at.x, at.helpY, at.width, at.helpHeight, px.font(15), working ? ui::kGold : ui::kMuted);
        drawInputHints(HintRow::States, at.x, at.hintY, at.width, px);
    }

    int rowHeight(const Row &row, const Scale &px)
    {
        return px(controlOf(row) == Control::Presets ? 78.0f : 42.0f) + (row.heading ? px(30) : 0);
    }

    void drawRow(const Row &row, int index, int x, int y, int width, const Scale &px)
    {
        if (row.heading)
        {
            ui::text(Face::Medium, T(row.heading), x, y + px(7), px.font(15), ui::kGold);
            y += px(30);
        }
        const bool picked = index == g_item, enabled = rowEnabled(row);
        const Control control = controlOf(row);
        const int height = rowHeight(row, px) - (row.heading ? px(30) : 0);
        if (row.child)
        {
            x += px(22);
            width -= px(22);
        }
        RowRect hit{{float(x), float(y), float(width), float(height)}, index};
        const Color value = enabled ? ui::kGold : ui::kDisabled;
        const int font = px.font(17), pad = px(14);
        if (control == Control::Presets)
        {
            const int preset = native_renderer::matchingPreset(native_renderer::tuning());
            // Presets of older versions are shown as their closest current one.
            const int shown = preset == native_renderer::kPresetHigh ? native_renderer::kPresetEnhanced
                            : preset == native_renderer::kPresetUltra ? native_renderer::kPresetDesktopUltra : preset;
            const std::string title = std::string(rowLabel(row)) + (preset == native_renderer::kPresetCustom ? " · " : "");
            ui::text(Face::Medium, title.c_str(), x, y + px(5), font, picked ? ui::kGold : ui::kCream);
            if (preset == native_renderer::kPresetCustom)
                ui::text(Face::Medium, T("Custom"), x + ui::measure(Face::Medium, title.c_str(), font), y + px(5), font, value);
            const int gap = px(8), buttonWidth = (width - gap * (kPresetButtonCount - 1)) / kPresetButtonCount;
            for (int i = 0; i < kPresetButtonCount; ++i)
            {
                const Rectangle area{float(x + i * (buttonWidth + gap)), float(y + px(32)), float(buttonWidth), float(px(44))};
                hit.choices.push_back(area);
                drawButton(area, presetName(i), px, !enabled ? Look::Disabled : kPresetButtons[i] == shown ? Look::Chosen : picked ? Look::Picked : Look::Plain);
            }
            g_rowRects.push_back(hit);
            return;
        }

        drawSurface(hit.area, px, picked ? Look::Picked : enabled ? Look::Plain : Look::Disabled);
        const int textY = y + (height - font) / 2, right = x + width - pad;
        const int controlWidth = control == Control::Switch ? px(24) : control == Control::Action ? px(230) : px(300);
        const int controlX = right - controlWidth;
        drawFitted(Face::Medium, rowLabel(row), x + pad, textY, controlX - x - pad - px(10), font, enabled ? ui::kCream : ui::kDisabled);
        std::string text = row.kind == Row::Setting ? valueText(static_cast<ItemId>(row.id))
                               : row.kind == Row::Tuning ? native_renderer::tuningValueText(native_renderer::tuningItems()[row.id], portuguese()) : "";
        if (control == Control::Slider && portuguese())
            std::replace(text.begin(), text.end(), '.', ',');
        if (control == Control::Switch)
        {
            const bool on = row.kind == Row::Setting ? text == T("On") : text == "On";
            const float size = static_cast<float>(px(22)), boxX = float(right) - size, boxY = y + (height - size) / 2.0f;
            const Color clear{0, 0, 0, 0};
            ui::surface({boxX, boxY, size, size}, px.factor * 4, on ? value : clear, on ? value : clear, value, std::max(1.0f, std::round(px.factor * 1.6f)));
            if (on)
                ui::icon(ui::Icon::Check, boxX, boxY, size, ui::kOnGold);
        }
        else if (control == Control::Choice)
        {
            const float size = static_cast<float>(px(20)), arrowY = y + (height - size) / 2.0f;
            hit.previous = {float(controlX), float(y), float(px(44)), float(height)};
            const Color arrow = picked && enabled ? ui::kGold : ui::kDisabled;
            ui::icon(ui::Icon::Previous, float(controlX), arrowY, size, arrow);
            ui::icon(ui::Icon::Next, float(right) - size, arrowY, size, arrow);
            drawFitted(Face::Medium, text.c_str(), controlX + px(26), textY, controlWidth - px(52), font, value, 0.5f);
        }
        else if (control == Control::Slider)
        {
            // The resolution says more than a number.
            const bool wide = row.kind == Row::Tuning && native_renderer::tuningItems()[row.id].number == &native_renderer::Tuning::renderScale;
            const int valueWidth = px(wide ? 150.0f : 52.0f), trackWidth = controlWidth - valueWidth - px(16);
            const int middle = y + height / 2, thick = std::max(2, px(2.5f)), knob = std::max(4, px(7));
            hit.track = {float(controlX), float(y), float(trackWidth), float(height)};
            const int filled = static_cast<int>(sliderPlace(row) * trackWidth);
            DrawRectangle(controlX, middle - thick / 2, trackWidth, thick, kTrack);
            DrawRectangle(controlX, middle - thick / 2, filled, thick, value);
            ui::surface({float(controlX + filled - knob), float(middle - knob), float(knob * 2), float(knob * 2)}, float(knob), value, value, value, 0);
            drawFitted(Face::Medium, text.c_str(), right - valueWidth, textY, valueWidth, font, value, 1.0f);
        }
        else
            drawFitted(Face::Medium, text.c_str(), controlX, textY, controlWidth, font, value, 1.0f);
        g_rowRects.push_back(hit);
    }

    // Draws the rows that fit; returns where the list ends.
    int drawRows(const std::vector<Row> &rows, const Content &at)
    {
        const Scale &px = at.px;
        const int gap = px(6), count = static_cast<int>(rows.size());
        const auto span = [&](int first, int last) // height of rows first..last
        {
            int height = -gap;
            for (int i = first; i <= last; ++i) height += rowHeight(rows[i], px) + gap;
            return height;
        };
        int lastPage = 0;
        while (lastPage < count - 1 && span(lastPage, count - 1) > at.height)
            ++lastPage;
        if (g_revealItem)
        {
            g_firstRow = std::min(g_firstRow, g_item);
            while (g_firstRow < g_item && span(g_firstRow, g_item) > at.height)
                ++g_firstRow;
            g_revealItem = false;
        }
        g_firstRow = std::clamp(g_firstRow, 0, lastPage);
        const bool scrolls = lastPage > 0;
        const int width = at.width - (scrolls ? px(14) : 0);
        int y = at.y, next = g_firstRow;
        // A row cut at the bottom tells that the list goes on.
        const int bottom = at.y + at.height;
        BeginScissorMode(at.x, at.y, at.width, at.height);
        for (; next < count && y < bottom; ++next)
        {
            const size_t drawn = g_rowRects.size();
            drawRow(rows[next], next, at.x, y, width, px);
            for (size_t i = drawn; i < g_rowRects.size(); ++i)
            {
                Rectangle &area = g_rowRects[i].area;
                area.height = std::max(0.0f, std::min(area.height, bottom - area.y));
            }
            y += rowHeight(rows[next], px) + gap;
        }
        EndScissorMode();
        if (scrolls)
        {
            const float all = static_cast<float>(count), barWidth = static_cast<float>(std::max(2, px(4)));
            const float barX = float(at.x + at.width) - barWidth;
            ui::surface({barX, float(at.y), barWidth, float(at.height)}, barWidth / 2, kRowTop, kRowTop, kRowTop, 0);
            ui::surface({barX, at.y + at.height * g_firstRow / all, barWidth, at.height * (count - lastPage) / all}, barWidth / 2, kTrack, kTrack, kTrack, 0);
        }
        return y;
    }
}

Settings &settings() { return g_settings; }
#ifdef PS2X_DESKTOP_VIDEO
int frameGenerationFactor() { return g_settings.frameGeneration ? g_generationFactor.load(std::memory_order_relaxed) : 1; }
void setFrameGeneration(int value)
{
    if (value > 0)
        g_generationFactor = std::clamp(value, 2, kMostGeneration);
    g_settings.frameGeneration = value > 0;
}
#endif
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
        else if (!std::strcmp(key, "fps_position")) g_fpsPosition = std::clamp(value, 0, kFpsPositionCount - 1);
        else if (!std::strcmp(key, "screen")) g_settings.screenMode = value >= 0 && value < kScreenModeCount ? value : kScreenFit;
        else if (!std::strcmp(key, "fullscreen")) g_settings.fullscreen = value != 0;
#ifdef PS2X_DESKTOP_VIDEO
        else if (!std::strcmp(key, "vsync")) g_settings.vsync = value != 0;
        else if (!std::strcmp(key, "window_resolution"))
            g_settings.windowResolution = std::clamp(value, 0, desktop_video::kWindowResolutionCount - 1);
        else if (!std::strcmp(key, "upscale_fsr")) g_settings.upscaleFsr = value != 0;
        else if (!std::strcmp(key, "frame_generation")) setFrameGeneration(value);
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
            const Scale px{std::max(0.35f, std::min(width / 480.0f, height / 480.0f) * 0.75f)};
            const int panelWidth = px(440), rowHeight = px(48);
            const int left = (width - panelWidth) / 2, top = (height - px(290)) / 2;

            BeginDrawing();
            ClearBackground(Color{22, 20, 17, 255});
            drawFitted(ui::Face::Serif, T("Game language"), left, top, panelWidth, px.font(30), ui::kCream, 0.5f);
            for (int i = FollowSystemLanguage; i <= PortugueseBrazil; ++i)
            {
                const Rectangle row{float(left), float(top + px(66) + (i - FollowSystemLanguage) * px(58)), float(panelWidth), float(rowHeight)};
                if (clicked && CheckCollisionPointRec(mouse, row))
                {
                    selected = i;
                    g_campaignPreference = selected;
                }
                drawButton(row, T(kCampaignLanguages[i]), px, selected == i ? Look::Chosen : Look::Plain);
            }
            drawFitted(ui::Face::Regular, T("Arrows / Enter"), left, top + px(258), panelWidth, px.font(15), ui::kMuted, 0.5f);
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
bool inputBlocked() { return isOpen() || g_holdBlock; }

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
            g_lastSelect = -1.0;
            g_open = true;
            g_help = false;
            g_item = std::clamp(g_item, 0, itemCount(g_tab) - 1);
            g_revealItem = true;
            g_pointer = GetMousePosition();
        }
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
    const auto openTab = [](int tab)
    {
        g_tab = tab;
        g_item = g_firstRow = 0;
        g_quitArmed = g_leaveArmed = false;
    };
    const std::vector<Row> rows = rowsOf(g_tab);
    const auto pick = [](int item)
    {
        if (g_item != item)
            g_quitArmed = g_leaveArmed = false;
        g_item = item;
    };
    bool mouseActivate = false;
    int mouseDirection = 1;
#ifdef PS2X_DESKTOP_VIDEO
    const Vector2 pointer = GetMousePosition();
    if (g_dragItem >= 0)
    {
        const auto held = std::find_if(g_rowRects.begin(), g_rowRects.end(), [](const RowRect &row) { return row.item == g_dragItem; });
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && held != g_rowRects.end() && g_dragItem < static_cast<int>(rows.size()))
            setSlider(rows[g_dragItem], (pointer.x - held->track.x) / held->track.width);
        else
        {
            g_dragItem = -1;
            save();
        }
        return;
    }
    if (const float wheel = GetMouseWheelMove(); wheel != 0.0f)
        g_firstRow -= wheel > 0.0f ? 1 : -1;
    const bool clicked = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    if (clicked)
    {
        for (int i = 0; i < kTabCount; ++i)
            if (CheckCollisionPointRec(pointer, g_tabRects[i]))
            {
                openTab(i);
                return;
            }
        if (CheckCollisionPointRec(pointer, g_resumeRect))
        {
            close();
            return;
        }
        if (CheckCollisionPointRec(pointer, g_quitRect))
        {
            change(kQuit, 1);
            return;
        }
    }
    const bool moved = pointer.x != g_pointer.x || pointer.y != g_pointer.y;
    g_pointer = pointer;
    if (clicked || moved)
        for (const RowRect &row : g_rowRects)
        {
            if (!CheckCollisionPointRec(pointer, row.area))
                continue;
            pick(row.item);
            if (!clicked)
                break;
            mouseActivate = true;
            if (g_tab == kStatesTab || !rowEnabled(rows[row.item]))
                break;
            if (CheckCollisionPointRec(pointer, row.previous))
                mouseDirection = -1;
            if (controlOf(rows[row.item]) == Control::Slider)
            {
                // Only the line moves it; a little beyond its ends still counts.
                const Rectangle reach{row.track.x - 10, row.track.y, row.track.width + 20, row.track.height};
                if (CheckCollisionPointRec(pointer, reach))
                {
                    g_dragItem = row.item;
                    setSlider(rows[row.item], (pointer.x - row.track.x) / row.track.width);
                }
                return;
            }
            for (size_t i = 0; i < row.choices.size(); ++i)
                if (CheckCollisionPointRec(pointer, row.choices[i]))
                {
                    editTuning([&](native_renderer::Tuning &tuning) { native_renderer::applyPreset(tuning, kPresetButtons[i]); });
                    save();
                }
            if (!row.choices.empty())
                return;
            break;
        }
#endif
    if (pressed(kL1) || pressed(kR1))
    {
        openTab((g_tab + (pressed(kR1) ? 1 : kTabCount - 1)) % kTabCount);
        return;
    }
    if (g_tab == kStatesTab)
    {
        if (stepped(kUp) || stepped(kDown))
        {
            const int slot = (g_item / 3 + (g_down[kDown] ? 1 : savestates::SlotCount - 1)) % savestates::SlotCount;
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
    const int count = static_cast<int>(rows.size());
    if (stepped(kUp) || stepped(kDown))
    {
        pick((g_item + (g_down[kDown] ? 1 : count - 1)) % count);
        g_revealItem = true;
    }
    if (pressed(kTriangle))
        g_help = true;
    const Row &row = rows[std::clamp(g_item, 0, count - 1)];
    const Control control = controlOf(row);
    // Only sliders run on while a direction is held.
    const bool forward = control == Control::Slider ? stepped(kRight) : pressed(kRight);
    const bool back = control == Control::Slider ? stepped(kLeft) : pressed(kLeft);
    int direction = mouseActivate ? mouseDirection : (pressed(kCross) || forward) ? 1 : back ? -1 : 0;
    if (control == Control::Action && !mouseActivate && !pressed(kCross))
        direction = 0;
    if (direction == 0 || !rowEnabled(row))
        return;
    if (row.kind == Row::Setting)
    {
        change(static_cast<ItemId>(row.id), direction);
        return;
    }
    if (row.kind == Row::Reset)
        resetTab(g_tab);
    else
        native_renderer::tuningStep(native_renderer::tuningItems()[row.id], direction);
    save();
}

void drawStatus(const std::string &frames, const std::string &message, int screenWidth, int screenHeight)
{
    const Scale px{std::max(0.6f, screenHeight / 720.0f)};
    const int margin = px(12), size = px.font(15), side = px(9), height = px(26);
    const Color glass{0, 0, 0, 140};
    const auto width = [&](const std::string &text) { return ui::measure(Face::Medium, text.c_str(), size) + 2 * side; };
    const auto pill = [&](const std::string &text, int x, int y)
    {
        ui::surface({float(x), float(y), float(width(text)), float(height)}, px.factor * 8, glass, glass, glass, 0);
        ui::text(Face::Medium, text.c_str(), x + side, y + (height - size) / 2, size, WHITE);
    };
    int messageX = margin;
    if (!frames.empty())
    {
        const std::string text = frames + " FPS";
        const bool right = g_fpsPosition == kFpsTopRight || g_fpsPosition == kFpsBottomRight;
        const bool top = g_fpsPosition == kFpsTopLeft || g_fpsPosition == kFpsTopRight;
        const int x = right ? screenWidth - margin - width(text) : g_fpsPosition == kFpsBottomCentre ? (screenWidth - width(text)) / 2 : margin;
        pill(text, x, top ? margin : screenHeight - margin - height);
        if (g_fpsPosition == kFpsTopLeft)
            messageX += width(text) + px(8);
    }
    if (!message.empty())
        pill(message, messageX, margin);
}

void draw(int screenWidth, int screenHeight)
{
#if defined(PS2X_DESKTOP_VIDEO) && !defined(__ANDROID__)
    if (g_quitConfirm)
    {
        drawDialog(screenWidth, screenHeight, T("Quit game?"), T("Closes the game. Unsaved progress is lost."), T("Quit game"),
                   g_quitConfirmYes, g_quitConfirmRects);
        return;
    }
#endif
    if (!g_open)
        return;
    g_rowRects.clear();
    const Scale px = menuScale(screenWidth, screenHeight);
    const int width = px(900), height = px(640), x = (screenWidth - width) / 2, y = (screenHeight - height) / 2;
    const int pad = px(20), header = px(64), side = px(232);
    DrawRectangle(0, 0, screenWidth, screenHeight, Color{0, 0, 0, 110});
    ui::surface({float(x), float(y), float(width), float(height)}, px.factor * 14, kPanelTop, kPanelBottom, ui::kDivider, px.line());
    ui::text(Face::Serif, T("Game options"), x + pad, y + (header - px.font(27)) / 2, px.font(27), ui::kCream);
    ui::icon(ui::Icon::Sigil, float(x + width - pad - px(34)), float(y + (header - px(34)) / 2), float(px(34)), Color{199, 165, 104, 255});
    DrawRectangle(x, y + header, width, static_cast<int>(px.line()), ui::kDivider);

    // Pages
    const int buttonHeight = px(46);
    for (int i = 0; i < kTabCount; ++i)
    {
        const Rectangle area{float(x + pad), float(y + header + px(16) + i * (buttonHeight + px(8))), float(side - pad), float(buttonHeight)};
        g_tabRects[i] = area;
        drawSurface(area, px, i == g_tab ? Look::Chosen : Look::Plain);
        const Color color = i == g_tab ? ui::kOnGold : ui::kCream;
        const int mark = px(22), font = px.font(16);
        ui::icon(kTabs[i].icon, area.x + px(12), area.y + (area.height - mark) / 2, float(mark), color);
        drawFitted(Face::Medium, T(kTabs[i].label), static_cast<int>(area.x) + px(44), static_cast<int>(area.y) + (buttonHeight - font) / 2,
                   static_cast<int>(area.width) - px(52), font, color);
    }
    {
        const int font = px.font(16), bottom = y + height - pad - buttonHeight;
        const int half = (side - pad) / 2;
        g_quitRect = {float(x + pad), float(bottom), float(half), float(buttonHeight)};
        g_resumeRect = {float(x + pad + half), float(bottom), float(half), float(buttonHeight)};
        const int textY = bottom + (buttonHeight - font) / 2;
        drawFitted(Face::Medium, T("Quit game"), x + pad, textY, half - px(6), font, ui::kGold, 0.5f);
        drawFitted(Face::Medium, T("Resume"), x + pad + half + px(6), textY, half - px(6), font, ui::kGold, 0.5f);
    }

    Content at{px};
    at.x = x + side + pad;
    at.y = y + header + px(16);
    at.width = width - side - 2 * pad;
    at.hintY = y + height - pad - px(24);
    at.helpHeight = px(62);
    at.helpY = at.hintY - px(12) - at.helpHeight;
    at.height = at.helpY - px(10) - at.y;
    if (g_tab == kStatesTab)
    {
        drawStates(at);
        if (g_stateConfirm)
        {
            const int operation = g_stateConfirmItem % 3;
            drawDialog(screenWidth, screenHeight,
                       T(operation == 0 ? "Overwrite this state?" : operation == 1 ? "Load this state?" : "Delete this state?"),
                       T(operation == 0 ? "This replaces the selected state with the current game session." :
                         operation == 1 ? "Loading replaces the current game position and progress. Your memory-card file is preserved." :
                                          "This removes only the selected state file."),
                       T("Confirm"), g_stateConfirmYes, g_stateConfirmRects);
        }
        return;
    }
    const std::vector<Row> rows = rowsOf(g_tab);
    g_item = std::clamp(g_item, 0, static_cast<int>(rows.size()) - 1);
    if (g_help)
    {
        drawHelpPage(at, rowLabel(rows[g_item]), rowHelp(rows[g_item]));
        return;
    }
    int end = drawRows(rows, at);
    if (g_tab == kSystemTab)
    {
        end += px(16);
        ui::text(Face::Medium, T("About"), at.x, end, px.font(15), ui::kGold);
        end += px(26);
        for (const char *line : {"Shadow of the Colossus, recompiled to run natively.", "celosia - port by HenryKun55",
                                 "Built on PS2Recomp. Thanks to the sotc-pc project.", "Shadow of the Colossus (c) Sony Interactive Entertainment."})
        {
            drawFitted(Face::Regular, T(line), at.x, end, at.width, px.font(15), ui::kMuted);
            end += px(24);
        }
    }
    drawParagraph(rowHelp(rows[g_item]), at.x, at.helpY, at.width, at.helpHeight, px.font(15), ui::kMuted);
    drawInputHints(HintRow::Menu, at.x, at.hintY, at.width, px);
}
}
