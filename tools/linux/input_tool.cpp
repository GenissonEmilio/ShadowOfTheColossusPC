// Controller setup for joysticks exposed by the desktop GLFW backend.
// Stores data-only GLFW mappings; no ROM, Steam or runtime compiler is needed.
#define GLFW_INCLUDE_NONE
#include "GLFW/glfw3.h"
#include "raylib.h"
#include "runtime/desktop_gamepad.h"
#include "runtime/desktop_gamepad_mappings.h"
#include "controller_profile.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

enum class Language { English, Portuguese, Spanish };

struct Text {
    const char *en, *pt, *es;

    const char *get(Language language) const {
        if (language == Language::Portuguese) return pt;
        if (language == Language::Spanish) return es;
        return en;
    }
};

struct Step { const char *field; Text label; bool axis = false; };
static constexpr Step steps[] = {
    {"a", {"Press Cross / A (confirm)", "Pressione X / A (confirmar)", "Pulsa Cruz / A (confirmar)"}},
    {"b", {"Press Circle / B (back)", "Pressione Círculo / B (voltar)", "Pulsa Círculo / B (volver)"}},
    {"x", {"Press Square / X", "Pressione Quadrado / X", "Pulsa Cuadrado / X"}},
    {"y", {"Press Triangle / Y", "Pressione Triângulo / Y", "Pulsa Triángulo / Y"}},
    {"back", {"Press Select / Share / View", "Pressione Select / Share / View", "Pulsa Select / Share / View"}},
    {"start", {"Press Start / Options / Menu", "Pressione Start / Options / Menu", "Pulsa Start / Options / Menu"}},
    {"leftshoulder", {"Press L1 / LB", "Pressione L1 / LB", "Pulsa L1 / LB"}},
    {"rightshoulder", {"Press R1 / RB", "Pressione R1 / RB", "Pulsa R1 / RB"}},
    {"lefttrigger", {"Fully press L2 / LT", "Pressione L2 / LT até o fim", "Pulsa L2 / LT a fondo"}},
    {"righttrigger", {"Fully press R2 / RT", "Pressione R2 / RT até o fim", "Pulsa R2 / RT a fondo"}},
    {"leftstick", {"Press the left stick (L3)", "Pressione o analógico esquerdo (L3)", "Pulsa la palanca izquierda (L3)"}},
    {"rightstick", {"Press the right stick (R3)", "Pressione o analógico direito (R3)", "Pulsa la palanca derecha (R3)"}},
    {"dpup", {"D-pad up", "Direcional para cima", "Cruceta arriba"}},
    {"dpdown", {"D-pad down", "Direcional para baixo", "Cruceta abajo"}},
    {"dpleft", {"D-pad left", "Direcional para a esquerda", "Cruceta a la izquierda"}},
    {"dpright", {"D-pad right", "Direcional para a direita", "Cruceta a la derecha"}},
    {"leftx", {"Move the left stick RIGHT", "Mova o analógico esquerdo para a DIREITA", "Mueve la palanca izquierda a la DERECHA"}, true},
    {"lefty", {"Move the left stick DOWN", "Mova o analógico esquerdo para BAIXO", "Mueve la palanca izquierda hacia ABAJO"}, true},
    {"rightx", {"Move the right stick RIGHT", "Mova o analógico direito para a DIREITA", "Mueve la palanca derecha a la DERECHA"}, true},
    {"righty", {"Move the right stick DOWN", "Mova o analógico direito para BAIXO", "Mueve la palanca derecha hacia ABAJO"}, true},
};

static constexpr Text title{"Controller setup", "Configurar controle", "Configurar mando"};
static constexpr Text waiting{"Connect a controller to begin.", "Conecte um controle para começar.", "Conecta un mando para empezar."};
static constexpr Text automatic{"Automatic mapping ready", "Mapeamento automático pronto", "Asignación automática lista"};
static constexpr Text unmapped{"No automatic mapping for this controller.", "Este controle precisa de configuração manual.",
                               "Este mando necesita una configuración manual."};
static constexpr Text releaseController{"Release the controls...", "Solte o controle...", "Suelta los controles..."};
static constexpr Text disconnected{"Controller disconnected. Reconnect to start again.", "Controle desconectado. Reconecte para recomeçar.",
                                   "Mando desconectado. Vuelve a conectarlo para empezar."};
static constexpr Text missingConfirm{"Assign Cross / A before saving the profile.", "Configure X / A antes de salvar o perfil.",
                                     "Asigna Cruz / A antes de guardar el perfil."};
static constexpr Text invalidMapping{"The controller mapping was rejected. Try again.", "O mapeamento foi recusado. Tente novamente.",
                                     "Se rechazó la asignación. Inténtalo de nuevo."};
static constexpr Text saveFailed{"Could not save the controller profile.", "Não foi possível salvar o perfil.", "No se pudo guardar el perfil."};

static constexpr Text customReady{"Custom mapping active", "Mapeamento personalizado ativo", "Asignación personalizada activa"};
static constexpr Text automaticAction{"Automatic mapping", "Mapeamento automático", "Asignación automática"};
static constexpr Text removeCustom{"Remove this controller’s custom mapping?", "Remover o perfil deste controle?",
                                   "¿Quitar el perfil de este mando?"};
static constexpr Text resetDetail{"The game will use the default mapping if available.",
                                   "O jogo usará o mapeamento padrão, quando disponível.",
                                   "El juego usará la asignación predeterminada, si está disponible."};
static constexpr Text mapManually{"Map manually", "Configurar manualmente", "Configurar manualmente"};
static constexpr Text finish{"Done", "Concluir", "Terminar"};
static constexpr Text cancel{"Cancel", "Cancelar", "Cancelar"};
static constexpr Text confirmReset{"Restore automatic", "Restaurar automático", "Restaurar automática"};
static constexpr Text previousStep{"Back", "Voltar", "Atrás"};
static constexpr Text skipStep{"Skip", "Pular", "Omitir"};

enum class Family { Generic, Xbox, PlayStation, Nintendo };

static Family controllerFamily(std::string_view guid, const char *physicalName, const char *mappedName) {
    const auto vendor = guid.substr(std::min(size_t{8}, guid.size()), 4);
    if (vendor == "4c05") return Family::PlayStation;
    if (vendor == "7e05") return Family::Nintendo;
    if (vendor == "5e04") return Family::Xbox;
    for (const char *name : {physicalName, mappedName}) {
        if (!name) continue;
        std::string lower(name);
        for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower.find("playstation") != lower.npos || lower.find("dualsense") != lower.npos ||
            lower.find("dualshock") != lower.npos || lower.find("sony") != lower.npos)
            return Family::PlayStation;
        if (lower.find("nintendo") != lower.npos || lower.find("joy-con") != lower.npos ||
            lower.find("switch") != lower.npos)
            return Family::Nintendo;
        if (lower.find("xbox") != lower.npos || lower.find("x-box") != lower.npos ||
            lower.find("xinput") != lower.npos || lower.find("microsoft") != lower.npos)
            return Family::Xbox;
    }
    return Family::Generic;
}

static const char *familyName(Family family) {
    switch (family) {
        case Family::Xbox: return "Xbox";
        case Family::PlayStation: return "PlayStation";
        case Family::Nintendo: return "Nintendo";
        case Family::Generic: return "generic";
    }
    return "generic";
}

static const char *stepLabel(int step, Family family, Language language) {
    static constexpr Text physical[] = {
        {"Press %s (bottom face button)", "Pressione %s (botão de baixo)", "Pulsa %s (botón inferior)"},
        {"Press %s (right face button)", "Pressione %s (botão da direita)", "Pulsa %s (botón derecho)"},
        {"Press %s (left face button)", "Pressione %s (botão da esquerda)", "Pulsa %s (botón izquierdo)"},
        {"Press %s (top face button)", "Pressione %s (botão de cima)", "Pulsa %s (botón superior)"},
        {"Press %s", "Pressione %s", "Pulsa %s"},
        {"Press %s", "Pressione %s", "Pulsa %s"},
        {"Press %s", "Pressione %s", "Pulsa %s"},
        {"Press %s", "Pressione %s", "Pulsa %s"},
        {"Fully press %s", "Pressione %s até o fim", "Pulsa %s a fondo"},
        {"Fully press %s", "Pressione %s até o fim", "Pulsa %s a fondo"},
    };
    static constexpr const char *xbox[] = {"A", "B", "X", "Y", "View", "Menu", "LB", "RB", "LT", "RT"};
    static constexpr const char *sony[] = {"Cross", "Circle", "Square", "Triangle", "Share", "Options", "L1", "R1", "L2", "R2"};
    static constexpr const char *nintendo[] = {"B", "A", "Y", "X", "-", "+", "L", "R", "ZL", "ZR"};
    if (family == Family::Generic || step >= static_cast<int>(std::size(physical)))
        return steps[step].label.get(language);
    if (family == Family::PlayStation && step < 4) {
        static constexpr Text sonyButtons[] = {
            {"Cross", "X", "Cruz"}, {"Circle", "Círculo", "Círculo"},
            {"Square", "Quadrado", "Cuadrado"}, {"Triangle", "Triângulo", "Triángulo"},
        };
        return TextFormat(physical[step].get(language), sonyButtons[step].get(language));
    }
    const char *const *labels = family == Family::PlayStation ? sony : family == Family::Nintendo ? nintendo : xbox;
    return TextFormat(physical[step].get(language), labels[step]);
}

// A different controller can be assigned the same GLFW slot after a replug.
static std::array<unsigned, GLFW_JOYSTICK_LAST + 1> deviceGeneration{};

struct Raw {
    std::vector<float> axes;
    std::vector<unsigned char> buttons, hats;
};
static Raw readRaw(int device) {
    Raw r; int n = 0;
    if (const auto *p = glfwGetJoystickAxes(device, &n); p && n) r.axes.assign(p, p + n);
    if (const auto *p = glfwGetJoystickButtons(device, &n); p && n) r.buttons.assign(p, p + n);
    if (const auto *p = glfwGetJoystickHats(device, &n); p && n) r.hats.assign(p, p + n);
    return r;
}
static bool neutral(const Raw &r, const Raw &base) {
    for (auto b : r.buttons) if (b) return false;
    for (auto h : r.hats) if (h) return false;
    for (size_t i = 0; i < std::min(r.axes.size(), base.axes.size()); ++i)
        if (std::fabs(r.axes[i] - base.axes[i]) > .3f) return false;
    return true;
}
static std::string binding(const Raw &r, const Raw &base, const Step &step) {
    if (!step.axis) {
        // GLFW appends emulated hat buttons to its raw button array, but
        // mappings validate button indices against physical buttons only.
        for (size_t i = 0; i < r.hats.size(); ++i)
            if (r.hats[i]) return "h" + std::to_string(i) + "." + std::to_string(r.hats[i]);
        for (size_t i = 0; i < r.buttons.size(); ++i)
            if (r.buttons[i]) return "b" + std::to_string(i);
    }
    for (size_t i = 0; i < std::min(r.axes.size(), base.axes.size()); ++i) {
        const float delta = r.axes[i] - base.axes[i];
        if (std::fabs(delta) < .7f) continue;
        const bool trigger = std::string(step.field).find("trigger") != std::string::npos;
        if (step.axis || trigger) {
            if (trigger && std::fabs(base.axes[i]) < .3f)
                return std::string(delta > 0 ? "+a" : "-a") + std::to_string(i);
            return "a" + std::to_string(i) + (delta < 0 ? "~" : "");
        }
        return std::string(delta > 0 ? "+a" : "-a") + std::to_string(i);
    }
    return {};
}
static unsigned activeInputs(const GLFWgamepadstate &gamepad) {
    unsigned active = 0;
    for (int i = 0; i <= GLFW_GAMEPAD_BUTTON_LAST; ++i)
        if (gamepad.buttons[i] == GLFW_PRESS) active |= 1u << i;
    for (int i = 0; i <= GLFW_GAMEPAD_AXIS_LAST; ++i) {
        const bool trigger = i >= GLFW_GAMEPAD_AXIS_LEFT_TRIGGER;
        if ((trigger ? gamepad.axes[i] : std::fabs(gamepad.axes[i])) > (trigger ? .1f : .35f))
            active |= 1u << (GLFW_GAMEPAD_BUTTON_LAST + 1 + i);
    }
    return active;
}

static constexpr Color background{16, 22, 25, 255}, panel{23, 32, 37, 255};
static constexpr Color gold{222, 193, 133, 255}, pale{235, 234, 222, 255}, muted{165, 175, 171, 255};
static constexpr Color border{68, 83, 87, 255}, well{17, 24, 28, 255}, green{126, 239, 166, 255};
static constexpr Color skinXbox{53, 61, 64, 255}, skinPlayStation{76, 83, 89, 255},
                       skinNintendo{49, 64, 76, 255};

static void centerText(const char *label, Vector2 center, int size, Color color) {
    DrawText(label, static_cast<int>(center.x) - MeasureText(label, size) / 2,
             static_cast<int>(center.y) - size / 2, size, color);
}

static bool clicked(Rectangle area) {
    return IsMouseButtonReleased(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), area);
}

static void drawAction(Rectangle area, const char *label, bool focused, bool enabled = true) {
    const bool hover = enabled && CheckCollisionPointRec(GetMousePosition(), area);
    DrawRectangleRounded(area, .22f, 8, focused ? Color{66, 57, 41, 255} :
                         hover ? Color{47, 61, 63, 255} : panel);
    DrawRectangleRoundedLines(area, .22f, 8, focused || hover ? gold : border);
    centerText(label, {area.x + area.width / 2, area.y + area.height / 2}, 17, enabled ? pale : muted);
}

static void drawFace(Vector2 center, int button, Family family, Color ink) {
    if (family != Family::PlayStation) {
        static constexpr const char *xbox[] = {"A", "B", "X", "Y"};
        static constexpr const char *nintendo[] = {"B", "A", "Y", "X"};
        centerText((family == Family::Nintendo ? nintendo : xbox)[button], center, 18, ink);
        return;
    }
    const float x = center.x, y = center.y;
    switch (button) {
        case GLFW_GAMEPAD_BUTTON_A:
            DrawLineEx({x - 6, y - 6}, {x + 6, y + 6}, 2, ink);
            DrawLineEx({x + 6, y - 6}, {x - 6, y + 6}, 2, ink);
            break;
        case GLFW_GAMEPAD_BUTTON_B: DrawCircleLinesV(center, 7, ink); break;
        case GLFW_GAMEPAD_BUTTON_X: DrawRectangleLinesEx({x - 6, y - 6, 12, 12}, 2, ink); break;
        case GLFW_GAMEPAD_BUTTON_Y:
            DrawTriangleLines({x, y - 8}, {x - 8, y + 6}, {x + 8, y + 6}, ink);
            break;
    }
}

static void drawController(Vector2 origin, Family family, const GLFWgamepadstate *state, unsigned active, int step) {
    const bool sony = family == Family::PlayStation;
    const bool nintendo = family == Family::Nintendo;
    const Color shell = sony ? skinPlayStation : nintendo ? skinNintendo : skinXbox;
    const auto at = [origin](float x, float y) -> Vector2 { return {origin.x + x, origin.y + y}; };
    const auto rect = [origin](float x, float y, float width, float height) -> Rectangle {
        return {origin.x + x, origin.y + y, width, height};
    };
    const auto shape = [&](std::initializer_list<Vector2> silhouette) {
        std::vector<Vector2> points{origin};
        for (Vector2 point : silhouette) points.push_back(at(point.x, point.y));
        points.push_back(points[1]);
        DrawTriangleFan(points.data(), static_cast<int>(points.size()), shell);
        for (size_t i = 2; i < points.size(); ++i) DrawLineEx(points[i - 1], points[i], 2, border);
    };
    const auto buttonColor = [&](int button, int target) {
        if (active & (1u << button)) return green;
        return step == target && target >= 0 ? gold : well;
    };
    const auto ink = [](Color fill) { return fill.r == well.r ? pale : background; };
    for (int side : {-1, 1}) {
        const bool left = side == -1;
        const float x = side * 130.0f - 43.0f;
        const int i = left ? GLFW_GAMEPAD_AXIS_LEFT_TRIGGER : GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER;
        const float amount = state ? std::clamp((state->axes[i] + 1.0f) * 0.5f, 0.0f, 1.0f) : 0.0f;
        const Rectangle trigger = rect(x, -109, 86, 25);
        DrawRectangleRounded(trigger, .3f, 8, well);
        DrawRectangleRoundedLines(trigger, .3f, 8, border);
        if (amount > .03f) DrawRectangleRounded(rect(x, -109, 86 * amount, 25), .3f, 8, green);
        if (step == (left ? 8 : 9)) DrawRectangleRoundedLines(trigger, .3f, 8, gold);
        centerText(sony ? (left ? "L2" : "R2") : nintendo ? (left ? "ZL" : "ZR") : (left ? "LT" : "RT"),
                   at(side * 130.0f, -96), 15, amount > .43f ? background : pale);
    }
    if (sony) {
        shape({{-160, -83}, {-192, -69}, {-212, -39}, {-222, 3}, {-230, 55}, {-221, 91},
               {-205, 103}, {-185, 102}, {-164, 87}, {-143, 63}, {-107, 59}, {-71, 61},
               {71, 61}, {107, 59}, {143, 63}, {164, 87}, {185, 102}, {205, 103}, {221, 91},
               {230, 55}, {222, 3}, {212, -39}, {192, -69}, {160, -83}, {91, -81}, {0, -76}, {-91, -81}});
        DrawRectangleRounded(rect(-64, -61, 128, 58), .18f, 12, Color{38, 48, 56, 255});
        DrawRectangleRoundedLines(rect(-64, -61, 128, 58), .18f, 12, border);
    } else if (nintendo) {
        shape({{-155, -80}, {-188, -70}, {-209, -46}, {-219, -11}, {-224, 46}, {-216, 81},
               {-202, 95}, {-182, 96}, {-162, 80}, {-147, 58}, {-114, 55}, {114, 55},
               {147, 58}, {162, 80}, {182, 96}, {202, 95}, {216, 81}, {224, 46}, {219, -11},
               {209, -46}, {188, -70}, {155, -80}, {84, -69}, {0, -67}, {-84, -69}});
        DrawLineEx(at(-192, -57), at(-205, 68), 5, Color{104, 164, 181, 255});
        DrawLineEx(at(192, -57), at(205, 68), 5, Color{177, 109, 105, 255});
    } else {
        shape({{-155, -85}, {-184, -70}, {-202, -47}, {-214, -7}, {-225, 47}, {-228, 70},
               {-216, 91}, {-199, 98}, {-182, 91}, {-154, 65}, {-123, 58}, {123, 58},
               {154, 65}, {182, 91}, {199, 98}, {216, 91}, {228, 70}, {225, 47}, {214, -7},
               {202, -47}, {184, -70}, {155, -85}, {97, -75}, {0, -85}, {-97, -75}});
        DrawLineEx(at(-91, -66), at(91, -66), 2, border);
    }
    for (int side : {-1, 1}) {
        const bool left = side == -1;
        const Color fill = buttonColor(left ? GLFW_GAMEPAD_BUTTON_LEFT_BUMPER : GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER,
                                       left ? 6 : 7);
        const float x = side * 130.0f - 42.0f;
        DrawRectangleRounded(rect(x, -83, 84, 19), .55f, 8, fill);
        centerText(sony ? (left ? "L1" : "R1") : nintendo ? (left ? "L" : "R") : (left ? "LB" : "RB"),
                   at(side * 130.0f, -73), 13, ink(fill));
    }
    static constexpr Vector2 faceOffsets[] = {{0, 25}, {26, 0}, {-26, 0}, {0, -25}};
    for (int i = 0; i < 4; ++i) {
        const Vector2 pos = at(145 + faceOffsets[i].x, -23 + faceOffsets[i].y);
        const Color fill = buttonColor(i, i);
        DrawCircleV(pos, 13, fill);
        DrawCircleLinesV(pos, 13, border);
        drawFace(pos, i, family, ink(fill));
    }
    const float dx = sony ? -145 : -62, dy = sony ? -23 : 30;
    const Color dpadShell{29, 39, 46, 255};
    DrawRectangleRounded(rect(dx - 25, dy - 25, 50, 50), .24f, 10, dpadShell);
    static constexpr Vector2 directions[] = {{0, -18}, {18, 0}, {0, 18}, {-18, 0}};
    static constexpr int dpadSteps[] = {12, 15, 13, 14};
    for (int i = 0; i < 4; ++i) {
        const Vector2 offset = directions[i];
        const Color fill = buttonColor(GLFW_GAMEPAD_BUTTON_DPAD_UP + i, dpadSteps[i]);
        DrawRectangleRounded(rect(dx + offset.x - 8, dy + offset.y - 8, 16, 16), .38f, 8, fill);
        DrawCircleV(at(dx + 1.04f * offset.x, dy + 1.04f * offset.y), 2.3f, ink(fill));
    }
    for (int side : {-1, 1}) {
        const bool left = side == -1;
        const Vector2 c = at(sony ? side * 67.0f : left ? -145.0f : 65.0f,
                             sony || !left ? 36.0f : -24.0f);
        const int ax = left ? GLFW_GAMEPAD_AXIS_LEFT_X : GLFW_GAMEPAD_AXIS_RIGHT_X;
        const Vector2 displacement = state ? Vector2{state->axes[ax] * 13.0f, state->axes[ax + 1] * 13.0f} : Vector2{};
        const auto axisMask = 3u << (GLFW_GAMEPAD_BUTTON_LAST + 1 + ax);
        const int target = left ? 16 : 18;
        const Color fill = buttonColor(left ? GLFW_GAMEPAD_BUTTON_LEFT_THUMB : GLFW_GAMEPAD_BUTTON_RIGHT_THUMB,
                                       left ? 10 : 11);
        DrawCircleV(c, 26, well);
        DrawCircleLinesV(c, 26, active & axisMask ? green :
                         (step == target || step == target + 1) ? gold : border);
        DrawLineEx(c, {c.x + displacement.x, c.y + displacement.y}, 3, green);
        const Vector2 stick{c.x + displacement.x, c.y + displacement.y};
        DrawCircleV(stick, 13, fill.r == well.r ? Color{62, 76, 82, 255} : fill);
        DrawCircleLinesV(stick, 13, border);
    }
    for (int side : {-1, 1}) {
        const bool left = side == -1;
        const float x = side * (sony ? 82.0f : 39.0f);
        const float y = sony ? -45 : -25;
        const Color fill = buttonColor(left ? GLFW_GAMEPAD_BUTTON_BACK : GLFW_GAMEPAD_BUTTON_START, left ? 4 : 5);
        DrawRectangleRounded(rect(x - 13, y - 8, 26, 16), .65f, 8, fill);
        centerText(nintendo ? (left ? "-" : "+") : (left ? "II" : "III"), at(x, y), 12, ink(fill));
    }
    const Vector2 guide = at(0, sony ? 17.0f : -41.0f);
    const Color guideFill = buttonColor(GLFW_GAMEPAD_BUTTON_GUIDE, -1);
    DrawCircleV(guide, 11, guideFill);
    DrawCircleLinesV(guide, 11, border);
    DrawCircleV(guide, 3, ink(guideFill));
}

static void capturePreview(const std::filesystem::path &path) {
    const auto extension = path.extension().u8string();
    const Image frame = LoadImageFromScreen();
    int size = 0;
    unsigned char *bytes = ExportImageToMemory(frame, reinterpret_cast<const char *>(extension.c_str()), &size);
    if (bytes) {
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char *>(bytes), size);
        MemFree(bytes);
    }
    UnloadImage(frame);
}

static std::filesystem::path argumentPath(const char *value) {
    return std::filesystem::path(reinterpret_cast<const char8_t *>(value));
}

int main(int argc, char **argv) {
    std::filesystem::path output, status, screenshot, database;
    int requestedDevice = -1;
    bool manualRequested = false, hidden = false;
    Language language = Language::English;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--output" && i + 1 < argc) output = argumentPath(argv[++i]);
        else if (a == "--status" && i + 1 < argc) status = argumentPath(argv[++i]);
        else if (a == "--mappings" && i + 1 < argc) database = argumentPath(argv[++i]);
        else if (a == "--screenshot" && i + 1 < argc) screenshot = argumentPath(argv[++i]);
        else if (a == "--manual") manualRequested = true;
        else if (a == "--hidden") hidden = true;
        else if (a == "--device" && i + 1 < argc) {
            const std::string_view index = argv[++i];
            const auto parsed = std::from_chars(index.data(), index.data() + index.size(), requestedDevice);
            if (parsed.ec != std::errc{} || parsed.ptr != index.data() + index.size()) return 2;
            manualRequested = true;
        } else if (a == "--language" && i + 1 < argc) {
            const std::string_view code = argv[++i];
            // Unsupported launcher locales, including Japanese, use English.
            language = code == "pt" ? Language::Portuguese : code == "es" ? Language::Spanish : Language::English;
        } else {
            std::fprintf(stderr, "--output profiles.txt [--language en|pt|es] [--mappings database.txt]\n"
                                 "  [--manual] [--device 0..15] [--status progress.json] [--screenshot setup.png] [--hidden]\n");
            return 2;
        }
    }
    if (output.empty() || requestedDevice < -1 || requestedDevice > GLFW_JOYSTICK_LAST) return 2;
    output = std::filesystem::absolute(output);
    auto tr = [language](const Text &message) { return message.get(language); };
    unsigned flags = FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT;
    if (hidden) flags |= FLAG_WINDOW_HIDDEN;
    SetConfigFlags(flags);
    InitWindow(880, 650, TextFormat("Shadow of the Colossus - %s", tr(title)));
    if (!IsWindowReady()) return 1;
    // This tool reads joystick names and controls directly from GLFW, including
    // IDs beyond raylib's gamepad slots.
    glfwSetJoystickCallback([](int id, int) { ++deviceGeneration[id]; });
    ps2pad::loadGamepadMappings(database, output);
    SetWindowMinSize(770, 610);
    SetTargetFPS(60);
    SetExitKey(KEY_NULL);
    int device = requestedDevice;
    int step = -1;
    int result = 1;
    bool release = false;
    double releaseAt = 0;
    unsigned generation = 0;
    Raw base;
    std::string guid, published, resetGuid;
    unsigned resetGeneration = 0;
    unsigned lastButtons = 0;
    unsigned lastGeneration = 0;
    int lastDevice = -1;
    int focusedAction = 2;
    bool confirmingReset = false;
    double startDownAt = -1;
    const auto savedProfile = ps2pad::readGamepadMappings(output).value_or("");
    std::set<std::string, std::less<>> unsavedGuids;
    const Text *error = nullptr;
    std::map<std::string, std::string> mapping;
    while (!WindowShouldClose()) {
        if (IsKeyPressed(KEY_ESCAPE) && !confirmingReset) {
            if (step >= 0) result = 1;
            break;
        }
        std::vector<int> devices;
        for (int i = GLFW_JOYSTICK_1; i <= GLFW_JOYSTICK_LAST; ++i) {
            const char *name = glfwGetJoystickName(i);
            if (name && !ps2pad::auxiliaryGamepadInterface(name)) devices.push_back(i);
        }
        auto connected = [&](int index) { return std::find(devices.begin(), devices.end(), index) != devices.end(); };
        if (step >= 0 && (!connected(device) || generation != deviceGeneration[device])) {
            error = &disconnected;
            step = -1;
        }
        if (!connected(device)) {
            const auto mapped = std::find_if(devices.begin(), devices.end(), [](int id) { return glfwJoystickIsGamepad(id); });
            device = mapped != devices.end() ? *mapped : devices.empty() ? -1 : devices.front();
        }
        const float width = static_cast<float>(GetScreenWidth());
        const float height = static_cast<float>(GetScreenHeight());
        const Rectangle browseLeft{width - 135, 141, 37, 33};
        const Rectangle browseRight{width - 87, 141, 37, 33};
        const float actionY = height - 69;
        const Rectangle manualButton{38, actionY, 224, 42};
        const Rectangle automaticButton{274, actionY, 224, 42};
        const Rectangle finishButton{width - 162, actionY, 124, 42};
        const Rectangle acceptResetButton{width / 2 + 8, height / 2 + 44, 220, 42};
        const Rectangle cancelResetButton{width / 2 - 148, height / 2 + 44, 140, 42};
        const Rectangle previousButton{38, actionY, 124, 42};
        const Rectangle skipButton{174, actionY, 124, 42};
        if (step < 0 && !confirmingReset && device >= 0) {
            if (manualRequested && connected(requestedDevice)) device = requestedDevice;
            auto pos = std::find(devices.begin(), devices.end(), device);
            const auto i = pos - devices.begin();
            if (IsKeyPressed(KEY_RIGHT) || clicked(browseRight)) device = devices[(i + 1) % devices.size()];
            if (IsKeyPressed(KEY_LEFT) || clicked(browseLeft)) device = devices[(i + devices.size() - 1) % devices.size()];
        }
        const char *joystickGuid = device >= 0 ? glfwGetJoystickGUID(device) : nullptr;
        const std::string currentGuid = joystickGuid ? joystickGuid : "";
        GLFWgamepadstate gamepad{};
        const bool recognized = !currentGuid.empty() && !unsavedGuids.contains(currentGuid) && glfwJoystickIsGamepad(device) &&
                                glfwGetGamepadState(device, &gamepad);
        const char *deviceName = device >= 0 ? glfwGetJoystickName(device) : nullptr;
        std::string name = deviceName ? deviceName : "";
        const auto family = controllerFamily(currentGuid, deviceName, recognized ? glfwGetGamepadName(device) : nullptr);
        const bool custom = !currentGuid.empty() && controller_setup::hasProfile(savedProfile, currentGuid);
        const unsigned active = recognized ? activeInputs(gamepad) : 0;
        const unsigned currentGeneration = device < 0 ? 0 : deviceGeneration[device];
        const bool deviceChanged = lastDevice != device || lastGeneration != currentGeneration;
        const unsigned pressed = deviceChanged ? 0u : active & ~lastButtons;
        const auto startMask = 1u << GLFW_GAMEPAD_BUTTON_START;
        if (deviceChanged || !(active & startMask)) startDownAt = -1;
        if (pressed & startMask) startDownAt = GetTime();
        // A short Start press stays available for testing the mapped button.
        const bool startConfirmed = startDownAt >= 0 && GetTime() - startDownAt >= .65;
        if (startConfirmed) startDownAt = -1;
        const bool upPressed = pressed & (1u << GLFW_GAMEPAD_BUTTON_DPAD_UP);
        const bool downPressed = pressed & (1u << GLFW_GAMEPAD_BUTTON_DPAD_DOWN);
        lastButtons = active;
        if (deviceChanged) focusedAction = recognized ? 2 : 0;
        lastDevice = device;
        lastGeneration = currentGeneration;

        if (confirmingReset) {
            if (resetGuid != currentGuid || device < 0 || resetGeneration != deviceGeneration[device]) {
                confirmingReset = false;
                error = &disconnected;
            } else {
                if (IsKeyPressed(KEY_TAB) || IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_RIGHT) ||
                    (pressed & ((1u << GLFW_GAMEPAD_BUTTON_DPAD_LEFT) | (1u << GLFW_GAMEPAD_BUTTON_DPAD_RIGHT))))
                    focusedAction = 1 - focusedAction;
                const bool activate = IsKeyPressed(KEY_ENTER) || startConfirmed;
                if (clicked(cancelResetButton) || (activate && focusedAction == 0) ||
                    IsKeyPressed(KEY_BACKSPACE) || IsKeyPressed(KEY_ESCAPE)) {
                    confirmingReset = false;
                    focusedAction = 1;
                } else if (clicked(acceptResetButton) || (activate && focusedAction == 1)) {
                    try {
                        controller_setup::saveProfile(output, resetGuid, {});
                        // GLFW can't unload an active mapping. The next process reads the default.
                        result = 4;
                        break;
                    } catch (const std::exception &e) {
                        std::fprintf(stderr, "[controller-profile] %s\n", e.what());
                        error = &saveFailed;
                        confirmingReset = false;
                        focusedAction = 1;
                    }
                }
            }
        } else if (step < 0 && deviceName && !currentGuid.empty()) {
            const bool backward = upPressed || (IsKeyPressed(KEY_TAB) && IsKeyDown(KEY_LEFT_SHIFT));
            const bool forward = downPressed || IsKeyPressed(KEY_TAB);
            if (backward || forward) {
                focusedAction = (focusedAction + (backward ? 2 : 1)) % 3;
                if (focusedAction == 1 && !custom) focusedAction = backward ? 0 : 2;
            }
            const bool startRequested = manualRequested && (requestedDevice < 0 || device == requestedDevice) && GetTime() > .5;
            const bool activate = IsKeyPressed(KEY_ENTER) || startConfirmed;
            if (startRequested || IsKeyPressed(KEY_M) || clicked(manualButton) || (activate && focusedAction == 0)) {
                manualRequested = false;
                base = readRaw(device);
                guid = currentGuid;
                generation = deviceGeneration[device];
                mapping.clear();
                step = 0;
                release = true;
                releaseAt = GetTime();
                error = nullptr;
            } else if (custom && (clicked(automaticButton) || (activate && focusedAction == 1))) {
                resetGuid = currentGuid;
                resetGeneration = deviceGeneration[device];
                confirmingReset = true;
                focusedAction = 0;
                error = nullptr;
            } else if (clicked(finishButton) || (activate && focusedAction == 2)) {
                result = recognized ? 3 : 1;
                break;
            }
        } else if (step >= 0 && step < static_cast<int>(std::size(steps)) && deviceName) {
            if (clicked(finishButton)) {
                result = 1;
                break;
            }
            const Raw raw = readRaw(device);
            if (release) {
                if (!neutral(raw, base)) releaseAt = GetTime();
                else if (GetTime() - releaseAt > .25) release = false;
            } else if (IsKeyPressed(KEY_ENTER) || clicked(skipButton)) {
                mapping.erase(steps[step].field); ++step; release = true; releaseAt = GetTime();
            } else if (IsKeyPressed(KEY_BACKSPACE) || clicked(previousButton)) {
                step = std::max(0, step - 1); release = true; releaseAt = GetTime();
            }
            else if (auto b = binding(raw, base, steps[step]); !b.empty()) {
                mapping[steps[step].field] = b;
                ++step; release = true; releaseAt = GetTime();
            }
        }
        if (step == static_cast<int>(std::size(steps))) {
            if (!mapping.count("a")) { error = &missingConfirm; step = -1; }
            else if (guid != currentGuid || generation != deviceGeneration[device]) {
                error = &disconnected;
                step = -1;
            }
            else {
                std::string clean = name;
                for (char &c : clean) if (c == ',' || c == '\n' || c == '\r') c = ' ';
                if (clean.size() >= 128) {
                    size_t end = 127;
                    while ((static_cast<unsigned char>(clean[end]) & 0xc0) == 0x80) --end;
                    clean.resize(end);
                }
                std::string line = guid + "," + clean + ",";
                for (auto &[key, value] : mapping) line += key + ":" + value + ",";
#ifdef _WIN32
                line += "platform:Windows,";
#else
                line += "platform:Linux,";
#endif
                std::fprintf(stderr, "[controller-profile] %s\n", line.c_str());
                glfwGetError(nullptr);
                if (!glfwUpdateGamepadMappings(line.c_str()) || glfwGetError(nullptr) != GLFW_NO_ERROR ||
                    !glfwGetGamepadState(device, &gamepad) || generation != deviceGeneration[device]) {
                    error = &invalidMapping;
                } else try {
                    controller_setup::saveProfile(output, guid, line);
                    result = 0;
                    break;
                } catch (const std::exception &e) {
                    std::fprintf(stderr, "[controller-profile] %s\n", e.what());
                    error = &saveFailed;
                }
                // GLFW may have installed the attempted mapping in memory.
                // Only advertise mappings available to the game on its next launch.
                unsavedGuids.insert(guid);
                step = -1;
            }
        }
        const bool preview = deviceName && recognized && !unsavedGuids.contains(currentGuid);
        const std::string message = step >= 0 ? (release ? tr(releaseController) : stepLabel(step, family, language))
                                           : tr(!deviceName ? waiting : !preview ? unmapped : custom ? customReady : automatic);
        const char *mode = step >= 0 ? "manual" : !deviceName ? "waiting" : preview ? "automatic" : "unmapped";
        result = step < 0 && preview ? 3 : 1;
        if (!status.empty()) {
            const std::string state = TextFormat("{\"step\":%d,\"device\":%d,\"mode\":\"%s\",\"active\":%u,"
                                                 "\"family\":\"%s\",\"custom\":%s,\"confirming_reset\":%s,\"message\":\"%s\"}\n",
                                                 step, device, mode, step < 0 && preview ? active : 0u,
                                                 familyName(family), custom ? "true" : "false",
                                                 confirmingReset ? "true" : "false", message.c_str());
            if (state != published) {
                std::ofstream file(status, std::ios::binary);
                if (file << state) published = state;
            }
        }
        BeginDrawing();
        ClearBackground(background);
        DrawText(tr(title), 38, 33, 35, pale);
        DrawText(tr({"Connect by USB or Bluetooth.", "Conecte por USB ou Bluetooth.",
                     "Conecta por USB o Bluetooth."}), 40, 80, 18, muted);
        DrawRectangleRounded({32, 121, width - 64, height - 227}, .05f, 12, panel);
        DrawRectangleRoundedLines({32, 121, width - 64, height - 227}, .05f, 12, border);
        if (!deviceName) {
            centerText(tr(waiting), {width / 2, height / 2}, 24, pale);
            drawAction(finishButton, tr(finish), false);
            if (clicked(finishButton)) {
                EndDrawing();
                break;
            }
        } else {
            int nameWidth = static_cast<int>(width) - 232;
            if (MeasureText(name.c_str(), 22) > nameWidth) {
                nameWidth -= MeasureText("...", 22);
                while (!name.empty() && MeasureText(name.c_str(), 22) > nameWidth) {
                    size_t end = name.size() - 1;
                    while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80) --end;
                    name.resize(end);
                }
                name += "...";
            }
            DrawText(name.c_str(), 55, 146, 22, pale);
            if (devices.size() > 1 && step < 0) {
                drawAction(browseLeft, "<", false);
                drawAction(browseRight, ">", false);
            }
            DrawText(step < 0 ? message.c_str() : TextFormat(tr({"Step %d of %d", "Etapa %d de %d", "Paso %d de %d"}),
                     step + 1, static_cast<int>(std::size(steps))), 56, 182, 17, gold);
            if (family != Family::Generic) {
                const char *label = familyName(family);
                DrawText(label, static_cast<int>(width) - 55 - MeasureText(label, 16), 183, 16, muted);
            }
            drawController({width / 2, (height + 13) / 2}, family, preview ? &gamepad : nullptr,
                           preview ? active : 0, step);
            if (step >= 0) {
                centerText(message.c_str(), {width / 2, height - 146}, 22, pale);
                const float barWidth = width - 128;
                DrawRectangle(64, static_cast<int>(height) - 124, static_cast<int>(barWidth), 4, border);
                DrawRectangle(64, static_cast<int>(height) - 124,
                              static_cast<int>(barWidth * step / std::size(steps)), 4, gold);
                drawAction(previousButton, tr(previousStep), false);
                drawAction(skipButton, tr(skipStep), false);
                drawAction(finishButton, tr(cancel), false);
            } else {
                const Text legend = !preview ? Text{"Center the sticks and release all buttons before mapping.",
                    "Centralize os analógicos e solte os botões antes de configurar.",
                    "Centra las palancas y suelta los botones antes de configurar."}
                    : Text{"Press buttons or move the sticks to test the mapping.",
                    "Pressione os botões ou mova os analógicos para testar o mapeamento.",
                    "Pulsa los botones o mueve las palancas para probar la asignación."};
                centerText(tr(legend), {width / 2, height - 134}, 17, muted);
                drawAction(manualButton, tr(mapManually), focusedAction == 0 && !confirmingReset);
                drawAction(automaticButton, tr(automaticAction), focusedAction == 1 && !confirmingReset, custom);
                drawAction(finishButton, tr(finish), focusedAction == 2 && !confirmingReset);
            }
        }
        if (error) DrawText(tr(*error), 39, static_cast<int>(height) - 96, 16, ORANGE);
        else if (step >= 0)
            DrawText(tr({"Enter to skip   ·   Backspace to go back   ·   Esc to cancel",
                         "Enter para pular   ·   Backspace para voltar   ·   Esc para cancelar",
                         "Enter para omitir   ·   Retroceso para volver   ·   Esc para cancelar"}),
                     39, static_cast<int>(height) - 96, 15, muted);
        else if (deviceName)
            DrawText(tr({"Tab or D-pad to select   ·   Enter or hold Start to confirm   ·   M to map manually",
                         "Tab ou direcional para selecionar   ·   Enter ou segure Start para confirmar   ·   M para configurar",
                         "Tab o cruceta para seleccionar   ·   Enter o mantén Start para confirmar   ·   M para configurar"}),
                     39, static_cast<int>(height) - 96, 15, muted);
        if (confirmingReset) {
            DrawRectangle(0, 0, static_cast<int>(width), static_cast<int>(height), Color{9, 13, 15, 218});
            const Rectangle modal{width / 2 - 287, height / 2 - 100, 574, 208};
            DrawRectangleRounded(modal, .1f, 12, panel);
            DrawRectangleRoundedLines(modal, .1f, 12, gold);
            centerText(tr(removeCustom), {width / 2, height / 2 - 57}, 22, pale);
            centerText(tr(resetDetail), {width / 2, height / 2 - 15}, 17, muted);
            drawAction(cancelResetButton, tr(cancel), focusedAction == 0);
            drawAction(acceptResetButton, tr(confirmReset), focusedAction == 1);
        }
        EndDrawing();
        if (!screenshot.empty() && deviceName && (!manualRequested || step >= 0)) {
            capturePreview(screenshot);
            screenshot.clear();
        }
    }
    CloseWindow();
    return result;
}
