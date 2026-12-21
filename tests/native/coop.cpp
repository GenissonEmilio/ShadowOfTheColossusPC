// LAN co-op session: wire format, the picture codec, and a host and a guest
// talking over loopback in two processes (lobby, join, pad, picture, sound,
// refusal of another version).
#include "runtime/coop.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/coop/coop_jpeg.h"
#include "../../PS2Recomp/ps2xRuntime/src/lib/coop/coop_wire.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{
    int failures = 0;
    void check(bool ok, const char *what)
    {
        if (!ok)
        {
            ++failures;
            std::fprintf(stderr, "FAIL: %s\n", what);
        }
    }

    template <typename F>
    bool waitFor(F &&done, int ms)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < until)
        {
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return done();
    }

    void wireTests()
    {
        using namespace coop::wire;
        Hello hello;
        hello.identity = {"SCUS-97472", "1.2.41", "Agro"};
        const auto bytes = message(Kind::Hello, encode(hello));
        Framer framer;
        // Feed one byte at a time: a message only appears once complete.
        int seen = 0;
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            framer.feed(&bytes[i], 1);
            bool complete = false;
            Kind kind{};
            const uint8_t *body = nullptr;
            size_t size = 0;
            check(framer.next(complete, kind, body, size), "framer accepts a valid stream");
            if (complete)
            {
                ++seen;
                check(i + 1 == bytes.size(), "message completes on its last byte");
                const auto decoded = decodeHello(body, size);
                check(kind == Kind::Hello && decoded && decoded->identity.name == "Agro" &&
                          decoded->identity.version == "1.2.41" && decoded->protocol == coop::kProtocol,
                      "hello round trip");
            }
        }
        check(seen == 1, "one message framed");

        Hello odd;
        odd.identity.name = std::string("Wa\nder\xc3\xa9", 8);
        const auto oddBytes = encode(odd).bytes;
        const auto oddDecoded = decodeHello(oddBytes.data(), oddBytes.size());
        check(oddDecoded && oddDecoded->identity.name == "Wa?der??", "received names keep printable ASCII only");

        coop::Pad pad{0xBFFEu, 1, 2, 3, 250};
        const auto padBytes = message(Kind::Pad, encode(pad));
        Framer f2;
        f2.feed(padBytes.data(), padBytes.size());
        f2.feed(padBytes.data(), padBytes.size());
        for (int i = 0; i < 2; ++i)
        {
            bool complete = false;
            Kind kind{};
            const uint8_t *body = nullptr;
            size_t size = 0;
            f2.next(complete, kind, body, size);
            const auto back = complete ? decodePad(body, size) : std::nullopt;
            check(back && *back == pad, "pad round trip (two in one read)");
        }

        const uint8_t corrupt[] = {0, 0, 0, 0, 1};
        Framer f3;
        f3.feed(corrupt, sizeof(corrupt));
        bool complete = false;
        Kind kind{};
        const uint8_t *body = nullptr;
        size_t size = 0;
        check(!f3.next(complete, kind, body, size), "an empty message breaks the stream");

        Answer answer;
        answer.port = 50001;
        answer.open = true;
        answer.identity = hello.identity;
        const auto a = encode(answer);
        const auto back = decodeAnswer(a.data(), a.size());
        check(back && back->port == 50001 && back->open && back->identity.edition == "SCUS-97472", "lobby answer");
        check(!decodeAnswer(a.data(), a.size() - 1), "truncated answer refused");
        const auto q = query();
        check(isQuery(q.data(), q.size()) && !isQuery(a.data(), a.size()), "lobby query");

        coop::Identity other = hello.identity;
        other.version = "0.2.9";
        other.edition = "SCES-53326";
        check(compatible(coop::kProtocol, hello.identity, other), "another release or edition still plays");
        check(!compatible(coop::kProtocol + 1, hello.identity, hello.identity), "another protocol does not");
    }

    std::vector<uint8_t> gradient(int w, int h, int stride, int phase)
    {
        std::vector<uint8_t> rgba(static_cast<size_t>(stride) * h, 0);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                uint8_t *p = &rgba[static_cast<size_t>(y) * stride + x * 4u];
                p[0] = static_cast<uint8_t>(x * 255 / w);
                p[1] = static_cast<uint8_t>(y * 255 / h);
                p[2] = static_cast<uint8_t>(phase);
                p[3] = 255;
            }
        return rgba;
    }

    void jpegTests()
    {
        const int w = 160, h = 90, stride = w * 4 + 16;
        const auto rgba = gradient(w, h, stride, 128);
        std::vector<uint8_t> jpeg, back;
        check(coop::jpeg::encode(rgba.data(), w, h, stride, 80, jpeg), "jpeg encodes");
        check(jpeg.size() > 100 && jpeg.size() < static_cast<size_t>(w * h * 3), "jpeg compresses");
        int bw = 0, bh = 0;
        check(coop::jpeg::decode(jpeg.data(), jpeg.size(), back, bw, bh), "jpeg decodes");
        check(bw == w && bh == h && back.size() == static_cast<size_t>(w * h * 4), "jpeg size kept");
        double error = 0;
        for (int y = 0; y < h && !back.empty(); ++y)
            for (int x = 0; x < w; ++x)
                for (int c = 0; c < 3; ++c)
                    error += std::abs(int(back[(y * w + x) * 4 + c]) - int(rgba[y * stride + x * 4 + c]));
        check(error / (w * h * 3) < 4.0, "jpeg close to the source");
        check(!coop::jpeg::decode(jpeg.data(), 10, back, bw, bh), "truncated jpeg refused");
    }

    constexpr uint16_t kTestPort = 47000;
    coop::Identity identity(const char *name, const char *version = "1.2.41")
    {
        return {"SCUS-97472", version, name};
    }

    // Child process: host until a guest held Cross, then until it left again.
    int runHost(uint16_t port)
    {
        coop::configure(identity("Host PC"));
        if (!coop::host(port))
            return 10;
        if (coop::hostPort() != port || coop::state() != coop::State::Waiting)
            return 11;
        bool sawCross = false;
        std::vector<int16_t> tone(480 * 2);
        int phase = 0;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(12);
        bool wasConnected = false;
        while (std::chrono::steady_clock::now() < until)
        {
            if (coop::connected())
            {
                wasConnected = true;
                const auto frame = gradient(320, 180, 320 * 4, phase++ & 255);
                coop::submitVideo(frame.data(), 320, 180, 320 * 4);
                for (size_t i = 0; i < 480; ++i)
                    tone[i * 2] = tone[i * 2 + 1] = static_cast<int16_t>(8000 * std::sin(i * 0.1));
                coop::submitAudio(tone.data(), 480);
                coop::Status status;
                status.shown = true;
                status.life = 120.0f;
                status.lifeMax = 137.0f;
                status.grip = 300.0f;
                status.gripMax = 400.0f;
                coop::submitStatus(status);
                const coop::Pad pad = coop::remotePad();
                sawCross |= pad.buttons == 0xBFFFu && pad.lx == 0x20u;
            }
            else if (wasConnected && sawCross)
                break; // the guest left; the refusal test runs against a fresh host
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        // Stay up briefly for the incompatible guest.
        const auto linger = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < linger)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        coop::leave();
        return sawCross ? 0 : 12;
    }

    void sessionTests()
    {
        const uint16_t port = static_cast<uint16_t>(kTestPort + getpid() % 1000);
        const pid_t child = fork();
        if (child == 0)
            _exit(runHost(port));

        coop::configure(identity("Phone"));
        coop::addLobbyTarget("127.0.0.1");
        coop::startLobby();
        bool listed = waitFor([&]
                              {
                                  for (const auto &e : coop::lobby())
                                      if (e.port == port && e.name == "Host PC" && e.compatible && e.open)
                                          return true;
                                  return false; }, 5000);
        check(listed, "lobby lists the host");
        coop::stopLobby();

        check(coop::join("127.0.0.1", port), "join starts");
        check(waitFor([] { return coop::state() == coop::State::Connected; }, 5000), "guest connects");
        check(coop::peerName() == "Host PC", "guest knows the host's name");
        coop::Pad pad;
        pad.buttons = 0xBFFFu; // Cross held
        pad.lx = 0x20u;
        coop::sendPad(pad);

        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        uint64_t serial = 0;
        check(waitFor([&] { return coop::latestVideo(rgba, w, h, serial); }, 5000), "guest receives a picture");
        check(waitFor([] { const coop::Status s = coop::latestStatus(); return s.shown && s.life == 120.0f && s.lifeMax == 137.0f &&
                                                                         s.grip == 300.0f && s.gripMax == 400.0f; }, 3000),
              "guest receives the second player's gauges");
        check(w == 320 && h == 180 && rgba.size() == 320u * 180u * 4u, "picture size");
        const uint64_t first = serial;
        check(waitFor([&] { return coop::latestVideo(rgba, w, h, serial) && serial != first; }, 3000), "pictures keep coming");

        std::vector<int16_t> sound(480 * 2);
        size_t heard = 0;
        waitFor([&]
                {
                    heard += coop::readAudio(sound.data(), 480);
                    return heard >= 4800; }, 3000);
        check(heard >= 4800, "guest hears the host");
        check(waitFor([] { return coop::latencyMs() >= 0; }, 3000), "round trip measured");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        coop::leave();
        check(coop::state() == coop::State::Off && !coop::connected(), "leave resets the session");

        // A client with another session protocol is told why it cannot play.
        {
            const int raw = socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_port = htons(port);
            to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            check(connect(raw, reinterpret_cast<sockaddr *>(&to), sizeof(to)) == 0, "raw client connects");
            coop::wire::Hello future;
            future.protocol = coop::kProtocol + 1;
            future.identity = identity("Future");
            const auto hello = coop::wire::message(coop::wire::Kind::Hello, coop::wire::encode(future));
            check(send(raw, hello.data(), hello.size(), 0) == static_cast<ssize_t>(hello.size()), "raw hello sent");
            timeval timeout{3, 0};
            setsockopt(raw, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            coop::wire::Framer framer;
            bool refused = false;
            uint8_t buffer[256];
            for (int i = 0; i < 20 && !refused; ++i)
            {
                const ssize_t n = recv(raw, buffer, sizeof(buffer), 0);
                if (n <= 0)
                    break;
                framer.feed(buffer, static_cast<size_t>(n));
                bool complete = false;
                coop::wire::Kind kind{};
                const uint8_t *body = nullptr;
                size_t size = 0;
                while (framer.next(complete, kind, body, size) && complete)
                    refused |= kind == coop::wire::Kind::Reject && size == 1 &&
                               body[0] == static_cast<uint8_t>(coop::Error::Incompatible);
            }
            check(refused, "another protocol is refused as incompatible");
            close(raw);
        }

        int status = 0;
        waitpid(child, &status, 0);
        check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "host saw the guest's pad");
        if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
            std::fprintf(stderr, "host exit %d\n", WEXITSTATUS(status));

        // Nobody there: a clear failure, not a hang.
        coop::configure(identity("Phone"));
        check(coop::join("127.0.0.1", static_cast<uint16_t>(port + 1)), "join to a closed port starts");
        check(waitFor([] { return coop::state() == coop::State::Failed; }, 8000), "closed port fails");
        check(coop::error() == coop::Error::Refused || coop::error() == coop::Error::Timeout, "closed port reason");
        coop::leave();
        check(!coop::join("", port) && coop::error() == coop::Error::Address, "empty address refused");
        coop::leave();
    }
}

int main()
{
    wireTests();
    jpegTests();
    sessionTests();
    if (failures)
    {
        std::fprintf(stderr, "%d co-op checks failed\n", failures);
        return 1;
    }
    std::printf("co-op session checks passed\n");
    return 0;
}
