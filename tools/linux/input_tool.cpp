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

static const std::array<Text, GLFW_GAMEPAD_BUTTON_LAST + 1> buttonLabels{{
    {"Cross / A", "X / A", "Cruz / A"}, {"Circle / B", "Círculo / B", "Círculo / B"},
    {"Square / X", "Quadrado / X", "Cuadrado / X"}, {"Triangle / Y", "Triângulo / Y", "Triángulo / Y"},
    {"L1 / LB", "L1 / LB", "L1 / LB"}, {"R1 / RB", "R1 / RB", "R1 / RB"},
    {"Select", "Select", "Select"}, {"Start", "Start", "Start"}, {"Guide", "Guia", "Guía"},
    {"L3", "L3", "L3"}, {"R3", "R3", "R3"}, {"D-pad up", "Dir. cima", "C. arriba"},
    {"D-pad right", "Dir. direita", "C. derecha"}, {"D-pad down", "Dir. baixo", "C. abajo"},
    {"D-pad left", "Dir. esquerda", "C. izquierda"}
}};
static const std::array<Text, GLFW_GAMEPAD_AXIS_LAST + 1> axisLabels{{
    {"Left X", "Esq. X", "Izq. X"}, {"Left Y", "Esq. Y", "Izq. Y"},
    {"Right X", "Dir. X", "Der. X"}, {"Right Y", "Dir. Y", "Der. Y"},
    {"L2 / LT", "L2 / LT", "L2 / LT"}, {"R2 / RT", "R2 / RT", "R2 / RT"}
}};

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
    for (size_t i = 0; i < buttonLabels.size(); ++i)
        if (gamepad.buttons[i] == GLFW_PRESS) active |= 1u << i;
    for (size_t i = 0; i < axisLabels.size(); ++i) {
        const bool trigger = i >= GLFW_GAMEPAD_AXIS_LEFT_TRIGGER;
        if ((trigger ? gamepad.axes[i] : std::fabs(gamepad.axes[i])) > (trigger ? .1f : .35f))
            active |= 1u << (buttonLabels.size() + i);
    }
    return active;
}

static void drawPreview(unsigned active, Language language, Color gold, Color pale) {
    const int cell = (GetScreenWidth() - 116) / 7;
    for (size_t i = 0; i < buttonLabels.size() + axisLabels.size(); ++i) {
        const bool pressed = active & (1u << i);
        const int x = 58 + static_cast<int>(i % 7) * cell;
        const int y = 269 + static_cast<int>(i / 7) * 43;
        const char *label = (i < buttonLabels.size() ? buttonLabels[i] : axisLabels[i - buttonLabels.size()]).get(language);
        DrawRectangle(x, y, cell - 6, 34, pressed ? gold : Color{40, 56, 63, 255});
        DrawText(label, x + (cell - 6 - MeasureText(label, 14)) / 2, y + 10, 14, pressed ? BLACK : pale);
    }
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
    InitWindow(840, 570, TextFormat("Shadow of the Colossus - %s", tr(title)));
    if (!IsWindowReady()) return 1;
    // This tool reads joystick names and controls directly from GLFW, including
    // IDs beyond raylib's gamepad slots.
    glfwSetJoystickCallback([](int id, int) { ++deviceGeneration[id]; });
    ps2pad::loadGamepadMappings(database, output);
    SetWindowMinSize(720, 540);
    SetTargetFPS(60);
    int device = requestedDevice;
    int step = -1;
    int result = 1;
    bool release = false;
    double releaseAt = 0;
    unsigned generation = 0;
    Raw base;
    std::string guid, published;
    std::set<std::string, std::less<>> unsavedGuids;
    const Text *error = nullptr;
    std::map<std::string, std::string> mapping;
    while (!WindowShouldClose()) {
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
        if (step < 0 && device >= 0) {
            if (manualRequested && connected(requestedDevice)) device = requestedDevice;
            auto pos = std::find(devices.begin(), devices.end(), device);
            const auto i = pos - devices.begin();
            if (IsKeyPressed(KEY_RIGHT)) device = devices[(i + 1) % devices.size()];
            if (IsKeyPressed(KEY_LEFT)) device = devices[(i + devices.size() - 1) % devices.size()];
        }
        const char *joystickGuid = device >= 0 ? glfwGetJoystickGUID(device) : nullptr;
        const std::string currentGuid = joystickGuid ? joystickGuid : "";
        GLFWgamepadstate gamepad{};
        const bool recognized = !currentGuid.empty() && !unsavedGuids.contains(currentGuid) && glfwJoystickIsGamepad(device) &&
                                glfwGetGamepadState(device, &gamepad);
        const char *deviceName = device >= 0 ? glfwGetJoystickName(device) : nullptr;
        std::string name = deviceName ? deviceName : "";
        if (step < 0 && deviceName && !currentGuid.empty()) {
            const bool startRequested = manualRequested && (requestedDevice < 0 || device == requestedDevice) && GetTime() > .5;
            const bool enter = IsKeyPressed(KEY_ENTER);
            if (startRequested || IsKeyPressed(KEY_M) || (enter && !recognized)) {
                manualRequested = false;
                base = readRaw(device);
                guid = currentGuid;
                generation = deviceGeneration[device];
                mapping.clear();
                step = 0;
                release = true;
                releaseAt = GetTime();
                error = nullptr;
            } else if (enter && recognized) {
                result = 3;
                break;
            }
        } else if (step >= 0 && step < static_cast<int>(std::size(steps)) && deviceName) {
            const Raw raw = readRaw(device);
            if (release) {
                if (!neutral(raw, base)) releaseAt = GetTime();
                else if (GetTime() - releaseAt > .25) release = false;
            } else if (IsKeyPressed(KEY_ENTER)) { mapping.erase(steps[step].field); ++step; release = true; releaseAt = GetTime(); }
            else if (IsKeyPressed(KEY_BACKSPACE)) { step = std::max(0, step - 1); release = true; releaseAt = GetTime(); }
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
        const unsigned active = preview && step < 0 ? activeInputs(gamepad) : 0;
        const Text &message = step >= 0 ? (release ? releaseController : steps[step].label)
                                      : !deviceName ? waiting : preview ? automatic : unmapped;
        const char *mode = step >= 0 ? "manual" : !deviceName ? "waiting" : preview ? "automatic" : "unmapped";
        result = step < 0 && preview ? 3 : 1;
        if (!status.empty()) {
            const std::string state = TextFormat("{\"step\":%d,\"device\":%d,\"mode\":\"%s\",\"active\":%u,\"message\":\"%s\"}\n",
                                                 step, device, mode, active, tr(message));
            if (state != published) {
                std::ofstream file(status, std::ios::binary);
                if (file << state) published = state;
            }
        }
        const Color bg{16, 24, 29, 255}, gold{204, 185, 132, 255}, pale{225, 232, 228, 255};
        BeginDrawing(); ClearBackground(bg);
        DrawText(tr(title), 42, 58, 32, pale);
        DrawText(tr({"Connect by USB or Bluetooth", "Conecte por USB ou Bluetooth",
                     "Conecta por USB o Bluetooth"}), 42, 114, 18, GRAY);
        DrawRectangleRounded({36, 163, static_cast<float>(GetScreenWidth() - 72), 267}, .07f, 8, {27, 40, 46, 255});
        if (!deviceName) DrawText(tr(waiting), 58, 205, 23, pale);
        else {
            if (name.size() > 54) {
                size_t end = 54;
                while ((static_cast<unsigned char>(name[end]) & 0xc0) == 0x80) --end;
                name.resize(end);
                name += "...";
            }
            DrawText(TextFormat("%d  %s", device + 1, name.c_str()), 58, 188, 20, gold);
            if (step < 0 && preview) {
                DrawText(tr(automatic), 58, 226, 22, pale);
                drawPreview(active, language, gold, pale);
            } else if (step < 0) {
                DrawText(tr(unmapped), 58, 246, 21, pale);
                DrawText(tr({"Center the sticks and release all buttons.", "Centralize os analógicos e solte os botões.",
                             "Centra las palancas y suelta los botones."}), 58, 292, 19, pale);
            } else {
                DrawText(TextFormat(tr({"STEP %d OF %d", "ETAPA %d DE %d", "PASO %d DE %d"}),
                         step + 1, static_cast<int>(std::size(steps))), 58, 240, 17, gold);
                DrawText(tr(message), 58, 278, 23, pale);
                DrawText(tr({"Enter to skip   Backspace to go back", "Enter para pular   Backspace para voltar",
                             "Enter para omitir   Retroceso para volver"}), 58, 329, 18, GRAY);
                DrawRectangle(58, 389, (GetScreenWidth() - 116) * step / std::size(steps), 5, gold);
            }
        }
        if (!deviceName || step >= 0)
            DrawText(tr({"Esc to cancel", "Esc para cancelar", "Esc para cancelar"}), 42, 458, 17, pale);
        else if (preview)
            DrawText(tr({"Enter to finish   M to configure manually   Arrows to choose",
                         "Enter para concluir   M para configurar   Setas para escolher",
                         "Enter para terminar   M para configurar   Flechas para elegir"}), 42, 458, 17, pale);
        else
            DrawText(tr({"Enter to configure   Arrows to choose   Esc to close",
                         "Enter para configurar   Setas para escolher   Esc para fechar",
                         "Enter para configurar   Flechas para elegir   Esc para cerrar"}), 42, 458, 17, pale);
        if (error) DrawText(tr(*error), 42, 497, 17, ORANGE);
        EndDrawing();
        if (!screenshot.empty() && deviceName && (!manualRequested || step >= 0)) {
            capturePreview(screenshot);
            screenshot.clear();
        }
    }
    CloseWindow();
    return result;
}
