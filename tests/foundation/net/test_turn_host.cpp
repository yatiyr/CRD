// crd-net -- TURN's server on the host's sockets (NET-REACH; docs/design/network-foundation.md#turn-host): S86's client
// over a loopback socket against TurnServerHost's listener and relayed sockets, a peer's socket beyond them, and a
// clock the test moves.

#include "turn_fixture.hpp"

#include <crd/net/turn_host.hpp>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstring>

#if CRD_OS_LINUX
#include "router_namespace_fixture.hpp"
#endif

namespace
{
using namespace crd;
using namespace crd::net;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::testing::auth_config;
using crd::net::testing::CountingAllocator;
using crd::net::testing::same;
using crd::net::testing::text;

constexpr u64 kSecond = 1'000'000'000U;
constexpr usize kBytes = 2048U;

class TestClock final : public TransportClock
{
public:
    [[nodiscard]] u64 monotonic_ns() const noexcept override { return now; }
    [[nodiscard]] u64 unix_seconds() const noexcept override { return 1'800'000'000U + now / kSecond; }

    u64 now = kSecond;
};

const IpPrefix kLoopback{IpAddress::v4(127U, 0U, 0U, 0U), 8U};

TurnHostConfig host_config(const Endpoint* listener, u16 first = 49152U, u16 last = 65535U)
{
    TurnHostConfig config;
    config.server.auth = auth_config();
    config.server.peers.allow = ConstSpan<IpPrefix>(&kLoopback, 1U);
    config.server.allocations = 64U;
    config.listeners = ConstSpan<Endpoint>(listener, 1U);
    config.relay_v4 = IpAddress::v4_loopback();
    config.first_port = first;
    config.last_port = last;
    config.slot_bytes = 1500U;
    return config;
}

UdpSocket open_loopback(u16 port = 0U, const IpAddress& address = IpAddress::v4_loopback())
{
    UdpOptions options;
    options.bind = Endpoint{address, port};
    SocketError error = SocketError::None;
    return UdpSocket::open(options, error);
}

// A TURN client on a loopback socket of its own, and what reached it.
class ClientEnd final : public TurnClientOutput
{
public:
    ClientEnd(CountingAllocator& allocator, const Endpoint& server, TurnPorts ports = TurnPorts::Any,
              ConstSpan<u8> token = {}, const IpAddress& address = IpAddress::v4_loopback())
        : socket(open_loopback(0U, address)), client(allocator, config(server, ports, token), *this)
    {
        REQUIRE(socket.is_open());
        REQUIRE(client.ready());
    }

    static TurnClientConfig config(const Endpoint& server, TurnPorts ports, ConstSpan<u8> token)
    {
        TurnClientConfig out;
        out.server = server;
        out.stun.mechanism = StunMechanism::LongTerm;
        out.stun.username = text("alice");
        out.stun.password = text("wonderland");
        out.dont_fragment = true;
        out.ports = ports;
        out.token = token;
        return out;
    }

    void to_server(u32, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        const OutgoingDatagram datagram{bytes, server, ecn};
        static_cast<void>(socket.send(ConstSpan<OutgoingDatagram>(&datagram, 1U)));
    }

    void on_data(const Endpoint& peer, ConstSpan<u8> data, Ecn) noexcept override
    {
        last_peer = peer;
        received = data.size();
        std::memcpy(last, data.data(), (data.size() < sizeof(last)) ? data.size() : sizeof(last));
        ++data_count;
    }

    void on_icmp(const Endpoint& peer, const TurnIcmp& error) noexcept override
    {
        icmp_peer = peer;
        icmp = error;
        ++icmp_count;
    }

    void on_permission(const IpAddress&, const TurnError& error) noexcept override
    {
        permitted = error.code == 0U && error.outcome == StunOutcome::Answered;
    }

    void on_channel(const Endpoint&, u16, const TurnError& error) noexcept override
    {
        bound = error.code == 0U && error.outcome == StunOutcome::Answered;
    }

    // Hands the client what its socket holds, then its timers.
    void pump(u64 now)
    {
        u8 storage[kBytes];
        ReceivedDatagram slot;
        slot.storage = Span<u8>(storage, sizeof(storage));
        while (socket.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U)
        {
            client.on_datagram(0U, slot.peer, ConstSpan<u8>(storage, slot.size), slot.ecn, now);
        }
        static_cast<void>(client.on_timers(now));
    }

    UdpSocket socket;
    TurnClient client;
    Endpoint last_peer;
    u8 last[64] = {};
    usize received = 0U;
    u32 data_count = 0U;
    Endpoint icmp_peer;
    TurnIcmp icmp;
    u32 icmp_count = 0U;
    bool permitted = false;
    bool bound = false;
};

// Turns the host and the clients until `done` holds, at most two seconds of the host's real time.
template <typename Done>
bool turn_until(TurnServerHost& host, TestClock& clock, ClientEnd* const* clients, usize count, Done done)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!done())
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        static_cast<void>(host.poll());
        for (usize index = 0U; index < count; ++index)
        {
            clients[index]->pump(clock.now);
        }
        host.wait(clock.now + 1'000'000U);
    }
    return true;
}

bool allocate(TurnServerHost& host, TestClock& clock, ClientEnd& end)
{
    if (end.client.allocate(0U, clock.now) != TurnStart::Started)
    {
        return false;
    }
    ClientEnd* const clients[] = {&end};
    return turn_until(host, clock, clients, 1U, [&] { return end.client.state() != TurnClientState::Allocating; }) &&
           end.client.state() == TurnClientState::Allocated;
}

// Waits for a datagram on `socket`; its size, 0 when none came.
usize receive_one(UdpSocket& socket, u8* out, Endpoint& from)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline)
    {
        ReceivedDatagram slot;
        slot.storage = Span<u8>(out, kBytes);
        if (socket.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U)
        {
            from = slot.peer;
            return slot.size;
        }
        static_cast<void>(socket.wait_readable(10'000'000U));
    }
    return 0U;
}

// Whether a socket of this host can bind the loopback's `port` now.
bool port_free(u16 port)
{
    return open_loopback(port).is_open();
}
} // namespace

TEST_CASE("TURN server host: an allocation on a drawn port relays both ways over loopback sockets",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    TurnServerHost host(allocator, clock, host_config(&listener));
    REQUIRE(host.ready());
    REQUIRE(host.listener(0U).port != 0U);
    ClientEnd end(allocator, host.listener(0U));
    REQUIRE(allocate(host, clock, end));
    const Endpoint relayed = end.client.relayed(AddressFamily::V4);
    CHECK(relayed.address == IpAddress::v4_loopback());
    CHECK(relayed.port >= 49152U);
    CHECK(host.relays_open() == 1U);
    CHECK(!port_free(relayed.port));

    // A permission, then a peer's datagram to the relayed address reaches the client as data, and the client's Send
    // reaches the peer from it.
    UdpSocket peer = open_loopback();
    REQUIRE(peer.is_open());
    const Endpoint peer_address = peer.local_endpoint();
    REQUIRE(end.client.permit(peer_address.address, clock.now));
    ClientEnd* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));
    const u8 hello[5] = {'h', 'e', 'l', 'l', 'o'};
    const OutgoingDatagram to_relay{ConstSpan<u8>(hello, sizeof(hello)), relayed, Ecn::NotEct};
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.data_count == 1U; }));
    CHECK((end.last_peer == peer_address && end.received == sizeof(hello) &&
           same(ConstSpan<u8>(end.last, sizeof(hello)), ConstSpan<u8>(hello, sizeof(hello)))));
    const u8 back[3] = {'a', 'c', 'k'};
    REQUIRE(end.client.send(peer_address, ConstSpan<u8>(back, sizeof(back)), Ecn::NotEct, false, clock.now) ==
            TurnSend::Sent);
    static_cast<void>(host.poll());
    u8 got[kBytes] = {};
    Endpoint from;
    REQUIRE(receive_one(peer, got, from) == sizeof(back));
    CHECK((from == relayed && std::memcmp(got, back, sizeof(back)) == 0));

    // A channel carries both ways as ChannelData.
    REQUIRE(end.client.bind(peer_address, clock.now) != 0U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.bound; }));
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.data_count == 2U; }));
    REQUIRE(end.client.send(peer_address, ConstSpan<u8>(back, sizeof(back)), Ecn::NotEct, false, clock.now) ==
            TurnSend::Sent);
    static_cast<void>(host.poll());
    REQUIRE(receive_one(peer, got, from) == sizeof(back));
    CHECK(from == relayed);
    CHECK(host.server().counters().to_peer == 2U);
    CHECK(host.server().counters().to_client >= 2U);

    // The delete closes the relayed socket: its port is the host's again.
    end.client.release(clock.now);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.client.state() == TurnClientState::Idle; }));
    CHECK(host.relays_open() == 0U);
    CHECK(port_free(relayed.port));
}

TEST_CASE("TURN server host: relayed ports are drawn at random from the range, even and paired as asked",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    TurnServerHost host(allocator, clock, host_config(&listener, 52000U, 53023U));
    REQUIRE(host.ready());

    // An allocation made and deleted again and again: a lowest-free or sequential choice would repeat one port or
    // walk the range, a draw (RFC 6056's Algorithm 1) scatters across it. 32 draws from 1024 ports collide about
    // once, so at least 24 distinct ports and fewer than 8 in sequence hold but for odds below 1e-9.
    u16 ports[32] = {};
    for (u16& port : ports)
    {
        ClientEnd end(allocator, host.listener(0U));
        REQUIRE(allocate(host, clock, end));
        port = end.client.relayed(AddressFamily::V4).port;
        CHECK((port >= 52000U && port <= 53023U));
        end.client.release(clock.now);
        ClientEnd* const clients[] = {&end};
        REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.client.state() == TurnClientState::Idle; }));
    }
    u32 distinct = 0U;
    u32 sequential = 0U;
    for (usize index = 0U; index < 32U; ++index)
    {
        bool seen = false;
        for (usize before = 0U; before < index; ++before)
        {
            seen = seen || ports[before] == ports[index];
        }
        distinct += seen ? 0U : 1U;
        sequential += (index != 0U && ports[index] == ports[index - 1U] + 1U) ? 1U : 0U;
    }
    CHECK(distinct >= 24U);
    CHECK(sequential < 8U);

    // EVEN-PORT: an even port; with R, N + 1 bound beside it until the token takes it.
    ClientEnd even(allocator, host.listener(0U), TurnPorts::Even);
    REQUIRE(allocate(host, clock, even));
    CHECK(even.client.relayed(AddressFamily::V4).port % 2U == 0U);
    ClientEnd paired(allocator, host.listener(0U), TurnPorts::EvenPair);
    REQUIRE(allocate(host, clock, paired));
    const u16 base = paired.client.relayed(AddressFamily::V4).port;
    CHECK(base % 2U == 0U);
    CHECK(!port_free(static_cast<u16>(base + 1U)));
    CHECK(host.relays_open() == 3U);
    u8 token[kTurnTokenBytes] = {};
    REQUIRE(paired.client.token().size() == kTurnTokenBytes);
    std::memcpy(token, paired.client.token().data(), kTurnTokenBytes);
    ClientEnd reserved(allocator, host.listener(0U), TurnPorts::Any, ConstSpan<u8>(token, kTurnTokenBytes));
    REQUIRE(allocate(host, clock, reserved));
    CHECK(reserved.client.relayed(AddressFamily::V4).port == base + 1U);
    CHECK(host.relays_open() == 3U);
}

TEST_CASE("TURN server host: a port the host holds is drawn again, and a range with none free answers 508",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    // Two ports, both held by other sockets: every draw meets a taken port.
    constexpr u16 first_port = 54200U;
    UdpSocket first = open_loopback(first_port);
    UdpSocket second = open_loopback(first_port + 1U);
    if (!first.is_open() || !second.is_open())
    {
        SKIP("another program holds the test's ports");
    }
    TurnServerHost host(allocator, clock, host_config(&listener, first_port, first_port + 1U));
    REQUIRE(host.ready());
    ClientEnd refused(allocator, host.listener(0U));
    CHECK(!allocate(host, clock, refused));
    CHECK(refused.client.error().code == 508U);
    CHECK(host.counters().port_taken == 64U); // every draw of the bound
    CHECK(host.counters().relays_refused == 1U);
    CHECK(host.relays_open() == 0U);

    // One port freed: the draws find it.
    second.close();
    ClientEnd served(allocator, host.listener(0U));
    REQUIRE(allocate(host, clock, served));
    CHECK(served.client.relayed(AddressFamily::V4).port == first_port + 1U);
}

TEST_CASE("TURN server host: DF follows each Send's DONT-FRAGMENT on its relayed socket (section 14)",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    TurnServerHost host(allocator, clock, host_config(&listener));
    REQUIRE(host.ready());
    ClientEnd end(allocator, host.listener(0U));
    REQUIRE(allocate(host, clock, end));
    // A host that cannot switch DF serves without DONT-FRAGMENT (420 to the client's, which then sends without it).
    CHECK(end.client.dont_fragment() == host.switches_df());
    if (!host.switches_df())
    {
        SUCCEED("this host's sockets cannot switch DF");
        return;
    }
    UdpSocket peer = open_loopback();
    const Endpoint peer_address = peer.local_endpoint();
    REQUIRE(end.client.permit(peer_address.address, clock.now));
    ClientEnd* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));
    const u8 data[4] = {1U, 2U, 3U, 4U};
    u8 got[kBytes] = {};
    Endpoint from;
    const auto send = [&](bool df)
    {
        REQUIRE(end.client.send(peer_address, ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, df, clock.now) ==
                TurnSend::Sent);
        static_cast<void>(host.poll());
        REQUIRE(receive_one(peer, got, from) == sizeof(data));
    };
    send(true);
    CHECK(host.counters().df_switches == 1U);
    send(true); // already DF: no switch
    CHECK(host.counters().df_switches == 1U);
    send(false);
    CHECK(host.counters().df_switches == 2U);
}

TEST_CASE("TURN server host: an allocation past its lifetime closes its relayed socket, as the host's end does",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    u16 kept = 0U;
    {
        TurnServerHost host(allocator, clock, host_config(&listener));
        REQUIRE(host.ready());
        ClientEnd lapsed(allocator, host.listener(0U));
        REQUIRE(allocate(host, clock, lapsed));
        const u16 port = lapsed.client.relayed(AddressFamily::V4).port;
        // No refresh reaches the server: past the default lifetime the host's turn reaps it.
        clock.now += (kTurnDefaultLifetimeS + 1U) * kSecond;
        static_cast<void>(host.poll());
        CHECK(host.relays_open() == 0U);
        CHECK(host.server().allocations() == 0U);
        CHECK(port_free(port));
        ClientEnd standing(allocator, host.listener(0U));
        REQUIRE(allocate(host, clock, standing));
        kept = standing.client.relayed(AddressFamily::V4).port;
        CHECK(!port_free(kept));
    }
    CHECK(port_free(kept));
    CHECK(allocator.live() == 0U);
}

TEST_CASE("TURN server host: its configuration's bounds", "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    CHECK(TurnServerHost(allocator, clock, host_config(&listener)).ready());
    const auto refused = [&](auto change)
    {
        TurnHostConfig config = host_config(&listener);
        change(config);
        return !TurnServerHost(allocator, clock, config).ready();
    };
    CHECK(refused([](TurnHostConfig& config) { config.listeners = {}; }));
    CHECK(refused([](TurnHostConfig& config) { config.first_port = 1023U; }));
    CHECK(refused([](TurnHostConfig& config) { config.first_port = 60001U, config.last_port = 60000U; }));
    CHECK(refused([](TurnHostConfig& config) { config.relay_v4 = IpAddress{}; }));
    CHECK(refused([](TurnHostConfig& config) { config.relay_v4 = IpAddress::v6_loopback(); }));
    CHECK(refused([](TurnHostConfig& config) { config.port_draws = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.slot_bytes = 1279U; }));
    CHECK(refused([](TurnHostConfig& config) { config.batch = 0U; }));
    // A listener another socket holds.
    UdpSocket holder = open_loopback();
    const Endpoint held = holder.local_endpoint();
    TurnHostConfig config = host_config(&held);
    CHECK(!TurnServerHost(allocator, clock, config).ready());
    // Storage the allocator refuses, at every step, and nothing left behind.
    CountingAllocator counting;
    {
        const TurnServerHost host(counting, clock, host_config(&listener));
        REQUIRE(host.ready());
    }
    CHECK(counting.live() == 0U);
    for (usize refuse = 0U; refuse < counting.calls(); ++refuse)
    {
        CountingAllocator refusing;
        refusing.refuse_call(refuse);
        {
            const TurnServerHost host(refusing, clock, host_config(&listener));
            CHECK(!host.ready());
        }
        CHECK(refusing.live() == 0U);
    }
}

#if CRD_OS_LINUX
TEST_CASE("TURN server host: a Send without DONT-FRAGMENT fragments past a narrow hop, and with it the router's "
          "Packet Too Big reaches the client as ICMP",
          "[.netns]")
{
    using crd::net::testing::RouterPath;
    RouterPath& path = RouterPath::get();
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener = RouterPath::at(RouterPath::Near, false, 0U);
    const IpPrefix private_range{IpAddress::v4(10U, 0U, 0U, 0U), 8U};
    TurnHostConfig config = host_config(&listener);
    config.server.peers.allow = ConstSpan<IpPrefix>(&private_range, 1U);
    config.relay_v4 = listener.address;
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    REQUIRE(host.switches_df());
    ClientEnd end(allocator, host.listener(0U), TurnPorts::Any, {}, listener.address);
    REQUIRE(allocate(host, clock, end));
    REQUIRE(end.client.dont_fragment());
    UdpSocket far = path.open(RouterPath::Far, false);
    const Endpoint far_address = far.local_endpoint();
    REQUIRE(end.client.permit(far_address.address, clock.now));
    ClientEnd* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));

    // 1400 bytes over a 1280-byte hop: without DF the router fragments it and the far host reads it whole.
    static u8 data[1400];
    std::memset(data, 0x5A, sizeof(data));
    REQUIRE(end.client.send(far_address, ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, false, clock.now) ==
            TurnSend::Sent);
    static_cast<void>(host.poll());
    static u8 got[kBytes];
    Endpoint from;
    CHECK(receive_one(far, got, from) == sizeof(data));
    CHECK(from == end.client.relayed(AddressFamily::V4));

    // With DF it stops at the hop: the router's Fragmentation Needed reaches the relayed socket, and the client as an
    // ICMP Data indication naming the far host and the hop's MTU.
    REQUIRE(end.client.send(far_address, ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, true, clock.now) ==
            TurnSend::Sent);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.icmp_count == 1U; }));
    CHECK(end.icmp_peer == far_address);
    CHECK((end.icmp.type == 3U && end.icmp.code == 4U && end.icmp.data == RouterPath::kHopMtu));
    CHECK(host.server().counters().icmp == 1U);
    CHECK(!far.wait_readable(100'000'000U));
}
#endif
