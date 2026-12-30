// Actual menu implementation with deterministic host events, no ROM/window.
#include "raylib.h"
#include "runtime/desktop_input.h"
#include "runtime/state_manager.h"
#include "runtime/native_tuning.h"
#include "runtime/ps2_pad.h"
#include "runtime/coop.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/host_ui.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <vector>

namespace fixture
{
    bool keys[512]{}, keyPress[512]{}, mousePress = false, mouseHeld = false, working = false, nativePicture = true;
    Vector2 pointer{};
    ps2pad::GamepadState gamepad;
    std::array<savestates::Slot, savestates::SlotCount> stored{};
    std::vector<std::pair<savestates::Action, int>> requests;
    struct Text { std::string value; int x, y, size; };
    std::vector<Text> drawn;
    float wheel = 0;
    int width = 1024, height = 768;
    double clock = 0;
    desktop_input::PromptStyle promptStyle = desktop_input::PromptStyle::PlayStation;
}

namespace desktop_input
{
    PromptStyle menuPromptStyle() { return fixture::promptStyle; }
}

extern "C"
{
    bool IsKeyDown(int key) { return fixture::keys[key]; }
    bool IsKeyPressed(int key) { return fixture::keyPress[key]; }
    bool IsMouseButtonPressed(int button) { return button == MOUSE_BUTTON_LEFT && fixture::mousePress; }
    bool IsMouseButtonDown(int button) { return button == MOUSE_BUTTON_LEFT && fixture::mouseHeld; }
    Vector2 GetMousePosition() { return fixture::pointer; }
    double GetTime() { return fixture::clock; }
    bool WindowShouldClose() { return false; }
    int GetScreenWidth() { return fixture::width; }
    int GetScreenHeight() { return fixture::height; }
    void BeginDrawing() {}
    void EndDrawing() {}
    void ClearBackground(Color) {}
    void DrawRectangle(int, int, int, int, Color) {}
    void BeginScissorMode(int, int, int, int) {}
    void EndScissorMode() {}
    float GetMouseWheelMove() { return fixture::wheel; }
    bool CheckCollisionPointRec(Vector2 point, Rectangle box)
    { return point.x >= box.x && point.x < box.x + box.width && point.y >= box.y && point.y < box.y + box.height; }
}

namespace ui
{
    int measure(Face, const char *text, int size)
    {
        int glyphs = 0;
        for (const auto *p = reinterpret_cast<const unsigned char *>(text); *p; ++p)
            if ((*p & 0xC0) != 0x80) ++glyphs;
        return glyphs * size * 3 / 5;
    }
    void text(Face, const char *text, int x, int y, int size, Color)
    { fixture::drawn.push_back({text, x, y, size}); }
    void icon(Icon, float, float, float, Color) {}
    void surface(Rectangle, float, Color, Color, Color, float) {}
}

namespace ps2pad
{
    void pollGamepads() {}
    GamepadState readHostGamepad() { return fixture::gamepad; }
}
namespace native_renderer::detail { bool vulkanActive() { return false; } }
namespace native_renderer
{
    Tuning *g_tuning = nullptr;
    Tuning &tuningFirst() { static Tuning value; g_tuning = &value; return value; }
    Tuning defaultTuning() { return {}; }
    const std::vector<TuningItem> &tuningItems()
    {
        static const std::vector<TuningItem> items = {
            {.key = "render_scale", .label = "Resolution", .labelPt = "Resolução", .help = "", .helpPt = "",
             .number = &Tuning::renderScale, .min = 0.5f, .max = 8.0f, .step = 0.5f, .quality = true},
            {.key = "fxaa", .label = "FXAA", .labelPt = "FXAA", .help = "", .helpPt = "",
             .toggle = &Tuning::fxaa, .quality = true},
            {.key = "cap30", .label = "Cap at 30 FPS", .labelPt = "Limitar a 30 FPS", .help = "", .helpPt = "",
             .toggle = &Tuning::frameCap30},
            {.key = "dbg_show_native", .label = "Show native picture", .labelPt = "Mostrar imagem nativa", .help = "", .helpPt = "",
             .toggle = &Tuning::showNative, .debug = true},
        };
        return items;
    }
    std::string tuningValueText(const TuningItem &item, bool)
    {
        if (item.toggle)
            return tuning().*item.toggle ? "On" : "Off";
        return std::to_string(tuning().*item.number);
    }
    bool tuningApplies(const TuningItem &) { return true; }
    const char *backendName() { return "OpenGL"; }
    bool shown() { return fixture::nativePicture; }
    void tuningStep(const TuningItem &item, int direction)
    {
        Tuning &values = tuning();
        if (item.toggle)
            values.*item.toggle = !(values.*item.toggle);
        else
            values.*item.number += direction * item.step;
    }
    void tuningChanged(const TuningItem &) {}
    int tuningChoices(const TuningItem &) { return 0; }
    void applyPreset(Tuning &, int) {}
    int matchingPreset(const Tuning &) { return kPresetCustom; }
    bool tuningRestore(const char *, float) { return false; }
}
namespace savestates
{
    void request(Action action, int slot) { assert(!fixture::working); fixture::requests.emplace_back(action, slot); }
    bool busy() { return fixture::working; }
    std::string status() { return fixture::working ? "Salvando estado..." : ""; }
    std::array<Slot, SlotCount> slots() { return fixture::stored; }
}

namespace fixture
{
    coop::Role coopRole = coop::Role::Off;
    bool coopConnected = false;
    int coopLeaves = 0;
}
namespace coop
{
    Role role() { return fixture::coopRole; }
    bool connected() { return fixture::coopConnected; }
    std::string peerName() { return fixture::coopConnected ? "Phone" : ""; }
    std::string localAddress() { return "192.168.0.10"; }
    void leave()
    {
        fixture::coopRole = Role::Off;
        fixture::coopConnected = false;
        ++fixture::coopLeaves;
    }
}

#include "../../PS2Recomp/ps2xRuntime/src/lib/host_menu.cpp"

namespace fixture
{
    int textWidth(const Text &text) { return ui::measure(ui::Face::Regular, text.value.c_str(), text.size); }
    void frame()
    {
        clock += 1.0 / 60.0;
        drawn.clear();
        hostmenu::update();
        hostmenu::draw(width, height);
        std::memset(keyPress, 0, sizeof(keyPress));
        mousePress = false;
    }
    void key(int key)
    {
        keys[key] = keyPress[key] = true; frame();
        keys[key] = false; frame();
    }
    void pad(int button)
    {
        gamepad.index = 0; gamepad.buttons[button] = true; frame();
        gamepad.buttons[button] = false; frame();
    }
    void click(Rectangle rectangle)
    { pointer = {rectangle.x + rectangle.width / 2, rectangle.y + rectangle.height / 2}; mousePress = true; frame(); frame(); }
    Rectangle action(int item)
    {
        for (const auto &row : hostmenu::g_rowRects)
            if (row.item == item) return row.area;
        assert(false && "missing action rectangle"); return {};
    }
    void textBounds()
    {
        for (const auto &text : drawn)
        {
            if (text.x < 0 || text.y < 0 || text.x + textWidth(text) > width || text.y + text.size > height)
            {
                std::fprintf(stderr, "text outside %dx%d: %s (%d,%d,%d)\n", width, height, text.value.c_str(), text.x, text.y, text.size);
                assert(false);
            }
        }
    }

    void bounds()
    {
        textBounds();
        for (const auto &rectangle : hostmenu::g_tabRects)
            assert(rectangle.x >= 0 && rectangle.y >= 0 && rectangle.x + rectangle.width <= width && rectangle.y + rectangle.height <= height);
        for (const auto &hit : hostmenu::g_rowRects)
        {
            const Rectangle &rectangle = hit.area;
            assert(rectangle.x >= 0 && rectangle.y >= 0 && rectangle.x + rectangle.width <= width && rectangle.y + rectangle.height <= height);
        }
    }

    void rowColumns()
    {
        for (const auto &hit : hostmenu::g_rowRects)
        {
            const Rectangle &rectangle = hit.area;
            std::vector<Text> row;
            for (const auto &text : drawn)
                if (!text.value.empty() && text.y >= rectangle.y && text.y < rectangle.y + rectangle.height &&
                    text.x >= rectangle.x && text.x < rectangle.x + rectangle.width)
                {
                    assert(text.x + textWidth(text) <= rectangle.x + rectangle.width);
                    row.push_back(text);
                }
            std::sort(row.begin(), row.end(), [](const Text &a, const Text &b) { return a.x < b.x; });
            for (size_t i = 1; i < row.size(); ++i)
                assert(row[i - 1].x + textWidth(row[i - 1]) <= row[i].x);
        }
    }

    void pageControls()
    {
        auto &values = native_renderer::tuning();
        const auto defaults = native_renderer::defaultTuning();
        width = 1280; height = 720; nativePicture = true;
        key(KEY_F1);

        // The resolution slider: press on the line, drag past its end, release.
        click(hostmenu::g_tabRects[hostmenu::kQualityTab]);
        const Rectangle track = hostmenu::g_rowRects[0].track;
        mouseHeld = true;
        click({track.x, track.y, 0, track.height});
        assert(values.renderScale == 0.5f);
        pointer.x = track.x + track.width * 3; frame();
        assert(values.renderScale == 8.0f);
        mouseHeld = false; frame();
        pointer.x = track.x; frame();
        assert(values.renderScale == 8.0f);
        // A click on the name only selects it.
        click({track.x - 60, track.y, 0, track.height});
        assert(values.renderScale == 8.0f && hostmenu::g_item == 0);

        // Held for a second, a direction repeats.
        keys[KEY_LEFT] = true;
        for (int i = 0; i < 60; ++i) frame();
        keys[KEY_LEFT] = false; frame();
        assert(values.renderScale < 5.0f);

        // Resetting this page leaves the others alone.
        values.fxaa = true; values.frameCap30 = true;
        click(action(2));
        assert(values.renderScale == defaults.renderScale && values.fxaa == defaults.fxaa && values.frameCap30);
        values.frameCap30 = false;

        // The left arrow of a choice goes back, the rest of the row forward.
        click(hostmenu::g_tabRects[hostmenu::kDisplayTab]);
        hostmenu::settings().screenMode = hostmenu::kScreenStretch;
        const auto name = [](int item) { Rectangle area = action(item); area.width /= 4; return area; };
        click(hostmenu::g_rowRects[0].previous);
        assert(hostmenu::settings().screenMode == hostmenu::kScreenFit);
        click(name(0));
        assert(hostmenu::settings().screenMode == hostmenu::kScreenStretch);

        // The counter's place, reached with the wheel; it follows the switch above it.
        const auto visible = [](int item) {
            return std::any_of(hostmenu::g_rowRects.begin(), hostmenu::g_rowRects.end(), [item](const auto &row) { return row.item == item; });
        };
        assert(!visible(9));
        wheel = -1; for (int i = 0; i < 12; ++i) frame();
        wheel = 0; frame();
        assert(visible(9) && !visible(0));
        const auto place = [](std::string text) {
            drawn.clear();
            hostmenu::drawStatus("30 + 30", text, width, height);
            return drawn;
        };
        assert(place("").at(0).value == "30 + 30 FPS" && place("").at(0).x < width / 4 && place("").at(0).y < height / 4);
        assert(place("saved").at(1).x > place("saved").at(0).x); // the message goes beside it
        frame();
        click(name(8));
        assert(hostmenu::g_fpsPosition == hostmenu::kFpsTopRight && place("").at(0).x > width / 2);
        for (int position = 0; position < hostmenu::kFpsPositionCount; ++position)
        {
            hostmenu::g_fpsPosition = position;
            place("saved"); textBounds();
        }
        hostmenu::g_fpsPosition = hostmenu::kFpsTopLeft;
        hostmenu::settings().showFps = false; frame();
        click(name(8));
        assert(hostmenu::g_fpsPosition == hostmenu::kFpsTopLeft);
        hostmenu::settings().showFps = true;

        // Quitting from the side of the menu asks first.
        click(hostmenu::g_quitRect);
        assert(hostmenu::g_quitConfirm && !hostmenu::quitRequested());
        key(KEY_BACKSPACE);
        click(hostmenu::g_resumeRect);
        assert(!hostmenu::isOpen());
    }

    void rendererCapabilities()
    {
        auto &values = native_renderer::tuning();
        values.renderScale = 2.5f;
        values.showNative = false;
        nativePicture = false;
        hostmenu::settings().screenMode = hostmenu::kScreenFit;
        key(KEY_F1);
        click(hostmenu::g_tabRects[hostmenu::kQualityTab]);
        key(KEY_ENTER);  // Native resolution
        click(action(2));  // Reset to defaults
        assert(values.renderScale == 2.5f && !values.showNative);
        click(action(1));  // FXAA applies to the GS picture
        assert(values.fxaa && values.renderScale == 2.5f);
        click(hostmenu::g_tabRects[hostmenu::kDisplayTab]);
        const bool generation = hostmenu::settings().frameGeneration;
        click(action(5));  // Frame generation needs the native picture
        assert(hostmenu::settings().frameGeneration == generation);
        click(action(6));  // The 30 FPS limit does not
        assert(values.frameCap30);
        click(hostmenu::g_tabRects[hostmenu::kDebugTab]);
        key(KEY_ENTER);
        assert(!values.showNative);

        click(hostmenu::g_tabRects[hostmenu::kDisplayTab]);
        key(KEY_LEFT);
        assert(hostmenu::settings().screenMode == hostmenu::kScreenInteger);
        hostmenu::settings().screenMode = hostmenu::kScreenFit;
        hostmenu::enableWidescreen();
        key(KEY_LEFT);
        assert(hostmenu::settings().screenMode == hostmenu::kScreenWidescreen);

        // A supported USA session must be able to return from GS to native rendering.
#ifdef _WIN32
        const int envResult = _putenv_s("SOTC_NATIVE", "1");
#else
        const int envResult = setenv("SOTC_NATIVE", "1", 1);
#endif
        assert(envResult == 0);
        click(hostmenu::g_tabRects[hostmenu::kDebugTab]);
        click(action(0));
        assert(values.showNative);
        nativePicture = true;
        click(hostmenu::g_tabRects[hostmenu::kQualityTab]);
        key(KEY_RIGHT);
        assert(values.renderScale == 3.0f);
        key(KEY_F1);
    }
}

int main()
{
    using namespace fixture;
    hostmenu::settings().fullscreen = true;
    hostmenu::settings().screenMode = hostmenu::kScreenStretch;
    hostmenu::settings().language = 1;
    key(KEY_F1);
    assert(hostmenu::isOpen());
    for (int i = 0; i < 3; ++i) key(KEY_E);
    assert(hostmenu::g_tab == hostmenu::kStatesTab);
    assert(hostmenu::g_rowRects.size() == 18);
    const auto xboxHints = [] {
        return std::any_of(drawn.begin(), drawn.end(), [](const auto &text) { return text.value == "LB"; });
    };
    assert(!xboxHints());
    promptStyle = desktop_input::PromptStyle::Xbox;
    frame(); assert(xboxHints());
    promptStyle = desktop_input::PromptStyle::Keyboard;
    const auto contains = [](const char *value) {
        return std::any_of(drawn.begin(), drawn.end(), [value](const auto &text) { return text.value == value; });
    };
    frame(); assert(!xboxHints() && contains("Enter") && contains("Setas") && contains("Clique"));
    key(KEY_H);
    assert(hostmenu::g_help && contains("Backspace"));
    key(KEY_BACKSPACE);
    assert(!hostmenu::g_help);
    key(KEY_ENTER);
    assert(requests.size() == 1 && requests.back() == std::make_pair(savestates::Action::Save, 0));
    stored[0] = {true, 64u * 1024u * 1024u, "01/11 12:34:56"};
    key(KEY_ENTER);
    assert(hostmenu::g_stateConfirm && !hostmenu::g_stateConfirmYes);
    key(KEY_ENTER); // default Cancel
    assert(!hostmenu::g_stateConfirm && requests.size() == 1);
    key(KEY_ENTER); key(KEY_RIGHT); key(KEY_ENTER);
    assert(requests.size() == 2 && requests.back().first == savestates::Action::Save);
    key(KEY_RIGHT); key(KEY_ENTER);
    assert(hostmenu::g_stateConfirm && requests.size() == 2);
    key(KEY_BACKSPACE);
    assert(hostmenu::isOpen() && !hostmenu::g_stateConfirm && requests.size() == 2);
    key(KEY_ENTER); key(KEY_RIGHT); key(KEY_ENTER);
    assert(requests.size() == 3 && requests.back().first == savestates::Action::Load);
    key(KEY_RIGHT); key(KEY_ENTER); key(KEY_F1);
    assert(!hostmenu::isOpen() && !hostmenu::g_stateConfirm && requests.size() == 3);
    key(KEY_F1); key(KEY_ENTER); key(KEY_RIGHT); key(KEY_ENTER);
    assert(requests.size() == 4 && requests.back().first == savestates::Action::Delete);
    // Up/down selects slots; left/right selects the action within one slot.
    for (int i = 0; i < 5; ++i) pad(GAMEPAD_BUTTON_LEFT_FACE_DOWN);
    assert(hostmenu::g_item / 3 == 5);
    pad(GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
    assert(!hostmenu::g_stateConfirm && requests.size() == 4); // empty delete
    pad(GAMEPAD_BUTTON_LEFT_FACE_RIGHT); // wraps Delete -> Save
    pad(GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
    assert(requests.size() == 5 && requests.back() == std::make_pair(savestates::Action::Save, 5));
    // Mouse controls and modal buttons use the rendered hit rectangles.
    click(action(1));
    assert(hostmenu::g_stateConfirm);
    click(hostmenu::g_stateConfirmRects[0]);
    assert(requests.size() == 5 && !hostmenu::g_stateConfirm);
    click(action(1)); click(hostmenu::g_stateConfirmRects[1]);
    assert(requests.size() == 6 && requests.back() == std::make_pair(savestates::Action::Load, 0));
    working = true;
    click(action(0));
    assert(requests.size() == 6 && !hostmenu::g_stateConfirm);
    working = false;
    key(KEY_H); assert(hostmenu::g_help); key(KEY_BACKSPACE); assert(!hostmenu::g_help);
    for (const int language : {1, 2})
        for (const auto &[w, h] : {std::pair{640, 480}, std::pair{1024, 768}, std::pair{1920, 1080}})
        {
            hostmenu::settings().language = language; width = w; height = h;
            frame(); bounds();
            click(action(1)); assert(hostmenu::g_stateConfirm); bounds();
            key(KEY_BACKSPACE);
        }
    assert(hostmenu::settings().fullscreen.load());
    assert(hostmenu::settings().screenMode.load() == hostmenu::kScreenStretch);
    assert(!hostmenu::quitRequested());
    key(KEY_F1); assert(!hostmenu::isOpen());
    std::puts("PASS: state slots, keyboard/gamepad/mouse, confirmations, busy guard, PT/EN bounds and fullscreen preservation");

    const hostmenu::Row generation{hostmenu::Row::Setting, hostmenu::kFrameGeneration};
    hostmenu::settings().frameGeneration = true;
    nativePicture = false;
    assert(!hostmenu::rowEnabled(generation) && !std::strcmp(hostmenu::rowHelp(generation), "Requires native renderer"));
    hostmenu::change(hostmenu::kFrameGeneration, 1);
    assert(hostmenu::settings().frameGeneration.load());
    nativePicture = true;
    assert(hostmenu::rowEnabled(generation) && hostmenu::valueText(hostmenu::kFrameGeneration) == "2x");
    for (const char *next : {"3x", "4x", "", "2x"})
    {
        hostmenu::change(hostmenu::kFrameGeneration, 1);
        assert(hostmenu::settings().frameGeneration.load() == (*next != 0));
        if (*next) assert(hostmenu::valueText(hostmenu::kFrameGeneration) == next);
    }
    hostmenu::change(hostmenu::kFrameGeneration, -1);
    assert(hostmenu::frameGenerationFactor() == 1);
    hostmenu::setFrameGeneration(1); // saved by v1.2.45 or older
    assert(hostmenu::frameGenerationFactor() == 2);
    hostmenu::setFrameGeneration(0);
    std::puts("PASS: compatibility renderer reports generation unavailable and preserves the native preference");

    // System > Multiplayer shows the session and leaves it on a second confirm.
    assert(hostmenu::valueText(hostmenu::kMultiplayer) == "Off");
    hostmenu::change(hostmenu::kMultiplayer, 1);
    assert(coopLeaves == 0 && hostmenu::valueText(hostmenu::kMultiplayer) == "Off");
    coopRole = coop::Role::Host;
    assert(hostmenu::valueText(hostmenu::kMultiplayer) == "Hosting 192.168.0.10");
    coopConnected = true;
    assert(hostmenu::valueText(hostmenu::kMultiplayer) == "Hosting: Phone");
    hostmenu::change(hostmenu::kMultiplayer, 1);
    assert(coopLeaves == 0 && hostmenu::valueText(hostmenu::kMultiplayer) == "Confirm again to leave");
    hostmenu::change(hostmenu::kMultiplayer, 1);
    assert(coopLeaves == 1 && hostmenu::valueText(hostmenu::kMultiplayer) == "Off");
    coopRole = coop::Role::Guest;
    assert(hostmenu::valueText(hostmenu::kMultiplayer) == "Connecting");
    coopConnected = true;
    assert(hostmenu::valueText(hostmenu::kMultiplayer) == "Joined: Phone");
    coopRole = coop::Role::Off;
    coopConnected = false;
    std::puts("PASS: System > Multiplayer shows the LAN session and leaves it after a second confirm");

    pageControls();
    std::puts("PASS: sliders follow the mouse and a held key, arrows step back, the wheel scrolls and a page resets alone");

    rendererCapabilities();
    std::puts("PASS: F1 checks GS controls and restores USA widescreen and native presentation");

    key(KEY_F1);
    hostmenu::g_stateConfirm = false;
    hostmenu::g_help = false;
    nativePicture = false;
    for (const int language : {1, 2})
        for (const auto &[w, h] : {std::pair{640, 480}, std::pair{1024, 720}, std::pair{640, 1080}, std::pair{1920, 1080}})
            for (const int tab : {hostmenu::kQualityTab, hostmenu::kEffectsTab, hostmenu::kDisplayTab, hostmenu::kSystemTab, hostmenu::kDebugTab})
            {
                hostmenu::settings().language = language; width = w; height = h;
                hostmenu::g_tab = tab;
                for (int selected = 0; selected < hostmenu::itemCount(tab); ++selected)
                {
                    hostmenu::g_item = selected;
                    hostmenu::g_revealItem = true;
                    frame(); rowColumns();
                }
            }
    std::puts("PASS: settings labels and values stay inside separate columns in PT/EN and narrow/tall windows");

    key(KEY_F1);
    const auto select = GAMEPAD_BUTTON_MIDDLE_LEFT, start = GAMEPAD_BUTTON_MIDDLE_RIGHT;
    const auto l3 = GAMEPAD_BUTTON_LEFT_THUMB, r3 = GAMEPAD_BUTTON_RIGHT_THUMB;
    const auto cross = GAMEPAD_BUTTON_RIGHT_FACE_DOWN, circle = GAMEPAD_BUTTON_RIGHT_FACE_RIGHT;
    const auto hold = [](int button, bool down) { gamepad.buttons[button] = down; frame(); };

    hold(start, true);
    assert(!hostmenu::isOpen());
    hold(select, true);
    assert(hostmenu::isOpen() && hostmenu::g_open && hostmenu::inputBlocked());
    frame();
    assert(hostmenu::isOpen());
    hold(start, false);
    assert(hostmenu::isOpen()); // releasing one half neither repeats nor closes
    hold(select, false);
    assert(hostmenu::isOpen());
    hold(select, true);
    assert(hostmenu::isOpen());
    hold(start, true);
    assert(!hostmenu::isOpen() && hostmenu::inputBlocked());
    hold(select, false);
    hold(select, true); // the same chord remains latched until both release
    assert(!hostmenu::isOpen() && hostmenu::inputBlocked());
    hold(select, false);
    hold(start, false);
    assert(!hostmenu::inputBlocked());

    pad(select);
    assert(!hostmenu::isOpen());
    pad(select);
    assert(hostmenu::isOpen()); // previous double-tap shortcut
    pad(select);
    assert(!hostmenu::isOpen());
    frame();
    assert(!hostmenu::inputBlocked());

    hold(cross, true); // a held confirm cannot act on a newly opened modal
    key(KEY_F3);
    assert(hostmenu::isOpen() && hostmenu::inputBlocked() && !hostmenu::g_open);
    assert(!hostmenu::g_quitConfirmYes && !hostmenu::quitRequested());
    hold(cross, false);
    const auto previousRequests = requests.size();
    key(KEY_F5); key(KEY_F8);
    assert(requests.size() == previousRequests);
    key(KEY_ENTER);
    assert(!hostmenu::isOpen() && !hostmenu::inputBlocked() && !hostmenu::quitRequested());

    key(KEY_F3);
    keys[KEY_ESCAPE] = keyPress[KEY_ESCAPE] = true;
    frame(); frame();
    assert(!hostmenu::isOpen() && hostmenu::inputBlocked());
    keys[KEY_ESCAPE] = false; frame();
    assert(!hostmenu::inputBlocked());

    key(KEY_F3);
    mouseHeld = true;
    click(hostmenu::g_quitConfirmRects[0]);
    assert(!hostmenu::isOpen() && hostmenu::inputBlocked());
    mouseHeld = false; frame();
    assert(!hostmenu::inputBlocked());

    hold(l3, true);
    assert(!hostmenu::isOpen());
    hold(r3, true);
    assert(hostmenu::isOpen() && hostmenu::inputBlocked());
    hold(circle, true);
    assert(!hostmenu::isOpen() && hostmenu::inputBlocked());
    hold(circle, false);
    hold(l3, false);
    hold(l3, true);
    assert(!hostmenu::isOpen() && hostmenu::inputBlocked());
    hold(l3, false);
    hold(r3, false);
    assert(!hostmenu::inputBlocked() && !hostmenu::quitRequested());

    key(KEY_F1);
    key(KEY_F3);
    assert(hostmenu::g_open && hostmenu::g_quitConfirm);
    key(KEY_ESCAPE);
    assert(hostmenu::g_open && !hostmenu::g_quitConfirm);
    key(KEY_F1);

    for (const int language : {1, 2})
        for (const auto &[w, h] : {std::pair{320, 200}, std::pair{640, 480}, std::pair{1920, 1080}})
        {
            hostmenu::settings().language = language; width = w; height = h;
            key(KEY_F3);
            for (const auto &button : hostmenu::g_quitConfirmRects)
                assert(button.x >= 0 && button.y >= 0 && button.x + button.width <= width && button.y + button.height <= height);
            textBounds();
            click(hostmenu::g_quitConfirmRects[0]);
            assert(!hostmenu::isOpen() && !hostmenu::quitRequested());
        }

    for (const bool useMouse : {true, false})
    {
        key(KEY_F3);
        if (useMouse)
            click(hostmenu::g_quitConfirmRects[1]);
        else
        {
            pad(GAMEPAD_BUTTON_LEFT_FACE_RIGHT);
            pad(cross);
        }
        assert(hostmenu::quitRequested());
        hostmenu::g_quit = false;
        hostmenu::g_quitConfirm = false;
    }
    std::puts("PASS: F3 and mapped controller chords, safe release, keyboard/gamepad/mouse confirmation and PT/EN bounds");
}
