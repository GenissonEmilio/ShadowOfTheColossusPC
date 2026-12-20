// Actual menu implementation with deterministic host events, no ROM/window.
#include "raylib.h"
#include "runtime/desktop_input.h"
#include "runtime/state_manager.h"
#include "runtime/native_tuning.h"
#include "runtime/ps2_pad.h"
#include "runtime/coop.h"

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
    int mouseHints = 0;
    int width = 1024, height = 768;
    double clock = 0;
    desktop_input::PromptStyle promptStyle = desktop_input::PromptStyle::PlayStation;
}

namespace desktop_input
{
    PromptProfile prompts() { return {fixture::promptStyle}; }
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
    void DrawRectangleRec(Rectangle, Color) {}
    int MeasureText(const char *text, int size)
    {
        int glyphs = 0;
        for (const auto *p = reinterpret_cast<const unsigned char *>(text); *p; ++p)
            if ((*p & 0xC0) != 0x80) ++glyphs;
        return glyphs * size * 3 / 5;
    }
    void DrawText(const char *text, int x, int y, int size, Color)
    { fixture::drawn.push_back({text, x, y, size}); }
    void DrawRectangle(int, int, int, int, Color) {}
    void DrawRectangleRounded(Rectangle, float, int, Color color)
    { fixture::mouseHints += color.r == 255 && color.g == 198 && color.b == 91; }
    void DrawCircle(int, int, float, Color) {}
    bool CheckCollisionPointRec(Vector2 point, Rectangle box)
    { return point.x >= box.x && point.x < box.x + box.width && point.y >= box.y && point.y < box.y + box.height; }
}

namespace ps2pad
{
    void pollGamepads() {}
    GamepadState readHostGamepad() { return fixture::gamepad; }
}
namespace native_renderer
{
    Tuning *g_tuning = nullptr;
    Tuning &tuningFirst() { static Tuning value; g_tuning = &value; return value; }
    Tuning defaultTuning() { return {}; }
    const std::vector<TuningItem> &tuningItems()
    {
        static const std::vector<TuningItem> items = {
            {.key = "render_scale", .label = "Resolution", .labelPt = "Resolução", .help = "", .helpPt = "",
             .number = &Tuning::renderScale, .step = 0.5f, .quality = true},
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
    void frame()
    {
        clock += 1.0 / 60.0;
        drawn.clear();
        mouseHints = 0;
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
        for (const auto &[rectangle, value] : hostmenu::g_rowRects)
            if (value == item) return rectangle;
        assert(false && "missing action rectangle"); return {};
    }
    void textBounds()
    {
        for (const auto &text : drawn)
        {
            if (text.x < 0 || text.y < 0 || text.x + MeasureText(text.value.c_str(), text.size) > width || text.y + text.size > height)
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
        for (const auto &[rectangle, item] : hostmenu::g_rowRects)
        {
            (void)item;
            assert(rectangle.x >= 0 && rectangle.y >= 0 && rectangle.x + rectangle.width <= width && rectangle.y + rectangle.height <= height);
        }
    }

    void rowColumns()
    {
        for (const auto &[rectangle, item] : hostmenu::g_rowRects)
        {
            (void)item;
            std::vector<Text> row;
            for (const auto &text : drawn)
                if (!text.value.empty() && text.y >= rectangle.y && text.y < rectangle.y + rectangle.height &&
                    text.x >= rectangle.x && text.x < rectangle.x + rectangle.width)
                {
                    assert(text.x + MeasureText(text.value.c_str(), text.size) <= rectangle.x + rectangle.width);
                    row.push_back(text);
                }
            std::sort(row.begin(), row.end(), [](const Text &a, const Text &b) { return a.x < b.x; });
            for (size_t i = 1; i < row.size(); ++i)
                assert(row[i - 1].x + MeasureText(row[i - 1].value.c_str(), row[i - 1].size) <= row[i].x);
        }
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
        click(hostmenu::g_tabRects[hostmenu::kRendererTab]);
        pad(GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
        assert(values.frameCap30);
        click(hostmenu::g_tabRects[hostmenu::kDebugTab]);
        key(KEY_ENTER);
        assert(!values.showNative);

        click(hostmenu::g_tabRects[0]);
        key(KEY_DOWN);
        key(KEY_DOWN);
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
    for (int i = 0; i < 6; ++i) key(KEY_E);
    assert(hostmenu::g_tab == hostmenu::kStatesTab);
    assert(hostmenu::g_rowRects.size() == 18);
    const auto xboxHints = [] {
        return std::any_of(drawn.begin(), drawn.end(), [](const auto &text) { return text.value == "LB/RB"; });
    };
    assert(!xboxHints());
    promptStyle = desktop_input::PromptStyle::Xbox;
    frame(); assert(xboxHints());
    promptStyle = desktop_input::PromptStyle::Keyboard;
    const auto contains = [](const char *value) {
        return std::any_of(drawn.begin(), drawn.end(), [value](const auto &text) { return text.value == value; });
    };
    frame(); assert(!xboxHints() && contains("Enter") && contains("Setas") && mouseHints == 1);
    key(KEY_H);
    assert(hostmenu::g_help && contains("Backspace") && mouseHints == 0);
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

    hostmenu::settings().frameGeneration = true;
    nativePicture = false;
    assert(hostmenu::valueText(hostmenu::kFrameGeneration) == "Requires native renderer");
    hostmenu::change(hostmenu::kFrameGeneration, 1);
    assert(hostmenu::settings().frameGeneration.load());
    nativePicture = true;
    assert(hostmenu::valueText(hostmenu::kFrameGeneration) == "On");
    hostmenu::change(hostmenu::kFrameGeneration, 1);
    assert(!hostmenu::settings().frameGeneration.load());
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

    rendererCapabilities();
    std::puts("PASS: F1 checks GS controls and restores USA widescreen and native presentation");

    key(KEY_F1);
    hostmenu::g_stateConfirm = false;
    hostmenu::g_help = false;
    nativePicture = false; // long 'Requires native renderer' value
    for (const int language : {1, 2})
        for (const auto &[w, h] : {std::pair{640, 480}, std::pair{1024, 720}, std::pair{640, 1080}, std::pair{1920, 1080}})
            for (const int tab : {0, 1, 2, 3, 4, 5})
            {
                hostmenu::settings().language = language; width = w; height = h;
                hostmenu::g_tab = tab;
                for (int selected = 0; selected < hostmenu::itemCount(tab); ++selected)
                {
                    hostmenu::g_item = selected;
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
