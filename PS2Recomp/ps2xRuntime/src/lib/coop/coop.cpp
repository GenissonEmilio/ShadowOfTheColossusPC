#include "runtime/coop.h"
#include "coop_jpeg.h"
#include "coop_wire.h"

#include <algorithm>
#include <bit>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace coop
{
namespace
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    constexpr auto kTick = 2ms;            // network loop period while idle
    constexpr auto kHelloTimeout = 5s;     // a new connection must introduce itself
    constexpr auto kConnectTimeout = 6s;
    constexpr auto kPeerTimeout = 6s;      // nothing heard: the other side is gone
    constexpr auto kPingEvery = 1s;
    constexpr auto kPadRepeat = 50ms;      // resend a held pad (state, not events)
    constexpr auto kLobbyQueryEvery = 1s;
    constexpr auto kLobbyForget = 4s;
    constexpr size_t kVideoBacklog = 384u << 10; // queued bytes that hold back the next picture
    constexpr size_t kAudioChunk = 960;          // frames per message (20 ms)
    constexpr int kJpegQuality = 72;

    void log(const char *format, const std::string &a = {}, const std::string &b = {})
    {
        std::fprintf(stderr, "[coop] ");
        std::fprintf(stderr, format, a.c_str(), b.c_str());
        std::fprintf(stderr, "\n");
    }

    // ---------------------------------------------------------------- sockets
#ifdef _WIN32
    using Sock = SOCKET;
    constexpr Sock kNoSocket = INVALID_SOCKET;
    using AddrLen = int;
#else
    using Sock = int;
    constexpr Sock kNoSocket = -1;
    using AddrLen = socklen_t;
#endif
#ifdef MSG_NOSIGNAL
    constexpr int kSendFlags = MSG_NOSIGNAL;
#else
    constexpr int kSendFlags = 0;
#endif

    bool startup()
    {
#ifdef _WIN32
        static const bool ready = []
        {
            WSADATA data;
            return WSAStartup(MAKEWORD(2, 2), &data) == 0;
        }();
        return ready;
#else
        return true;
#endif
    }

    void closeSocket(Sock &s)
    {
        if (s == kNoSocket)
            return;
#ifdef _WIN32
        closesocket(s);
#else
        ::close(s);
#endif
        s = kNoSocket;
    }

    bool wouldBlock()
    {
#ifdef _WIN32
        const int e = WSAGetLastError();
        return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY;
#else
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR;
#endif
    }

    bool prepare(Sock s)
    {
#ifdef _WIN32
        u_long on = 1;
        return ioctlsocket(s, FIONBIO, &on) == 0;
#else
        const int flags = fcntl(s, F_GETFL);
        return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0 && fcntl(s, F_SETFD, FD_CLOEXEC) == 0;
#endif
    }

    template <typename T>
    void option(Sock s, int level, int name, T value)
    {
        setsockopt(s, level, name, reinterpret_cast<const char *>(&value), sizeof(value));
    }

    Sock openSocket(int type)
    {
        if (!startup())
            return kNoSocket;
        Sock s = ::socket(AF_INET, type, type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP);
        if (s != kNoSocket && !prepare(s))
            closeSocket(s);
        return s;
    }

    std::string addressText(const sockaddr_in &a)
    {
        char text[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &a.sin_addr, text, sizeof(text));
        return text;
    }

    bool resolve(const std::string &name, uint16_t port, sockaddr_in &out)
    {
        out = {};
        out.sin_family = AF_INET;
        out.sin_port = htons(port);
        if (name.empty() || name.find('\0') != std::string::npos)
            return false;
        if (inet_pton(AF_INET, name.c_str(), &out.sin_addr) == 1)
            return true;
        if (!startup())
            return false;
        addrinfo hints{}, *found = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(name.c_str(), nullptr, &hints, &found) != 0 || !found)
            return false;
        out.sin_addr = reinterpret_cast<const sockaddr_in *>(found->ai_addr)->sin_addr;
        freeaddrinfo(found);
        return true;
    }

    // Broadcast addresses of the IPv4 interfaces that are up, plus the
    // limited broadcast (some systems send that on one interface only).
    std::vector<sockaddr_in> broadcastTargets(uint16_t port)
    {
        std::vector<sockaddr_in> targets;
        const auto add = [&](uint32_t hostOrder)
        {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
            a.sin_addr.s_addr = htonl(hostOrder);
            for (const auto &t : targets)
                if (t.sin_addr.s_addr == a.sin_addr.s_addr)
                    return;
            targets.push_back(a);
        };
#ifdef _WIN32
        // This machine's addresses; most home networks are /24, and the
        // limited broadcast below covers the rest of the main interface.
        char name[256]{};
        addrinfo hints{}, *found = nullptr;
        hints.ai_family = AF_INET;
        if (gethostname(name, sizeof(name) - 1) == 0 && getaddrinfo(name, nullptr, &hints, &found) == 0)
        {
            for (addrinfo *i = found; i; i = i->ai_next)
            {
                const uint32_t ip = ntohl(reinterpret_cast<const sockaddr_in *>(i->ai_addr)->sin_addr.s_addr);
                if ((ip >> 24) != 127u && (ip >> 16) != 0xA9FEu) // not loopback or link-local
                    add(ip | 0xFFu);
            }
            freeaddrinfo(found);
        }
#else
        ifaddrs *list = nullptr;
        if (getifaddrs(&list) == 0)
        {
            for (ifaddrs *i = list; i; i = i->ifa_next)
            {
                if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) ||
                    (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_BROADCAST) || !i->ifa_broadaddr)
                    continue;
                add(ntohl(reinterpret_cast<sockaddr_in *>(i->ifa_broadaddr)->sin_addr.s_addr));
            }
            freeifaddrs(list);
        }
#endif
        add(INADDR_BROADCAST);
        return targets;
    }

    // ------------------------------------------------------------- audio ring
    // One producer and one consumer, interleaved stereo frames.
    class AudioRing
    {
    public:
        static constexpr size_t kFrames = 1u << 15; // ~0.68 s
        void clear()
        {
            read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
        }
        size_t available() const
        {
            return write_.load(std::memory_order_acquire) - read_.load(std::memory_order_acquire);
        }
        void push(const int16_t *pcm, size_t frames)
        {
            size_t w = write_.load(std::memory_order_relaxed);
            const size_t r = read_.load(std::memory_order_acquire);
            frames = std::min(frames, kFrames - (w - r)); // full: the newest are dropped
            for (size_t i = 0; i < frames; ++i, ++w)
            {
                samples_[(w % kFrames) * 2u] = pcm[i * 2u];
                samples_[(w % kFrames) * 2u + 1u] = pcm[i * 2u + 1u];
            }
            write_.store(w, std::memory_order_release);
        }
        size_t pop(int16_t *out, size_t frames)
        {
            size_t r = read_.load(std::memory_order_relaxed);
            const size_t w = write_.load(std::memory_order_acquire);
            frames = std::min(frames, w - r);
            for (size_t i = 0; i < frames; ++i, ++r)
            {
                out[i * 2u] = samples_[(r % kFrames) * 2u];
                out[i * 2u + 1u] = samples_[(r % kFrames) * 2u + 1u];
            }
            read_.store(r, std::memory_order_release);
            return frames;
        }
        void skip(size_t frames)
        {
            const size_t r = read_.load(std::memory_order_relaxed);
            const size_t w = write_.load(std::memory_order_acquire);
            read_.store(r + std::min(frames, w - r), std::memory_order_release);
        }

    private:
        std::array<int16_t, kFrames * 2u> samples_{};
        std::atomic<size_t> read_{0}, write_{0};
    };

    // -------------------------------------------------------------- pictures
    // A slot that keeps only the newest item: older pictures are worthless.
    struct Picture
    {
        std::vector<uint8_t> bytes; // RGBA (raw) or JPEG
        int width = 0, height = 0, stride = 0;
        uint64_t serial = 0;
    };

    class Codec
    {
    public:
        ~Codec() { stop(); }
        void start()
        {
            std::lock_guard lock(mutex_);
            if (thread_.joinable())
                return;
            quit_ = false;
            thread_ = std::thread([this] { run(); });
        }
        void stop()
        {
            {
                std::lock_guard lock(mutex_);
                quit_ = true;
            }
            wake_.notify_all();
            if (thread_.joinable())
                thread_.join();
            std::lock_guard lock(mutex_);
            rawIn_ = {};
            jpegIn_ = {};
            hasRaw_ = hasJpeg_ = false;
            encoded_.clear();
            hasEncoded_ = false;
        }
        // Host: offer a picture (a negative stride walks rows bottom-up).
        // False while the last one is still in work.
        bool offer(const uint8_t *rgba, int width, int height, int stride)
        {
            std::lock_guard lock(mutex_);
            if (hasRaw_ || busy_ || hasEncoded_ || !thread_.joinable())
                return false;
            rawIn_.bytes.resize(static_cast<size_t>(height) * width * 4u);
            for (int y = 0; y < height; ++y)
                std::memcpy(rawIn_.bytes.data() + static_cast<size_t>(y) * width * 4u,
                            rgba + static_cast<std::ptrdiff_t>(y) * stride, static_cast<size_t>(width) * 4u);
            rawIn_.width = width;
            rawIn_.height = height;
            rawIn_.stride = width * 4;
            hasRaw_ = true;
            wake_.notify_all();
            return true;
        }
        // Host: the compressed picture, once.
        bool takeEncoded(std::vector<uint8_t> &jpeg, int &width, int &height)
        {
            std::lock_guard lock(mutex_);
            if (!hasEncoded_)
                return false;
            jpeg.swap(encoded_);
            width = encodedWidth_;
            height = encodedHeight_;
            hasEncoded_ = false;
            return true;
        }
        // Guest: a received picture (replaces one not decoded yet).
        void received(const uint8_t *jpeg, size_t size)
        {
            std::lock_guard lock(mutex_);
            jpegIn_.bytes.assign(jpeg, jpeg + size);
            hasJpeg_ = true;
            wake_.notify_all();
        }
        bool latest(std::vector<uint8_t> &rgba, int &width, int &height, uint64_t &serial)
        {
            std::lock_guard lock(mutex_);
            if (decoded_.serial == 0 || decoded_.serial == serial)
                return false;
            rgba = decoded_.bytes;
            width = decoded_.width;
            height = decoded_.height;
            serial = decoded_.serial;
            return true;
        }
        void forgetDecoded()
        {
            std::lock_guard lock(mutex_);
            decoded_.bytes.clear();
            decoded_.width = decoded_.height = 0;
            ++decoded_.serial; // a viewer drops what it showed
        }

    private:
        void run()
        {
            std::vector<uint8_t> work, result;
            for (;;)
            {
                Picture raw;
                bool encode = false;
                {
                    std::unique_lock lock(mutex_);
                    wake_.wait(lock, [&] { return quit_ || hasRaw_ || hasJpeg_; });
                    if (quit_)
                        return;
                    if (hasRaw_)
                    {
                        raw = std::move(rawIn_);
                        rawIn_ = {};
                        hasRaw_ = false;
                        encode = true;
                    }
                    else
                    {
                        work.swap(jpegIn_.bytes);
                        jpegIn_.bytes.clear();
                        hasJpeg_ = false;
                    }
                    busy_ = true;
                }
                if (encode)
                {
                    const bool ok = jpeg::encode(raw.bytes.data(), raw.width, raw.height, raw.stride, kJpegQuality, result);
                    std::lock_guard lock(mutex_);
                    busy_ = false;
                    if (ok)
                    {
                        encoded_.swap(result);
                        encodedWidth_ = raw.width;
                        encodedHeight_ = raw.height;
                        hasEncoded_ = true;
                    }
                }
                else
                {
                    int w = 0, h = 0;
                    const bool ok = jpeg::decode(work.data(), work.size(), result, w, h);
                    std::lock_guard lock(mutex_);
                    busy_ = false;
                    if (ok)
                    {
                        decoded_.bytes.swap(result);
                        decoded_.width = w;
                        decoded_.height = h;
                        ++decoded_.serial;
                    }
                }
            }
        }

        std::mutex mutex_;
        std::condition_variable wake_;
        std::thread thread_;
        bool quit_ = false, busy_ = false;
        Picture rawIn_, jpegIn_, decoded_;
        bool hasRaw_ = false, hasJpeg_ = false;
        std::vector<uint8_t> encoded_;
        int encodedWidth_ = 0, encodedHeight_ = 0;
        bool hasEncoded_ = false;
    };

    // ------------------------------------------------------------ connection
    struct Connection
    {
        Sock socket = kNoSocket;
        sockaddr_in peer{};
        wire::Framer in;
        std::deque<std::vector<uint8_t>> out;
        size_t sentOfFront = 0, queued = 0;
        Clock::time_point heard{}, pinged{};
        bool introduced = false; // host: Hello accepted / guest: Welcome received
        bool closing = false;    // flush what is queued, then close

        bool open() const { return socket != kNoSocket; }
        void close()
        {
            closeSocket(socket);
            in = {};
            out.clear();
            sentOfFront = queued = 0;
            introduced = closing = false;
        }
        void queue(std::vector<uint8_t> bytes)
        {
            queued += bytes.size();
            out.push_back(std::move(bytes));
        }
        // False when the connection broke.
        bool flush()
        {
            while (!out.empty())
            {
                const auto &front = out.front();
                const int n = static_cast<int>(::send(socket, reinterpret_cast<const char *>(front.data() + sentOfFront),
                                                      static_cast<int>(front.size() - sentOfFront), kSendFlags));
                if (n < 0)
                    return wouldBlock();
                sentOfFront += static_cast<size_t>(n);
                queued -= static_cast<size_t>(n);
                if (sentOfFront < front.size())
                    return true;
                out.pop_front();
                sentOfFront = 0;
            }
            return !closing;
        }
        // False when the connection closed or broke. What arrived before the
        // close stays in `in`: a refusal is read before the connection ends.
        bool receive()
        {
            uint8_t buffer[64u << 10];
            for (int round = 0; round < 64; ++round)
            {
                const int n = static_cast<int>(::recv(socket, reinterpret_cast<char *>(buffer), sizeof(buffer), 0));
                if (n == 0)
                    return false;
                if (n < 0)
                    return wouldBlock();
                in.feed(buffer, static_cast<size_t>(n));
                heard = Clock::now();
            }
            return true;
        }
    };

    uint64_t nowUs()
    {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
    }

    // --------------------------------------------------------------- session
    struct Session
    {
        std::mutex mutex; // guards the fields below the line
        std::thread thread;
        std::atomic<bool> quit{false};

        Codec codec;
        AudioRing audioOut; // host: game sound waiting to be sent
        AudioRing audioIn;  // guest: host sound waiting to be played
        std::atomic<bool> audioPrimed{false};
        std::atomic<uint64_t> remotePad{0}; // host: packed coop::Pad
        std::atomic<uint64_t> localPad{0};  // guest: packed coop::Pad
        std::atomic<bool> peerConnected{false};
        std::mutex statusMutex;
        Status hostStatus, guestStatus; // host: to send; guest: received
        uint64_t statusSerial = 0;      // host: bumped on a change

        ~Session()
        {
            quit = true; // a program that exits while still in a session
            if (thread.joinable())
                thread.join();
        }

        // ----
        Identity identity{"", "", ""}; // configure() fills the name
        std::atomic<Role> role{Role::Off}; // read without the lock (audio thread)
        State state = State::Off;
        Error error = Error::None;
        std::string peerName;
        int latency = -1;
        uint16_t port = 0;

        void set(State s, Error e = Error::None)
        {
            std::lock_guard lock(mutex);
            state = s;
            if (s == State::Failed || e != Error::None)
                error = e;
            if (s == State::Connected)
                error = Error::None;
        }
    };


    Session &session()
    {
        static Session s;
        return s;
    }

    uint64_t pack(const Pad &p)
    {
        return 1ull << 48 | static_cast<uint64_t>(p.buttons) | static_cast<uint64_t>(p.rx) << 16 |
               static_cast<uint64_t>(p.ry) << 24 | static_cast<uint64_t>(p.lx) << 32 | static_cast<uint64_t>(p.ly) << 40;
    }
    Pad unpack(uint64_t v)
    {
        Pad p;
        if (!(v >> 48))
            return p; // nothing received: released
        p.buttons = static_cast<uint16_t>(v);
        p.rx = static_cast<uint8_t>(v >> 16);
        p.ry = static_cast<uint8_t>(v >> 24);
        p.lx = static_cast<uint8_t>(v >> 32);
        p.ly = static_cast<uint8_t>(v >> 40);
        return p;
    }

    Identity identityCopy()
    {
        Session &s = session();
        std::lock_guard lock(s.mutex);
        return s.identity;
    }

    // Waits until a socket is readable (or writable, when asked) or the tick passes.
    void wait(std::initializer_list<Sock> readable, Sock writable)
    {
        constexpr int tickMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(kTick).count());
#ifdef _WIN32
        fd_set reads, writes;
        FD_ZERO(&reads);
        FD_ZERO(&writes);
        bool any = false;
        for (Sock s : readable)
            if (s != kNoSocket)
            {
                FD_SET(s, &reads);
                any = true;
            }
        if (writable != kNoSocket)
        {
            FD_SET(writable, &writes);
            any = true;
        }
        if (!any)
        {
            std::this_thread::sleep_for(kTick);
            return;
        }
        timeval timeout{0, tickMs * 1000};
        select(0, &reads, writable != kNoSocket ? &writes : nullptr, nullptr, &timeout);
#else
        pollfd fds[8];
        nfds_t count = 0;
        for (Sock s : readable)
            if (s != kNoSocket && count < 7)
                fds[count++] = {s, POLLIN, 0};
        if (writable != kNoSocket)
            fds[count++] = {writable, POLLOUT, 0};
        if (!count)
        {
            std::this_thread::sleep_for(kTick);
            return;
        }
        poll(fds, count, tickMs);
#endif
    }

    // True once a non-blocking connect() finished; `failed` tells how.
    bool connectDone(Sock s, bool &failed)
    {
        failed = false;
#ifdef _WIN32
        fd_set writes, errors;
        FD_ZERO(&writes);
        FD_ZERO(&errors);
        FD_SET(s, &writes);
        FD_SET(s, &errors);
        timeval zero{0, 0};
        if (select(0, nullptr, &writes, &errors, &zero) <= 0)
            return false;
        failed = FD_ISSET(s, &errors) != 0;
#else
        pollfd fd{s, POLLOUT, 0};
        if (poll(&fd, 1, 0) <= 0)
            return false;
        failed = (fd.revents & (POLLERR | POLLHUP)) != 0;
#endif
        int problem = 0;
        AddrLen length = sizeof(problem);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&problem), &length);
        failed = failed || problem != 0;
        return true;
    }

    // Shared by both roles: pings, the peer timeout and answering pings.
    // Returns false when the message was not one of these.
    bool common(Connection &c, wire::Kind kind, const uint8_t *body, size_t size)
    {
        Session &s = session();
        if (kind == wire::Kind::Ping)
        {
            wire::Writer w;
            wire::Reader r(body, size);
            w.u64(r.u64());
            c.queue(wire::message(wire::Kind::Pong, w));
            return true;
        }
        if (kind == wire::Kind::Pong)
        {
            wire::Reader r(body, size);
            const uint64_t sent = r.u64();
            const uint64_t now = nowUs();
            if (r.ok && sent <= now)
            {
                std::lock_guard lock(s.mutex);
                s.latency = static_cast<int>((now - sent) / 1000u);
            }
            return true;
        }
        return false;
    }

    void keepAlive(Connection &c)
    {
        const auto now = Clock::now();
        if (now - c.pinged >= kPingEvery)
        {
            c.pinged = now;
            wire::Writer w;
            w.u64(nowUs());
            c.queue(wire::message(wire::Kind::Ping, w));
        }
    }

    // ------------------------------------------------------------------ host
    void runHost(uint16_t port, Sock listener, Sock discovery)
    {
        Session &s = session();
        // Names this session in lobby answers.
        const uint64_t sessionId = (nowUs() << 16) ^ (static_cast<uint64_t>(port) << 48) ^
                                   static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&s) >> 4);
        Connection guest;
        std::vector<Connection> refusing; // told "full" or "incompatible", closing
        std::vector<uint8_t> jpeg;
        uint32_t videoSerial = 0;
        uint64_t sentStatus = 0;
        std::array<int16_t, kAudioChunk * 2u> chunk{};

        const auto dropGuest = [&](const char *why)
        {
            if (guest.open())
                log("guest left (%s)", why);
            guest.close();
            s.peerConnected = false;
            s.remotePad = 0;
            s.audioOut.clear();
            {
                std::lock_guard lock(s.mutex);
                s.peerName.clear();
                s.latency = -1;
            }
            s.set(State::Waiting);
        };

        while (!s.quit)
        {
            wait({listener, discovery, guest.socket}, guest.open() && !guest.out.empty() ? guest.socket : kNoSocket);
            const auto now = Clock::now();

            // New connections: the first one plays; the others are told why not.
            for (int i = 0; i < 4; ++i)
            {
                sockaddr_in from{};
                AddrLen length = sizeof(from);
                Sock incoming = ::accept(listener, reinterpret_cast<sockaddr *>(&from), &length);
                if (incoming == kNoSocket)
                    break;
                if (!prepare(incoming))
                {
                    closeSocket(incoming);
                    continue;
                }
                option(incoming, IPPROTO_TCP, TCP_NODELAY, 1);
                Connection c;
                c.socket = incoming;
                c.peer = from;
                c.heard = c.pinged = now;
                if (guest.open())
                {
                    wire::Writer w;
                    w.u8(static_cast<uint8_t>(Error::Full));
                    c.queue(wire::message(wire::Kind::Reject, w));
                    c.closing = true;
                    refusing.push_back(std::move(c));
                }
                else
                {
                    guest = std::move(c);
                    log("connection from %s", addressText(from));
                }
            }

            // Lobby queries.
            if (discovery != kNoSocket)
                for (int i = 0; i < 8; ++i)
                {
                    uint8_t packet[512];
                    sockaddr_in from{};
                    AddrLen length = sizeof(from);
                    const int n = static_cast<int>(::recvfrom(discovery, reinterpret_cast<char *>(packet), sizeof(packet), 0,
                                                              reinterpret_cast<sockaddr *>(&from), &length));
                    if (n <= 0)
                        break;
                    if (!wire::isQuery(packet, static_cast<size_t>(n)))
                        continue;
                    wire::Answer answer;
                    answer.port = port;
                    answer.open = !s.peerConnected;
                    answer.session = sessionId;
                    answer.identity = identityCopy();
                    const auto bytes = wire::encode(answer);
                    ::sendto(discovery, reinterpret_cast<const char *>(bytes.data()), static_cast<int>(bytes.size()), 0,
                             reinterpret_cast<const sockaddr *>(&from), sizeof(from));
                }

            for (auto it = refusing.begin(); it != refusing.end();)
            {
                if (!it->flush() || it->out.empty() || now - it->heard > kHelloTimeout)
                {
                    it->close();
                    it = refusing.erase(it);
                }
                else
                    ++it;
            }

            if (!guest.open())
                continue;
            const bool stillOpen = guest.receive();
            bool broken = false;
            for (;;)
            {
                bool complete = false;
                wire::Kind kind{};
                const uint8_t *body = nullptr;
                size_t size = 0;
                if (!guest.in.next(complete, kind, body, size))
                {
                    broken = true;
                    break;
                }
                if (!complete)
                    break;
                if (!guest.introduced)
                {
                    const auto hello = kind == wire::Kind::Hello ? wire::decodeHello(body, size) : std::nullopt;
                    const Identity mine = identityCopy();
                    if (!hello || !wire::compatible(hello->protocol, mine, hello->identity))
                    {
                        wire::Writer w;
                        w.u8(static_cast<uint8_t>(Error::Incompatible));
                        guest.queue(wire::message(wire::Kind::Reject, w));
                        guest.closing = true;
                        log("refused %s: another edition or version", hello ? hello->identity.name : std::string("?"));
                        break;
                    }
                    wire::Writer w;
                    w.text(mine.name);
                    guest.queue(wire::message(wire::Kind::Welcome, w));
                    guest.introduced = true;
                    {
                        std::lock_guard lock(s.mutex);
                        s.peerName = hello->identity.name;
                    }
                    s.audioOut.clear();
                    s.peerConnected = true;
                    sentStatus = ~0ull; // the new guest gets the gauges
                    s.set(State::Connected);
                    log("%s joined", hello->identity.name);
                    continue;
                }
                if (common(guest, kind, body, size))
                    continue;
                if (kind == wire::Kind::Pad)
                {
                    if (const auto pad = wire::decodePad(body, size))
                        s.remotePad = pack(*pad);
                }
                else if (kind == wire::Kind::Bye)
                {
                    broken = true;
                    break;
                }
            }
            if (broken || !stillOpen)
            {
                dropGuest(broken ? "left" : "closed");
                continue;
            }
            if (!guest.introduced && now - guest.heard > kHelloTimeout)
            {
                dropGuest("no introduction");
                continue;
            }
            if (guest.introduced && !guest.closing)
            {
                keepAlive(guest);
                // Sound first: it is small and a gap is heard.
                while (s.audioOut.available() >= kAudioChunk)
                {
                    const size_t frames = s.audioOut.pop(chunk.data(), kAudioChunk);
                    wire::Writer w;
                    w.u16(static_cast<uint16_t>(frames));
                    w.raw(chunk.data(), frames * 4u);
                    guest.queue(wire::message(wire::Kind::Audio, w));
                }
                {
                    Status status;
                    uint64_t serial;
                    {
                        std::lock_guard lock(s.statusMutex);
                        status = s.hostStatus;
                        serial = s.statusSerial;
                    }
                    if (serial != sentStatus)
                    {
                        sentStatus = serial;
                        wire::Writer w;
                        w.u8(status.shown ? 1u : 0u);
                        for (float v : {status.life, status.lifeMax, status.grip, status.gripMax, status.charge})
                            w.u32(std::bit_cast<uint32_t>(v));
                        guest.queue(wire::message(wire::Kind::Status, w));
                    }
                }
                int width = 0, height = 0;
                if (guest.queued < kVideoBacklog && s.codec.takeEncoded(jpeg, width, height))
                {
                    wire::Writer w;
                    w.bytes.reserve(jpeg.size() + 16u);
                    w.u32(++videoSerial);
                    w.u16(static_cast<uint16_t>(width));
                    w.u16(static_cast<uint16_t>(height));
                    w.u8(static_cast<uint8_t>(wire::Codec::Jpeg));
                    w.raw(jpeg.data(), jpeg.size());
                    guest.queue(wire::message(wire::Kind::Video, w));
                }
            }
            if (!guest.flush())
            {
                dropGuest(guest.closing ? "refused" : "send failed");
                continue;
            }
            if (now - guest.heard > kPeerTimeout)
                dropGuest("timed out");
        }
        if (guest.open())
        {
            guest.queue(wire::message(wire::Kind::Bye));
            guest.flush();
        }
        guest.close();
        for (auto &c : refusing)
            c.close();
        closeSocket(listener);
        closeSocket(discovery);
    }

    // ----------------------------------------------------------------- guest
    void runGuest(sockaddr_in host)
    {
        Session &s = session();
        Connection c;
        c.socket = openSocket(SOCK_STREAM);
        if (c.socket == kNoSocket)
        {
            s.set(State::Failed, Error::Refused);
            return;
        }
        option(c.socket, IPPROTO_TCP, TCP_NODELAY, 1);
        c.peer = host;
        const auto started = Clock::now();
        if (::connect(c.socket, reinterpret_cast<const sockaddr *>(&host), sizeof(host)) != 0 && !wouldBlock())
        {
            c.close();
            s.set(State::Failed, Error::Refused);
            return;
        }
        // Wait for the connection to be made.
        for (;;)
        {
            if (s.quit)
            {
                c.close();
                return;
            }
            wait({}, c.socket);
            bool failed = false;
            if (connectDone(c.socket, failed))
            {
                if (failed)
                {
                    c.close();
                    s.set(State::Failed, Error::Refused);
                    return;
                }
                break;
            }
            if (Clock::now() - started > kConnectTimeout)
            {
                c.close();
                s.set(State::Failed, Error::Timeout);
                return;
            }
        }
        c.heard = c.pinged = Clock::now();
        wire::Hello hello;
        hello.identity = identityCopy();
        c.queue(wire::message(wire::Kind::Hello, wire::encode(hello)));
        uint64_t sentPad = 0;
        auto padSentAt = Clock::now();
        Error failure = Error::Lost;

        while (!s.quit)
        {
            wait({c.socket}, !c.out.empty() ? c.socket : kNoSocket);
            const auto now = Clock::now();
            const bool stillOpen = c.receive();
            bool done = false;
            for (;;)
            {
                bool complete = false;
                wire::Kind kind{};
                const uint8_t *body = nullptr;
                size_t size = 0;
                if (!c.in.next(complete, kind, body, size))
                {
                    done = true;
                    break;
                }
                if (!complete)
                    break;
                if (common(c, kind, body, size))
                    continue;
                switch (kind)
                {
                case wire::Kind::Welcome:
                {
                    wire::Reader r(body, size);
                    const std::string name = r.text();
                    {
                        std::lock_guard lock(s.mutex);
                        s.peerName = name;
                    }
                    c.introduced = true;
                    s.audioIn.clear();
                    s.audioPrimed = false;
                    s.peerConnected = true;
                    s.set(State::Connected);
                    log("joined %s", name);
                    break;
                }
                case wire::Kind::Reject:
                {
                    wire::Reader r(body, size);
                    const auto code = static_cast<Error>(r.u8());
                    failure = code == Error::Full ? Error::Full : Error::Incompatible;
                    done = true;
                    break;
                }
                case wire::Kind::Video:
                {
                    wire::Reader r(body, size);
                    r.u32();
                    r.u16();
                    r.u16();
                    const auto codec = static_cast<wire::Codec>(r.u8());
                    if (r.ok && codec == wire::Codec::Jpeg && r.left > 0)
                        s.codec.received(r.p, r.left);
                    break;
                }
                case wire::Kind::Audio:
                {
                    wire::Reader r(body, size);
                    const size_t frames = r.u16();
                    const uint8_t *pcm = frames <= wire::kMaxAudioFrames ? r.raw(frames * 4u) : nullptr;
                    if (pcm)
                    {
                        static thread_local std::vector<int16_t> samples;
                        samples.resize(frames * 2u);
                        std::memcpy(samples.data(), pcm, frames * 4u); // little-endian hosts only
                        s.audioIn.push(samples.data(), frames);
                    }
                    break;
                }
                case wire::Kind::Status:
                {
                    wire::Reader r(body, size);
                    Status status;
                    status.shown = r.u8() != 0;
                    for (float *v : {&status.life, &status.lifeMax, &status.grip, &status.gripMax, &status.charge})
                        *v = std::bit_cast<float>(r.u32());
                    if (r.ok)
                    {
                        std::lock_guard lock(s.statusMutex);
                        s.guestStatus = status;
                    }
                    break;
                }
                case wire::Kind::Bye:
                    done = true;
                    break;
                default:
                    break;
                }
                if (done)
                    break;
            }
            if (done || !stillOpen)
                break;
            if (c.introduced)
            {
                keepAlive(c);
                const uint64_t pad = s.localPad.load();
                if (pad != sentPad || now - padSentAt >= kPadRepeat)
                {
                    sentPad = pad;
                    padSentAt = now;
                    c.queue(wire::message(wire::Kind::Pad, wire::encode(unpack(pad))));
                }
            }
            else if (now - started > kConnectTimeout + kHelloTimeout)
            {
                failure = Error::Timeout;
                break;
            }
            if (!c.flush())
                break;
            if (now - c.heard > kPeerTimeout)
            {
                failure = Error::Timeout;
                break;
            }
        }
        const bool leaving = s.quit;
        if (leaving && c.open())
        {
            c.queue(wire::message(wire::Kind::Bye));
            c.flush();
        }
        c.close();
        s.peerConnected = false;
        s.audioIn.clear();
        s.codec.forgetDecoded();
        if (!leaving)
        {
            log(failure == Error::Incompatible ? "refused: another edition or version" : "session ended");
            s.set(State::Failed, failure);
        }
    }

    // ----------------------------------------------------------------- lobby
    struct Lobby
    {
        std::mutex mutex;
        std::thread thread;
        std::atomic<bool> quit{false};
        struct Seen
        {
            LobbyEntry entry;
            Clock::time_point at;
        };
        std::map<std::string, Seen> hosts;
        std::vector<std::string> targets;
        ~Lobby()
        {
            quit = true;
            if (thread.joinable())
                thread.join();
        }
    };

    Lobby &lobbyState()
    {
        static Lobby l;
        return l;
    }

    void runLobby()
    {
        Lobby &l = lobbyState();
        Sock sock = openSocket(SOCK_DGRAM);
        if (sock == kNoSocket)
            return;
        option(sock, SOL_SOCKET, SO_BROADCAST, 1);
        sockaddr_in any{};
        any.sin_family = AF_INET;
        any.sin_addr.s_addr = htonl(INADDR_ANY);
        ::bind(sock, reinterpret_cast<const sockaddr *>(&any), sizeof(any));
        const auto query = wire::query();
        auto lastQuery = Clock::now() - kLobbyQueryEvery;
        while (!l.quit)
        {
            const auto now = Clock::now();
            if (now - lastQuery >= kLobbyQueryEvery)
            {
                lastQuery = now;
                auto targets = broadcastTargets(kDiscoveryPort);
                std::vector<std::string> extra;
                {
                    std::lock_guard lock(l.mutex);
                    extra = l.targets;
                }
                for (const auto &name : extra)
                {
                    sockaddr_in a{};
                    if (resolve(name, kDiscoveryPort, a))
                        targets.push_back(a);
                }
                for (const auto &t : targets)
                    ::sendto(sock, reinterpret_cast<const char *>(query.data()), static_cast<int>(query.size()), 0,
                             reinterpret_cast<const sockaddr *>(&t), sizeof(t));
                std::lock_guard lock(l.mutex);
                for (auto it = l.hosts.begin(); it != l.hosts.end();)
                    it = now - it->second.at > kLobbyForget ? l.hosts.erase(it) : std::next(it);
            }
            wait({sock}, kNoSocket);
            for (int i = 0; i < 16; ++i)
            {
                uint8_t packet[512];
                sockaddr_in from{};
                AddrLen length = sizeof(from);
                const int n = static_cast<int>(::recvfrom(sock, reinterpret_cast<char *>(packet), sizeof(packet), 0,
                                                          reinterpret_cast<sockaddr *>(&from), &length));
                if (n <= 0)
                    break;
                const auto answer = wire::decodeAnswer(packet, static_cast<size_t>(n));
                if (!answer)
                    continue;
                LobbyEntry e;
                e.name = answer->identity.name;
                e.address = addressText(from);
                e.port = answer->port;
                e.edition = answer->identity.edition;
                e.version = answer->identity.version;
                e.open = answer->open;
                e.compatible = wire::compatible(answer->protocol, identityCopy(), answer->identity);
                // One entry per session: a host answering through several
                // interfaces keeps the address it was first heard on.
                std::lock_guard lock(l.mutex);
                const std::string key = std::to_string(answer->session);
                const auto known = l.hosts.find(key);
                if (known != l.hosts.end())
                    e.address = known->second.entry.address;
                l.hosts[key] = {e, Clock::now()};
            }
        }
        closeSocket(sock);
    }

    void stopSession()
    {
        Session &s = session();
        s.quit = true;
        if (s.thread.joinable())
            s.thread.join();
        s.codec.stop();
        s.quit = false;
        s.peerConnected = false;
        s.remotePad = 0;
        s.localPad = 0;
        s.audioOut.clear();
        s.audioIn.clear();
        std::lock_guard lock(s.mutex);
        s.role = Role::Off;
        s.state = State::Off;
        s.peerName.clear();
        s.latency = -1;
        s.port = 0;
    }
}

void configure(const Identity &identity)
{
    Session &s = session();
    std::lock_guard lock(s.mutex);
    const Identity previous = s.identity;
    s.identity = identity;
    if (s.identity.edition.empty())
        s.identity.edition = previous.edition;
    if (s.identity.version.empty())
        s.identity.version = previous.version;
    if (s.identity.name.empty())
    {
        // The computer's name; phones all call themselves "localhost".
        char name[256]{};
        if (startup() && gethostname(name, sizeof(name) - 1) == 0 && name[0] && std::strcmp(name, "localhost") != 0)
            s.identity.name = name;
        else
#if defined(__ANDROID__)
            s.identity.name = "Android";
#else
            s.identity.name = "Wander";
#endif
    }
}

namespace
{
    void ensureName()
    {
        if (identityCopy().name.empty())
            configure({});
    }
}

bool host(uint16_t port)
{
    stopSession();
    ensureName();
    Session &s = session();
    const auto fail = [&](Error e)
    {
        std::lock_guard lock(s.mutex);
        s.role = Role::Host;
        s.state = State::Failed;
        s.error = e;
        return false;
    };
    Sock listener = openSocket(SOCK_STREAM);
    if (listener == kNoSocket)
        return fail(Error::Listen);
#ifdef _WIN32
    option(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
    option(listener, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    any.sin_port = htons(port);
    if (::bind(listener, reinterpret_cast<const sockaddr *>(&any), sizeof(any)) != 0 || ::listen(listener, 4) != 0)
    {
        closeSocket(listener);
        return fail(Error::Listen);
    }
    sockaddr_in bound{};
    AddrLen length = sizeof(bound);
    getsockname(listener, reinterpret_cast<sockaddr *>(&bound), &length);
    const uint16_t actualPort = ntohs(bound.sin_port);

    // The lobby answer is optional: a second host on this machine just is not listed.
    Sock discovery = openSocket(SOCK_DGRAM);
    if (discovery != kNoSocket)
    {
        option(discovery, SOL_SOCKET, SO_BROADCAST, 1);
        sockaddr_in lobby = any;
        lobby.sin_port = htons(kDiscoveryPort);
        if (::bind(discovery, reinterpret_cast<const sockaddr *>(&lobby), sizeof(lobby)) != 0)
        {
            log("lobby port in use: hosting without the lobby");
            closeSocket(discovery);
        }
    }
    {
        std::lock_guard lock(s.mutex);
        s.role = Role::Host;
        s.state = State::Waiting;
        s.error = Error::None;
        s.port = actualPort;
    }
    s.codec.start();
    s.thread = std::thread(runHost, actualPort, listener, discovery);
    log("hosting on port %s", std::to_string(actualPort));
    return true;
}

bool join(const std::string &address, uint16_t port)
{
    stopSession();
    ensureName();
    Session &s = session();
    sockaddr_in target{};
    if (!startup() || !resolve(address, port, target))
    {
        std::lock_guard lock(s.mutex);
        s.role = Role::Guest;
        s.state = State::Failed;
        s.error = Error::Address;
        return false;
    }
    {
        std::lock_guard lock(s.mutex);
        s.role = Role::Guest;
        s.state = State::Connecting;
        s.error = Error::None;
    }
    s.codec.start();
    s.thread = std::thread(runGuest, target);
    log("joining %s", addressText(target));
    return true;
}

void leave() { stopSession(); }

Role role() { return session().role.load(); }

State state()
{
    Session &s = session();
    std::lock_guard lock(s.mutex);
    return s.state;
}

Error error()
{
    Session &s = session();
    std::lock_guard lock(s.mutex);
    return s.error;
}

bool connected() { return session().peerConnected.load(); }

std::string peerName()
{
    Session &s = session();
    std::lock_guard lock(s.mutex);
    return s.peerName;
}

int latencyMs()
{
    Session &s = session();
    std::lock_guard lock(s.mutex);
    return s.latency;
}

std::string localAddress()
{
    // The interface a packet to the internet would leave by. connect() on a
    // UDP socket only chooses the route: nothing is sent.
    Sock probe = openSocket(SOCK_DGRAM);
    if (probe == kNoSocket)
        return {};
    sockaddr_in outside{};
    outside.sin_family = AF_INET;
    outside.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &outside.sin_addr); // TEST-NET-1, never answered
    std::string text;
    if (::connect(probe, reinterpret_cast<const sockaddr *>(&outside), sizeof(outside)) == 0)
    {
        sockaddr_in local{};
        AddrLen length = sizeof(local);
        if (getsockname(probe, reinterpret_cast<sockaddr *>(&local), &length) == 0 && local.sin_addr.s_addr != 0)
            text = addressText(local);
    }
    closeSocket(probe);
    return text;
}

uint16_t hostPort()
{
    Session &s = session();
    std::lock_guard lock(s.mutex);
    return s.role == Role::Host && s.state != State::Failed ? s.port : 0;
}

void startLobby()
{
    Lobby &l = lobbyState();
    if (l.thread.joinable())
        return;
    l.quit = false;
    {
        std::lock_guard lock(l.mutex);
        l.hosts.clear();
    }
    l.thread = std::thread(runLobby);
}

void stopLobby()
{
    Lobby &l = lobbyState();
    l.quit = true;
    if (l.thread.joinable())
        l.thread.join();
    std::lock_guard lock(l.mutex);
    l.hosts.clear();
}

std::vector<LobbyEntry> lobby()
{
    Lobby &l = lobbyState();
    std::lock_guard lock(l.mutex);
    std::vector<LobbyEntry> list;
    for (const auto &[key, seen] : l.hosts)
        list.push_back(seen.entry);
    return list;
}

void addLobbyTarget(const std::string &address)
{
    Lobby &l = lobbyState();
    std::lock_guard lock(l.mutex);
    l.targets.push_back(address);
}

Pad remotePad() { return unpack(session().remotePad.load()); }

bool wantsVideo()
{
    Session &s = session();
    return s.peerConnected.load() && role() == Role::Host;
}

void submitVideo(const uint8_t *rgba, int width, int height, int stride)
{
    if (!rgba || width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        (stride < width * 4 && stride > -width * 4) || !wantsVideo())
        return;
    session().codec.offer(rgba, width, height, stride);
}

void submitAudio(const int16_t *pcm, size_t frames)
{
    Session &s = session();
    if (pcm && frames && s.peerConnected.load(std::memory_order_relaxed))
        s.audioOut.push(pcm, frames);
}

void submitStatus(const Status &status)
{
    Session &s = session();
    std::lock_guard lock(s.statusMutex);
    if (status == s.hostStatus)
        return;
    s.hostStatus = status;
    ++s.statusSerial;
}

Status latestStatus()
{
    Session &s = session();
    if (!s.peerConnected.load() || role() != Role::Guest)
        return {};
    std::lock_guard lock(s.statusMutex);
    return s.guestStatus;
}

void sendPad(const Pad &pad) { session().localPad = pack(pad); }

bool latestVideo(std::vector<uint8_t> &rgba, int &width, int &height, uint64_t &serial)
{
    return session().codec.latest(rgba, width, height, serial);
}

size_t readAudio(int16_t *out, size_t frames)
{
    Session &s = session();
    if (!out || !frames)
        return 0;
    // Start with ~60 ms in hand so the network's jitter is not heard, and
    // never fall more than ~200 ms behind the host.
    constexpr size_t kPrime = kAudioRate * 60 / 1000, kMost = kAudioRate * 200 / 1000;
    const size_t available = s.audioIn.available();
    if (available > kMost)
        s.audioIn.skip(available - kPrime);
    size_t got = 0;
    if (s.audioPrimed || available >= kPrime)
    {
        s.audioPrimed = true;
        got = s.audioIn.pop(out, frames);
        if (got < frames)
            s.audioPrimed = false; // ran dry: build the cushion again
    }
    std::memset(out + got * 2u, 0, (frames - got) * 2u * sizeof(int16_t));
    // Every 30 seconds of output: how much of it came from the host (the log
    // shows whether the guest hears the game).
    static size_t played = 0, heard = 0;
    static int peak = 0;
    played += frames;
    heard += got;
    for (size_t i = 0; i < got * 2u; ++i)
        peak = std::max(peak, std::abs(static_cast<int>(out[i])));
    if (played >= static_cast<size_t>(kAudioRate) * 30u)
    {
        std::fprintf(stderr, "[coop] host sound: %zu%% of the last 30 s, peak %d\n", heard * 100u / played, peak);
        played = heard = 0;
        peak = 0;
    }
    return got;
}
}
