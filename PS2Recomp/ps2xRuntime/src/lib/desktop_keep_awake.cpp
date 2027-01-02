#include "desktop_keep_awake.h"

#include <iostream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace desktop_keep_awake
{
    namespace
    {
        HANDLE request = INVALID_HANDLE_VALUE;
    }

    // Not SetThreadExecutionState: GLFW calls it on the window's thread and
    // clears it when leaving exclusive fullscreen.
    void start()
    {
        if (request != INVALID_HANDLE_VALUE)
            return;
        wchar_t reason[] = L"Shadow of the Colossus is running";
        REASON_CONTEXT context{};
        context.Version = POWER_REQUEST_CONTEXT_VERSION;
        context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
        context.Reason.SimpleReasonString = reason;
        request = PowerCreateRequest(&context);
        if (request == INVALID_HANDLE_VALUE)
        {
            std::cerr << "[awake] PowerCreateRequest failed: " << GetLastError() << std::endl;
            return;
        }
        const bool system = PowerSetRequest(request, PowerRequestSystemRequired);
        const bool display = PowerSetRequest(request, PowerRequestDisplayRequired);
        std::cerr << "[awake] system=" << system << " display=" << display << std::endl;
    }

    void stop()
    {
        if (request == INVALID_HANDLE_VALUE)
            return;
        CloseHandle(request); // also clears its requests
        request = INVALID_HANDLE_VALUE;
    }
}

#elif defined(__linux__) && !defined(__ANDROID__)
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <string>
#include <thread>
#include <type_traits>
#include <unistd.h>

namespace desktop_keep_awake
{
    namespace
    {
        struct DBusConnection;
        struct DBusMessage;

        // Loaded at run time: the game is linked on the player's computer, so
        // it must not need another library there.
        struct DBus
        {
            int (*threadsInit)() = nullptr;
            DBusConnection *(*open)(int bus, void *error) = nullptr;
            void (*setExitOnDisconnect)(DBusConnection *, unsigned) = nullptr;
            void (*close)(DBusConnection *) = nullptr;
            void (*unref)(DBusConnection *) = nullptr;
            DBusMessage *(*newCall)(const char *, const char *, const char *, const char *) = nullptr;
            void (*setAutoStart)(DBusMessage *, unsigned) = nullptr;
            unsigned (*append)(DBusMessage *, int, ...) = nullptr;
            DBusMessage *(*call)(DBusConnection *, DBusMessage *, int timeoutMs, void *error) = nullptr;
            unsigned (*read)(DBusMessage *, void *error, int, ...) = nullptr;
            void (*unrefMessage)(DBusMessage *) = nullptr;

            bool load()
            {
                // Never unloaded: other libraries of the process may use it.
                void *library = dlopen("libdbus-1.so.3", RTLD_LOCAL | RTLD_NOW);
                if (!library)
                    return false;
                bool complete = true;
                const auto find = [&](auto &function, const char *name)
                {
                    function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
                    complete = complete && function;
                };
                find(threadsInit, "dbus_threads_init_default");
                find(open, "dbus_bus_get_private");
                find(setExitOnDisconnect, "dbus_connection_set_exit_on_disconnect");
                find(close, "dbus_connection_close");
                find(unref, "dbus_connection_unref");
                find(newCall, "dbus_message_new_method_call");
                find(setAutoStart, "dbus_message_set_auto_start");
                find(append, "dbus_message_append_args");
                find(call, "dbus_connection_send_with_reply_and_block");
                find(read, "dbus_message_get_args");
                find(unrefMessage, "dbus_message_unref");
                return complete && threadsInit();
            }
        };

        constexpr int kSessionBus = 0, kSystemBus = 1;
        constexpr int kEnd = 0, kString = 's', kUint32 = 'u', kUnixFd = 'h';
        constexpr int kTimeoutMs = 2000;

        class Inhibitor
        {
        public:
            ~Inhibitor() { stop(); }

            void start()
            {
                if (worker_.joinable())
                    return;
                stopping_ = false;
                // A desktop service that does not answer must not hold the game.
                worker_ = std::thread([this] { acquire(); });
            }

            void stop()
            {
                stopping_ = true;
                if (worker_.joinable())
                    worker_.join();
                // The services drop a request when its connection closes, which
                // also covers a game that crashes.
                if (session_)
                {
                    dbus_.close(session_);
                    dbus_.unref(session_);
                    session_ = nullptr;
                }
                if (idleLock_ >= 0)
                    ::close(idleLock_);
                idleLock_ = -1;
            }

        private:
            DBusConnection *connect(int bus)
            {
                DBusConnection *connection = dbus_.open(bus, nullptr);
                if (connection)
                    dbus_.setExitOnDisconnect(connection, 0);
                return connection;
            }

            template <typename... Args>
            DBusMessage *call(DBusConnection *connection, const char *service, const char *path,
                              const char *interface, Args... args)
            {
                if (stopping_)
                    return nullptr;
                DBusMessage *message = dbus_.newCall(service, path, interface, "Inhibit");
                if (!message)
                    return nullptr;
                dbus_.setAutoStart(message, 0);
                DBusMessage *reply = nullptr;
                if (dbus_.append(message, args..., kEnd))
                    reply = dbus_.call(connection, message, kTimeoutMs, nullptr);
                dbus_.unrefMessage(message);
                return reply;
            }

            bool accepted(DBusMessage *reply)
            {
                if (reply)
                    dbus_.unrefMessage(reply);
                return reply != nullptr;
            }

            static bool hasSessionBus()
            {
                // Without an address libdbus would launch a new bus.
                if (std::getenv("DBUS_SESSION_BUS_ADDRESS"))
                    return true;
                const char *directory = std::getenv("XDG_RUNTIME_DIR");
                std::error_code error;
                return directory && std::filesystem::exists(std::string(directory) + "/bus", error);
            }

            void acquire()
            {
                if (!dbus_.load())
                {
                    std::cerr << "[awake] libdbus-1 is not available" << std::endl;
                    return;
                }
                const char *app = "Shadow of the Colossus";
                const char *reason = "The game is running";
                bool gnome = false, screen = false, power = false;
                if (hasSessionBus() && (session_ = connect(kSessionBus)))
                {
                    // GNOME, Cinnamon and MATE: suspend (4) and idle (8).
                    const uint32_t window = 0, flags = 4 | 8;
                    gnome = accepted(call(session_, "org.gnome.SessionManager", "/org/gnome/SessionManager",
                                          "org.gnome.SessionManager", kString, &app, kUint32, &window,
                                          kString, &reason, kUint32, &flags));
                    // The screen on KDE, Xfce and others, then their suspend.
                    screen = accepted(call(session_, "org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                                           "org.freedesktop.ScreenSaver", kString, &app, kString, &reason));
                    power = accepted(call(session_, "org.freedesktop.PowerManagement",
                                          "/org/freedesktop/PowerManagement/Inhibit",
                                          "org.freedesktop.PowerManagement.Inhibit", kString, &app, kString, &reason));
                }
                // systemd's own idle action. "sleep" would also refuse the
                // player's request to suspend, so only "idle" is held.
                if (DBusConnection *system = stopping_ ? nullptr : connect(kSystemBus))
                {
                    const char *what = "idle", *mode = "block";
                    DBusMessage *reply = call(system, "org.freedesktop.login1", "/org/freedesktop/login1",
                                              "org.freedesktop.login1.Manager", kString, &what, kString, &app,
                                              kString, &reason, kString, &mode);
                    if (reply)
                    {
                        if (!dbus_.read(reply, nullptr, kUnixFd, &idleLock_, kEnd))
                            idleLock_ = -1;
                        dbus_.unrefMessage(reply);
                    }
                    dbus_.close(system);
                    dbus_.unref(system);
                }
                std::cerr << "[awake] session=" << gnome << " screensaver=" << screen
                          << " power=" << power << " logind=" << (idleLock_ >= 0) << std::endl;
            }

            DBus dbus_;
            std::thread worker_;
            std::atomic<bool> stopping_{false};
            DBusConnection *session_ = nullptr;
            int idleLock_ = -1;
        };

        Inhibitor inhibitor;
    }

    void start() { inhibitor.start(); }
    void stop() { inhibitor.stop(); }
}

#else
namespace desktop_keep_awake
{
    void start() {}
    void stop() {}
}
#endif
