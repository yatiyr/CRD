// crd-net -- TURN's server on the host's sockets (NET-REACH; docs/design/network-foundation.md#turn-host): S86's client
// over a loopback socket against TurnServerHost's listener and relayed sockets, a peer's socket beyond them, and a
// clock the test moves.

#include "datagram_poller_fixture.hpp"
#include "turn_fixture.hpp"

#include <crd/containers/fixed_array.hpp>
#include <crd/net/turn_host.hpp>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <thread>

#if CRD_OS_LINUX
#include "router_namespace_fixture.hpp"

#include <cstdio>
#include <cstdlib>
#include <linux/capability.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace
{
using namespace crd;
using namespace crd::net;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::testing::CountingAllocator;
using crd::net::testing::first_user_entry;
using crd::net::testing::relaying_server;
using crd::net::testing::same;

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
    TurnHostConfig config = relaying_server(*listener, IpAddress::v4_loopback(), kLoopback);
    config.server.allocations = 64U;
    config.first_port = first;
    config.last_port = last;
    return config;
}

UdpSocket open_loopback(u16 port = 0U, const IpAddress& address = IpAddress::v4_loopback())
{
    UdpOptions options;
    options.bind = Endpoint{address, port};
    SocketError error = SocketError::None;
    return UdpSocket::open(options, error);
}

// A TURN client and what reached it; ClientEnd's over a loopback UDP socket, StreamEnd's over a TCP connection.
class End : public TurnClientOutput
{
public:
    End(CountingAllocator& allocator, const TurnClientConfig& config) : client(allocator, config, *this) {}
    ~End() override = default;
    End(const End&) = delete;
    End& operator=(const End&) = delete;

    static TurnClientConfig config(const Endpoint& server, TurnPorts ports = TurnPorts::Any, ConstSpan<u8> token = {},
                                   TurnFamilies families = TurnFamilies::Default)
    {
        TurnClientConfig out = first_user_entry(server, AddressFamily::V4, true);
        out.ports = ports;
        out.token = token;
        out.families = families;
        return out;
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

    // Hands the client what reached it, then its timers.
    virtual void pump(u64 now) = 0;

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

class ClientEnd final : public End
{
public:
    ClientEnd(CountingAllocator& allocator, const Endpoint& server, TurnPorts ports = TurnPorts::Any,
              ConstSpan<u8> token = {}, const IpAddress& address = IpAddress::v4_loopback(),
              TurnFamilies families = TurnFamilies::Default)
        : End(allocator, config(server, ports, token, families)), socket(open_loopback(0U, address))
    {
        REQUIRE(socket.is_open());
        REQUIRE(client.ready());
    }

    void to_server(u32, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        const OutgoingDatagram datagram{bytes, server, ecn};
        static_cast<void>(socket.send(ConstSpan<OutgoingDatagram>(&datagram, 1U)));
    }

    void pump(u64 now) override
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
};

// Over TCP (section 3.1): what the client writes goes on the stream padded to four, what comes is framed message by
// message (turn_frame), never Invalid.
class StreamEnd final : public End
{
public:
    StreamEnd(CountingAllocator& allocator, const Endpoint& server, const TcpOptions& options = {})
        : End(allocator, config(server)), client_server(server)
    {
        SocketError refused = SocketError::None;
        socket = TcpSocket::connect(server, options, refused);
        REQUIRE(refused == SocketError::None);
        REQUIRE(client.ready());
    }

    void to_server(u32, const Endpoint&, ConstSpan<u8> bytes, Ecn) noexcept override
    {
        const u8 padding[3] = {};
        write_all(bytes);
        write_all(ConstSpan<u8>(padding, turn_stream_bytes(bytes.size()) - bytes.size()));
    }

    void write_all(ConstSpan<u8> bytes) noexcept
    {
        usize at = 0U;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (at < bytes.size() && std::chrono::steady_clock::now() < deadline)
        {
            if (socket.connected() == SocketError::Busy)
            {
                static_cast<void>(socket.wait(kStreamWritable, 1'000'000U));
                continue;
            }
            const StreamResult result = socket.write(bytes.subspan(at, bytes.size() - at));
            at += result.bytes;
            if (result.error == SocketError::Busy)
            {
                static_cast<void>(socket.wait(kStreamWritable, 1'000'000U));
            }
            else if (result.error != SocketError::None)
            {
                break;
            }
        }
        written += at;
    }

    void pump(u64 now) override
    {
        while (!ended && error == SocketError::None)
        {
            const StreamResult result = socket.read(Span<u8>(stream + held, sizeof(stream) - held));
            held += result.bytes;
            ended = result.ended;
            error = (result.error == SocketError::Busy) ? SocketError::None : result.error;
            usize at = 0U;
            for (;;)
            {
                const TurnFrame frame = turn_frame(ConstSpan<u8>(stream + at, held - at));
                invalid = invalid || frame.kind == TurnFrameKind::Invalid;
                if (frame.kind != TurnFrameKind::Stun && frame.kind != TurnFrameKind::ChannelData)
                {
                    break;
                }
                client.on_datagram(0U, client_server, ConstSpan<u8>(stream + at, frame.bytes), Ecn::NotEct, now);
                answers += (frame.kind == TurnFrameKind::Stun && (stream[at] & 0x01U) != 0U) ? 1U : 0U;
                at += frame.bytes;
                ++messages;
            }
            std::memmove(stream, stream + at, held - at);
            held -= at;
            if (result.bytes == 0U || invalid)
            {
                break;
            }
        }
        static_cast<void>(client.on_timers(now));
    }

    // Whether the server ended the connection, cleanly (`fin`) or by a reset, within two seconds of host turns.
    template <typename Turn>
    bool closed_by_server(Turn turn, u64 now, bool& fin)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!ended && error == SocketError::None && std::chrono::steady_clock::now() < deadline)
        {
            turn();
            static_cast<void>(socket.wait(kStreamReadable, 1'000'000U));
            pump(now);
        }
        fin = ended;
        return ended || error != SocketError::None;
    }

    Endpoint client_server; // the server's address the client names, as a datagram's source
    TcpSocket socket;
    u8 stream[2U * kBytes] = {};
    usize held = 0U;
    usize written = 0U;
    u32 messages = 0U;
    u32 answers = 0U; // of them, responses
    bool ended = false;
    bool invalid = false;
    SocketError error = SocketError::None;
};

// Turns the host and the clients until `done` holds, at most two seconds of the host's real time.
template <typename Done>
bool turn_until(TurnServerHost& host, TestClock& clock, End* const* clients, usize count, Done done)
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

bool allocate(TurnServerHost& host, TestClock& clock, End& end)
{
    if (end.client.allocate(0U, clock.now) != TurnStart::Started)
    {
        return false;
    }
    End* const clients[] = {&end};
    return turn_until(host, clock, clients, 1U, [&] { return end.client.state() != TurnClientState::Allocating; }) &&
           end.client.state() == TurnClientState::Allocated;
}

// Turns the host until a datagram reaches `socket` (a loopback datagram may arrive after its send returns); its size,
// 0 when none came within two seconds.
usize receive_one(TurnServerHost& host, UdpSocket& socket, u8* out, Endpoint& from)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline)
    {
        static_cast<void>(host.poll());
        ReceivedDatagram slot;
        slot.storage = Span<u8>(out, kBytes);
        if (socket.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U)
        {
            from = slot.peer;
            return slot.size;
        }
        static_cast<void>(socket.wait_readable(1'000'000U));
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
    End* const clients[] = {&end};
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
    u8 got[kBytes] = {};
    Endpoint from;
    REQUIRE(receive_one(host, peer, got, from) == sizeof(back));
    CHECK((from == relayed && std::memcmp(got, back, sizeof(back)) == 0));

    // A channel carries both ways as ChannelData.
    REQUIRE(end.client.bind(peer_address, clock.now) != 0U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.bound; }));
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.data_count == 2U; }));
    REQUIRE(end.client.send(peer_address, ConstSpan<u8>(back, sizeof(back)), Ecn::NotEct, false, clock.now) ==
            TurnSend::Sent);
    REQUIRE(receive_one(host, peer, got, from) == sizeof(back));
    CHECK(from == relayed);
    CHECK(host.server().counters().to_peer == 2U);
    CHECK(host.server().counters().to_client >= 2U);

    // The delete closes the relayed socket: its port is the host's again.
    end.client.release(clock.now);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.client.state() == TurnClientState::Idle; }));
    CHECK(host.relays_open() == 0U);
    CHECK(port_free(relayed.port));
}

namespace
{
// A client's segmented send of 16 ChannelData messages of `size` data bytes on its channel, and a peer's of as many
// datagrams to the relayed address, each relayed whole and in order by a host that coalesces or not; what was cut
// past `slot_bytes` is counted and never relayed.
void relay_trains(bool coalesce, u32 slot_bytes, usize size)
{
    constexpr usize count = 16U;
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    TurnHostConfig config = host_config(&listener);
    config.coalesce_receive = coalesce;
    config.slot_bytes = slot_bytes;
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    ClientEnd end(allocator, host.listener(0U));
    REQUIRE(allocate(host, clock, end));
    const Endpoint relayed = end.client.relayed(AddressFamily::V4);
    UdpSocket peer = open_loopback();
    REQUIRE(peer.is_open());
    const Endpoint peer_address = peer.local_endpoint();
    const u16 channel = end.client.bind(peer_address, clock.now);
    REQUIRE(channel != 0U);
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.bound; }));
    const bool cut = size + 4U > slot_bytes; // the client's ChannelData; the peer's datagram is 4 bytes shorter

    // The client's train: each message carries its index in its first data byte.
    u8 messages[count][kBytes] = {};
    OutgoingDatagram train[count];
    for (usize index = 0U; index < count; ++index)
    {
        u8 data[kBytes] = {};
        std::memset(data, 0xA5, size);
        data[0] = static_cast<u8>(index);
        const usize written = turn_write_channel_data(channel, ConstSpan<u8>(data, size), Span<u8>(messages[index]));
        REQUIRE(written == size + 4U);
        train[index] = OutgoingDatagram{ConstSpan<u8>(messages[index], written), host.listener(0U), Ecn::NotEct};
    }
    REQUIRE(end.socket.send(ConstSpan<OutgoingDatagram>(train, count)).count == count);
    u8 got[kBytes] = {};
    Endpoint from;
    if (cut)
    {
        // Nothing reaches the peer, and the host counts each of the client's datagrams cut.
        REQUIRE(turn_until(host, clock, clients, 1U, [&] { return host.counters().truncated == count; }));
        CHECK(host.server().counters().to_peer == 0U);
    }
    else
    {
        for (usize index = 0U; index < count; ++index)
        {
            REQUIRE(receive_one(host, peer, got, from) == size);
            CHECK((from == relayed && got[0] == static_cast<u8>(index) && got[size - 1U] == 0xA5U));
        }
        CHECK(host.counters().truncated == 0U);
    }

    // The peer's train to the relayed address: as many datagrams of the same size back to the client as ChannelData.
    for (usize index = 0U; index < count; ++index)
    {
        std::memset(messages[index], 0x5A, size);
        messages[index][0] = static_cast<u8>(index);
        train[index] = OutgoingDatagram{ConstSpan<u8>(messages[index], size), relayed, Ecn::NotEct};
    }
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(train, count)).count == count);
    const u64 truncated = host.counters().truncated;
    if (size > slot_bytes)
    {
        REQUIRE(turn_until(host, clock, clients, 1U, [&] { return host.counters().truncated == truncated + count; }));
        CHECK(end.data_count == 0U);
    }
    else
    {
        u32 in_order = 0U;
        const auto all = [&]
        {
            // on_data keeps the last datagram; each one is checked as it arrives.
            const bool next = end.data_count == in_order + 1U && end.received == size &&
                              end.last[0] == static_cast<u8>(in_order) && end.last_peer == peer_address;
            in_order += next ? 1U : 0U;
            return in_order == count || end.data_count > in_order;
        };
        // One datagram a pump: the client's socket reads them one by one.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!all() && std::chrono::steady_clock::now() < deadline)
        {
            static_cast<void>(host.poll());
            u8 storage[kBytes];
            ReceivedDatagram slot;
            slot.storage = Span<u8>(storage, sizeof(storage));
            if (end.socket.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U)
            {
                end.client.on_datagram(0U, slot.peer, ConstSpan<u8>(storage, slot.size), slot.ecn, clock.now);
            }
            else
            {
                static_cast<void>(end.socket.wait_readable(1'000'000U));
            }
        }
        CHECK(in_order == count);
        CHECK(end.data_count == count);
    }
    if (!coalesce)
    {
        CHECK(host.counters().trains == 0U);
    }
#if CRD_OS_LINUX
    else if (end.socket.features().segmented_send && peer.features().segmented_send)
    {
        // Each train reached its socket whole: UDP_GRO joins a loopback train that UDP_SEGMENT sent.
        CHECK(host.counters().trains >= 2U);
    }
#endif
}
} // namespace

TEST_CASE("TURN server host: a client's and a peer's trains are read whole where the host coalesces, each of their "
          "datagrams relayed in order, and one past slot_bytes cut",
          "[net][turn-host][net-reach]")
{
    SECTION("coalescing")
    {
        relay_trains(true, 1500U, 1000U);
    }
    SECTION("one datagram a slot")
    {
        relay_trains(false, 1500U, 1000U);
    }
    SECTION("coalescing, every datagram past slot_bytes")
    {
        relay_trains(true, 1280U, 1300U);
    }
    SECTION("one datagram a slot, every datagram past slot_bytes")
    {
        relay_trains(false, 1280U, 1300U);
    }
    SECTION("coalescing, the client's ChannelData alone past slot_bytes")
    {
        relay_trains(true, 1280U, 1278U);
    }
}

TEST_CASE("TURN server host: a turn hands on batch times batches_per_poll datagrams of a sender that does not "
          "segment, whether its socket coalesces or not",
          "[net][turn-host][net-reach]")
{
    // HEAD before coalescing read batches_per_poll receives of `batch` slots a turn: 8 x 2 = 16 datagrams here. A
    // coalescing socket's train slot holds one datagram of such a sender, so counting receives would hand on 4 x 2.
    bool coalesce = true;
    SECTION("coalescing")
    {
        coalesce = true;
    }
    SECTION("one datagram a slot")
    {
        coalesce = false;
    }
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    TurnHostConfig config = host_config(&listener);
    config.coalesce_receive = coalesce;
    config.batch = 8U;
    config.batches_per_poll = 2U;
    config.train_slots = 4U;
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    ClientEnd end(allocator, host.listener(0U));
    REQUIRE(allocate(host, clock, end));
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    options.segment_send = false; // a datagram a message
    SocketError error = SocketError::None;
    UdpSocket peer = UdpSocket::open(options, error);
    REQUIRE(peer.is_open());
    constexpr usize sent = 40U;
    u8 data[100] = {};
    OutgoingDatagram datagrams[sent];
    for (OutgoingDatagram& datagram : datagrams)
    {
        datagram =
            OutgoingDatagram{ConstSpan<u8>(data, sizeof(data)), end.client.relayed(AddressFamily::V4), Ecn::NotEct};
    }
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(datagrams, sent)).count == sent);
    // Every datagram waits at the relayed socket before the turns (a loopback datagram may land after its send).
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    u64 taken[3] = {};
    for (u64& turn : taken)
    {
        const u64 before = host.counters().received;
        static_cast<void>(host.poll());
        turn = host.counters().received - before;
    }
    INFO("coalescing " << coalesce << ": " << taken[0] << ", " << taken[1] << ", " << taken[2]);
    CHECK((taken[0] == 16U && taken[1] == 16U && taken[2] == 8U));
    CHECK(host.counters().trains == 0U);
}

TEST_CASE("TURN server host: a train relayed to one peer leaves in one segmented send, whole",
          "[net][turn-host][net-reach]")
{
    // 64 ChannelData messages of 1,000 bytes (the most one train holds) from the client's segmenting socket: HEAD's
    // stage held `batch` (32) datagrams, so the peer's coalescing socket read the train relayed as two.
    constexpr usize count = kMaxTrainDatagrams;
    constexpr usize bytes = 1000U;
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    TurnServerHost host(allocator, clock, host_config(&listener));
    REQUIRE(host.ready());
    ClientEnd end(allocator, host.listener(0U));
    REQUIRE(allocate(host, clock, end));
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    options.coalesce_receive = true;
    SocketError error = SocketError::None;
    UdpSocket peer = UdpSocket::open(options, error);
    REQUIRE(peer.is_open());
    const u16 channel = end.client.bind(peer.local_endpoint(), clock.now);
    REQUIRE(channel != 0U);
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.bound; }));
    u8 messages[count][bytes + 4U] = {};
    OutgoingDatagram train[count];
    for (usize index = 0U; index < count; ++index)
    {
        u8 data[bytes] = {};
        data[0] = static_cast<u8>(index);
        REQUIRE(turn_write_channel_data(channel, ConstSpan<u8>(data, bytes), Span<u8>(messages[index])) == bytes + 4U);
        train[index] = OutgoingDatagram{ConstSpan<u8>(messages[index], bytes + 4U), host.listener(0U), Ecn::NotEct};
    }
    REQUIRE(end.socket.send(ConstSpan<OutgoingDatagram>(train, count)).count == count);
    // The peer reads what arrives, a train a slot where its socket coalesces, until every datagram is in.
    u8 storage[kMaxTrainBytes] = {};
    usize datagrams = 0U;
    usize reads = 0U;
    bool ordered = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (datagrams < count && std::chrono::steady_clock::now() < deadline)
    {
        static_cast<void>(host.poll());
        ReceivedDatagram slot;
        slot.storage = Span<u8>(storage, sizeof(storage));
        if (peer.receive(Span<ReceivedDatagram>(&slot, 1U)).count != 1U)
        {
            static_cast<void>(peer.wait_readable(1'000'000U));
            continue;
        }
        ++reads;
        const usize segment = (slot.segment != 0U) ? slot.segment : slot.size;
        for (usize at = 0U; at < slot.size; at += segment)
        {
            ordered = ordered && storage[at] == static_cast<u8>(datagrams);
            ++datagrams;
        }
    }
    CHECK(datagrams == count);
    CHECK(ordered);
    // Every read that counted carried at least one datagram, whatever the socket coalesces.
    CHECK((reads >= 1U && reads <= datagrams));
#if CRD_OS_LINUX
    if (end.socket.features().segmented_send && peer.features().coalesced_receive)
    {
        // Read whole at the listener, staged whole and sent as one train: the peer's socket joins it in one read.
        CHECK(host.counters().trains >= 1U);
        CHECK(reads == 1U);
    }
#endif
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
    // walk the range, a draw (RFC 6056's Algorithm 2) scatters across it. 32 draws from 1024 ports collide about
    // once, so at least 24 distinct ports and fewer than 8 in sequence hold but for odds below 1e-9.
    u16 ports[32] = {};
    for (u16& port : ports)
    {
        ClientEnd end(allocator, host.listener(0U));
        REQUIRE(allocate(host, clock, end));
        port = end.client.relayed(AddressFamily::V4).port;
        CHECK((port >= 52000U && port <= 53023U));
        end.client.release(clock.now);
        End* const clients[] = {&end};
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
    const ConstSpan<u8> issued = paired.client.token();
    REQUIRE(issued.size() == kTurnTokenBytes);
    for (usize index = 0U; index < kTurnTokenBytes; ++index) // no memcpy: GCC's LTO reads an empty span as null
    {
        token[index] = issued[index];
    }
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
    // A range of one port, which another socket holds: every draw meets it, then 508.
    UdpSocket holder = open_loopback();
    REQUIRE(holder.is_open());
    const u16 held = holder.local_endpoint().port;
    {
        TurnServerHost host(allocator, clock, host_config(&listener, held, held));
        REQUIRE(host.ready());
        ClientEnd refused(allocator, host.listener(0U));
        CHECK(!allocate(host, clock, refused));
        CHECK(refused.client.error().code == 508U);
        CHECK(host.counters().port_taken == 64U); // every draw of the bound
        CHECK(host.counters().relays_refused == 1U);
        CHECK(host.relays_open() == 0U);
    }
    // Two ports, the first held: the draws find the free one every time.
    const u16 next = static_cast<u16>(held + 1U);
    if (held == 65535U || !port_free(next))
    {
        SKIP("the port after the held one is not free");
    }
    TurnServerHost host(allocator, clock, host_config(&listener, held, next));
    REQUIRE(host.ready());
    for (int round = 0; round < 8; ++round)
    {
        ClientEnd served(allocator, host.listener(0U));
        REQUIRE(allocate(host, clock, served));
        CHECK(served.client.relayed(AddressFamily::V4).port == next);
        served.client.release(clock.now);
        End* const clients[] = {&served};
        REQUIRE(turn_until(host, clock, clients, 1U, [&] { return served.client.state() == TurnClientState::Idle; }));
    }
    CHECK(host.counters().relays_refused == 0U);
    // Freed, the held port is the host's to take.
    holder.close();
    ClientEnd first(allocator, host.listener(0U));
    ClientEnd second(allocator, host.listener(0U));
    REQUIRE(allocate(host, clock, first));
    REQUIRE(allocate(host, clock, second));
    CHECK(first.client.relayed(AddressFamily::V4).port != second.client.relayed(AddressFamily::V4).port);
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
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));
    const u8 data[4] = {1U, 2U, 3U, 4U};
    u8 got[kBytes] = {};
    Endpoint from;
    const auto send = [&](bool df)
    {
        REQUIRE(end.client.send(peer_address, ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, df, clock.now) ==
                TurnSend::Sent);
        REQUIRE(receive_one(host, peer, got, from) == sizeof(data));
    };
    send(true);
    CHECK(host.counters().df_switches == 1U);
    send(true); // already DF: no switch
    CHECK(host.counters().df_switches == 1U);
    send(false);
    CHECK(host.counters().df_switches == 2U);
}

TEST_CASE("TURN server host: IPv6 relays, a dual allocation, an advertised address and two listeners",
          "[net][turn-host][net-reach]")
{
    if (!open_loopback(0U, IpAddress::v6_loopback()).is_open())
    {
        SKIP("the host has no IPv6 loopback");
    }
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listeners[2] = {{IpAddress::v4_loopback(), 0U}, {IpAddress::v6_loopback(), 0U}};
    const IpPrefix loopbacks[2] = {kLoopback, {IpAddress::v6_loopback(), 128U}};
    TurnHostConfig config = host_config(listeners);
    config.listeners = ConstSpan<Endpoint>(listeners, 2U);
    config.server.peers.allow = ConstSpan<IpPrefix>(loopbacks, 2U);
    config.relay_v6 = IpAddress::v6_loopback();
    config.advertised_v4 = IpAddress::v4(127U, 0U, 0U, 9U); // a server behind a one-to-one NAT tells this one
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    CHECK(host.listener(1U).address == IpAddress::v6_loopback());

    // A dual allocation over the IPv4 listener: an IPv4 relayed address as advertised, an IPv6 one as bound.
    ClientEnd dual(allocator, host.listener(0U), TurnPorts::Any, {}, IpAddress::v4_loopback(), TurnFamilies::Dual);
    REQUIRE(allocate(host, clock, dual));
    const Endpoint told = dual.client.relayed(AddressFamily::V4);
    const Endpoint relayed6 = dual.client.relayed(AddressFamily::V6);
    CHECK(told.address == IpAddress::v4(127U, 0U, 0U, 9U));
    CHECK(relayed6.address == IpAddress::v6_loopback());
    CHECK(host.relays_open() == 2U);
    UdpSocket peer4 = open_loopback();
    UdpSocket peer6 = open_loopback(0U, IpAddress::v6_loopback());
    REQUIRE(peer6.is_open());
    const Endpoint peer4_address = peer4.local_endpoint();
    const Endpoint peer6_address = peer6.local_endpoint();
    REQUIRE(dual.client.permit(peer4_address.address, clock.now));
    REQUIRE(dual.client.permit(peer6_address.address, clock.now));
    End* const clients[] = {&dual};
    REQUIRE(
        turn_until(host, clock, clients, 1U, [&] { return dual.client.permitted(peer6_address.address, clock.now); }));
    const u8 hello[2] = {6U, 4U};
    const OutgoingDatagram to_relay6{ConstSpan<u8>(hello, sizeof(hello)), relayed6, Ecn::NotEct};
    REQUIRE(peer6.send(ConstSpan<OutgoingDatagram>(&to_relay6, 1U)).count == 1U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return dual.data_count == 1U; }));
    CHECK(dual.last_peer == peer6_address);
    // The advertised IPv4 address is the NAT's: peers reach the bound one.
    const OutgoingDatagram to_relay4{ConstSpan<u8>(hello, sizeof(hello)), Endpoint{IpAddress::v4_loopback(), told.port},
                                     Ecn::NotEct};
    REQUIRE(peer4.send(ConstSpan<OutgoingDatagram>(&to_relay4, 1U)).count == 1U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return dual.data_count == 2U; }));
    CHECK(dual.last_peer == peer4_address);

    // DONT-FRAGMENT from an IPv4 client to an IPv6 peer is ignored (section 13.1); to an IPv4 peer it sets DF. A
    // host that cannot switch DF (macOS) takes no DONT-FRAGMENT, so its client asks none.
    const bool df = dual.client.dont_fragment();
    CHECK(df == host.switches_df());
    u8 got[kBytes] = {};
    Endpoint from;
    REQUIRE(dual.client.send(peer6_address, ConstSpan<u8>(hello, sizeof(hello)), Ecn::NotEct, df, clock.now) ==
            TurnSend::Sent);
    REQUIRE(receive_one(host, peer6, got, from) == sizeof(hello));
    CHECK(from == relayed6);
    CHECK(host.counters().df_switches == 0U);
    REQUIRE(dual.client.send(peer4_address, ConstSpan<u8>(hello, sizeof(hello)), Ecn::NotEct, df, clock.now) ==
            TurnSend::Sent);
    REQUIRE(receive_one(host, peer4, got, from) == sizeof(hello));
    CHECK(from.port == told.port);
    CHECK(host.counters().df_switches == (host.switches_df() ? 1U : 0U));

    // An IPv6 client over the IPv6 listener, relayed in IPv4: DONT-FRAGMENT is ignored again (section 13.3).
    ClientEnd v6(allocator, host.listener(1U), TurnPorts::Any, {}, IpAddress::v6_loopback());
    REQUIRE(allocate(host, clock, v6));
    REQUIRE(v6.client.permit(peer4_address.address, clock.now));
    End* const v6_clients[] = {&v6};
    REQUIRE(turn_until(host, clock, v6_clients, 1U, [&] { return v6.permitted; }));
    REQUIRE(v6.client.send(peer4_address, ConstSpan<u8>(hello, sizeof(hello)), Ecn::NotEct, v6.client.dont_fragment(),
                           clock.now) == TurnSend::Sent);
    REQUIRE(receive_one(host, peer4, got, from) == sizeof(hello));
    CHECK(from.port == v6.client.relayed(AddressFamily::V4).port);
    CHECK(host.counters().df_switches == (host.switches_df() ? 1U : 0U));
}

TEST_CASE("TURN server host: a peer's closed port reaches the client as an ICMP error in each family (section 11.5)",
          "[net][turn-host][net-reach]")
{
    const bool v6 = open_loopback(0U, IpAddress::v6_loopback()).is_open();
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    const IpPrefix loopbacks[2] = {kLoopback, {IpAddress::v6_loopback(), 128U}};
    TurnHostConfig config = host_config(&listener);
    config.server.peers.allow = ConstSpan<IpPrefix>(loopbacks, v6 ? 2U : 1U);
    if (v6)
    {
        config.relay_v6 = IpAddress::v6_loopback();
    }
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    ClientEnd end(allocator, host.listener(0U), TurnPorts::Any, {}, IpAddress::v4_loopback(),
                  v6 ? TurnFamilies::Dual : TurnFamilies::Default);
    REQUIRE(allocate(host, clock, end));
    End* const clients[] = {&end};
    // Only a host whose sockets read ICMP errors relays them (UdpOptions::icmp_reports: Linux).
    UdpOptions probe;
    probe.bind = listener;
    probe.icmp_reports = true;
    SocketError error = SocketError::None;
    const bool reads = UdpSocket::open(probe, error).features().icmp_reports;
    u32 errors = 0U;
    for (const bool six : {false, true})
    {
        if (six && !v6)
        {
            break;
        }
        INFO("IPv6 " << six);
        const IpAddress address = six ? IpAddress::v6_loopback() : IpAddress::v4_loopback();
        Endpoint gone;
        {
            const UdpSocket closed = open_loopback(0U, address);
            gone = closed.local_endpoint();
        }
        REQUIRE(end.client.permit(address, clock.now));
        REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.client.permitted(address, clock.now); }));
        const u8 data[8] = {8U, 7U, 6U, 5U, 4U, 3U, 2U, 1U};
        REQUIRE(end.client.send(gone, ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, false, clock.now) ==
                TurnSend::Sent);
        if (!reads)
        {
            continue;
        }
        ++errors;
        REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.icmp_count == errors; }));
        CHECK(end.icmp_peer == gone);
        CHECK(end.icmp.type == (six ? 1U : 3U)); // destination unreachable: port
        CHECK(end.icmp.code == (six ? 4U : 3U));
        CHECK(end.icmp.data == 0U);
    }
    // Nothing more reached the client, as a peer's data or an error: a host that reads none relayed none.
    for (u32 turn = 0U; turn < 50U; ++turn)
    {
        static_cast<void>(host.poll());
        end.pump(clock.now);
        host.wait(clock.now + 1'000'000U);
    }
    CHECK(end.data_count == 0U);
    CHECK(end.icmp_count == errors);
    CHECK(host.server().counters().icmp == errors);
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
    CHECK(refused([](TurnHostConfig& config) { config.train_slots = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.train_slots = 65U; }));
    CHECK(!refused([](TurnHostConfig& config) { config.train_slots = 64U; }));
    CHECK(!refused([](TurnHostConfig& config) { config.coalesce_receive = false, config.train_slots = 0U; }));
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

namespace
{
// A host with one UDP and one TCP listener on the loopback, `change` applied to its configuration first.
template <typename Change>
TurnHostConfig tcp_config(const Endpoint* listener, Change change)
{
    TurnHostConfig config = host_config(listener);
    config.tcp_listeners = ConstSpan<Endpoint>(listener + 1, 1U);
    change(config);
    return config;
}

const Endpoint kTcpListeners[2] = {Endpoint{IpAddress::v4_loopback(), 0U}, Endpoint{IpAddress::v4_loopback(), 0U}};

// Turns the host for `ms` milliseconds of real time, its clock still.
void turn_for(TurnServerHost& host, int ms)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline)
    {
        static_cast<void>(host.poll());
        host.wait(0U);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// A STUN Binding request of `bytes` in all (20 and up, a whole of fours), its padding an optional attribute.
usize binding_request(u8* out, usize bytes, u8 id)
{
    std::memset(out, 0, bytes);
    out[1] = 0x01U; // Binding request
    out[2] = static_cast<u8>((bytes - 20U) >> 8U);
    out[3] = static_cast<u8>(bytes - 20U);
    out[4] = 0x21U;
    out[5] = 0x12U;
    out[6] = 0xA4U;
    out[7] = 0x42U;
    out[8] = id;
    if (bytes > 20U)
    {
        out[20] = 0x80U; // comprehension-optional: ignored by the server
        out[21] = 0x77U;
        out[22] = static_cast<u8>((bytes - 24U) >> 8U);
        out[23] = static_cast<u8>(bytes - 24U);
    }
    return bytes;
}
} // namespace

TEST_CASE("TURN server host over TCP: an allocation relays both ways, Not-ECT towards the peer, until its connection "
          "closes",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    TurnServerHost host(allocator, clock, tcp_config(kTcpListeners, [](TurnHostConfig&) {}));
    REQUIRE(host.ready());
    REQUIRE(host.tcp_listener(0U).port != 0U);
    StreamEnd end(allocator, host.tcp_listener(0U));
    REQUIRE(allocate(host, clock, end));
    CHECK(host.connections_open() == 1U);
    CHECK(host.counters().accepted == 1U);
    const Endpoint relayed = end.client.relayed(AddressFamily::V4);
    CHECK(host.relays_open() == 1U);

    // A Send over the stream reaches the peer Not-ECT whatever the client asked (section 15), and a peer's datagram
    // reaches the client as a Data indication on the stream.
    UdpSocket peer = open_loopback();
    REQUIRE(peer.is_open());
    const Endpoint peer_address = peer.local_endpoint();
    REQUIRE(end.client.permit(peer_address.address, clock.now));
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));
    const u8 data[5] = {'s', 't', 'r', 'e', 'a'};
    REQUIRE(end.client.send(peer_address, ConstSpan<u8>(data, sizeof(data)), Ecn::Ect1, false, clock.now) ==
            TurnSend::Sent);
    u8 got[kBytes] = {};
    ReceivedDatagram slot;
    const auto read_peer = [&]
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline)
        {
            static_cast<void>(host.poll());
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
    REQUIRE(read_peer() == sizeof(data));
    CHECK((slot.peer == relayed && slot.ecn == Ecn::NotEct && std::memcmp(got, data, sizeof(data)) == 0));
    const OutgoingDatagram to_relay{ConstSpan<u8>(data, 3U), relayed, Ecn::Ect0};
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.data_count == 1U; }));
    CHECK((end.last_peer == peer_address && end.received == 3U));

    // A channel: ChannelData both ways, padded to four on the stream (3 and 5 data bytes).
    REQUIRE(end.client.bind(peer_address, clock.now) != 0U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.bound; }));
    REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.data_count == 2U; }));
    CHECK(end.received == 3U);
    REQUIRE(end.client.send(peer_address, ConstSpan<u8>(data, sizeof(data)), Ecn::Ect1, false, clock.now) ==
            TurnSend::Sent);
    REQUIRE(read_peer() == sizeof(data));
    CHECK(slot.ecn == Ecn::NotEct);
    CHECK(!end.invalid);
    CHECK(end.written % 4U == 0U);

    // The client's close ends the allocation: its relayed socket closes, nothing relays after.
    end.socket.close();
    REQUIRE(turn_until(host, clock, clients, 0U, [&] { return host.connections_open() == 0U; }));
    CHECK(host.relays_open() == 0U);
    CHECK(host.server().allocations() == 0U);
    CHECK(host.server().counters().closed == 1U);
    CHECK(host.counters().stream_closed == 1U);
    CHECK(host.counters().stream_timeouts == 0U);
}

TEST_CASE("TURN server host over TCP: a connection without an allocation, or inside one message, is closed at its "
          "bound",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    TurnServerHost host(allocator, clock, tcp_config(kTcpListeners, [](TurnHostConfig&) {}));
    REQUIRE(host.ready());
    const auto turn = [&] { host.wait(host.poll()); };

    // No allocation: open until stream_setup_ns, then reset.
    StreamEnd idle(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 1U; }));
    clock.now += 29U * kSecond;
    static_cast<void>(host.poll());
    CHECK(host.connections_open() == 1U);
    clock.now += kSecond;
    bool fin = true;
    REQUIRE(idle.closed_by_server(turn, clock.now, fin));
    CHECK_FALSE(fin);
    CHECK(host.counters().stream_timeouts == 1U);

    // Ten bytes of a message, never the rest: open until stream_frame_ns from its first byte.
    StreamEnd slow(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 1U; }));
    u8 request[64] = {};
    binding_request(request, 20U, 1U);
    slow.write_all(ConstSpan<u8>(request, 10U));
    turn_for(host, 50);
    CHECK(host.counters().stream_received == 0U);
    clock.now += 9U * kSecond;
    static_cast<void>(host.poll());
    CHECK(host.connections_open() == 1U);
    clock.now += kSecond;
    REQUIRE(slow.closed_by_server(turn, clock.now, fin));
    CHECK(host.counters().stream_timeouts == 2U);

    // An allocation holds its connection past stream_setup_ns; its end starts the bound again.
    StreamEnd held(allocator, host.tcp_listener(0U));
    REQUIRE(allocate(host, clock, held));
    clock.now += 60U * kSecond;
    End* const clients[] = {&held};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return held.client.state() == TurnClientState::Allocated; }));
    CHECK(host.connections_open() == 1U);
    held.client.release(clock.now);
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return held.client.state() == TurnClientState::Idle; }));
    CHECK(host.relays_open() == 0U);
    clock.now += 29U * kSecond;
    static_cast<void>(host.poll());
    CHECK(host.connections_open() == 1U);
    clock.now += kSecond;
    REQUIRE(held.closed_by_server(turn, clock.now, fin));
    CHECK(host.counters().stream_timeouts == 3U);
    CHECK(host.connections_open() == 0U);
}

TEST_CASE("TURN server host over TCP: a stream no message can be read from closes, and a message longer than the "
          "connection reads is read past",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    TurnServerHost host(allocator, clock,
                        tcp_config(kTcpListeners, [](TurnHostConfig& config) { config.stream_message_bytes = 1280U; }));
    REQUIRE(host.ready());
    const auto turn = [&] { host.wait(host.poll()); };

    // 2,000 bytes of a Binding request, then one of 20: the first is dropped, the second answered.
    StreamEnd end(allocator, host.tcp_listener(0U));
    u8 request[2048] = {};
    end.write_all(ConstSpan<u8>(request, binding_request(request, 2000U, 1U)));
    end.write_all(ConstSpan<u8>(request, binding_request(request, 20U, 2U)));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.server().counters().bindings == 1U; }));
    CHECK(host.counters().stream_oversize == 1U);
    CHECK(host.counters().stream_received == 2U);
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.answers == 1U; }));
    CHECK(!end.invalid);

    // A first byte no TURN message has (0xC0): the connection is reset.
    const u8 junk[4] = {0xC0U, 0U, 0U, 0U};
    end.write_all(ConstSpan<u8>(junk, sizeof(junk)));
    bool fin = true;
    REQUIRE(end.closed_by_server(turn, clock.now, fin));
    CHECK_FALSE(fin);
    CHECK(host.counters().stream_invalid == 1U);
    CHECK(host.connections_open() == 0U);
}

TEST_CASE("TURN server host over TCP: with every connection slot held a new connection is reset as it comes",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    TurnServerHost host(allocator, clock,
                        tcp_config(kTcpListeners, [](TurnHostConfig& config) { config.connections = 1U; }));
    REQUIRE(host.ready());
    StreamEnd first(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 1U; }));
    StreamEnd second(allocator, host.tcp_listener(0U));
    bool fin = true;
    REQUIRE(second.closed_by_server([&] { host.wait(host.poll()); }, clock.now, fin));
    CHECK_FALSE(fin);
    CHECK(host.counters().stream_refused == 1U);
    CHECK(host.counters().accepted == 1U);
    // The slot freed takes the next one.
    first.socket.close();
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 0U; }));
    StreamEnd third(allocator, host.tcp_listener(0U));
    REQUIRE(allocate(host, clock, third));
    CHECK(host.counters().accepted == 2U);
}

TEST_CASE("TURN server host over TCP: one source holds source_setups connections not yet allocated, the next reset "
          "as it comes, and a first allocation or a close frees its place",
          "[net][turn-host][net-reach]")
{
    // Threat T13: without the bound one source could hold every slot for stream_setup_ns at a time. Loopback is one
    // source.
    CountingAllocator allocator;
    TestClock clock;
    TurnServerHost host(allocator, clock,
                        tcp_config(kTcpListeners,
                                   [](TurnHostConfig& config)
                                   {
                                       config.connections = 4U;
                                       config.source_setups = 2U;
                                   }));
    REQUIRE(host.ready());
    const auto turn = [&]
    {
        host.wait(host.poll());
    };
    const auto refused = [&]
    {
        StreamEnd end(allocator, host.tcp_listener(0U));
        bool fin = true;
        return end.closed_by_server(turn, clock.now, fin) && !fin;
    };
    StreamEnd first(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 1U; }));
    StreamEnd second(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 2U; }));
    CHECK(refused());
    CHECK(host.counters().source_refused == 1U);
    CHECK(host.counters().stream_refused == 0U);
    CHECK(host.counters().accepted == 2U);
    CHECK(host.connections_open() == 2U);
    // The first connection's allocation takes it off the count: one more is taken, the next refused.
    REQUIRE(allocate(host, clock, first));
    StreamEnd third(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 3U; }));
    CHECK(refused());
    CHECK(host.counters().source_refused == 2U);
    // A close takes the second off: one more is taken.
    second.socket.close();
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 2U; }));
    StreamEnd fourth(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 3U; }));
    CHECK(host.counters().accepted == 4U);
    CHECK(host.counters().source_refused == 2U);
    // The allocated connection still relays: its count was its alone.
    End* const clients[] = {&first};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return first.client.state() == TurnClientState::Allocated; }));
    CHECK(host.relays_open() == 1U);
}

TEST_CASE("TURN server host over TCP: a connection whose allocation ends counts against its source again, and one past "
          "source_setups then closes at that turn's end with its answer written",
          "[net][turn-host][net-reach]")
{
    // Threat T13: a source with credentials could otherwise allocate and release on each connection in turn and hold
    // every slot for stream_setup_ns. Loopback is one source.
    CountingAllocator allocator;
    TestClock clock;
    TurnServerHost host(allocator, clock,
                        tcp_config(kTcpListeners,
                                   [](TurnHostConfig& config)
                                   {
                                       config.connections = 4U;
                                       config.source_setups = 1U;
                                   }));
    REQUIRE(host.ready());
    const auto turn = [&]
    {
        host.wait(host.poll());
    };
    const auto refused = [&]
    {
        StreamEnd end(allocator, host.tcp_listener(0U));
        bool fin = true;
        return end.closed_by_server(turn, clock.now, fin) && !fin;
    };
    // Under the cap: the release counts the connection again, so the next is refused.
    StreamEnd first(allocator, host.tcp_listener(0U));
    End* const firsts[] = {&first};
    REQUIRE(allocate(host, clock, first));
    first.client.release(clock.now);
    REQUIRE(turn_until(host, clock, firsts, 1U, [&] { return first.client.state() == TurnClientState::Idle; }));
    CHECK(host.connections_open() == 1U);
    CHECK(refused());
    CHECK(host.counters().source_refused == 1U);
    // Allocated again it is off the count, and the next connection takes the source's place.
    REQUIRE(allocate(host, clock, first));
    StreamEnd second(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 2U; }));
    // Its release finds the source at its cap: the delete's answer, then a FIN.
    first.client.release(clock.now);
    bool fin = false;
    REQUIRE(first.closed_by_server(turn, clock.now, fin));
    CHECK(fin);
    CHECK(first.client.state() == TurnClientState::Idle); // the answer came before the FIN
    CHECK(first.client.end() == TurnEnd::Deleted);
    CHECK(host.counters().source_closed == 1U);
    CHECK(host.counters().stream_timeouts == 0U);
    CHECK(host.connections_open() == 1U);
    CHECK(host.relays_open() == 0U);
    // An allocation that expires does the same: the second's, the source's place taken meanwhile by a third.
    REQUIRE(allocate(host, clock, second));
    clock.now += u64{kTurnDefaultLifetimeS} * kSecond - 10U * kSecond;
    StreamEnd third(allocator, host.tcp_listener(0U));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.connections_open() == 2U; }));
    clock.now += 11U * kSecond; // past the second's lifetime, inside the third's setup bound
    REQUIRE(second.closed_by_server(turn, clock.now, fin));
    CHECK(fin);
    CHECK(host.counters().source_closed == 2U);
    CHECK(host.counters().source_refused == 1U);
    CHECK(host.counters().stream_timeouts == 0U);
    CHECK(host.connections_open() == 1U);
    CHECK(host.relays_open() == 0U);
}

namespace
{
// The host's UDP and TCP, its connections' writes held while `hold` is set: what the server writes stays in each
// connection's send buffer, exactly as a client that reads nothing makes it once the socket's buffers are full.
class HoldingPoller final : public SocketPoller
{
public:
    class Held final : public StreamSocket
    {
    public:
        [[nodiscard]] Endpoint local_endpoint() const noexcept override { return inner->local_endpoint(); }
        [[nodiscard]] Endpoint peer_endpoint() const noexcept override { return inner->peer_endpoint(); }
        [[nodiscard]] StreamResult read(Span<u8> out) noexcept override
        {
            const StreamResult result = inner->read(out);
            owner->ended = owner->ended || result.ended;
            return result;
        }
        [[nodiscard]] StreamResult write(ConstSpan<u8> bytes) noexcept override
        {
            return owner->hold ? StreamResult{0U, SocketError::Busy, false} : inner->write(bytes);
        }
        [[nodiscard]] SocketError shutdown_send() noexcept override { return inner->shutdown_send(); }
        [[nodiscard]] u8 wait(u8 interests, u64 timeout_ns) noexcept override
        {
            return inner->wait(interests, timeout_ns);
        }

        HoldingPoller* owner = nullptr;
        StreamSocket* inner = nullptr;
    };

    HoldingPoller(CountingAllocator& allocator, u32 slots, u32 streams) : host(allocator, slots, streams, 1U)
    {
        REQUIRE(streams <= kMostStreams);
    }

    [[nodiscard]] DatagramSocket* open(u32 slot, const UdpOptions& options, SocketError& error) noexcept override
    {
        return host.open(slot, options, error);
    }
    [[nodiscard]] DatagramSocket* socket(u32 slot) noexcept override { return host.socket(slot); }
    [[nodiscard]] BatchResult receive(u32 slot, Span<ReceivedDatagram> slots) noexcept override
    {
        return host.receive(slot, slots);
    }
    void close(u32 slot) noexcept override { host.close(slot); }
    [[nodiscard]] usize wait(Span<u32> out, u64 timeout_ns) noexcept override { return host.wait(out, timeout_ns); }
    [[nodiscard]] bool listen(u32 index, const TcpListenOptions& options, Endpoint& bound,
                              SocketError& error) noexcept override
    {
        return host.listen(index, options, bound, error);
    }
    void unlisten(u32 index) noexcept override { host.unlisten(index); }
    [[nodiscard]] StreamSocket* accept(u32 listener, u32 slot, SocketError& error) noexcept override
    {
        StreamSocket* const inner = host.accept(listener, slot, error);
        if (inner == nullptr)
        {
            return nullptr;
        }
        held[slot].owner = this;
        held[slot].inner = inner;
        return &held[slot];
    }
    void interest(SocketKind kind, u32 index, u8 interests) noexcept override { host.interest(kind, index, interests); }
    void close_stream(u32 slot, bool reset) noexcept override { host.close_stream(slot, reset); }
    [[nodiscard]] usize wait(Span<SocketReady> out, u64 timeout_ns) noexcept override
    {
        return host.wait(out, timeout_ns);
    }

    static constexpr u32 kMostStreams = 8U;
    HostPoller host;
    Held held[kMostStreams];
    bool hold = false;  // writes meet Busy
    bool ended = false; // a read reported a client's end
};
} // namespace

TEST_CASE("TURN server host over TCP: a client that does not read loses relayed data in whole messages, and its "
          "answers keep their room",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const TurnHostConfig config = tcp_config(kTcpListeners,
                                             [](TurnHostConfig& change)
                                             {
                                                 change.connections = 2U;
                                                 change.relays = 2U;
                                                 change.stream_send_bytes = 2U * kTurnStreamAnswerBytes;
                                             });
    HoldingPoller poller(allocator, 1U + config.relays, config.connections + 1U);
    REQUIRE(poller.host.ready());
    TurnServerHost host(allocator, clock, config, poller);
    REQUIRE(host.ready());
    StreamEnd end(allocator, host.tcp_listener(0U));
    REQUIRE(allocate(host, clock, end));
    const Endpoint relayed = end.client.relayed(AddressFamily::V4);
    UdpSocket peer = open_loopback();
    REQUIRE(peer.is_open());
    REQUIRE(end.client.permit(peer.local_endpoint().address, clock.now));
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));

    // 20 Data indications of 1,036 bytes on the stream (1,000 data bytes) while nothing is written: relayed data is
    // queued only while 4,096 bytes stay free of 8,192, so three are, and the rest are dropped whole.
    poller.hold = true;
    const u64 answers_queued = host.counters().stream_queued;
    const u64 received = host.counters().received;
    u8 data[1000] = {};
    const OutgoingDatagram to_relay{ConstSpan<u8>(data, sizeof(data)), relayed, Ecn::NotEct};
    for (u32 index = 0U; index < 20U; ++index)
    {
        data[0] = static_cast<u8>(index);
        REQUIRE(peer.send(ConstSpan<OutgoingDatagram>(&to_relay, 1U)).count == 1U);
    }
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.counters().received == received + 20U; }));
    CHECK(host.counters().stream_queued == answers_queued + 3U);
    CHECK(host.counters().stream_dropped == 17U);

    // A request meanwhile is read and answered into the room kept for answers.
    const u32 before = end.answers;
    u8 request[32] = {};
    end.write_all(ConstSpan<u8>(request, binding_request(request, 20U, 8U)));
    REQUIRE(turn_until(host, clock, nullptr, 0U, [&] { return host.server().counters().bindings == 1U; }));
    CHECK(host.counters().stream_queued == answers_queued + 4U);

    // Written now: every message whole and in order, the three data and the answer.
    poller.hold = false;
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.answers == before + 1U; }));
    CHECK(!end.invalid);
    CHECK(end.data_count == 3U);
    CHECK(end.last[0] == 2U);
    end.write_all(ConstSpan<u8>(request, binding_request(request, 20U, 9U)));
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.answers == before + 2U; }));
    CHECK(host.connections_open() == 1U);
}

TEST_CASE("TURN server host over TCP: answers waiting at the client's end leave before the FIN when room comes, or "
          "the connection is reset at stream_drain_ns",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const TurnHostConfig config = tcp_config(kTcpListeners,
                                             [](TurnHostConfig& change)
                                             {
                                                 change.connections = 1U;
                                                 change.relays = 2U;
                                                 change.stream_drain_ns = 2'000'000'000U;
                                             });
    HoldingPoller poller(allocator, 1U + config.relays, config.connections + 1U);
    REQUIRE(poller.host.ready());
    TurnServerHost host(allocator, clock, config, poller);
    REQUIRE(host.ready());
    StreamEnd end(allocator, host.tcp_listener(0U));
    REQUIRE(allocate(host, clock, end));
    const Endpoint client = end.socket.local_endpoint();
    REQUIRE(host.server().allocated(static_cast<u16>(kTurnMaxListeners), client));
    UdpSocket peer = open_loopback();
    REQUIRE(peer.is_open());
    REQUIRE(end.client.permit(peer.local_endpoint().address, clock.now));
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));
    const u32 before = end.answers;

    // Two Binding requests, a Send and the client's end (shutdown of its sending side) while the host's writes are
    // held: both requests answered into the connection's buffer, which waits for room, and the Send relayed before
    // the allocation ends, at once, so no peer's data is queued behind the answers.
    poller.hold = true;
    u8 request[32] = {};
    end.write_all(ConstSpan<u8>(request, binding_request(request, 20U, 1U)));
    end.write_all(ConstSpan<u8>(request, binding_request(request, 20U, 2U)));
    const u8 data[5] = {'d', 'r', 'a', 'i', 'n'};
    REQUIRE(end.client.send(peer.local_endpoint(), ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, false, clock.now) ==
            TurnSend::Sent);
    REQUIRE(end.socket.shutdown_send() == SocketError::None);
    REQUIRE(
        turn_until(host, clock, nullptr, 0U, [&] { return poller.ended && host.server().counters().bindings == 2U; }));
    CHECK_FALSE(host.server().allocated(static_cast<u16>(kTurnMaxListeners), client));
    CHECK(host.connections_open() == 1U);
    u8 got[kBytes] = {};
    Endpoint from;
    CHECK(receive_one(host, peer, got, from) == sizeof(data));
    const u64 end_ns = clock.now;
    bool fin = false;
    SECTION("room comes: every answer, then a FIN")
    {
        clock.now = end_ns + config.stream_drain_ns - 1U;
        static_cast<void>(host.poll());
        CHECK(host.connections_open() == 1U);
        poller.hold = false;
        REQUIRE(end.closed_by_server([&] { static_cast<void>(host.poll()); }, clock.now, fin));
        CHECK(fin);
        CHECK(end.answers == before + 2U);
        CHECK(host.counters().stream_timeouts == 0U);
    }
    SECTION("no room by the bound: a reset, nothing written")
    {
        clock.now = end_ns + config.stream_drain_ns - 1U;
        static_cast<void>(host.poll());
        CHECK(host.connections_open() == 1U);
        clock.now = end_ns + config.stream_drain_ns;
        static_cast<void>(host.poll());
        CHECK(host.connections_open() == 0U);
        CHECK(host.counters().stream_timeouts == 1U);
        poller.hold = false;
        REQUIRE(end.closed_by_server([&] { static_cast<void>(host.poll()); }, clock.now, fin));
        CHECK_FALSE(fin);
        CHECK(end.answers == before);
    }
    CHECK(!end.invalid);
    CHECK(host.counters().stream_closed == 1U);
}

TEST_CASE("TURN server host over TCP: its configuration's bounds, and storage refused at every step",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    CHECK(TurnServerHost(allocator, clock, tcp_config(kTcpListeners, [](TurnHostConfig&) {})).ready());
    const auto refused = [&](auto change)
    {
        return !TurnServerHost(allocator, clock, tcp_config(kTcpListeners, change)).ready();
    };
    CHECK(refused([](TurnHostConfig& config) { config.connections = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.connections = kTurnMaxConnections + 1U; }));
    CHECK(refused([](TurnHostConfig& config) { config.stream_message_bytes = 1279U; }));
    CHECK(refused([](TurnHostConfig& config) { config.stream_message_bytes = kStunMaxBytes + 1U; }));
    CHECK(refused([](TurnHostConfig& config) { config.stream_send_bytes = 2U * kTurnStreamAnswerBytes - 1U; }));
    CHECK(refused([](TurnHostConfig& config) { config.stream_send_bytes = (u32{1} << 24U) + 1U; }));
    CHECK(refused([](TurnHostConfig& config) { config.stream_setup_ns = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.stream_frame_ns = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.stream_drain_ns = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.source_setups = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.source_setups = kTurnMaxConnections + 1U; }));
    CHECK(refused([](TurnHostConfig& config) { config.source_ipv4_bits = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.source_ipv4_bits = 33U; }));
    CHECK(refused([](TurnHostConfig& config) { config.source_ipv6_bits = 0U; }));
    CHECK(refused([](TurnHostConfig& config) { config.source_ipv6_bits = 129U; }));
    CHECK(!refused([](TurnHostConfig& config) { config.connections = 1U; }));
    CHECK(!refused(
        [](TurnHostConfig& config)
        {
            config.source_setups = kTurnMaxConnections;
            config.source_ipv4_bits = 1U;
            config.source_ipv6_bits = 128U;
        }));
    // A TCP listener another socket holds.
    SocketError error = SocketError::None;
    TcpListenOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    TcpListener holder = TcpListener::open(options, error);
    REQUIRE(holder.is_open());
    const Endpoint held[2] = {Endpoint{IpAddress::v4_loopback(), 0U}, holder.local_endpoint()};
    CHECK(!TurnServerHost(allocator, clock, tcp_config(held, [](TurnHostConfig&) {})).ready());
    // Storage the allocator refuses, at every step, and nothing left behind.
    CountingAllocator counting;
    {
        const TurnServerHost host(counting, clock, tcp_config(kTcpListeners, [](TurnHostConfig&) {}));
        REQUIRE(host.ready());
    }
    CHECK(counting.live() == 0U);
    for (usize refuse = 0U; refuse < counting.calls(); ++refuse)
    {
        CountingAllocator refusing;
        refusing.refuse_call(refuse);
        {
            const TurnServerHost host(refusing, clock, tcp_config(kTcpListeners, [](TurnHostConfig&) {}));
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
    End* const clients[] = {&end};
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.permitted; }));

    // 1400 bytes over a 1280-byte hop: without DF the router fragments it and the far host reads it whole.
    static u8 data[1400];
    std::memset(data, 0x5A, sizeof(data));
    REQUIRE(end.client.send(far_address, ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, false, clock.now) ==
            TurnSend::Sent);
    static u8 got[kBytes];
    Endpoint from;
    CHECK(receive_one(host, far, got, from) == sizeof(data));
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

TEST_CASE("TURN server host: every ICMP error the path sends a relayed datagram reaches the client, in both families "
          "(section 11.5)",
          "[.netns]")
{
    using crd::net::testing::RouterPath;
    RouterPath& path = RouterPath::get();
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener = RouterPath::at(RouterPath::Near, false, 0U);
    constexpr u8 unique_local[16] = {0xFDU, 0x71U};
    const IpPrefix private_ranges[2] = {{IpAddress::v4(10U, 0U, 0U, 0U), 8U}, {IpAddress::v6(unique_local), 16U}};
    TurnHostConfig config = host_config(&listener);
    config.server.peers.allow = ConstSpan<IpPrefix>(private_ranges, 2U);
    config.relay_v4 = listener.address;
    config.relay_v6 = RouterPath::at(RouterPath::Near, true, 0U).address;
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    ClientEnd end(allocator, host.listener(0U), TurnPorts::Any, {}, listener.address, TurnFamilies::Dual);
    REQUIRE(allocate(host, clock, end));
    End* const clients[] = {&end};
    path.fates(true);
    u32 errors = 0U;
    for (const bool v6 : {false, true})
    {
        Endpoint gone;
        {
            const UdpSocket closed = path.open(RouterPath::Far, v6);
            gone = closed.local_endpoint();
        }
        struct Expected
        {
            Endpoint to;
            u32 type = 0U;
            u32 code = 0U;
        };
        // The far host's closed port, the router's prohibited and unreachable routes, and a loop's hop limit.
        const Expected expected[] = {
            {gone, v6 ? 1U : 3U, v6 ? 4U : 3U},
            {RouterPath::fated(RouterPath::Prohibited, v6), v6 ? 1U : 3U, v6 ? 1U : 13U},
            {RouterPath::fated(RouterPath::Unroutable, v6), v6 ? 1U : 3U, v6 ? 0U : 1U},
            {RouterPath::fated(RouterPath::Looped, v6), v6 ? 3U : 11U, 0U},
        };
        for (const Expected& error : expected)
        {
            INFO("IPv6 " << v6 << ", error " << errors);
            REQUIRE(end.client.permit(error.to.address, clock.now));
            REQUIRE(turn_until(host, clock, clients, 1U,
                               [&] { return end.client.permitted(error.to.address, clock.now); }));
            const u8 data[32] = {};
            path.pace(error.to);
            REQUIRE(end.client.send(error.to, ConstSpan<u8>(data, sizeof(data)), Ecn::NotEct, false, clock.now) ==
                    TurnSend::Sent);
            ++errors;
            REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.icmp_count == errors; }));
            CHECK(end.icmp_peer == error.to);
            CHECK(end.icmp.type == error.type);
            CHECK(end.icmp.code == error.code);
            CHECK(end.icmp.data == 0U);
        }
    }
    path.fates(false);
    // An ICMPv6 error forged off the path, quoting a datagram the relayed socket could have sent a permitted peer: one
    // of a relayed type reaches the client as any error does (section 11.5 trusts the quote), and one of type 0, which
    // the host passes up as an error of unknown type, reaches it as nothing, never as that peer's data.
    const Endpoint far = path.open(RouterPath::Far, true).local_endpoint();
    path.forge_icmp6(1U, 4U, end.client.relayed(AddressFamily::V6), far);
    ++errors;
    REQUIRE(turn_until(host, clock, clients, 1U, [&] { return end.icmp_count == errors; }));
    CHECK((end.icmp_peer == far && end.icmp.type == 1U && end.icmp.code == 4U));
    path.forge_icmp6(0U, 0U, end.client.relayed(AddressFamily::V6), far);
    for (u32 turn = 0U; turn < 50U; ++turn)
    {
        static_cast<void>(host.poll());
        end.pump(clock.now);
        host.wait(clock.now + 1'000'000U);
    }
    CHECK(end.data_count == 0U);
    CHECK(end.icmp_count == errors);
    CHECK(host.server().counters().icmp == errors);
}

namespace
{
// This thread without CAP_NET_BIND_SERVICE in its effective set while it lives, and this namespace's privileged ports
// up to `start`: a bind below it then meets EACCES, as Windows' excluded port ranges meet WSAEACCES. Both restored
// after; `held` is false where the namespace or the capabilities refused.
class RefusedPorts
{
public:
    explicit RefusedPorts(u32 start)
    {
        m_held = read_start(m_start) && write_start(start) && bind_service(false);
    }
    ~RefusedPorts()
    {
        static_cast<void>(bind_service(true));
        static_cast<void>(write_start(m_start));
    }
    RefusedPorts(const RefusedPorts&) = delete;
    RefusedPorts& operator=(const RefusedPorts&) = delete;

    [[nodiscard]] bool held() const { return m_held; }

private:
    static constexpr const char* kStart = "/proc/sys/net/ipv4/ip_unprivileged_port_start";

    static bool read_start(u32& start)
    {
        FILE* const file = std::fopen(kStart, "r");
        char line[16] = {};
        const bool read = file != nullptr && std::fgets(line, sizeof(line), file) != nullptr;
        if (file != nullptr)
        {
            std::fclose(file);
        }
        char* end = nullptr;
        const unsigned long value = read ? std::strtoul(line, &end, 10) : 0UL;
        start = static_cast<u32>(value);
        return read && end != line && value <= 65535UL;
    }

    static bool write_start(u32 start)
    {
        FILE* const file = std::fopen(kStart, "w");
        const bool written = file != nullptr && std::fprintf(file, "%u\n", start) > 0;
        return file != nullptr && std::fclose(file) == 0 && written;
    }

    static bool bind_service(bool on)
    {
        __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
        __user_cap_data_struct data[_LINUX_CAPABILITY_U32S_3] = {};
        if (::syscall(SYS_capget, &header, data) != 0)
        {
            return false;
        }
        const u32 bit = u32{1} << CAP_NET_BIND_SERVICE;
        data[0].effective = on ? (data[0].effective | bit) : (data[0].effective & ~bit);
        return ::syscall(SYS_capset, &header, data) == 0;
    }

    u32 m_start = 1024U;
    bool m_held = false;
};
} // namespace

TEST_CASE("TURN server host: a port the host refuses is drawn again, as one it holds is", "[.netns]")
{
    // Ports 1024 to 1099 refused and 1100 free: a draw that meets a refused port draws again (RFC 6056's Algorithm 2)
    // until the free one binds. Four allocations in turn each start from a fresh draw, so at least one meets a refusal
    // unless the first draw of every one is 1100 (one chance in 77 to the fourth).
    static_cast<void>(crd::net::testing::RouterPath::get()); // this namespace's loopback up
    constexpr u16 free_port = 1100U;
    RefusedPorts refused(free_port);
    if (!refused.held())
    {
        SKIP("this namespace's privileged ports or this thread's capabilities could not be set");
    }
    REQUIRE(!port_free(1024U));
    REQUIRE(port_free(free_port));
    CountingAllocator allocator;
    TestClock clock;
    const Endpoint listener{IpAddress::v4_loopback(), 0U};
    TurnHostConfig config = host_config(&listener, 1024U, free_port);
    config.port_draws = 4096U;
    TurnServerHost host(allocator, clock, config);
    REQUIRE(host.ready());
    for (int round = 0; round < 4; ++round)
    {
        ClientEnd served(allocator, host.listener(0U));
        REQUIRE(allocate(host, clock, served));
        CHECK(served.client.relayed(AddressFamily::V4).port == free_port);
        served.client.release(clock.now);
        End* const clients[] = {&served};
        REQUIRE(turn_until(host, clock, clients, 1U, [&] { return served.client.state() == TurnClientState::Idle; }));
    }
    CHECK(host.counters().port_taken != 0U);
    CHECK(host.counters().relays_refused == 0U);
}
#endif

// ---- On a scripted poller (NET-SIM's stand-in): each refusal a host makes, on the script's say ----

namespace
{
using crd::net::testing::kScriptedBytes;
using crd::net::testing::kScriptedUnlimited;
using crd::net::testing::ScriptedDatagram;
using crd::net::testing::ScriptedMessage;
using crd::net::testing::ScriptedPoller;
using crd::net::testing::ScriptedSend;
using crd::net::testing::ScriptedStream;

const Endpoint kScriptedListeners[2] = {{IpAddress::v4(192U, 0U, 2U, 1U), 3478U},
                                        {IpAddress::v4(192U, 0U, 2U, 1U), 3479U}};
const IpAddress kScriptedRelay = IpAddress::v4(192U, 0U, 2U, 2U);
const IpPrefix kScriptedPeers{IpAddress::v4(203U, 0U, 113U, 0U), 24U};
const Endpoint kScriptedPeer{IpAddress::v4(203U, 0U, 113U, 9U), 5000U};
const Endpoint kScriptedClients[2] = {{IpAddress::v4(198U, 51U, 100U, 7U), 40000U},
                                      {IpAddress::v4(198U, 51U, 100U, 8U), 40000U}};

TurnHostConfig scripted_config(u32 relays)
{
    TurnHostConfig config = relaying_server(kScriptedListeners[0], kScriptedRelay, kScriptedPeers);
    config.relays = relays;
    config.first_port = 50000U;
    config.last_port = 50099U;
    config.slot_bytes = 1280U;
    config.coalesce_receive = false;
    return config;
}

// A TURN client whose datagrams reach the scripted listener's queue from its own address, or with `stream` set its
// messages the open connections from its address, padded to four (section 3.1).
class ScriptedClient final : public TurnClientOutput
{
public:
    ScriptedClient(CountingAllocator& allocator, ScriptedPoller& poller_, const Endpoint& self_, TurnPorts ports)
        : poller(poller_), self(self_), client(allocator, config(ports), *this)
    {
        REQUIRE(client.ready());
    }

    static TurnClientConfig config(TurnPorts ports)
    {
        TurnClientConfig out = first_user_entry(kScriptedListeners[0], AddressFamily::V4, true);
        out.ports = ports;
        out.keepalive_ns = 0U;
        return out;
    }

    void to_server(u32, const Endpoint&, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        if (stream)
        {
            u8 padded[kScriptedBytes + 3U] = {};
            std::memcpy(padded, bytes.data(), bytes.size());
            for (ScriptedStream& connection : poller.streams)
            {
                if (connection.open && connection.peer == self)
                {
                    static_cast<void>(connection.deliver(ConstSpan<u8>(padded, turn_stream_bytes(bytes.size()))));
                }
            }
            return;
        }
        ScriptedDatagram datagram;
        datagram.peer = self;
        std::memcpy(datagram.bytes, bytes.data(), bytes.size());
        datagram.size = bytes.size();
        datagram.ecn = ecn;
        static_cast<void>(poller.sockets[0].deliver(datagram));
    }

    void on_data(const Endpoint&, ConstSpan<u8> data, Ecn) noexcept override
    {
        ++data_count;
        last_size = data.size();
        if (!sizes.full())
        {
            sizes.push_back(data.size());
        }
    }

    void on_permission(const IpAddress&, const TurnError& error) noexcept override
    {
        permitted = error.code == 0U && error.outcome == StunOutcome::Answered;
    }

    ScriptedPoller& poller;
    Endpoint self;
    TurnClient client;
    bool stream = false;
    u32 data_count = 0U;
    usize last_size = 0U;
    crd::containers::FixedArray<usize, 16> sizes; // each datagram's, in order
    bool permitted = false;
};

// A host on a scripted poller, two clients before its listener and a peer behind its relays; what the relays sent is
// kept in `to_peer`.
class ScriptedWorld
{
public:
    explicit ScriptedWorld(const TurnHostConfig& config, bool switches = true, TurnPorts ports = TurnPorts::Any,
                           bool coalesces = false)
        : poller(std::make_unique<ScriptedPoller>(static_cast<u32>(config.listeners.size())))
    {
        poller->switches = switches;
        poller->coalesces = coalesces;
        poller->datagram_bytes = config.slot_bytes;
        host = std::make_unique<TurnServerHost>(allocator, clock, config, *poller);
        for (usize index = 0U; index < 2U; ++index)
        {
            clients[index] = std::make_unique<ScriptedClient>(allocator, *poller, kScriptedClients[index], ports);
        }
    }

    // One turn of the host, what its listener sent handed to the clients, then the clients' timers.
    void turn()
    {
        static_cast<void>(host->poll());
        for (const ScriptedSend& sent : poller->sent)
        {
            if (sent.slot >= poller->first_relay)
            {
                REQUIRE(!to_peer.full());
                to_peer.push_back(sent);
                continue;
            }
            for (const std::unique_ptr<ScriptedClient>& end : clients)
            {
                if (sent.peer == end->self)
                {
                    end->client.on_datagram(0U, poller->sockets[sent.slot].local, ConstSpan<u8>(sent.bytes, sent.size),
                                            sent.ecn, clock.now);
                }
            }
        }
        poller->sent.clear();
        for (const ScriptedMessage& message : poller->messages)
        {
            for (const std::unique_ptr<ScriptedClient>& end : clients)
            {
                if (end->stream && message.peer == end->self)
                {
                    end->client.on_datagram(0U, kScriptedListeners[0], ConstSpan<u8>(message.bytes, message.size),
                                            Ecn::NotEct, clock.now);
                }
            }
        }
        poller->messages.clear();
        for (const std::unique_ptr<ScriptedClient>& end : clients)
        {
            static_cast<void>(end->client.on_timers(clock.now));
        }
    }

    // Whether client `index`'s Allocate ends Allocated within a few turns.
    bool allocate(usize index)
    {
        TurnClient& client = clients[index]->client;
        if (client.allocate(0U, clock.now) != TurnStart::Started)
        {
            return false;
        }
        for (int turns = 0; turns < 8 && client.state() == TurnClientState::Allocating; ++turns)
        {
            turn();
        }
        return client.state() == TurnClientState::Allocated;
    }

    bool permit(usize index)
    {
        if (!clients[index]->client.permit(kScriptedPeer.address, clock.now))
        {
            return false;
        }
        for (int turns = 0; turns < 8 && !clients[index]->permitted; ++turns)
        {
            turn();
        }
        return clients[index]->permitted;
    }

    // The slot of client `index`'s relayed socket; kScriptedSlots for none.
    [[nodiscard]] u32 relay_slot(usize index) const
    {
        const Endpoint relayed = clients[index]->client.relayed(AddressFamily::V4);
        for (u32 slot = poller->first_relay; slot < crd::net::testing::kScriptedSlots; ++slot)
        {
            if (poller->sockets[slot].open && poller->sockets[slot].local == relayed)
            {
                return slot;
            }
        }
        return crd::net::testing::kScriptedSlots;
    }

    // A Send indication of `size` bytes, each `fill`, from client 0 to the peer.
    void send(u8 fill, bool dont_fragment, usize size = 4U)
    {
        u8 data[64] = {};
        std::memset(data, fill, sizeof(data));
        REQUIRE(clients[0]->client.send(kScriptedPeer, ConstSpan<u8>(data, size), Ecn::NotEct, dont_fragment,
                                        clock.now) == TurnSend::Sent);
    }

    // The peer's datagram of `size` bytes to `slot`.
    void from_peer(u32 slot, usize size)
    {
        ScriptedDatagram datagram;
        datagram.peer = kScriptedPeer;
        datagram.size = size;
        REQUIRE(poller->sockets[slot].deliver(datagram));
    }

    CountingAllocator allocator;
    TestClock clock;
    std::unique_ptr<ScriptedPoller> poller;
    std::unique_ptr<TurnServerHost> host;
    std::unique_ptr<ScriptedClient> clients[2];
    crd::containers::FixedArray<ScriptedSend, 16> to_peer;
};
} // namespace

TEST_CASE("TURN server host on an injected poller: listeners in the first slots, relays after, every socket closed "
          "when it ends",
          "[net][turn-host][net-reach]")
{
    ScriptedWorld world(scripted_config(4U));
    REQUIRE(world.host->ready());
    CHECK(world.host->listener(0U) == kScriptedListeners[0]);
    CHECK(world.host->switches_df());
    CHECK(world.poller->open_count() == 1U); // the DF probe's socket closed again
    REQUIRE(world.allocate(0U));
    const Endpoint relayed = world.clients[0]->client.relayed(AddressFamily::V4);
    CHECK(relayed.address == kScriptedRelay);
    CHECK((relayed.port >= 50000U && relayed.port <= 50099U));
    const u32 slot = world.relay_slot(0U);
    CHECK(slot == 1U);                                 // the lowest free slot
    CHECK(!world.poller->sockets[slot].dont_fragment); // fragmentable until a Send asks DF (section 14)
    REQUIRE(world.permit(0U));
    world.send(7U, false);
    world.turn();
    REQUIRE(world.to_peer.size() == 1U);
    CHECK((world.to_peer[0].peer == kScriptedPeer && world.to_peer[0].size == 4U && world.to_peer[0].bytes[0] == 7U));
    world.from_peer(slot, 9U);
    world.turn();
    CHECK((world.clients[0]->data_count == 1U && world.clients[0]->last_size == 9U));
    CHECK(world.host->relays_open() == 1U);
    world.host.reset();
    CHECK(world.poller->open_count() == 0U);
    CHECK(world.poller->relays_closed == world.poller->relays_opened);
    CHECK(world.poller->faults == 0U);
}

TEST_CASE("TURN server host on an injected poller: a send the host cannot take now drops the rest of its stage, and "
          "one it refuses for good is passed over",
          "[net][turn-host][net-reach]")
{
    ScriptedWorld world(scripted_config(4U));
    REQUIRE((world.host->ready() && world.allocate(0U) && world.permit(0U)));
    const u32 slot = world.relay_slot(0U);
    world.poller->sockets[slot].busy_after = 1U;
    const TurnHostCounters before = world.host->counters();
    world.send(1U, false);
    world.send(2U, false);
    world.send(3U, false);
    world.turn();
    REQUIRE(world.to_peer.size() == 1U);
    CHECK(world.to_peer[0].bytes[0] == 1U);
    CHECK(world.host->counters().send_dropped - before.send_dropped == 2U);
    CHECK(world.poller->busy_dropped == 2U);
    world.to_peer.clear();
    world.poller->sockets[slot].busy_after = ~u32{0};
    world.poller->sockets[slot].refuse = 1U;
    world.send(4U, false);
    world.send(5U, false);
    world.send(6U, false);
    world.turn();
    REQUIRE(world.to_peer.size() == 2U);
    CHECK((world.to_peer[0].bytes[0] == 5U && world.to_peer[1].bytes[0] == 6U));
    CHECK(world.host->counters().send_dropped - before.send_dropped == 3U);
    CHECK(world.host->counters().sent == world.poller->taken);
    CHECK(world.poller->faults == 0U);
}

TEST_CASE("TURN server host on an injected poller: a datagram longer than its slot is dropped and counted, and a "
          "failed receive leaves what waits for the next turn",
          "[net][turn-host][net-reach]")
{
    ScriptedWorld world(scripted_config(4U));
    REQUIRE((world.host->ready() && world.allocate(0U) && world.permit(0U)));
    const u32 slot = world.relay_slot(0U);
    world.from_peer(slot, 1281U);
    world.from_peer(slot, 4U);
    world.turn();
    CHECK(world.host->counters().truncated == 1U);
    CHECK(world.poller->read_truncated == 1U);
    CHECK((world.clients[0]->data_count == 1U && world.clients[0]->last_size == 4U));
    world.poller->sockets[slot].fail_receive = true;
    world.from_peer(slot, 5U);
    world.turn();
    CHECK(world.host->counters().receive_errors == 1U);
    CHECK(world.clients[0]->data_count == 1U);
    world.turn(); // level-triggered: still readable
    CHECK((world.clients[0]->data_count == 2U && world.clients[0]->last_size == 5U));
    CHECK(world.host->counters().received == world.poller->read);
}

TEST_CASE("TURN server host on an injected poller: an Allocate with no relayed slot free meets 508 without a draw",
          "[net][turn-host][net-reach]")
{
    ScriptedWorld world(scripted_config(1U));
    REQUIRE((world.host->ready() && world.allocate(0U)));
    const u64 attempts = world.poller->relay_attempts;
    CHECK(!world.allocate(1U));
    CHECK(world.clients[1]->client.error().code == 508U);
    CHECK(world.host->counters().relays_refused == 1U);
    CHECK(world.poller->relay_attempts == attempts);
}

TEST_CASE("TURN server host on an injected poller: a port taken or kept is drawn again, and any other refusal ends "
          "the draws",
          "[net][turn-host][net-reach]")
{
    TurnHostConfig config = scripted_config(4U);
    config.port_draws = 3U;
    ScriptedWorld world(config);
    REQUIRE(world.host->ready());
    u64 attempts = world.poller->relay_attempts;
    world.poller->refusals.push_back(SocketError::AddressInUse);
    world.poller->refusals.push_back(SocketError::Permission);
    REQUIRE(world.allocate(0U));
    CHECK(world.poller->relay_attempts - attempts == 3U);
    CHECK(world.host->counters().port_taken == 2U);
    attempts = world.poller->relay_attempts;
    world.poller->refusals.push_back(SocketError::Resources);
    CHECK(!world.allocate(1U));
    CHECK(world.clients[1]->client.error().code == 508U);
    CHECK(world.poller->relay_attempts - attempts == 1U);
    CHECK(world.host->relays_open() == 1U);
    REQUIRE(world.clients[1]->client.hold_ns() > world.clock.now); // section 7.4's wait after a 508
    world.clock.now = world.clients[1]->client.hold_ns();
    attempts = world.poller->relay_attempts;
    for (int draw = 0; draw < 3; ++draw)
    {
        world.poller->refusals.push_back(SocketError::AddressInUse);
    }
    CHECK(!world.allocate(1U));
    CHECK(world.poller->relay_attempts - attempts == 3U); // port_draws, then 508
    CHECK(world.host->counters().port_taken == 5U);
    CHECK(world.host->counters().relays_refused == 2U);
    CHECK(world.poller->refusals.empty());
    CHECK(world.poller->faults == 0U);
}

TEST_CASE("TURN server host on an injected poller: EVEN-PORT's R bit binds N and N + 1, both or neither",
          "[net][turn-host][net-reach]")
{
    ScriptedWorld world(scripted_config(4U), true, TurnPorts::EvenPair);
    REQUIRE(world.host->ready());
    const u64 closed = world.poller->relays_closed; // the DF probe's
    u64 attempts = world.poller->relay_attempts;
    world.poller->refusals.push_back(SocketError::None);
    world.poller->refusals.push_back(SocketError::Resources); // N + 1
    CHECK(!world.allocate(0U));
    CHECK(world.poller->relay_attempts - attempts == 2U);
    CHECK(world.poller->relays_closed - closed == 1U);
    CHECK(world.host->relays_open() == 0U);
    attempts = world.poller->relay_attempts;
    world.poller->refusals.push_back(SocketError::None);
    world.poller->refusals.push_back(SocketError::AddressInUse); // N + 1 taken: both drawn again
    REQUIRE(world.allocate(1U));
    CHECK(world.poller->relay_attempts - attempts == 4U);
    const Endpoint relayed = world.clients[1]->client.relayed(AddressFamily::V4);
    CHECK(relayed.port % 2U == 0U);
    CHECK(world.poller->holds(Endpoint{kScriptedRelay, static_cast<u16>(relayed.port + 1U)}));
    CHECK(world.host->relays_open() == 2U);
    CHECK(world.host->counters().port_taken == 1U);
    CHECK(world.poller->faults == 0U);
}

TEST_CASE("TURN server host on an injected poller: a relayed socket that cannot switch DF serves without "
          "DONT-FRAGMENT, and a switch refused later drops only what asked DF",
          "[net][turn-host][net-reach]")
{
    {
        ScriptedWorld fixed(scripted_config(4U), false);
        REQUIRE(fixed.host->ready());
        CHECK(!fixed.host->switches_df());
        fixed.poller->switches = true; // a relayed socket that can allow fragmentation is still asked to
        REQUIRE(fixed.allocate(0U));
        CHECK(!fixed.clients[0]->client.dont_fragment()); // its 420 retried without (section 7.4)
        CHECK(!fixed.poller->sockets[fixed.relay_slot(0U)].dont_fragment);
    }
    ScriptedWorld world(scripted_config(4U));
    REQUIRE((world.host->ready() && world.allocate(0U) && world.permit(0U)));
    REQUIRE(world.clients[0]->client.dont_fragment());
    const u32 slot = world.relay_slot(0U);
    world.send(1U, true);
    world.turn();
    REQUIRE(world.to_peer.size() == 1U);
    CHECK(world.to_peer[0].dont_fragment);
    CHECK(world.host->counters().df_switches == 1U);
    world.poller->sockets[slot].switches = false;
    world.send(2U, false); // the allow refused: sent with DF still set
    world.turn();
    REQUIRE(world.to_peer.size() == 2U);
    CHECK(world.to_peer[1].dont_fragment);
    CHECK(world.poller->allow_refused == 1U);
    world.poller->sockets[slot].switches = true;
    world.send(3U, false);
    world.turn();
    REQUIRE(world.to_peer.size() == 3U);
    CHECK(!world.to_peer[2].dont_fragment);
    CHECK(world.host->counters().df_switches == 2U);
    world.poller->sockets[slot].switches = false;
    const u64 dropped = world.host->counters().send_dropped;
    world.send(4U, true); // never sent fragmentable
    world.turn();
    CHECK(world.to_peer.size() == 3U);
    CHECK(world.host->counters().send_dropped == dropped + 1U);
    CHECK(world.poller->df_refused == 1U);
    CHECK(world.poller->faults == 0U);
}

TEST_CASE("TURN server host on an injected poller: a listener the poller refuses leaves no socket open",
          "[net][turn-host][net-reach]")
{
    TurnHostConfig config = scripted_config(4U);
    config.listeners = ConstSpan<Endpoint>(kScriptedListeners, 2U);
    const std::unique_ptr<ScriptedPoller> scripted = std::make_unique<ScriptedPoller>(2U); // too large for a stack
    ScriptedPoller& poller = *scripted;
    poller.refusals.push_back(SocketError::None); // the DF probe
    poller.refusals.push_back(SocketError::None); // the first listener
    poller.refusals.push_back(SocketError::AddressUnavailable);
    CountingAllocator allocator;
    TestClock clock;
    {
        const TurnServerHost host(allocator, clock, config, poller);
        CHECK(!host.ready());
        CHECK(poller.open_count() == 0U);
    }
    CHECK(poller.faults == 0U);
    CHECK(poller.other_attempts == 2U);
    config.first_port = 80U; // out of bounds: nothing opened
    const TurnServerHost refused(allocator, clock, config, poller);
    CHECK(!refused.ready());
    CHECK(poller.other_attempts + poller.relay_attempts == 3U);
}

TEST_CASE("TURN server host on an injected poller: a coalescing socket's trains are split in place, each datagram "
          "relayed and one longer than its slot cut, and a host whose sockets refuse to coalesce reads the same",
          "[net][turn-host][net-reach]")
{
    for (const bool coalesces : {true, false})
    {
        CAPTURE(coalesces);
        TurnHostConfig config = scripted_config(4U);
        config.coalesce_receive = true;
        config.train_slots = 2U;
        ScriptedWorld world(config, true, TurnPorts::Any, coalesces);
        REQUIRE((world.host->ready() && world.allocate(0U) && world.permit(0U)));
        const u32 slot = world.relay_slot(0U);
        CHECK(world.poller->sockets[slot].features().coalesced_receive == coalesces);
        // Four alike and a shorter fifth make one train; one longer than a slot leads a second, ended by a shorter.
        for (const usize size : {42U, 42U, 42U, 42U, 22U, 1290U, 5U})
        {
            world.from_peer(slot, size);
        }
        world.turn();
        const ScriptedClient& client = *world.clients[0];
        REQUIRE(client.sizes.size() == 6U);
        const usize expected[6] = {42U, 42U, 42U, 42U, 22U, 5U};
        for (usize index = 0U; index < 6U; ++index)
        {
            CHECK(client.sizes[index] == expected[index]);
        }
        const TurnHostCounters& counters = world.host->counters();
        CHECK(counters.trains == (coalesces ? 2U : 0U));
        CHECK(counters.trains == world.poller->trains_read);
        CHECK(counters.truncated == 1U);
        CHECK(world.poller->read_truncated == 1U);
        CHECK(counters.received == world.poller->read);
        CHECK(world.poller->faults == 0U);
    }
}

namespace
{
const Endpoint kScriptedStrangers[3] = {{IpAddress::v4(198U, 51U, 100U, 20U), 1024U},
                                        {IpAddress::v4(198U, 51U, 100U, 21U), 1024U},
                                        {IpAddress::v4(198U, 51U, 100U, 22U), 1024U}};

// A scripted host with a TCP listener on the first UDP one's address, one message a connection a turn.
TurnHostConfig scripted_tcp_config(u32 connections)
{
    TurnHostConfig config = scripted_config(2U);
    config.tcp_listeners = ConstSpan<Endpoint>(kScriptedListeners, 1U);
    config.connections = connections;
    config.batch = 1U;
    config.batches_per_poll = 1U;
    config.stream_send_bytes = 2U * kTurnStreamAnswerBytes;
    return config;
}

// A Binding request with transaction ID byte `id`, which the server answers without credentials.
void binding_request(ScriptedStream& stream, u8 id)
{
    u8 request[20] = {0x00U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U};
    request[8] = id;
    REQUIRE(stream.deliver(ConstSpan<u8>(request, sizeof(request))) == sizeof(request));
}

// The transaction ID byte of the answer the stream's socket took `index`-th.
u8 answered(const ScriptedPoller& poller, usize index)
{
    const ScriptedMessage& message = poller.messages[index];
    return (message.size >= 20U) ? message.bytes[8] : u8{0U};
}
} // namespace

TEST_CASE("TURN server host on an injected poller over TCP: messages past a turn's budget wait for the next turns, a "
          "refused accept rests the listener, a refused write resets, and a FIN ends only a stream that all left",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const std::unique_ptr<ScriptedPoller> scripted = std::make_unique<ScriptedPoller>(1U); // too large for a stack
    ScriptedPoller& poller = *scripted;
    bool ends = false; // the section whose host's end is checked below

    SECTION("three requests read at once: one answered a turn, with nothing more to read")
    {
        TurnServerHost host(allocator, clock, scripted_tcp_config(1U), poller);
        REQUIRE(host.ready());
        poller.listeners[0].waiting.push_back(kScriptedStrangers[0]);
        static_cast<void>(host.poll());
        REQUIRE(host.connections_open() == 1U);
        binding_request(poller.streams[0], 1U);
        binding_request(poller.streams[0], 2U);
        binding_request(poller.streams[0], 3U);
        for (u8 turn = 1U; turn <= 4U; ++turn)
        {
            static_cast<void>(host.poll());
            const u8 answers = (turn < 3U) ? turn : u8{3U};
            CHECK(poller.streams[0].inbound_size == 0U); // all three read by the first turn
            CHECK(host.counters().stream_received == answers);
            REQUIRE(poller.messages.size() == answers);
            CHECK(answered(poller, answers - 1U) == answers);
        }
        CHECK(host.counters().stream_queued == 3U);
        CHECK(poller.writes_unblocked == 0U); // each answer written at its turn's end, no room asked for
        poller.releasing = true;
    }
    SECTION("a connection served twice in a turn, waiting and readable, hands on one message all the same")
    {
        TurnServerHost host(allocator, clock, scripted_tcp_config(1U), poller);
        REQUIRE(host.ready());
        poller.listeners[0].waiting.push_back(kScriptedStrangers[0]);
        static_cast<void>(host.poll());
        binding_request(poller.streams[0], 1U);
        binding_request(poller.streams[0], 2U);
        static_cast<void>(host.poll());
        binding_request(poller.streams[0], 3U); // readable while the second waits
        for (u8 turn = 2U; turn <= 3U; ++turn)
        {
            static_cast<void>(host.poll());
            CHECK(host.counters().stream_received == turn);
            REQUIRE(poller.messages.size() == turn);
            CHECK(answered(poller, turn - 1U) == turn);
        }
        poller.releasing = true;
    }
    SECTION("the client's end behind three requests: each answered in its turn, then a FIN")
    {
        // The end alone, or with the last bytes (StreamResult allows it): read at once, the connection reads no more
        // and closes with the last answer; alone, it is read once nothing waits.
        for (const bool with_bytes : {false, true})
        {
            const std::unique_ptr<ScriptedPoller> own = std::make_unique<ScriptedPoller>(1U);
            ScriptedPoller& ending = *own;
            {
                TurnServerHost host(allocator, clock, scripted_tcp_config(1U), ending);
                REQUIRE(host.ready());
                ending.listeners[0].waiting.push_back(kScriptedStrangers[0]);
                static_cast<void>(host.poll());
                binding_request(ending.streams[0], 1U);
                binding_request(ending.streams[0], 2U);
                binding_request(ending.streams[0], 3U);
                ending.streams[0].ended = true;
                ending.streams[0].ends_with_bytes = with_bytes;
                for (u8 turn = 1U; turn <= 3U; ++turn)
                {
                    static_cast<void>(host.poll());
                    CHECK(host.counters().stream_received == turn);
                    REQUIRE(ending.messages.size() == turn);
                    CHECK(answered(ending, turn - 1U) == turn);
                    CHECK(ending.streams[0].open == (!with_bytes || turn < 3U));
                    CHECK((!with_bytes || !ending.streams[0].open || ending.streams[0].interests == 0U));
                }
                static_cast<void>(host.poll());
                CHECK(!ending.streams[0].open);
                CHECK(ending.messages.size() == 3U);
                CHECK(host.counters().stream_closed == 1U);
            }
            CHECK(ending.fins[0] == 1U);
            CHECK(ending.resets[0] == 0U);
            CHECK(ending.misframed == 0U);
            CHECK(ending.unprompted_fins == 0U);
            CHECK(ending.faults == 0U);
        }
        poller.releasing = true;
    }
    SECTION("the client's end behind answers waiting for room: no report until room comes, then all and a FIN")
    {
        // A socket keeps reporting its peer's end, read or not, while it is asked to read: a connection that waits for
        // room asks for room alone, or every wait would wake the host at once with nothing it could do. The end behind
        // requests it has no room to read, or read with them (StreamResult allows it) while they wait.
        for (const bool with_bytes : {false, true})
        {
            const std::unique_ptr<ScriptedPoller> own = std::make_unique<ScriptedPoller>(1U);
            ScriptedPoller& ending = *own;
            TurnHostConfig config = scripted_tcp_config(1U);
            config.batch = 64U;
            config.batches_per_poll = 4U;
            TurnServerHost host(allocator, clock, config, ending);
            REQUIRE(host.ready());
            ending.listeners[0].waiting.push_back(kScriptedStrangers[0]);
            static_cast<void>(host.poll());
            ScriptedStream& stream = ending.streams[0];
            stream.room = 0U;
            constexpr u8 requests = 200U; // answers of 32 bytes or more: past one answer's room of the send bytes
            for (u8 id = 1U; id <= requests; ++id)
            {
                binding_request(stream, id);
            }
            stream.ended = true;
            stream.ends_with_bytes = with_bytes;
            static_cast<void>(host.poll());
            CHECK(stream.end_read == with_bytes);
            REQUIRE(stream.open);
            CHECK(stream.interests == kStreamWritable);
            for (usize turn = 0U; turn < 3U; ++turn)
            {
                CHECK(host.poll() > clock.now); // the host sleeps
                CHECK_FALSE(stream.reported());
                CHECK(ending.spinning() == 0U);
            }
            stream.room = kScriptedUnlimited;
            usize answers = 0U;
            for (usize turn = 0U; turn < 8U && stream.open; ++turn)
            {
                static_cast<void>(host.poll());
                CHECK(ending.spinning() == 0U);
                answers += ending.messages.size();
                ending.messages.clear();
            }
            CHECK(answers + ending.messages_lost == requests);
            CHECK_FALSE(stream.open);
            CHECK(ending.fins[0] == 1U);
            CHECK(ending.resets[0] == 0U);
            CHECK(ending.unprompted_fins == 0U);
            CHECK(ending.faults == 0U);
        }
        poller.releasing = true;
    }
    SECTION("after the client's end, stream_drain_ns to answer and write all: a FIN when room comes, a reset at the "
            "bound")
    {
        // Behind one request or 200 (read at once with the end; answers of 32 bytes or more, so those past an answer's
        // room of the send bytes wait for room), no room or part of an answer's, and a message the end cut: it is
        // dropped (no frame bound runs), and the bound counts from the end however little was written.
        struct Drain
        {
            u32 requests;
            usize room;
            bool comes; // room comes a nanosecond before the bound
        };
        for (const Drain drain : {Drain{1U, 0U, false}, Drain{1U, 12U, false}, Drain{200U, 0U, false},
                                  Drain{1U, 12U, true}, Drain{200U, 0U, true}})
        {
            const std::unique_ptr<ScriptedPoller> own = std::make_unique<ScriptedPoller>(1U);
            ScriptedPoller& ending = *own;
            TurnHostConfig config = scripted_tcp_config(1U);
            config.batch = 64U;
            config.batches_per_poll = 4U;
            config.stream_frame_ns = 1'000'000'000U;
            config.stream_drain_ns = 3'000'000'000U;
            {
                TurnServerHost host(allocator, clock, config, ending);
                REQUIRE(host.ready());
                ending.listeners[0].waiting.push_back(kScriptedStrangers[0]);
                static_cast<void>(host.poll());
                ScriptedStream& stream = ending.streams[0];
                stream.room = drain.room;
                for (u32 id = 1U; id <= drain.requests; ++id)
                {
                    binding_request(stream, static_cast<u8>(id));
                }
                const u8 cut[8] = {0x00U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U};
                REQUIRE(stream.deliver(ConstSpan<u8>(cut, sizeof(cut))) == sizeof(cut));
                stream.ended = true;
                stream.ends_with_bytes = true;
                const u64 end_ns = clock.now;
                static_cast<void>(host.poll());
                REQUIRE(stream.end_read);
                for (const u64 at : {end_ns, end_ns + config.stream_frame_ns, end_ns + config.stream_drain_ns - 1U})
                {
                    clock.now = at;
                    CHECK(host.poll() > clock.now);
                    CHECK(stream.open);
                    CHECK(stream.interests == kStreamWritable);
                    CHECK(ending.spinning() == 0U);
                }
                const u64 received = host.counters().stream_received;
                CHECK(((drain.requests == 1U) ? received == 1U : received < drain.requests));
                if (drain.comes)
                {
                    stream.room = kScriptedUnlimited;
                    usize answers = 0U;
                    for (usize turn = 0U; turn < 8U && stream.open; ++turn)
                    {
                        static_cast<void>(host.poll());
                        answers += ending.messages.size();
                        ending.messages.clear();
                    }
                    CHECK(answers + ending.messages_lost == drain.requests);
                    CHECK(ending.fins[0] == 1U);
                    CHECK(ending.resets[0] == 0U);
                    CHECK(host.counters().stream_timeouts == 0U);
                }
                else
                {
                    clock.now = end_ns + config.stream_drain_ns;
                    static_cast<void>(host.poll());
                    CHECK(ending.messages.empty());
                    CHECK(ending.fins[0] == 0U);
                    CHECK(ending.resets[0] == 1U);
                    CHECK(host.counters().stream_timeouts == 1U);
                }
                CHECK_FALSE(stream.open);
                CHECK(host.connections_open() == 0U);
                clock.now = end_ns;
            }
            CHECK(ending.misframed == 0U);
            CHECK(ending.unprompted_fins == 0U);
            CHECK(ending.faults == 0U);
        }
        poller.releasing = true;
    }
    SECTION("room that comes after the turn's reports drains the connection at the turn's end, with its FIN")
    {
        // A request and the end read while the socket was full: its answer is queued behind the first, the write
        // waits for room's report, and the turn's end writes both into room that came meanwhile, then the FIN.
        TurnServerHost host(allocator, clock, scripted_tcp_config(1U), poller);
        REQUIRE(host.ready());
        poller.listeners[0].waiting.push_back(kScriptedStrangers[0]);
        static_cast<void>(host.poll());
        ScriptedStream& stream = poller.streams[0];
        stream.room = 0U;
        binding_request(stream, 1U);
        static_cast<void>(host.poll());
        REQUIRE(stream.interests == (kStreamReadable | kStreamWritable));
        binding_request(stream, 2U);
        stream.ended = true;
        stream.ends_with_bytes = true;
        host.wait(clock.now + 1'000'000U); // the reports: readable alone
        stream.room = kScriptedUnlimited;
        static_cast<void>(host.poll());
        CHECK(stream.end_read);
        CHECK_FALSE(stream.open);
        CHECK(poller.messages.size() == 2U);
        CHECK(poller.fins[0] == 1U);
        CHECK(poller.resets[0] == 0U);
        poller.releasing = true;
    }
    SECTION("a refused accept rests the listener 100 ms, then it listens and accepts")
    {
        TurnServerHost host(allocator, clock, scripted_tcp_config(1U), poller);
        REQUIRE(host.ready());
        poller.listeners[0].errors.push_back(SocketError::Resources);
        poller.listeners[0].waiting.push_back(kScriptedStrangers[0]);
        const u64 refused_ns = clock.now;
        CHECK(host.poll() <= refused_ns + 100'000'000U); // a turn when it rests no longer
        CHECK(host.counters().accept_errors == 1U);
        CHECK(poller.listeners[0].interests == 0U);
        clock.now = refused_ns + 99'999'999U;
        static_cast<void>(host.poll());
        CHECK(poller.listeners[0].interests == 0U);
        CHECK(host.connections_open() == 0U);
        clock.now = refused_ns + 100'000'000U;
        static_cast<void>(host.poll());
        CHECK(poller.listeners[0].interests == kStreamReadable);
        static_cast<void>(host.poll());
        CHECK(host.counters().accepted == 1U);
        CHECK(host.counters().accept_errors == 1U);
        poller.releasing = true;
    }
    SECTION("a write refused for good resets the connection, and nothing touches it after")
    {
        TurnServerHost host(allocator, clock, scripted_tcp_config(1U), poller);
        REQUIRE(host.ready());
        poller.listeners[0].waiting.push_back(kScriptedStrangers[0]);
        static_cast<void>(host.poll());
        poller.streams[0].refuse_write = true;
        binding_request(poller.streams[0], 1U);
        static_cast<void>(host.poll());
        CHECK(poller.resets[0] == 1U);
        CHECK(poller.fins[0] == 0U);
        CHECK(host.counters().stream_closed == 1U);
        CHECK(host.connections_open() == 0U);
        poller.releasing = true;
    }
    SECTION("a FIN only once the socket took all: the client's end and the host's")
    {
        TurnServerHost host(allocator, clock, scripted_tcp_config(3U), poller);
        REQUIRE(host.ready());
        for (const Endpoint& stranger : kScriptedStrangers)
        {
            poller.listeners[0].waiting.push_back(stranger);
            static_cast<void>(host.poll()); // one connection a turn
        }
        REQUIRE(host.connections_open() == 3U);
        poller.streams[0].room = 12U; // part of an answer
        poller.streams[2].room = 12U;
        for (u8 slot = 0U; slot < 3U; ++slot)
        {
            binding_request(poller.streams[slot], static_cast<u8>(slot + 1U));
        }
        static_cast<void>(host.poll());
        CHECK(poller.messages.size() == 1U); // slot 1's whole; slots 0 and 2 hold 12 bytes of theirs
        CHECK(poller.streams[0].frame_size == 12U);
        CHECK(poller.streams[0].interests == (kStreamReadable | kStreamWritable));
        poller.streams[0].ended = true;
        poller.streams[1].ended = true;
        static_cast<void>(host.poll());
        CHECK(poller.streams[0].open); // its answer cut: never a FIN after part of a message, room asked for alone
        CHECK(poller.streams[0].interests == kStreamWritable);
        CHECK(poller.fins[0] == 0U);
        CHECK(poller.fins[1] == 1U);
        poller.listeners[0].waiting.push_back(kScriptedStrangers[1]);
        static_cast<void>(host.poll());
        REQUIRE(poller.streams[1].open); // slot 1 again
        binding_request(poller.streams[1], 4U);
        static_cast<void>(host.poll());
        CHECK(poller.streams[1].frame_size == 0U);
        poller.streams[0].room = kScriptedUnlimited; // the rest of slot 0's answer, then its FIN
        static_cast<void>(host.poll());
        CHECK(!poller.streams[0].open);
        CHECK(poller.fins[0] == 1U);
        CHECK(poller.resets[0] == 0U);
        poller.releasing = true;
        ends = true;
    }
    if (ends)
    {
        // The host went: slot 1 had all it held taken, slot 2 part.
        CHECK(poller.fins[1] == 2U);
        CHECK(poller.resets[2] == 1U);
        CHECK(poller.fins[2] == 0U);
    }
    CHECK(poller.misframed == 0U);
    CHECK(poller.unprompted_fins == 0U);
    CHECK(poller.faults == 0U);
}

TEST_CASE("TURN server host on an injected poller over TCP: a source is its address's prefix, an IPv4-mapped address "
          "the IPv4 address it carries, and a refused connection leaves its slot free",
          "[net][turn-host][net-reach]")
{
    CountingAllocator allocator;
    TestClock clock;
    const std::unique_ptr<ScriptedPoller> scripted = std::make_unique<ScriptedPoller>(1U);
    ScriptedPoller& poller = *scripted;
    const u8 net_a1[16] = {0x20U, 0x01U, 0x0DU, 0xB8U, 0U, 0U, 0U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U};
    const u8 net_a2[16] = {0x20U, 0x01U, 0x0DU, 0xB8U, 0U, 0U, 0U, 1U, 0xFFU, 0U, 0U, 0U, 0U, 0U, 0U, 2U};
    const u8 net_b1[16] = {0x20U, 0x01U, 0x0DU, 0xB8U, 0U, 0U, 0U, 2U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U};
    const Endpoint v6_a1{IpAddress::v6(net_a1), 1024U};
    const Endpoint v6_a2{IpAddress::v6(net_a2), 1024U}; // the same /64
    const Endpoint v6_b1{IpAddress::v6(net_b1), 1024U};
    const Endpoint other_port{kScriptedStrangers[0].address, 1025U};
    const Endpoint mapped{kScriptedStrangers[0].address.mapped(), 1026U};
    // Each connection waiting is offered at the next turn: whether it was taken.
    const auto offer = [&](TurnServerHost& host, const Endpoint& peer)
    {
        const u64 accepted = host.counters().accepted;
        poller.listeners[0].waiting.push_back(peer);
        static_cast<void>(host.poll());
        return host.counters().accepted == accepted + 1U;
    };

    SECTION("one a source: /32 and /64 by default")
    {
        TurnHostConfig config = scripted_tcp_config(3U);
        config.source_setups = 1U;
        TurnServerHost host(allocator, clock, config, poller);
        REQUIRE(host.ready());
        CHECK(offer(host, kScriptedStrangers[0])); // slot 0
        CHECK_FALSE(offer(host, other_port));      // into slot 1, reset at once
        CHECK(poller.resets[1] == 1U);
        CHECK_FALSE(poller.streams[1].open);
        CHECK_FALSE(offer(host, mapped));
        CHECK(poller.resets[1] == 2U);
        CHECK(offer(host, kScriptedStrangers[1])); // slot 1, free again
        CHECK(offer(host, v6_a1));                 // slot 2
        CHECK(host.connections_open() == 3U);
        // The first stranger's end frees its place and its slot.
        poller.streams[0].ended = true;
        static_cast<void>(host.poll());
        REQUIRE_FALSE(poller.streams[0].open);
        CHECK(poller.fins[0] == 1U);
        CHECK_FALSE(offer(host, v6_a2)); // its /64 holds one
        CHECK(poller.resets[0] == 1U);
        CHECK(offer(host, other_port)); // slot 0
        poller.streams[1].ended = true;
        static_cast<void>(host.poll());
        CHECK(offer(host, v6_b1)); // another /64, slot 1
        CHECK(host.counters().accepted == 5U);
        CHECK(host.counters().source_refused == 3U);
        CHECK(host.counters().stream_refused == 0U);
        CHECK(host.connections_open() == 3U);
        poller.releasing = true; // the host goes with its connections open
    }
    SECTION("configured prefixes: an IPv4 /24 is one source, IPv6 /128s are each their own")
    {
        TurnHostConfig config = scripted_tcp_config(3U);
        config.source_setups = 1U;
        config.source_ipv4_bits = 24U;
        config.source_ipv6_bits = 128U;
        TurnServerHost host(allocator, clock, config, poller);
        REQUIRE(host.ready());
        CHECK(offer(host, kScriptedStrangers[0]));
        CHECK_FALSE(offer(host, kScriptedStrangers[1])); // 198.51.100.0/24
        CHECK(offer(host, v6_a1));
        CHECK(offer(host, v6_a2));
        CHECK(host.counters().source_refused == 1U);
        CHECK(host.connections_open() == 3U);
        poller.releasing = true;
    }
    CHECK(poller.misframed == 0U);
    CHECK(poller.unprompted_fins == 0U);
    CHECK(poller.faults == 0U);
}

TEST_CASE("TURN server host on an injected poller over TCP: one past its source's cap when its allocation ends or its "
          "drain begins is reset if its socket has not taken its answer, and a drain under the cap counts",
          "[net][turn-host][net-reach]")
{
    TurnHostConfig config = scripted_tcp_config(3U);
    config.source_setups = 1U;
    ScriptedWorld world(config);
    REQUIRE(world.host->ready());
    ScriptedPoller& poller = *world.poller;
    world.clients[0]->stream = true;
    poller.listeners[0].waiting.push_back(kScriptedClients[0]);
    world.turn();
    REQUIRE(poller.streams[0].open);
    REQUIRE(world.allocate(0U));
    // Another connection from the client's address holds its source's place.
    poller.listeners[0].waiting.push_back(Endpoint{kScriptedClients[0].address, 1024U});
    world.turn();
    REQUIRE(poller.streams[1].open);
    REQUIRE(world.host->connections_open() == 2U);
    const auto release = [&](bool end)
    {
        poller.streams[0].room = 12U;
        world.clients[0]->client.release(world.clock.now);
        poller.streams[0].ended = end;
        poller.streams[0].ends_with_bytes = end;
        world.turn();
    };

    SECTION("its socket takes part of the delete's answer: a reset at the turn's end")
    {
        release(false);
        CHECK_FALSE(poller.streams[0].open);
        CHECK(poller.resets[0] == 1U);
        CHECK(poller.fins[0] == 0U);
        CHECK(world.host->counters().source_closed == 1U);
        CHECK(world.host->connections_open() == 1U);
    }
    SECTION("its client's end read with the delete, its answer taken in part: its drain finds the cap, a reset")
    {
        release(true);
        CHECK_FALSE(poller.streams[0].open);
        CHECK(poller.resets[0] == 1U);
        CHECK(poller.fins[0] == 0U);
        CHECK(world.host->counters().source_closed == 1U);
    }
    SECTION("its client's end with its allocation, a request's answer taken in part: the drain ends the allocation "
            "and finds the cap, a reset")
    {
        poller.streams[0].room = 12U;
        binding_request(poller.streams[0], 1U);
        poller.streams[0].ended = true;
        poller.streams[0].ends_with_bytes = true;
        world.turn();
        CHECK_FALSE(poller.streams[0].open);
        CHECK(poller.resets[0] == 1U);
        CHECK(world.host->relays_open() == 0U);
        CHECK(world.host->counters().source_closed == 1U);
    }
    SECTION("the same under the cap: it drains counted, the next connection refused, then its answer and a FIN")
    {
        poller.streams[1].ended = true; // the other connection's end: its place is free
        world.turn();
        REQUIRE_FALSE(poller.streams[1].open);
        release(true);
        CHECK(poller.streams[0].open);
        CHECK(poller.streams[0].interests == kStreamWritable);
        poller.listeners[0].waiting.push_back(Endpoint{kScriptedClients[0].address, 1025U});
        world.turn();
        CHECK(world.host->counters().source_refused == 1U);
        CHECK(poller.resets[1] == 1U);
        poller.streams[0].room = kScriptedUnlimited;
        world.turn();
        CHECK_FALSE(poller.streams[0].open);
        CHECK(poller.fins[0] == 1U);
        CHECK(poller.resets[0] == 0U);
        CHECK(world.clients[0]->client.state() == TurnClientState::Idle);
        CHECK(world.host->counters().source_closed == 0U);
        poller.listeners[0].waiting.push_back(Endpoint{kScriptedClients[0].address, 1026U});
        world.turn();
        CHECK(world.host->connections_open() == 1U); // its place free again
    }
    CHECK(poller.misframed == 0U);
    CHECK(poller.unprompted_fins == 0U);
    CHECK(poller.faults == 0U);
    poller.releasing = true;
}
