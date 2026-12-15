// crd-net -- one TURN client's connection to its server over TCP (NET-REACH;
// docs/design/network-foundation.md#turn-client, S86 decision 8): S86's client over a TurnStream against
// TurnServerHost's TCP listener on the loopback, and the stream's framing, padding, backpressure and ends over the
// test's pipes.

#include "stream_pipe_fixture.hpp"
#include "turn_fixture.hpp"

#include <crd/net/stream_poller.hpp>
#include <crd/net/turn_host.hpp>
#include <crd/net/turn_stream.hpp>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstring>
#include <memory>
#include <thread>

namespace
{
using namespace crd;
using namespace crd::net;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::testing::CountingAllocator;
using crd::net::testing::first_user_entry;
using crd::net::testing::PipeNetwork;
using crd::net::testing::PipePoller;
using crd::net::testing::PipeSocket;
using crd::net::testing::relaying_server;

constexpr u64 kSecond = 1'000'000'000U;
constexpr usize kBytes = 4096U;

class TestClock final : public TransportClock
{
public:
    [[nodiscard]] u64 monotonic_ns() const noexcept override { return now; }
    [[nodiscard]] u64 unix_seconds() const noexcept override { return 1'800'000'000U + now / kSecond; }

    u64 now = kSecond;
};

const IpPrefix kLoopback{IpAddress::v4(127U, 0U, 0U, 0U), 8U};
const Endpoint kListeners[2] = {Endpoint{IpAddress::v4_loopback(), 0U}, Endpoint{IpAddress::v4_loopback(), 0U}};
const Endpoint kClient{IpAddress::v4(192U, 0U, 2U, 1U), 50000U};
const Endpoint kServer{IpAddress::v4(192U, 0U, 2U, 2U), 3478U};

// A STUN message of `bytes` (20 and up, a whole of fours) whose type's two bytes are `type`: a comprehension-optional
// attribute fills it past the header.
usize stun(u8* out, usize bytes, u16 type, u8 id)
{
    std::memset(out, 0, bytes);
    out[0] = static_cast<u8>(type >> 8U);
    out[1] = static_cast<u8>(type);
    out[2] = static_cast<u8>((bytes - 20U) >> 8U);
    out[3] = static_cast<u8>(bytes - 20U);
    out[4] = 0x21U;
    out[5] = 0x12U;
    out[6] = 0xA4U;
    out[7] = 0x42U;
    out[8] = id;
    if (bytes > 20U)
    {
        out[20] = 0x80U;
        out[21] = 0x77U;
        out[22] = static_cast<u8>((bytes - 24U) >> 8U);
        out[23] = static_cast<u8>(bytes - 24U);
        for (usize at = 24U; at < bytes; ++at)
        {
            out[at] = static_cast<u8>(id + at);
        }
    }
    return bytes;
}

constexpr u16 kRequest = 0x0001U;    // Binding request
constexpr u16 kIndication = 0x0011U; // Binding indication
constexpr u16 kSuccess = 0x0101U;    // Binding success

// ChannelData on 0x4000 carrying `data` bytes, unpadded.
usize channel_data(u8* out, usize data, u8 fill)
{
    out[0] = 0x40U;
    out[1] = 0x00U;
    out[2] = static_cast<u8>(data >> 8U);
    out[3] = static_cast<u8>(data);
    std::memset(out + 4, fill, data);
    return 4U + data;
}

// A client's pipe and the server's end of it, accepted.
struct Pipes
{
    explicit Pipes(usize limit = testing::kPipeBytes) : client(network, kClient), server(network, kServer)
    {
        network.listener = &server;
        network.limit = limit;
    }

    PipeSocket& accept()
    {
        SocketError error = SocketError::None;
        StreamSocket* const socket = server.accept(0U, error);
        REQUIRE(socket != nullptr);
        return *static_cast<PipeSocket*>(socket);
    }

    PipeNetwork network;
    PipePoller client;
    PipePoller server;
};

// Every byte the server's end can read.
usize drain(PipeSocket& socket, u8* out, usize room)
{
    usize got = 0U;
    for (;;)
    {
        const StreamResult result = socket.read(Span<u8>(out + got, room - got));
        got += result.bytes;
        if (result.bytes == 0U || got == room)
        {
            return got;
        }
    }
}

void write_all(PipeSocket& socket, ConstSpan<u8> bytes)
{
    REQUIRE(socket.write(bytes).bytes == bytes.size());
}

// What next() hands on after a serve, appended to `out`; the count.
usize take(TurnStream& stream, u8 ready, u8* out, usize& at, usize* sizes = nullptr)
{
    stream.serve(ready);
    usize count = 0U;
    ConstSpan<u8> message;
    while (stream.next(message))
    {
        std::memcpy(out + at, message.data(), message.size());
        at += message.size();
        if (sizes != nullptr)
        {
            sizes[count] = message.size();
        }
        ++count;
    }
    return count;
}

// A TURN client and the connection its owner keeps under it: what the client writes goes to the stream, what the
// stream reads to the client, the stream's end to the client's on_closed and the client's Closed to a reset.
class Owner final : public TurnClientOutput
{
public:
    Owner(CountingAllocator& allocator, StreamPoller& poller, const Endpoint& server)
        : stream(allocator, TurnStreamConfig{}, poller, 0U), client(allocator, config(server), *this), m_poller(poller)
    {
        REQUIRE(stream.ready());
        REQUIRE(client.ready());
    }

    static TurnClientConfig config(const Endpoint& server)
    {
        TurnClientConfig out = first_user_entry(server);
        out.stream = true;
        out.keepalive_ns = 0U;
        return out;
    }

    void to_server(u32, const Endpoint&, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        ecn_sent = ecn_sent || ecn != Ecn::NotEct;
        static_cast<void>(stream.send(bytes));
    }

    void on_data(const Endpoint& peer, ConstSpan<u8> data, Ecn) noexcept override
    {
        last_peer = peer;
        received = data.size();
        ++data_count;
    }

    void on_permission(const IpAddress&, const TurnError& error) noexcept override
    {
        permitted = error.code == 0U && error.outcome == StunOutcome::Answered;
    }

    void on_channel(const Endpoint&, u16, const TurnError& error) noexcept override
    {
        bound = error.code == 0U && error.outcome == StunOutcome::Answered;
    }

    void pump(u64 now)
    {
        StreamReady ready[4];
        const usize count = m_poller.wait(Span<StreamReady>(ready, 4U), 0U);
        for (usize index = 0U; index < count; ++index)
        {
            stream.serve(ready[index].ready);
        }
        ConstSpan<u8> message;
        while (stream.next(message))
        {
            client.on_datagram(0U, stream.server(), message, Ecn::NotEct, now);
        }
        static_cast<void>(client.on_timers(now));
        settle();
    }

    // The stream's end told to the client once, and the client's Closed ending the stream.
    void settle()
    {
        if (stream.state() == TurnStreamState::Closed && !told)
        {
            told = true;
            client.on_closed(0U);
        }
        if (client.end() == TurnEnd::Closed &&
            (stream.state() == TurnStreamState::Open || stream.state() == TurnStreamState::Connecting))
        {
            stream.close(true);
        }
    }

    TurnStream stream;
    TurnClient client;
    Endpoint last_peer;
    usize received = 0U;
    u32 data_count = 0U;
    bool permitted = false;
    bool bound = false;
    bool told = false;
    bool ecn_sent = false;

private:
    StreamPoller& m_poller;
};

// Turns the host and the owner until `done` holds, at most two seconds of real time.
template <typename Done> bool turn_until(TurnServerHost& host, Owner& owner, TestClock& clock, Done done)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!done())
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        static_cast<void>(host.poll());
        owner.pump(clock.now);
        host.wait(clock.now + 1'000'000U);
    }
    return true;
}

UdpSocket open_peer()
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    SocketError error = SocketError::None;
    return UdpSocket::open(options, error);
}
} // namespace

TEST_CASE("a TURN client over a TurnStream allocates, relays both ways and releases on the server host's TCP listener",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    TurnHostConfig config = relaying_server(kListeners[0], IpAddress::v4_loopback(), kLoopback);
    config.tcp_listeners = ConstSpan<Endpoint>(kListeners + 1, 1U);
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    TcpPoller poller(allocator, 1U, nullptr);
    REQUIRE(poller.ready());
    Owner owner(allocator, poller, host.tcp_listener(0U));

    // The Allocate is queued while the connection is made, and leaves once it stands.
    SocketError error = SocketError::None;
    REQUIRE(owner.stream.open(host.tcp_listener(0U), IpAddress{}, error));
    REQUIRE(owner.client.allocate(0U, clock.now) == TurnStart::Started);
    REQUIRE(turn_until(host, owner, clock, [&] { return owner.client.state() != TurnClientState::Allocating; }));
    REQUIRE(owner.client.state() == TurnClientState::Allocated);
    CHECK(host.connections_open() == 1U);
    CHECK(owner.stream.state() == TurnStreamState::Open);
    const Endpoint relayed = owner.client.relayed(AddressFamily::V4);

    // A Send reaches the peer, and the peer's datagram comes back as a Data indication.
    UdpSocket peer = open_peer();
    REQUIRE(peer.is_open());
    const Endpoint peer_address = peer.local_endpoint();
    REQUIRE(owner.client.permit(peer_address.address, clock.now));
    REQUIRE(turn_until(host, owner, clock, [&] { return owner.permitted; }));
    const u8 data[5] = {'s', 't', 'r', 'e', 'a'};
    u8 got[kBytes] = {};
    ReceivedDatagram slot;
    const auto read_peer = [&]
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline)
        {
            static_cast<void>(host.poll());
            owner.pump(clock.now);
            slot = ReceivedDatagram{};
            slot.storage = Span<u8>(got, kBytes);
            if (peer.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U)
            {
                return slot.size;
            }
            static_cast<void>(peer.wait_readable(1'000'000U));
        }
        return usize{0U};
    };
    REQUIRE(owner.client.send(peer_address, ConstSpan<u8>(data, sizeof(data)), Ecn::Ect1, false, clock.now) ==
            TurnSend::Sent);
    REQUIRE(read_peer() == sizeof(data));
    CHECK((slot.peer == relayed && std::memcmp(got, data, sizeof(data)) == 0));
    const OutgoingDatagram to_relay{ConstSpan<u8>(data, 3U), relayed, Ecn::NotEct};
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    REQUIRE(turn_until(host, owner, clock, [&] { return owner.data_count == 1U; }));
    CHECK((owner.last_peer == peer_address && owner.received == 3U));

    // A channel: ChannelData both ways, padded on the stream (3 and 5 data bytes), and nothing sent with ECN.
    REQUIRE(owner.client.bind(peer_address, clock.now) != 0U);
    REQUIRE(turn_until(host, owner, clock, [&] { return owner.bound; }));
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    REQUIRE(turn_until(host, owner, clock, [&] { return owner.data_count == 2U; }));
    CHECK(owner.received == 3U);
    REQUIRE(owner.client.send(peer_address, ConstSpan<u8>(data, sizeof(data)), Ecn::Ect0, false, clock.now) ==
            TurnSend::Sent);
    REQUIRE(read_peer() == sizeof(data));
    CHECK(std::memcmp(got, data, sizeof(data)) == 0);
    CHECK(!owner.ecn_sent);

    // An hour of refreshes, permissions and channel kept over the one connection, no request sent twice.
    // Each minute's requests are answered before the clock moves on: only answers come back in this phase.
    for (u32 minute = 0U; minute < 60U; ++minute)
    {
        const u64 asked = owner.client.counters().requests;
        const u64 heard = owner.stream.counters().received;
        clock.now += 60U * kSecond;
        owner.pump(clock.now);
        REQUIRE(turn_until(
            host, owner, clock,
            [&] { return owner.stream.counters().received - heard == owner.client.counters().requests - asked; }));
        REQUIRE(owner.client.state() == TurnClientState::Allocated);
    }
    CHECK(owner.client.channel(peer_address, clock.now) != 0U);
    CHECK(owner.client.permitted(peer_address.address, clock.now));
    CHECK(owner.client.counters().requests > 20U);
    CHECK(owner.client.counters().retransmissions == 0U);
    CHECK(owner.stream.counters().dropped == 0U);
    CHECK(owner.stream.counters().oversize == 0U);

    // The delete is answered over the stream, then the connection ends with a FIN and the host frees it.
    owner.client.release(clock.now);
    REQUIRE(turn_until(host, owner, clock, [&] { return owner.client.state() == TurnClientState::Idle; }));
    CHECK(owner.client.end() == TurnEnd::Deleted);
    owner.stream.close(false);
    CHECK(owner.stream.end() == TurnStreamEnd::Closed);
    REQUIRE(turn_until(host, owner, clock, [&] { return host.connections_open() == 0U; }));
    CHECK(host.counters().accepted == 1U);
}

TEST_CASE("a TurnStream's connection ended by the server host ends its client's allocation Closed",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    TurnHostConfig config = relaying_server(kListeners[0], IpAddress::v4_loopback(), kLoopback);
    config.tcp_listeners = ConstSpan<Endpoint>(kListeners + 1, 1U);
    auto host = std::make_unique<TurnServerHost>(allocator, clock, config);
    REQUIRE(host->ready());
    TcpPoller poller(allocator, 1U, nullptr);
    Owner owner(allocator, poller, host->tcp_listener(0U));
    SocketError error = SocketError::None;
    REQUIRE(owner.stream.open(host->tcp_listener(0U), IpAddress{}, error));
    REQUIRE(owner.client.allocate(0U, clock.now) == TurnStart::Started);
    REQUIRE(turn_until(*host, owner, clock, [&] { return owner.client.state() == TurnClientState::Allocated; }));

    // The host goes: its connections end, and the client learns it from the stream, sending nothing.
    host.reset();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (owner.stream.state() != TurnStreamState::Closed && std::chrono::steady_clock::now() < deadline)
    {
        owner.pump(clock.now);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(owner.stream.state() == TurnStreamState::Closed);
    CHECK((owner.stream.end() == TurnStreamEnd::Ended || owner.stream.end() == TurnStreamEnd::Socket));
    CHECK(owner.told);
    CHECK(owner.client.state() == TurnClientState::Idle);
    CHECK(owner.client.end() == TurnEnd::Closed);
}

TEST_CASE("a TurnStream to a port nothing listens on ends Socket, and its client's Allocate Closed",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    Endpoint unused;
    {
        TcpListenOptions options;
        options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
        SocketError error = SocketError::None;
        TcpListener listener = TcpListener::open(options, error);
        REQUIRE(listener.is_open());
        unused = listener.local_endpoint();
    }
    TcpPoller poller(allocator, 1U, nullptr);
    Owner owner(allocator, poller, unused);
    SocketError error = SocketError::None;
    if (owner.stream.open(unused, IpAddress{}, error))
    {
        REQUIRE(owner.client.allocate(0U, clock.now) == TurnStart::Started);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (owner.stream.state() != TurnStreamState::Closed && std::chrono::steady_clock::now() < deadline)
        {
            owner.pump(clock.now);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    else
    {
        REQUIRE(owner.client.allocate(0U, clock.now) == TurnStart::Started);
        owner.pump(clock.now);
    }
    REQUIRE(owner.stream.state() == TurnStreamState::Closed);
    CHECK(owner.stream.end() == TurnStreamEnd::Socket);
    CHECK(owner.stream.error() != SocketError::None);
    CHECK(owner.client.state() == TurnClientState::Idle);
    CHECK(owner.client.end() == TurnEnd::Closed);
}

TEST_CASE("a TurnStream's Allocate waits for its connection, and one never made ends at the client's Ti with a reset",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    Pipes pipes;
    pipes.network.connects_hang = true;
    Owner owner(allocator, pipes.client, kServer);
    SocketError error = SocketError::None;
    REQUIRE(owner.stream.open(kServer, IpAddress{}, error));
    REQUIRE(owner.client.allocate(0U, clock.now) == TurnStart::Started);
    CHECK(owner.stream.held() != 0U);
    CHECK(owner.stream.interests() == kStreamWritable);
    PipeSocket& server = pipes.accept();
    // Nothing goes before the connection stands, then nothing goes twice: Ti is the whole wait.
    const StunTimers timers;
    clock.now += timers.reliable_timeout_ns - 1U;
    owner.pump(clock.now);
    CHECK(server.in()->size == 0U);
    CHECK(owner.client.state() == TurnClientState::Allocating);
    clock.now += 1U;
    owner.pump(clock.now);
    CHECK(owner.client.state() == TurnClientState::Idle);
    CHECK(owner.client.end() == TurnEnd::Closed);
    CHECK(owner.client.error().outcome == StunOutcome::TimedOut);
    CHECK(owner.stream.state() == TurnStreamState::Closed);
    CHECK(owner.stream.end() == TurnStreamEnd::Closed);
    CHECK(pipes.client.resets == 1U);
}

TEST_CASE("a TurnStream writes what was queued while connecting whole and padded, and hands on messages read split "
          "anywhere whole",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    Pipes pipes;
    pipes.network.connects_busy = true;
    TurnStream stream(allocator, TurnStreamConfig{}, pipes.client, 0U);
    REQUIRE(stream.ready());
    SocketError error = SocketError::None;
    const IpAddress base = IpAddress::v4(192U, 0U, 2U, 7U); // the host candidate the connection leaves from
    REQUIRE(stream.open(kServer, base, error));
    CHECK(pipes.client.last_from == base);
    CHECK(stream.state() == TurnStreamState::Connecting);
    u8 request[28];
    u8 data[16];
    REQUIRE(stream.send(ConstSpan<u8>(request, stun(request, sizeof(request), kRequest, 1U))));
    REQUIRE(stream.send(ConstSpan<u8>(data, channel_data(data, 5U, 0xAAU))));
    PipeSocket& server = pipes.accept();
    CHECK(server.peer_endpoint().address == base);
    stream.serve(kStreamWritable);
    CHECK(stream.state() == TurnStreamState::Connecting);
    CHECK(server.in()->size == 0U);
    pipes.network.connects_busy = false;
    stream.serve(kStreamWritable);
    REQUIRE(stream.state() == TurnStreamState::Open);
    u8 wire[kBytes];
    REQUIRE(drain(server, wire, sizeof(wire)) == 28U + 12U);
    CHECK(std::memcmp(wire, request, 28U) == 0);
    CHECK(std::memcmp(wire + 28U, data, 9U) == 0);
    CHECK((wire[37] == 0U && wire[38] == 0U && wire[39] == 0U));
    CHECK(stream.interests() == kStreamReadable);
    CHECK(stream.counters().queued == 2U);

    // A success of 40 bytes and ChannelData of 3 (8 with its padding), a byte at a time.
    u8 sent[48];
    stun(sent, 40U, kSuccess, 1U);
    channel_data(sent + 40U, 3U, 0x55U);
    sent[47] = 0U;
    u8 out[kBytes];
    usize at = 0U;
    usize sizes[4] = {};
    usize count = 0U;
    for (usize byte = 0U; byte < sizeof(sent); ++byte)
    {
        write_all(server, ConstSpan<u8>(sent + byte, 1U));
        count += take(stream, kStreamReadable, out, at, sizes + count);
    }
    REQUIRE(count == 2U);
    CHECK((sizes[0] == 40U && sizes[1] == 8U));
    CHECK(std::memcmp(out, sent, sizeof(sent)) == 0);

    // Both in one read, then one cut in two reads.
    at = 0U;
    write_all(server, ConstSpan<u8>(sent, sizeof(sent)));
    CHECK(take(stream, kStreamReadable, out, at) == 2U);
    write_all(server, ConstSpan<u8>(sent, 30U));
    CHECK(take(stream, kStreamReadable, out, at) == 0U);
    write_all(server, ConstSpan<u8>(sent + 30U, sizeof(sent) - 30U));
    CHECK(take(stream, kStreamReadable, out, at) == 2U);
    CHECK((at == 96U && std::memcmp(out + 48U, sent, sizeof(sent)) == 0));
    CHECK(stream.counters().received == 6U);
    CHECK(stream.state() == TurnStreamState::Open);
}

TEST_CASE("a TurnStream reads past a message longer than its buffer by its length, and hands on the next whole",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    Pipes pipes;
    TurnStreamConfig config;
    config.receive_bytes = 1280U;
    TurnStream stream(allocator, config, pipes.client, 0U);
    SocketError error = SocketError::None;
    REQUIRE(stream.open(kServer, IpAddress{}, error));
    stream.serve(kStreamWritable);
    PipeSocket& server = pipes.accept();
    static u8 sent[72U * 1024U];
    usize size = stun(sent, 2000U, kIndication, 2U);        // a STUN message past the buffer
    size += stun(sent + size, 20U, kSuccess, 3U);           // then one that fits
    size += channel_data(sent + size, 0xFFFFU, 0x11U) + 1U; // ChannelData of 65535 bytes, padded
    size += channel_data(sent + size, 1272U, 0x22U);        // a ChannelData filling the buffer exactly
    size += stun(sent + size, 1280U, kIndication, 4U);      // and a STUN message of the buffer's size
    REQUIRE(size <= sizeof(sent));
    u8 out[kBytes * 4U];
    usize at = 0U;
    usize sizes[8] = {};
    usize count = 0U;
    for (usize written = 0U; written < size;)
    {
        const usize chunk = (size - written < 700U) ? size - written : 700U;
        write_all(server, ConstSpan<u8>(sent + written, chunk));
        written += chunk;
        for (int turn = 0; turn < 4; ++turn)
        {
            count += take(stream, kStreamReadable, out, at, sizes + count);
        }
    }
    REQUIRE(count == 3U);
    CHECK((sizes[0] == 20U && sizes[1] == 1276U && sizes[2] == 1280U));
    CHECK(std::memcmp(out, sent + 2000U, 20U) == 0);
    CHECK(stream.counters().oversize == 2U);
    CHECK(stream.state() == TurnStreamState::Open);
    CHECK(stream.interests() == kStreamReadable);
}

TEST_CASE("a TurnStream resets a connection whose bytes begin no message", "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    for (const u8 first : {u8{0x80U}, u8{0xC0U}, u8{0x50U}})
    {
        Pipes pipes;
        TurnStream stream(allocator, TurnStreamConfig{}, pipes.client, 0U);
        SocketError error = SocketError::None;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        stream.serve(kStreamWritable);
        PipeSocket& server = pipes.accept();
        u8 sent[44];
        stun(sent, 20U, kSuccess, 1U);
        std::memset(sent + 20U, 0, 24U);
        sent[20] = first;
        write_all(server, ConstSpan<u8>(sent, sizeof(sent)));
        u8 out[kBytes];
        usize at = 0U;
        CHECK(take(stream, kStreamReadable, out, at) == 1U); // what came before is handed on
        CHECK(stream.state() == TurnStreamState::Closed);
        CHECK(stream.end() == TurnStreamEnd::Invalid);
        CHECK(pipes.client.resets == 1U);
        CHECK(server.read(Span<u8>(out, sizeof(out))).error == SocketError::Reset);
    }
    // An odd STUN length and another cookie are no message either.
    for (const usize corrupt : {usize{3U}, usize{4U}})
    {
        Pipes pipes;
        TurnStream stream(allocator, TurnStreamConfig{}, pipes.client, 0U);
        SocketError error = SocketError::None;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        stream.serve(kStreamWritable);
        PipeSocket& server = pipes.accept();
        u8 sent[24];
        stun(sent, sizeof(sent), kSuccess, 1U);
        sent[corrupt] = static_cast<u8>(sent[corrupt] ^ 0x02U);
        write_all(server, ConstSpan<u8>(sent, sizeof(sent)));
        u8 out[kBytes];
        usize at = 0U;
        CHECK(take(stream, kStreamReadable, out, at) == 0U);
        CHECK(stream.end() == TurnStreamEnd::Invalid);
    }
}

TEST_CASE("a TurnStream hands on every whole message before the server's end or a reset, and drops the one cut",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    for (const bool fin : {true, false})
    {
        Pipes pipes;
        TurnStream stream(allocator, TurnStreamConfig{}, pipes.client, 0U);
        SocketError error = SocketError::None;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        stream.serve(kStreamWritable);
        PipeSocket& server = pipes.accept();
        u8 sent[64];
        stun(sent, 40U, kSuccess, 1U);
        stun(sent + 40U, 24U, kSuccess, 2U);
        write_all(server, ConstSpan<u8>(sent, 40U + 10U)); // the second cut after 10 of its 24 bytes
        u8 out[kBytes];
        usize at = 0U;
        if (fin)
        {
            REQUIRE(server.shutdown_send() == SocketError::None);
            CHECK(take(stream, kStreamReadable, out, at) == 1U);
            CHECK(stream.end() == TurnStreamEnd::Ended);
            CHECK(pipes.client.fins == 1U); // nothing was queued: a FIN back
            CHECK(stream.counters().cut == 10U);
        }
        else
        {
            // A reset discards what the host held: the end is told once whatever was read before is handed on.
            CHECK(take(stream, kStreamReadable, out, at) == 1U);
            server.in()->reset = true;
            server.out()->reset = true;
            CHECK(take(stream, kStreamReadable, out, at) == 0U);
            CHECK(stream.end() == TurnStreamEnd::Socket);
            CHECK(stream.error() == SocketError::Reset);
            CHECK(pipes.client.resets == 1U);
        }
        CHECK(stream.state() == TurnStreamState::Closed);
        CHECK(std::memcmp(out, sent, 40U) == 0);
        CHECK(stream.interests() == 0U);
    }
}

TEST_CASE("a TurnStream keeps room for requests past data, drops data whole, and writes a cut message's rest first",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    Pipes pipes(100U); // the socket takes 100 bytes until the server reads
    TurnStreamConfig config;
    config.requests = 1U;
    config.send_bytes = static_cast<u32>(kTurnRequestBytes) + kTurnStreamDataBytes;
    TurnStream stream(allocator, config, pipes.client, 0U);
    REQUIRE(stream.ready());
    SocketError error = SocketError::None;
    REQUIRE(stream.open(kServer, IpAddress{}, error));
    stream.serve(kStreamWritable);
    PipeSocket& server = pipes.accept();

    // ChannelData of 301 bytes (305, padded 308) until one is dropped: the socket's 100 and the data's 2048 at most.
    u8 data[512];
    const usize data_size = channel_data(data, 301U, 0x77U);
    u32 taken = 0U;
    while (stream.send(ConstSpan<u8>(data, data_size)))
    {
        ++taken;
    }
    CHECK(taken == 6U); // 1,848 bytes: 100 in the socket, 1,748 held
    CHECK(stream.counters().dropped == 1U);
    CHECK(stream.interests() == (kStreamReadable | kStreamWritable));
    // A request still goes, in the room kept for it; then an indication, data too, finds none.
    u8 request[1500];
    REQUIRE(stream.send(ConstSpan<u8>(request, stun(request, sizeof(request), kRequest, 7U))));
    u8 indication[40];
    CHECK(!stream.send(ConstSpan<u8>(indication, stun(indication, sizeof(indication), kIndication, 9U))));
    CHECK(stream.counters().dropped == 2U);
    CHECK(stream.state() == TurnStreamState::Open);

    // The server reads; every write goes on from where the last stopped, and what it read is whole and in order.
    static u8 wire[16384];
    usize got = 0U;
    for (int turn = 0; turn < 64 && stream.held() != 0U; ++turn)
    {
        got += drain(server, wire + got, sizeof(wire) - got);
        stream.serve(kStreamWritable);
    }
    got += drain(server, wire + got, sizeof(wire) - got);
    REQUIRE(stream.held() == 0U);
    CHECK(stream.interests() == kStreamReadable);
    REQUIRE(got == 6U * 308U + 1500U);
    for (u32 index = 0U; index < 6U; ++index)
    {
        const ConstSpan<u8> at(wire + index * 308U, got - index * 308U);
        const TurnFrame frame = turn_frame(at);
        REQUIRE(frame.kind == TurnFrameKind::ChannelData);
        REQUIRE(frame.bytes == 308U);
        CHECK(std::memcmp(at.data(), data, data_size) == 0);
        CHECK((at[305] == 0U && at[306] == 0U && at[307] == 0U));
    }
    CHECK(std::memcmp(wire + 6U * 308U, request, sizeof(request)) == 0);
}

TEST_CASE("a TurnStream ends a connection a request finds no room on, and one its socket fails a write on",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    {
        Pipes pipes(0U); // the socket takes nothing
        TurnStreamConfig config;
        config.requests = 1U;
        config.send_bytes = static_cast<u32>(kTurnRequestBytes) + kTurnStreamDataBytes;
        TurnStream stream(allocator, config, pipes.client, 0U);
        SocketError error = SocketError::None;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        stream.serve(kStreamWritable);
        static u8 request[2400];
        REQUIRE(stream.send(ConstSpan<u8>(request, stun(request, sizeof(request), kRequest, 1U))));
        REQUIRE(stream.send(ConstSpan<u8>(request, sizeof(request))));
        CHECK(stream.held() == 2U * sizeof(request));
        CHECK(!stream.send(ConstSpan<u8>(request, sizeof(request))));
        CHECK(stream.state() == TurnStreamState::Closed);
        CHECK(stream.end() == TurnStreamEnd::Refused);
        CHECK(pipes.client.resets == 1U);
        CHECK(!stream.send(ConstSpan<u8>(request, sizeof(request))));
    }
    {
        Pipes pipes;
        TurnStream stream(allocator, TurnStreamConfig{}, pipes.client, 0U);
        SocketError error = SocketError::None;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        stream.serve(kStreamWritable);
        pipes.client.link_of(0U)->client.write_error = SocketError::Reset;
        u8 request[20];
        CHECK(!stream.send(ConstSpan<u8>(request, stun(request, sizeof(request), kRequest, 1U))));
        CHECK(stream.state() == TurnStreamState::Closed);
        CHECK(stream.end() == TurnStreamEnd::Socket);
        CHECK(stream.error() == SocketError::Reset);
        CHECK(pipes.client.resets == 1U);
    }
}

TEST_CASE("a TurnStream's connection that fails, its close, its reopening and its bounds",
          "[net][turn-stream][net-reach]")
{
    CountingAllocator allocator;
    // Refused at once, and refused once started.
    {
        Pipes pipes;
        pipes.network.connect_error = SocketError::Refused;
        TurnStream stream(allocator, TurnStreamConfig{}, pipes.client, 0U);
        SocketError error = SocketError::None;
        CHECK(!stream.open(kServer, IpAddress{}, error));
        CHECK(error == SocketError::Refused);
        CHECK((stream.state() == TurnStreamState::Closed && stream.end() == TurnStreamEnd::Socket));
        CHECK(stream.error() == SocketError::Refused);
        u8 request[20];
        CHECK(!stream.send(ConstSpan<u8>(request, stun(request, sizeof(request), kRequest, 1U))));
        pipes.network.connect_error = SocketError::None;
        pipes.network.connected_error = SocketError::TimedOut;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        stream.serve(kStreamWritable);
        CHECK((stream.state() == TurnStreamState::Closed && stream.error() == SocketError::TimedOut));
        CHECK(pipes.client.resets == 1U);
        // Made again: an open() starts with empty buffers.
        pipes.network.connected_error = SocketError::None;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        CHECK(stream.held() == 0U);
        CHECK(!stream.open(kServer, IpAddress{}, error));
        CHECK(error == SocketError::Closed);
        stream.serve(kStreamWritable);
        CHECK(stream.state() == TurnStreamState::Open);
        // A close with nothing queued is a FIN; one with bytes queued a reset.
        stream.close(false);
        CHECK((stream.end() == TurnStreamEnd::Closed && pipes.client.fins == 1U));
        pipes.network.limit = 0U;
        REQUIRE(stream.open(kServer, IpAddress{}, error));
        stream.serve(kStreamWritable);
        REQUIRE(stream.send(ConstSpan<u8>(request, sizeof(request))));
        stream.close(false);
        CHECK(pipes.client.resets == 2U);
        stream.close(true); // nothing more
        CHECK(pipes.client.resets == 2U);
    }
    // A stream destroyed with its connection standing resets it.
    {
        Pipes pipes;
        {
            TurnStream stream(allocator, TurnStreamConfig{}, pipes.client, 0U);
            SocketError error = SocketError::None;
            REQUIRE(stream.open(kServer, IpAddress{}, error));
        }
        CHECK(pipes.client.resets == 1U);
    }
    // The configuration's bounds.
    Pipes pipes;
    const auto refused = [&](auto change)
    {
        TurnStreamConfig config;
        change(config);
        const TurnStream stream(allocator, config, pipes.client, 0U);
        return !stream.ready();
    };
    CHECK(!refused([](TurnStreamConfig&) {}));
    CHECK(refused([](TurnStreamConfig& config) { config.receive_bytes = 1279U; }));
    CHECK(!refused([](TurnStreamConfig& config) { config.receive_bytes = 1280U; }));
    CHECK(!refused([](TurnStreamConfig& config) { config.receive_bytes = static_cast<u32>(kStunMaxBytes); }));
    CHECK(refused([](TurnStreamConfig& config) { config.receive_bytes = static_cast<u32>(kStunMaxBytes) + 1U; }));
    CHECK(refused([](TurnStreamConfig& config) { config.requests = 0U; }));
    CHECK(refused([](TurnStreamConfig& config)
                  { config.send_bytes = 8U * static_cast<u32>(kTurnRequestBytes) + kTurnStreamDataBytes - 1U; }));
    CHECK(!refused([](TurnStreamConfig& config)
                   { config.send_bytes = 8U * static_cast<u32>(kTurnRequestBytes) + kTurnStreamDataBytes; }));
    CHECK(!refused([](TurnStreamConfig& config) { config.send_bytes = 16U * 1024U * 1024U; }));
    CHECK(refused([](TurnStreamConfig& config) { config.send_bytes = 16U * 1024U * 1024U + 1U; }));
    CHECK(refused([](TurnStreamConfig& config) { config.requests = 0x10000000U; }));
    // Storage the allocator refuses, at either step, and nothing left behind; a stream not ready opens nothing.
    for (usize refuse = 0U; refuse < 2U; ++refuse)
    {
        CountingAllocator refusing;
        refusing.refuse_call(refuse);
        {
            TurnStream stream(refusing, TurnStreamConfig{}, pipes.client, 0U);
            CHECK(!stream.ready());
            SocketError error = SocketError::None;
            CHECK(!stream.open(kServer, IpAddress{}, error));
            CHECK(stream.state() == TurnStreamState::Idle);
        }
        CHECK(refusing.live() == 0U);
    }
}
