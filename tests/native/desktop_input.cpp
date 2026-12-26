// Deterministic host events -> actual PS2 packets, including guest-thread reads.
#include "raylib.h"
#include <cassert>
#include <thread>
#include <chrono>
#include <cstring>
#include <fstream>
#include <cstdio>
#include "../../PS2Recomp/ps2xRuntime/src/lib/desktop_input.cpp"
#include "../../PS2Recomp/ps2xRuntime/src/lib/ps2_pad.cpp"
#include "../../game/overrides/sotc_bow_aim.h"
#include "../../game/overrides/sotc_button_prompts.h"
#include "../../game/overrides/sotc_option_input.h"

namespace fixture {
    bool keys[512]{}, mouse[8]{}, focused = true, menu = false, cursor = false;
    Vector2 delta{};
    float wheel = 0.0f;
    float dt = 1.0f/60.0f;
    ps2pad::GamepadState physical[GLFW_JOYSTICK_LAST + 1];
    const char *padNames[GLFW_JOYSTICK_LAST + 1]{
        "Controller", "Wireless Controller", "Sony virtual controller", "Controller",
        "Wireless Controller Touchpad", "Wireless Controller",
    };
    const char *padGuids[GLFW_JOYSTICK_LAST + 1]{
        "", "050000004c050000e60c000000010000", "030000005e0400008e02000014010000", "",
    };
    const char *mappingNames[GLFW_JOYSTICK_LAST + 1]{
        "Generic pad", "Generic pad", "Sony DualShock 4", "Sony DualShock 3",
    };
    int exitKey = KEY_ESCAPE;
    unsigned mappingUpdates = 0;
    const auto host = std::this_thread::get_id();
    void onHost() { assert(std::this_thread::get_id() == host); }
    void clear() { std::memset(keys, 0, sizeof(keys)); std::memset(mouse, 0, sizeof(mouse)); delta = {}; wheel = 0.0f; }
    void poll() { ps2pad::pollGamepads(); desktop_input::poll(menu); }
    void neutral() { clear(); poll(); }
    uint16_t packet(uint8_t (&data)[32]) {
        std::thread guest([&] { PSPadBackend pad; assert(pad.readState(0,0,data,32)); });
        guest.join();
        return ~(uint16_t(data[2]) | uint16_t(data[3])<<8);
    }
}
extern "C" {
bool IsKeyDown(int key) { fixture::onHost(); return fixture::keys[key]; }
bool IsMouseButtonDown(int button) { fixture::onHost(); return fixture::mouse[button]; }
bool IsWindowFocused() { fixture::onHost(); return fixture::focused; }
bool IsWindowReady() { fixture::onHost(); return true; }
int glfwUpdateGamepadMappings(const char *) {
    fixture::onHost();
    ++fixture::mappingUpdates;
    return GLFW_TRUE;
}
int glfwGetGamepadState(int slot, GLFWgamepadstate *state)
{
    fixture::onHost();
    const auto &pad = fixture::physical[slot];
    if (pad.index < 0) return GLFW_FALSE;
    state->buttons[GLFW_GAMEPAD_BUTTON_A] = pad.buttons[GAMEPAD_BUTTON_RIGHT_FACE_DOWN];
    state->buttons[GLFW_GAMEPAD_BUTTON_Y] = pad.buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP];
    state->buttons[GLFW_GAMEPAD_BUTTON_BACK] = pad.buttons[GAMEPAD_BUTTON_MIDDLE_LEFT];
    state->buttons[GLFW_GAMEPAD_BUTTON_START] = pad.buttons[GAMEPAD_BUTTON_MIDDLE_RIGHT];
    state->buttons[GLFW_GAMEPAD_BUTTON_LEFT_THUMB] = pad.buttons[GAMEPAD_BUTTON_LEFT_THUMB];
    state->buttons[GLFW_GAMEPAD_BUTTON_RIGHT_THUMB] = pad.buttons[GAMEPAD_BUTTON_RIGHT_THUMB];
    std::copy_n(pad.axes, GLFW_GAMEPAD_AXIS_LAST + 1, state->axes);
    return GLFW_TRUE;
}
const char *glfwGetJoystickName(int slot) { fixture::onHost(); return fixture::padNames[slot]; }
const char *glfwGetGamepadName(int slot) { fixture::onHost(); return fixture::mappingNames[slot]; }
const char *glfwGetJoystickGUID(int slot) { fixture::onHost(); return fixture::padGuids[slot]; }
void SetExitKey(int key) { fixture::exitKey = key; }
void DisableCursor() { fixture::onHost(); fixture::cursor = true; }
void EnableCursor() { fixture::onHost(); fixture::cursor = false; }
Vector2 GetMouseDelta() { fixture::onHost(); return fixture::delta; }
float GetMouseWheelMove() { fixture::onHost(); return fixture::wheel; }
float GetFrameTime() { fixture::onHost(); return fixture::dt; }
double GetTime() { return 0; }
}
namespace hostmenu { bool inputBlocked() { return fixture::menu; } }

void testPromptAtlas()
{
    using namespace desktop_input;
    auto profile = prompts();
    profile.style = PromptStyle::Keyboard;
    assert(profile.code(Control::Attack) == KEY_B);
    assert(profile.code(Control::Grab) == -4);
    assert(profile.code(Control::Start) == KEY_Y);

    constexpr uint64_t sourceId = 0x0400000001123456ull;
    const auto keyboardId = sotc_button_prompts::textureKey(sourceId, profile.variant());
    const auto fadedId = sotc_button_prompts::textureKey(sourceId ^ 31, profile.variant());
    const auto xboxId = sotc_button_prompts::textureKey(sourceId, 1);
    assert(keyboardId != sourceId && keyboardId != xboxId && keyboardId != fadedId);
    assert(sotc_button_prompts::textureKey(sourceId, 0) == sourceId);
    assert(sotc_button_prompts::textureKey(sourceId, profile.variant()) == keyboardId);

    std::array<uint8_t, 128 * 128 * 4> source;
    source.fill(23);
    auto painted = source;
    sotc_button_prompts::apply(painted.data(), painted.size(), profile);
    assert(painted != source);
    assert(std::equal(painted.begin() + (128 * 80 * 4), painted.end(), source.begin() + (128 * 80 * 4)));
    for (size_t i = 3; i < painted.size(); i += 4) assert(painted[i] == 23 || painted[i] == 0);
    // The map samples the stick artwork separately from its adjacent labels.
    bool leftClickPainted = false, rightClickPainted = false;
    for (int y = 59; y < 77; ++y)
        for (int x = 0; x < 74; ++x) {
            const auto pixel = 4 * (128 * y + x);
            const bool leftLabel = x >= 18 && x < 35 && y >= 63 && y < 74;
            const bool rightLabel = x >= 54 && x < 72 && y >= 63 && y < 74;
            if (leftLabel) leftClickPainted |= painted[pixel] == 254;
            else if (rightLabel) rightClickPainted |= painted[pixel] == 254;
            else assert(std::equal(painted.begin() + pixel, painted.begin() + pixel + 4, source.begin() + pixel));
        }
    assert(leftClickPainted && rightClickPainted);
    // A remap changes the attack cell and its cache identity; other cells round-trip.
    profile.codes[static_cast<size_t>(Control::Attack)] = MOUSE_BUTTON_LEFT - 1;
    assert(sotc_button_prompts::textureKey(sourceId, profile.variant()) != keyboardId);
    auto remapped = source;
    sotc_button_prompts::apply(remapped.data(), remapped.size(), profile);
    assert(remapped != painted);
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x)
            if (x < 60 || x >= 79 || y < 20 || y >= 38)
                assert(std::equal(&remapped[(128 * y + x) * 4], &remapped[(128 * y + x) * 4] + 4, &painted[(128 * y + x) * 4]));

    // All primary mouse buttons use the same shell with a distinct lit region.
    const std::array<uint8_t, 4> selected{255, 198, 91, 23};
    const auto lit = [&](const auto &pixels, int x, int y) {
        return std::equal(selected.begin(), selected.end(), &pixels[(128 * y + x) * 4]);
    };
    for (int button : {MOUSE_BUTTON_LEFT, MOUSE_BUTTON_RIGHT, MOUSE_BUTTON_MIDDLE}) {
        profile.codes[static_cast<size_t>(Control::Attack)] = -(button + 1);
        remapped = source;
        sotc_button_prompts::apply(remapped.data(), remapped.size(), profile);
        assert(lit(remapped, 66, 24) == (button == MOUSE_BUTTON_LEFT));
        assert(lit(remapped, 72, 24) == (button == MOUSE_BUTTON_RIGHT));
        assert(lit(remapped, 69, 24) == (button == MOUSE_BUTTON_MIDDLE));
    }
    // A middle button in a 6-pixel movement cell retains the highlighted wheel.
    profile.codes[static_cast<size_t>(Control::MoveUp)] = -(MOUSE_BUTTON_MIDDLE + 1);
    remapped = source;
    sotc_button_prompts::apply(remapped.data(), remapped.size(), profile);
    assert(lit(remapped, 88, 21));
    profile.style = PromptStyle::PlayStation;
    sotc_button_prompts::apply(remapped.data(), remapped.size(), profile);
    assert(remapped != source);
    auto original = source;
    sotc_button_prompts::apply(original.data(), original.size(), profile);
    assert(original == source);
    profile.style = PromptStyle::Xbox;
    sotc_button_prompts::apply(original.data(), original.size(), profile);
    assert(original != source);
}

template <const sotc_bow_aim::Edition &edition>
void testBowAim(uint32_t swordConfiguration)
{
    using namespace fixture;
    constexpr uint32_t sight = 32;
    alignas(uint32_t) uint8_t ram[64]{};
    sotc_bow_aim::original<edition> = [](uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = GPR_U32(ctx, 31);
    };
    const auto check = [&](uint32_t flags, uint32_t configuration, uint32_t caller, bool mouseAims)
    {
        std::memcpy(ram + sight, &flags, sizeof(flags));
        std::memcpy(ram + sight + 8, &configuration, sizeof(configuration));
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, sight);
        SET_GPR_U32(&ctx, 31, caller);
        ctx.f[12] = 500.0f;
        ctx.f[13] = 0.25f;
        ctx.f[14] = -0.75f;
        std::thread guest([&] { sotc_bow_aim::updateSight<edition>(ram, &ctx, nullptr); });
        guest.join();
        assert(ctx.pc == caller && ctx.f[12] == 500.0f);
        assert(ctx.f[13] == (mouseAims ? 1.0f : 0.25f));
        assert(ctx.f[14] == (mouseAims ? -1.0f : -0.75f));
    };
    neutral();
    delta = {32.0f, -32.0f};
    poll();
    check(1, edition.bowConfiguration, edition.returnAddress, true);
    check(0, edition.bowConfiguration, edition.returnAddress, false);
    check(1, swordConfiguration, edition.returnAddress, false);
    check(1, edition.bowConfiguration, edition.returnAddress + 4, false);
    desktop_input::resetAfterStateLoad();
    check(1, edition.bowConfiguration, edition.returnAddress, false);
    neutral();
    neutral();
    delta = {32.0f, -32.0f};
    poll();
    check(1, edition.bowConfiguration, edition.returnAddress, true);
    menu = true;
    poll();
    check(1, edition.bowConfiguration, edition.returnAddress, false);
    menu = false;
    neutral();
    check(1, edition.bowConfiguration, edition.returnAddress, false);
}

template <const sotc_option_input::Edition &edition>
void testOptionInput()
{
    using namespace fixture;
    using namespace sotc_option_input;
    constexpr uint32_t menuObject = 0x100, layer = 0x200, descriptor = 0x300;
    std::vector<uint8_t> ram(edition.pad + 0x56);
    ram[menuObject + 8] = 0x21;
    Ps2FastWrite32(ram.data(), menuObject + 0x94, layer);
    Ps2FastWrite32(ram.data(), menuObject + 0x98, 1);
    Ps2FastWrite32(ram.data(), layer, descriptor);
    original<edition, false> = original<edition, true> = [](uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        ctx->pc = GPR_U32(ctx, 31);
    };
    horizontal<edition> = {};
    auto step = [&](uint64_t tick, uint32_t events = 0, uint32_t caller = 0, bool adjusting = false)
    {
        Ps2FastWrite32(ram.data(), menuObject + 0xA0, events);
        ps2_stats::vblanks.store(tick);
        R5900Context ctx{};
        SET_GPR_U32(&ctx, 4, menuObject);
        caller = caller ? caller : (adjusting ? edition.callerAdjust : edition.caller);
        SET_GPR_U32(&ctx, 31, caller);
        if (adjusting)
            dispatch<edition, true>(ram.data(), &ctx, nullptr);
        else
            dispatch<edition, false>(ram.data(), &ctx, nullptr);
        assert(ctx.pc == caller);
        return Ps2FastRead32(ram.data(), menuObject + 0xA0);
    };
    auto selectLayer = [&](std::string_view name)
    {
        Ps2FastWrite32(ram.data(), descriptor + 4, layerHash(name));
    };

    neutral();
    ram[edition.pad + 0x54] = 128;
    ram[edition.pad + 0x55] = 128;
    selectLayer("TITLE_TOP");
    keys[KEY_RIGHT] = true;
    poll();
    assert(step(1, 4) == 4);
    uint8_t packetData[32];
    assert(packet(packetData) == 0 && packetData[4] == 1); // right camera key still uses the right stick

    selectLayer("OPTION_TOP");
    assert(step(2, 0, edition.caller + 4) == 0);
    assert(step(3, 4) == 0x24);
    for (uint64_t tick = 4; tick < 27; ++tick)
    {
        selectLayer("TITLE_TOP"); // unrelated sprite menus dispatch in the same frame
        assert(step(tick) == 0);
        selectLayer("OPTION_TOP");
        assert(step(tick) == 0);
    }
    assert(step(27) == 0x20);
    for (uint64_t tick = 28; tick < 32; ++tick)
        assert(step(tick) == 0);
    assert(step(32) == 0x20);

    neutral();
    assert(step(33) == 0);
    delta = {100.0f, 0.0f};
    poll();
    assert(step(34) == 0);
    ram[edition.pad + 0x54] = 90; // drift
    assert(step(35) == 0);
    ram[edition.pad + 0x54] = 20;
    ram[edition.pad + 0x55] = 5; // predominantly vertical
    assert(step(36) == 0);
    ram[edition.pad + 0x55] = 128;
    assert(step(37, 0, 0, true) == 0x10);

    ram[edition.pad + 0x54] = 255;
    assert(step(38, 0x10, 0, true) == 0x10); // original D-pad event wins
    Ps2FastWrite32(ram.data(), edition.pad, 0x8000);
    assert(step(39) == 0);
    Ps2FastWrite32(ram.data(), edition.pad, 0);

    selectLayer("BUTTON_CONFIG");
    assert(step(40) == 0);
    selectLayer("SCR_POS_CURSOR");
    assert(step(41) == 0x20);
    menu = true;
    assert(step(42) == 0);
    menu = false;
    neutral();
}

int main(int argc, char **argv)
{
    using namespace fixture;
    using desktop_input::PromptStyle;
    const auto prompt = [] { return desktop_input::prompts().style; };
    assert(argc == 2 || (argc == 3 && std::strcmp(argv[2], "--stick-deadzones") == 0));
    unsetenv("PS2X_INPUT_SCRIPT");
    unsetenv("PS2X_DESKTOP_INPUT");
    unsetenv("SOTC_BUTTON_PROMPTS");
    unsetenv("PS2X_STICK_DEADZONE");
    unsetenv("PS2X_LEFT_STICK_DEADZONE");
    unsetenv("PS2X_RIGHT_STICK_DEADZONE");
    if (argc == 3) {
        setenv("PS2X_STICK_DEADZONE", "0.32", 1);
        setenv("PS2X_LEFT_STICK_DEADZONE", "0.10", 1);
        for (const char *invalid : {"nan", "inf", "junk", "0.2 junk"}) {
            setenv("PS2X_RIGHT_STICK_DEADZONE", invalid, 1);
            assert(readDeadZone("PS2X_RIGHT_STICK_DEADZONE", readDeadZone("PS2X_STICK_DEADZONE", 0.18f)) == 0.32f);
        }
        setenv("PS2X_RIGHT_STICK_DEADZONE", "0.50", 1);
        desktop_input::initialize();
        neutral();
        auto &pad = physical[0];
        pad.index = 0;
        pad.axes[GAMEPAD_AXIS_LEFT_X] = pad.axes[GAMEPAD_AXIS_LEFT_Y] = 0.29f;
        pad.axes[GAMEPAD_AXIS_RIGHT_X] = pad.axes[GAMEPAD_AXIS_RIGHT_Y] = 0.29f;
        uint8_t data[32];
        poll();
        packet(data);
        assert(data[6] == data[7] && data[6] > 128);
        assert(data[4] == 128 && data[5] == 128);
        pad.axes[GAMEPAD_AXIS_LEFT_X] = pad.axes[GAMEPAD_AXIS_LEFT_Y] = 0.06f;
        pad.axes[GAMEPAD_AXIS_RIGHT_X] = 1.0f;
        pad.axes[GAMEPAD_AXIS_RIGHT_Y] = 0.0f;
        poll();
        packet(data);
        assert(data[6] == 128 && data[7] == 128 && data[4] == 0 && data[5] == 128);
        std::puts("PASS: independent radial stick deadzones, legacy fallback and full range");
        return 0;
    }
    desktop_input::initialize();
    assert(exitKey == KEY_NULL); // Escape no longer closes the window.
    neutral();
    const auto initialMappingUpdates = mappingUpdates;
    assert(initialMappingUpdates > 0);
    assert(cursor);
    assert(prompt() == PromptStyle::PlayStation);
    uint8_t data[32];
    physical[0].index = 0;
    physical[0].axes[GAMEPAD_AXIS_LEFT_X] = physical[0].axes[GAMEPAD_AXIS_RIGHT_X] = 0.12f;
    poll();
    packet(data);
    assert(data[4] == 128 && data[6] == 128);
    physical[0] = {};
    for (const auto &binding : desktop_input::bindings) {
        neutral();
        if (binding.code < 0) mouse[-binding.code-1] = true;
        else keys[binding.code] = true;
        poll();
        auto pressed = packet(data);
        if (binding.bit) assert(pressed == binding.bit);
        else assert(pressed == 0);
    }
    neutral(); keys[KEY_W] = keys[KEY_D] = keys[KEY_SPACE] = true;
    mouse[0] = mouse[1] = true; poll();
    assert(packet(data) == (0x1000|0x8000|0x0800));
    assert(data[6] == 255 && data[7] == 1);
    neutral(); delta = {5, -5}; poll(); packet(data);
    auto rx = data[4], ry = data[5];
    assert(rx < 80 && ry < 80);
    dt = 1.0f/120.0f; delta = {2.5f,-2.5f}; poll(); packet(data);
    assert(data[4] == rx && data[5] == ry); // equal velocity at 60 / 120 Hz
    delta = {-2.5f, 0}; poll(); packet(data);
    assert(data[4] > 180 && data[5] == 128);
    // Each wheel notch is one weapon press, released before the next one.
    const auto wheelReads = [&](float notches, std::initializer_list<uint16_t> expected) {
        neutral(); wheel = notches; poll(); wheel = 0.0f;
        for (const auto bits : expected) { assert(packet(data) == bits); poll(); }
    };
    wheelReads(1.0f, {0x0080, 0x0080, 0x0080, 0, 0, 0, 0});
    wheelReads(-2.0f, {0x0020, 0x0020, 0x0020, 0, 0, 0, 0x0020, 0x0020, 0x0020, 0, 0, 0, 0});
    wheelReads(0.5f, {0, 0});
    wheelReads(0.5f, {0x0080, 0x0080, 0x0080, 0, 0, 0, 0});
    // Reversing drops the queued notches; F1 and loading drop them too.
    neutral(); wheel = 3.0f; poll(); assert(packet(data) == 0x0080);
    wheel = -1.0f; poll(); wheel = 0.0f;
    for (uint16_t bits : {0x0080, 0x0080, 0, 0, 0, 0x0020, 0x0020, 0x0020, 0, 0, 0, 0}) assert(packet(data) == bits);
    neutral(); wheel = 2.0f; poll(); wheel = 0.0f; menu = true; poll(); menu = false; poll(); poll();
    for (int i = 0; i < 8; ++i) assert(packet(data) == 0);
    neutral(); wheel = 2.0f; poll(); wheel = 0.0f; desktop_input::resetAfterStateLoad();
    for (int i = 0; i < 8; ++i) { poll(); assert(packet(data) == 0); }
    neutral();
    testBowAim<sotc_bow_aim::usa>(0x01465880u);
    testBowAim<sotc_bow_aim::pal>(0x014772E0u);
    testOptionInput<sotc_option_input::usa>();
    testOptionInput<sotc_option_input::pal>();
    // Rightward view movement is a negative guest orbit on all desktop inputs.
    for (int sign : {1, -1}) {
        neutral(); keys[sign > 0 ? KEY_RIGHT : KEY_LEFT] = true; poll(); packet(data);
        assert(data[4] == (sign > 0 ? 1 : 255) && data[5] == 128);
        neutral(); physical[0].index = 0;
        physical[0].axes[GAMEPAD_AXIS_RIGHT_X] = float(sign);
        physical[0].axes[GAMEPAD_AXIS_LEFT_X] = float(sign);
        poll(); packet(data);
        assert(data[4] == (sign > 0 ? 0 : 255) && data[5] == 128);
        assert(data[6] == (sign > 0 ? 255 : 0) && data[7] == 128);
        physical[0] = {};
    }
    neutral(); packet(data); assert(data[4] == 128 && data[5] == 128);
    // F1 releases the cursor and blocks attacks; held input cannot leak on close.
    mouse[0] = true; menu = true; poll(); assert(!cursor);
    assert(packet(data) == 0);
    menu = false; poll(); assert(cursor); assert(packet(data) == 0);
    neutral(); mouse[0] = true; poll(); assert(packet(data) == 0x8000);
    focused = false; poll(); assert(!cursor); assert(packet(data) == 0);
    focused = true; poll(); assert(packet(data) == 0);
    neutral();
    // Loading releases keyboard/mouse latches, including a held quickload key.
    mouse[0] = true; keys[KEY_F8] = true; poll();
    desktop_input::resetAfterStateLoad(); assert(packet(data) == 0);
    poll(); assert(packet(data) == 0); poll(); assert(packet(data) == 0);
    neutral(); mouse[0] = true; poll(); assert(packet(data) == 0x8000);
    for (int key : {KEY_F1, KEY_F3, KEY_F5, KEY_F8, KEY_F9, KEY_F11}) assert(!desktop_input::validCode(key));
    neutral();
    physical[0].index = 0;
    physical[0].buttons[GAMEPAD_BUTTON_MIDDLE_LEFT] = true;
    poll(); assert(packet(data) == 0x0001);
    physical[0].buttons[GAMEPAD_BUTTON_MIDDLE_RIGHT] = true;
    poll(); assert(packet(data) == 0);
    physical[0].buttons[GAMEPAD_BUTTON_MIDDLE_LEFT] = false;
    poll(); assert(packet(data) == 0x0008);
    physical[0].buttons[GAMEPAD_BUTTON_MIDDLE_RIGHT] = false;
    physical[0].buttons[GAMEPAD_BUTTON_LEFT_THUMB] = true;
    poll(); assert(packet(data) == 0x0002);
    physical[0].buttons[GAMEPAD_BUTTON_RIGHT_THUMB] = true;
    poll(); assert(packet(data) == 0);
    physical[0].buttons[GAMEPAD_BUTTON_LEFT_THUMB] = false;
    poll(); assert(packet(data) == 0x0004);
    physical[0] = {};
    neutral();
    // Camera keys still work with capture disabled, including remapped keys.
    std::ofstream(argv[1]) << "mouse_camera=0\ncamera_right=84\n";
    setenv("PS2X_DESKTOP_INPUT", argv[1], 1);
    desktop_input::initialize();
    neutral(); keys[KEY_T] = true; delta = {-8,0}; poll(); packet(data);
    assert(!cursor && data[4] == 1 && data[5] == 128);
    assert(desktop_input::mouseMotion().x == 0.0f && desktop_input::mouseMotion().y == 0.0f);
    // Real user configuration replaces defaults for both keyboard and mouse.
    std::ofstream(argv[1]) << "attack=66\ngrab=-4\nstart=89\nsensitivity=2\ninvert_x=1\ninvert_y=1\nmove_up=84\n";
    desktop_input::initialize();
    neutral(); mouse[0] = true; keys[KEY_W] = keys[KEY_ESCAPE] = true; poll();
    assert(packet(data) == 0 && data[7] == 128);
    neutral(); keys[KEY_B] = keys[KEY_T] = keys[KEY_Y] = true; mouse[3] = true; poll();
    assert(packet(data) == (0x8000|0x0800|0x0008) && data[7] == 1);
    neutral(); delta = {3,-3}; poll(); packet(data);
    assert(data[4] > 195 && data[5] > 195);
    const auto motion = desktop_input::mouseMotion();
    assert(motion.x < -0.7f && motion.y > 0.7f);
    delta = {-3,0}; poll(); packet(data);
    assert(data[4] < 60 && data[5] == 128);
    // Physical pad remains usable alongside the desktop profile.
    neutral();
    assert(prompt() == PromptStyle::Keyboard);
    testPromptAtlas();
    physical[0].index = 0;
    physical[0].axes[GAMEPAD_AXIS_LEFT_X] = 0.12f;
    physical[0].buttons[GAMEPAD_BUTTON_RIGHT_FACE_DOWN] = true;
    poll(); assert(prompt() == PromptStyle::Keyboard); // connect, even with a button held
    physical[0].buttons[GAMEPAD_BUTTON_RIGHT_FACE_DOWN] = false;
    poll(); assert(prompt() == PromptStyle::Keyboard); // release and drift
    physical[0].axes[GAMEPAD_AXIS_LEFT_X] = 0.7f;
    poll(); assert(prompt() == PromptStyle::Xbox); // positive intent on a generic pad
    delta = {0.45f, 0.0f}; poll(); assert(prompt() == PromptStyle::Xbox);
    ps2pad::pollGamepads();
    desktop_input::gamepadActivity(PromptStyle::Xbox);
    delta = {3.0f, 0.0f}; desktop_input::poll(menu);
    assert(desktop_input::mouseMotion().x == 0.0f);
    delta = {3.0f, 0.0f}; poll(); assert(prompt() == PromptStyle::Keyboard);
    delta = {}; poll(); assert(prompt() == PromptStyle::Keyboard); // stick held, no new input
    physical[1].index = 1;
    poll(); assert(prompt() == PromptStyle::Keyboard);
    physical[1].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = true;
    poll(); assert(prompt() == PromptStyle::PlayStation); // real Sony USB/Bluetooth ID
    neutral(); keys[KEY_B] = true; poll(); assert(prompt() == PromptStyle::Keyboard);
    physical[1].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = false;
    physical[1].axes[GAMEPAD_AXIS_RIGHT_TRIGGER] = 0.3f;
    poll(); assert(prompt() == PromptStyle::PlayStation);
    neutral();
    physical[2].index = 2;
    poll(); assert(prompt() == PromptStyle::PlayStation);
    focused = false;
    physical[2].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = true;
    poll(); assert(prompt() == PromptStyle::PlayStation);
    focused = true;
    poll(); assert(prompt() == PromptStyle::PlayStation);
    physical[2].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = false;
    poll();
    physical[2].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = true;
    menu = true;
    poll(); assert(prompt() == PromptStyle::PlayStation);
    // The host menu's own hints follow the device used inside it.
    assert(desktop_input::menuPromptStyle() == PromptStyle::Xbox);
    keys[KEY_DOWN] = true; poll();
    assert(desktop_input::menuPromptStyle() == PromptStyle::Keyboard && prompt() == PromptStyle::PlayStation);
    keys[KEY_DOWN] = false;
    menu = false;
    poll(); assert(prompt() == PromptStyle::PlayStation);
    physical[2].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = false;
    poll();
    physical[2].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = true;
    poll(); assert(prompt() == PromptStyle::Xbox); // Xbox VID overrides the emulated pad's Sony label
    physical[2] = {};
    poll(); assert(prompt() == PromptStyle::Xbox); // disconnect retains the last active style
    assert(gamepadStyle(3) == PromptStyle::PlayStation); // identifiable mapping without a vendor ID
    padGuids[3] = "78696e70757401000000000000000000";
    assert(gamepadStyle(3) == PromptStyle::Xbox); // XInput GUID overrides the mapping name
    for (const auto fixed : {PromptStyle::PlayStation, PromptStyle::Xbox, PromptStyle::Keyboard}) {
        setenv("SOTC_BUTTON_PROMPTS", fixed == PromptStyle::PlayStation ? "playstation" : fixed == PromptStyle::Xbox ? "xbox" : "keyboard", 1);
        desktop_input::initialize();
        neutral();
        physical[1].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = true;
        poll(); assert(prompt() == fixed);
        physical[1].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = false;
        keys[KEY_B] = true; poll(); assert(prompt() == fixed);
    }
    for (auto &pad : physical) pad = {};
    neutral();
    physical[4].index = 4;
    physical[4].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = true;
    physical[5].index = 5;
    physical[5].buttons[GAMEPAD_BUTTON_RIGHT_FACE_DOWN] = true;
    poll();
    assert(ps2pad::activeGamepad() == 5 && packet(data) == 0x4000);
    physical[5] = {};
    poll();
    assert(ps2pad::activeGamepad() == -1 && packet(data) == 0);
    physical[4] = {};
    { std::lock_guard<std::mutex> lock(gamepadMutex);
      gamepads[2].index = 2;
      gamepads[2].buttons[GAMEPAD_BUTTON_RIGHT_FACE_UP] = true;
      gamepads[2].axes[GAMEPAD_AXIS_RIGHT_X] = 1; }
    assert(packet(data) == 0x1000 && data[4] == 0 && data[5] == 128);
    { std::lock_guard<std::mutex> lock(gamepadMutex);
      gamepads[2].axes[GAMEPAD_AXIS_RIGHT_X] = -1;
      gamepads[2].axes[GAMEPAD_AXIS_LEFT_X] = 1; }
    assert(packet(data) == 0x1000 && data[4] == 255 && data[6] == 255);
    { std::lock_guard<std::mutex> lock(gamepadMutex);
      gamepads[2].axes[GAMEPAD_AXIS_RIGHT_X] = 0;
      gamepads[2].axes[GAMEPAD_AXIS_RIGHT_Y] = 1; }
    assert(packet(data) == 0x1000 && data[4] == 128 && data[5] == 255);
    ps2pad::resetAfterStateLoad(); assert(packet(data) == 0 && data[4] == 128);
    assert(packet(data) == 0);
    { std::lock_guard<std::mutex> lock(gamepadMutex); gamepads = {}; }
    keys[KEY_B] = true; poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(260));
    assert(packet(data) == 0 && data[4] == 128);
    assert(mappingUpdates == initialMappingUpdates); // No database reload on every host poll.
    std::puts("PASS: desktop packets, remaps, desktop/pad activity, one-time mappings, manual prompts and atlas identity");
}
