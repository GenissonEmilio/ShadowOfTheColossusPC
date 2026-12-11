#include "lan_coop.h"
#include "lan_protocol.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>

namespace {

using namespace sotc::lan;
using namespace std::chrono_literals;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        std::exit(EXIT_FAILURE); \
    } \
} while (false)

const auto DiscUsa = parseDiscIdentity("d16ad76ba8cdf87695d94b1316d51c1f248959ec0749814c31bb7a2d55d9a2e1");
const auto DiscPal = parseDiscIdentity("851f0c4f48b0b4bb61e89fb7e97d4e9b4ac4c2ea0ff143d1d95e18337ea8b57c");

Snapshot sampleSnapshot()
{
    Snapshot snapshot;
    snapshot.encounter = Encounter::Quadratus;
    snapshot.phase = Phase::Engaged;
    snapshot.encounterEpoch = 0x10203040;
    snapshot.progressFlags = 0x8020;
    snapshot.host = {123.5f, -2.25f, 74, -0.5f, Attachment::None};
    snapshot.guest = {160.25f, 11, 62.75f, 2, Attachment::Quadratus};
    snapshot.boss = {170, 0, 62, 1, Attachment::None};
    snapshot.bossHp = 120;
    snapshot.bossMaxHp = 300;
    return snapshot;
}

void checkSampleSnapshot(const Snapshot& snapshot)
{
    CHECK(snapshot.encounter == Encounter::Quadratus && snapshot.phase == Phase::Engaged);
    CHECK(snapshot.encounterEpoch == 0x10203040 && snapshot.progressFlags == 0x8020);
    CHECK(snapshot.host.x == 123.5f && snapshot.host.y == -2.25f && snapshot.host.z == 74);
    CHECK(snapshot.guest.x == 160.25f && snapshot.guest.y == 11 && snapshot.guest.z == 62.75f);
    CHECK(snapshot.guest.yaw == 2 && snapshot.guest.attachment == Attachment::Quadratus);
    CHECK(snapshot.boss.x == 170 && snapshot.bossHp == 120 && snapshot.bossMaxHp == 300);
}

void testWire()
{
    using namespace sotc::lan::detail;

    CHECK(DiscUsa && DiscPal && DiscUsa != DiscPal);
    CHECK(parseDiscIdentity("D16AD76BA8CDF87695D94B1316D51C1F248959EC0749814C31BB7A2D55D9A2E1") == DiscUsa);
    CHECK(!parseDiscIdentity("invalid"));
    CHECK(!parseDiscIdentity("X16AD76BA8CDF87695D94B1316D51C1F248959EC0749814C31BB7A2D55D9A2E1"));
    CHECK(!parseDiscIdentity(std::string(64, '0')));

    CHECK(sequenceNewer(1, 0));
    CHECK(!sequenceNewer(1, 1));
    CHECK(!sequenceNewer(1, 2));
    CHECK(sequenceNewer(0, 0xffffffff));
    CHECK(!sequenceNewer(0x80000000, 0));

    const auto futureHello = encode({{Message::Hello, ProtocolVersion + 1, 5, 0, 0}, *DiscUsa});
    CHECK(futureHello);
    const auto hello = decode(futureHello->bytes.data(), futureHello->size);
    CHECK(hello && hello->header.version == ProtocolVersion + 1);
    CHECK(std::get<DiscIdentity>(hello->payload) == DiscUsa);
    CHECK(!encode({{Message::Hello, ProtocolVersion, 1, 5, 0}, *DiscUsa}));
    CHECK(!encode({{Message::Confirm, ProtocolVersion, 5, 0, 0}, *DiscUsa}));
    CHECK(!encode({{Message::Heartbeat, ProtocolVersion, 5, 7, 1}, Input{}}));

    const Input controls{-1, 0.25f, -2, Jump | Grip};
    const auto packet = encode({{Message::Controls, ProtocolVersion, 5, 7, 0x01020304}, controls});
    CHECK(packet);
    CHECK(packet->bytes[0] == 'S' && packet->bytes[1] == 'O' &&
          packet->bytes[2] == 'T' && packet->bytes[3] == 'C');
    CHECK(packet->bytes[24] == 1 && packet->bytes[25] == 2 &&
          packet->bytes[26] == 3 && packet->bytes[27] == 4);
    const auto parsed = decode(packet->bytes.data(), packet->size);
    CHECK(parsed && parsed->header.sequence == 0x01020304);
    const auto& input = std::get<Input>(parsed->payload);
    CHECK(input.moveX == -1 && input.moveY == 0.25f && input.lookYaw == -2);
    CHECK(input.buttons == (Jump | Grip));
    for (std::size_t length = 0; length < packet->size; ++length)
        CHECK(!decode(packet->bytes.data(), length));
    CHECK(!decode(packet->bytes.data(), packet->size + 1));
    CHECK(!decode(nullptr, packet->size));

    auto malformed = *packet;
    malformed.bytes[0] ^= 1;
    CHECK(!decode(malformed.bytes.data(), malformed.size));
    malformed = *packet;
    malformed.bytes[6] = 255;
    CHECK(!decode(malformed.bytes.data(), malformed.size));
    malformed = *packet;
    malformed.bytes[7] = 1;
    CHECK(!decode(malformed.bytes.data(), malformed.size));
    malformed = *packet;
    malformed.bytes[28] = 0x7f;
    malformed.bytes[29] = 0xc0;
    CHECK(!decode(malformed.bytes.data(), malformed.size));
    malformed = *packet;
    malformed.bytes[40] = 0x80;
    CHECK(!decode(malformed.bytes.data(), malformed.size));

    auto snapshot = sampleSnapshot();
    const Header stateHeader{Message::State, ProtocolVersion, 5, 7, 15};
    const auto state = encode({stateHeader, snapshot});
    CHECK(state);
    const auto parsedState = decode(state->bytes.data(), state->size);
    CHECK(parsedState && parsedState->header.kind == Message::State);
    checkSampleSnapshot(std::get<Snapshot>(parsedState->payload));
    snapshot.bossHp = snapshot.bossMaxHp + 1;
    CHECK(!encode({stateHeader, snapshot}));
    snapshot = sampleSnapshot();
    snapshot.guest.y = std::numeric_limits<float>::infinity();
    CHECK(!encode({stateHeader, snapshot}));
    snapshot = sampleSnapshot();
    snapshot.phase = static_cast<Phase>(255);
    CHECK(!encode({stateHeader, snapshot}));
}

struct PairClock {
    Session::Clock::time_point now = Session::Clock::now();

    void pump(int ticks, Session& host, Session* guest = nullptr, Session* other = nullptr)
    {
        for (int i = 0; i < ticks; ++i) {
            host.update(now);
            if (guest)
                guest->update(now);
            if (other)
                other->update(now);
            std::this_thread::sleep_for(1ms);
            now += 35ms;
        }
    }
};

void testSessions()
{
    Session host;
    Session guest;
    Session other;
    PairClock clock;
    CHECK(host.status() == Status::Off && !host.localPort());
    CHECK(host.start({}));
    CHECK(!host.remoteInput() && !host.remoteSnapshot());
    CHECK(!host.start({Role::Host, "127.0.0.1", 0, {}}));
    CHECK(host.status() == Status::Error && host.error() == Error::InvalidDisc && !host.localPort());
    CHECK(!host.start({Role::Host, "0.0.0.0", 0, *DiscUsa}));
    CHECK(host.error() == Error::InvalidAddress && !host.localPort());
    CHECK(!host.start({Role::Host, "239.0.0.1", 0, *DiscUsa}));
    CHECK(host.error() == Error::InvalidAddress && !host.localPort());
    CHECK(!guest.start({Role::Guest, "127.0.0.1", 0, *DiscUsa}));
    CHECK(guest.error() == Error::InvalidConfig && !guest.localPort());

    CHECK(host.start({Role::Host, "127.0.0.1", 0, *DiscUsa}));
    const auto port = host.localPort();
    CHECK(port != 0 && host.status() == Status::Waiting);
    CHECK(!other.start({Role::Host, "127.0.0.1", port, *DiscUsa}));
    CHECK(other.error() == Error::Bind && !other.localPort());
    CHECK(guest.start({Role::Guest, "127.0.0.1", port, *DiscPal}));
    clock.pump(30, host, &guest);
    CHECK(host.status() == Status::Waiting && guest.status() == Status::Incompatible);
    CHECK(!host.remoteInput() && !guest.localPort());

    CHECK(guest.start({Role::Guest, "127.0.0.1", port, *DiscUsa}));
    CHECK(guest.status() == Status::Connecting && guest.localPort() != port);
    CHECK(host.setSnapshot(sampleSnapshot()));
    CHECK(guest.setInput({0.25f, -1, 2, Grip}));
    CHECK(!guest.setSnapshot(sampleSnapshot()) && !host.setInput({}));
    clock.pump(30, host, &guest);
    CHECK(host.status() == Status::Connected && guest.status() == Status::Connected);
    CHECK(host.remoteInput() && host.remoteInput()->buttons == Grip);
    CHECK(host.remoteInput()->moveX == 0.25f && host.remoteInput()->lookYaw == 2);
    CHECK(guest.remoteSnapshot());
    checkSampleSnapshot(*guest.remoteSnapshot());

    CHECK(other.start({Role::Guest, "127.0.0.1", port, *DiscUsa}));
    CHECK(other.setInput({-1, 1, 0, Dodge}));
    clock.pump(155, host, &guest, &other);
    CHECK(other.status() == Status::PeerTimedOut && !other.remoteSnapshot() && !other.localPort());
    CHECK(host.remoteInput() && host.remoteInput()->buttons == Grip);
    CHECK(guest.status() == Status::Connected);

    CHECK(!guest.setInput({2, 0, 0, Grip}));
    host.clearSnapshot();
    clock.pump(12, host, &guest);
    CHECK(host.remoteInput() && host.remoteInput()->buttons == 0 && host.remoteInput()->moveX == 0);
    CHECK(guest.status() == Status::Connected && !guest.remoteSnapshot());
    auto finalSnapshot = sampleSnapshot();
    finalSnapshot.phase = Phase::Defeated;
    finalSnapshot.progressFlags = 0x0007;
    finalSnapshot.bossHp = 0;
    CHECK(host.setSnapshot(finalSnapshot));
    CHECK(guest.setInput({0, 0, 0, Jump}));
    clock.pump(12, host, &guest);
    CHECK(guest.remoteSnapshot() && guest.remoteSnapshot()->phase == Phase::Defeated);
    CHECK(guest.remoteSnapshot()->progressFlags == 0x0007 && guest.remoteSnapshot()->bossHp == 0);
    CHECK(host.remoteInput() && host.remoteInput()->buttons == Jump);

    clock.pump(9, host);
    CHECK(host.status() == Status::Connected && !host.remoteInput());
    clock.pump(90, host);
    CHECK(host.status() == Status::PeerTimedOut && !host.remoteInput() && host.localPort() == port);
    guest.update(clock.now);
    CHECK(guest.status() == Status::PeerTimedOut && !guest.remoteSnapshot() && !guest.localPort());

    CHECK(guest.start({Role::Guest, "127.0.0.1", port, *DiscUsa}));
    clock.pump(30, host, &guest);
    CHECK(host.status() == Status::Connected && guest.status() == Status::Connected);
    CHECK(host.remoteInput() && host.remoteInput()->buttons == 0);
    guest.stop();
    clock.pump(12, host);
    CHECK(guest.status() == Status::Off && !guest.localPort());
    CHECK(host.status() == Status::PeerLeft && !host.remoteInput());
    host.stop();
    CHECK(host.status() == Status::Off && !host.localPort() && !host.remoteInput());
}

} // namespace

int main()
{
    testWire();
    testSessions();
    std::puts("LAN protocol and loopback session checks passed");
}
