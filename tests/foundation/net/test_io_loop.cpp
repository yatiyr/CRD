// crd-net -- the transport's I/O loop (4.2a; docs/design/network-foundation.md#ingress): turns over a virtual socket
// and a test clock (the seams NET-SIM drives), every action reaching the handler or the wire, back-pressure and hard
// send errors, the per-turn receive bound, no allocation in a turn, run() and its stop, the host clock, and a real
// UDP socket on the loopback answered with Version Negotiation; a loop over a socket set (each datagram naming its
// socket, answers leaving by it, no socket starved, run() waking on any, real sockets included) and the send queue
// handing each socket its own datagrams in order, a busy one holding back no other.

#include "ingress_fixture.hpp"
#include "loop_fixture.hpp"
#include "quic_connection_fixture.hpp"

#include <crd/net/io_loop.hpp>
#include <crd/net/quic_client.hpp>
#include <crd/net/quic_server.hpp>
#include <crd/net/turn.hpp>
#include <crd/net/udp.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstring>
#include <memory>
#include <thread>

namespace
{
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::crypto::CryptoError;
using crd::crypto::QuicTokenKeys;
using namespace crd::net;
using namespace crd::net::testing;

constexpr u8 kKey[crd::crypto::kPrfKeyBytes] = {7, 6, 5, 4, 3, 2, 1, 0, 8, 9, 10, 11, 12, 13, 14, 15};
constexpr u8 kTokenKey[crd::crypto::kQuicTokenKeyBytes] = {
    0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
    0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F};
constexpr u64 kMs = 1000000U;
constexpr u64 kSecond = 1000000000U;
constexpr u8 kDcid[8] = {0x83, 0x94, 0xC8, 0xF0, 0x3E, 0x51, 0x57, 0x08};
constexpr u8 kScid[4] = {0xC1, 0xC2, 0xC3, 0xC4};

ConstSpan<u8> view_of(const u8* bytes, usize size)
{
    return ConstSpan<u8>(bytes, size);
}

class RecordingHandler final : public IngressHandler
{
public:
    explicit RecordingHandler(ConnectionIdTable& table) : m_table(table) {}

    void on_route(const IngressDecision& decision, const ReceivedDatagram& datagram, u64) noexcept override
    {
        if (routes < kKept)
        {
            route_bytes[routes] = datagram.storage.first(datagram.size);
            route_ecn[routes] = datagram.ecn;
        }
        ++routes;
        last_connection = decision.connection;
        last_size = datagram.size;
        last_socket = datagram.socket;
        per_socket[datagram.socket % 2U] += 1U;
    }

    void on_admit(const IngressDecision& decision, const ReceivedDatagram& datagram, u64) noexcept override
    {
        ++admits;
        last_peer = datagram.peer;
        (void)m_table.insert(decision.header.dcid, static_cast<u32>(100U + admits));
    }

    void on_early(const IngressDecision& decision, const ReceivedDatagram& datagram, u64) noexcept override
    {
        ++earlies;
        last_connection = decision.connection;
        last_size = datagram.size;
    }

    [[nodiscard]] bool on_unrouted(const IngressDecision& decision, const ReceivedDatagram& datagram,
                                   u64 now_ns) noexcept override
    {
        if (unrouted < kKept)
        {
            unrouted_ns[unrouted] = now_ns;
        }
        ++unrouted;
        last_socket = datagram.socket;
        per_socket[datagram.socket % 2U] += 1U;
        last_answered = decision.action == IngressAction::StatelessReset;
        return claim_unrouted;
    }

    void on_too_big(const ReceivedDatagram& report, u64) noexcept override
    {
        ++too_big;
        last_peer = report.peer;
        last_size = report.size;
        last_limit = report.too_big;
    }

    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept override
    {
        ++timer_calls;
        polled.fetch_add(1U, std::memory_order_release);
        if (stop_after != 0U && timer_calls >= stop_after && stop != nullptr)
        {
            stop->store(true, std::memory_order_release);
        }
        return (next_timer == kNeverNs) ? kNeverNs : now_ns + next_timer;
    }

    [[nodiscard]] bool greases_quic_bit() const noexcept override { return greases; }

    static constexpr usize kKept = 64U;
    ConstSpan<u8> route_bytes[kKept]; // each routed datagram's bytes where the loop held them, for the first kKept
    Ecn route_ecn[kKept] = {};
    usize routes = 0U;
    usize admits = 0U;
    usize earlies = 0U;
    usize unrouted = 0U;
    u64 unrouted_ns[kKept] = {}; // the time each of the first kKept unrouted datagrams was handed on at
    usize too_big = 0U;
    u32 last_limit = 0U;
    bool claim_unrouted = false; // on_unrouted takes every short header for no connection
    bool last_answered = false;  // the last one on_unrouted saw was to be answered with a reset
    usize timer_calls = 0U;
    u32 last_connection = kNoConnection;
    usize last_size = 0U;
    u32 last_socket = ~u32{0};
    usize per_socket[2] = {}; // routed and unrouted datagrams by the socket they arrived on
    Endpoint last_peer;
    u64 next_timer = kNeverNs;
    usize stop_after = 0U;
    std::atomic<bool>* stop = nullptr;
    std::atomic<usize> polled{0U}; // turns, read from another thread
    bool greases = false;

private:
    ConnectionIdTable& m_table;
};

// A reachability layer's relayed sockets: kFirstRelayedSocket stands over socket 0 toward `server`, its channel
// 0x4000 bound unless `indicate` (then the relay sends a Send indication of its own) or `refuse`.
class TestPathRelay final : public PathRelay
{
public:
    [[nodiscard]] bool relayed_route(u32 socket, RelayRoute& out) const noexcept override
    {
        if (socket != kFirstRelayedSocket || !stands)
        {
            return false;
        }
        out = RelayRoute{0U, server};
        return true;
    }

    [[nodiscard]] RelayWrap wrap(u32 socket, const Endpoint& peer, Span<u8> datagram, Ecn, u64, RelayHint&,
                                 RelayRoute& out) noexcept override
    {
        ++wraps;
        last_peer = peer;
        if (refuse || !relayed_route(socket, out))
        {
            return RelayWrap::Dropped;
        }
        if (indicate)
        {
            return RelayWrap::Sent;
        }
        REQUIRE(turn_wrap_channel_data(0x4000U, datagram));
        return RelayWrap::Wrapped;
    }

    Endpoint server{IpAddress::v4(192, 0, 2, 20), 3478U};
    Endpoint last_peer;
    usize wraps = 0U;
    bool stands = true;
    bool indicate = false;
    bool refuse = false;
};

// What a multiplexed socket hands on: each STUN datagram's first byte, size and socket.
class RecordingMultiplex final : public MultiplexHandler
{
public:
    // As a TURN server's relay would: the bytes from `relay_skip` on of each datagram it takes, a peer's QUIC from
    // `relay_peer` on relayed socket `relay_socket` (none while relay_skip is 0), or `relay_bytes` when set.
    void relay_out(const ReceivedDatagram& datagram, RelayedDatagram& relayed) const
    {
        if (relay_skip == 0U || datagram.size <= relay_skip)
        {
            return;
        }
        relayed.bytes =
            relay_bytes.empty() ? datagram.storage.subspan(relay_skip, datagram.size - relay_skip) : relay_bytes;
        relayed.peer = relay_peer;
        relayed.socket = relay_socket;
        relayed.ecn = Ecn::Ect0;
    }

    [[nodiscard]] PathRelay* path_relay() noexcept override { return relay; }

    void on_stun(const ReceivedDatagram& datagram, u64, RelayedDatagram& relayed) noexcept override
    {
        relay_out(datagram, relayed);
        channels = (stun_names != ~0U) ? stun_names : channels;
        if (stuns < kKept)
        {
            first[stuns] = datagram.storage[0];
            size[stuns] = datagram.size;
            socket[stuns] = datagram.socket;
        }
        ++stuns;
    }

    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept override
    {
        ++timer_calls;
        return (next_timer == kNeverNs) ? kNeverNs : now_ns + next_timer;
    }

    // Channel data on a socket of `channels`: an even first byte is taken, an odd one left to QUIC.
    [[nodiscard]] bool on_channel(const ReceivedDatagram& datagram, u64, RelayedDatagram& relayed) noexcept override
    {
        relay_out(datagram, relayed);
        ++channel_calls;
        channel_socket = datagram.socket;
        channels = (channel_names != ~0U) ? channel_names : channels;
        return (datagram.storage[0] & 1U) == 0U;
    }
    [[nodiscard]] u32 channel_sockets() const noexcept override { return channels; }
    [[nodiscard]] bool turn_server(const Endpoint& peer) const noexcept override { return peer == server; }

    [[nodiscard]] u32 wait_handles(Span<u64> out) noexcept override
    {
        out[0] = handle;
        out[1] = other;
        return 2U;
    }
    void on_wake(u32 bits) noexcept override
    {
        ++wakes;
        woken = bits;
    }
    void on_slot(u32 slot, SlotTurn turn, u64) noexcept override
    {
        if (turns < kKept)
        {
            turn_socket[turns] = slot;
            turn_kind[turns] = turn;
        }
        ++turns;
    }

    static constexpr usize kKept = 16U;
    u32 turn_socket[kKept] = {};
    SlotTurn turn_kind[kKept] = {};
    usize turns = 0U;
    u8 first[kKept] = {};
    usize size[kKept] = {};
    u32 socket[kKept] = {};
    usize stuns = 0U;
    usize timer_calls = 0U;
    u64 next_timer = kNeverNs;
    u64 handle = kNoWaitHandle; // sources of its own the loop's wait waits on (the host address watch's)
    u64 other = kNoWaitHandle;  // (and its TURN connections')
    usize wakes = 0U;
    u32 woken = 0U; // the last wake's sources
    u32 channels = 0U;       // the sockets it names as relaying
    u32 stun_names = ~0U;    // what a STUN datagram has it name then (~0U: no change)
    u32 channel_names = ~0U; // and channel data
    usize channel_calls = 0U;
    u32 channel_socket = ~0U;
    usize relay_skip = 0U;
    Endpoint relay_peer;
    u32 relay_socket = kFirstRelayedSocket;
    ConstSpan<u8> relay_bytes;
    TestPathRelay* relay = nullptr;
    Endpoint server; // its TURN server
};

// A loop over `socket`, or over `socket` and `second` with `sockets` 2.
struct Rig
{
    explicit Rig(const IoLoopConfig& config = IoLoopConfig{}, const HandshakeRules& rules = HandshakeRules{},
                 const crd::crypto::QuicResetKey* reset = nullptr, usize sockets = 1U,
                 MultiplexHandler* multiplex = nullptr, bool second_open = true)
        : routes(allocator, 64U, ConstSpan<u8>(kKey)), buckets(allocator, rules, ConstSpan<u8>(kKey)),
          ingress(IngressConfig{}, routes, buckets, &tokens, nullptr, reset), handler(routes),
          loop(allocator, set(sockets, second_open), clock, ingress, handler, config, multiplex)
    {
        REQUIRE(tokens.init(ConstSpan<u8>(kTokenKey), {}) == CryptoError::None);
        REQUIRE(loop.ready());
    }

    CountingAllocator allocator;
    ConnectionIdTable routes;
    HandshakeBuckets buckets;
    QuicTokenKeys tokens;
    Ingress ingress;
    VirtualSocket socket;
    VirtualSocket second;
    TestClock clock;
    RecordingHandler handler;
    IoLoop loop;

private:
    // `second_open` false: the second socket is a free slot when the loop is made.
    SocketSet set(usize count, bool second_open)
    {
        second.open = second_open;
        DatagramSocket* const sockets[] = {&socket, &second};
        return SocketSet(ConstSpan<DatagramSocket*>(sockets, count));
    }
};

Datagram unsupported_version()
{
    Datagram datagram = initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U));
    crd::containers::wire_store<u32>(Span<u8>(datagram.bytes), 1U, 0x1A2A3A4AU);
    return datagram;
}

const Endpoint kClient{IpAddress::v4(192, 0, 2, 9), 40000U};

TEST_CASE("A turn hands routed and admitted datagrams on and answers what S1 to S3 answer", "[net][io-loop]")
{
    HandshakeRules rules;
    rules.always_retry = false;
    Rig rig(IoLoopConfig{}, rules);
    rig.handler.next_timer = 5000U;
    const Datagram first = initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U));
    rig.socket.deliver(first, kClient);
    rig.socket.deliver(unsupported_version(), kClient);
    rig.socket.deliver(first, kClient); // routed now: the handler routed the client's ID
    const usize calls = rig.allocator.calls();

    CHECK(rig.loop.poll() == rig.clock.now + 5000U);
    CHECK(rig.allocator.calls() == calls);
    CHECK(rig.handler.admits == 1U);
    CHECK(rig.handler.last_peer == kClient);
    CHECK(rig.handler.routes == 1U);
    CHECK(rig.handler.last_connection == 101U);
    CHECK(rig.handler.last_size == kQuicMinInitialDatagram);
    REQUIRE(rig.socket.sent_count == 1U);
    CHECK(rig.socket.sent[0].peer == kClient);
    QuicHeader read;
    REQUIRE(parse_quic_header(rig.socket.sent[0].datagram.view(), 16U, read) == QuicHeaderError::None);
    CHECK(read.type == QuicPacketType::VersionNegotiation);
    CHECK(rig.loop.counters().received == 3U);
    CHECK(rig.loop.counters().answers_sent == 1U);
    CHECK(rig.loop.counters().polls == 1U);

    // A datagram longer than its slot is dropped, never read short.
    Datagram huge = initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U), {}, kDatagramBytes);
    IoLoopConfig small;
    small.slot_bytes = 1300U;
    Rig narrow(small);
    narrow.socket.deliver(huge, kClient);
    (void)narrow.loop.poll();
    CHECK(narrow.ingress.counters().drops[static_cast<usize>(DropReason::Truncated)] == 1U);
    CHECK(narrow.handler.admits == 0U);
}

TEST_CASE("A Packet Too Big report goes to the handler and past every admission stage", "[net][io-loop][net-path]")
{
    Rig rig;
    // The quote of a datagram sent to the client: a short header whose ID routes nowhere, which S2 would drop.
    Datagram quote = initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U));
    quote.bytes[0] = 0x40U;
    quote.size = 48U;
    rig.socket.deliver(quote, kClient, Ecn::NotEct, 1280U);
    rig.socket.deliver(initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U)), kClient); // a datagram after it
    (void)rig.loop.poll();
    CHECK(rig.handler.too_big == 1U);
    CHECK(rig.handler.last_limit == 1280U);
    CHECK(rig.handler.last_size == 48U);
    CHECK(rig.handler.unrouted == 0U);
    CHECK(rig.handler.routes + rig.handler.admits + rig.socket.sent_count == 1U); // the Initial alone was admitted
    CHECK(rig.loop.counters().received == 2U);
    CHECK(rig.loop.counters().too_big == 1U);
    CHECK(rig.ingress.counters().drops[static_cast<usize>(DropReason::UnknownConnection)] == 0U);
}

TEST_CASE("A turn sends a Retry the client can verify, and a hard send error drops only that answer",
          "[net][io-loop]")
{
    HandshakeRules rules;
    rules.always_retry = true;
    Rig rig(IoLoopConfig{}, rules);
    rig.socket.refuse_next = true;
    rig.socket.deliver(initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U)), kClient);
    rig.socket.deliver(initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U)), kClient);
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().answers_dropped == 1U);
    REQUIRE(rig.socket.sent_count == 1U);
    CHECK(rig.loop.queued_answers() == 0U);
    CHECK(crd::crypto::quic_retry_verify(crd::crypto::QuicVersion::V1, view_of(kDcid, 8U),
                                         rig.socket.sent[0].datagram.view()) == CryptoError::None);
}

TEST_CASE("Answers the host cannot take yet wait in the queue, and a full queue drops new ones", "[net][io-loop]")
{
    IoLoopConfig config;
    config.queued_answers = 4U;
    Rig rig(config);
    rig.socket.busy_after = 0U;
    for (usize index = 0U; index < 6U; ++index)
    {
        rig.socket.deliver(unsupported_version(), kClient);
    }
    (void)rig.loop.poll();
    CHECK(rig.loop.queued_answers() == 4U);
    CHECK(rig.loop.counters().answers_dropped == 2U);
    CHECK(rig.socket.sent_count == 0U);

    // The host takes two; two new answers then wrap to the ring's start while it is busy; then it takes everything.
    rig.socket.busy_after = 2U;
    rig.clock.now += kSecond;
    (void)rig.loop.poll();
    CHECK(rig.socket.sent_count == 2U);
    CHECK(rig.loop.queued_answers() == 2U);
    rig.socket.deliver(unsupported_version(), kClient);
    rig.socket.deliver(unsupported_version(), kClient);
    (void)rig.loop.poll();
    CHECK(rig.loop.queued_answers() == 4U);
    CHECK(rig.socket.sent_count == 2U);
    rig.socket.busy_after = ~usize{0};
    (void)rig.loop.poll();
    CHECK(rig.socket.sent_count == 6U);
    CHECK(rig.loop.queued_answers() == 0U);
    CHECK(rig.loop.counters().answers_sent == 6U);
}

TEST_CASE("A stalled socket's answers fill only its part of the queue: the other socket's still leave",
          "[net][io-loop][net-path]")
{
    IoLoopConfig config;
    config.queued_answers = 8U; // a share of 2 for each of two sockets
    Rig rig(config, HandshakeRules{}, nullptr, 2U);
    rig.socket.busy_after = 0U;
    for (usize index = 0U; index < 8U; ++index)
    {
        rig.socket.deliver(unsupported_version(), kClient);
    }
    rig.second.deliver(unsupported_version(), kClient);
    rig.second.deliver(unsupported_version(), kClient);
    (void)rig.loop.poll();
    CHECK(rig.loop.queued_answers() == 6U); // the first socket's, all but the second's share
    CHECK(rig.loop.counters().answers_dropped == 2U);
    CHECK(rig.second.sent_count == 2U);
    CHECK(rig.socket.sent_count == 0U);

    // Still stalled: the second socket keeps its share turn after turn.
    for (usize turn = 0U; turn < 3U; ++turn)
    {
        rig.socket.deliver(unsupported_version(), kClient);
        rig.second.deliver(unsupported_version(), kClient);
        (void)rig.loop.poll();
    }
    CHECK(rig.second.sent_count == 5U);
    CHECK(rig.loop.counters().answers_dropped == 5U);
    rig.socket.busy_after = ~usize{0};
    (void)rig.loop.poll();
    CHECK(rig.socket.sent_count == 6U);
    CHECK(rig.loop.queued_answers() == 0U);
}

TEST_CASE("A turn reads at most batches_per_poll batches, so timers run under a flood", "[net][io-loop]")
{
    IoLoopConfig config;
    config.batch = 8U;
    config.batches_per_poll = 4U;
    Rig rig(config);
    const u8 unknown[16] = {1};
    for (usize index = 0U; index < 100U; ++index)
    {
        rig.socket.deliver(short_packet(view_of(unknown, 16U)), kClient);
    }
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().received == 32U);
    CHECK(rig.handler.timer_calls == 1U);
    (void)rig.loop.poll();
    (void)rig.loop.poll();
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().received == 100U);
    CHECK(rig.ingress.counters().drops[static_cast<usize>(DropReason::UnknownConnection)] == 100U);

    rig.socket.fail_receive = true;
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().receive_errors == 1U);
}

TEST_CASE("Each receive's datagrams are handed on at a time read after it, never older than their arrival",
          "[net][io-loop][receive-timestamps]")
{
    // 20 datagrams arriving during the turn: the socket's three receives take 8, 8 and 4, each batch's last arriving
    // 1 us after the receive before it returned. A time read once before the receives would hand every one on 1 to 3
    // us before it arrived (S73: a connection's receive times and its section 7.3 bound rest on it).
    IoLoopConfig config;
    config.batch = 8U;
    config.batches_per_poll = 4U;
    Rig rig(config);
    rig.socket.arrivals = &rig.clock;
    rig.socket.arrival_step_ns = 1000U;
    const u8 unknown[16] = {1};
    for (usize index = 0U; index < 20U; ++index)
    {
        rig.socket.deliver(short_packet(view_of(unknown, 16U)), kClient);
    }
    const u64 start = rig.clock.now;
    (void)rig.loop.poll();
    REQUIRE(rig.handler.unrouted == 20U);
    CHECK(rig.socket.receives == 3U);
    for (usize index = 0U; index < 20U; ++index)
    {
        CHECK(rig.handler.unrouted_ns[index] == start + (((index / 8U) + 1U) * 1000U));
    }
}

TEST_CASE("A coalescing socket's turn is bounded in datagrams, so a peer that does not segment fills it as plain "
          "slots would",
          "[net][io-loop]")
{
    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 64U, ConstSpan<u8>(kKey));
    HandshakeBuckets buckets(allocator, HandshakeRules{}, ConstSpan<u8>(kKey));
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    TestClock clock;
    RecordingHandler handler(routes);
    VirtualSocket coalescing;
    coalescing.offers.coalesced_receive = true;
    DatagramSocket* const sockets[] = {&coalescing};
    IoLoopConfig config;
    config.batch = 8U;
    config.batches_per_poll = 4U;
    config.train_slots = 2U;
    IoLoop loop(allocator, SocketSet(ConstSpan<DatagramSocket*>(sockets)), clock, ingress, handler, config);
    REQUIRE(loop.ready());
    const u8 routed[16] = {0x2A, 0x2B, 0x2C};
    REQUIRE(routes.insert(view_of(routed, 16U), 7U) == RouteError::None);

    // One datagram a slot, two a receive: sixteen receives make the turn's 32, not batches_per_poll's eight.
    for (usize index = 0U; index < 70U; ++index)
    {
        coalescing.deliver(short_packet(view_of(routed, 16U), 1200U), kClient);
    }
    const usize calls = allocator.calls();
    (void)loop.poll();
    CHECK(allocator.calls() == calls);
    CHECK(loop.counters().received == 32U);
    CHECK(handler.routes == 32U);
    CHECK(handler.timer_calls == 1U);
    (void)loop.poll();
    CHECK(loop.counters().received == 64U);
    (void)loop.poll(); // a receive short of its slots ends the turn: the socket holds no more
    CHECK(loop.counters().received == 70U);
    CHECK(coalescing.pending() == 0U);
    CHECK(handler.timer_calls == 3U);

    // A train counts each of its datagrams: six in the first receive's slot, one beside it, then two a receive until
    // the bound, which the receive reaching it passes by one.
    static u8 train[6U * 1200U];
    for (usize index = 0U; index < 6U; ++index)
    {
        const Datagram packet = short_packet(view_of(routed, 16U), 1200U);
        std::memcpy(train + (1200U * index), packet.bytes, packet.size);
    }
    coalescing.deliver_train(ConstSpan<u8>(train), 1200U, kClient);
    for (usize index = 0U; index < 40U; ++index)
    {
        coalescing.deliver(short_packet(view_of(routed, 16U), 1200U), kClient);
    }
    (void)loop.poll();
    CHECK(loop.counters().trains == 1U);
    CHECK(loop.counters().received == 70U + 33U);
    CHECK(coalescing.pending() == 40U - 27U);
}

TEST_CASE("A Retry token that does not validate is answered with an INVALID_TOKEN close", "[net][io-loop]")
{
    Rig rig;
    u8 forged[40];
    std::memset(forged, 0x5C, sizeof(forged));
    forged[0] = static_cast<u8>(crd::crypto::QuicTokenKind::Retry);
    rig.socket.deliver(initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U), view_of(forged, sizeof(forged))), kClient);
    (void)rig.loop.poll();
    REQUIRE(rig.socket.sent_count == 1U);
    CHECK(rig.socket.sent[0].peer == kClient);
    CHECK(rig.ingress.counters().token_closes == 1U);
    CHECK(rig.handler.admits == 0U);
    QuicHeader read;
    REQUIRE(parse_quic_header(rig.socket.sent[0].datagram.view(), 16U, read) == QuicHeaderError::None);
    CHECK(read.type == QuicPacketType::Initial);
    CHECK(same(read.dcid, view_of(kScid, 4U)));
    CHECK(rig.socket.sent[0].datagram.size < kQuicMinInitialDatagram);
}

TEST_CASE("A short header for no connection is answered with a stateless reset when the server holds a key",
          "[net][io-loop]")
{
    constexpr u8 secret[crd::crypto::kQuicResetKeyBytes] = {0x5E};
    crd::crypto::QuicResetKey key;
    REQUIRE(key.init(ConstSpan<u8>(secret)) == CryptoError::None);
    Rig rig(IoLoopConfig{}, HandshakeRules{}, &key);
    const u8 unknown[16] = {2};
    u8 token[crd::crypto::kQuicResetTokenBytes];
    REQUIRE(key.token(view_of(unknown, 16U), Span<u8>(token)) == CryptoError::None);
    for (usize index = 0U; index < 10U; ++index)
    {
        rig.socket.deliver(short_packet(view_of(unknown, 16U)), kClient);
    }
    (void)rig.loop.poll();
    REQUIRE(rig.socket.sent_count == 10U);
    CHECK(rig.loop.counters().answers_sent == 10U);
    CHECK(rig.ingress.counters().resets == 10U);
    CHECK(rig.ingress.counters().drops[static_cast<usize>(DropReason::UnknownConnection)] == 0U);
    for (usize index = 0U; index < rig.socket.sent_count; ++index)
    {
        const Datagram& reset = rig.socket.sent[index].datagram;
        CHECK(rig.socket.sent[index].peer == kClient);
        CHECK(reset.size < 64U);
        CHECK(reset.size >= kQuicMinResetBytes);
        CHECK(std::memcmp(reset.bytes + reset.size - sizeof(token), token, sizeof(token)) == 0);
    }
}

TEST_CASE("0-RTT for no connection goes to the handler unanswered, and a short header it claims is not answered",
          "[net][io-loop]")
{
    constexpr u8 secret[crd::crypto::kQuicResetKeyBytes] = {0x5E};
    crd::crypto::QuicResetKey key;
    REQUIRE(key.init(ConstSpan<u8>(secret)) == CryptoError::None);
    Rig rig(IoLoopConfig{}, HandshakeRules{}, &key);
    const u8 unknown[16] = {3};
    rig.socket.deliver(long_packet(kV1, QuicPacketType::ZeroRtt, view_of(unknown, 16U), {}, {}, 90U), kClient);
    rig.socket.deliver(long_packet(kV2, QuicPacketType::ZeroRtt, view_of(unknown, 8U), {}, {}, 70U), kClient);
    rig.socket.deliver(long_packet(kV1, QuicPacketType::ZeroRtt, view_of(unknown, 7U), {}, {}, 70U), kClient);
    (void)rig.loop.poll();
    CHECK(rig.handler.earlies == 2U);
    CHECK(rig.handler.last_size == 70U);
    CHECK(rig.handler.last_connection == kNoConnection);
    CHECK(rig.ingress.counters().early == 2U);
    CHECK(rig.ingress.counters().drops[static_cast<usize>(DropReason::EarlyPacket)] == 1U);
    CHECK(rig.socket.sent_count == 0U);

    // A short header for no connection is offered to the handler first: claimed, it is not answered.
    rig.handler.claim_unrouted = true;
    rig.socket.deliver(short_packet(view_of(unknown, 16U)), kClient);
    (void)rig.loop.poll();
    CHECK(rig.handler.unrouted == 1U);
    CHECK(rig.handler.last_answered);
    CHECK(rig.socket.sent_count == 0U);
    rig.handler.claim_unrouted = false;
    rig.socket.deliver(short_packet(view_of(unknown, 16U)), kClient);
    (void)rig.loop.poll();
    CHECK(rig.handler.unrouted == 2U);
    CHECK(rig.socket.sent_count == 1U);
    // One too short to be a packet is offered too (a stateless reset may be 21 bytes), and never answered.
    rig.socket.deliver(short_packet(view_of(unknown, 16U), 1U + 16U + 19U), kClient);
    (void)rig.loop.poll();
    CHECK(rig.handler.unrouted == 3U);
    CHECK(rig.socket.sent_count == 1U);
    CHECK(rig.ingress.counters().drops[static_cast<usize>(DropReason::TooShortToProtect)] == 1U);
    // One the ingress would not answer (a server without a reset key) is offered too.
    Rig keyless;
    keyless.socket.deliver(short_packet(view_of(unknown, 16U)), kClient);
    (void)keyless.loop.poll();
    CHECK(keyless.handler.unrouted == 1U);
    CHECK_FALSE(keyless.handler.last_answered);
    CHECK(keyless.socket.sent_count == 0U);
}

TEST_CASE("run() turns until stopped and waits between turns", "[net][io-loop]")
{
    Rig rig;
    std::atomic<bool> stop{false};
    rig.handler.stop = &stop;
    rig.handler.stop_after = 3U;
    rig.handler.next_timer = 1000U;
    rig.loop.run(stop);
    CHECK(rig.handler.timer_calls == 3U);
    CHECK(rig.socket.waits == 2U); // none after the turn that stopped it
}

TEST_CASE("A coalescing socket's train reaches the handler a datagram at a time, in place, beside a plain socket's",
          "[net][io-loop][net-path]")
{
    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 64U, ConstSpan<u8>(kKey));
    HandshakeBuckets buckets(allocator, HandshakeRules{}, ConstSpan<u8>(kKey));
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    TestClock clock;
    RecordingHandler handler(routes);
    VirtualSocket coalescing;
    coalescing.offers.coalesced_receive = true;
    VirtualSocket plain;
    DatagramSocket* const sockets[] = {&coalescing, &plain};
    IoLoopConfig config;
    config.slot_bytes = 1300U;
    config.train_slots = 2U;
    IoLoop loop(allocator, SocketSet(ConstSpan<DatagramSocket*>(sockets)), clock, ingress, handler, config);
    REQUIRE(loop.ready());
    const u8 routed[16] = {0x2A, 0x2B, 0x2C};
    REQUIRE(routes.insert(view_of(routed, 16U), 7U) == RouteError::None);

    // Five 1200-byte short packets and a 300-byte one, each its index in its last byte.
    static u8 train[kMaxTrainBytes];
    const usize sizes[] = {1200U, 1200U, 1200U, 1200U, 1200U, 300U};
    usize at = 0U;
    for (usize index = 0U; index < 6U; ++index)
    {
        const Datagram packet = short_packet(view_of(routed, 16U), sizes[index]);
        std::memcpy(train + at, packet.bytes, packet.size);
        train[at + packet.size - 1U] = static_cast<u8>(index);
        at += packet.size;
    }
    coalescing.deliver_train(ConstSpan<u8>(train, at), 1200U, kClient);
    plain.deliver(short_packet(view_of(routed, 16U), 100U), kClient);
    const usize calls = allocator.calls();
    (void)loop.poll();
    CHECK(allocator.calls() == calls);
    REQUIRE(handler.routes == 7U);
    CHECK(loop.counters().trains == 1U);
    CHECK(loop.counters().received == 7U);
    for (usize index = 0U; index < 6U; ++index)
    {
        INFO("datagram " << index);
        REQUIRE(handler.route_bytes[index].size() == sizes[index]);
        CHECK(handler.route_bytes[index].back() == index);
        CHECK(handler.route_ecn[index] == Ecn::Ect0);
        // In place: each datagram where it lies in the train's slot, never copied.
        CHECK(handler.route_bytes[index].data() == handler.route_bytes[0].data() + (1200U * index));
    }
    CHECK(handler.route_bytes[6].size() == 100U); // the plain socket's, read into a plain slot
    CHECK(handler.last_socket == 1U);

    // A truncated train's cut last datagram is truncated and dropped; its whole ones arrive.
    coalescing.deliver_train(ConstSpan<u8>(train, 2400U + 500U), 1200U, kClient, true);
    (void)loop.poll();
    CHECK(handler.routes == 9U);
    CHECK(ingress.counters().drops[static_cast<usize>(DropReason::Truncated)] == 1U);
    // A train cut exactly at a datagram's end lost only datagrams it does not hold.
    coalescing.deliver_train(ConstSpan<u8>(train, 2400U), 1200U, kClient, true);
    (void)loop.poll();
    CHECK(handler.routes == 11U);

    // Datagrams longer than slot_bytes are truncated in a train as a plain slot of that size truncates them.
    static u8 wide[3U * 1400U];
    for (usize index = 0U; index < 3U; ++index)
    {
        const Datagram packet = short_packet(view_of(routed, 16U), 1400U);
        std::memcpy(wide + (1400U * index), packet.bytes, packet.size);
    }
    coalescing.deliver_train(ConstSpan<u8>(wide), 1400U, kClient);
    (void)loop.poll();
    CHECK(handler.routes == 11U);
    CHECK(ingress.counters().drops[static_cast<usize>(DropReason::Truncated)] == 4U);
    CHECK(loop.counters().trains == 4U);

    // A slot the socket says holds one datagram stays one, and one past slot_bytes in a train slot is truncated as a
    // plain slot truncates it.
    plain.deliver(short_packet(view_of(routed, 16U), 1200U), kClient);
    coalescing.deliver(short_packet(view_of(routed, 16U), 1200U), kClient);
    coalescing.deliver(short_packet(view_of(routed, 16U), 1400U), kClient);
    (void)loop.poll();
    CHECK(handler.routes == 13U);
    CHECK(loop.counters().trains == 4U);
    CHECK(ingress.counters().drops[static_cast<usize>(DropReason::Truncated)] == 5U);

    // Train slots exist only for a set that coalesces, and then need a count in range.
    IoLoopConfig none = config;
    none.train_slots = 0U;
    CHECK_FALSE(
        IoLoop(allocator, SocketSet(ConstSpan<DatagramSocket*>(sockets)), clock, ingress, handler, none).ready());
    none.train_slots = 1025U;
    CHECK_FALSE(
        IoLoop(allocator, SocketSet(ConstSpan<DatagramSocket*>(sockets)), clock, ingress, handler, none).ready());
    none.train_slots = 0U;
    CHECK(IoLoop(allocator, plain, clock, ingress, handler, none).ready());
    for (usize allowed = 0U; allowed < 6U; ++allowed)
    {
        CountingAllocator refusing;
        refusing.refuse_after(allowed);
        CHECK_FALSE(
            IoLoop(refusing, SocketSet(ConstSpan<DatagramSocket*>(sockets)), clock, ingress, handler, config).ready());
    }
}

TEST_CASE("The loop refuses configurations and allocations it cannot run on", "[net][io-loop]")
{
    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 4U);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    VirtualSocket socket;
    TestClock clock;
    RecordingHandler handler(routes);
    const auto ready = [&](const IoLoopConfig& config, crd::memory::IAllocator& from)
    {
        IoLoop loop(from, socket, clock, ingress, handler, config);
        return loop.ready();
    };
    CHECK(ready(IoLoopConfig{}, allocator));
    IoLoopConfig config;
    config.batch = 0U;
    CHECK_FALSE(ready(config, allocator));
    config = IoLoopConfig{};
    config.slot_bytes = 1199U;
    CHECK_FALSE(ready(config, allocator));
    config = IoLoopConfig{};
    config.slot_bytes = static_cast<u32>(kMaxUdpPayloadV6 + 1U);
    CHECK_FALSE(ready(config, allocator));
    config = IoLoopConfig{};
    config.batches_per_poll = 0U;
    CHECK_FALSE(ready(config, allocator));
    config = IoLoopConfig{};
    config.queued_answers = 0U;
    CHECK_FALSE(ready(config, allocator));
    config = IoLoopConfig{};
    config.max_wait_ns = 0U;
    CHECK_FALSE(ready(config, allocator));
    for (usize allowed = 0U; allowed < 4U; ++allowed)
    {
        CountingAllocator refusing;
        refusing.refuse_after(allowed);
        CHECK_FALSE(ready(IoLoopConfig{}, refusing));
    }
    IoLoop dead(allocator, socket, clock, ingress, handler, config);
    CHECK(dead.poll() == kNeverNs);
}

TEST_CASE("The loop refuses an empty socket set", "[net][io-loop]")
{
    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 4U);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    TestClock clock;
    RecordingHandler handler(routes);
    VirtualSocket socket;
    DatagramSocket* const sockets[] = {&socket, &socket, &socket, &socket, &socket};
    for (const usize count : {usize{0}, usize{kMaxSetSockets + 1U}})
    {
        const SocketSet set{ConstSpan<DatagramSocket*>(sockets, count)};
        CHECK_FALSE(set.ready());
        IoLoop loop(allocator, set, clock, ingress, handler, IoLoopConfig{});
        CHECK_FALSE(loop.ready());
        CHECK(loop.poll() == kNeverNs);
    }
    DatagramSocket* const holed[] = {&socket, nullptr};
    CHECK_FALSE(SocketSet(ConstSpan<DatagramSocket*>(holed)).ready());
    const SocketSet full{ConstSpan<DatagramSocket*>(sockets, kMaxSetSockets)};
    CHECK(full.size() == kMaxSetSockets);
    CHECK(IoLoop(allocator, full, clock, ingress, handler, IoLoopConfig{}).ready());
}

TEST_CASE("A loop serves each socket of its set: a datagram names the socket it arrived on, an answer leaves by it, "
          "and a flood on one starves no other",
          "[net][io-loop][net-path]")
{
    IoLoopConfig config;
    config.batch = 8U;
    config.batches_per_poll = 2U;
    Rig rig(config, HandshakeRules{}, nullptr, 2U);
    rig.second.local = Endpoint{IpAddress::v4(10, 0, 0, 2), 443U};

    // A routed datagram on the second socket, then one on the first.
    const u8 routed[16] = {0x2A, 0x2B};
    REQUIRE(rig.routes.insert(view_of(routed, 16U), 7U) == RouteError::None);
    rig.second.deliver(short_packet(view_of(routed, 16U)), kClient);
    (void)rig.loop.poll();
    CHECK(rig.handler.routes == 1U);
    CHECK(rig.handler.last_socket == 1U);
    rig.socket.deliver(short_packet(view_of(routed, 16U)), kClient);
    (void)rig.loop.poll();
    CHECK(rig.handler.last_socket == 0U);

    // An unsupported version is answered from the socket it reached.
    rig.second.deliver(unsupported_version(), kClient);
    (void)rig.loop.poll();
    CHECK(rig.socket.sent_count == 0U);
    REQUIRE(rig.second.sent_count == 1U);
    CHECK(rig.second.sent[0].peer == kClient);
    rig.socket.deliver(unsupported_version(), kClient);
    (void)rig.loop.poll();
    CHECK(rig.socket.sent_count == 1U);
    CHECK(rig.second.sent_count == 1U);
    CHECK(rig.loop.counters().answers_sent == 2U);

    // 100 datagrams on the first socket and 3 on the second: one turn reads 16 of the first's and all three.
    const u8 unknown[16] = {1};
    for (usize index = 0U; index < 100U; ++index)
    {
        rig.socket.deliver(short_packet(view_of(unknown, 16U)), kClient);
    }
    for (usize index = 0U; index < 3U; ++index)
    {
        rig.second.deliver(short_packet(view_of(unknown, 16U)), kClient);
    }
    rig.handler.per_socket[0] = 0U;
    rig.handler.per_socket[1] = 0U;
    (void)rig.loop.poll();
    CHECK(rig.handler.per_socket[0] == 16U);
    CHECK(rig.handler.per_socket[1] == 3U);
    CHECK(rig.handler.timer_calls == 5U);

    // A failing receive on one socket is counted and the next socket is still read.
    rig.socket.fail_receive = true;
    rig.second.deliver(short_packet(view_of(unknown, 16U)), kClient);
    rig.handler.per_socket[1] = 0U;
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().receive_errors == 1U);
    CHECK(rig.handler.per_socket[1] == 1U);
}

TEST_CASE("The loop tells the multiplex handler each verdict on a socket it shares, once: a slot taken up or refused "
          "when it opens, and free again when it closes",
          "[net][io-loop][net-reach][free-slot]")
{
    IoLoopConfig config;
    config.multiplexed = 3U;
    RecordingMultiplex multiplex;
    Rig rig(config, HandshakeRules{}, nullptr, 2U, &multiplex, false);
    const auto told = [&](usize index, u32 socket, SlotTurn turn)
    {
        REQUIRE(index < multiplex.turns);
        CHECK(multiplex.turn_socket[index] == socket);
        CHECK(multiplex.turn_kind[index] == turn);
    };
    (void)rig.loop.poll();
    CHECK(multiplex.turns == 0U); // free from construction: nothing to tell
    rig.second.open = true;
    (void)rig.loop.poll();
    (void)rig.loop.poll();
    REQUIRE(multiplex.turns == 1U);
    told(0U, 1U, SlotTurn::Taken);
    rig.second.open = false;
    (void)rig.loop.poll();
    (void)rig.loop.poll();
    REQUIRE(multiplex.turns == 2U);
    told(1U, 1U, SlotTurn::Closed);
    // Refused once, however many turns look at it; closed again unread, it was never a socket the loop read.
    rig.second.open = true;
    rig.second.offers.receive_bytes = config.slot_bytes - 1U;
    (void)rig.loop.poll();
    (void)rig.loop.poll();
    REQUIRE(multiplex.turns == 3U);
    told(2U, 1U, SlotTurn::Refused);
    rig.second.open = false;
    (void)rig.loop.poll();
    CHECK(multiplex.turns == 3U);
    rig.second.open = true;
    rig.second.offers.receive_bytes = 0U;
    (void)rig.loop.poll();
    REQUIRE(multiplex.turns == 4U);
    told(3U, 1U, SlotTurn::Taken);
    // An open socket of the set closed in place is told too.
    rig.socket.open = false;
    (void)rig.loop.poll();
    REQUIRE(multiplex.turns == 5U);
    told(4U, 0U, SlotTurn::Closed);

    // A socket the handler does not share is not told.
    IoLoopConfig first_only;
    first_only.multiplexed = 1U;
    RecordingMultiplex other;
    Rig plain(first_only, HandshakeRules{}, nullptr, 2U, &other, false);
    plain.second.open = true;
    (void)plain.loop.poll();
    plain.second.open = false;
    (void)plain.loop.poll();
    CHECK(plain.loop.counters().sockets_opened == 1U);
    CHECK(other.turns == 0U);
}

TEST_CASE("A closed socket of the set is a free slot no turn reads or counts until it opens in place, then served from "
          "storage provisioned for it, and free again once it closes; one the storage cannot serve is refused",
          "[net][io-loop][net-reach][free-slot]")
{
    IoLoopConfig config;
    config.batch = 8U;
    Rig rig(config, HandshakeRules{}, nullptr, 2U, nullptr, false);
    rig.second.local = Endpoint{IpAddress::v4(10, 0, 0, 2), 443U};
    const u8 unknown[16] = {1};
    rig.second.deliver(short_packet(view_of(unknown, 16U)), kClient);
    const usize allocations = rig.allocator.calls();
    for (int turn = 0; turn < 3; ++turn)
    {
        (void)rig.loop.poll();
    }
    CHECK(rig.second.receives == 0U); // one look a turn, no receive
    CHECK(rig.handler.per_socket[1] == 0U);
    CHECK(rig.loop.counters().receive_errors == 0U);
    CHECK(rig.loop.counters().sockets_opened == 0U);

    // It opens in place as a coalescing socket: what waited is read, and a train is split from the train storage.
    rig.second.open = true;
    rig.second.offers.coalesced_receive = true;
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().sockets_opened == 1U);
    CHECK(rig.handler.per_socket[1] == 1U);
    CHECK(rig.handler.last_socket == 1U);
    u8 train[3U * 100U] = {};
    for (usize at = 0U; at < sizeof(train); at += 100U)
    {
        const Datagram one = short_packet(view_of(unknown, 16U));
        std::memcpy(train + at, one.bytes, 100U);
    }
    rig.second.deliver_train(ConstSpan<u8>(train, sizeof(train)), 100U, kClient);
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().trains == 1U);
    CHECK(rig.handler.per_socket[1] == 4U);
    CHECK(rig.allocator.calls() == allocations); // taken up from what the loop already held

    // Closed in place, it is a free slot again: its Closed receive is no error, and later turns only look.
    rig.second.open = false;
    (void)rig.loop.poll();
    const usize receives = rig.second.receives;
    (void)rig.loop.poll();
    CHECK(rig.second.receives == receives);
    CHECK(rig.loop.counters().receive_errors == 0U);
    rig.second.open = true;
    rig.second.offers.coalesced_receive = false;
    rig.second.deliver(short_packet(view_of(unknown, 16U)), kClient);
    (void)rig.loop.poll();
    CHECK(rig.loop.counters().sockets_opened == 2U);
    CHECK(rig.handler.per_socket[1] == 5U);

    // A loop without train slots refuses a slot that opens coalescing, and one that holds less than slot_bytes, once
    // each, reading neither; a refused slot that closes and opens plain is taken up.
    IoLoopConfig plain;
    plain.train_slots = 0U;
    Rig bare(plain, HandshakeRules{}, nullptr, 2U, nullptr, false);
    bare.second.open = true;
    bare.second.offers.coalesced_receive = true;
    bare.second.deliver(short_packet(view_of(unknown, 16U)), kClient);
    (void)bare.loop.poll();
    (void)bare.loop.poll();
    CHECK(bare.loop.counters().sockets_refused == 1U);
    CHECK(bare.second.receives == 0U);
    bare.second.open = false;
    (void)bare.loop.poll();
    bare.second.open = true;
    bare.second.offers.coalesced_receive = false;
    bare.second.offers.receive_bytes = plain.slot_bytes - 1U;
    (void)bare.loop.poll();
    CHECK(bare.loop.counters().sockets_refused == 2U);
    bare.second.open = false;
    (void)bare.loop.poll();
    bare.second.open = true;
    bare.second.offers.receive_bytes = 0U;
    (void)bare.loop.poll();
    CHECK(bare.loop.counters().sockets_opened == 1U);
    CHECK(bare.handler.per_socket[1] == 1U);

    // A socket open at construction that closes and opens again in place is served only from what the loop holds: a
    // loop of plain sockets has neither train nor lent storage, so it refuses the socket coalescing or lending and
    // takes it up plain.
    Rig plain_only(config, HandshakeRules{}, nullptr, 2U);
    plain_only.second.open = false;
    (void)plain_only.loop.poll();
    CHECK(plain_only.loop.counters().receive_errors == 0U);
    plain_only.second.open = true;
    plain_only.second.offers.coalesced_receive = true;
    plain_only.second.deliver(short_packet(view_of(unknown, 16U)), kClient);
    (void)plain_only.loop.poll();
    CHECK(plain_only.loop.counters().sockets_refused == 1U);
    plain_only.second.open = false;
    (void)plain_only.loop.poll();
    plain_only.second.open = true;
    plain_only.second.offers.coalesced_receive = false;
    plain_only.second.offers.lent_receive = true;
    (void)plain_only.loop.poll();
    CHECK(plain_only.loop.counters().sockets_refused == 2U);
    CHECK(plain_only.handler.per_socket[1] == 0U);
    plain_only.second.open = false;
    (void)plain_only.loop.poll();
    plain_only.second.open = true;
    plain_only.second.offers.lent_receive = false;
    (void)plain_only.loop.poll();
    CHECK(plain_only.loop.counters().sockets_opened == 1U);
    CHECK(plain_only.handler.per_socket[1] == 1U);
}

TEST_CASE("run() over a set of simulated sockets asks each and waits a slice at most", "[net][io-loop][net-path]")
{
    Rig rig(IoLoopConfig{}, HandshakeRules{}, nullptr, 2U);
    std::atomic<bool> stop{false};
    rig.handler.stop = &stop;
    rig.handler.stop_after = 3U;
    rig.handler.next_timer = 1000U * kSecond; // longer than any wait: only the slice ends one
    rig.loop.run(stop);
    CHECK(rig.handler.timer_calls == 3U);
    CHECK(rig.socket.waits == 2U * 2U); // each of two waits: asked, then the slice
    CHECK(rig.second.waits == 2U * 2U); // asked, then again after the slice

    // A datagram waiting on the second ends the wait at once, the first asked only without waiting.
    rig.socket.waits = 0U;
    rig.second.waits = 0U;
    rig.second.deliver(unsupported_version(), kClient);
    DatagramSocket* const both[] = {&rig.socket, &rig.second};
    CHECK(SocketSet(ConstSpan<DatagramSocket*>(both)).wait_readable(kSecond));
    CHECK(rig.socket.waits == 1U);
    CHECK(rig.second.waits == 1U);
}

TEST_CASE("A send queue hands each socket its own datagrams in order: a busy one holds back no other, a refusal drops "
          "one, and a socket the set lacks drops what names it",
          "[net][io-loop][net-path]")
{
    CountingAllocator allocator;
    SendQueue queue(allocator, 64U, 64U, 3U); // shared by three sockets, flushed through a set of the first two
    REQUIRE(queue.ready());
    CHECK(queue.share() == 10U);
    VirtualSocket first;
    VirtualSocket second;
    DatagramSocket* const both[] = {&first, &second};
    const SocketSet set{ConstSpan<DatagramSocket*>(both)};
    const auto push = [&](u8 tag, u32 socket)
    {
        const Span<u8> room = queue.room(socket);
        REQUIRE(room.size() == 64U);
        room[0] = tag;
        REQUIRE(queue.push(1U, kClient, Ecn::NotEct, socket));
    };
    const auto tags = [](const VirtualSocket& socket)
    {
        u64 out = 0U;
        for (usize index = 0U; index < socket.sent_count; ++index)
        {
            out = (out << 8U) | socket.sent[index].datagram.bytes[0];
        }
        return out;
    };

    push(0xA0U, 0U);
    push(0xB0U, 1U);
    push(0xA1U, 0U);
    push(0xB1U, 1U);
    push(0xC0U, 2U); // the flushed set has two sockets

    // The queue's sockets are three: a fourth is refused at once.
    CHECK(queue.room(3U).empty());
    CHECK_FALSE(queue.push(1U, kClient, Ecn::NotEct, 3U));
    first.busy_after = 0U;
    SendFlush flushed = queue.flush(set);
    CHECK(flushed.sent == 2U);
    CHECK(flushed.dropped == 1U);
    CHECK(queue.queued() == 2U);
    CHECK(tags(second) == 0xB0B1U);
    CHECK(first.sent_count == 0U);

    push(0xB2U, 1U); // the second leaves while the first is still busy
    flushed = queue.flush(set);
    CHECK(flushed.sent == 1U);
    CHECK(tags(second) == 0xB0B1B2U);
    first.busy_after = ~usize{0};
    flushed = queue.flush(set);
    CHECK(flushed.sent == 2U);
    CHECK(tags(first) == 0xA0A1U);
    CHECK(queue.queued() == 0U);

    second.sent_count = 0U;
    push(0xB3U, 1U);
    push(0xB4U, 1U);
    second.refuse_next = true;
    flushed = queue.flush(set);
    CHECK(flushed.sent == 1U);
    CHECK(flushed.dropped == 1U);
    CHECK(tags(second) == 0xB4U);

    // Interleaved up to what the third socket's share leaves: every one leaves, each socket's in order, in one call.
    first.sent_count = 0U;
    second.sent_count = 0U;
    first.send_calls = 0U;
    for (u8 index = 0U; index < 27U; ++index)
    {
        push(index, 0U);
        push(static_cast<u8>(0x80U + index), 1U);
    }
    CHECK(queue.held() == 0b011U); // the third's share stays free for it
    CHECK(queue.room(2U).size() == 64U);
    flushed = queue.flush(set);
    CHECK(flushed.sent == 54U);
    REQUIRE(first.sent_count == 27U);
    REQUIRE(second.sent_count == 27U);
    for (usize index = 0U; index < 27U; ++index)
    {
        CHECK(first.sent[index].datagram.bytes[0] == index);
        CHECK(second.sent[index].datagram.bytes[0] == 0x80U + index);
    }
    CHECK(first.send_calls == 1U);
    // One socket fills all but the others' shares.
    for (u8 index = 0U; index < 44U; ++index)
    {
        push(index, 0U);
    }
    CHECK(queue.room(0U).empty());
    CHECK(queue.held() == 0b001U);
    CHECK(queue.queued(0U) == 44U);
    first.sent_count = 0U;
    first.send_calls = 0U;
    flushed = queue.flush(set);
    CHECK(flushed.sent == 44U);
    CHECK(first.send_calls == 1U); // up to two of the host's longest trains a call
    CHECK(first.sent[43].datagram.bytes[0] == 43U);
    CHECK(queue.queued(0U) == 0U);
}

TEST_CASE("A send queue's call ends before a train it would cut, so a segmenting host takes each quantum whole, and "
          "a socket that does not segment takes 128 datagrams a call",
          "[net][io-loop][net-path]")
{
    CountingAllocator allocator;
    SendQueue queue(allocator, 256U, kDatagramBytes);
    REQUIRE(queue.ready());
    VirtualSocket socket;
    DatagramSocket* const one[] = {&socket};
    const SocketSet set{ConstSpan<DatagramSocket*>(one)};
    const auto push = [&](usize count, usize bytes, const Endpoint& peer)
    {
        for (usize index = 0U; index < count; ++index)
        {
            const Span<u8> room = queue.room(0U);
            REQUIRE(room.size() >= bytes);
            room[0] = static_cast<u8>(socket.sent_count + queue.queued());
            REQUIRE(queue.push(bytes, peer, Ecn::Ect0));
        }
    };
    const auto in_order = [&]
    {
        for (usize index = 0U; index < socket.sent_count; ++index)
        {
            if (socket.sent[index].datagram.bytes[0] != static_cast<u8>(index))
            {
                return false;
            }
        }
        return true;
    };

    // Four quanta of 44 datagrams of 1472 bytes (one IPv4 train each), a short one closing the second: the first call
    // ends before the third quantum, which its 129th datagram shows goes on, and the second takes it and the fourth.
    socket.offers.segmented_send = true;
    push(88U, 1472U, kClient);
    push(1U, 600U, kClient);
    push(88U, 1472U, kClient);
    SendFlush flushed = queue.flush(set);
    CHECK(flushed.sent == 177U);
    CHECK(socket.send_calls == 2U);
    CHECK(socket.trains == 4U); // 44, then 44 and the short one that ends their train; then 44 and 44
    CHECK(in_order());

    // A batch whose last train ends at its end goes whole: 128 datagrams of 1000 bytes are two trains of 64.
    const Endpoint other{IpAddress::v4(192, 0, 2, 10), 40000U};
    socket.sent_count = 0U;
    socket.send_calls = 0U;
    socket.trains = 0U;
    push(128U, 1000U, kClient);
    push(1U, 1000U, other);
    flushed = queue.flush(set);
    CHECK(flushed.sent == 129U);
    CHECK(socket.send_calls == 2U);
    CHECK(socket.trains == 3U);
    CHECK(in_order());

    // A host busy inside a cut batch keeps the rest queued in order for the next flush, and a datagram the host refuses
    // is given up alone while the rest of its call leaves.
    socket.sent_count = 0U;
    push(177U, 1472U, kClient);
    socket.busy_after = 60U;
    flushed = queue.flush(set);
    CHECK(flushed.sent == 60U);
    CHECK(queue.queued() == 117U);
    socket.busy_after = ~usize{0};
    socket.refuse_next = true;
    flushed = queue.flush(set);
    CHECK(flushed.sent == 116U);
    CHECK(flushed.dropped == 1U);
    CHECK(queue.queued() == 0U);
    REQUIRE(socket.sent_count == 176U);
    bool kept = true;
    for (usize index = 0U; index < socket.sent_count; ++index)
    {
        kept = kept && socket.sent[index].datagram.bytes[0] == static_cast<u8>((index < 60U) ? index : index + 1U);
    }
    CHECK(kept);

    // Without segmentation the batch is cut where it fills, each datagram its own message.
    socket.sent_count = 0U;
    socket.send_calls = 0U;
    socket.trains = 0U;
    socket.offers.segmented_send = false;
    push(177U, 1472U, kClient);
    flushed = queue.flush(set);
    CHECK(flushed.sent == 177U);
    CHECK(socket.send_calls == 2U);
    CHECK(socket.trains == 0U);
    CHECK(in_order());
}

TEST_CASE("A QUIC host's default send queue holds what one call of a flush carries, so a send instant of two of the "
          "host's longest trains leaves in one call",
          "[net][io-loop][net-path]")
{
    // The loopback board's sender bursts about 80 datagrams a send instant; 64 slots flushed each instant in two calls,
    // each waking the receiver (13 waits a MiB against 8 at 128, 2026-12-04).
    const QuicClientConfig client;
    const QuicServerConfig server;
    CHECK(client.send_slots == kSendQueueBatch);
    CHECK(server.send_slots == kSendQueueBatch);
    CountingAllocator allocator;
    SendQueue queue(allocator, client.send_slots, kDatagramBytes);
    REQUIRE(queue.ready());
    VirtualSocket socket;
    socket.offers.segmented_send = true;
    DatagramSocket* const one[] = {&socket};
    const SocketSet set{ConstSpan<DatagramSocket*>(one)};
    for (usize index = 0U; index < 2U * kMaxTrainDatagrams; ++index)
    {
        REQUIRE(queue.room(0U).size() >= 1000U);
        REQUIRE(queue.push(1000U, kClient, Ecn::Ect0));
    }
    CHECK(queue.full());
    const SendFlush flushed = queue.flush(set);
    CHECK(flushed.sent == 2U * kMaxTrainDatagrams);
    CHECK(socket.send_calls == 1U);
    CHECK(socket.trains == 2U);
}

TEST_CASE("A send queue lays its slots end to end, so a train of full datagrams is one gather vector, before and after "
          "a flush",
          "[net][io-loop][net-path]")
{
    // A bare GSO sender's system time is 13% lower with one vector a train than with one a datagram (2026-12-05).
    constexpr usize slot_bytes = 1000U; // 64 of them fit one train's payload
    CountingAllocator allocator;
    SendQueue queue(allocator, kSendQueueBatch, slot_bytes);
    REQUIRE(queue.ready());
    VirtualSocket socket;
    socket.offers.segmented_send = true;
    DatagramSocket* const one[] = {&socket};
    const SocketSet set{ConstSpan<DatagramSocket*>(one)};
    for (const usize bytes : {slot_bytes, slot_bytes, slot_bytes - 1U})
    {
        INFO(bytes << " bytes a datagram");
        socket.sent_count = 0U; // the virtual host holds kQueue sends
        const usize trains = socket.trains;
        const usize vectors = socket.vectors;
        for (usize index = 0U; index < 2U * kMaxTrainDatagrams; ++index)
        {
            REQUIRE(queue.push(bytes, kClient, Ecn::Ect0));
        }
        CHECK(queue.flush(set).sent == 2U * kMaxTrainDatagrams);
        CHECK(socket.trains - trains == 2U);
        // A datagram short of its slot leaves a gap behind it, so each is a vector of its own.
        CHECK(socket.vectors - vectors == (bytes == slot_bytes ? 2U : 2U * kMaxTrainDatagrams));
    }
}

TEST_CASE("A send queue sends a datagram from an offset into its slot, the room a relayed one's header would take, "
          "and refuses one past the slot",
          "[net][io-loop][relayed-quic]")
{
    CountingAllocator allocator;
    SendQueue queue(allocator, 4U, 64U);
    REQUIRE(queue.ready());
    VirtualSocket socket;
    DatagramSocket* const one[] = {&socket};
    const SocketSet set{ConstSpan<DatagramSocket*>(one)};
    Span<u8> room = queue.room(0U);
    REQUIRE(room.size() == 64U);
    for (usize index = 0U; index < room.size(); ++index)
    {
        room[index] = static_cast<u8>(index);
    }
    REQUIRE(queue.push(60U, kClient, Ecn::NotEct, 0U, kRelayHeaderBytes));
    CHECK_FALSE(queue.push(61U, kClient, Ecn::NotEct, 0U, kRelayHeaderBytes)); // 4 + 61 bytes: past its slot
    CHECK_FALSE(queue.push(1U, kClient, Ecn::NotEct, 0U, 65U));
    CHECK(queue.queued() == 1U);
    REQUIRE(queue.flush(set).sent == 1U);
    REQUIRE(socket.sent_count == 1U);
    CHECK(socket.sent[0].datagram.size == 60U);
    CHECK(socket.sent[0].datagram.bytes[0] == kRelayHeaderBytes);
    CHECK(socket.sent[0].datagram.bytes[59] == 63U);
}

TEST_CASE("A send queue keeps every socket's order and accounts for every datagram under random busy, refusing "
          "and lending sockets",
          "[net][io-loop][net-path]")
{
    for (u64 seed = 1U; seed <= 8U; ++seed)
    {
        INFO("seed " << seed);
        CountingAllocator allocator;
        // The second socket lends: its host releases what it sent at random moments. The sockets outlive the queue.
        VirtualSocket sockets[3];
        sockets[1].offers.lent_send = true;
        SendQueue queue(allocator, 48U, 16U, 4U); // the fourth socket's datagrams drop at the flush of three
        REQUIRE(queue.ready());
        REQUIRE(queue.share() == 6U);
        const u8* lent_at[4096] = {}; // where each datagram the lender took lay
        DatagramSocket* const pointers[] = {&sockets[0], &sockets[1], &sockets[2]};
        const SocketSet set{ConstSpan<DatagramSocket*>(pointers)};
        Rng rng;
        rng.state = seed;
        u32 next[4] = {};      // per socket (3: one the set lacks), the next number pushed
        usize refused[4] = {}; // per socket, the pushes admission held back
        u32 model[4] = {};     // per socket, the datagrams it has queued
        u32 expected[3] = {};  // per socket, the next number its sends may carry at least
        usize pushed = 0U;
        usize sent = 0U;
        usize dropped = 0U;
        for (usize step = 0U; step < 4000U; ++step)
        {
            if (rng.next() % 3U != 0U)
            {
                // Mostly the first socket, which then fills what the others' shares leave.
                const u64 pick = rng.next() % 8U;
                const auto socket = static_cast<u32>((pick < 4U) ? 0U : pick - 4U);
                const Span<u8> room = queue.room(socket);
                // Admission: a socket below its share, lent slots counted, always finds room; held() names exactly
                // the refused; no slot the lender's host may read is handed out.
                CHECK((room.empty() == (((queue.held() >> socket) & 1U) != 0U)));
                if (queue.queued(socket) + queue.lent(socket) < queue.share())
                {
                    CHECK_FALSE(room.empty());
                }
                if (room.empty())
                {
                    ++refused[socket];
                    continue;
                }
                for (u64 number = sockets[1].released; number < sockets[1].taken; ++number)
                {
                    CHECK(room.data() != lent_at[number]);
                }
                std::memcpy(room.data(), &next[socket], sizeof(u32));
                ++next[socket];
                REQUIRE(queue.push(sizeof(u32), kClient, Ecn::NotEct, socket));
                ++model[socket];
                ++pushed;
                continue;
            }
            bool refusing[3] = {};
            for (u32 index = 0U; index < 3U; ++index)
            {
                VirtualSocket& socket = sockets[index];
                socket.sent_count = 0U;
                socket.busy_after = (rng.next() % 3U == 0U) ? rng.next() % 4U : ~usize{0};
                socket.refuse_next = rng.next() % 8U == 0U;
                refusing[index] = socket.refuse_next;
            }
            sockets[1].released += rng.next() % (sockets[1].taken - sockets[1].released + 1U);
            if (step >= 1000U && step < 2000U)
            {
                sockets[0].busy_after = 0U; // stalled: its backlog grows to its limit
                sockets[0].refuse_next = false;
                refusing[0] = false;
            }
            const SendFlush flushed = queue.flush(set);
            sent += flushed.sent;
            dropped += flushed.dropped;
            usize seen = 0U;
            for (u32 index = 0U; index < 3U; ++index)
            {
                const VirtualSocket& socket = sockets[index];
                seen += socket.sent_count;
                for (usize at = 0U; at < socket.sent_count; ++at)
                {
                    u32 number = 0U;
                    std::memcpy(&number, socket.sent[at].datagram.bytes, sizeof(u32));
                    CHECK(number >= expected[index]); // in order; a refused one is skipped
                    expected[index] = number + 1U;
                }
            }
            CHECK(seen == flushed.sent);
            for (usize at = 0U; at < sockets[1].sent_count; ++at)
            {
                REQUIRE(sockets[1].taken - sockets[1].sent_count + at < 4096U);
                lent_at[sockets[1].taken - sockets[1].sent_count + at] = sockets[1].sent[at].from;
            }
            // The lender's slots are those it took and its host has not released; every slot is queued, lent or free.
            CHECK(queue.lent() == queue.lent(1U));
            CHECK(queue.lent(1U) == sockets[1].taken - sockets[1].released);
            CHECK(queue.queued() + queue.lent() <= 48U);
            // Each socket's count is what was pushed for it less what left or was refused; the fourth's all drop.
            u32 counted = 0U;
            for (u32 socket = 0U; socket < 4U; ++socket)
            {
                if (socket < 3U)
                {
                    model[socket] -= static_cast<u32>(sockets[socket].sent_count);
                    model[socket] -= (refusing[socket] && !sockets[socket].refuse_next) ? 1U : 0U;
                }
                else
                {
                    model[socket] = 0U;
                }
                CHECK(queue.queued(socket) == model[socket]);
                counted += queue.queued(socket);
            }
            CHECK(counted == queue.queued());
        }
        CHECK(pushed == sent + dropped + queue.queued());
        CHECK(refused[0] != 0U); // the stalled first socket reached its limit
        CHECK(next[3] != 0U);    // and the one the set lacks was queued, then dropped
        CHECK(dropped >= next[3]);
        CHECK(sockets[1].taken > 100U); // the lender's datagrams came and went
    }
}

TEST_CASE("A send queue refuses socket counts out of range and gives each socket a share its slots allow",
          "[net][io-loop][net-path]")
{
    CountingAllocator allocator;
    for (const u32 sockets : {0U, kMaxSetSockets + 1U})
    {
        SendQueue refused(allocator, 16U, 64U, sockets);
        CHECK_FALSE(refused.ready());
        CHECK(refused.room(0U).empty());
        CHECK(refused.held() == 0U); // a queue with no sockets holds none
        CHECK(refused.queued(kMaxSetSockets) == 0U);
        CHECK_FALSE(refused.push(1U, kClient, Ecn::NotEct, 0U));
    }
    CHECK(allocator.calls() == 0U); // refused before allocating anything

    // Fewer slots than sockets: no shares, and every slot goes to whichever asks first.
    SendQueue scarce(allocator, 3U, 64U, 4U);
    REQUIRE(scarce.ready());
    CHECK(scarce.share() == 0U);
    for (u32 socket = 0U; socket < 3U; ++socket)
    {
        CHECK(scarce.push(1U, kClient, Ecn::NotEct, 0U));
    }
    CHECK(scarce.held() == 0b1111U);

    // As many slots as sockets: one each, so a socket that takes the first holds none of the others' back.
    SendQueue even(allocator, 4U, 64U, 4U);
    REQUIRE(even.ready());
    CHECK(even.share() == 1U);
    CHECK(even.push(1U, kClient, Ecn::NotEct, 2U));
    CHECK(even.held() == 0b0100U);
    for (u32 socket : {0U, 1U, 3U})
    {
        CHECK(even.push(1U, kClient, Ecn::NotEct, socket));
    }
    CHECK(even.full());
    CHECK(even.held() == 0b1111U);

    // One socket: every slot.
    SendQueue alone(allocator, 5U, 64U);
    REQUIRE(alone.ready());
    CHECK(alone.share() == 0U);
    for (u32 index = 0U; index < 5U; ++index)
    {
        CHECK(alone.push(1U, kClient, Ecn::NotEct, 0U));
    }
    CHECK(alone.held() == 0b1U);
    CHECK_FALSE(alone.push(1U, kClient, Ecn::NotEct, 0U));

    // A socket a flush finds closed, a free slot, is owed no share: the open one takes every slot, until a flush finds
    // the slot open and its share is kept free again.
    VirtualSocket working;
    VirtualSocket slot;
    slot.open = false;
    DatagramSocket* const both[] = {&working, &slot};
    const SocketSet set{ConstSpan<DatagramSocket*>(both)};
    SendQueue shared(allocator, 8U, 64U, 2U);
    REQUIRE(shared.ready());
    CHECK(shared.share() == 2U);
    for (u32 index = 0U; index < 6U; ++index)
    {
        CHECK(shared.push(1U, kClient, Ecn::NotEct, 0U));
    }
    CHECK(shared.held() == 0b01U); // two kept for the slot before any flush
    working.throttle(true, true);     // nothing leaves, so the queue stays as it is
    static_cast<void>(shared.flush(set));
    CHECK(shared.held() == 0U);
    CHECK(shared.push(1U, kClient, Ecn::NotEct, 0U));
    CHECK(shared.push(1U, kClient, Ecn::NotEct, 0U));
    CHECK(shared.full());
    slot.open = true;
    working.throttle(false, true);
    CHECK(shared.flush(set).sent == 8U);
    for (u32 index = 0U; index < 6U; ++index)
    {
        CHECK(shared.push(1U, kClient, Ecn::NotEct, 0U));
    }
    CHECK(shared.held() == 0b01U); // the slot's share is owed again
}

TEST_CASE("A send queue discards one socket's queued datagrams, the others' keeping their order and its lent slots "
          "staying lent",
          "[net][io-loop][net-reach][host-watch]")
{
    CountingAllocator allocator;
    VirtualSocket lender;
    lender.offers.lent_send = true;
    VirtualSocket plain;
    DatagramSocket* const both[] = {&lender, &plain};
    const SocketSet set{ConstSpan<DatagramSocket*>(both)};
    SendQueue queue(allocator, 8U, 64U, 2U);
    const auto push = [&](u8 tag, u32 socket)
    {
        const Span<u8> room = queue.room(socket);
        REQUIRE(room.size() == 64U);
        room[0] = tag;
        REQUIRE(queue.push(1U, kClient, Ecn::NotEct, socket));
    };
    push(0U, 0U);
    push(1U, 0U);
    REQUIRE(queue.flush(set).sent == 2U);
    REQUIRE(queue.lent(0U) == 2U);
    // Both sockets busy: four datagrams queued, the two sockets' interleaved.
    lender.busy_after = lender.sent_count;
    plain.busy_after = 0U;
    push(2U, 0U);
    push(0x80U, 1U);
    push(3U, 0U);
    push(0x81U, 1U);
    REQUIRE(queue.flush(set).sent == 0U);
    REQUIRE(queue.queued() == 4U);

    CHECK(queue.discard(0U) == 2U);
    CHECK(queue.discard(0U) == 0U); // nothing more of it
    CHECK(queue.discard(2U) == 0U); // no such socket
    CHECK(queue.queued() == 2U);
    CHECK(queue.queued(0U) == 0U);
    CHECK(queue.queued(1U) == 2U);
    CHECK(queue.lent(0U) == 2U);
    // The freed slots are writable again, and never one the host may still read.
    const Span<u8> room = queue.room(0U);
    REQUIRE(room.size() == 64U);
    CHECK(room.data() != lender.sent[0].from);
    CHECK(room.data() != lender.sent[1].from);
    lender.busy_after = ~usize{0};
    plain.busy_after = ~usize{0};
    const SendFlush flushed = queue.flush(set);
    CHECK(flushed.sent == 2U);
    CHECK(flushed.dropped == 0U);
    CHECK(lender.sent_count == 2U); // none of its discarded datagrams left
    REQUIRE(plain.sent_count == 2U);
    CHECK(plain.sent[0].datagram.bytes[0] == 0x80U);
    CHECK(plain.sent[1].datagram.bytes[0] == 0x81U);
}

TEST_CASE("A send queue keeps each slot a lending socket sent until the socket releases it, counted against that "
          "socket's share, and its end waits for the host",
          "[net][io-loop][net-path]")
{
    CountingAllocator allocator;
    // The sockets outlive the queue, as every queue's do.
    VirtualSocket lender;
    lender.offers.lent_send = true;
    VirtualSocket plain;
    DatagramSocket* const both[] = {&lender, &plain};
    const SocketSet set{ConstSpan<DatagramSocket*>(both)};
    {
        SendQueue queue(allocator, 8U, 64U, 2U);
        REQUIRE(queue.share() == 2U);
        const u8* slots_lent[8] = {};
        usize lent_count = 0U;
        const auto lent_overlaps = [&](Span<u8> room)
        {
            for (usize index = 0U; index < lent_count; ++index)
            {
                if (room.data() == slots_lent[index])
                {
                    return true;
                }
            }
            return false;
        };
        const auto push = [&](u8 tag, u32 socket)
        {
            const Span<u8> room = queue.room(socket);
            REQUIRE(room.size() == 64U);
            CHECK_FALSE(lent_overlaps(room)); // a slot the host may read is never written
            room[0] = tag;
            REQUIRE(queue.push(1U, kClient, Ecn::NotEct, socket));
        };

        for (u8 tag = 0U; tag < 4U; ++tag)
        {
            push(tag, 0U);
        }
        SendFlush flushed = queue.flush(set);
        CHECK(flushed.sent == 4U);
        CHECK(lender.stable_calls == 1U); // the queue's bytes stay put, so it hands them over as stable
        CHECK(queue.queued() == 0U);
        CHECK(queue.lent() == 4U);
        CHECK(queue.lent(0U) == 4U);
        CHECK_FALSE(queue.full());
        for (usize index = 0U; index < 4U; ++index)
        {
            slots_lent[lent_count++] = lender.sent[index].from;
        }

        // Lent slots count against the lender's share: two more fill it to what the other's share leaves.
        push(4U, 0U);
        push(5U, 0U);
        CHECK(queue.room(0U).empty());
        CHECK(queue.held() == 0b01U);
        push(0x80U, 1U);
        push(0x81U, 1U);
        CHECK(queue.full());
        CHECK(queue.held() == 0b11U);

        // The plain socket's slots come back at the flush; the lender's two more are lent, numbered 4 and 5.
        lender.released = 2U;
        flushed = queue.flush(set);
        CHECK(flushed.sent == 4U);
        CHECK(plain.sent_count == 2U);
        CHECK(queue.lent() == 4U); // 2 to 5
        CHECK(queue.lent(1U) == 0U);
        lent_count = 0U;
        for (usize index = 2U; index < 6U; ++index)
        {
            slots_lent[lent_count++] = lender.sent[index].from;
        }
        // Numbers 0 and 1 came back: their slots, and the two the plain socket left, are free.
        for (u8 tag = 0U; tag < 2U; ++tag)
        {
            push(static_cast<u8>(0x90U + tag), 1U);
        }

        // Datagrams sent through the lender by another caller take numbers too: the queue's next ones count after
        // them, so releasing up to the other caller's leaves the queue's held.
        const u8 other_bytes[1] = {0xEEU};
        const OutgoingDatagram other[3] = {{ConstSpan<u8>(other_bytes, 1U), kClient},
                                           {ConstSpan<u8>(other_bytes, 1U), kClient},
                                           {ConstSpan<u8>(other_bytes, 1U), kClient}};
        REQUIRE(lender.send(ConstSpan<OutgoingDatagram>(other)).count == 3U); // numbers 6 to 8
        lender.released = 9U;
        flushed = queue.flush(set);
        CHECK(flushed.sent == 2U);
        CHECK(queue.lent() == 0U); // every lent number is below 9
        lent_count = 0U;
        push(6U, 0U);
        push(7U, 0U);
        lender.refuse_next = true; // a dropped datagram is not lent: its slot is free at once
        flushed = queue.flush(set);
        CHECK(flushed.sent == 1U);
        CHECK(flushed.dropped == 1U);
        CHECK(queue.lent() == 1U); // number 9 only
        CHECK(lender.release_waits == 0U);
    }
    CHECK(lender.release_waits == 1U); // the queue's end waited for the lender's host
    CHECK(plain.release_waits == 0U);

    // A queue whose lent slots all came back waits for nothing.
    {
        SendQueue queue(allocator, 4U, 64U);
        REQUIRE(queue.push(1U, kClient, Ecn::NotEct, 0U));
        static_cast<void>(queue.flush(SocketSet(lender)));
        lender.released = lender.taken;
        static_cast<void>(queue.flush(SocketSet(lender)));
        CHECK(queue.lent() == 0U);
    }
    CHECK(lender.release_waits == 1U);
}

TEST_CASE("A loop over two real UDP sockets answers on the one a datagram reached, and run() wakes on either",
          "[net][io-loop][net-path]")
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    SocketError error = SocketError::Failed;
    UdpSocket first = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket second = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    DatagramSocket* const both[] = {&first, &second};
    const SocketSet set{ConstSpan<DatagramSocket*>(both)};

    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 16U);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    RecordingHandler handler(routes);
    const HostClock clock;
    IoLoopConfig config;
    config.max_wait_ns = 30U * kSecond; // only a datagram ends a wait in time
    IoLoop loop(allocator, set, clock, ingress, handler, config);
    REQUIRE(loop.ready());
    CHECK_FALSE(set.wait_readable(20000000U)); // nothing waits: the time passes

    // The loop runs on its own thread, and its first turn finds nothing. A ring socket's first receive there moves
    // the ring to that thread (udp.hpp), whose old receive's end may wake one turn more; the datagram wakes it then.
    std::atomic<bool> stop{false};
    std::thread runner([&] { loop.run(stop); });
    while (handler.polled.load(std::memory_order_acquire) == 0U)
    {
        std::this_thread::yield(); // the first turn is over before the datagram leaves
    }
    const Datagram probe = unsupported_version();
    const u64 sent_at = clock.monotonic_ns();
    const OutgoingDatagram outgoing{probe.view(), second.local_endpoint()};
    REQUIRE(client.send(ConstSpan<OutgoingDatagram>(&outgoing, 1U)).count == 1U);
    REQUIRE(client.wait_readable(10U * kSecond));
    CHECK(clock.monotonic_ns() - sent_at < 10U * kSecond);
    // A datagram the ingress drops unanswered wakes the loop to see it is stopped.
    stop.store(true, std::memory_order_release);
    static const u8 kNoise[1] = {0U};
    const OutgoingDatagram wake{ConstSpan<u8>(kNoise, 1U), first.local_endpoint()};
    REQUIRE(client.send(ConstSpan<OutgoingDatagram>(&wake, 1U)).count == 1U);
    runner.join();
    u8 storage[kDatagramBytes] = {};
    ReceivedDatagram slot;
    slot.storage = Span<u8>(storage, sizeof(storage));
    REQUIRE(client.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U);
    CHECK(slot.peer == second.local_endpoint()); // answered from the socket it reached
    CHECK(loop.counters().answers_sent == 1U);
}

TEST_CASE("A free slot of real UDP sockets takes no part in the set's features or wait, and opened in place is waited "
          "on and answered from",
          "[net][io-loop][net-reach][free-slot]")
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    SocketError error = SocketError::Failed;
    UdpSocket first = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket slot; // closed: a free slot
    DatagramSocket* const both[] = {&first, &slot};
    const SocketSet set{ConstSpan<DatagramSocket*>(both)};
    const SocketFeatures alone = first.features();
    const SocketFeatures joined = set.features();
    CHECK(joined.ecn_reading == alone.ecn_reading);
    CHECK(joined.ecn_marking == alone.ecn_marking);
    CHECK(joined.dont_fragment == alone.dont_fragment);
    CHECK(joined.too_big_reports == alone.too_big_reports);

    // One host wait on the open socket: the time passes whole, not a simulated set's slice.
    const HostClock clock;
    u64 started = clock.monotonic_ns();
    CHECK_FALSE(set.wait_readable(20U * kMs));
    CHECK(clock.monotonic_ns() - started >= 15U * kMs);
    // Nothing open: the time passes whole, and a loop over such a set waits it out rather than turning at once.
    UdpSocket closed_too;
    DatagramSocket* const none[] = {&slot, &closed_too};
    const SocketSet nothing{ConstSpan<DatagramSocket*>(none)};
    started = clock.monotonic_ns();
    CHECK_FALSE(nothing.wait_readable(20U * kMs));
    CHECK(clock.monotonic_ns() - started >= 15U * kMs);
    {
        CountingAllocator idle_allocator;
        ConnectionIdTable idle_routes(idle_allocator, 16U);
        HandshakeBuckets idle_buckets(idle_allocator, HandshakeRules{});
        Ingress idle_ingress(IngressConfig{}, idle_routes, idle_buckets, nullptr, nullptr);
        RecordingHandler idle_handler(idle_routes);
        IoLoop idle(idle_allocator, nothing, clock, idle_ingress, idle_handler, IoLoopConfig{});
        REQUIRE(idle.ready());
        started = clock.monotonic_ns();
        idle.wait(started + 20U * kMs);
        CHECK(clock.monotonic_ns() - started >= 15U * kMs);
    }

    // Two open sockets beside the slot wait in one host wait, with and without another source, and a datagram on the
    // second or on the other source ends it.
    UdpSocket second = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket other = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    DatagramSocket* const three[] = {&first, &slot, &second};
    const SocketSet trio{ConstSpan<DatagramSocket*>(three)};
    u32 also_ready = ~0U;
    const u64 other_handle = other.wait_handle();
    const ConstSpan<u64> also(&other_handle, 1U);
    started = clock.monotonic_ns();
    CHECK_FALSE(trio.wait_readable(20U * kMs));
    CHECK_FALSE(trio.wait_readable(20U * kMs, also, also_ready));
    CHECK(also_ready == 0U);
    CHECK(clock.monotonic_ns() - started >= 30U * kMs);
    const u8 noise[1] = {0U};
    const OutgoingDatagram to_other{ConstSpan<u8>(noise, 1U), other.local_endpoint()};
    REQUIRE(client.send(ConstSpan<OutgoingDatagram>(&to_other, 1U)).count == 1U);
    CHECK(trio.wait_readable(10U * kSecond, also, also_ready));
    CHECK(also_ready == 1U);
    const OutgoingDatagram to_second{ConstSpan<u8>(noise, 1U), second.local_endpoint()};
    REQUIRE(client.send(ConstSpan<OutgoingDatagram>(&to_second, 1U)).count == 1U);
    CHECK(trio.wait_readable(10U * kSecond));

    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 16U);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    RecordingHandler handler(routes);
    IoLoop loop(allocator, set, clock, ingress, handler, IoLoopConfig{});
    REQUIRE(loop.ready());
    (void)loop.poll();
    CHECK(loop.counters().receive_errors == 0U);

    // Opened in place: a datagram there ends the set's wait, and the loop answers it from that socket.
    slot = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    const Datagram probe = unsupported_version();
    const OutgoingDatagram outgoing{probe.view(), slot.local_endpoint()};
    REQUIRE(client.send(ConstSpan<OutgoingDatagram>(&outgoing, 1U)).count == 1U);
    CHECK(set.wait_readable(10U * kSecond));
    for (int turn = 0; turn < 100 && loop.counters().answers_sent == 0U; ++turn)
    {
        (void)loop.poll();
        (void)set.wait_readable(10U * kMs);
    }
    CHECK(loop.counters().sockets_opened == 1U);
    REQUIRE(loop.counters().answers_sent == 1U);
    REQUIRE(client.wait_readable(10U * kSecond));
    u8 storage[kDatagramBytes] = {};
    ReceivedDatagram answer;
    answer.storage = Span<u8>(storage, sizeof(storage));
    REQUIRE(client.receive(Span<ReceivedDatagram>(&answer, 1U)).count == 1U);
    CHECK(answer.peer == slot.local_endpoint());
    CHECK(loop.counters().receive_errors == 0U);
}

TEST_CASE("A loop's wait also ends at its reachability layer's own wait handle, which it then wakes, beside one real "
          "socket, two, or simulated ones",
          "[net][io-loop][ice-host][net-reach][host-watch]")
{
    // Fresh sockets for each step that expects no wake: a Windows socket's event may wake a wait once after its
    // datagram was taken (udp.hpp).
    const auto open = []
    {
        UdpOptions options;
        options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
        SocketError error = SocketError::Failed;
        UdpSocket socket = UdpSocket::open(options, error);
        REQUIRE(error == SocketError::None);
        return socket;
    };
    UdpSocket client = open();
    static const u8 kNoise[1] = {0U};
    const auto poke = [&](const UdpSocket& to)
    {
        const OutgoingDatagram datagram{ConstSpan<u8>(kNoise, 1U), to.local_endpoint()};
        REQUIRE(client.send(ConstSpan<OutgoingDatagram>(&datagram, 1U)).count == 1U);
    };
    const HostClock clock;
    for (usize count = 1U; count <= 2U; ++count)
    {
        INFO("sockets: " << count);
        UdpSocket first = open();
        UdpSocket second = open();
        UdpSocket quiet = open();  // the handler's first source, never ready
        UdpSocket source = open(); // and its second: any waitable handle
        RecordingMultiplex multiplex;
        multiplex.handle = quiet.wait_handle();
        multiplex.other = source.wait_handle();
        REQUIRE(multiplex.handle != kNoWaitHandle);
        REQUIRE(multiplex.other != kNoWaitHandle);
        const u64 both[] = {multiplex.handle, multiplex.other};
        const ConstSpan<u64> sources(both, 2U);
        DatagramSocket* const sockets[] = {&first, &second};
        const SocketSet set{ConstSpan<DatagramSocket*>(sockets, count)};
        CountingAllocator allocator;
        ConnectionIdTable routes(allocator, 16U);
        HandshakeBuckets buckets(allocator, HandshakeRules{});
        Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
        RecordingHandler handler(routes);
        IoLoopConfig config;
        config.max_wait_ns = 30U * kSecond;
        config.multiplexed = (1U << count) - 1U;
        IoLoop loop(allocator, set, clock, ingress, handler, config, &multiplex);
        REQUIRE(loop.ready());

        // Nothing ready: each wait runs to its time and wakes nothing; a time already past waits for nothing.
        u32 also = ~0U;
        CHECK_FALSE(set.wait_readable(20U * kMs, sources, also));
        CHECK(also == 0U);
        u64 start = clock.monotonic_ns();
        loop.wait(start + 20U * kMs);
        CHECK(clock.monotonic_ns() - start >= 15U * kMs);
        loop.wait(0U);
        CHECK(multiplex.wakes == 0U);
        // A datagram on the set's last socket ends the wait without a wake.
        poke(count == 1U ? first : second);
        start = clock.monotonic_ns();
        loop.wait(start + 20U * kSecond);
        CHECK(clock.monotonic_ns() - start < 10U * kSecond);
        CHECK(multiplex.wakes == 0U);
        // The source ready: the set's wait says so, and the loop's ends at once and wakes the handler. The poked
        // socket's datagram is still unread and ends any wait at once, so the source's datagram is first waited for
        // on its handle alone: Apple's loopback delivers it after send() returns.
        poke(source);
        UdpSocket idle = open();
        u32 arrived = 0U;
        REQUIRE(SocketSet(idle).wait_readable(10U * kSecond, ConstSpan<u64>(&multiplex.other, 1U), arrived));
        REQUIRE(arrived == 1U);
        CHECK(set.wait_readable(10U * kSecond, sources, also));
        CHECK(also == 2U); // the second source alone
        const u64 skipped[] = {kNoWaitHandle, multiplex.other};
        CHECK(set.wait_readable(10U * kSecond, ConstSpan<u64>(skipped, 2U), also));
        CHECK(also == 2U); // a source left out keeps its place
        start = clock.monotonic_ns();
        loop.wait(start + 20U * kSecond);
        CHECK(clock.monotonic_ns() - start < 10U * kSecond);
        CHECK(multiplex.wakes == 1U);
        CHECK(multiplex.woken == 2U);
    }

    // Simulated sockets, which the host cannot wait on: the source is asked at each look of the slice.
    UdpSocket source = open();
    RecordingMultiplex multiplex;
    multiplex.handle = source.wait_handle();
    IoLoopConfig config;
    config.multiplexed = 3U;
    Rig rig(config, HandshakeRules{}, nullptr, 2U, &multiplex);
    rig.loop.wait(rig.clock.now + kSecond);
    CHECK(multiplex.wakes == 0U);
    rig.socket.waits = 0U;
    poke(source);
    UdpSocket idle = open();
    u32 arrived = 0U; // waited for on its handle alone: the source's own wait could arm a ring receive (udp.hpp)
    REQUIRE(SocketSet(idle).wait_readable(10U * kSecond, ConstSpan<u64>(&multiplex.handle, 1U), arrived));
    REQUIRE(arrived == 1U);
    rig.loop.wait(rig.clock.now + kSecond);
    CHECK(multiplex.wakes == 1U);
    CHECK(multiplex.woken == 1U);
    CHECK(rig.socket.waits == 1U); // asked once without waiting, then the source answered
}

TEST_CASE("The host clock runs forward and reads the Unix time", "[net][io-loop]")
{
    const HostClock clock;
    const u64 first = clock.monotonic_ns();
    const u64 second = clock.monotonic_ns();
    CHECK(second >= first);
    CHECK(clock.unix_seconds() > 1735689600U); // after 2025-01-01
}

TEST_CASE("A loop on a real UDP socket answers an unsupported version on the loopback", "[net][io-loop]")
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    options.receive_buffer_bytes = 1U << 20U;
    options.send_buffer_bytes = 1U << 20U;
    SocketError error = SocketError::Failed;
    UdpSocket server = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);

    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 16U);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    RecordingHandler handler(routes);
    const HostClock clock;
    IoLoop loop(allocator, server, clock, ingress, handler, IoLoopConfig{});
    REQUIRE(loop.ready());

    const Datagram probe = unsupported_version();
    const OutgoingDatagram outgoing{probe.view(), server.local_endpoint()};
    REQUIRE(client.send(ConstSpan<OutgoingDatagram>(&outgoing, 1U)).count == 1U);
    REQUIRE(server.wait_readable(2U * kSecond));
    (void)loop.poll();
    CHECK(loop.counters().answers_sent == 1U);

    REQUIRE(client.wait_readable(2U * kSecond));
    u8 storage[kDatagramBytes] = {};
    ReceivedDatagram slot;
    slot.storage = Span<u8>(storage);
    REQUIRE(client.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U);
    CHECK(slot.peer == server.local_endpoint());
    QuicHeader read;
    REQUIRE(parse_quic_header(view_of(storage, slot.size), 16U, read) == QuicHeaderError::None);
    CHECK(read.type == QuicPacketType::VersionNegotiation);
    CHECK(same(read.dcid, view_of(kScid, 4U)));
    CHECK(same(read.scid, view_of(kDcid, 8U)));
}

TEST_CASE("A multiplexed socket hands STUN to the reachability layer before any admission stage, takes QUIC on and "
          "drops every other protocol",
          "[net][io-loop][ice-host][net-reach]")
{
    // RFC 9443 section 3 on socket 0; socket 1 carries QUIC alone. A server holding a reset key answers short headers
    // for no connection, so a STUN datagram that reached the ingress would draw one.
    crd::crypto::QuicResetKey reset;
    REQUIRE(reset.generate() == CryptoError::None);
    RecordingMultiplex multiplex;
    IoLoopConfig config;
    config.multiplexed = 1U;
    Rig rig(config, HandshakeRules{}, &reset, 2U, &multiplex);
    usize quic = 0U;
    usize stun = 0U;
    const auto reached = [&rig] { return rig.handler.unrouted + rig.handler.routes + rig.handler.admits; };
    // Every datagram the ingress classifies is counted once: a drop of some reason or an action.
    const auto classified = [&rig]
    {
        const IngressCounters& counted = rig.ingress.counters();
        u64 total = counted.routed + counted.admitted + counted.retries + counted.negotiations + counted.early;
        for (const u64 drops : counted.drops)
        {
            total += drops;
        }
        return total + rig.handler.unrouted;
    };
    for (u32 first = 0U; first < 256U; ++first)
    {
        Datagram datagram = short_packet(view_of(kDcid, 8U), 64U);
        datagram.bytes[0] = static_cast<u8>(first);
        const u64 handed = classified();
        const u64 dropped = rig.loop.counters().foreign;
        rig.socket.deliver(datagram, kClient);
        static_cast<void>(rig.loop.poll());
        const u64 now_handed = classified();
        if (first <= 3U)
        {
            CHECK(multiplex.stuns == ++stun);
            CHECK(now_handed == handed);
            CHECK(rig.loop.counters().foreign == dropped);
            CHECK(rig.socket.sent_count == 0U); // nothing answered it
        }
        else if ((first >= 64U && first <= 127U) || first >= 192U)
        {
            ++quic;
            CHECK(now_handed > handed);
            CHECK(rig.loop.counters().foreign == dropped);
        }
        else
        {
            CHECK(now_handed == handed);
            CHECK(rig.loop.counters().foreign == dropped + 1U);
        }
    }
    CHECK(stun == 4U);
    CHECK(quic == 128U);
    CHECK(rig.loop.counters().multiplexed == 4U);
    CHECK(rig.loop.counters().foreign == 124U); // 4 to 63 (ZRTP, DTLS) and 128 to 191 (RTP); 64 to 79 is QUIC's here
    CHECK(multiplex.first[0] == 0U);
    CHECK(multiplex.first[3] == 3U);
    CHECK(multiplex.size[2] == 64U);
    CHECK(multiplex.socket[1] == 0U);

    // The same STUN byte on the socket that is not shared is QUIC's to judge, as before: a short header for no
    // connection, answered with a stateless reset, as it would have been on socket 0 without the demultiplexing.
    Datagram stun_like = short_packet(view_of(kDcid, 8U), 64U);
    stun_like.bytes[0] = 0x01U;
    const usize before = reached();
    rig.second.deliver(stun_like, kClient);
    static_cast<void>(rig.loop.poll());
    CHECK(multiplex.stuns == 4U);
    CHECK(reached() == before + 1U);
    CHECK(rig.handler.last_socket == 1U);
    CHECK(rig.second.sent_count == 1U);
}

TEST_CASE("A datagram of no connection from the multiplex handler's TURN server on a shared socket draws no stateless "
          "reset, which anyone else's and one on a socket QUIC holds alone still do",
          "[net][io-loop][ice-host][net-reach][relayed-quic]")
{
    // Channel data its server sent before an allocation ended reaches QUIC as a short header for no connection: a
    // reset to the server is never a TURN server's to read, and its first byte may read as channel data there.
    crd::crypto::QuicResetKey reset;
    REQUIRE(reset.generate() == CryptoError::None);
    RecordingMultiplex multiplex;
    multiplex.server = Endpoint{IpAddress::v4(192, 0, 2, 20), 3478U};
    IoLoopConfig config;
    config.multiplexed = 1U;
    Rig rig(config, HandshakeRules{}, &reset, 2U, &multiplex);
    Datagram late = short_packet(view_of(kDcid, 8U), 64U);
    late.bytes[0] = 0x40U; // channel 0x4000's first byte, a short header's too
    rig.socket.deliver(late, multiplex.server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.handler.unrouted == 1U);
    CHECK(rig.socket.sent_count == 0U);
    CHECK(rig.loop.counters().turn_unanswered == 1U);
    CHECK(rig.ingress.counters().resets == 0U);
    // A peer's is answered on the shared socket, and the server's on the socket QUIC holds alone.
    rig.socket.deliver(late, kClient);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.socket.sent_count == 1U);
    rig.second.deliver(late, multiplex.server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.second.sent_count == 1U);
    CHECK(rig.loop.counters().turn_unanswered == 1U);
    CHECK(rig.handler.unrouted == 3U);
    CHECK(rig.ingress.counters().resets == 2U);
}

TEST_CASE("Channel data is offered to the multiplex handler only on a socket it names, whole and 64 to 79, and is "
          "QUIC's unless the handler takes it",
          "[net][io-loop][ice-host][net-reach]")
{
    RecordingMultiplex multiplex;
    IoLoopConfig config;
    config.multiplexed = 3U;
    config.slot_bytes = 1200U; // a longer datagram is truncated
    Rig rig(config, HandshakeRules{}, nullptr, 2U, &multiplex);
    const auto quic = [&rig]
    {
        const IngressCounters& counted = rig.ingress.counters();
        u64 total = counted.routed + counted.admitted + counted.retries + counted.negotiations + counted.early;
        for (const u64 drops : counted.drops)
        {
            total += drops;
        }
        return total;
    };
    const auto every_first = [&](VirtualSocket& socket)
    {
        for (u32 first = 64U; first < 128U; ++first)
        {
            Datagram datagram = short_packet(view_of(kDcid, 8U), 64U);
            datagram.bytes[0] = static_cast<u8>(first);
            socket.deliver(datagram, kClient);
            static_cast<void>(rig.loop.poll());
        }
    };
    // Named nowhere: never asked, all QUIC's.
    every_first(rig.socket);
    CHECK(multiplex.channel_calls == 0U);
    CHECK(quic() == 64U);
    // Socket 0 named, read after the handler's next call (its timers): asked for 64 to 79 there alone, the even ones
    // taken, the odd ones and 80 to 127 QUIC's.
    multiplex.channels = 1U;
    static_cast<void>(rig.loop.poll());
    every_first(rig.socket);
    CHECK(multiplex.channel_calls == 16U);
    CHECK(multiplex.channel_socket == 0U);
    CHECK(rig.loop.counters().channel_data == 8U);
    CHECK(quic() == 64U + 56U);
    every_first(rig.second); // multiplexed, not named
    CHECK(multiplex.channel_calls == 16U);
    CHECK(quic() == 64U + 56U + 64U);
    // A datagram cut short is never offered: QUIC's ingress drops it.
    Datagram longer = short_packet(view_of(kDcid, 8U), 1300U);
    longer.bytes[0] = 0x40U;
    rig.socket.deliver(longer, kClient);
    static_cast<void>(rig.loop.poll());
    CHECK(multiplex.channel_calls == 16U);
    CHECK(rig.loop.counters().channel_data == 8U);
    // No longer named: never asked again.
    multiplex.channels = 0U;
    static_cast<void>(rig.loop.poll());
    every_first(rig.socket);
    CHECK(multiplex.channel_calls == 16U);
    CHECK(rig.loop.counters().foreign == 0U);
    // The names are read after each call into the handler, within a turn's batch: a STUN datagram naming socket 0 has
    // the channel data after it offered, and channel data naming none has the next one stay QUIC's.
    Datagram stun = short_packet(view_of(kDcid, 8U), 64U);
    stun.bytes[0] = 0x00U;
    Datagram channel = short_packet(view_of(kDcid, 8U), 64U);
    channel.bytes[0] = 0x40U;
    multiplex.stun_names = 1U;
    multiplex.channel_names = 0U;
    rig.socket.deliver(stun, kClient);
    rig.socket.deliver(channel, kClient);
    rig.socket.deliver(channel, kClient);
    static_cast<void>(rig.loop.poll());
    CHECK(multiplex.channel_calls == 17U);
    CHECK(rig.loop.counters().channel_data == 9U);
}

// A peer's QUIC inside a TURN server's datagram: `prefix` bytes of channel data or STUN (first byte `first`) before it.
Datagram wrapped_in(const Datagram& inner, u8 first, usize prefix)
{
    Datagram out;
    REQUIRE(inner.size + prefix <= sizeof(out.bytes));
    out.bytes[0] = first;
    std::memcpy(out.bytes + prefix, inner.bytes, inner.size);
    out.size = inner.size + prefix;
    return out;
}

TEST_CASE("A peer's QUIC a TURN server relayed is handed on in place from its relayed socket, from channel data and a "
          "Data indication alike, and an answer to it goes back through the relay or nowhere",
          "[net][io-loop][ice-host][net-reach][relayed-quic]")
{
    HandshakeRules rules;
    rules.always_retry = false;
    RecordingMultiplex multiplex;
    TestPathRelay relay;
    multiplex.relay = &relay;
    multiplex.channels = 1U;
    IoLoopConfig config;
    config.multiplexed = 1U;
    Rig rig(config, rules, nullptr, 1U, &multiplex);
    static_cast<void>(rig.loop.poll()); // the handler's names read: socket 0 relays
    const Endpoint server = relay.server;
    const Endpoint peer{IpAddress::v4(198, 51, 100, 7), 6000U};
    multiplex.relay_peer = peer;

    // Channel data carrying a peer's Initial: admitted from the peer on the relayed socket, the header's 4 bytes off.
    multiplex.relay_skip = kTurnChannelHeaderBytes;
    rig.socket.deliver(wrapped_in(initial(kV1, view_of(kDcid, 8U), view_of(kScid, 4U)), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.handler.admits == 1U);
    CHECK(rig.handler.last_peer == peer);
    CHECK(rig.loop.counters().channel_data == 1U);
    CHECK(rig.loop.counters().relayed == 1U);
    // A routed connection's packet reaches it from the relayed socket, its QUIC bytes alone where the loop holds them.
    const u8 routed[16] = {0x2A, 0x2B, 0x2C};
    REQUIRE(rig.routes.insert(view_of(routed, 16U), 7U) == RouteError::None);
    rig.socket.deliver(wrapped_in(short_packet(view_of(routed, 16U), 64U), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    REQUIRE(rig.handler.routes == 1U);
    CHECK(rig.handler.last_socket == kFirstRelayedSocket);
    CHECK(rig.handler.route_bytes[0].size() == 64U);
    CHECK(rig.handler.route_ecn[0] == Ecn::Ect0);
    // A Data indication's (before the channel is bound) the same way, from STUN the handler unwraps.
    multiplex.relay_skip = 36U;
    rig.socket.deliver(wrapped_in(short_packet(view_of(routed, 16U), 64U), 0x00U, 36U), server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.handler.routes == 2U);
    CHECK(rig.handler.last_socket == kFirstRelayedSocket);
    CHECK(multiplex.stuns == 1U);
    CHECK(rig.loop.counters().relayed == 3U);

    // An unknown version's answer goes back through the relay: ChannelData to the server from socket 0, never to the
    // peer from the set's socket around the relay.
    multiplex.relay_skip = kTurnChannelHeaderBytes;
    rig.socket.deliver(wrapped_in(unsupported_version(), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    REQUIRE(rig.socket.sent_count == 1U);
    CHECK(rig.socket.sent[0].peer == server);
    CHECK(relay.last_peer == peer);
    TurnChannelData channel;
    REQUIRE(turn_read_channel_data(rig.socket.sent[0].datagram.view(), channel));
    CHECK(channel.channel == 0x4000U);
    QuicHeader read;
    REQUIRE(parse_quic_header(channel.data, 16U, read) == QuicHeaderError::None);
    CHECK(read.type == QuicPacketType::VersionNegotiation);
    CHECK(rig.loop.counters().answers_sent == 1U);
    // Before the channel is bound the relay sends it itself; with no allocation standing, or refused, it is dropped.
    relay.indicate = true;
    rig.socket.deliver(wrapped_in(unsupported_version(), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.socket.sent_count == 1U);
    CHECK(rig.loop.counters().answers_dropped == 0U);
    relay.indicate = false;
    relay.refuse = true;
    rig.socket.deliver(wrapped_in(unsupported_version(), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.loop.counters().answers_dropped == 1U);
    relay.refuse = false;
    relay.stands = false;
    rig.socket.deliver(wrapped_in(unsupported_version(), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.loop.counters().answers_dropped == 2U);
    CHECK(relay.wraps == 3U); // never asked once no allocation stands
    CHECK(rig.socket.sent_count == 1U);

    // A handler naming bytes outside the datagram, or a socket that is no relayed one, hands nothing on.
    static constexpr u8 kElsewhere[64] = {0x41U};
    multiplex.relay_bytes = ConstSpan<u8>(kElsewhere);
    rig.socket.deliver(wrapped_in(short_packet(view_of(routed, 16U), 64U), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    multiplex.relay_bytes = {};
    multiplex.relay_socket = 0U;
    rig.socket.deliver(wrapped_in(short_packet(view_of(routed, 16U), 64U), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    multiplex.relay_socket = kFirstRelayedSocket + kMaxRelayedSockets;
    rig.socket.deliver(wrapped_in(short_packet(view_of(routed, 16U), 64U), 0x40U, 4U), server);
    static_cast<void>(rig.loop.poll());
    CHECK(rig.loop.counters().foreign == 3U);
    CHECK(rig.handler.routes == 2U);
    CHECK(rig.loop.counters().relayed == 7U); // the seven admitted, routed or answered above, none of these three
}

TEST_CASE("A multiplexed socket drops STUN cut short, splits a train into whole STUN datagrams, and a turn waits for "
          "the earlier of both handlers' timers",
          "[net][io-loop][ice-host][net-reach]")
{
    RecordingMultiplex multiplex;
    IoLoopConfig config;
    config.multiplexed = 1U;
    config.slot_bytes = 1200U;
    Rig rig(config, HandshakeRules{}, nullptr, 1U, &multiplex);
    Datagram cut;
    cut.size = 1300U; // past slot_bytes: read cut short, so never handed on as STUN
    rig.socket.deliver(cut, kClient);
    static_cast<void>(rig.loop.poll());
    CHECK(multiplex.stuns == 0U);
    CHECK(rig.loop.counters().stun_cut == 1U);
    CHECK(rig.loop.counters().foreign == 0U);

    rig.handler.next_timer = 9U * kMs;
    multiplex.next_timer = 7U * kMs;
    CHECK(rig.loop.poll() == rig.clock.now + 7U * kMs);
    multiplex.next_timer = 11U * kMs;
    CHECK(rig.loop.poll() == rig.clock.now + 9U * kMs);
    CHECK(multiplex.timer_calls == 3U);

    // A coalescing host's train of three STUN datagrams reaches the handler one whole datagram at a time.
    VirtualSocket coalescing;
    coalescing.offers.coalesced_receive = true;
    IoLoop trains(rig.allocator, coalescing, rig.clock, rig.ingress, rig.handler, config, &multiplex);
    REQUIRE(trains.ready());
    u8 train[300] = {};
    train[100] = 0x01U;
    coalescing.deliver_train(ConstSpan<u8>(train), 100U, kClient);
    static_cast<void>(trains.poll());
    CHECK(multiplex.stuns == 3U);
    CHECK(multiplex.first[1] == 0x01U);
    CHECK(multiplex.size[2] == 100U);
    CHECK(trains.counters().trains == 1U);
}

TEST_CASE("A loop refuses a multiplexed socket it lacks, one with no handler, and a handler that greases the QUIC bit",
          "[net][io-loop][ice-host][net-reach]")
{
    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 4U);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    Ingress ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    VirtualSocket socket;
    TestClock clock;
    RecordingHandler handler(routes);
    RecordingMultiplex multiplex;
    IoLoopConfig config;
    config.multiplexed = 1U;
    CHECK(IoLoop(allocator, socket, clock, ingress, handler, config, &multiplex).ready());
    CHECK_FALSE(IoLoop(allocator, socket, clock, ingress, handler, config, nullptr).ready());
    config.multiplexed = 2U; // a set of one socket
    CHECK_FALSE(IoLoop(allocator, socket, clock, ingress, handler, config, &multiplex).ready());
    config.multiplexed = 1U;
    handler.greases = true; // RFC 9443 section 3: no grease_quic_bit beside STUN
    CHECK_FALSE(IoLoop(allocator, socket, clock, ingress, handler, config, &multiplex).ready());
    config.multiplexed = 0U; // a socket that carries QUIC alone may grease
    CHECK(IoLoop(allocator, socket, clock, ingress, handler, config, &multiplex).ready());
    CHECK(IoLoop(allocator, socket, clock, ingress, handler, config).ready());
}

} // namespace
