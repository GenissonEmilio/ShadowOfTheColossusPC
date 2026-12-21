#pragma once
// Wire format of the co-op session. Little-endian, no padding.
//
// TCP stream: each message is u32 size (of what follows), u8 kind, body.
// UDP lobby: a query is "SOTCQ" u16 protocol; an answer is "SOTCH" u16
// protocol, u16 session port, u8 open, u64 session id (one host reached
// through several interfaces is listed once), then edition, version, name.
// Strings are u16 length and bytes, at most kMaxText bytes.
#include "runtime/coop.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace coop::wire
{
    inline constexpr uint32_t kMaxMessage = 4u << 20; // a picture fits easily
    inline constexpr size_t kMaxText = 64;
    inline constexpr size_t kMaxAudioFrames = 4800; // 100 ms

    enum class Kind : uint8_t
    {
        Hello = 1,
        Welcome,
        Reject,
        Pad,
        Video,
        Audio,
        Ping,
        Pong,
        Bye,
        Status // u8 shown, then life, life max, grip, grip max, charge (f32)
    };
    enum class Codec : uint8_t
    {
        Jpeg = 1
    };

    struct Writer
    {
        std::vector<uint8_t> bytes;
        void u8(uint8_t v) { bytes.push_back(v); }
        void u16(uint16_t v)
        {
            u8(static_cast<uint8_t>(v));
            u8(static_cast<uint8_t>(v >> 8));
        }
        void u32(uint32_t v)
        {
            u16(static_cast<uint16_t>(v));
            u16(static_cast<uint16_t>(v >> 16));
        }
        void u64(uint64_t v)
        {
            u32(static_cast<uint32_t>(v));
            u32(static_cast<uint32_t>(v >> 32));
        }
        void text(const std::string &s)
        {
            const size_t n = std::min(s.size(), kMaxText);
            u16(static_cast<uint16_t>(n));
            bytes.insert(bytes.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
        }
        void raw(const void *data, size_t size)
        {
            const auto *p = static_cast<const uint8_t *>(data);
            bytes.insert(bytes.end(), p, p + size);
        }
    };

    struct Reader
    {
        const uint8_t *p;
        size_t left;
        bool ok = true;
        Reader(const uint8_t *data, size_t size) : p(data), left(size) {}
        bool need(size_t n)
        {
            if (!ok || left < n)
                return ok = false;
            return true;
        }
        uint8_t u8()
        {
            if (!need(1))
                return 0;
            --left;
            return *p++;
        }
        uint16_t u16()
        {
            const uint16_t lo = u8();
            return static_cast<uint16_t>(lo | (u8() << 8));
        }
        uint32_t u32()
        {
            const uint32_t lo = u16();
            return lo | (static_cast<uint32_t>(u16()) << 16);
        }
        uint64_t u64()
        {
            const uint64_t lo = u32();
            return lo | (static_cast<uint64_t>(u32()) << 32);
        }
        std::string text()
        {
            const size_t n = u16();
            if (n > kMaxText || !need(n))
                return ok = false, std::string();
            std::string s(reinterpret_cast<const char *>(p), n);
            p += n;
            left -= n;
            // Names reach menus, fonts and Java strings: keep printable ASCII.
            for (char &c : s)
                if (c < 0x20 || c > 0x7e)
                    c = '?';
            return s;
        }
        const uint8_t *raw(size_t n)
        {
            if (!need(n))
                return nullptr;
            const uint8_t *at = p;
            p += n;
            left -= n;
            return at;
        }
    };

    // A message ready to send: the size and kind header in front of the body.
    inline std::vector<uint8_t> message(Kind kind, const Writer &body = {})
    {
        Writer w;
        w.bytes.reserve(body.bytes.size() + 5u);
        w.u32(static_cast<uint32_t>(body.bytes.size() + 1u));
        w.u8(static_cast<uint8_t>(kind));
        w.bytes.insert(w.bytes.end(), body.bytes.begin(), body.bytes.end());
        return std::move(w.bytes);
    }

    // Splits complete messages off the front of a received stream. Returns
    // false when the stream is corrupt (the connection must close).
    struct Framer
    {
        std::vector<uint8_t> buffer;
        size_t start = 0;

        void feed(const uint8_t *data, size_t size)
        {
            if (start > 0 && start == buffer.size())
                buffer.clear(), start = 0;
            else if (start > (1u << 20))
                buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(start)), start = 0;
            buffer.insert(buffer.end(), data, data + size);
        }
        // On true with `kind` set, body/bodySize point into the buffer until the next feed().
        bool next(bool &complete, Kind &kind, const uint8_t *&body, size_t &bodySize)
        {
            complete = false;
            const size_t available = buffer.size() - start;
            if (available < 4u)
                return true;
            Reader r(buffer.data() + start, 4u);
            const uint32_t size = r.u32();
            if (size == 0u || size > kMaxMessage)
                return false;
            if (available < 4u + size)
                return true;
            kind = static_cast<Kind>(buffer[start + 4u]);
            body = buffer.data() + start + 5u;
            bodySize = size - 1u;
            start += 4u + size;
            complete = true;
            return true;
        }
    };

    struct Hello
    {
        uint16_t protocol = kProtocol;
        Identity identity;
    };
    inline Writer encode(const Hello &h)
    {
        Writer w;
        w.u16(h.protocol);
        w.text(h.identity.edition);
        w.text(h.identity.version);
        w.text(h.identity.name);
        return w;
    }
    inline std::optional<Hello> decodeHello(const uint8_t *body, size_t size)
    {
        Reader r(body, size);
        Hello h;
        h.protocol = r.u16();
        h.identity.edition = r.text();
        h.identity.version = r.text();
        h.identity.name = r.text();
        if (!r.ok)
            return std::nullopt;
        return h;
    }

    inline Writer encode(const Pad &pad)
    {
        Writer w;
        w.u16(pad.buttons);
        w.u8(pad.rx);
        w.u8(pad.ry);
        w.u8(pad.lx);
        w.u8(pad.ly);
        return w;
    }
    inline std::optional<Pad> decodePad(const uint8_t *body, size_t size)
    {
        Reader r(body, size);
        Pad pad;
        pad.buttons = r.u16();
        pad.rx = r.u8();
        pad.ry = r.u8();
        pad.lx = r.u8();
        pad.ly = r.u8();
        if (!r.ok)
            return std::nullopt;
        return pad;
    }

    inline constexpr char kQuery[] = "SOTCQ", kAnswer[] = "SOTCH";
    inline std::vector<uint8_t> query()
    {
        Writer w;
        w.raw(kQuery, 5);
        w.u16(kProtocol);
        return std::move(w.bytes);
    }
    inline bool isQuery(const uint8_t *data, size_t size)
    {
        return size >= 7u && std::memcmp(data, kQuery, 5) == 0;
    }
    struct Answer
    {
        uint16_t protocol = kProtocol;
        uint16_t port = kPort;
        bool open = false;
        uint64_t session = 0;
        Identity identity;
    };
    inline std::vector<uint8_t> encode(const Answer &a)
    {
        Writer w;
        w.raw(kAnswer, 5);
        w.u16(a.protocol);
        w.u16(a.port);
        w.u8(a.open ? 1u : 0u);
        w.u64(a.session);
        w.text(a.identity.edition);
        w.text(a.identity.version);
        w.text(a.identity.name);
        return std::move(w.bytes);
    }
    inline std::optional<Answer> decodeAnswer(const uint8_t *data, size_t size)
    {
        if (size < 5u || std::memcmp(data, kAnswer, 5) != 0)
            return std::nullopt;
        Reader r(data + 5, size - 5u);
        Answer a;
        a.protocol = r.u16();
        a.port = r.u16();
        a.open = r.u8() != 0u;
        a.session = r.u64();
        a.identity.edition = r.text();
        a.identity.version = r.text();
        a.identity.name = r.text();
        if (!r.ok || a.port == 0u)
            return std::nullopt;
        return a;
    }

    // The host runs the whole game and the guest only shows it, so the two
    // need the same session protocol, not the same edition or release: a
    // desktop release and the Android app play together.
    inline bool compatible(uint16_t protocol, const Identity &, const Identity &)
    {
        return protocol == kProtocol;
    }
}
