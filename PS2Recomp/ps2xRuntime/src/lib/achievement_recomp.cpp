#include "runtime/achievement_recomp.h"

#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__ANDROID__)
#include <charconv>
#include <netinet/in.h>
#else
#include <sys/un.h>
#include <cstring>
#endif
#endif

namespace ps2x::achievements
{
namespace
{
    // Recomp Achievements channel v1 (events source).
    // https://github.com/elripalda/RecompAchievements/blob/main/docs/SPEC.md
    constexpr std::string_view hello =
        "{\"t\":\"hello\",\"sdk\":1,\"console\":\"ps2\",\"memory\":false,\"game\":\"shadowofthecolossuspc\"}\n";
    constexpr size_t maxQueuedMessages = 128;
    constexpr size_t maxCommandLength = 64;
    using Clock = std::chrono::steady_clock;
    constexpr auto reconnectInterval = std::chrono::seconds(1);
    constexpr auto shutdownTimeout = std::chrono::milliseconds(250);
    constexpr auto shutdownPollInterval = std::chrono::milliseconds(5);
    std::atomic<bool> quiet{false};

    bool safeName(std::string_view value)
    {
        return !value.empty() && value.size() <= 64 &&
            std::all_of(value.begin(), value.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            });
    }

    bool isQuietCommand(std::string_view line)
    {
        // Quiet is the only inbound command needed by an events source and has no payload.
        for (const std::string_view token : {"{", "\"t\"", ":", "\"quiet\"", "}"})
        {
            line.remove_prefix(std::min(line.find_first_not_of(" \t\r"), line.size()));
            if (!line.starts_with(token))
                return false;
            line.remove_prefix(token.size());
        }
        return line.find_first_not_of(" \t\r") == std::string_view::npos;
    }

    struct Endpoint
    {
#if defined(__ANDROID__)
        uint16_t port = 0;
        std::string key;
#else
        std::string path;
#endif
    };

    std::optional<Endpoint> endpointFrom(std::string_view value)
    {
#if defined(__ANDROID__)
        if (!value.starts_with("tcp:"))
            return std::nullopt;
        value.remove_prefix(4);
        const auto separator = value.find(':');
        if (separator == std::string_view::npos)
            return std::nullopt;
        unsigned port = 0;
        const auto result = std::from_chars(value.data(), value.data() + separator, port);
        const auto key = value.substr(separator + 1);
        if (result.ec != std::errc{} || result.ptr != value.data() + separator || port == 0 ||
            port > 65535 || key.empty() || key.size() > 256 ||
            !std::all_of(key.begin(), key.end(), [](char c) { return c >= '!' && c <= '~'; }))
            return std::nullopt;
        return Endpoint{static_cast<uint16_t>(port), std::string(key)};
#elif defined(_WIN32)
        constexpr std::string_view pipePrefix = R"(\\.\pipe\RecompLauncher-)";
        if (!value.starts_with(pipePrefix) || value.size() > 256)
            return std::nullopt;
        const auto name = value.substr(pipePrefix.size());
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
            }))
            return std::nullopt;
        return Endpoint{std::string(value)};
#else
        if (!value.starts_with('/') || value.size() >= sizeof(sockaddr_un::sun_path))
            return std::nullopt;
        return Endpoint{std::string(value)};
#endif
    }

    class Connection
    {
    public:
        enum class Status { Closed, Connecting, Ready };

        ~Connection() { close(); }

        void open(const Endpoint &endpoint)
        {
#if defined(_WIN32)
            handle = CreateFileA(endpoint.path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                 OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                return;
            DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
            if (!SetNamedPipeHandleState(handle, &mode, nullptr, nullptr))
                close();
#else
#if defined(__ANDROID__)
            constexpr int family = AF_INET;
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port = htons(endpoint.port);
#else
            constexpr int family = AF_UNIX;
            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            std::memcpy(address.sun_path, endpoint.path.c_str(), endpoint.path.size() + 1);
#endif
            fd = socket(family, SOCK_STREAM, 0);
            if (fd == -1)
                return;
            if (fcntl(fd, F_SETFL, O_NONBLOCK) == -1 || fcntl(fd, F_SETFD, FD_CLOEXEC) == -1)
            {
                close();
                return;
            }
#if defined(__APPLE__)
            const int noSigPipe = 1;
            if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe)) == -1)
            {
                close();
                return;
            }
#endif
            if (::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0)
                return;
            if (errno == EINPROGRESS)
                connecting = true;
            else
                close();
#endif
        }

        Status status()
        {
#if defined(_WIN32)
            return handle == INVALID_HANDLE_VALUE ? Status::Closed : Status::Ready;
#else
            if (fd == -1)
                return Status::Closed;
            if (!connecting)
                return Status::Ready;
            pollfd pending{fd, POLLOUT, 0};
            const int polled = ::poll(&pending, 1, 0);
            if (polled == 0 || (polled < 0 && errno == EINTR))
                return Status::Connecting;
            int error = 0;
            socklen_t size = sizeof(error);
            if (polled < 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0 || error != 0)
            {
                close();
                return Status::Closed;
            }
            connecting = false;
            return Status::Ready;
#endif
        }

        void close()
        {
#if defined(_WIN32)
            if (handle != INVALID_HANDLE_VALUE)
                CloseHandle(std::exchange(handle, INVALID_HANDLE_VALUE));
#else
            if (fd != -1)
                ::close(std::exchange(fd, -1));
            connecting = false;
#endif
        }

        // Returns bytes received, 0 when idle, or -1 on disconnect.
        std::ptrdiff_t receive(char *input, size_t length)
        {
#if defined(_WIN32)
            DWORD bytes = 0;
            if (ReadFile(handle, input, static_cast<DWORD>(length), &bytes, nullptr))
                return bytes;
            return GetLastError() == ERROR_NO_DATA ? 0 : -1;
#else
            const auto bytes = recv(fd, input, length, 0);
            if (bytes > 0)
                return bytes;
            return bytes == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
#endif
        }

        // Returns the bytes written, 0 on backpressure, or -1 on disconnect.
        std::ptrdiff_t sendBytes(std::string_view bytes)
        {
#if defined(_WIN32)
            DWORD written = 0;
            if (WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr))
                return written;
            return -1;
#else
#if defined(__APPLE__)
            constexpr int flags = 0;
#else
            constexpr int flags = MSG_NOSIGNAL;
#endif
            const auto written = send(fd, bytes.data(), bytes.size(), flags);
            if (written == -1 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
                return 0;
            return written;
#endif
        }

    private:
#if defined(_WIN32)
        HANDLE handle = INVALID_HANDLE_VALUE;
#else
        int fd = -1;
        bool connecting = false;
#endif
    };

    struct Message
    {
        std::string line;
        bool casual = false;
    };

    std::string casualLine(std::string_view reason)
    {
        return "{\"t\":\"casual\",\"reason\":\"" + std::string(reason) + "\"}\n";
    }

    class Session
    {
    public:
        explicit Session(Endpoint endpoint) : endpoint(std::move(endpoint)) {}

        void add(std::string line)
        {
            if (messages.size() < maxQueuedMessages)
                messages.push_back({std::move(line)});
        }

        void markCasual(std::string_view reason)
        {
            if (!casualReason.empty())
                return;
            casualReason = reason;
            // This marker must survive a saturated queue and precede all
            // subsequently reported events.
            messages.push_back({casualLine(reason), true});
        }

        void pump()
        {
            auto status = connection.status();
            if (status == Connection::Status::Closed)
            {
                const auto now = Clock::now();
                if (now < nextConnect)
                    return;
                nextConnect = now + reconnectInterval;
                connection.open(endpoint);
                status = connection.status();
                prefix.clear();
#if defined(__ANDROID__)
                prefix = endpoint.key + "\n";
#endif
                prefix += hello;
                if (casualSent)
                    prefix += casualLine(casualReason);
                prefixOffset = 0;
                messageOffset = 0;
                command.clear();
                discardCommand = false;
            }
            if (status != Connection::Status::Ready)
                return;
            if (!writeLine(prefix, prefixOffset))
                return;
            char input[1024];
            const auto received = connection.receive(input, sizeof(input));
            if (received < 0)
            {
                connection.close();
                return;
            }
            if (received > 0 && !externalQuiet())
                readCommands({input, static_cast<size_t>(received)});
            while (!messages.empty())
            {
                const auto &message = messages.front();
                if (!writeLine(message.line, messageOffset))
                    return;
                casualSent |= message.casual;
                messages.pop_front();
                messageOffset = 0;
            }
        }

        void finish()
        {
            const auto deadline = Clock::now() + shutdownTimeout;
            pump();
            // A full pipe can leave a final event partly written. Give the
            // reader a bounded chance to catch up before closing the channel.
            while (!messages.empty() && connection.status() != Connection::Status::Closed && Clock::now() < deadline)
            {
                std::this_thread::sleep_for(shutdownPollInterval);
                pump();
            }
        }

        uint64_t frame = 0;

    private:
        void readCommands(std::string_view input)
        {
            for (const char character : input)
            {
                if (character == '\n')
                {
                    if (!discardCommand && isQuietCommand(command))
                    {
                        // As in the SDK, the launcher takes over toasts for this game session.
                        quiet.store(true, std::memory_order_release);
                        return;
                    }
                    command.clear();
                    discardCommand = false;
                }
                else if (!discardCommand)
                {
                    if (command.size() == maxCommandLength)
                        discardCommand = true;
                    else
                        command += character;
                }
            }
        }

        bool writeLine(std::string_view line, size_t &offset)
        {
            if (offset == line.size())
                return true;
            const auto written = connection.sendBytes(line.substr(offset));
            if (written < 0)
            {
                connection.close();
                return false;
            }
            offset += static_cast<size_t>(written);
            return offset == line.size();
        }

        Endpoint endpoint;
        Connection connection;
        Clock::time_point nextConnect{};
        std::string prefix;
        size_t prefixOffset = 0;
        std::string command;
        bool discardCommand = false;
        std::deque<Message> messages;
        size_t messageOffset = 0;
        std::string casualReason;
        bool casualSent = false;
    };

    std::mutex sessionMutex;
    std::atomic<bool> active{false};
    std::optional<Session> session;
#if defined(__ANDROID__)
    std::optional<Endpoint> androidEndpoint;
#endif
}

void startExternal()
{
    // Preparation runners and automated gameplay can inherit the desktop
    // launcher's environment. Only let the actual game use its session.
    if (std::getenv("PS2X_MODULE_CAPTURE") || std::getenv("PS2X_VU1_GEN") ||
        std::getenv("PS2X_INPUT_SCRIPT") || std::getenv("PS2X_EXIT_AT_FRAME") || std::getenv("SOTC_DIFFTEST"))
        return;

    std::lock_guard lock(sessionMutex);
    if (session)
        return;
#if defined(__ANDROID__)
    auto endpoint = std::exchange(androidEndpoint, std::nullopt);
#else
    const char *value = std::getenv("RL_SESSION");
    const auto endpoint = value ? endpointFrom(value) : std::nullopt;
#endif
    if (!endpoint)
        return;
    session.emplace(std::move(*endpoint));
    active.store(true, std::memory_order_release);
    session->pump();
}

void stopExternal()
{
    if (!active.load(std::memory_order_acquire))
        return;
    std::lock_guard lock(sessionMutex);
    if (session)
        session->finish();
    session.reset();
    active.store(false, std::memory_order_release);
    quiet.store(false, std::memory_order_release);
}

bool externalQuiet()
{
    return quiet.load(std::memory_order_acquire);
}

void pollExternal()
{
    if (!active.load(std::memory_order_acquire))
        return;
    std::lock_guard lock(sessionMutex);
    if (session)
    {
        ++session->frame;
        session->pump();
    }
}

void reportExternal(std::string_view id, bool casual)
{
    if (!active.load(std::memory_order_acquire) || !safeName(id))
        return;

    std::lock_guard lock(sessionMutex);
    if (!session)
        return;
    if (casual)
        session->markCasual("assisted_play");
    session->add("{\"t\":\"event\",\"name\":\"" + std::string(id) +
                 "\",\"frame\":" + std::to_string(session->frame) + "}\n");
}

void markExternalSaveLoaded()
{
    if (!active.load(std::memory_order_acquire))
        return;
    std::lock_guard lock(sessionMutex);
    if (session)
        session->add("{\"t\":\"save_loaded\",\"frame\":" + std::to_string(session->frame) + "}\n");
}

void markExternalCasual(const char *reason)
{
    if (!active.load(std::memory_order_acquire) || !reason || !safeName(reason))
        return;
    std::lock_guard lock(sessionMutex);
    if (session)
        session->markCasual(reason);
}

#if defined(__ANDROID__)
void setAndroidExternalSession(std::string_view value)
{
    std::lock_guard lock(sessionMutex);
    androidEndpoint = endpointFrom(value);
}
#endif
}
#else
namespace ps2x::achievements
{
    void startExternal() {}
    void stopExternal() {}
    void pollExternal() {}
    bool externalQuiet() { return false; }
    void reportExternal(std::string_view, bool) {}
    void markExternalSaveLoaded() {}
    void markExternalCasual(const char *) {}
}
#endif
