// crd-net -- a QUIC connection under congestion control and pacing (NET-PATH; docs/design/network-foundation.md#
// congestion): a bulk transfer whose bytes in flight never pass the window as it grows, a live swap of the controller
// half way that keeps the window, the pacer holding a window with room and its release time a timer that frees it,
// a window that holds data back while ACK-only packets still go, transfers over paths that lose, duplicate and
// reorder with reductions made and the bytes intact, and policies out of range refused. And ECN (#ecn): a path that
// carries it validated in the handshake and marked from then on, CE marks reducing the window without a loss at most
// once a round trip, paths that bleach, re-mark or drop marked packets failing validation while the data arrives
// unmarked, validation holding over lossy, duplicating, reordering paths, and a policy that marks none. And Prague
// (#prague): ECT(1) marked and validated, its codepoint following a live swap both ways, ECT(1) re-marked as ECT(0)
// failing validation, and a transfer through a DualQ bottleneck's L4S step that keeps the queue near its 1 ms step
// at a full link, where CUBIC's ECT(0) fills the classic drop-tail queue. And SCReAM v2 (#scream): a transfer through a
// deep drop-tail queue held near its delay target at a full link, where CUBIC fills it, and ECT(1) in L4S mode. And
// GCC (#gcc): with no receive timestamps, each ACK frame's RTT sample less the ACK delay drives its delay trend, and a
// transfer through a deep drop-tail queue reaches the link from 288 kbit/s and backs off, where CUBIC fills it; with
// receive timestamps (#receive-timestamps) the peer's arrival times drive it the same way. Its probes (#gcc-probing)
// fill their clusters with padding where a media source has too little and find the path past the source's rate,
// from ACK frames alone or from receive timestamps. Receive timestamps are reported only when both ends ask for
// them, and hold over paths that lose, duplicate and reorder. And paths (#migration): transfers both ways follow a NAT
// rebinding and an address change over lossy, duplicating, reordering paths. And a client's own migration: its
// refusals, a probe that moves nothing, a move the server follows that restarts the path's state and leaves the old
// path, a move without probing whose old network goes at once over lossy paths, a socket that reaches nothing
// reverting to the path before it, and moves one after another on the IDs each leaves. And the server's preferred
// address (#migration, RFC 9000 section 9.6): followed once validated, the server moving only once it validated the
// client's path there and then dropping its first socket's datagrams; an unreachable one failing; a client moving
// only when told, disable_active_migration closing the handshake address alone; a client that moved first validating
// it from its new socket; transfers both ways over hostile paths; and the configurations, families and forms. And
// scheduled handovers (#handover) over a LEO link: CUBIC, BBR, SCReAM and GCC through them with the schedule, without
// it and with a wrong one; persistent congestion inside and past the guards; reordered covered packets undoing no
// genuine reduction; no path MTU probe while covered; refusals, and the schedule cleared by a move.

#include "ingress_fixture.hpp"
#include "quic_connection_fixture.hpp"
#include "quic_stream_fixture.hpp"

#include <crd/net/quic_connection.hpp>
#include <crd/net/udp.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstring>
#include <memory>
#include <ostream>
#include <utility>

namespace
{
using crd::i64;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::crypto;
using namespace crd::net;
using namespace crd::net::testing;

constexpr u8 kClientCid[8] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7};
constexpr u8 kInitialDcid[8] = {0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7};
constexpr u64 kStream = 0U; // the client's first bidirectional stream
// The Pair's `ack_frequency` that follows the engine's default: both ends ask, or neither.
constexpr u32 kAskingByDefault = kAsksByDefault ? 3U : 0U;

// The sent-packet storage and frame ledger each end holds in flight (the suite's unless a case names its own).
struct Storage
{
    u32 packets = 1024U;
    u32 frames = 4096U;
};

// A stream's receive window: the first one granted and its tuned maximum, the receive buffer's limit; its send
// buffer's limit with that limit's tuned maximum (0: fixed); and the connection's window, fixed.
struct Windows
{
    u32 first = 1U << 20U;
    u32 most = 1U << 20U;
    u32 send = 1U << 20U;
    u32 send_most = 0U;
    u32 connection = 1U << 22U;
};

QuicConnectionConfig bulk_config(QuicSide side, const Identity& identity, usize seed, Storage storage = {},
                                 Windows windows = {})
{
    QuicConnectionConfig config = config_for(side, identity, QuicVersion::V1, seed);
    QuicStreamLimits& limits = config.streams;
    limits.peer_bidi = 1U;
    limits.local_bidi = 1U;
    limits.receive_bytes = windows.most;
    limits.send_bytes = windows.send;
    limits.send_max_bytes = windows.send_most;
    limits.stream_window = windows.first;
    limits.connection_window = windows.connection;
    limits.connection_max_window = windows.connection;
    config.sent_packets = storage.packets;
    config.sent_frames = storage.frames;
    return config;
}

// The client writes `total` bytes of the pattern on one stream without ending it; the server reads them. A writer
// `within_credit` never writes past the server's grants, so no data waits on credit and it owes no blocked frame.
struct Bulk
{
    QuicConnection& client;
    QuicConnection& server;
    u64 total = 0U;
    u64 written = 0U;
    u64 read = 0U;
    bool within_credit = false;

    bool step()
    {
        u64 until = total;
        if (within_credit)
        {
            const QuicStreamSet& set = client.streams();
            const u64 stream = set.send_credit(kStream);
            const u64 connection = set.connection_credit().limit();
            until = (stream < until) ? stream : until;
            until = (connection < until) ? connection : until;
        }
        if (written < until)
        {
            static_cast<void>(write_pattern(client.streams(), kStream, written, until, kStream, false));
        }
        QuicStreamEvent event;
        while (server.streams().poll(event))
        {
        }
        while (client.streams().poll(event))
        {
        }
        if (server.streams().recv_state(kStream) != QuicRecvState::None)
        {
            static_cast<void>(drain(server.streams(), kStream, read, kStream));
        }
        return read >= total;
    }
};

// The client's record of the packet in a short-header `datagram` it sent and no ACK frame acknowledged yet, found by
// its tag (the four bytes after the server's connection ID, as the connection takes them); null for none.
[[nodiscard]] const QuicSentPacket* client_record(const QuicConnection& client, ConstSpan<u8> datagram)
{
    static constexpr usize kTagAt = 1U + sizeof(kNetServerCid);
    u32 tag = 0U;
    if (datagram.size() < kTagAt + sizeof(tag) || (datagram[0] & 0x80U) != 0U)
    {
        return nullptr;
    }
    std::memcpy(&tag, datagram.data() + kTagAt, sizeof(tag));
    return client.recovery().unacknowledged(QuicSpace::Application, (tag == 0U) ? 1U : tag);
}

// Watches every client datagram: one whose packet went in flight never leaves the flight past the window once
// confirmed (no probe runs on these paths). The packet is the client's record of it (client_record): an ACK-only
// packet, in no flight, may leave while a loss's cut holds the window under what is in flight (BBR's
// inflight_shortterm), as RFC 9002 section 7 allows.
class WindowWatch final : public Filter
{
public:
    explicit WindowWatch(const QuicConnection& client) : m_client(client) {}

    bool drop(usize from, ConstSpan<u8> datagram) override
    {
        if (from == 0U && m_client.confirmed() && m_client.recovery().pto_count() == 0U)
        {
            const u64 in_flight = m_client.recovery().bytes_in_flight();
            const QuicSentPacket* const packet = client_record(m_client, datagram);
            unmatched += (packet == nullptr) ? 1U : 0U;
            over = over || (packet != nullptr && packet->in_flight && in_flight > m_client.congestion().window());
            peak = (in_flight > peak) ? in_flight : peak;
            const usize entries = m_client.recovery().held(QuicSpace::Application);
            held = (entries > held) ? entries : held;
            const usize size = m_client.recovery().storage_size(QuicSpace::Application);
            storage = (size > storage) ? size : storage;
        }
        return false;
    }

    bool over = false;
    usize unmatched = 0U; // datagrams whose packet the client holds no record of
    u64 peak = 0U;
    usize held = 0U;    // the most sent packets the Application space held (QuicRecovery::held())
    usize storage = 0U; // and its largest storage

private:
    const QuicConnection& m_client;
};

struct Pair
{
    Identity identity;
    CountingAllocator allocator;
    QuicConnection client;
    QuicConnection server;

    // The allocations of everything but the stream and CRYPTO buffers, which grow as their data needs them.
    [[nodiscard]] usize others() const
    {
        return allocator.calls() - client.buffer_allocations() - server.buffer_allocations();
    }
    std::unique_ptr<Net> net;

    // `client_times` and `server_times`: the receive timestamps each end asks for (0: none). `ack_frequency`: which
    // ends send min_ack_delay (draft-ietf-quic-ack-frequency-14), a bit each, the client's first (by default both or
    // neither, as the engine's default).
    // `datagrams`: both ends' DATAGRAM frames (none by default).
    explicit Pair(const CongestionPolicy& policy, usize seed = 0U, bool ecn = true, u64 client_times = 0U,
                  u64 server_times = 0U, Storage storage = {}, Windows windows = {},
                  u32 ack_frequency = kAskingByDefault, const QuicDatagramLimits& datagrams = {})
        : client(allocator, with(bulk_config(QuicSide::Client, identity, seed, storage, windows), policy, ecn,
                                 client_times, (ack_frequency & 1U) != 0U, datagrams)),
          server(allocator, with(bulk_config(QuicSide::Server, identity, seed + 1U, storage, windows), policy, ecn,
                                 server_times, (ack_frequency & 2U) != 0U, datagrams))
    {
        REQUIRE(client.ready());
        REQUIRE(server.ready());
        REQUIRE(client.connect(ConstSpan<u8>(kClientCid, sizeof(kClientCid)),
                               ConstSpan<u8>(kInitialDcid, sizeof(kInitialDcid)), kStartNs));
        net = std::make_unique<Net>(client, server);
        for (Path& path : net->path)
        {
            path.delay_ns = 25U * kMs;
        }
    }

    static QuicConnectionConfig with(QuicConnectionConfig config, const CongestionPolicy& policy, bool ecn, u64 times,
                                     bool ack_frequency, const QuicDatagramLimits& datagrams)
    {
        config.congestion = policy;
        config.datagrams = datagrams;
        config.ecn = ecn;
        config.parameters.max_receive_timestamps_per_ack = times;
        config.ack_frequency = ack_frequency;
        return config;
    }

    void confirm()
    {
        REQUIRE(net->run_until([&] { return client.confirmed() && server.confirmed(); }));
        open_stream();
    }

    // The client's bulk stream, once the handshake is confirmed.
    void open_stream()
    {
        u64 id = 0U;
        REQUIRE(client.streams().open(true, id) == QuicStreamError::None);
        REQUIRE(id == kStream);
    }
};

// DATAGRAM frames both ways: a queue of 256 full ones, and a receive queue the reader empties each 1 ms turn of a
// 1 Gbit/s link.
QuicDatagramLimits datagram_limits()
{
    QuicDatagramLimits limits;
    limits.max_frame_bytes = 1200U;
    limits.receive_bytes = 1U << 19U;
    limits.receive_count = 512U;
    limits.send_bytes = 1U << 19U;
    limits.send_count = 256U;
    return limits;
}

// The client fills its datagram queue with its largest payload; the server reads every one that arrived. Returns the
// payload bytes read.
usize queue_datagrams(Pair& pair)
{
    u8 payload[kDatagram] = {};
    QuicDatagrams& out = pair.client.datagrams();
    REQUIRE(out.max_payload() <= sizeof(payload));
    u64 id = 0U;
    while (out.queue(ConstSpan<u8>(payload, out.max_payload()), pair.net->now, id) == QuicDatagramError::None)
    {
    }
    usize read = 0U;
    ConstSpan<u8> held;
    while (pair.server.datagrams().peek(held))
    {
        read += held.size();
        pair.server.datagrams().pop();
    }
    return read;
}

constexpr u8 kResetKeys[2][kQuicResetKeyBytes] = {{0x71U, 0x01U}, {0x72U, 0x02U}};

// An end's connection IDs, routed by a table of its own: the IDs a move takes come from here.
struct Ids
{
    ConnectionIdTable routes;
    QuicResetKey key;
    QuicRoutedIds ids;

    Ids(CountingAllocator& allocator, u32 index, ConstSpan<u8> sequence0)
        : routes(allocator, 64U), ids(routes, key, index)
    {
        REQUIRE(key.init(ConstSpan<u8>(kResetKeys[index])) == CryptoError::None);
        REQUIRE(routes.insert(sequence0, index) == RouteError::None);
    }
};

constexpr Endpoint kServerAt{IpAddress::v4(192, 0, 2, 1), 443U};
constexpr Endpoint kPreferredAt{IpAddress::v4(192, 0, 2, 80), 4433U};

// What a Hosted server offers as its preferred address (RFC 9000 section 9.6), on its socket 1, and whether its client
// follows it by itself.
enum class Preferred : u8
{
    None,
    Follow,      // an IPv4 address, followed
    Manual,      // an IPv4 address the client moves to only when told
    V6Only,      // an IPv6 address, which an IPv4 client never follows by itself
    Mapped,      // an IPv4 address, followed by a client whose server address is IPv4-mapped
    OpenedThere, // offered, but the connection opened on that socket: none is sent
    Unbound,     // offered to a client whose path names no server address: it has none to move from
};

[[nodiscard]] Endpoint mapped(const Endpoint& at)
{
    return Endpoint{at.address.mapped(), at.port};
}

// A client and a server that issue connection IDs, on paths that follow the client's sockets.
struct Hosted
{
    Identity identity;
    CountingAllocator allocator;
    Ids client_ids{allocator, 0U, ConstSpan<u8>(kClientCid, sizeof(kClientCid))};
    Ids server_ids{allocator, 1U, ConstSpan<u8>(kNetServerCid, sizeof(kNetServerCid))};
    QuicConnection client;
    QuicConnection server;
    std::unique_ptr<Net> net;

    // `pmtu` false: no path MTU search, whose probes a restarted path would send.
    // `id_limit`: each end's active_connection_id_limit, the other end's IDs it holds.
    explicit Hosted(usize seed = 0U, bool disable_migration = false, bool pmtu = true,
                    Preferred preferred = Preferred::None, u64 id_limit = kQuicDefaultActiveIdLimit)
        : client(allocator,
                 with(bulk_config(QuicSide::Client, identity, seed), client_ids, false, pmtu, preferred, id_limit)),
          server(allocator, with(bulk_config(QuicSide::Server, identity, seed + 1U), server_ids, disable_migration,
                                 pmtu, preferred, id_limit))
    {
        REQUIRE(client.ready());
        REQUIRE(server.ready());
        REQUIRE(client.connect(ConstSpan<u8>(kClientCid, sizeof(kClientCid)),
                               ConstSpan<u8>(kInitialDcid, sizeof(kInitialDcid)), kStartNs));
        net = std::make_unique<Net>(client, server);
        net->paths = true;
        net->socket_at[0] = Endpoint{IpAddress::v4(203, 0, 113, 9), 41000U};
        net->socket_at[1] = Endpoint{IpAddress::v4(192, 0, 2, 33), 42000U};
        net->socket_at[2] = Endpoint{IpAddress::v4(198, 51, 100, 7), 43000U};
        if (preferred != Preferred::None && preferred != Preferred::Unbound)
        {
            const bool v4_mapped = preferred == Preferred::Mapped;
            net->server_at[0] = v4_mapped ? mapped(kServerAt) : kServerAt;
            net->server_at[1] = v4_mapped ? mapped(kPreferredAt) : kPreferredAt;
            if (preferred == Preferred::V6Only)
            {
                net->server_at[1] = preferred_v6();
            }
        }
        for (Path& path : net->path)
        {
            path.delay_ns = 25U * kMs;
        }
    }

    static Endpoint preferred_v6()
    {
        constexpr u8 address[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80};
        return Endpoint{IpAddress::v6(address), 4433U};
    }

    static QuicConnectionConfig with(QuicConnectionConfig config, Ids& ids, bool disable_migration, bool pmtu,
                                     Preferred preferred, u64 id_limit)
    {
        config.ids = &ids.ids;
        config.path_mtu_discovery = pmtu;
        config.parameters.active_connection_id_limit = id_limit;
        if (config.side == QuicSide::Client)
        {
            // The server's address.
            config.path = QuicPath{0U, (preferred == Preferred::Mapped) ? mapped(kServerAt) : kServerAt};
            config.path = (preferred == Preferred::Unbound) ? QuicPath{} : config.path;
            config.follow_preferred_address = preferred != Preferred::Manual;
        }
        else if (preferred != Preferred::None)
        {
            QuicPreferredAddress& address = config.parameters.preferred_address;
            config.parameters.has_preferred_address = true;
            config.preferred_socket = 1U;
            config.path.socket = (preferred == Preferred::OpenedThere) ? 1U : 0U;
            if (preferred == Preferred::V6Only)
            {
                std::memcpy(address.ipv6, preferred_v6().address.bytes, 16U);
                address.ipv6_port = preferred_v6().port;
            }
            else
            {
                std::memcpy(address.ipv4, kPreferredAt.address.bytes, 4U);
                address.ipv4_port = kPreferredAt.port;
            }
        }
        config.parameters.disable_active_migration = disable_migration;
        return config;
    }

    // Confirmed, the stream open, and each end's spare connection IDs given.
    void confirm()
    {
        REQUIRE(net->run_until([&] { return client.confirmed() && server.confirmed(); }));
        net->advance(net->now + 200U * kMs);
        u64 id = 0U;
        REQUIRE(client.streams().open(true, id) == QuicStreamError::None);
        REQUIRE(id == kStream);
    }

    // The client's path from its socket `socket` to the server.
    [[nodiscard]] QuicPath socket(u32 socket) const { return QuicPath{socket, client.path().peer}; }

    // Whether the server still checks a path other than its active one's address (RFC 9000 section 9.3.3).
    [[nodiscard]] bool checking_left() const
    {
        const QuicPaths& paths = server.paths();
        bool checking = false;
        for (usize index = 0U; index < kQuicMaxPaths; ++index)
        {
            checking = checking || (paths.used(index) && !(paths.path(index).peer == server.path().peer) &&
                                    paths.validating(index));
        }
        return checking;
    }
};

} // namespace

TEST_CASE("QUIC congestion: bytes in flight stay inside a growing window, and a live swap keeps it",
          "[net][net-path][quic-connection]")
{
    Pair pair(CongestionPolicy{});
    WindowWatch watch(pair.client);
    pair.net->filter = &watch;
    pair.confirm();
    // The handshake did not fill the window, so it did not grow (RFC 9002 section 7.8).
    CHECK(pair.client.congestion().window() == 12000U);
    CHECK(pair.client.congestion().algorithm() == CongestionAlgorithm::Cubic);

    Bulk bulk{pair.client, pair.server, 1U << 18U};
    REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }));
    const CongestionState half = pair.client.congestion().state();
    CHECK(half.window > 4U * 12000U); // slow start doubled it each round trip
    CongestionPolicy invalid;
    invalid.minimum_packets = 0U;
    CHECK_FALSE(pair.client.set_congestion(invalid));
    CHECK(pair.client.congestion().algorithm() == CongestionAlgorithm::Cubic);
    CongestionPolicy reno;
    reno.algorithm = CongestionAlgorithm::NewReno;
    REQUIRE(pair.client.set_congestion(reno));
    CHECK(pair.client.congestion().algorithm() == CongestionAlgorithm::NewReno);
    CHECK(pair.client.congestion().window() == half.window);
    CHECK(pair.client.congestion().state().slow_start_threshold == half.slow_start_threshold);

    const usize allocations = pair.others();
    REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
    CHECK(pair.others() == allocations); // nothing allocated on the way but the streams' buffers, as they grew
    CHECK_FALSE(watch.over);
    CHECK(watch.unmatched == 0U);
    CHECK(watch.peak > 12000U);
    CHECK(pair.client.congestion().state().reductions == 0U);
    CHECK(pair.client.congestion().window() >= half.window);
}

TEST_CASE("QUIC congestion: a coupled NewReno's path joins the connection's coupling and a live swap keeps it exact",
          "[net][net-path][quic-connection][coupled]")
{
    CongestionPolicy coupled;
    coupled.algorithm = CongestionAlgorithm::NewReno;
    coupled.coupled = true;
    Pair pair(coupled);
    pair.confirm();
    CHECK(pair.client.coupling().members() == 1U);
    CHECK(pair.server.coupling().members() == 1U);
    Bulk bulk{pair.client, pair.server, 1U << 18U};
    REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }));
    REQUIRE(pair.client.set_congestion(CongestionPolicy{}));
    CHECK(pair.client.coupling().members() == 0U);
    const u64 window = pair.client.congestion().window();
    REQUIRE(pair.client.set_congestion(coupled));
    CHECK(pair.client.coupling().members() == 1U);
    CHECK(pair.client.congestion().window() == window);
    REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
    CHECK(bulk.read == bulk.total);
}

TEST_CASE("QUIC congestion: the pacer holds a window with room, and its release time is a timer that frees it",
          "[net][net-path][quic-connection]")
{
    Pair pair(CongestionPolicy{});
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 1U << 18U};
    REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
    // After an idle second everything is acknowledged and the burst is whole. More data, and the client sends at one
    // instant until it stops: the pacer, not the window, held it.
    pair.net->advance(pair.net->now + 1000U * kMs);
    REQUIRE(pair.client.recovery().bytes_in_flight() == 0U);
    const u64 window = pair.client.congestion().window();
    const u64 burst = pair.client.congestion().burst(pair.client.recovery().rtt());
    REQUIRE(window > 4U * burst);
    bulk.total += 1U << 17U;
    static_cast<void>(write_pattern(pair.client.streams(), kStream, bulk.written, bulk.total, kStream, false));
    const u64 now = pair.net->now;
    u64 sent = 0U;
    for (usize guard = 0U; guard < 1024U; ++guard)
    {
        u8 out[kDatagram];
        const usize size = pair.client.send(Span<u8>(out, sizeof(out)), now);
        if (size == 0U)
        {
            break;
        }
        sent += size;
    }
    CHECK(sent >= burst);
    CHECK(sent <= burst + kDatagram);
    CHECK(pair.client.recovery().bytes_in_flight() + burst < window);
    CHECK(pair.client.congestion().state().limited);
    const u64 release = pair.client.next_timer_ns();
    CHECK(release > now);
    CHECK(release <= now + pair.client.recovery().rtt().smoothed_ns); // a datagram's share of the RTT at most
    u8 out[kDatagram];
    CHECK(pair.client.send(Span<u8>(out, sizeof(out)), release - 1U) == 0U);
    pair.client.on_timeout(release);
    CHECK(pair.client.send(Span<u8>(out, sizeof(out)), release) != 0U);
    // That one ran the credit into debt: the next waits for it.
    CHECK(pair.client.send(Span<u8>(out, sizeof(out)), release) == 0U);
    CHECK(pair.client.next_timer_ns() > release);
}

TEST_CASE("QUIC congestion: a connection an executor serves once a turn measures the turn, and once a millisecond "
          "sends more than a train a turn, losing nothing where its window fits the path and no more than a finer host "
          "where it does not, and once a 60 Hz frame or a turn of half the round trip fills the link",
          "[net][net-path][quic-connection]")
{
    // The executor serves both ends once a turn (an event loop on a 1 ms timer, a game's 60 Hz frame): each turn's
    // arrivals and timers run at the turn, then everything due leaves. The turns' acknowledgements and paced sends
    // show the turn. At 1 ms over a 1 Gbit/s link with a 512 KiB queue, the bursts grow past a train (at most 65,507
    // bytes): the second half of the transfer moves more than 1.5 trains a turn, where one train a turn held it. A
    // window the path holds (250 KB in the link, 512 KiB queued) loses nothing; a 1 MiB one passes it, where CUBIC
    // probes the queue on any host, and the 1 ms host loses no more than one served every 50 us (before 2026-12-02,
    // credit told each half window held that flight to 848 KB: 50 drops, and no reduction).
    struct Transfer
    {
        u64 reductions = 0U;
        u64 drops = 0U;
        u64 rate = 0U;       // bytes a second over the transfer's second half
        u64 turn_ns = 0U;    // the client's measured host turn at the end
        u64 min_rtt_ns = 0U; // and its minimum RTT
        u64 widest = 0U;     // the path's widest burst at a turn's end, from the first turn its bound held it on
        u64 controller = 0U; // the controller's widest burst there
        u64 again = 0U;      // bytes a second over a second 16 MiB write after an idle (`Shape::again`)
        u64 again_lost = 0U; // and the datagrams the path dropped in it
        u64 idle_ns = 0U;    // the idle before it
        u64 first = 0U;      // datagrams the path dropped before the first reduction: the first slow start's
    };
    // `served`: the handshake runs at the turns too, not on exact timers first; `jitter`: each turn comes up to that
    // percent early or late (a fixed sequence).
    struct Shape
    {
        u64 turn_ns;
        u64 rate;
        u32 window;
        u64 delay_ns = kMs; // each way
        bool served = false;
        u64 jitter = 0U;
        bool again = false; // then idles 8 turns and a send quantum at least, and writes 16 MiB more
        CongestionPolicy policy{};
    };
    const auto transfer = [](const Shape& shape)
    {
        INFO("turn " << shape.turn_ns << ", window " << shape.window << ", delay " << shape.delay_ns << ", served "
                     << shape.served << ", jitter " << shape.jitter);
        Windows windows;
        windows.first = shape.window;
        windows.most = shape.window;
        Pair pair(shape.policy, 0U, true, 0U, 0U, Storage{}, windows);
        for (Path& path : pair.net->path)
        {
            path.delay_ns = shape.delay_ns;
        }
        pair.net->path[0].rate = shape.rate;
        pair.net->path[0].buffer = 524288U;
        const u64 turn_ns = shape.turn_ns;
        const u64 spread = turn_ns * shape.jitter / 100U;
        u64 sequence = 1U;
        u64 at = pair.net->now;
        Transfer out;
        bool bounded = false;
        const auto next = [&]
        {
            sequence = sequence * 6364136223846793005U + 1442695040888963407U; // Knuth's MMIX generator
            at += turn_ns - spread + (sequence >> 33U) % (2U * spread + 1U);
            const bool first = pair.client.congestion().state().reductions == 0U;
            pair.net->run_at(at);
            pair.net->flush();
            out.first = first ? pair.net->dropped[0] : out.first;
            const QuicRtt& rtt = pair.client.recovery().rtt();
            const u64 path_burst = pair.client.path_control().burst(rtt);
            const u64 controller = pair.client.congestion().burst(rtt);
            bounded = bounded || path_burst < controller;
            if (bounded)
            {
                out.widest = (path_burst > out.widest) ? path_burst : out.widest;
                out.controller = (controller > out.controller) ? controller : out.controller;
            }
        };
        if (!shape.served)
        {
            pair.confirm();
            at = pair.net->now;
        }
        else
        {
            for (usize turn = 0U; !(pair.client.confirmed() && pair.server.confirmed()); ++turn)
            {
                REQUIRE(turn < 64U);
                next();
            }
            pair.open_stream();
        }
        Bulk bulk{pair.client, pair.server, 32U << 20U};
        const u64 start = at;
        u64 half_at = 0U;
        u64 half_read = 0U;
        while (!bulk.step())
        {
            if (half_at == 0U && bulk.read >= bulk.total / 2U)
            {
                half_at = at;
                half_read = bulk.read;
            }
            next();
            REQUIRE(at - start < 60000U * kMs);
        }
        CHECK(pair.client.state() == QuicConnectionState::Established);
        // No path here corrupts or copies a datagram, and the fixture delivers a turn's arrivals in order
        // (take_due): every one the server reads opens.
        CHECK(pair.server.counters().packets_dropped == 0U);
        const CongestionState state = pair.client.congestion().state();
        if (turn_ns >= kMs && shape.jitter == 0U)
        {
            CHECK(state.host_turn_ns == turn_ns);
        }
        if (turn_ns == kMs && (shape.jitter == 0U || shape.policy.version >= 11U) &&
            shape.rate * 2U >= u64{kMaxUdpPayloadV4} * 3U * 1000U)
        {
            // More than a train a turn (a jittered turn under a millisecond held a version 10 host to one), where the
            // link drains that much a turn.
            const u64 turns = (at - half_at) / turn_ns;
            CHECK((bulk.read - half_read) * 2U >= turns * u64{kMaxUdpPayloadV4} * 3U);
        }
        out.reductions = state.reductions;
        out.drops = pair.net->dropped[0];
        out.rate = (bulk.read - half_read) * kNanosPerSecond / (at - half_at); // 32 MiB at most
        if (shape.again)
        {
            const u64 idle_from = at;
            for (usize turn = 0U; turn < 8U; ++turn)
            {
                next();
            }
            out.idle_ns = at - idle_from;
            const u64 again_at = at;
            const u64 again_read = bulk.read;
            bulk.total += 16U << 20U;
            while (!bulk.step())
            {
                next();
                REQUIRE(at - again_at < 60000U * kMs);
            }
            out.again = (bulk.read - again_read) * kNanosPerSecond / (at - again_at);
            out.again_lost = pair.net->dropped[0] - out.drops;
        }
        out.turn_ns = state.host_turn_ns;
        out.min_rtt_ns = pair.client.recovery().rtt().min_ns;
        return out;
    };
    static constexpr u64 kGigabit = 125000000U;
    // The window a path of that one-way delay holds: the link's round trip and the 512 KiB queue.
    static constexpr auto kHoldsAt = [](u64 delay_ns)
    {
        return static_cast<u32>((kGigabit * 2U * delay_ns / kNanosPerSecond + 524288U) / kQuicStreamChunk *
                                kQuicStreamChunk);
    };
    static constexpr u32 kHolds = kHoldsAt(kMs);
    const Transfer fits = transfer({kMs, kGigabit, kHolds});
    CHECK(fits.reductions == 0U);
    CHECK(fits.drops == 0U);
    // A host on a 1 ms timer whose turns come up to 5% early or late measures its shortest turn, under a millisecond
    // (952 to 997 us). Before version 11 that held it to one train a turn: 62.4 MB/s with either window, where an
    // exact millisecond moved 105.3 (the window fits) and 119.7 (1 MiB). From 11 a turn's whole datagrams that pass a
    // train are its burst, as on an exact millisecond (2026-12-04).
    // The exact host is pinned to one phase of its arrivals against its turns, and where the window fits that phase
    // is a cliff: one-way delays of 0.99 and 1.01 ms, with the windows they hold, move it 119.7 and 99.1 MB/s about
    // 105.3 at 1 ms. A turn 5% early or late moves an arrival up to 50 us against the turn that serves it, so the
    // jittered host is held to the exact hosts on paths 50 us shorter to 50 us longer, each with the window it holds
    // where the row's window fits (a trapezoid of five, 25 us apart). A transfer its window bounds moves the window a
    // loop, and the jitter averages the loop, not the rate: the reference is the phases' harmonic mean, met within 10%
    // (the jittered host's shortest turn and its phase's walk). HEAD (2026-12-06), where the window fits: 120.4, 120.2,
    // 105.3, 99.6 and 99.6 MB/s, a bound of 97.2 against the jittered 100.6 (90% of the exact host was 94.8); version
    // 10's 62.4 fails it. Swept over delays of 0.94 to 1.02 ms and the holds of 0.5 and 1.45 to 1.55 ms it holds at
    // every delay but 0.97, where the jittered host falls by itself (103.4 against the exact 120.2).
    for (const u32 window : {kHolds, 1U << 20U})
    {
        for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic})
        {
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            const Transfer exact = transfer({kMs, kGigabit, window, kMs, false, 0U, false, policy});
            const Transfer jittered = transfer({kMs, kGigabit, window, kMs, false, 5U, false, policy});
            u64 loop = 0U; // the phases' mean nanoseconds a byte, times 8 * 10^9
            for (const u64 step : {0U, 1U, 2U, 3U, 4U})
            {
                const u64 delay_ns = kMs - 50000U + step * 25000U;
                const u32 held = (window == kHolds) ? kHoldsAt(delay_ns) : window;
                const u64 rate = (step == 2U)
                                     ? exact.rate
                                     : transfer({kMs, kGigabit, held, delay_ns, false, 0U, false, policy}).rate;
                REQUIRE(rate != 0U);
                loop += ((step == 0U || step == 4U) ? 1U : 2U) * kNanosPerSecond * kNanosPerSecond / rate;
            }
            const u64 phases = 8U * kNanosPerSecond * kNanosPerSecond / loop;
            policy.version = 10U;
            const Transfer ten = transfer({kMs, kGigabit, window, kMs, false, 5U, false, policy});
            INFO("algorithm " << static_cast<int>(algorithm) << ", window " << window << ": exact " << exact.rate
                              << " bytes a second, " << exact.drops << " drops; the phases " << phases << "; jittered "
                              << jittered.rate << ", " << jittered.drops << " drops, turn " << jittered.turn_ns
                              << "; version 10 " << ten.rate);
            CHECK(jittered.turn_ns >= kMs * 95U / 100U);
            CHECK(jittered.turn_ns < kMs);
            CHECK(jittered.rate * 10U >= phases * 9U);
            CHECK(ten.rate * 10U < phases * 9U);
            CHECK(jittered.drops <= exact.drops);
            CHECK(jittered.reductions <= exact.reductions);
            CHECK(ten.rate * 3U < jittered.rate * 2U);
        }
    }
    // The same jittered 1 ms host at 100 Mbit/s: its shortest turn is under a send quantum, so Prague paces its own
    // 250 us bursts and HyStart ends its first slow start before the 512 KiB queue overflows (no drop), where NewReno's
    // proven trains a turn drop 93 before its first reduction. Prague bursting that turn as an exact millisecond's
    // (version 12's arm, measured 2026-12-04 and not landed) dropped 203 there: a turn burst may cost Prague's first
    // slow start no more than NewReno's. On the exact millisecond HyStart's 4 ms rise is met by NewReno (a round's
    // minimum of 10 ms against 6) and missed by Prague (rounds 1 to 2 ms apart until one of 21 ms overflows the
    // queue): 177 drops against 90, the carried slow-start item.
    {
        CongestionPolicy reno;
        reno.algorithm = CongestionAlgorithm::NewReno;
        CongestionPolicy prague;
        prague.algorithm = CongestionAlgorithm::Prague;
        const Transfer reno_jittered = transfer({kMs, 12500000U, 1U << 20U, kMs, false, 5U, false, reno});
        const Transfer prague_jittered = transfer({kMs, 12500000U, 1U << 20U, kMs, false, 5U, false, prague});
        INFO("100 Mbit/s, 1 ms 5% jittered: NewReno " << reno_jittered.first << " drops before its first reduction, "
                                                      << "Prague " << prague_jittered.first);
        CHECK(reno_jittered.first != 0U);
        CHECK(prague_jittered.first <= reno_jittered.first);
    }
    const Transfer coarse = transfer({kMs, kGigabit, 1U << 20U});
    const Transfer fine = transfer({50000U, kGigabit, 1U << 20U});
    INFO("1 ms: " << coarse.reductions << " reductions, " << coarse.drops << " drops; 50 us: " << fine.reductions
                  << ", " << fine.drops);
    CHECK(coarse.reductions <= fine.reductions);
    CHECK(coarse.drops <= fine.drops);
    // A game frame polls the transport at 60 Hz over a 2 ms path: each burst's acknowledgements come two frames later,
    // so a round holds two bursts and half the flight is one. The flight-burst bound, kept from a flight that ran dry
    // before the data was written, held each frame to the initial window: 7% of 100 Mbit/s. A turn of half the minimum
    // RTT or more keeps the controller's burst, which grows to the link's, as the controller's own
    // (test_congestion.cpp's 60 Hz rows: 90% of the link, a probe's drops and a few reductions as slow start finds the
    // 512 KiB queue): with the handshake on exact timers (a 2 ms minimum), served at the frames too (two frames), and
    // with frames 5% early or late. The smoothed RTT in place of the minimum held the first to 77%: a queue's delay
    // kept it just over two turns.
    struct Frames
    {
        bool served;
        u64 jitter;
    };
    // From version 17 the drain a frame's turn teaches is first read over two turns, not eight (133 ms, past the ten
    // turns the first slow start's trains took to fill the queue): on exact frames that slow start drops no more than
    // a host polled every 50 us on the same path (8 and 8 against 70; version 16 114 and 107), and with frames 5% early
    // or late, whose first reading comes inside its loss episode, no more than version 16 (99 against 138, 2026-12-06).
    // There version 17 lost its rate (11.78 MB/s against version 16's 11.92): a packet its lesson's turn sent, lost
    // after a cut, read as a probe's loss and the cap regrew a datagram a round; from version 18 it is judged by the
    // drain the lesson read and the rate is at least version 16's with drops at most version 17's (11.98, 99).
    const Transfer frame_fifty = transfer({50000U, 12500000U, 1U << 20U, kMs});
    CongestionPolicy sixteen;
    sixteen.version = 16U;
    const Transfer frame_sixteen = transfer({16666667U, 12500000U, 1U << 20U, kMs, true, 5U, false, sixteen});
    CongestionPolicy seventeen;
    seventeen.version = 17U;
    const Transfer frame_seventeen = transfer({16666667U, 12500000U, 1U << 20U, kMs, true, 5U, false, seventeen});
    for (const Frames frames : {Frames{false, 0U}, Frames{true, 0U}, Frames{true, 5U}})
    {
        const Transfer frame = transfer({16666667U, 12500000U, 1U << 20U, kMs, frames.served, frames.jitter});
        INFO("60 Hz, served " << frames.served << ", jitter " << frames.jitter << ": " << frame.rate
                              << " bytes a second, " << frame.reductions << " reductions, " << frame.drops << " drops, "
                              << frame.first << " in the first slow start; 50 us " << frame_fifty.first
                              << ", version 16 jittered " << frame_sixteen.first);
        CHECK(frame.rate * 10U >= 12500000U * 9U);
        CHECK(frame.reductions <= 8U);
        CHECK(frame.drops <= 1000U);
        CHECK(frame.first <= ((frames.jitter == 0U) ? frame_fifty.first : frame_sixteen.first));
        if (frames.jitter != 0U)
        {
            INFO("version 16 " << frame_sixteen.rate << " bytes a second, version 17 " << frame_seventeen.rate << " and "
                               << frame_seventeen.drops << " drops");
            CHECK(frame.rate >= frame_sixteen.rate);
            CHECK(frame.drops <= frame_seventeen.drops);
        }
    }
    // A host polling finer than a millisecond whose turn is half the minimum RTT or more locks the same way: a turn
    // every 500 us over a 100 us path held each turn to the initial window, 23% of 1 Gbit/s, and one every 50 us over
    // 40 us to 25% of 10 Gbit/s. Until a flight ran dry after the window or the pacer held it, the bound is the
    // handshake's, which says nothing of the data's flight: the controller's burst goes, which fills the link (96%).
    // A flight after idle (nothing acknowledged for a smoothed RTT, or a send quantum when shorter) is a new one the
    // same way: a second 16 MiB write after 8 idle turns met the bound the first one's tail left, half a flight of two
    // bursts (28.5 MB/s at 500 us; 285 MB/s at 50 us, whose 400 us idle is under a quantum). From version 11 a turn
    // whose bytes at the pacing rate pass a train is coarse, for the controller's burst and the path's bound alike
    // (congestion_turn_coarse): a 750 us host sent one train a turn under version 10, 83.5 MB/s, and a 500 us one whose
    // controller burst its turn kept a recovery's dry flight of two 41 KB bursts as its bound, 82.6 MB/s, until the
    // path read the turn as the controller does (2026-12-04). A 500 us host's turns 5% early or late too.
    // A coarse host's first slow start drops no more than one polled every 50 us over the same path drops before
    // its first reduction (194): its trains a turn outran the link, so the queue they left grew until a probe
    // overflowed it, where version 12 learnt that from the losses alone (750 us: 338). From version 13 the cap learns
    // what a turn drains (750 us: 130; 500 us 175 and 177, which read the handshake's Initial ACK gap of 9.6 us as
    // their turn for 3 ms under version 12: 163 and 164, 2026-12-06). A served 500 us host's turn drains under a train
    // and taught nothing before version 16 (207 drops; 132 from it, and 47 unserved).
    const Transfer fifty = transfer({50000U, kGigabit, 1U << 20U, 50000U});
    for (const Shape& shape : {Shape{500000U, kGigabit, 1U << 20U, 50000U, false, 0U, true},
                               Shape{500000U, kGigabit, 1U << 20U, 50000U, false, 5U, true},
                               Shape{750000U, kGigabit, 1U << 20U, 50000U, false, 0U, true},
                               Shape{500000U, kGigabit, 1U << 20U, 50000U, true, 0U, true},
                               Shape{500000U, kGigabit, 1U << 20U, 50000U, true, 5U, true},
                               Shape{750000U, kGigabit, 1U << 20U, 50000U, true, 0U, true},
                               Shape{50000U, 10U * kGigabit, 1U << 20U, 20000U, false, 0U, true}})
    {
        const Transfer polled = transfer(shape);
        INFO("turn " << shape.turn_ns << ", jitter " << shape.jitter << ", served " << shape.served << ": "
                     << polled.rate << " bytes a second, " << polled.reductions << " reductions, " << polled.drops
                     << " drops; again " << polled.again << ", " << polled.again_lost << " drops");
        CHECK(polled.turn_ns <= shape.turn_ns);
        CHECK(polled.turn_ns * 100U >= shape.turn_ns * (100U - shape.jitter));
        CHECK(2U * polled.turn_ns >= polled.min_rtt_ns);
        CHECK(polled.rate * 10U >= shape.rate * 9U);
        CHECK(polled.reductions <= 8U);
        CHECK(polled.drops <= 1000U);
        CHECK((polled.idle_ns < kCongestionSendQuantumNs) == (shape.turn_ns == 50000U)); // both sides of a quantum
        CHECK(polled.again * 10U >= shape.rate * 9U);
        CHECK(polled.again_lost <= 1000U);
        if (shape.rate == kGigabit)
        {
            INFO("first slow start: " << polled.first << " drops against the 50 us host's " << fifty.first);
            CHECK(polled.first <= fifty.first);
        }
    }
    // Version 15's served 500 us host, whose turn drains under a train, learns nothing from it.
    CongestionPolicy fifteen;
    fifteen.version = 15U;
    const Transfer untaught = transfer({500000U, kGigabit, 1U << 20U, 50000U, true, 0U, false, fifteen});
    INFO("version 15 served at 500 us: " << untaught.first << " drops in the first slow start");
    CHECK(untaught.first > fifty.first);
    CongestionPolicy ten;
    ten.version = 10U;
    const Transfer one_train = transfer({750000U, kGigabit, 1U << 20U, 50000U, false, 0U, false, ten});
    INFO("version 10 at 750 us: " << one_train.rate << " bytes a second");
    CHECK(one_train.rate * 4U < kGigabit * 3U);
    // Once one did (a fixed 64 KiB stream window that credit holds), a fine turn keeps the bound: the loopback board's
    // fixed windows, whose ends wake on each other's datagrams, moved 505 MiB a wall second without it against 693
    // (each end read both halves of the window in one wake and acknowledged once; from version 11 that board's 64 KiB
    // windows keep it, 447 against 450 MiB per CPU-second). Held to the bound (the path's burst under the
    // controller's), a 500 us host of version 10 moved 27.0 MB/s; from version 11 its turn passes a train at its
    // rate, so the controller's burst goes (32.8 MB/s, the window's credit a turn behind).
    const Transfer held = transfer({500000U, kGigabit, 65536U, 50000U, false, 0U, false, ten});
    CHECK(held.turn_ns == 500000U);
    CHECK(2U * held.turn_ns >= held.min_rtt_ns);
    CHECK(held.controller > held.widest);
    const Transfer lifted = transfer({500000U, kGigabit, 65536U, 50000U});
    INFO("64 KiB at 500 us: version 10 " << held.rate << ", 11 " << lifted.rate << " (widest " << lifted.widest
                                         << " of " << lifted.controller << ")");
    CHECK(lifted.turn_ns == 500000U);
    CHECK(lifted.widest == lifted.controller);
    CHECK(lifted.rate * 10U >= held.rate * 11U);
    CHECK(lifted.controller != 0U);
    // A finer one keeps it from version 11 too: a 200 us host whose turn at its rate stays within a train, its 32 KiB
    // window's flight bounded to 14,720 bytes a burst where its controller's is 24,000.
    const Transfer fine_held = transfer({200000U, kGigabit, 32768U, 50000U});
    INFO("32 KiB at 200 us: " << fine_held.rate << " (widest " << fine_held.widest << " of " << fine_held.controller
                              << ")");
    CHECK(fine_held.turn_ns == 200000U);
    CHECK(2U * fine_held.turn_ns >= fine_held.min_rtt_ns);
    CHECK(fine_held.controller > fine_held.widest);
    // Prague from version 10 measures the turn too, so the path keeps its burst on these hosts as theirs, and on a
    // coarse one its burst is theirs. A Prague of version 9 moved 0.94 MB/s at 60 Hz (the initial window a frame) and
    // 28.6 MB/s at 500 us. Its own 250 us bursts before the turn is measured prove no train, and the probe they had
    // marked out held version 10's frames to the initial window for good until such rounds forgot the train cap.
    CongestionPolicy prague;
    prague.algorithm = CongestionAlgorithm::Prague;
    const Transfer prague_fits = transfer(
        {kMs, kGigabit, kHolds, kMs, false, 0U, false, prague});
    CHECK(prague_fits.turn_ns == kMs);
    CHECK(prague_fits.reductions == 0U);
    CHECK(prague_fits.drops == 0U);
    const Transfer prague_frame = transfer({16666667U, 12500000U, 1U << 20U, kMs, false, 0U, false, prague});
    INFO("Prague 60 Hz: " << prague_frame.rate << " bytes a second, " << prague_frame.reductions << " reductions, "
                          << prague_frame.drops << " drops");
    CHECK(prague_frame.rate * 10U >= 12500000U * 9U);
    CHECK(prague_frame.reductions <= 8U);
    CHECK(prague_frame.drops <= 1000U);
    const Transfer prague_polled = transfer({500000U, kGigabit, 1U << 20U, 50000U, false, 0U, true, prague});
    INFO("Prague 500 us: " << prague_polled.rate << ", again " << prague_polled.again);
    CHECK(prague_polled.rate * 10U >= kGigabit * 9U);
    CHECK(prague_polled.again * 10U >= kGigabit * 9U);
    CHECK(prague_polled.drops + prague_polled.again_lost <= 1000U);
}

TEST_CASE("QUIC congestion: a full window holds data while ACK-only packets still go",
          "[net][net-path][quic-connection]")
{
    CongestionPolicy unpaced;
    unpaced.pacing = false;
    Pair pair(unpaced);
    pair.confirm();
    // Without acknowledgements the client sends its window and stops; no timer serves it.
    u64 written = 0U;
    static_cast<void>(write_pattern(pair.client.streams(), kStream, written, 1U << 16U, kStream, false));
    const u64 now = pair.net->now;
    u64 sent = 0U;
    for (usize guard = 0U; guard < 1024U; ++guard)
    {
        u8 out[kDatagram];
        const usize size = pair.client.send(Span<u8>(out, sizeof(out)), now);
        if (size == 0U)
        {
            break;
        }
        sent += size;
    }
    CHECK(sent != 0U);
    CHECK(sent <= 12000U);
    const u64 in_flight = pair.client.recovery().bytes_in_flight();
    REQUIRE(in_flight <= pair.client.congestion().window());
    CHECK(pair.client.congestion().window() - in_flight < 1200U); // less room than a datagram
    CHECK(pair.client.next_timer_ns() > now + kMs); // the loss timer, not a spin
    CHECK(pair.client.congestion().state().limited);
    // An ACK the client owes still goes: the server's PING arrives and the client answers it with the window full.
    pair.server.ping();
    u8 ping[kDatagram];
    const usize ping_bytes = pair.server.send(Span<u8>(ping, sizeof(ping)), now);
    REQUIRE(ping_bytes != 0U);
    pair.client.receive(Span<u8>(ping, ping_bytes), Ecn::NotEct, now);
    const u64 due = pair.client.next_timer_ns();
    REQUIRE(due < now + 30U * kMs); // the ACK's delay
    pair.client.on_timeout(due);
    u8 out[kDatagram];
    const usize ack = pair.client.send(Span<u8>(out, sizeof(out)), due);
    CHECK(ack != 0U);
    CHECK(ack < 200U); // an ACK, no data
}

TEST_CASE("QUIC congestion: transfers over paths that lose, duplicate and reorder reduce the window and arrive intact",
          "[net][net-path][quic-connection]")
{
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::Cubic, CongestionAlgorithm::NewReno, CongestionAlgorithm::Bbr})
    {
        for (u64 seed = 1U; seed <= 4U; ++seed)
        {
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            Pair pair(policy, seed);
            pair.net->rng.state = seed;
            for (Path& path : pair.net->path)
            {
                path.loss = 20U;
                path.duplicate = 10U;
                path.jitter_ns = 10U * kMs;
            }
            INFO("algorithm " << static_cast<u32>(algorithm) << " seed " << seed);
            pair.confirm();
            Bulk bulk{pair.client, pair.server, 1U << 18U};
            REQUIRE(pair.net->run_until([&] { return bulk.step(); }, 600000U * kMs));
            const CongestionState state = pair.client.congestion().state();
            // BBR's Startup probes through scattered losses: it leaves only past 2% lost in a round of six or more.
            CHECK((state.reductions > 0U || algorithm == CongestionAlgorithm::Bbr));
            CHECK(state.window >= ((algorithm == CongestionAlgorithm::Bbr) ? 4U : 2U) * 1200U);
            CHECK(pair.client.state() == QuicConnectionState::Established);
        }
    }
}

TEST_CASE("QUIC paths: transfers both ways follow a NAT rebinding and then an address change over paths that lose, "
          "duplicate and reorder, and arrive intact",
          "[net][net-path][quic-connection]")
{
    for (u64 seed = 1U; seed <= 3U; ++seed)
    {
        INFO("seed " << seed);
        Pair pair(CongestionPolicy{}, seed);
        Net& net = *pair.net;
        net.rng.state = seed;
        net.paths = true;
        for (Path& path : net.path)
        {
            path.loss = 20U;
            path.duplicate = 10U;
            path.jitter_ns = 10U * kMs;
        }
        pair.confirm();
        REQUIRE(pair.server.path().peer == net.client_at);
        // The client streams to the server and the server back on the same stream.
        constexpr u64 total = 1U << 19U;
        Bulk up{pair.client, pair.server, total};
        u64 down_written = 0U;
        u64 down_read = 0U;
        const auto step = [&]
        {
            const bool up_done = up.step();
            if (pair.server.streams().recv_state(kStream) != QuicRecvState::None && down_written < total)
            {
                static_cast<void>(write_pattern(pair.server.streams(), kStream, down_written, total, 7U, false));
            }
            if (pair.client.streams().recv_state(kStream) != QuicRecvState::None)
            {
                static_cast<void>(drain(pair.client.streams(), kStream, down_read, 7U));
            }
            return up_done && down_read >= total;
        };
        REQUIRE(net.run_until([&] { return step() || (up.read >= total / 3U && down_read >= total / 3U); },
                              600000U * kMs));
        // A NAT rebinding: the client's port changes and the old mapping is gone at once.
        net.client_at.port = 50001U;
        REQUIRE(net.run_until([&] { return step() || (up.read >= 2U * total / 3U && down_read >= 2U * total / 3U); },
                              600000U * kMs));
        CHECK(pair.server.path().peer == net.client_at);
        CHECK(pair.server.recovery().path_floor() == 0U); // only the port changed
        CHECK(pair.server.address_validated());
        const u64 rebound = pair.server.counters().migrations;
        CHECK(rebound >= 1U);
        // A move to another address: the server's congestion control and RTT estimate start again.
        net.client_at = Endpoint{IpAddress::v4(203, 0, 113, 5), 40000U};
        REQUIRE(net.run_until([&] { return step(); }, 600000U * kMs));
        CHECK(pair.server.path().peer == net.client_at);
        CHECK(pair.server.recovery().path_floor() != 0U);
        CHECK(pair.server.counters().migrations > rebound);
        CHECK(pair.server.counters().path_validations >= 1U);
        CHECK(pair.client.state() == QuicConnectionState::Established);
        CHECK(pair.server.state() == QuicConnectionState::Established);
        CHECK(net.misdirected != 0U); // the server's datagrams that still went the old way were lost, and recovered
    }
}

TEST_CASE("QUIC BBR: a transfer over a bottleneck finds its rate and round trip, queues little, stays in its window",
          "[net][net-path][quic-connection][bbr]")
{
    static constexpr u64 kRate = 2000000U;             // 16 Mbit/s
    static constexpr usize kBdp = kRate / 1000U * 50U; // the Pair's 50 ms round trip: 100 KB
    CongestionPolicy bbr;
    bbr.algorithm = CongestionAlgorithm::Bbr;
    Pair pair(bbr);
    pair.net->path[0].rate = kRate;
    pair.net->path[0].buffer = kBdp;
    WindowWatch watch(pair.client);
    pair.net->filter = &watch;
    pair.confirm();
    CHECK(pair.client.congestion().algorithm() == CongestionAlgorithm::Bbr);
    const u64 start = pair.net->now;
    Bulk bulk{pair.client, pair.server, 6U << 20U};
    REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }));
    const CongestionState half = pair.client.congestion().state();
    CHECK(half.bandwidth >= kRate * 90U / 100U);
    CHECK(half.bandwidth <= kRate * 105U / 100U);
    CHECK(half.min_rtt_ns >= 50U * kMs);
    CHECK(half.min_rtt_ns <= 52U * kMs);
    CHECK(half.phase != CongestionPhase::SlowStart);
    // A live swap to CUBIC and back keeps the window and the delivery the sampler holds.
    REQUIRE(pair.client.set_congestion(CongestionPolicy{}));
    CHECK(pair.client.congestion().window() == half.window);
    REQUIRE(pair.client.set_congestion(bbr));
    CHECK(pair.client.congestion().window() == half.window);
    CHECK(pair.client.delivery().delivered() > bulk.total / 2U);

    const usize allocations = pair.others();
    REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
    CHECK(pair.others() == allocations); // nothing allocated on the way but the streams' buffers, as they grew
    CHECK_FALSE(watch.over);
    CHECK(watch.unmatched == 0U);
    const u64 elapsed = pair.net->now - start;
    CHECK(bulk.total * 1000U * kMs / elapsed >= kRate * 85U / 100U); // the whole transfer, Startup included
    CHECK(pair.net->overflowed[0] * 50U <= pair.net->sent[0]);       // under 2% of datagrams overflowed the queue
    CHECK(pair.client.congestion().state().bandwidth >= kRate * 85U / 100U);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC congestion: the default sent-packet storage lets the window fill a long path, and a small one holds "
          "the flight to its packets",
          "[net][net-path][quic-connection]")
{
    // 50 Mbit/s over the Pair's 50 ms round trip: 312 KB in flight fill the link, about 215 full datagrams, where 128
    // packets of at most 1500 bytes carry under 192 KB a round trip (crd-net's earlier default, 2026-12-02). A queue of
    // half that keeps the wire under the Net's datagrams in flight.
    static constexpr u64 kRate = 6250000U;
    static constexpr u64 kBdp = kRate / 1000U * 50U;
    static constexpr u64 kOldFlight = 128U * 1500U;
    const QuicConnectionConfig defaults;
    CHECK(defaults.sent_packets == 0U);
    CHECK(defaults.sent_frames == 0U);
    CHECK(quic_sent_limits(defaults).packets == kQuicMaxSentPackets);
    CHECK(quic_sent_limits(defaults).frames == kQuicMaxSentFrames);
    for (const bool small : {false, true})
    {
        const Storage storage = small ? Storage{128U, 1024U} : Storage{defaults.sent_packets, defaults.sent_frames};
        INFO("sent_packets " << storage.packets);
        Pair pair(CongestionPolicy{}, 0U, true, 0U, 0U, storage);
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = kBdp / 2U;
        WindowWatch watch(pair.client);
        pair.net->filter = &watch;
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }));
        const u64 half_ns = pair.net->now;
        const u64 half_bytes = bulk.read;
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        const u64 rate = (bulk.read - half_bytes) * 1000U * kMs / (pair.net->now - half_ns); // the second half's
        CHECK(pair.client.state() == QuicConnectionState::Established);
        if (small)
        {
            CHECK(watch.peak <= (128U + 8U) * 1500U); // the storage, its reserve for ACK-only packets and probes
            CHECK(rate * 100U <= kRate * 65U); // 192 KB a round trip: 61% of the link
        }
        else
        {
            CHECK(watch.peak * 2U >= 3U * kOldFlight);
            CHECK(rate * 100U >= kRate * 90U);
        }
    }
}

TEST_CASE("QUIC congestion: a stream's receive window tunes from a small first window to what the path needs, and "
          "one held to its first window moves that window a round trip",
          "[net][net-path][quic-connection]")
{
    // 50 Mbit/s over the Pair's 50 ms round trip: 312 KB in flight fill the link, where a 64 KiB window carries 64 KiB
    // a round trip (21% of it). Tuned, the window doubles while its updates come within two round trips
    // (QuicReceiveWindow::take_update; msquic doubles while a quarter window drains within one, stream_recv.c), so it
    // passes the path's need and, at the link's rate, an update every half window stops it under four times that
    // before its last doubling: far below the 4 MiB it may reach, which is what tuning holds it to. Held to 64 KiB, the
    // rate is 64 KiB a round trip and no less: a block at an older limit, sent while the window's last update was on
    // its way, is owed what was read since (51% of it when ignored, the half-window updates alone).
    static constexpr u64 kRate = 6250000U;
    static constexpr u64 kBdp = kRate / 1000U * 50U;
    static constexpr u32 kFirst = 64U << 10U;
    for (const u32 most : {kFirst, 4U << 20U})
    {
        INFO("receive_bytes " << most);
        Pair pair(CongestionPolicy{}, 0U, true, 0U, 0U, Storage{}, Windows{kFirst, most});
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = kBdp / 2U;
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        u64 peak = 0U;
        const auto step = [&]
        {
            const u64 window = pair.server.streams().receive_window(kStream);
            peak = (window > peak) ? window : peak;
            return bulk.step();
        };
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || step(); }));
        const u64 half_ns = pair.net->now;
        const u64 half_bytes = bulk.read;
        REQUIRE(pair.net->run_until(step));
        const u64 rate = (bulk.read - half_bytes) * 1000U * kMs / (pair.net->now - half_ns); // the second half's
        CHECK(pair.client.state() == QuicConnectionState::Established);
        if (most == kFirst)
        {
            CHECK(peak == kFirst);
            CHECK(rate * 100U <= kRate * 25U);
            INFO("rate " << rate << " of " << u64{kFirst} * 20U);
            CHECK(rate * 100U >= u64{kFirst} * 20U * 85U); // 20 round trips a second; 90.4% read
        }
        else
        {
            CHECK(peak > kBdp);
            CHECK(peak <= 8U * kBdp);
            CHECK(rate * 100U >= kRate * 90U);
        }
    }
}

TEST_CASE("QUIC congestion: a stream's receive window tuned from 16 KiB over a deep buffer keeps the rate of a window "
          "that never holds the sender, in the same run",
          "[net][net-path][quic-connection]")
{
    // 10 Mbit/s over the Pair's 50 ms round trip (62.5 KB fill it) into a buffer of eight times that, CUBIC and
    // NewReno with HyStart++ (RFC 9406) and without: each run's window tuned from 16 KiB against one granted 16 MiB
    // at once, which never holds the sender on credit. The tuned window doubles about once a round trip while the
    // sender's slow start does, one step behind it, so the sender waits on credit at each step from 16 KiB to 512 KiB
    // (seven, each under the round trip the queue then holds, 50 to 110 ms): under 0.3 s of a transfer of about 7 s,
    // which is what the tuned run may lose (4%). Its window stops at the first doubling past four times what a round
    // trip reads, and a round trip reads at most the path and the full buffer (562.5 KB): 4 MiB at most.
    //
    // Measured on HEAD (2026-12-06; the receive-window item of NET-PATH's bulk gap): 98.0 to 98.1% of the reference's
    // rate, peak window 2 MiB. With HyStart++ the credit waits also delay its cautious phase: it starts at 1,648 ms
    // from a window 1.56 times the largest flight (370,652 against 237,100 bytes), where the reference starts at
    // 1,395 ms from 1.01 times (193,088 against 191,360), and its flight peaks at 717,635 bytes (106 and 128 drops)
    // against 565,248 to 568,192 (2 and 4). A first window of 256 KiB already starts it at 1.01 times. A receive
    // window that keeps ahead of the peer's slow start brings the tuned run's start to the reference's: that is the
    // rule its change must meet, the reference runs unchanged byte for byte.
    static constexpr u64 kRate = 1250000U;
    static constexpr u64 kBdp = kRate / 1000U * 50U;
    struct Run
    {
        u64 rate = 0U;
        u64 peak = 0U;
        u64 waits = 0U; // times the sender's fresh data waited on the server's credit
        u64 dropped = 0U;
        u64 cautious_window = 0U; // the window and the largest flight before it as HyStart++'s cautious phase began
        u64 cautious_flight = 0U;
        u64 returns = 0U; // HyStart++'s cautious phase handed back to slow start (RFC 9406 section 4.3)
    };
    const auto run = [](const CongestionPolicy& policy, u32 first, u32 asking = kAskingByDefault)
    {
        Pair pair(policy, 0U, true, 0U, 0U, Storage{}, Windows{first, 16U << 20U, 16U << 20U, 0U, 32U << 20U}, asking);
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = 8U * kBdp;
        pair.confirm();
        const u64 start_ns = pair.net->now;
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        Run out;
        bool waiting = false;
        u64 flight_most = 0U;
        CongestionPhase phase = CongestionPhase::SlowStart;
        const auto step = [&]
        {
            const CongestionPhase now_phase = pair.client.congestion().state().phase;
            out.returns +=
                (phase == CongestionPhase::ConservativeSlowStart && now_phase == CongestionPhase::SlowStart) ? 1U : 0U;
            phase = now_phase;
            const QuicStreamSet& set = pair.client.streams();
            const u64 stream = set.send_credit(kStream);
            const u64 connection = set.connection_credit().limit();
            const bool now_waiting = set.connection_sent() + 1200U > ((stream < connection) ? stream : connection);
            out.waits += (now_waiting && !waiting) ? 1U : 0U;
            waiting = now_waiting;
            const u64 window = pair.server.streams().receive_window(kStream);
            out.peak = (window > out.peak) ? window : out.peak;
            if (out.cautious_window == 0U &&
                pair.client.congestion().state().phase == CongestionPhase::ConservativeSlowStart)
            {
                out.cautious_window = pair.client.congestion().window();
                out.cautious_flight = flight_most;
            }
            const u64 flight = pair.client.recovery().bytes_in_flight();
            flight_most = (flight > flight_most) ? flight : flight_most;
            return bulk.step();
        };
        REQUIRE(pair.net->run_until(step));
        CHECK(pair.client.state() == QuicConnectionState::Established);
        out.rate = bulk.read * 1000U * kMs / (pair.net->now - start_ns);
        out.dropped = pair.net->dropped[0];
        return out;
    };
    for (const bool hystart : {true, false})
    {
        for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Cubic, CongestionAlgorithm::NewReno})
        {
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            policy.hystart = hystart;
            const Run reference = run(policy, 16U << 20U);
            const Run tuned = run(policy, 16U << 10U);
            INFO("hystart " << hystart << ", algorithm " << static_cast<u32>(algorithm) << "\nreference: rate "
                            << reference.rate << ", drops " << reference.dropped << ", cautious at "
                            << reference.cautious_window << " of " << reference.cautious_flight << "\ntuned: rate "
                            << tuned.rate << ", peak " << tuned.peak << ", waits " << tuned.waits << ", drops "
                            << tuned.dropped << ", cautious at " << tuned.cautious_window << " of "
                            << tuned.cautious_flight);
            CHECK(reference.waits == 0U);
            CHECK(reference.peak == u64{16U} << 20U);
            CHECK(tuned.waits >= 1U);
            CHECK(tuned.peak >= 4U * kBdp);
            CHECK(tuned.peak <= u64{4U} << 20U);
            CHECK(tuned.rate * 100U >= reference.rate * 96U);
            CHECK(reference.rate * 100U >= kRate * 90U);
            CHECK(reference.returns == 0U);
            if (!hystart)
            {
                continue;
            }
            // From interface version 14 a credit wait's drained queue does not resume slow start (congestion.cpp,
            // RFC 9406 section 4.3). Version 13 runs unchanged: first windows of 128 and 144 KiB resume it once and
            // twice and drop 63 to 295 datagrams; at version 14 neither resumes and they drop 0 to 5, within the
            // 8 over the reference that first windows which never resume it drop (160 to 256 KiB: 0 to 12, HEAD
            // 50109c48). Bounds fixed from version 13 before version 14 ran. Measured with RFC 9000's ACK every second
            // packet: asked for its acknowledgement frequency, version 13 resumes at 144 KiB but not at 128 KiB (no
            // return; 0 and 9 drops against references of 36 and 44, 2026-12-06), so the claim is held where version
            // 13 shows it, against a reference with the same ACKs.
            const Run unasked = (kAskingByDefault == 0U) ? reference : run(policy, 16U << 20U, 0U);
            for (const u32 first : {128U << 10U, 144U << 10U})
            {
                CongestionPolicy earlier = policy;
                earlier.version = 13U;
                const Run before = run(earlier, first, 0U);
                const Run after = run(policy, first, 0U);
                INFO("first " << first << ": version 13 returns " << before.returns << ", drops " << before.dropped
                              << "; version 14 returns " << after.returns << ", drops " << after.dropped);
                CHECK(before.returns >= 1U);
                CHECK(before.dropped > unasked.dropped + 8U);
                CHECK(after.returns == 0U);
                CHECK(after.dropped <= unasked.dropped + 8U);
                CHECK(after.rate * 100U >= unasked.rate * 96U);
            }
        }
    }
}

TEST_CASE("QUIC congestion: a sender its tuned receive window holds over a path whose ACK frames are jittered keeps "
          "version 13's rate at version 14 and drops no more, in the same run",
          "[net][net-path][quic-connection]")
{
    // From interface version 14 a round whose data ran out (here the peer's credit, a window tuned from 16 KiB) does
    // not resume slow start from HyStart++'s cautious phase (congestion.cpp, RFC 9406 section 4.3). With ACK frames
    // jittered by up to 20 ms a round's least RTT swings by more than the 4 ms threshold, and version 13 resumes slow
    // start in each row below, from a credit-held round too. The rule is the standing two-run 2%: the resume version 14
    // no longer takes may cost no more than 2% of version 13's rate in the same run (same seed), and no drops; both
    // versions were read in one sweep before it was written. The buffer is the link's round trip. An application's
    // data running out reaches the controller through the same call as the credit's (nothing waiting to send), and no
    // 60 Hz writer of 144 runs (a first burst of up to two BDPs or none, jitter on the ACK path or both) entered the
    // cautious phase before its frames gave way to a bulk tail.
    //
    // Measured (2026-12-06, HEAD 6525f887; MSVC debug reads the same): version 14 resumes never and keeps 99.85 to
    // 100.6% of version 13's rate; 10 Mbit/s CUBIC drops 66 and 28 against 70 and 62, NewReno 53 and 25 against 53
    // and 39; 100 Mbit/s 45 against 178 (CUBIC) and 163 (NewReno). Both read with RFC 9000's ACK every second
    // packet: asked for its acknowledgement frequency, version 13 resumes in none of these rows (2026-12-06).
    struct Run
    {
        u64 rate = 0U;
        u64 dropped = 0U;
        u64 returns = 0U; // HyStart++'s cautious phase handed back to slow start
    };
    const auto run = [](const CongestionPolicy& policy, u64 link, usize seed)
    {
        Pair pair(policy, seed, true, 0U, 0U, Storage{}, Windows{16U << 10U, 16U << 20U, 16U << 20U, 0U, 32U << 20U},
                  0U);
        pair.net->path[0].rate = link;
        pair.net->path[0].buffer = link / 1000U * 50U;
        pair.net->path[1].jitter_ns = 20U * kMs;
        pair.confirm();
        const u64 start_ns = pair.net->now;
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        Run out;
        CongestionPhase phase = CongestionPhase::SlowStart;
        const auto step = [&]
        {
            const CongestionPhase now_phase = pair.client.congestion().state().phase;
            out.returns +=
                (phase == CongestionPhase::ConservativeSlowStart && now_phase == CongestionPhase::SlowStart) ? 1U : 0U;
            phase = now_phase;
            return bulk.step();
        };
        REQUIRE(pair.net->run_until(step));
        CHECK(pair.client.state() == QuicConnectionState::Established);
        out.rate = bulk.read * 1000U * kMs / (pair.net->now - start_ns);
        out.dropped = pair.net->dropped[0];
        return out;
    };
    struct Row
    {
        u64 link;
        usize seed;
    };
    for (const Row row : {Row{1250000U, 0U}, Row{1250000U, 7U}, Row{12500000U, 14U}})
    {
        for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Cubic, CongestionAlgorithm::NewReno})
        {
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            CongestionPolicy earlier = policy;
            earlier.version = 13U;
            const Run before = run(earlier, row.link, row.seed);
            const Run after = run(policy, row.link, row.seed);
            INFO("link " << row.link << ", seed " << row.seed << ", algorithm " << static_cast<u32>(algorithm)
                         << "\nversion 13: rate " << before.rate << ", drops " << before.dropped << ", returns "
                         << before.returns << "\nversion 14: rate " << after.rate << ", drops " << after.dropped
                         << ", returns " << after.returns);
            CHECK(before.returns >= 1U);
            CHECK(after.returns == 0U);
            CHECK(after.rate * 100U >= before.rate * 98U);
            CHECK(after.dropped <= before.dropped);
        }
    }
}

TEST_CASE("QUIC congestion: a peer that never says it is blocked keeps a fixed stream or connection window fed, seven "
          "eighths of it a round trip",
          "[net][net-path][quic-connection]")
{
    // The case above with a writer that stays within the server's grants (send_credit, connection_credit): no data
    // waits on credit, so the client sends no STREAM_DATA_BLOCKED or DATA_BLOCKED, as a peer that never sends them,
    // and only the server's updates feed it. Each window at its maximum read at the pace that would double it is told
    // each eighth read (QuicReceiveWindow::step), so seven eighths stay in flight: over the Pair's 50 ms, plus the
    // 1.3 ms an eighth takes through the 50 Mbit/s link, at least 85.3% of the window a 50 ms round trip
    // (90.5% read). Told each half window it moved 50.6%. The windows bind one at a time and together, each beside a
    // writer that does send blocked frames (97.3% alone, 92.9% together; 71.9% together when told each half).
    static constexpr u64 kRate = 6250000U;
    static constexpr u32 kWindow = 64U << 10U;
    static constexpr u32 kWide = 4U << 20U;
    const Windows shapes[] = {{kWindow, kWindow, 1U << 20U, 0U, kWide},
                              {kWide, kWide, 1U << 20U, 0U, kWindow},
                              {kWindow, kWindow, 1U << 20U, 0U, kWindow}};
    for (const Windows& windows : shapes)
    {
        for (const bool within_credit : {true, false})
        {
            INFO("stream window " << windows.first << ", connection window " << windows.connection
                                  << (within_credit ? ", never blocked" : ", blocked frames"));
            Pair pair(CongestionPolicy{}, 0U, true, 0U, 0U, Storage{}, windows);
            pair.net->path[0].rate = kRate;
            pair.confirm();
            Bulk bulk{pair.client, pair.server, 4U << 20U};
            bulk.within_credit = within_credit;
            bool past_credit = false;
            const auto step = [&]
            {
                const QuicStreamSet& set = pair.client.streams();
                past_credit = past_credit || bulk.written > set.send_credit(kStream) ||
                              bulk.written > set.connection_credit().limit();
                return bulk.step();
            };
            REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || step(); }));
            const u64 half_ns = pair.net->now;
            const u64 half_bytes = bulk.read;
            REQUIRE(pair.net->run_until(step));
            const u64 rate = (bulk.read - half_bytes) * 1000U * kMs / (pair.net->now - half_ns); // the second half's
            INFO("rate " << rate << " of " << u64{kWindow} * 20U);
            CHECK(pair.client.state() == QuicConnectionState::Established);
            CHECK(past_credit != within_credit);
            CHECK(pair.server.streams().receive_window(kStream) == windows.first);
            CHECK(pair.server.streams().connection_window().window() == windows.connection);
            CHECK(rate * 100U <= kRate * 25U);              // credit, not the link, holds the client
            CHECK(rate * 100U >= u64{kWindow} * 20U * 85U); // 20 round trips a second
        }
    }
}

TEST_CASE("QUIC congestion: a stream's send buffer grows to what a long path keeps in flight, on a short one at most "
          "once",
          "[net][net-path][quic-connection]")
{
    // 50 Mbit/s with a 64 KiB first send buffer tuned up to 4 MiB and windows that never hold the stream. Over the
    // Pair's 50 ms round trip 312 KB fill the link: the buffer holds the stream (every byte in flight while the
    // writer waits), so it doubles until the congestion window holds it instead. Over 2 ms, 12.5 KB fill it: once slow
    // start's overshoot has let the whole buffer out, the window holds the stream first, and the buffer grows no more.
    static constexpr u64 kRate = 6250000U;
    static constexpr u32 kFirst = 64U << 10U;
    for (const u64 one_way_ns : {25U * kMs, kMs})
    {
        INFO("one way " << one_way_ns / kMs << " ms");
        const u64 bdp = kRate * 2U * one_way_ns / (1000U * kMs);
        Pair pair(CongestionPolicy{}, 0U, true, 0U, 0U, Storage{}, Windows{4U << 20U, 4U << 20U, kFirst, 4U << 20U});
        for (Path& path : pair.net->path)
        {
            path.delay_ns = one_way_ns;
        }
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = static_cast<usize>((bdp > 64000U) ? bdp / 2U : 32000U);
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        u64 peak = 0U;
        const auto step = [&]
        {
            const u64 limit = pair.client.streams().send_limit(kStream);
            peak = (limit > peak) ? limit : peak;
            return bulk.step();
        };
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || step(); }));
        const u64 half_ns = pair.net->now;
        const u64 half_bytes = bulk.read;
        REQUIRE(pair.net->run_until(step));
        const u64 rate = (bulk.read - half_bytes) * 1000U * kMs / (pair.net->now - half_ns); // the second half's
        CHECK(pair.client.state() == QuicConnectionState::Established);
        CHECK(rate * 100U >= kRate * 90U);
        if (bdp > kFirst)
        {
            CHECK(peak > bdp);
            CHECK(peak <= 8U * bdp);
        }
        else
        {
            CHECK(peak <= 2U * kFirst);
        }
    }
}

TEST_CASE("QUIC congestion: a sent-packet storage that holds the flight back keeps the window from growing",
          "[net][net-path][quic-connection]")
{
    // RFC 9002 section 7.8: a window the flight does not use does not grow. 128 packets, or 128 settled frames (about
    // one stream frame a packet), carry under 192 KB, below the 250 KB a 1 Gbit/s link holds over the Pair's 2 ms
    // round trip, so once the flight reaches them the sent-packet storage, the frame ledger or both hold it, on an
    // exact-timer host as on an executor serving both ends once a millisecond. Before (2026-12-02), the pacer's holds
    // between the storage's grew the window on: 510 KB on exact timers and 31 MB on 1 ms turns.
    static constexpr u64 kFlight = (128U + 8U) * 1500U; // the storage, its reserve for ACK-only packets and probes
    struct Case
    {
        CongestionAlgorithm algorithm;
        Storage storage;
    };
    for (const Case& c : {Case{CongestionAlgorithm::NewReno, Storage{128U, 1024U}},
                          Case{CongestionAlgorithm::Cubic, Storage{128U, 1024U}},
                          Case{CongestionAlgorithm::Cubic, Storage{1024U, 128U}},
                          Case{CongestionAlgorithm::Cubic, Storage{128U, 128U}}})
    {
        for (const u64 turn_ns : {u64{0U}, kMs})
        {
            INFO("algorithm " << static_cast<unsigned>(c.algorithm) << ", packets " << c.storage.packets << ", frames "
                              << c.storage.frames << ", turn " << turn_ns);
            CongestionPolicy policy;
            policy.algorithm = c.algorithm;
            Pair pair(policy, 0U, true, 0U, 0U, c.storage);
            for (Path& path : pair.net->path)
            {
                path.delay_ns = kMs;
            }
            pair.net->path[0].rate = 125000000U;
            pair.net->path[0].buffer = 524288U;
            WindowWatch watch(pair.client);
            pair.net->filter = &watch;
            pair.confirm();
            Bulk bulk{pair.client, pair.server, 32U << 20U};
            u64 half = 0U; // the window halfway, long after the storage first held the flight
            const auto halfway = [&]
            {
                if (half == 0U && bulk.read >= bulk.total / 2U)
                {
                    half = pair.client.congestion().window();
                }
            };
            if (turn_ns == 0U)
            {
                REQUIRE(pair.net->run_until(
                    [&]
                    {
                        halfway();
                        return bulk.step();
                    }));
            }
            else
            {
                const u64 start = pair.net->now;
                u64 at = start;
                while (!bulk.step())
                {
                    halfway();
                    at += turn_ns;
                    REQUIRE(at - start < 60000U * kMs);
                    pair.net->run_at(at);
                    pair.net->flush();
                }
            }
            const CongestionState state = pair.client.congestion().state();
            CHECK(watch.peak <= kFlight);
            CHECK(half != 0U);
            CHECK(state.window == half);
            if (turn_ns == 0U)
            {
                CHECK(state.window <= 2U * kFlight); // slow start's last round, which the storage ended
            }
            CHECK(state.reductions == 0U);
            CHECK(pair.client.state() == QuicConnectionState::Established);
        }
    }
}

TEST_CASE("QUIC congestion: a flight the peer's credit or the application holds under half the window keeps the window "
          "from growing past twice it",
          "[net][net-path][quic-connection]")
{
    // RFC 9002 section 7.8: a window the flight does not use does not grow, whatever the pacer held. A fixed 128 KiB
    // stream or connection window holds the flight under the 250 KB a 1 Gbit/s link keeps over the Pair's 2 ms round
    // trip, and so does a writer of 8 KiB a 1 ms turn (under the initial window, so the pacer never holds it back)
    // with windows that never bind: the credit or the data runs out each round, the pacer holding each burst the
    // credit lets through. Before (2026-12-04), those holds grew the window on (the credit rows to 33 MB; a fixed
    // 4 MiB window on the 1 Gbit/s netem board closed at 58 MB). On 1 ms turns a credit burst also waits behind the
    // pacer's turn burst for whole rounds; what waits and what is in flight stay under half the window, so the
    // pacer is not what leaves it unused (before, those rows grew to 3.0 MB over a 124 KB flight).
    static constexpr u32 kWindow = 128U << 10U;
    static constexpr u32 kWide = 16U << 20U;
    static constexpr u64 kTotal = 32U << 20U;
    static constexpr u64 kWrite = 8U << 10U; // the application's, a turn
    struct Shape
    {
        const char* name;
        Windows windows;
        bool paced_writer;
        u64 turn_ns; // 0 for exact timers
    };
    const Shape shapes[] = {{"stream window", {kWindow, kWindow, kWide, 0U, kWide}, false, 0U},
                            {"connection window", {kWide, kWide, kWide, 0U, kWindow}, false, 0U},
                            {"stream window", {kWindow, kWindow, kWide, 0U, kWide}, false, kMs},
                            {"connection window", {kWide, kWide, kWide, 0U, kWindow}, false, kMs},
                            {"application", {kWide, kWide, kWide, 0U, kWide}, true, kMs}};
    for (const CongestionAlgorithm algorithm :
         {CongestionAlgorithm::NewReno, CongestionAlgorithm::Cubic, CongestionAlgorithm::Prague})
    {
        for (const Shape& shape : shapes)
        {
            const u64 turn_ns = shape.turn_ns;
            INFO("algorithm " << static_cast<unsigned>(algorithm) << ", " << shape.name << ", turn " << turn_ns);
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            Pair pair(policy, 0U, true, 0U, 0U, Storage{}, shape.windows);
            for (Path& path : pair.net->path)
            {
                path.delay_ns = kMs;
            }
            pair.net->path[0].rate = 125000000U;
            pair.net->path[0].buffer = 524288U;
            WindowWatch watch(pair.client);
            pair.net->filter = &watch;
            pair.confirm();
            Bulk bulk{pair.client, pair.server, shape.paced_writer ? kWrite : kTotal};
            u64 half = 0U; // the window halfway, long after the flight first ran dry
            const auto step = [&]
            {
                if (half == 0U && bulk.read >= kTotal / 2U)
                {
                    half = pair.client.congestion().window();
                }
                return bulk.step() && bulk.total >= kTotal;
            };
            if (turn_ns == 0U)
            {
                REQUIRE(pair.net->run_until(step));
            }
            else
            {
                const u64 start = pair.net->now;
                u64 at = start;
                while (!step())
                {
                    bulk.total = (bulk.total + kWrite < kTotal) ? bulk.total + kWrite : kTotal;
                    at += turn_ns;
                    REQUIRE(at - start < 60000U * kMs);
                    pair.net->run_at(at);
                    pair.net->flush();
                }
            }
            const CongestionState state = pair.client.congestion().state();
            INFO("window " << state.window << ", halfway " << half << ", peak flight " << watch.peak);
            CHECK((shape.paced_writer || watch.peak <= u64{kWindow} + 8U * 1500U));
            CHECK(half != 0U);
            CHECK(state.window == half);
            CHECK(state.window <= 3U * watch.peak); // twice the flight, and the ACK frame that passed it
            CHECK(state.reductions == 0U);
            CHECK(pair.client.state() == QuicConnectionState::Established);
        }
    }
}

TEST_CASE("QUIC congestion: a datagram backlog the pacer holds on 1 ms turns grows the window as a stream backlog "
          "does",
          "[net][net-path][quic-connection]")
{
    // RFC 9002 section 7.8: a sender the pacer holds while what waits would fill the window is pacing limited, and
    // its window grows. Datagrams wait in their queue, not the streams: a queue of 256 refilled each 1 ms turn offers
    // twice the 1 Gbit/s link over the 2 ms round trip, as a stream kept full does, and moves as much. A Prague of
    // version 9 bursts 250 us of its rate a turn and is held by the pacer under half its window here: with its queued
    // datagrams not counted (2026-12-04), its datagrams moved 59 MB/s against its stream's 69; it is the arm that
    // fails without them. From version 10 its burst covers the turn and every controller's stream fills most of the
    // link: 113.9, 119.6 and 110.6 MB/s (NewReno, CUBIC, Prague) where a Prague of version 9 moves 68.6.
    static constexpr u64 kRate = 125000000U;
    static constexpr u64 kTurns = 1000U;
    static constexpr u64 kFrom = 300U; // the turn the rate is measured from
    struct Arm
    {
        CongestionAlgorithm algorithm;
        u32 version;
    };
    for (const Arm arm :
         {Arm{CongestionAlgorithm::NewReno, kCongestionInterfaceVersion},
          Arm{CongestionAlgorithm::Cubic, kCongestionInterfaceVersion},
          Arm{CongestionAlgorithm::Prague, kCongestionInterfaceVersion}, Arm{CongestionAlgorithm::Prague, 9U}})
    {
        const CongestionAlgorithm algorithm = arm.algorithm;
        u64 rates[2] = {};
        for (const bool datagrams : {false, true})
        {
            INFO("algorithm " << static_cast<unsigned>(algorithm) << ", version " << arm.version
                              << (datagrams ? ", datagrams" : ", stream"));
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            policy.version = arm.version;
            Pair pair(policy, 0U, true, 0U, 0U, Storage{}, Windows{}, kAskingByDefault, datagram_limits());
            for (Path& path : pair.net->path)
            {
                path.delay_ns = kMs;
            }
            pair.net->path[0].rate = kRate;
            pair.net->path[0].buffer = 262144U; // about the link's 250 KB round trip: the Net's flights hold the queue
            pair.confirm();
            Bulk bulk{pair.client, pair.server, datagrams ? 0U : u64{1U} << 40U};
            usize received = 0U;
            usize from = 0U;
            u64 at = pair.net->now;
            for (u64 turn = 0U; turn < kTurns; ++turn)
            {
                from = (turn == kFrom) ? received : from;
                if (datagrams)
                {
                    received += queue_datagrams(pair);
                }
                else
                {
                    static_cast<void>(bulk.step());
                    received = static_cast<usize>(bulk.read);
                }
                at += kMs;
                pair.net->run_at(at);
                pair.net->flush();
            }
            rates[datagrams ? 1U : 0U] = u64{received - from} * 1000U / (kTurns - kFrom); // bytes a second
            CHECK(pair.client.state() == QuicConnectionState::Established);
        }
        INFO("algorithm " << static_cast<unsigned>(algorithm) << ", version " << arm.version << ", stream " << rates[0]
                          << ", datagrams " << rates[1]);
        CHECK(rates[1] * 20U >= rates[0] * 19U);
        CHECK((arm.version < 10U || rates[0] * 20U >= kRate * 17U));
    }
}

// BBR's defaulted storage is kQuicBbrSentPackets until its Startup stops overshooting a shallow queue (2026-12-02):
// this case pins it, so lifting the bound is a deliberate change here.
TEST_CASE("QUIC BBR: a defaulted storage holds its flight to kQuicBbrSentPackets, an explicit one and every other "
          "controller's do not, and a live swap follows the controller",
          "[net][net-path][quic-connection][bbr]")
{
    CHECK(kQuicBbrSentPackets == 128U);
    CHECK(kQuicBbrSentFrames == 1024U);
    QuicConnectionConfig config;
    for (u8 at = 0U; at <= static_cast<u8>(CongestionAlgorithm::Gcc); ++at)
    {
        config.congestion.algorithm = static_cast<CongestionAlgorithm>(at);
        const bool bbr = config.congestion.algorithm == CongestionAlgorithm::Bbr;
        INFO("algorithm " << unsigned{at});
        CHECK(quic_sent_limits(config).packets == (bbr ? kQuicBbrSentPackets : kQuicMaxSentPackets));
        CHECK(quic_sent_limits(config).frames == (bbr ? kQuicBbrSentFrames : kQuicMaxSentFrames));
    }
    config.congestion.algorithm = CongestionAlgorithm::Bbr;
    config.sent_packets = 4096U; // an explicit value is kept, each field on its own
    CHECK(quic_sent_limits(config).packets == 4096U);
    CHECK(quic_sent_limits(config).frames == kQuicBbrSentFrames);
    config.sent_frames = 32768U;
    CHECK(quic_sent_limits(config).frames == 32768U);

    // The 50 Mbit/s path of the case before: 312 KB fill it, about 215 full datagrams.
    static constexpr u64 kRate = 6250000U;
    static constexpr u64 kBdp = kRate / 1000U * 50U;
    static constexpr u64 kBound = kQuicBbrSentPackets + 8U; // the storage and its reserve for ACK-only packets, probes
    CongestionPolicy bbr;
    bbr.algorithm = CongestionAlgorithm::Bbr;
    for (const bool defaulted : {true, false})
    {
        INFO("defaulted " << defaulted);
        const Storage storage = defaulted ? Storage{0U, 0U} : Storage{kQuicMaxSentPackets, kQuicMaxSentFrames};
        Pair pair(bbr, 0U, true, 0U, 0U, storage);
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = kBdp / 2U;
        WindowWatch watch(pair.client);
        pair.net->filter = &watch;
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        CHECK(pair.client.state() == QuicConnectionState::Established);
        CHECK((watch.storage <= kBound) == defaulted);
        CHECK((watch.peak <= kBound * 1500U) == defaulted);
    }

    // CUBIC's defaulted storage grows past BBR's; a live swap to BBR holds data until the flight is under its bound
    // and keeps it there, and a swap back lets the flight grow again: on a clean path and on one that loses 1% of
    // the client's datagrams, whose lost and acknowledged entries the gate must not count.
    for (const u32 loss : {0U, 10U})
    {
        INFO("loss " << loss);
        Pair pair(CongestionPolicy{}, 0U, true, 0U, 0U, Storage{0U, 0U});
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = kBdp / 2U;
        pair.net->path[0].loss = loss;
        WindowWatch watch(pair.client);
        pair.net->filter = &watch;
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 24U << 20U};
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 4U || bulk.step(); }));
        CHECK(watch.storage > kBound);
        REQUIRE(pair.client.set_congestion(bbr));
        REQUIRE(pair.net->run_until(
            [&] { return pair.client.recovery().held(QuicSpace::Application) < kQuicBbrSentPackets || bulk.step(); }));
        REQUIRE(bulk.read < bulk.total / 2U); // drained under the bound well before the end
        watch.held = 0U;
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }));
        CHECK(watch.held <= kBound);
        REQUIRE(pair.client.set_congestion(CongestionPolicy{}));
        watch.held = 0U;
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        CHECK((watch.held > kBound || loss != 0U)); // 1% loss holds CUBIC's window under it
        CHECK(pair.client.state() == QuicConnectionState::Established);
    }
}

TEST_CASE("QUIC congestion: a policy out of range is refused at construction", "[net][net-path][quic-connection]")
{
    Identity identity;
    CountingAllocator allocator;
    QuicConnectionConfig config = bulk_config(QuicSide::Client, identity, 0U);
    config.congestion.pacing_gain = kCongestionMaxPacingGain + 1U;
    const QuicConnection refused(allocator, config);
    CHECK_FALSE(refused.ready());
    config.congestion.pacing_gain = kCongestionMaxPacingGain;
    const QuicConnection accepted(allocator, config);
    CHECK(accepted.ready());
}

// ---- ECN (RFC 9000 section 13.4, RFC 9002 section 7.1) ----

namespace
{
constexpr u64 kRoundTripNs = 50U * kMs; // the Pair's paths: 25 ms each way

// Datagrams each end had sent, and of those marked, at one moment.
struct Marks
{
    usize sent[2] = {};
    usize marked[2] = {};
};

Marks marks_of(const Net& net)
{
    return Marks{{net.sent[0], net.sent[1]}, {net.marked[0], net.marked[1]}};
}
} // namespace

TEST_CASE("QUIC ECN: a path that carries ECN is validated in the handshake and every datagram is marked from then on",
          "[net][net-path][quic-connection][quic-ecn]")
{
    Pair pair(CongestionPolicy{});
    pair.confirm();
    for (const QuicConnection* const end : {&pair.client, &pair.server})
    {
        CHECK(end->ecn().state() == QuicEcnState::Capable);
    }
    const Marks marks = marks_of(*pair.net);
    Bulk bulk{pair.client, pair.server, 1U << 18U};
    REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
    for (usize end = 0U; end < 2U; ++end)
    {
        const usize sent = pair.net->sent[end] - marks.sent[end];
        CHECK(sent > 0U);
        CHECK(pair.net->marked[end] - marks.marked[end] == sent);
        CHECK(pair.net->end(end).ecn().state() == QuicEcnState::Capable);
        CHECK(pair.net->end(end).counters().ecn_signals == 0U);
    }
    // The server counted every marked packet that arrived; the client holds those counts as reported, all ECT(0).
    const EcnCounts& counted = pair.server.recovery().received(QuicSpace::Application).ecn();
    const EcnCounts& reported = pair.client.ecn().reported(QuicSpace::Application);
    CHECK(counted.ect0 > 100U);
    CHECK(counted.ect1 == 0U);
    CHECK(counted.ce == 0U);
    CHECK(reported.ect0 > 0U);
    CHECK(reported.ect0 <= counted.ect0);
    CHECK(pair.client.congestion().state().reductions == 0U);
}

TEST_CASE("QUIC ECN: CE marks reduce the window without a loss, are never undone, and at most once a round trip",
          "[net][net-path][quic-connection][quic-ecn]")
{
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Cubic, CongestionAlgorithm::NewReno})
    {
        // 3% of the client's datagrams marked CE, then every one of them: a congested queue, and a path (or a peer
        // inflating its CE count) that signals all the time.
        for (const u32 ce : {30U, 1000U})
        {
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            Pair pair(policy, 7U);
            pair.net->path[0].ce = ce;
            INFO("algorithm " << static_cast<u32>(algorithm) << " CE permille " << ce);
            pair.confirm();
            const u64 start = pair.net->now;
            Bulk bulk{pair.client, pair.server, 1U << 18U};
            REQUIRE(pair.net->run_until([&] { return bulk.step(); }, 600000U * kMs));
            const CongestionState state = pair.client.congestion().state();
            CHECK(pair.client.ecn().state() == QuicEcnState::Capable);
            CHECK(pair.net->congested[0] > 0U);
            CHECK(pair.net->dropped[0] == 0U);
            CHECK(pair.client.ecn().reported(QuicSpace::Application).ce > 0U);
            CHECK(pair.client.counters().ecn_signals > 0U);
            CHECK(state.reductions > 0U);
            CHECK(state.reductions <= pair.client.counters().ecn_signals);
            CHECK(state.undone == 0U);
            CHECK(state.reductions <= (pair.net->now - start) / kRoundTripNs + 1U);
            CHECK(state.window >= 2U * 1200U);
            CHECK(pair.client.state() == QuicConnectionState::Established);
        }
    }
}

TEST_CASE("QUIC ECN: paths that bleach, re-mark or drop marked packets fail validation and the data arrives unmarked",
          "[net][net-path][quic-connection][quic-ecn]")
{
    struct Case
    {
        EcnPath path;
        QuicEcnFailure failure;
    };
    for (const Case& test :
         {Case{EcnPath::Bleach, QuicEcnFailure::Missing}, Case{EcnPath::Remark, QuicEcnFailure::Exceeded},
          Case{EcnPath::DropMarked, QuicEcnFailure::Lost}})
    {
        Pair pair(CongestionPolicy{});
        for (Path& path : pair.net->path)
        {
            path.ecn = test.path;
        }
        INFO("path " << static_cast<u32>(test.path));
        pair.confirm();
        const Marks marks = marks_of(*pair.net);
        Bulk bulk{pair.client, pair.server, 1U << 17U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        for (usize end = 0U; end < 2U; ++end)
        {
            const QuicEcnValidator& ecn = pair.net->end(end).ecn();
            CHECK(ecn.state() == QuicEcnState::Failed);
            CHECK(ecn.failure() == test.failure);
            CHECK(marks.marked[end] <= kQuicEcnTestingPackets); // no more than the testing period's packets
            CHECK(pair.net->marked[end] == marks.marked[end]);
            CHECK(pair.net->end(end).counters().ecn_signals == 0U);
        }
        CHECK(pair.client.state() == QuicConnectionState::Established);
    }
}

TEST_CASE("QUIC ECN: validation holds over paths that lose, duplicate and reorder, CE included",
          "[net][net-path][quic-connection][quic-ecn]")
{
    for (u64 seed = 1U; seed <= 4U; ++seed)
    {
        Pair pair(CongestionPolicy{}, seed);
        pair.net->rng.state = seed;
        for (Path& path : pair.net->path)
        {
            path.loss = 20U;
            path.duplicate = 10U;
            path.jitter_ns = 10U * kMs;
            path.ce = 30U;
        }
        INFO("seed " << seed);
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 18U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }, 600000U * kMs));
        for (usize end = 0U; end < 2U; ++end)
        {
            CHECK(pair.net->end(end).ecn().state() == QuicEcnState::Capable);
            CHECK(pair.net->end(end).ecn().failure() == QuicEcnFailure::None);
        }
        REQUIRE(pair.net->congested[0] > 0U);
        CHECK(pair.client.counters().ecn_signals > 0U);
        CHECK(pair.client.state() == QuicConnectionState::Established);
    }
}

TEST_CASE("QUIC ECN: Prague marks and validates ECT(1), its codepoint follows a live swap, and no ECN marks nothing",
          "[net][net-path][quic-connection][quic-ecn][prague]")
{
    CongestionPolicy prague;
    prague.algorithm = CongestionAlgorithm::Prague;
    {
        Pair pair(prague);
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 16U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        CHECK(pair.client.ecn().state() == QuicEcnState::Capable);
        CHECK(pair.client.marking() == Ecn::Ect1);
        const EcnCounts& counted = pair.server.recovery().received(QuicSpace::Application).ecn();
        CHECK(counted.ect1 > 0U);
        CHECK(counted.ect0 == 0U);
        // A live swap to CUBIC marks ECT(0) from then on, and back to Prague ECT(1), the path staying validated.
        REQUIRE(pair.client.set_congestion(CongestionPolicy{}));
        Bulk more{pair.client, pair.server, 1U << 16U};
        more.written = bulk.total;
        more.read = bulk.total;
        more.total = 2U * bulk.total;
        REQUIRE(pair.net->run_until([&] { return more.step(); }));
        CHECK(pair.client.marking() == Ecn::Ect0);
        CHECK(counted.ect0 > 0U);
        const u64 ect1 = counted.ect1;
        REQUIRE(pair.client.set_congestion(prague));
        more.total = 3U * bulk.total;
        REQUIRE(pair.net->run_until([&] { return more.step(); }));
        CHECK(pair.client.marking() == Ecn::Ect1);
        CHECK(counted.ect1 > ect1);
        CHECK(pair.client.ecn().state() == QuicEcnState::Capable);
        CHECK(pair.client.counters().ecn_signals == 0U);
    }
    {
        // ECT(1) re-marked as ECT(0) on the way: counts above what was sent with that codepoint.
        Pair pair(prague);
        for (Path& path : pair.net->path)
        {
            path.ecn = EcnPath::Remark;
        }
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 16U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        CHECK(pair.client.ecn().state() == QuicEcnState::Failed);
        CHECK(pair.client.ecn().failure() == QuicEcnFailure::Exceeded);
        CHECK(pair.client.state() == QuicConnectionState::Established);
    }
    {
        Pair pair(prague, 0U, false);
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 16U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        for (usize end = 0U; end < 2U; ++end)
        {
            CHECK(pair.net->end(end).ecn().state() == QuicEcnState::Off);
            CHECK(pair.net->marked[end] == 0U);
        }
    }
}

TEST_CASE("QUIC Prague: through an L4S step the queue stays near the step at a full link, CUBIC's fills the buffer",
          "[net][net-path][quic-connection][quic-ecn][prague]")
{
    static constexpr u64 kRate = 2000000U;             // 16 Mbit/s
    static constexpr usize kBdp = kRate / 1000U * 50U; // the Pair's 50 ms round trip: 100 KB
    static constexpr usize kStep = kRate / 1000U;      // 1 ms of queue (RFC 9332 section 2.4's step)
    struct Run
    {
        u64 goodput = 0U;    // bytes per second over the second half
        u64 max_queued = 0U; // over the second half
        u64 max_data_queued = 0U;
        usize data = 0U;      // data datagrams over the second half
        usize past_step = 0U; // and those that found more than the step queued
        u64 marks = 0U;
        u64 overflowed = 0U;
        u64 datagram = 0U; // the path's datagram, which the search found
        usize cycles = 0U; // reductions over the second half
        usize tall = 0U;   // of those, cycles whose data found more than twice the step queued
        u64 slowest = 0U;  // the longest from a cycle's first mark at the bottleneck to its reduction
        u64 min_rtt = 0U;
        CongestionState state;
    };
    const auto run = [](CongestionAlgorithm algorithm, usize seed, u64 longer_ns, u32 ack_frequency)
    {
        CongestionPolicy policy;
        policy.algorithm = algorithm;
        Pair pair(policy, seed, true, 0U, 0U, {}, {}, ack_frequency);
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = 2U * kBdp;
        pair.net->path[0].ce_queue = kStep;
        for (Path& path : pair.net->path)
        {
            path.delay_ns += longer_ns;
        }
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }));
        const u64 half_ns = pair.net->now;
        const u64 half_read = bulk.read;
        pair.net->max_queued[0] = 0U;
        pair.net->max_data_queued[0] = 0U;
        pair.net->data_queued[0] = 0U;
        pair.net->data_past_step[0] = 0U;
        Run out;
        u64 seen_marks = pair.net->data_past_step[0];
        u64 first_mark_ns = kNeverNs;
        u64 reductions = pair.client.congestion().state().reductions;
        // Each cycle runs from one reduction to the next: its first mark is the first data datagram CE-marked at the
        // bottleneck after the last reduction (an ACK-only one is reported only with the next ACK the server owes),
        // and its peak the most its data datagrams found queued.
        REQUIRE(pair.net->run_until(
            [&]
            {
                Net& net = *pair.net;
                const bool marked = net.data_past_step[0] != seen_marks; // ECT(1) past the step: marked CE
                first_mark_ns = (marked && first_mark_ns == kNeverNs) ? net.now : first_mark_ns;
                seen_marks = net.data_past_step[0];
                const u64 now_reductions = pair.client.congestion().state().reductions;
                if (now_reductions != reductions)
                {
                    const u64 peak = net.max_data_queued[0];
                    const u64 response = (first_mark_ns != kNeverNs) ? net.now - first_mark_ns : 0U;
                    out.tall += (peak > 2U * kStep) ? 1U : 0U;
                    out.max_data_queued = (peak > out.max_data_queued) ? peak : out.max_data_queued;
                    out.slowest = (response > out.slowest) ? response : out.slowest;
                    net.max_data_queued[0] = 0U;
                    ++out.cycles;
                    first_mark_ns = kNeverNs;
                    reductions = now_reductions;
                }
                return bulk.step();
            }));
        out.goodput = (bulk.read - half_read) * 1000U * kMs / (pair.net->now - half_ns);
        out.max_queued = pair.net->max_queued[0];
        const u64 last_peak = pair.net->max_data_queued[0];
        out.max_data_queued = (last_peak > out.max_data_queued) ? last_peak : out.max_data_queued;
        out.min_rtt = pair.client.recovery().rtt(0U).min_ns;
        out.data = pair.net->data_queued[0];
        out.past_step = pair.net->data_past_step[0];
        out.marks = pair.net->congested[0];
        out.overflowed = pair.net->overflowed[0];
        out.datagram = pair.client.path_mtu().size();
        out.state = pair.client.congestion().state();
        CHECK(pair.client.ecn().state() == QuicEcnState::Capable);
        CHECK(pair.client.state() == QuicConnectionState::Established);
        return out;
    };
    const Run cubic = run(CongestionAlgorithm::Cubic, 3U, 0U, 0U);
    INFO("CUBIC goodput " << cubic.goodput << " max queue " << cubic.max_queued << " window " << cubic.state.window
                          << " reductions " << cubic.state.reductions << " marks " << cubic.marks << " overflowed "
                          << cubic.overflowed);
    CHECK(cubic.marks == 0U); // ECT(0) is classic traffic: the drop-tail queue, unmarked
    CHECK(cubic.goodput >= kRate * 90U / 100U);
    // Each entropy seed paces its own trajectory (the seeds repeat every four), and so does a path 7 us longer, in both
    // ACK arms: unasked, and both ends asking (draft-ietf-quic-ack-frequency-14). Within a cycle the sender's datagrams
    // arrive two together, the first under the step and the second marked; once the window has grown a datagram they
    // arrive singly and the queue creeps up (about 100 bytes a pair) until the cut. A cycle's peak is therefore set by
    // when that creep starts inside the round the marks take to act: no single run's maximum is a property of Prague
    // (2,000 bytes past the step was one: 4,168 bytes on the longer path, seed 1, unasked, 2026-12-06), but how fast it
    // answers a mark, and how often a creep runs that long, are.
    usize cycles[2] = {};
    usize tall[2] = {};
    for (usize run_index = 0U; run_index < 16U; ++run_index)
    {
        const usize seed = run_index % 4U;
        const u64 longer_ns = ((run_index / 4U) % 2U) * 7000U;
        const usize asking = run_index / 8U;
        const Run prague = run(CongestionAlgorithm::Prague, seed, longer_ns, asking != 0U ? 3U : 0U);
        INFO("asking " << asking << ", seed " << seed << " +" << longer_ns << " ns: Prague goodput " << prague.goodput
                       << " max queue " << prague.max_queued << " found by data " << prague.max_data_queued
                       << ", past the step " << prague.past_step << " of " << prague.data << " alpha "
                       << prague.state.alpha << ", " << prague.tall << " of " << prague.cycles
                       << " cycles past twice the step, slowest response " << prague.slowest << " ns (min RTT "
                       << prague.min_rtt << ")");
        cycles[asking] += prague.cycles;
        tall[asking] += prague.tall;
        // Every cut lands on the ACK that reports its cycle's first mark: within the path's least round trip, the
        // queue the marked datagram found (at most the step and three datagrams, checked below) and the second
        // datagram of a pair the server waits for. 51.5 to 51.7 ms in both arms against 55.3; a Prague answering a
        // round late takes 103.8 to 104.5.
        CHECK(prague.slowest <= prague.min_rtt + (kStep + 5U * prague.datagram) * 1000U * kMs / kRate);
        CHECK(prague.marks > 0U);
        CHECK(prague.overflowed == 0U);
        CHECK(prague.goodput >= kRate * 93U / 100U);
        CHECK(prague.max_queued <= kStep + 3U * prague.datagram);
        // The marks' reduction of alpha / 2 a round trip is regrown at a datagram a round, and the queue stands past
        // the step for part of the round the marks take to act: about one data datagram in ten finds it there (9.0 to
        // 10.2%). A reduction of alpha / 4 halves the cut and the cycle, and the share rises by about the square root
        // of 2 (14.3 to 16.2%).
        CHECK(prague.past_step * 8U <= prague.data);
        CHECK(prague.state.alpha < kCongestionAlphaOne / 4U); // a small, steady fraction of marks
        CHECK(prague.state.classic == 0U);
        CHECK(cubic.max_queued >= 20U * prague.max_queued);
    }
    // A creep reaches twice the step only when it starts early in the round the marks take to act: 1 of 90 cycles
    // unasked and 2 of 88 asking. Twice Prague's additive increase makes it 40 of 92, a round-late answer 16 of 16.
    for (usize asking = 0U; asking < 2U; ++asking)
    {
        INFO("asking " << asking << ": " << tall[asking] << " of " << cycles[asking] << " cycles past twice the step");
        CHECK(tall[asking] * 4U <= cycles[asking]);
    }
}

namespace
{
// Watches the client's datagrams once confirmed, numbered from 0 (draft-ietf-quic-ack-frequency-14 section 7, design
// S79): the probe timeout never assumes a shorter max_ack_delay than the server takes, nor the client a smaller
// Ack-Eliciting Threshold (a lowered one is not in force until it arrives); the first that carried an ACK_FREQUENCY
// frame is `first_ask`, and the one numbered `drop_at` is lost.
class AskWatch final : public Filter
{
public:
    AskWatch(const QuicConnection& client, const QuicConnection& server, u64 drop_at)
        : m_client(client), m_server(server), m_drop_at(drop_at)
    {
    }

    void sent(usize from, ConstSpan<u8> /*datagram*/) override
    {
        if (from != 0U || !m_client.confirmed())
        {
            return;
        }
        ++m_number;
        first_ask = (first_ask == kNone && m_client.counters().ack_requests != 0U) ? m_number - 1U : first_ask;
        const QuicAckRule& rule = m_server.recovery().ack_rule();
        covered = covered && pto_delay(m_client) >= rule.max_ack_delay_ns;
        threshold_covered = threshold_covered && m_client.peer_ack_threshold() >= rule.threshold;
        lowerings += (rule.threshold < peak_threshold) ? 1U : 0U;
        peak_threshold = (rule.threshold > peak_threshold) ? rule.threshold : peak_threshold;
    }

    bool drop(usize from, ConstSpan<u8> /*datagram*/) override
    {
        const bool lose = from == 0U && m_client.confirmed() && m_number == m_drop_at + 1U;
        dropped += lose ? 1U : 0U;
        return lose;
    }

    // The max_ack_delay in the client's probe timeout now: its period less the RTT's part, without the backoff.
    static u64 pto_delay(const QuicConnection& client)
    {
        const QuicRecovery& recovery = client.recovery();
        return (recovery.probe_period_ns(QuicSpace::Application) >> recovery.pto_count()) -
               recovery.rtt().probe_base_ns();
    }

    static constexpr u64 kNone = ~u64{0};
    bool covered = true;
    bool threshold_covered = true;
    u64 lowerings = 0U;      // the client's datagrams sent while the server held less than its peak threshold
    u64 peak_threshold = 0U; // the server's
    u64 dropped = 0U;
    u64 first_ask = kNone;

private:
    const QuicConnection& m_client;
    const QuicConnection& m_server;
    u64 m_drop_at = kNone;
    u64 m_number = 0U; // the client's datagrams since confirmation
};

// One transfer's acknowledgements, with and without asking.
struct AskRun
{
    u64 goodput = 0U; // bytes per second
    u64 server_acks = 0U;
    u64 server_datagrams = 0U;
    u64 asks = 0U;
    u64 taken = 0U;
    u64 immediates = 0U;
    u64 dropped = 0U;
    u64 first_ask = AskWatch::kNone;
    bool covered = false;
    bool threshold_covered = false;
    u64 lowerings = 0U;
    u64 peak_threshold = 0U;
    u64 settled_delay_ns = 0U;  // the client's probe timeout's max_ack_delay once nothing is in flight
    u64 settled_threshold = 0U; // and its peer_ack_threshold()
    QuicAckRule rule;           // the server's
    CongestionState state;
};

std::ostream& operator<<(std::ostream& out, const AskRun& run)
{
    return out << "goodput " << run.goodput << " server ACKs " << run.server_acks << " of " << run.server_datagrams
               << " datagrams, asks " << run.asks << " taken " << run.taken << " immediates " << run.immediates
               << " threshold " << run.rule.threshold << " delay " << run.rule.max_ack_delay_ns << " reordering "
               << run.rule.reordering << " settled " << run.settled_delay_ns << " reductions " << run.state.reductions
               << " threshold covered " << run.threshold_covered << " lowerings " << run.lowerings << " peak "
               << run.peak_threshold << " settled " << run.settled_threshold;
}

// One transfer of a writer its send buffer holds, asking for acknowledgements.
struct HeldRun
{
    u64 goodput = 0U; // bytes per second
    u64 immediates = 0U;
    u64 server_acks = 0U;
    u64 server_datagrams = 0U;
    u64 threshold = 0U; // the server's
    u64 overflowed = 0U;
    bool threshold_covered = false;
    u64 lowerings = 0U;
};

std::ostream& operator<<(std::ostream& out, const HeldRun& run)
{
    return out << "goodput " << run.goodput << " immediates " << run.immediates << " server ACKs " << run.server_acks
               << " of " << run.server_datagrams << " threshold " << run.threshold << " overflowed " << run.overflowed
               << " threshold covered " << run.threshold_covered << " lowerings " << run.lowerings;
}
} // namespace

TEST_CASE("QUIC acknowledgement frequency: a sender asks for an ACK a quarter window or what its window queues, its "
          "probe timeout never assumes less delay than its peer takes, a lost ask goes again, and the transfer keeps "
          "its rate",
          "[net][net-path][quic-connection][ack-frequency]")
{
    // A path's rate and each way's delay, its buffer twice the bandwidth-delay product, and the threshold a full
    // buffer's transfer ends asking for.
    struct Geometry
    {
        u64 rate;
        u64 one_way_ns;
        u64 threshold;
    };
    const auto run = [](Geometry geometry, u32 ack_frequency, u64 drop_at)
    {
        // Stream windows and a send buffer tuned from 1 MiB up to 16 MiB, as a connection's are: with the suite's fixed
        // 1 MiB ones the 100 ms path's repairs, queued behind 400 ms, left the writer waiting up to 364 ms on credit,
        // and where that wait fell split each run into two modes 2.2% apart as the buffer moved by bytes.
        const Windows tuned{1U << 20U, 1U << 24U, 1U << 20U, 1U << 24U, 1U << 25U};
        Pair pair(CongestionPolicy{}, 5U, true, 0U, 0U, {}, tuned, ack_frequency);
        for (Path& path : pair.net->path)
        {
            path.delay_ns = geometry.one_way_ns;
        }
        pair.net->path[0].rate = geometry.rate;
        pair.net->path[0].buffer = static_cast<usize>(geometry.rate * 4U * geometry.one_way_ns / kNanosPerSecond);
        AskWatch watch(pair.client, pair.server, drop_at);
        pair.net->filter = &watch;
        pair.confirm();
        const u64 start_ns = pair.net->now;
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        AskRun out;
        out.goodput = bulk.read * 1000U * kMs / (pair.net->now - start_ns);
        REQUIRE(pair.net->run_until([&] { return pair.client.recovery().bytes_in_flight() == 0U; }));
        out.server_acks = pair.server.counters().acks_sent;
        out.server_datagrams = pair.server.counters().datagrams_received;
        out.asks = pair.client.counters().ack_requests;
        out.taken = pair.server.counters().ack_frequencies;
        out.immediates = pair.client.counters().immediate_acks;
        out.dropped = watch.dropped;
        out.first_ask = watch.first_ask;
        out.covered = watch.covered;
        out.threshold_covered = watch.threshold_covered;
        out.lowerings = watch.lowerings;
        out.peak_threshold = watch.peak_threshold;
        out.settled_delay_ns = AskWatch::pto_delay(pair.client);
        out.settled_threshold = pair.client.peer_ack_threshold();
        out.rule = pair.server.recovery().ack_rule();
        out.state = pair.client.congestion().state();
        CHECK(pair.client.state() == QuicConnectionState::Established);
        CHECK(pair.server.state() == QuicConnectionState::Established);
        return out;
    };
    // At 20 Mbit/s and 50 ms, then a short and a long path: each run with the extension against one without, the
    // second pair losing the datagram that carried the first ask in the run with it (the same datagram in both: the
    // runs are the same until then).
    u64 lowered = 0U; // runs whose server lowered its threshold while the client sent
    for (const Geometry geometry :
         {Geometry{2500000U, 25U * kMs, 31U}, Geometry{12500000U, 2U * kMs, 15U}, Geometry{1250000U, 100U * kMs, 31U}})
    {
        INFO("rate " << geometry.rate << ", one way " << geometry.one_way_ns);
        const AskRun off = run(geometry, 0U, AskWatch::kNone);
        const AskRun on = run(geometry, 3U, AskWatch::kNone);
        REQUIRE(on.first_ask != AskWatch::kNone);
        const AskRun off_lost = run(geometry, 0U, on.first_ask);
        const AskRun lost = run(geometry, 3U, on.first_ask);
        INFO("off: " << off << "\non: " << on << "\noff, lost: " << off_lost << "\nlost: " << lost);

        // Without the extension nothing is asked and the server keeps RFC 9000's rule: an ACK every second packet.
        for (const AskRun* plain : {&off, &off_lost})
        {
            CHECK(plain->asks == 0U);
            CHECK(plain->immediates == 0U);
            CHECK(plain->rule.threshold == 1U);
            CHECK(plain->server_acks * 3U >= plain->server_datagrams);
        }
        for (const auto& [asked, plain] : {std::pair{&on, &off}, std::pair{&lost, &off_lost}})
        {
            CHECK(asked->covered);
            CHECK(asked->asks >= 1U);
            CHECK(asked->immediates >= 1U);
            // The newest ask is the server's rule (a quarter of the round trip, at most 25 ms: the 200 ms path's),
            // and once it is acknowledged the probe timeout takes its delay alone; asking never adds an ACK.
            CHECK(asked->rule.reordering == kQuicPacketThreshold);
            if (geometry.one_way_ns >= 50U * kMs)
            {
                CHECK(asked->rule.max_ack_delay_ns == kQuicDefaultMaxAckDelay * kMs);
            }
            else
            {
                CHECK(asked->rule.max_ack_delay_ns < kQuicDefaultMaxAckDelay * kMs);
                CHECK(asked->rule.max_ack_delay_ns >= geometry.one_way_ns / 2U);
            }
            CHECK(asked->settled_delay_ns == asked->rule.max_ack_delay_ns);
            // So is the threshold the client takes the server to hold, which a lowering (the 4 ms path's 31 to 15;
            // after the loss, 7 to 3 on the 50 ms path and 3 to 1 on the 100 ms one) leaves larger until it arrives.
            // A run counts by whether its server held less than its peak while the client sent, not by where it
            // ended: those lost runs lower and rise again, and the 4 ms path's lost run dips 7 to 3 for 54 datagrams.
            CHECK(asked->threshold_covered);
            CHECK(asked->settled_threshold == asked->rule.threshold);
            lowered += (asked->lowerings != 0U) ? 1U : 0U;
            CHECK(asked->server_acks <= plain->server_acks);
            // At the rate without the extension. After the early loss CUBIC's window stays below the path's
            // bandwidth-delay product for the run and queues nothing, so the ask stays at an ACK every second packet:
            // asking for 8, a packet held the window until the ACK of its group, a byte's round trip read 58.8
            // against 54.6 ms at 20 Mbit/s and 50 ms, and that pair moved 7.4% less (1.35 against 1.46 MB/s).
            CHECK(asked->goodput * 100U >= plain->goodput * 98U);
        }
        // Where the window fills the buffer, a quarter of it or more is queued: an ACK for a quarter window (16
        // packets at 4 ms, 32 on the longer paths), a fourth of the ACKs or fewer.
        CHECK(on.rule.threshold == geometry.threshold);
        CHECK(on.server_acks * 4U <= off.server_acks);
        CHECK(lost.server_acks > on.server_acks); // the window that queues less asks for fewer packets an ACK
        CHECK(on.dropped == 0U);
        CHECK(on.taken <= on.asks);
        CHECK(off_lost.dropped == 1U);
        CHECK(lost.dropped == 1U);
        CHECK(lost.taken < lost.asks); // the lost one went again with the next Sequence Number, which the rule shows
    }
    // All four lowering runs, at every drop-tail buffer from 1,472 bytes below the case's to 1,472 above (2026-12-06).
    CHECK(lowered >= 4U);

    // A real-time controller reads the queue from each ACK's timing, so its path wants the server's own RFC 9000 rule:
    // a SCReAM or GCC sender asks nothing, and a CUBIC one that asked and is swapped live to it asks for that rule
    // again (2026-12-05, both ends asking over a LEO handover: SCReAM kept 1,210 to 1,521 of about 5,975 ACKs and
    // overflowed up to 59 datagrams where 24, and a GCC run took 23.4 s where 15.3, 17.0 with only the quarter-RTT
    // delay asked and 19.0 with only the reordering threshold).
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Scream, CongestionAlgorithm::Gcc})
    {
        INFO("algorithm " << static_cast<u32>(algorithm));
        CongestionPolicy real_time;
        real_time.algorithm = algorithm;
        const auto transfer = [](const CongestionPolicy& policy)
        {
            auto pair = std::make_unique<Pair>(policy, 5U, true, 0U, 0U, Storage{}, Windows{}, 3U);
            pair->net->path[0].rate = 2500000U;
            pair->net->path[0].buffer = 250000U;
            pair->confirm();
            return pair;
        };
        const auto pair = transfer(real_time);
        Bulk bulk{pair->client, pair->server, 4U << 20U};
        REQUIRE(pair->net->run_until([&] { return bulk.step(); }));
        CHECK(pair->client.counters().ack_requests == 0U);
        CHECK(pair->client.counters().immediate_acks == 0U);
        CHECK(pair->server.recovery().ack_rule().threshold == 1U);
        CHECK(pair->server.recovery().ack_rule().reordering == 1U);
        CHECK(pair->server.counters().acks_sent * 3U >= pair->server.counters().datagrams_received);

        const auto swapped = transfer(CongestionPolicy{});
        Bulk more{swapped->client, swapped->server, 4U << 20U};
        REQUIRE(swapped->net->run_until([&] { return more.step(); }));
        const u64 asked = swapped->client.counters().ack_requests;
        CHECK(asked >= 1U);
        CHECK(swapped->server.recovery().ack_rule().threshold > 1U);
        REQUIRE(swapped->client.set_congestion(real_time));
        more.total += 4U << 20U;
        REQUIRE(swapped->net->run_until([&] { return more.step(); }));
        const QuicAckRule& rule = swapped->server.recovery().ack_rule();
        CHECK(swapped->client.counters().ack_requests > asked);
        CHECK(rule.threshold == 1U);
        CHECK(rule.reordering == 1U);
        CHECK(rule.max_ack_delay_ns == kQuicDefaultMaxAckDelay * kMs);
        CHECK(swapped->client.peer_ack_threshold() == 1U);
    }

    // A side that did not send min_ack_delay is asked nothing; a side with the extension off asks nothing.
    for (const u32 ends : {1U, 2U})
    {
        INFO("ends " << ends);
        const AskRun one = run(Geometry{2500000U, 25U * kMs, 1U}, ends, AskWatch::kNone);
        CHECK(one.asks == 0U);
        CHECK(one.immediates == 0U);
        CHECK(one.rule.threshold == 1U);
    }
}

TEST_CASE("QUIC acknowledgement frequency: the last data buffered draws an IMMEDIATE_ACK, data that flow control "
          "holds does not (draft-ietf-quic-ack-frequency-14 section 8.1.1)",
          "[net][net-path][quic][ack-frequency]")
{
    // Section 8.1.1 asks for one "if no further data is buffered to be sent". A sender stopped by the peer's credit
    // has data buffered: an acknowledgement frees none of it, the peer's next update does.
    static constexpr u64 kWindow = 64U << 10U;
    Windows windows;
    windows.first = static_cast<u32>(kWindow);
    windows.most = static_cast<u32>(kWindow);
    Pair pair(CongestionPolicy{}, 5U, true, 0U, 0U, {}, windows, 3U);
    pair.confirm();
    QuicStreamSet& out = pair.client.streams();
    QuicStreamSet& in = pair.server.streams();
    u64 written = 0U;
    u64 read = 0U;
    const auto settle = [&](u64 received)
    {
        REQUIRE(pair.net->run_until(
            [&] { return in.received_end(kStream) == received && pair.client.recovery().bytes_in_flight() == 0U; }));
        return pair.client.counters().immediate_acks;
    };
    // Half the window, all of it sent: the last data packet asks for its ACK at once.
    static_cast<void>(write_pattern(out, kStream, written, kWindow / 2U, kStream, false));
    const u64 empty = settle(kWindow / 2U);
    CHECK(empty >= 1U);
    // The window and half again: the credit stops it with half a window buffered.
    static_cast<void>(write_pattern(out, kStream, written, kWindow * 3U / 2U, kStream, false));
    const u64 held = settle(kWindow);
    CHECK(held - empty == 1U); // the first packet after idle (the section's third paragraph), none at the credit's end
    // Read: the update lets the rest go, and its last packet asks again.
    static_cast<void>(drain(in, kStream, read, kStream));
    const u64 done = settle(kWindow * 3U / 2U);
    CHECK(done - held == 2U); // the first packet after idle and the last
    CHECK(pair.client.counters().ack_requests >= 1U);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC acknowledgement frequency: a writer its send buffer holds asks for no ACK its flight draws anyway, and "
          "asks where the peer may hold the whole flight or a repair",
          "[net][net-path][quic][ack-frequency]")
{
    // 10 Mbit/s, 2 ms each way and a 128 KiB queue unless named, the window opened at 64 packets so that the asked
    // threshold is 15 (an ACK each 16 packets): the writer always has more than the send buffer holds, so each burst
    // ends with the buffer full and every byte sent (section 8.1.1's last data, though the writer is not idle).
    static constexpr u64 kRate = 1250000U;
    const auto run = [](u32 send_bytes, u64 total, usize queue = 128U << 10U)
    {
        Windows windows;
        windows.send = send_bytes;
        CongestionPolicy policy;
        policy.initial_packets = kCongestionMaxInitialPackets;
        Pair pair(policy, 5U, true, 0U, 0U, {}, windows, 3U);
        for (Path& path : pair.net->path)
        {
            path.delay_ns = 2U * kMs;
        }
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = queue;
        AskWatch watch(pair.client, pair.server, AskWatch::kNone);
        pair.net->filter = &watch;
        pair.confirm();
        const u64 start_ns = pair.net->now;
        Bulk bulk{pair.client, pair.server, total};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
        HeldRun out;
        out.goodput = bulk.read * 1000U * kMs / (pair.net->now - start_ns);
        out.immediates = pair.client.counters().immediate_acks;
        out.server_acks = pair.server.counters().acks_sent;
        out.server_datagrams = pair.server.counters().datagrams_received;
        out.threshold = pair.server.recovery().ack_rule().threshold;
        out.overflowed = pair.net->overflowed[0];
        out.threshold_covered = watch.threshold_covered;
        out.lowerings = watch.lowerings;
        CHECK(pair.client.state() == QuicConnectionState::Established);
        return out;
    };
    // A 32 KiB buffer (26 packets) keeps more than the threshold in flight: each group of 16 draws its ACK, which
    // frees the buffer, so no end asks. Asking at each end (2026-12-05) sent 1,952 IMMEDIATE_ACKs and drew 1,985 ACKs
    // where 550 come, at 1,202,255 B/s where this moves 1,208,297.
    const HeldRun clocked = run(32U << 10U, 4U << 20U);
    INFO("clocked: " << clocked);
    CHECK(clocked.threshold_covered);
    CHECK(clocked.threshold == 15U);
    CHECK(clocked.overflowed == 0U);
    CHECK(clocked.immediates * 100U <= clocked.server_datagrams);
    CHECK(clocked.server_acks * 5U <= clocked.server_datagrams);
    CHECK(clocked.goodput * 100U >= kRate * 96U);
    // An 8 KiB buffer (6 packets) is a flight the peer may hold whole until its delay: its ends ask while the
    // threshold is 6 or more (509 asks where asking at every end sent 649).
    const HeldRun whole = run(8U << 10U, 1U << 20U);
    INFO("whole: " << whole);
    CHECK(whole.threshold_covered);
    CHECK(whole.threshold == 15U);
    CHECK(whole.immediates * 4U >= whole.server_acks * 3U);
    CHECK(whole.goodput * 100U >= kRate * 95U);
    // A 128 KiB buffer and window overflow a queue of three quarters of it: while a repair's ACK, which frees the
    // buffer's front, would wait for the threshold's packets after it, the end asks. The queue is set from the buffer,
    // not from the packets' fill: an equal 128 KiB queue overflowed only by the ACK frames' share of each packet (2
    // drops, 3 asks), and packets 61 bytes fuller kept the buffer inside it. At 96 KiB (2026-12-06) the row overflows
    // 24 datagrams with 22 asks at 1,197,876 B/s, and without the repair clause 2 asks at 1,183,780, under the bound
    // below; at 90 and 100 KiB 51 and 40 overflows with 25 asks, without the clause 1 ask and 0.1% faster: there
    // only the asks show the clause.
    const HeldRun repaired = run(128U << 10U, 1U << 20U, 96U << 10U);
    INFO("repaired: " << repaired);
    CHECK(repaired.threshold_covered);
    CHECK(repaired.lowerings >= 1U);
    CHECK(repaired.overflowed >= 1U);
    CHECK(repaired.immediates >= 3U);
    CHECK(repaired.goodput * 1000U >= kRate * 955U);
}

TEST_CASE("QUIC SCReAM: a deep drop-tail queue held near the delay target at a full link, where CUBIC fills it",
          "[net][net-path][quic-connection][scream]")
{
    // 16 Mbit/s and the Pair's 50 ms round trip under a 150 ms drop-tail buffer, without ECN marks: the queue delay
    // SCReAM reads is the RTT sample less its base, with the peer's ACK delay taken off (QuicRtt::adjusted_ns).
    static constexpr u64 kRate = 2000000U;
    static constexpr usize kBuffer = kRate / 1000U * 150U;
    static constexpr u64 kTargetQueue = kRate * kScreamQueueDelayTargetNs / (1000U * kMs);
    struct Run
    {
        u64 goodput = 0U;    // bytes per second over the second half
        u64 max_queued = 0U; // over the second half
        u64 overflowed = 0U;
        CongestionState state;
    };
    const auto run = [](const CongestionPolicy& policy)
    {
        Pair pair(policy, 5U);
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = kBuffer;
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 8U << 20U};
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }, 600000U * kMs));
        const u64 half_ns = pair.net->now;
        const u64 half_read = bulk.read;
        pair.net->max_queued[0] = 0U;
        const usize overflowed = pair.net->overflowed[0];
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }, 600000U * kMs));
        Run out;
        out.goodput = (bulk.read - half_read) * 1000U * kMs / (pair.net->now - half_ns);
        out.max_queued = pair.net->max_queued[0];
        out.overflowed = pair.net->overflowed[0] - overflowed;
        out.state = pair.client.congestion().state();
        CHECK(pair.client.state() == QuicConnectionState::Established);
        return out;
    };
    CongestionPolicy scream;
    scream.algorithm = CongestionAlgorithm::Scream;
    const Run delay = run(scream);
    const Run cubic = run(CongestionPolicy{});
    INFO("SCReAM goodput " << delay.goodput << " max queue " << delay.max_queued << " queue delay "
                           << delay.state.queue_delay_ns << " target " << delay.state.target_rate << " reductions "
                           << delay.state.reductions << "; CUBIC goodput " << cubic.goodput << " max queue "
                           << cubic.max_queued << " overflowed " << cubic.overflowed);
    CHECK(delay.overflowed == 0U);
    CHECK(delay.goodput >= kRate * 90U / 100U);
    CHECK(delay.max_queued <= kTargetQueue * 5U / 4U);
    CHECK(delay.state.queue_delay_ns < kScreamQueueDelayTargetNs);
    CHECK(cubic.max_queued >= 2U * delay.max_queued);

    // In L4S mode SCReAM marks ECT(1), validated like Prague's.
    scream.scalable_ecn = true;
    Pair pair(scream);
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 1U << 16U};
    REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
    CHECK(pair.client.ecn().state() == QuicEcnState::Capable);
    CHECK(pair.client.marking() == Ecn::Ect1);
    CHECK(pair.server.recovery().received(QuicSpace::Application).ecn().ect1 > 0U);
}

TEST_CASE("QUIC GCC: from ACK frames alone or from receive timestamps a transfer reaches the link and keeps a deep "
          "queue short of CUBIC's",
          "[net][net-path][quic-connection][gcc][receive-timestamps]")
{
    // 2 Mbit/s and the Pair's 50 ms round trip under a 300 ms drop-tail buffer. Without receive timestamps the trend
    // reads each ACK frame's largest packet: its RTT less the peer's ACK delay; with them, every packet's arrival at
    // the peer. From 288 kbit/s at 8% a second GCC needs about 25 s to reach the link; the transfer lasts past a
    // minute.
    static constexpr u64 kRate = 250000U;
    static constexpr usize kBuffer = kRate / 1000U * 300U;
    struct Run
    {
        u64 goodput = 0U;    // bytes per second over the second half
        u64 max_queued = 0U; // over the second half
        u64 overflowed = 0U;
        u64 timestamps = 0U; // packets the server's reports timed
        CongestionState state;
    };
    const auto run = [](const CongestionPolicy& policy, u64 times)
    {
        Pair pair(policy, 5U, true, times, times);
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = kBuffer;
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 16U << 20U};
        REQUIRE(pair.net->run_until([&] { return bulk.read >= bulk.total / 2U || bulk.step(); }, 900000U * kMs));
        const u64 half_ns = pair.net->now;
        const u64 half_read = bulk.read;
        pair.net->max_queued[0] = 0U;
        const usize overflowed = pair.net->overflowed[0];
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }, 900000U * kMs));
        Run out;
        out.goodput = (bulk.read - half_read) * 1000U * kMs / (pair.net->now - half_ns);
        out.max_queued = pair.net->max_queued[0];
        out.overflowed = pair.net->overflowed[0] - overflowed;
        out.timestamps = pair.client.counters().receive_timestamps;
        out.state = pair.client.congestion().state();
        CHECK(pair.client.state() == QuicConnectionState::Established);
        return out;
    };
    CongestionPolicy gcc;
    gcc.algorithm = CongestionAlgorithm::Gcc;
    const Run cubic = run(CongestionPolicy{}, 0U);
    for (const u64 times : {u64{0}, u64{kQuicMaxReceiveTimestamps}})
    {
        const Run delay = run(gcc, times);
        INFO("timestamps " << times << ": GCC goodput " << delay.goodput << " max queue " << delay.max_queued
                           << " target " << delay.state.target_rate << " estimate " << delay.state.bandwidth
                           << " reductions " << delay.state.reductions << " overflowed " << delay.overflowed
                           << " timed " << delay.timestamps << "; CUBIC goodput " << cubic.goodput << " max queue "
                           << cubic.max_queued << " overflowed " << cubic.overflowed);
        CHECK(delay.goodput >= kRate * 85U / 100U);
        CHECK(delay.state.reductions >= 1U);
        CHECK(delay.overflowed == 0U);
        CHECK(4U * delay.max_queued <= cubic.max_queued);
        // With them nearly every data packet is timed: 16 MiB is about 14000 packets.
        CHECK(((times == 0U) ? delay.timestamps == 0U : delay.timestamps >= 10000U));
    }
}

TEST_CASE("QUIC GCC: probes padded where a media source has too little find the path past its rate, from ACK frames "
          "alone or from receive timestamps",
          "[net][net-path][quic-connection][gcc][gcc-probe][receive-timestamps]")
{
    // 4 Mbit/s and the Pair's 50 ms round trip under a 300 ms buffer; the client writes 1250 bytes every 20 ms, 500
    // kbit/s. Without probes the estimate cannot pass 1.5 times what the source sends. The start's probes fill their
    // clusters with padding, and their acknowledgements (each ACK frame's arrival less its ACK delay, or the peer's
    // receive times) measure the path: 864 kbit/s, 1.7 and 3.5 Mbit/s, then the 5 Mbit/s ceiling, which the link
    // holds to 4.
    static constexpr u64 kRate = 500000U;
    static constexpr usize kBuffer = kRate / 1000U * 300U;
    static constexpr u64 kFrame = 1250U;
    static constexpr u64 kSource = kFrame * 50U;
    struct Run
    {
        u64 fills = 0U;
        u64 overflowed = 0U;
        u64 lag = 0U; // bytes written and not yet read at the end
        CongestionState state;
    };
    const auto run = [](bool probe, u64 times)
    {
        CongestionPolicy gcc;
        gcc.algorithm = CongestionAlgorithm::Gcc;
        gcc.probe = probe;
        Pair pair(gcc, 5U, true, times, times);
        pair.net->path[0].rate = kRate;
        pair.net->path[0].buffer = kBuffer;
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 0U};
        const u64 end = pair.net->now + 10000U * kMs;
        while (pair.net->now < end)
        {
            bulk.total += kFrame;
            static_cast<void>(bulk.step());
            pair.net->advance(pair.net->now + 20U * kMs);
        }
        static_cast<void>(bulk.step());
        Run out;
        out.fills = pair.client.counters().probe_fills;
        out.overflowed = pair.net->overflowed[0];
        out.lag = bulk.total - bulk.read;
        out.state = pair.client.congestion().state();
        CHECK(pair.client.state() == QuicConnectionState::Established);
        return out;
    };
    for (const u64 times : {u64{0}, u64{kQuicMaxReceiveTimestamps}})
    {
        const Run probed = run(true, times);
        const Run plain = run(false, times);
        INFO("timestamps " << times << ": with probes " << probed.fills << " padded packets, estimate "
                           << probed.state.bandwidth << ", target " << probed.state.target_rate << ", overflowed "
                           << probed.overflowed << ", lag " << probed.lag << "; without, estimate "
                           << plain.state.bandwidth << ", lag " << plain.lag);
        CHECK(probed.fills > 0U);
        CHECK(plain.fills == 0U);
        CHECK(probed.state.bandwidth >= 3U * kSource);
        CHECK(probed.state.bandwidth <= kRate);
        CHECK(plain.state.bandwidth < 2U * kSource);
        CHECK(probed.overflowed == 0U);
        CHECK(probed.lag <= 4U * kFrame); // the source's frames arrive within a few frame times
        CHECK(plain.lag >= 40U * kFrame); // a rate that starts under the source's falls behind it for seconds
    }
}

TEST_CASE("QUIC GCC: probes pad and find the path inside the window while the prober also receives data",
          "[net][net-path][quic-connection][gcc][gcc-probe]")
{
    // The client's 500 kbit/s source probes the path while the server sends it 1 Mbit/s back, so the client owes ACK
    // frames all along: its probes still pad and find the path, the bytes in flight stay inside the window (a probe's
    // room included), and the data back is read as it comes.
    static constexpr u64 kRate = 500000U;
    static constexpr u64 kFrame = 1250U;
    static constexpr u64 kBack = 2500U;
    CongestionPolicy gcc;
    gcc.algorithm = CongestionAlgorithm::Gcc;
    Pair pair(gcc, 5U);
    pair.net->path[0].rate = kRate;
    pair.net->path[0].buffer = kRate / 1000U * 300U;
    WindowWatch watch(pair.client);
    pair.net->filter = &watch;
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 0U};
    u64 back_total = 0U;
    u64 back_sent = 0U;
    u64 back_read = 0U;
    const u64 end = pair.net->now + 5000U * kMs;
    while (pair.net->now < end)
    {
        bulk.total += kFrame;
        static_cast<void>(bulk.step());
        back_total += kBack;
        if (pair.server.streams().recv_state(kStream) != QuicRecvState::None)
        {
            static_cast<void>(
                write_pattern(pair.server.streams(), kStream, back_sent, back_total, kStream + 1U, false));
        }
        static_cast<void>(drain(pair.client.streams(), kStream, back_read, kStream + 1U));
        pair.net->advance(pair.net->now + 20U * kMs);
    }
    INFO("padded " << pair.client.counters().probe_fills << ", peak in flight " << watch.peak << ", read back "
                   << back_read << " of " << back_total << ", estimate " << pair.client.congestion().state().bandwidth);
    CHECK(pair.client.state() == QuicConnectionState::Established);
    CHECK(pair.client.counters().probe_fills > 0U);
    CHECK_FALSE(watch.over);
    CHECK(watch.unmatched == 0U);
    CHECK(back_read + 20U * kBack >= back_total);
    CHECK(pair.client.congestion().state().bandwidth >= 3U * kFrame * 50U);
}

TEST_CASE("QUIC receive timestamps: reported only when both ends ask, and held over lossy, duplicating, reordering "
          "paths",
          "[net][net-path][quic-connection][receive-timestamps]")
{
    for (const u64 client_times : {u64{0}, u64{8}})
    {
        for (const u64 server_times : {u64{0}, u64{8}})
        {
            CongestionPolicy gcc;
            gcc.algorithm = CongestionAlgorithm::Gcc;
            Pair pair(gcc, 7U, true, client_times, server_times);
            pair.confirm();
            CHECK(pair.client.peer_parameters().max_receive_timestamps_per_ack == server_times);
            CHECK(pair.server.peer_parameters().max_receive_timestamps_per_ack == client_times);
            Bulk bulk{pair.client, pair.server, 1U << 18U};
            REQUIRE(pair.net->run_until([&] { return bulk.step(); }));
            INFO("client " << client_times << " server " << server_times);
            CHECK(pair.client.state() == QuicConnectionState::Established);
            CHECK(pair.server.state() == QuicConnectionState::Established);
            CHECK((pair.client.counters().receive_timestamps != 0U) == (client_times != 0U && server_times != 0U));
        }
    }
    for (usize seed = 1U; seed <= 4U; ++seed)
    {
        CongestionPolicy gcc;
        gcc.algorithm = CongestionAlgorithm::Gcc;
        Pair pair(gcc, seed, true, kQuicMaxReceiveTimestamps, kQuicMaxReceiveTimestamps);
        pair.net->rng.state = seed;
        for (Path& path : pair.net->path)
        {
            path.loss = 100U;
            path.duplicate = 50U;
            path.jitter_ns = 15U * kMs;
        }
        pair.confirm();
        Bulk bulk{pair.client, pair.server, 1U << 19U};
        REQUIRE(pair.net->run_until([&] { return bulk.step(); }, 600000U * kMs));
        INFO("seed " << seed);
        CHECK(pair.client.state() == QuicConnectionState::Established);
        CHECK(pair.client.counters().receive_timestamps > 100U);
        CHECK(pair.client.counters().timestamps_refused == 0U); // honest reports under loss, duplication and jitter
    }
}

TEST_CASE("QUIC client migration: a server, an unconfirmed handshake, the active path, another server, no spare ID and "
          "disable_active_migration are refused, changing nothing",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair;
    CHECK(pair.client.migrate(pair.socket(1U), pair.net->now) == QuicMigration::NotConfirmed);
    CHECK(pair.client.probe_path(pair.socket(1U), pair.net->now) == QuicMigration::NotConfirmed);
    pair.confirm();
    CHECK(pair.server.migrate(QuicPath{1U, pair.net->client_at}, pair.net->now) == QuicMigration::NotClient);
    CHECK(pair.client.migrate(pair.client.path(), pair.net->now) == QuicMigration::ActivePath);
    const QuicPath other{1U, Endpoint{IpAddress::v4(192, 0, 2, 99), 443U}};
    CHECK(pair.client.probe_path(other, pair.net->now) == QuicMigration::OtherServer);
    CHECK(pair.client.paths().find(other) == kQuicNoPath);
    Pair unbound(CongestionPolicy{}); // a client whose path names no server address has none to keep
    unbound.confirm();
    CHECK(unbound.client.migrate(QuicPath{1U, unbound.client.path().peer}, unbound.net->now) ==
          QuicMigration::OtherServer);
    // The client's active_connection_id_limit of 2 holds one spare ID of the server's: one new socket takes it.
    REQUIRE(pair.client.probe_path(pair.socket(1U), pair.net->now) == QuicMigration::Started);
    CHECK(pair.client.probe_path(pair.socket(1U), pair.net->now) == QuicMigration::Started); // known: nothing new
    CHECK(pair.client.probe_path(pair.socket(2U), pair.net->now) == QuicMigration::NoConnectionId);
    CHECK(pair.client.paths().find(pair.socket(2U)) == kQuicNoPath);
    CHECK(pair.client.path().socket == 0U);
    CHECK(pair.client.counters().migrations == 0U);

    Hosted disabled(0U, true);
    disabled.confirm();
    CHECK(disabled.client.probe_path(disabled.socket(1U), disabled.net->now) == QuicMigration::Disabled);
    CHECK(disabled.client.migrate(disabled.socket(1U), disabled.net->now) == QuicMigration::Disabled);
    CHECK(disabled.client.paths().find(disabled.socket(1U)) == kQuicNoPath);
}

TEST_CASE("QUIC client migration: a probe validates a new socket and moves nothing; the move restarts the path's "
          "state, the server follows and the old path is left",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair;
    Net& net = *pair.net;
    pair.confirm();
    constexpr u64 total = 1U << 19U;
    Bulk up{pair.client, pair.server, total};
    REQUIRE(net.run_until([&] { return up.step() || up.read >= total / 4U; }, 600000U * kMs));
    const usize sent_before = net.sent[0];
    REQUIRE(pair.client.probe_path(pair.socket(1U), net.now) == QuicMigration::Started);
    const usize probed = pair.client.paths().find(pair.socket(1U));
    REQUIRE(probed != kQuicNoPath);
    REQUIRE(net.run_until([&] { return pair.client.paths().proven(probed) || up.step(); }, 600000U * kMs));
    CHECK(pair.client.paths().proven(probed));
    CHECK(pair.client.path().socket == 0U); // probing moved nothing (section 9.1)
    CHECK(pair.server.path().peer == net.client_at);
    CHECK(pair.client.counters().path_validations >= 1U);
    CHECK(pair.client.recovery().path_floor() == 0U);
    CHECK(net.sent[0] > sent_before);

    REQUIRE(up.read < total);
    REQUIRE(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started);
    CHECK(pair.client.path().socket == 1U);
    CHECK(pair.client.counters().migrations == 1U);
    CHECK(pair.client.recovery().path_floor() != 0U); // nothing sent from the old socket counts for the new path
    CHECK(pair.client.congestion().window() == 12000U);
    // The server's datagrams still reach the path it left, until the server follows.
    CHECK(pair.client.paths().find(pair.socket(0U)) != kQuicNoPath);
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    // Proven and followed: the path it left is kept one validation timeout, so the server's check of it (section
    // 9.3.3) is answered there and ends validated, then forgotten and its peer ID retired.
    CHECK(net.run_until([&] { return pair.client.paths().find(pair.socket(0U)) == kQuicNoPath; },
                        pair.client.validation_timeout_ns()));
    CHECK(pair.server.path().peer == net.socket_at[0]);
    CHECK(pair.server.counters().migrations >= 1U);
    CHECK(pair.server.counters().path_validations >= 1U);
    CHECK(pair.server.counters().path_failures == 0U);
    CHECK(pair.server.address_validated());
    CHECK(pair.client.state() == QuicConnectionState::Established);
    CHECK(pair.server.state() == QuicConnectionState::Established);
}

// Notes the client's latest path MTU probe; once `moved`, carries no client datagram larger than `base`, so the path
// moved to proves no size above its base.
class ProbeWatch final : public Filter
{
public:
    explicit ProbeWatch(const QuicConnection& client) : m_client(client) {}

    bool drop(usize from, ConstSpan<u8> datagram) override
    {
        if (from != 0U)
        {
            return false;
        }
        if (moved)
        {
            return datagram.size() > base;
        }
        const QuicSentPacket* const packet = client_record(m_client, datagram);
        if (packet != nullptr && packet->path_probe)
        {
            probe = packet->number;
            probe_bytes = packet->bytes;
        }
        return false;
    }

    bool moved = false;
    usize base = 0U;
    u64 probe = kQuicNoPacket;
    u32 probe_bytes = 0U;

private:
    const QuicConnection& m_client;
};

TEST_CASE("QUIC client migration: a path MTU probe in flight across a move proves nothing of the path moved to when "
          "its acknowledgement arrives (RFC 9000 section 9.4)",
          "[net][net-path][quic-connection][client-migration][quic-pmtu]")
{
    Hosted pair;
    Net& net = *pair.net;
    ProbeWatch watch(pair.client);
    net.filter = &watch;
    // The client's datagrams over 1,400 bytes are lost: the first path's search, from the ceiling down, still runs
    // once the second socket is proven.
    constexpr usize carried = 1400U;
    net.path[0].mtu = carried;
    REQUIRE(net.run_until([&] { return pair.client.confirmed() && pair.server.confirmed(); }));
    REQUIRE(pair.client.probe_path(pair.socket(1U), net.now) == QuicMigration::Started);
    const usize probed = pair.client.paths().find(pair.socket(1U));
    REQUIRE(probed != kQuicNoPath);
    REQUIRE(net.run_until([&] { return pair.client.paths().proven(probed); }));
    const QuicRecovery& recovery = pair.client.recovery();
    const auto outstanding = [&](u64 number)
    {
        return number != kQuicNoPacket && recovery.unacknowledged_sent_ns(QuicSpace::Application, number) != kNeverNs;
    };
    // The first path's search sends a probe; the move leaves while it is in flight.
    REQUIRE(net.run_until([&] { return outstanding(watch.probe) && watch.probe_bytes <= carried; }));
    REQUIRE(pair.client.path_mtu().state() == QuicPmtuState::Searching);
    const u64 probe = watch.probe;
    REQUIRE(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started);
    REQUIRE(recovery.path_floor() > probe); // the restart: nothing sent before it counts for the new path
    const u32 base = pair.client.path_mtu().size();
    REQUIRE(base < watch.probe_bytes);
    const u64 lost = pair.client.path_mtu().counters().probes_lost;
    watch.base = base;
    watch.moved = true;
    // The server acknowledges the probe on the path left, then on the new one: that says nothing of the new path.
    REQUIRE(net.run_until([&] { return !outstanding(probe); }));
    CHECK(recovery.largest_acked(QuicSpace::Application) >= probe); // acknowledged, not given up
    CHECK(pair.client.path_mtu().size() == base);
    // Every probe of the new path is lost: the search there ends at its base, and a transfer completes.
    u64 id = 0U;
    REQUIRE(pair.client.streams().open(true, id) == QuicStreamError::None);
    REQUIRE(id == kStream);
    Bulk up{pair.client, pair.server, 1U << 19U};
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    CHECK(pair.client.path_mtu().size() == base);
    CHECK(pair.client.path_mtu().counters().probes_lost > lost);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC client migration: the path a move left answers the server's check of it for a validation timeout; a "
          "move back there starts at once, and a move elsewhere gives that path up first",
          "[net][net-path][quic-connection][client-migration]")
{
    // Each end's active_connection_id_limit: the default leaves no spare ID while the path left keeps its own.
    const u64 limit = GENERATE(kQuicDefaultActiveIdLimit, u64{4U});
    INFO("active_connection_id_limit " << limit);
    Hosted pair(0U, false, true, Preferred::None, limit);
    Net& net = *pair.net;
    pair.confirm();
    const QuicPath first = pair.socket(0U);
    // The server's datagrams to the first socket are lost until the client heard it follow the move, so the server's
    // check of the path left (RFC 9000 section 9.3.3) reaches the client by its resends, after the follow.
    net.down_in = 1U << 0U;
    REQUIRE(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started);
    pair.client.ping();
    REQUIRE(net.run_until([&] { return pair.server.path().peer == net.socket_at[0]; }));
    const u64 heard = pair.client.counters().datagrams_received;
    pair.client.ping();
    REQUIRE(net.run_until([&] { return pair.client.counters().datagrams_received > heard; }));
    CHECK(pair.checking_left());
    CHECK(pair.client.paths().find(first) != kQuicNoPath); // kept, the server followed
    net.down_in = 0U;
    REQUIRE(net.run_until([&] { return !pair.checking_left(); }));
    CHECK(pair.server.counters().path_failures == 0U); // answered on the path left (section 8.2.2)

    SECTION("forgotten a validation timeout after the follow")
    {
        CHECK(net.run_until([&] { return pair.client.paths().find(first) == kQuicNoPath; },
                            pair.client.validation_timeout_ns()));
    }
    SECTION("a move back there starts at once")
    {
        REQUIRE(pair.client.paths().find(first) != kQuicNoPath);
        CHECK(pair.client.migrate(first, net.now) == QuicMigration::Started);
        CHECK(pair.client.path() == first);
        pair.client.ping();
        CHECK(net.run_until([&] { return pair.server.path().peer == net.client_at && !pair.checking_left(); }));
        CHECK(pair.server.counters().path_failures == 0U);
    }
    SECTION("a move elsewhere gives the path left up: at once with a spare ID, else for the server's next ID")
    {
        REQUIRE(pair.client.paths().find(first) != kQuicNoPath);
        if (limit == kQuicDefaultActiveIdLimit)
        {
            CHECK(pair.client.migrate(pair.socket(2U), net.now) == QuicMigration::NoConnectionId);
            CHECK(pair.client.paths().find(first) == kQuicNoPath); // its ID retired (section 9.5)
            // The retirement leaves with the next packet; the server's answer to it issues the next ID.
            const u64 before = pair.client.counters().datagrams_received;
            pair.client.ping();
            REQUIRE(net.run_until([&] { return pair.client.counters().datagrams_received > before; }));
        }
        CHECK(pair.client.migrate(pair.socket(2U), net.now) == QuicMigration::Started);
        CHECK(pair.client.paths().find(first) == kQuicNoPath);
        CHECK(pair.client.path().socket == 2U);
    }
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC client migration: a path on a held socket gets nothing and changes nothing, while a path on another "
          "still leaves",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair(0U, false, false);
    pair.confirm();
    const u64 now = pair.net->now + (100U * kMs); // past any pacing of what confirm() left
    u8 out[1500];
    const Span<u8> room(out, sizeof(out));
    while (pair.client.send(room, now) != 0U)
    {
    }
    CHECK_FALSE(pair.client.held_back()); // nothing owed: nothing waits
    const auto unchanged = [&](u32 held)
    {
        const QuicConnectionCounters before = pair.client.counters();
        u64 numbers[kQuicSpaces] = {};
        for (usize space = 0U; space < kQuicSpaces; ++space)
        {
            numbers[space] = pair.client.next_packet_number(static_cast<QuicSpace>(space));
        }
        const Ecn marking = pair.client.marking();
        CHECK(pair.client.send(room, now, held) == 0U);
        CHECK(pair.client.held_back());
        CHECK(std::memcmp(&before, &pair.client.counters(), sizeof(before)) == 0);
        for (usize space = 0U; space < kQuicSpaces; ++space)
        {
            CHECK(pair.client.next_packet_number(static_cast<QuicSpace>(space)) == numbers[space]);
        }
        CHECK(pair.client.marking() == marking);
    };

    // The active path's socket held: the ping waits, then leaves once the socket is free.
    pair.client.ping();
    unchanged(0b01U);
    unchanged(0b11U);
    CHECK(pair.client.send(room, now, 0b10U) != 0U); // another socket held: the active path's leaves
    CHECK(pair.client.sent_path().socket == 0U);
    CHECK_FALSE(pair.client.held_back());

    // A probe on socket 1 leaves while socket 0 is held; held itself, it waits behind the active path's datagram.
    REQUIRE(pair.client.probe_path(pair.socket(1U), now) == QuicMigration::Started);
    pair.client.ping();
    usize written = pair.client.send(room, now, 0b10U);
    CHECK(written != 0U);
    CHECK(pair.client.sent_path().socket == 0U);
    CHECK(pair.client.held_back()); // the challenge waits for socket 1
    CHECK(pair.client.send(room, now, 0b10U) == 0U);
    CHECK(pair.client.held_back());
    written = pair.client.send(room, now, 0b01U);
    CHECK(written == kQuicMinInitialDatagram); // the probing datagram, padded to the floor
    CHECK(pair.client.sent_path() == pair.socket(1U));
    CHECK_FALSE(pair.client.held_back());

    // A closing connection's close waits for its socket too.
    pair.client.close(3U, {}, now);
    unchanged(0b01U);
    CHECK(pair.client.send(room, now, 0b10U) != 0U);
    CHECK(pair.client.sent_path().socket == 0U);
}

TEST_CASE("QUIC client migration: a move without probing, the old network gone at once, carries transfers both ways "
          "over paths that lose, duplicate and reorder",
          "[net][net-path][quic-connection][client-migration]")
{
    // Every entropy seed against each path seed: which of the move's challenges the paths lose is chance.
    for (usize entropy = 0U; entropy < 4U; ++entropy)
    {
        for (u64 seed = 1U; seed <= 3U; ++seed)
        {
            INFO("entropy " << entropy << ", path seed " << seed);
            Hosted pair(entropy);
            Net& net = *pair.net;
            net.rng.state = seed;
            for (Path& path : net.path)
            {
                path.loss = 20U;
                path.duplicate = 10U;
                path.jitter_ns = 10U * kMs;
            }
            pair.confirm();
            constexpr u64 total = 1U << 19U;
            Bulk up{pair.client, pair.server, total};
            u64 down_written = 0U;
            u64 down_read = 0U;
            const auto step = [&]
            {
                const bool up_done = up.step();
                if (pair.server.streams().recv_state(kStream) != QuicRecvState::None && down_written < total)
                {
                    static_cast<void>(write_pattern(pair.server.streams(), kStream, down_written, total, 7U, false));
                }
                if (pair.client.streams().recv_state(kStream) != QuicRecvState::None)
                {
                    static_cast<void>(drain(pair.client.streams(), kStream, down_read, 7U));
                }
                return up_done && down_read >= total;
            };
            REQUIRE(net.run_until([&] { return step() || (up.read >= total / 3U && down_read >= total / 3U); },
                                  600000U * kMs));
            REQUIRE(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started);
            net.down = 1U; // socket 0's network is gone
            // Both transfers end, and the move's validation, whose challenges these paths lose too, ends before its
            // deadline (RFC 9000 section 8.2.4) with socket 0's path given up; either may end first.
            REQUIRE(net.run_until(
                [&]
                {
                    const bool done = step();
                    return done && pair.client.paths().proven(pair.client.paths().active()) &&
                           pair.client.paths().find(pair.socket(0U)) == kQuicNoPath;
                },
                600000U * kMs));
            CHECK(pair.client.counters().path_failures == 0U);
            CHECK(pair.client.path().socket == 1U);
            CHECK(pair.server.path().peer == net.socket_at[0]);
            CHECK(pair.server.recovery().path_floor() != 0U);
            CHECK(pair.client.state() == QuicConnectionState::Established);
            CHECK(pair.server.state() == QuicConnectionState::Established);
        }
    }
}

TEST_CASE("QUIC client migration: a socket that reaches nothing fails validation, and the client reverts to the path "
          "before it; a probe that fails moves nothing",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair;
    Net& net = *pair.net;
    pair.confirm();
    net.down = 1U << 1U; // socket 1 reaches nothing
    constexpr u64 total = 1U << 18U;
    Bulk up{pair.client, pair.server, total};
    REQUIRE(net.run_until([&] { return up.step() || up.read >= total / 4U; }, 600000U * kMs));
    REQUIRE(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started);
    CHECK(pair.client.path().socket == 1U);
    REQUIRE(net.run_until([&] { return pair.client.path().socket == 0U; }, 600000U * kMs));
    CHECK(pair.client.counters().path_failures == 1U);
    CHECK(pair.client.counters().migrations == 2U); // there and back
    CHECK(pair.client.paths().find(pair.socket(1U)) == kQuicNoPath);
    // The ID the dead path took is retired and replaced: a probe of another socket finds one.
    net.down |= 1U << 2U;
    REQUIRE(net.run_until(
        [&] { return pair.client.probe_path(pair.socket(2U), net.now) != QuicMigration::NoConnectionId; },
        600000U * kMs));
    REQUIRE(pair.client.paths().find(pair.socket(2U)) != kQuicNoPath);
    REQUIRE(net.run_until([&] { return pair.client.counters().path_failures == 2U; }, 600000U * kMs));
    CHECK(pair.client.path().socket == 0U);
    CHECK(pair.client.counters().migrations == 2U);
    CHECK(pair.client.paths().find(pair.socket(2U)) == kQuicNoPath);
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    CHECK(pair.server.path().peer == net.client_at);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC client migration: moves one after another, back to the first socket too, each on the IDs the one "
          "before left",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair;
    Net& net = *pair.net;
    for (Path& path : net.path)
    {
        path.rate = 1000000U; // 8 Mbit/s and a 64 KB queue: the transfer outlasts four moves
        path.buffer = 64000U;
    }
    pair.confirm();
    constexpr u64 total = 1U << 24U;
    Bulk up{pair.client, pair.server, total};
    const auto settled = [&]
    {
        // The server follows the last move, and its check of the path before (section 9.3.3) ends: with
        // active_connection_id_limit 2 at both ends, the IDs the next move takes are the ones these leave.
        bool validating = false;
        for (usize index = 0U; index < kQuicMaxPaths; ++index)
        {
            validating = validating || (pair.server.paths().used(index) && pair.server.paths().validating(index));
        }
        const u32 socket = pair.client.path().socket;
        const Endpoint& at = (socket == 0U) ? net.client_at : net.socket_at[socket - 1U];
        return pair.server.path().peer == at && !validating && pair.client.paths().fallback() == kQuicNoPath;
    };
    const u32 order[] = {1U, 2U, 3U, 0U};
    for (const u32 socket : order)
    {
        INFO("socket " << socket);
        REQUIRE(net.run_until([&] { return up.step() || settled(); }, 600000U * kMs));
        // The server's replacement for the ID the client retired on leaving its last path may still be on its way.
        QuicMigration result = QuicMigration::NoConnectionId;
        REQUIRE(net.run_until(
            [&]
            {
                result = pair.client.migrate(pair.socket(socket), net.now);
                return result != QuicMigration::NoConnectionId;
            },
            600000U * kMs));
        REQUIRE(result == QuicMigration::Started);
        REQUIRE(up.read < total);
        REQUIRE(net.run_until([&] { return settled() || up.step(); }, 600000U * kMs));
        CHECK(pair.client.path().socket == socket);
        CHECK(pair.client.paths().proven(pair.client.paths().active()));
    }
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    CHECK(pair.client.counters().migrations == 4U);
    CHECK(pair.client.counters().path_failures == 0U);
    CHECK(pair.server.path().peer == net.client_at);
    CHECK(pair.server.counters().migrations == 4U);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC client migration: a quiet client's move reaches its server in a packet of its own",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair(0U, false, false);
    Net& net = *pair.net;
    pair.confirm();
    net.advance(net.now + 1000U * kMs); // nothing left to send or acknowledge
    REQUIRE(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started);
    // The server follows on the first datagram from socket 1, one way's 25 ms later.
    REQUIRE(net.run_until([&] { return pair.server.path().peer == net.socket_at[0]; }, 30U * kMs));
    REQUIRE(net.run_until([&] { return pair.client.paths().fallback() == kQuicNoPath; }, 10000U * kMs));
    CHECK(pair.client.paths().proven(pair.client.paths().active()));
    REQUIRE(net.run_until([&] { return pair.server.address_validated(); }, 10000U * kMs));
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC client migration: a quiet client that reverts from a path carrying one way tells its server at once",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair(0U, false, false);
    Net& net = *pair.net;
    pair.confirm();
    net.advance(net.now + 1000U * kMs);
    net.down_in = 1U << 1U; // the server's datagrams to socket 1 are lost; the client's from it arrive
    REQUIRE(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started);
    REQUIRE(net.run_until([&] { return pair.server.path().peer == net.socket_at[0]; }, 10000U * kMs));
    REQUIRE(net.run_until([&] { return pair.client.path().socket == 0U; }, 10000U * kMs));
    CHECK(pair.client.counters().path_failures == 1U);
    // Its return reaches the server one way's 25 ms later, in its first datagram from there.
    REQUIRE(net.run_until([&] { return pair.server.path().peer == net.client_at; }, 30U * kMs));
    CHECK(pair.client.state() == QuicConnectionState::Established);
    CHECK(pair.server.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC client migration: after a rebinding whose old mapping stands, a server frees the ID both of its paths "
          "hold for a move that waits",
          "[net][net-path][quic-connection][client-migration]")
{
    Hosted pair;
    Net& net = *pair.net;
    for (Path& path : net.path)
    {
        path.rate = 1000000U;
        path.buffer = 64000U;
    }
    pair.confirm();
    constexpr u64 total = 1U << 24U;
    Bulk up{pair.client, pair.server, total};
    REQUIRE(net.run_until([&] { return up.step() || up.read >= total / 8U; }, 600000U * kMs));
    // A NAT rebinding: the server follows on the same ID and checks the old mapping, which still answers.
    net.also_at[0] = net.client_at;
    net.client_at.port = 50001U;
    const auto quiet = [&]
    {
        bool validating = false;
        for (usize index = 0U; index < kQuicMaxPaths; ++index)
        {
            validating = validating || (pair.server.paths().used(index) && pair.server.paths().validating(index));
        }
        return !validating;
    };
    REQUIRE(net.run_until([&] { return up.step() || (pair.server.path().peer == net.client_at && quiet()); },
                          600000U * kMs));
    REQUIRE(pair.server.paths().find(QuicPath{0U, net.also_at[0]}) != kQuicNoPath);
    for (const u32 socket : {1U, 2U})
    {
        INFO("socket " << socket);
        QuicMigration result = QuicMigration::NoConnectionId;
        REQUIRE(net.run_until(
            [&]
            {
                result = pair.client.migrate(pair.socket(socket), net.now);
                return result != QuicMigration::NoConnectionId;
            },
            600000U * kMs));
        REQUIRE(result == QuicMigration::Started);
        REQUIRE(net.run_until(
            [&] { return up.step() || (pair.server.path().peer == net.socket_at[socket - 1U] && quiet()); },
            600000U * kMs));
        CHECK(pair.server.path().peer == net.socket_at[socket - 1U]);
    }
    // The two paths of the rebinding held one ID: both are forgotten so that it retires.
    CHECK(pair.server.paths().find(QuicPath{0U, net.also_at[0]}) == kQuicNoPath);
    CHECK(pair.server.paths().find(QuicPath{0U, net.client_at}) == kQuicNoPath);
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    CHECK(pair.client.counters().path_failures == 0U);
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

namespace
{
// Keeps a copy of the last client datagram that left. With `moved` set it loses the first one `moved` sends from
// the preferred address once there, the PATH_RESPONSE it carries with it: the server sees the move before its
// validation ends.
class Capture final : public Filter
{
public:
    bool drop(usize from, ConstSpan<u8> datagram) override
    {
        if (from != 0U)
        {
            return false;
        }
        std::memcpy(bytes, datagram.data(), datagram.size());
        size = datagram.size();
        const bool lose = moved != nullptr && !lost && moved->on_preferred_address();
        lost = lost || lose;
        return lose;
    }

    const QuicConnection* moved = nullptr;
    bool lost = false;
    u8 bytes[kDatagram] = {};
    usize size = 0U;
};

// Loses every datagram `client` sends to the server's first address once it is confirmed, and keeps the client IDs
// `server` held when it first sent from its preferred socket.
class FirstAddressDark final : public Filter
{
public:
    void sent(usize from, ConstSpan<u8> /*datagram*/) override
    {
        if (from == 1U && answered == 0U && server->sent_path().socket == 1U)
        {
            answered = server->peer_cid_count();
        }
    }

    bool drop(usize from, ConstSpan<u8> /*datagram*/) override
    {
        return from == 0U && client->confirmed() && client->sent_path().peer == kServerAt;
    }

    const QuicConnection* client = nullptr;
    const QuicConnection* server = nullptr;
    usize answered = 0U;
};

// Every path a server knows is on `socket`.
[[nodiscard]] bool all_on(const QuicConnection& server, u32 socket)
{
    for (usize index = 0U; index < kQuicMaxPaths; ++index)
    {
        if (server.paths().used(index) && server.paths().path(index).socket != socket)
        {
            return false;
        }
    }
    return true;
}
} // namespace

TEST_CASE("QUIC preferred address: once confirmed the client validates it and moves; the server answers there, moves "
          "only once it validated the client's path there, and then drops what reaches its first socket",
          "[net][net-path][quic-connection][preferred-address]")
{
    Hosted pair(0U, false, true, Preferred::Follow);
    Net& net = *pair.net;
    Capture capture;
    capture.moved = &pair.client;
    net.filter = &capture;
    REQUIRE(net.run_until([&] { return pair.client.confirmed() && pair.server.confirmed(); }));
    const QuicTransportParameters& offered = pair.client.peer_parameters();
    CHECK(offered.has_preferred_address);
    CHECK(offered.preferred_address.connection_id.bytes == sizeof(kNetServerCid));
    CHECK(pair.server.local_cid_count() == 2U); // sequence 1 is the preferred address's
    CHECK(pair.client.paths().find(QuicPath{0U, kPreferredAt}) != kQuicNoPath);
    CHECK_FALSE(pair.client.on_preferred_address()); // validated first (section 9.6.2)
    CHECK(pair.client.path().peer == kServerAt);

    // The server's datagrams stay on its first socket until it validated the client's path at its preferred one.
    bool early = false;
    bool client_first = false;
    REQUIRE(net.run_until(
        [&]
        {
            const QuicPaths& paths = pair.server.paths();
            early = early || (pair.server.path().socket == 1U && !paths.validated(paths.active()));
            client_first = client_first || (pair.client.on_preferred_address() && pair.server.path().socket == 0U);
            return pair.client.on_preferred_address() && pair.server.on_preferred_address();
        }));
    CHECK_FALSE(early);
    CHECK(client_first);
    CHECK(capture.lost);
    CHECK(pair.server.counters().path_validations >= 1U);
    CHECK(pair.client.path() == QuicPath{0U, kPreferredAt});
    CHECK(pair.server.path() == QuicPath{1U, net.client_at});
    CHECK(pair.client.counters().migrations == 1U);
    CHECK(pair.server.counters().migrations == 1U);
    CHECK(all_on(pair.server, 1U)); // its first socket's paths are left for good

    u64 id = 0U;
    REQUIRE(pair.client.streams().open(true, id) == QuicStreamError::None);
    Bulk up{pair.client, pair.server, 1U << 18U};
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    // The server followed: the path left is forgotten a validation timeout later.
    CHECK(net.run_until([&] { return pair.client.paths().find(QuicPath{0U, kServerAt}) == kQuicNoPath; },
                        pair.client.validation_timeout_ns()));
    CHECK(pair.client.counters().path_failures == 0U);
    CHECK(pair.server.counters().path_failures == 0U);

    // A datagram still reaching the first socket is dropped unread.
    REQUIRE(capture.size != 0U);
    const QuicConnectionCounters before = pair.server.counters();
    pair.server.receive(QuicPath{0U, net.client_at}, Span<u8>(capture.bytes, capture.size), Ecn::NotEct, net.now);
    CHECK(pair.server.counters().foreign_datagrams == before.foreign_datagrams + 1U);
    CHECK(pair.server.counters().packets_opened == before.packets_opened);
    CHECK(pair.server.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC preferred address: the client's challenge there carries its connection IDs, so a server that reads "
          "nothing else of the client's after confirmation has one unused to answer from its preferred socket",
          "[net][net-path][quic-connection][preferred-address]")
{
    // A server answers from a new address only with an ID it has not used elsewhere (RFC 9000 section 9.5); the
    // client issues its IDs once confirmed, in the same send as the challenge, and its active path's may arrive later.
    Hosted pair(0U, false, true, Preferred::Follow);
    Net& net = *pair.net;
    FirstAddressDark dark;
    dark.client = &pair.client;
    dark.server = &pair.server;
    net.filter = &dark;
    REQUIRE(net.run_until([&] { return pair.client.confirmed(); }));
    const usize issued = pair.server.peer_cid_count();
    REQUIRE(net.run_until([&] { return pair.client.on_preferred_address() && pair.server.on_preferred_address(); }));
    CHECK(issued == 1U);
    CHECK(dark.answered > issued);
    CHECK(pair.client.path() == QuicPath{0U, kPreferredAt});
    CHECK(pair.server.path() == QuicPath{1U, net.client_at});
    CHECK(pair.client.counters().path_failures == 0U);
    CHECK(pair.server.counters().path_failures == 0U);
}

TEST_CASE("QUIC preferred address: a preferred socket that reaches nothing fails validation, and the client stays at "
          "the first address",
          "[net][net-path][quic-connection][preferred-address]")
{
    Hosted pair(0U, false, true, Preferred::Follow);
    Net& net = *pair.net;
    net.server_down = 0b10U;
    REQUIRE(net.run_until([&] { return pair.client.confirmed(); }));
    const usize issued = pair.server.peer_cid_count();
    CHECK(issued == 1U);
    pair.confirm();
    Bulk up{pair.client, pair.server, 1U << 18U};
    REQUIRE(net.run_until([&]
                          { return up.step() && pair.client.paths().find(QuicPath{0U, kPreferredAt}) == kQuicNoPath; },
                          600000U * kMs));
    CHECK_FALSE(pair.client.on_preferred_address());
    CHECK_FALSE(pair.server.on_preferred_address());
    CHECK(pair.client.path() == QuicPath{0U, kServerAt});
    CHECK(pair.server.path().socket == 0U);
    CHECK(pair.client.counters().path_failures >= 1U);
    CHECK(pair.client.counters().migrations == 0U);
    CHECK(pair.client.state() == QuicConnectionState::Established);
    CHECK(pair.server.peer_cid_count() > issued); // the IDs its challenges carried came again on the first path
}

TEST_CASE("QUIC preferred address: a client that does not follow it moves only when told, migrate() waiting for the "
          "validation; disable_active_migration closes the handshake address alone",
          "[net][net-path][quic-connection][preferred-address]")
{
    const QuicPath preferred{0U, kPreferredAt};
    {
        Hosted pair(0U, true, true, Preferred::Manual);
        Net& net = *pair.net;
        pair.confirm();
        CHECK(pair.client.paths().find(preferred) == kQuicNoPath); // nothing by itself
        CHECK(pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Disabled);
        REQUIRE(pair.client.probe_path(preferred, net.now) == QuicMigration::Started);
        const usize probed = pair.client.paths().find(preferred);
        REQUIRE(probed != kQuicNoPath);
        REQUIRE(net.run_until([&] { return pair.client.paths().proven(probed); }));
        CHECK(pair.client.path().peer == kServerAt); // a probe moves nothing
        CHECK_FALSE(pair.client.on_preferred_address());

        // Proven: the move is at once, and the server follows once it validated the path.
        REQUIRE(pair.client.migrate(preferred, net.now) == QuicMigration::Started);
        CHECK(pair.client.path() == preferred);
        CHECK(pair.client.on_preferred_address());
        REQUIRE(net.run_until([&] { return pair.server.on_preferred_address(); }));

        // The handshake address is left for good; from the preferred one, the client's own moves are open.
        CHECK(pair.client.probe_path(QuicPath{1U, kServerAt}, net.now) == QuicMigration::OtherServer);
        CHECK(pair.client.migrate(QuicPath{1U, kServerAt}, net.now) == QuicMigration::OtherServer);
        pair.client.ping();
        REQUIRE(net.run_until([&] { return pair.client.paths().fallback() == kQuicNoPath; }));
        REQUIRE(net.run_until(
            [&] { return pair.client.migrate(QuicPath{1U, kPreferredAt}, net.now) == QuicMigration::Started; }));
        REQUIRE(net.run_until([&] { return pair.server.path().peer == net.socket_at[0]; }));
        CHECK(pair.server.path().socket == 1U);
        CHECK(pair.client.state() == QuicConnectionState::Established);
    }
    {
        // Not proven: migrate() starts the validation and moves once it ends.
        Hosted pair(0U, false, true, Preferred::Manual);
        Net& net = *pair.net;
        pair.confirm();
        REQUIRE(pair.client.migrate(preferred, net.now) == QuicMigration::Started);
        CHECK(pair.client.path().peer == kServerAt);
        CHECK_FALSE(pair.client.on_preferred_address());
        CHECK(pair.client.counters().migrations == 0U);
        REQUIRE(net.run_until([&] { return pair.client.on_preferred_address(); }));
        CHECK(pair.client.path() == preferred);
        REQUIRE(net.run_until([&] { return pair.server.on_preferred_address(); }));
    }
    {
        // A move asked for and still validating follows the client to the socket it moves to meanwhile: the socket
        // left behind never draws it back.
        Hosted pair(0U, false, true, Preferred::Manual, 4U);
        Net& net = *pair.net;
        pair.confirm();
        net.server_down = 0b10U; // the validation from socket 0 is held back
        REQUIRE(pair.client.migrate(preferred, net.now) == QuicMigration::Started);
        net.advance(net.now + 50U * kMs);
        REQUIRE(net.run_until([&] { return pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started; }));
        CHECK(pair.client.paths().find(preferred) == kQuicNoPath);
        CHECK(pair.client.paths().find(QuicPath{1U, kPreferredAt}) != kQuicNoPath);
        net.server_down = 0U;
        REQUIRE(
            net.run_until([&] { return pair.client.on_preferred_address() && pair.server.on_preferred_address(); }));
        CHECK(pair.client.path() == QuicPath{1U, kPreferredAt});
        CHECK(pair.server.path() == QuicPath{1U, net.socket_at[0]});
    }
}

TEST_CASE("QUIC preferred address: a client that moves before reaching it validates it again from its new socket, "
          "and moves there as its first network goes",
          "[net][net-path][quic-connection][preferred-address]")
{
    // Each new address of either end takes an ID of the other's (section 9.5): the client's second socket to both
    // server addresses, and the server's preferred one to both client addresses, need four at each end.
    Hosted pair(0U, false, true, Preferred::Follow, 4U);
    Net& net = *pair.net;
    REQUIRE(net.run_until([&] { return pair.client.confirmed() && pair.server.confirmed(); }));
    REQUIRE_FALSE(pair.client.on_preferred_address());
    REQUIRE(pair.client.paths().find(QuicPath{0U, kPreferredAt}) != kQuicNoPath);
    net.down = 0b1U; // socket 0's network is gone
    REQUIRE(net.run_until([&] { return pair.client.migrate(pair.socket(1U), net.now) == QuicMigration::Started; }));
    CHECK(pair.client.paths().find(QuicPath{0U, kPreferredAt}) == kQuicNoPath); // left with its socket
    CHECK(pair.client.paths().find(QuicPath{1U, kPreferredAt}) != kQuicNoPath);
    // Within a few round trips: the server answers the probe once an ID of the client's reaches it.
    REQUIRE(net.run_until([&] { return pair.client.on_preferred_address() && pair.server.on_preferred_address(); },
                          500U * kMs));
    CHECK(pair.client.path() == QuicPath{1U, kPreferredAt});
    CHECK(pair.server.path() == QuicPath{1U, net.socket_at[0]});
    u64 id = 0U;
    REQUIRE(pair.client.streams().open(true, id) == QuicStreamError::None);
    Bulk up{pair.client, pair.server, 1U << 18U};
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    CHECK(all_on(pair.server, 1U));
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC preferred address: a client its NAT rebinds on its way there keeps its ID, which the server's path "
          "from the new address shares, and the server validates that path and moves there",
          "[net][net-path][quic-connection][preferred-address]")
{
    Hosted pair(0U, false, true, Preferred::Follow);
    Net& net = *pair.net;
    REQUIRE(net.run_until([&] { return pair.client.on_preferred_address(); }));
    REQUIRE_FALSE(pair.server.on_preferred_address());
    const QuicPaths& paths = pair.server.paths();
    const usize first = paths.find(QuicPath{1U, net.client_at});
    REQUIRE(first != kQuicNoPath);
    const u64 held = paths.peer_sequence(first);
    // The server holds two of the client's IDs (the default limit): its first socket's path's and this one's. The
    // NAT maps the client elsewhere and forgets the old mapping; the client kept its ID, so the new path shares the
    // one sent to the path it rebinds (RFC 9000 section 9.5), validates and takes the move at once.
    net.client_at.port = 50001U;
    const QuicPath rebound{1U, net.client_at};
    pair.client.ping();
    REQUIRE(net.run_until([&] { return paths.find(rebound) != kQuicNoPath; }));
    CHECK(paths.peer_sequence(paths.find(rebound)) == held);
    REQUIRE(net.run_until([&] { return pair.server.on_preferred_address(); }, 1000U * kMs));
    CHECK(pair.server.path() == rebound);
    CHECK(paths.validated(paths.active()));
    u64 id = 0U;
    REQUIRE(pair.client.streams().open(true, id) == QuicStreamError::None);
    Bulk up{pair.client, pair.server, 1U << 18U};
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    CHECK(all_on(pair.server, 1U));
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

namespace
{
// Loses what a server sends from its preferred socket while `armed`.
class PreferredLoss final : public Filter
{
public:
    explicit PreferredLoss(const QuicConnection& server) : m_server(server) {}

    bool drop(usize from, ConstSpan<u8> /*datagram*/) override
    {
        return armed && from == 1U && m_server.sent_path().socket == 1U;
    }

    bool armed = false;

private:
    const QuicConnection& m_server;
};
} // namespace

TEST_CASE("QUIC preferred address: until the server validated its client's path there, it sends from its first "
          "socket to the address the client moved from, when validated there",
          "[net][net-path][quic-connection][preferred-address]")
{
    Hosted pair(0U, false, true, Preferred::Manual);
    Net& net = *pair.net;
    PreferredLoss loss(pair.server);
    net.filter = &loss;
    pair.confirm();
    const QuicPaths& paths = pair.server.paths();
    const auto quiet = [&]
    {
        bool validating = false;
        for (usize index = 0U; index < kQuicMaxPaths; ++index)
        {
            validating = validating || (paths.used(index) && paths.validating(index));
        }
        return !validating;
    };
    // The NAT maps the client from a to b and back, each mapping standing: the server's first socket validates both
    // and is back at a.
    const Endpoint a = net.client_at;
    const Endpoint b{a.address, 50001U};
    for (const Endpoint& to : {b, a})
    {
        net.also_at[0] = net.client_at;
        net.client_at = to;
        pair.client.ping();
        REQUIRE(net.run_until([&] { return pair.server.path().peer == to && quiet(); }, 5000U * kMs));
    }
    const usize at_b = paths.find(QuicPath{0U, b});
    REQUIRE(at_b != kQuicNoPath);
    REQUIRE(paths.validated(at_b));
    // The client proves the preferred address from a.
    const QuicPath preferred{0U, kPreferredAt};
    REQUIRE(pair.client.probe_path(preferred, net.now) == QuicMigration::Started);
    REQUIRE(net.run_until([&] { return pair.client.paths().proven(pair.client.paths().find(preferred)); }));
    // Then to b for good while the client moves to the preferred address, whose path from b the server cannot
    // validate yet: its first socket follows the client to b meanwhile (section 9.6.2), and it moves once it can.
    net.client_at = b;
    net.also_at[0] = Endpoint{};
    loss.armed = true;
    REQUIRE(pair.client.migrate(preferred, net.now) == QuicMigration::Started);
    REQUIRE(pair.client.on_preferred_address());
    REQUIRE(paths.find(QuicPath{1U, b}) == kQuicNoPath);
    REQUIRE(net.run_until([&] { return paths.find(QuicPath{1U, b}) != kQuicNoPath; }, 1000U * kMs));
    CHECK(pair.server.path() == QuicPath{0U, b});
    CHECK_FALSE(pair.server.on_preferred_address());
    loss.armed = false;
    REQUIRE(net.run_until([&] { return pair.server.on_preferred_address(); }, 5000U * kMs));
    CHECK(pair.server.path() == QuicPath{1U, b});
    Bulk up{pair.client, pair.server, 1U << 18U};
    REQUIRE(net.run_until([&] { return up.step(); }, 600000U * kMs));
    CHECK(all_on(pair.server, 1U));
    CHECK(pair.client.state() == QuicConnectionState::Established);
}

TEST_CASE("QUIC preferred address: the move carries transfers both ways over paths that lose, duplicate and reorder",
          "[net][net-path][quic-connection][preferred-address]")
{
    for (u64 seed = 1U; seed <= 3U; ++seed)
    {
        INFO("seed " << seed);
        Hosted pair(seed, false, true, Preferred::Follow);
        Net& net = *pair.net;
        net.rng.state = seed;
        for (Path& path : net.path)
        {
            path.loss = 20U;
            path.duplicate = 10U;
            path.jitter_ns = 10U * kMs;
        }
        pair.confirm();
        constexpr u64 total = 1U << 18U;
        Bulk up{pair.client, pair.server, total};
        u64 back_sent = 0U;
        u64 back_read = 0U;
        REQUIRE(net.run_until(
            [&]
            {
                const bool upward = up.step();
                if (pair.server.streams().recv_state(kStream) != QuicRecvState::None && back_sent < total)
                {
                    static_cast<void>(
                        write_pattern(pair.server.streams(), kStream, back_sent, total, kStream + 1U, false));
                }
                static_cast<void>(drain(pair.client.streams(), kStream, back_read, kStream + 1U));
                return upward && back_read >= total && pair.server.on_preferred_address();
            },
            600000U * kMs));
        CHECK(pair.client.on_preferred_address());
        CHECK(pair.client.path() == QuicPath{0U, kPreferredAt});
        CHECK(pair.server.path() == QuicPath{1U, net.client_at});
        CHECK(pair.client.state() == QuicConnectionState::Established);
        CHECK(pair.server.state() == QuicConnectionState::Established);
    }
}

TEST_CASE("QUIC preferred address: configurations out of range, a server without IDs or opened on that socket, an "
          "address of the other family, an IPv4-mapped path, and a server without one",
          "[net][net-path][quic-connection][preferred-address]")
{
    Identity identity;
    CountingAllocator allocator;
    const auto ready = [&](const QuicConnectionConfig& config)
    {
        return QuicConnection(allocator, config).ready();
    };
    QuicConnectionConfig server = config_for(QuicSide::Server, identity, QuicVersion::V1, 1U);
    server.parameters.has_preferred_address = true;
    server.preferred_socket = 1U;
    CHECK_FALSE(ready(server)); // neither family given
    server.parameters.preferred_address.ipv4[0] = 192U;
    CHECK_FALSE(ready(server)); // an address without a port
    server.parameters.preferred_address.ipv4_port = 4433U;
    CHECK(ready(server));
    server.parameters.preferred_address.connection_id.bytes = 8U;
    CHECK_FALSE(ready(server)); // the connection issues its ID
    server.parameters.preferred_address.connection_id.bytes = 0U;
    QuicConnectionConfig client = config_for(QuicSide::Client, identity, QuicVersion::V1, 1U);
    client.parameters = server.parameters;
    CHECK_FALSE(ready(client)); // a server's parameter

    // Without IDs a server cannot issue sequence 1: it refuses to start.
    QuicConnection unrouted(allocator, server);
    REQUIRE(unrouted.ready());
    QuicAccept accept;
    accept.local_cid = ConstSpan<u8>(kNetServerCid, sizeof(kNetServerCid));
    accept.client_dcid = ConstSpan<u8>(kInitialDcid, sizeof(kInitialDcid));
    accept.client_scid = ConstSpan<u8>(kClientCid, sizeof(kClientCid));
    accept.original_dcid = accept.client_dcid;
    CHECK_FALSE(unrouted.accept(accept, kStartNs));

    {
        Hosted there(0U, false, true, Preferred::OpenedThere);
        there.confirm();
        CHECK_FALSE(there.client.peer_parameters().has_preferred_address);
        CHECK(there.server.local_cid_count() == 2U); // its next ID as a NEW_CONNECTION_ID frame
    }
    {
        // An IPv4 client never follows an IPv6 address by itself, and may still probe it.
        Hosted other(0U, false, true, Preferred::V6Only);
        other.confirm();
        CHECK(other.client.peer_parameters().has_preferred_address);
        const QuicPath v6{0U, Hosted::preferred_v6()};
        CHECK(other.client.paths().find(v6) == kQuicNoPath);
        CHECK(other.client.probe_path(v6, other.net->now) == QuicMigration::Started);
        CHECK_FALSE(other.client.on_preferred_address());
    }
    {
        // A client whose server address is IPv4-mapped follows the address in that form.
        Hosted v4_mapped(0U, false, true, Preferred::Mapped);
        Net& net = *v4_mapped.net;
        REQUIRE(net.run_until(
            [&] { return v4_mapped.client.on_preferred_address() && v4_mapped.server.on_preferred_address(); }));
        CHECK(v4_mapped.client.path() == QuicPath{0U, mapped(kPreferredAt)});
    }
    {
        // A client whose path names no server address never follows one, nor probes it.
        Hosted unbound(0U, false, true, Preferred::Unbound);
        unbound.confirm();
        REQUIRE(unbound.client.peer_parameters().has_preferred_address);
        CHECK(unbound.client.paths().find(QuicPath{0U, kPreferredAt}) == kQuicNoPath);
        CHECK(unbound.client.probe_path(QuicPath{0U, kPreferredAt}, unbound.net->now) == QuicMigration::OtherServer);
        unbound.net->advance(unbound.net->now + 2000U * kMs);
        CHECK_FALSE(unbound.client.on_preferred_address());
        CHECK(unbound.client.counters().migrations == 0U);
    }
    {
        // A server without one drops what reaches any socket but its active path's.
        Hosted plain;
        Capture capture;
        plain.net->filter = &capture;
        plain.confirm();
        REQUIRE(capture.size != 0U);
        const QuicConnectionCounters before = plain.server.counters();
        plain.server.receive(QuicPath{1U, plain.net->client_at}, Span<u8>(capture.bytes, capture.size), Ecn::NotEct,
                             plain.net->now);
        CHECK(plain.server.counters().foreign_datagrams == before.foreign_datagrams + 1U);
        CHECK(plain.server.counters().packets_opened == before.packets_opened);
    }
}

namespace
{
// A LEO access link at the client (#handover), as Starlink's are measured: every `period` from `first` its terminal
// hands over, losing each datagram that crosses its link in the first `outage` (the client's as they leave the
// bottleneck, the server's as they reach the terminal) and adding `spike` to each one-way delay for `spike_for` from
// the event.
class Handovers final : public Filter
{
public:
    Handovers(Net& net, u64 first, u64 period, u64 outage, u64 spike, u64 spike_for)
        : m_net(net), m_base_ns(net.path[0].delay_ns), m_first_ns(first), m_period_ns(period), m_spike_ns(spike),
          m_spike_for_ns(spike_for)
    {
        for (Path& path : net.path)
        {
            path.outage_first_ns = first;
            path.outage_period_ns = period;
            path.outage_ns = outage;
        }
        net.path[1].outage_after_ns = m_base_ns;
    }

    void sent(usize from, ConstSpan<u8> /*datagram*/) override
    {
        settle();
        if (from == 0U && handover_covers(watched, m_net.now))
        {
            m_overflowed = m_net.overflowed[0];
            m_outaged = m_net.outaged[0];
            m_covered = true;
        }
    }

    // Counts what the path did to the last covered client datagram: the network decides as it is sent.
    void settle()
    {
        if (m_covered)
        {
            covered_dropped += m_net.overflowed[0] - m_overflowed;
            covered_taken += m_net.outaged[0] - m_outaged;
            m_covered = false;
        }
    }

    bool drop(usize from, ConstSpan<u8> /*datagram*/) override
    {
        if (from == 0U && m_net.now >= drop_at)
        {
            drop_at = kNeverNs; // the one other loss asked for
            return true;
        }
        return false;
    }

    // Both paths' one-way delay as of now, and no handover from stop_at; called between events.
    void follow()
    {
        if (m_net.now >= stop_at)
        {
            for (Path& path : m_net.path)
            {
                path.outage_ns = 0U;
            }
        }
        const bool spiking =
            m_net.now >= m_first_ns && m_net.now < stop_at && (m_net.now - m_first_ns) % m_period_ns < m_spike_for_ns;
        for (Path& path : m_net.path)
        {
            path.delay_ns = m_base_ns + (spiking ? m_spike_ns : 0U);
        }
    }

    // These handovers on the connection's clock, moved by `shift` (a wrong schedule).
    [[nodiscard]] HandoverSchedule schedule(u64 before, u64 after, u64 shift) const
    {
        HandoverSchedule out;
        out.period_ns = m_period_ns;
        out.phase_ns = (m_first_ns + shift) % m_period_ns;
        out.before_ns = before;
        out.after_ns = after;
        return out;
    }

    [[nodiscard]] u64 first_ns() const { return m_first_ns; }
    [[nodiscard]] u64 taken() const { return m_net.outaged[0] + m_net.outaged[1]; }

    u64 drop_at = kNeverNs; // the first client datagram sent from then is lost too
    u64 stop_at = kNeverNs; // the link hands over no more from then
    // The client's schedule (a learned one while it is in force), and of the client datagrams it covers as they are
    // sent, those the queue dropped and the handovers took.
    HandoverSchedule watched;
    u64 covered_dropped = 0U;
    u64 covered_taken = 0U;

private:
    Net& m_net;
    u64 m_base_ns;
    u64 m_first_ns;
    u64 m_period_ns;
    u64 m_spike_ns;
    u64 m_spike_for_ns;
    usize m_overflowed = 0U;
    usize m_outaged = 0U;
    bool m_covered = false;
};

constexpr u64 kLeoRate = 1250000U; // 10 Mbit/s
constexpr u64 kLeoOneWay = 20U * kMs;
constexpr u64 kLeoFirst = 3000U * kMs; // the first handover, from confirmation
constexpr u64 kLeoAfter = 2000U * kMs; // what follows a handover, measured

// What the client's schedule is: none, the handovers' own, one 7 s off them, or one it learns.
enum class Aware : u8
{
    None,
    True,
    Wrong,
    Learned,
};

// A LEO link's handovers: their outage, delay spike and its length; a genuine loss `genuine_at_ns` after
// confirmation (kNeverNs: none); the schedule's guard after each event.
struct LeoLink
{
    u64 outage_ns = 60U * kMs;
    u64 spike_ns = 30U * kMs;
    u64 spike_for_ns = 150U * kMs;
    u64 genuine_at_ns = kNeverNs;
    u64 guard_after_ns = kStarlinkHandoverGuardNs;
    u64 guard_before_ns = kStarlinkHandoverGuardNs;
    u64 period_ns = kStarlinkHandoverPeriodNs; // the handovers' on the connection's clock
    u64 learn_period_ns = 0U;                  // the period a learner is told (0: period_ns)
    u64 measure_from_ns = 0U;                  // handovers before then are not measured
    u64 after_ns = kLeoAfter;                  // what is measured after each
    u64 stop_ns = kNeverNs;                    // no handover from then
    u64 first_ns = kLeoFirst;                  // the first handover, from confirmation
    usize seed = 3U;                           // the fixture's
};

// What a transfer over a LEO link showed.
struct LeoRun
{
    u64 elapsed_ns = 0U;
    u64 handovers_lost = 0U;  // datagrams the handovers took
    u64 handover_losses = 0U; // the client's losses it kept from congestion control
    u64 outages = 0U;         // the handovers that began before the transfer ended
    u64 outages_taking = 0U;  // the handovers' outages that took a client datagram
    u64 outages_acking = 0U;  // ... and those that took a server datagram
    u64 overflowed = 0U;      // client datagrams the bottleneck queue dropped
    u64 covered_dropped = 0U; // datagrams its schedule covered that the queue dropped
    u64 covered_taken = 0U;   // and those the handovers took
    u64 after_kept = 0U;      // the losses kept from `measure_from_ns` on
    u64 after_taken = 0U;     // the client datagrams the handovers took from then
    u64 after_covered = 0U;   // ... of them, those its schedule covered
    CongestionState state;
    u64 min_window = kNeverNs;      // the window's least from the first handover on
    u64 min_target_rate = kNeverNs; // a real-time controller's least target rate then
    u32 min_mtu = ~0U;              // the path MTU's least then
    u64 after_reductions = 0U;      // reductions in the 2 s from each handover
    u64 after_undone = 0U;          // reductions undone then
    u64 after_bytes = 0U;           // bytes the server read then
    u64 measured = 0U;              // handovers measured: those whose span after them ended before the transfer
    u64 locks = 0U;                 // learned schedules put in force
    bool learned = false;           // the schedule at the end was learned
    i64 phase_offset_ns = 0;        // its phase less the handovers' at the end, within half a period
    u64 lock_ns = kNeverNs;         // when a learned schedule first came in force, from confirmation
    u64 release_ns = kNeverNs;      // ... and last went out of force
};

std::ostream& operator<<(std::ostream& out, const LeoRun& run)
{
    return out << run.elapsed_ns / kMs << " ms, reductions " << run.state.reductions << ", undone " << run.state.undone
               << ", least window " << run.min_window << "; least target " << run.min_target_rate << ", least MTU "
               << run.min_mtu << ", taken " << run.handovers_lost << " (client datagrams by " << run.outages_taking
               << " of " << run.outages << " outages, server's by " << run.outages_acking << "), kept "
               << run.handover_losses << ", overflowed " << run.overflowed << " (covered: " << run.covered_dropped
               << " queue drops, " << run.covered_taken << " taken)"
               << "; from measuring: kept " << run.after_kept << ", client datagrams taken " << run.after_taken
               << ", covered " << run.after_covered << "; after: reductions " << run.after_reductions << ", undone "
               << run.after_undone << ", bytes " << run.after_bytes << " over " << run.measured << "; locks "
               << run.locks << ", learned " << run.learned << ", phase offset " << run.phase_offset_ns / 1000
               << " us, locked at " << run.lock_ns / kMs << " ms, released at " << run.release_ns / kMs << " ms";
}

// Whether `a` read more than `b` in the span after a measured handover, on average: two transfers whose lengths differ
// measure different numbers of handovers.
bool reads_more_after(const LeoRun& a, const LeoRun& b)
{
    return a.measured != 0U && b.measured != 0U && a.after_bytes * b.measured > b.after_bytes * a.measured;
}

// The client sends `total` bytes over a 10 Mbit/s link with 40 ms round trips and a queue of one bandwidth-delay
// product, its handovers the link's (by default the first 3 s after confirmation and then every 15 s, Starlink's
// period); both ends ask for `times` receive timestamps an ACK frame, and `ack_frequency` is the Pair's.
LeoRun leo_transfer(const CongestionPolicy& policy, u64 total, const LeoLink& link, Aware aware, u64 times = 0U,
                    u32 ack_frequency = kAskingByDefault)
{
    Pair pair(policy, link.seed, false, times, times, Storage{}, Windows{}, ack_frequency);
    for (Path& path : pair.net->path)
    {
        path.delay_ns = kLeoOneWay;
    }
    pair.net->path[0].rate = kLeoRate;
    pair.net->path[0].buffer = kLeoRate / 1000U * 40U;
    pair.confirm();
    const u64 start = pair.net->now;
    Handovers handovers(*pair.net, start + link.first_ns, link.period_ns, link.outage_ns, link.spike_ns,
                        link.spike_for_ns);
    handovers.drop_at = (link.genuine_at_ns == kNeverNs) ? kNeverNs : start + link.genuine_at_ns;
    handovers.stop_at = (link.stop_ns == kNeverNs) ? kNeverNs : start + link.stop_ns;
    pair.net->filter = &handovers;
    const u64 learn_period = (link.learn_period_ns == 0U) ? link.period_ns : link.learn_period_ns;
    if (aware == Aware::Learned)
    {
        REQUIRE(pair.client.set_handover_learning(
            HandoverLearning{learn_period, link.guard_before_ns, link.guard_after_ns}));
    }
    else if (aware != Aware::None)
    {
        const u64 shift = (aware == Aware::Wrong) ? 7000U * kMs : 0U;
        handovers.watched = handovers.schedule(link.guard_before_ns, link.guard_after_ns, shift);
        REQUIRE(pair.client.set_handover(handovers.watched));
    }
    LeoRun run;
    Bulk bulk{pair.client, pair.server, total};
    u64 next_event = handovers.first_ns();
    u64 window_end = kNeverNs;
    CongestionState at_event;
    u64 read_at = 0U;
    bool was_in_force = false;
    bool measuring = false;
    u64 kept_from = 0U;
    u64 taken_from = 0U;
    u64 covered_from = 0U;
    REQUIRE(pair.net->run_until(
        [&]
        {
            handovers.follow();
            const bool in_force = pair.client.handover_learned();
            if (run.lock_ns == kNeverNs && in_force)
            {
                run.lock_ns = pair.net->now - start;
            }
            if (was_in_force && !in_force)
            {
                run.release_ns = pair.net->now - start;
            }
            was_in_force = in_force;
            if (aware == Aware::Learned)
            {
                handovers.watched = in_force ? pair.client.handover() : HandoverSchedule{};
            }
            if (!measuring && pair.net->now >= start + link.measure_from_ns)
            {
                handovers.settle();
                kept_from = pair.client.counters().handover_losses;
                taken_from = pair.net->outaged[0];
                covered_from = handovers.covered_taken;
                measuring = true;
            }
            const CongestionState state = pair.client.congestion().state();
            if (pair.net->now >= next_event)
            {
                at_event = state;
                read_at = bulk.read;
                const bool measured = next_event >= start + link.measure_from_ns && next_event < handovers.stop_at;
                window_end = measured ? next_event + link.after_ns : kNeverNs;
                run.outages += (next_event < handovers.stop_at) ? 1U : 0U;
                next_event += link.period_ns;
            }
            if (pair.net->now >= window_end)
            {
                run.after_reductions += state.reductions - at_event.reductions;
                run.after_undone += state.undone - at_event.undone;
                run.after_bytes += bulk.read - read_at;
                ++run.measured;
                window_end = kNeverNs;
            }
            if (pair.net->now >= handovers.first_ns())
            {
                run.min_window = (state.window < run.min_window) ? state.window : run.min_window;
                run.min_target_rate =
                    (state.target_rate < run.min_target_rate) ? state.target_rate : run.min_target_rate;
                const u32 mtu = pair.client.path_mtu().size();
                run.min_mtu = (mtu < run.min_mtu) ? mtu : run.min_mtu;
            }
            return bulk.step();
        },
        600000U * kMs));
    run.elapsed_ns = pair.net->now - start;
    run.handovers_lost = handovers.taken();
    run.handover_losses = pair.client.counters().handover_losses;
    run.outages_taking = pair.net->outages_taking[0];
    run.outages_acking = pair.net->outages_taking[1];
    run.overflowed = pair.net->overflowed[0];
    handovers.settle();
    run.covered_dropped = handovers.covered_dropped;
    run.covered_taken = handovers.covered_taken;
    run.after_kept = run.handover_losses - kept_from;
    run.after_taken = pair.net->outaged[0] - taken_from;
    run.after_covered = run.covered_taken - covered_from;
    run.locks = pair.client.counters().handover_locks;
    run.learned = pair.client.handover_learned();
    if (run.learned)
    {
        // The handovers' phase on the clock, read the way the learner's period folds it.
        const u64 first = start + link.first_ns;
        const u64 truth = (first + ((pair.net->now - first) / link.period_ns) * link.period_ns) % learn_period;
        const u64 d = (pair.client.handover().phase_ns + learn_period - truth) % learn_period;
        run.phase_offset_ns = (d <= learn_period / 2U) ? static_cast<i64>(d) : -static_cast<i64>(learn_period - d);
    }
    run.state = pair.client.congestion().state();
    CHECK(pair.client.state() == QuicConnectionState::Established);
    CHECK(pair.server.state() == QuicConnectionState::Established);
    return run;
}

} // namespace

TEST_CASE("QUIC handover: CUBIC and BBR keep a LEO link's handovers 15 s apart from congestion control with the "
          "schedule, and neither without it nor with a wrong one; no handover passes for a black hole",
          "[net][net-path][quic-connection][handover]")
{
    // Two handovers in a transfer of about 20 s: 60 ms lost each, then 30 ms more delay for 150 ms. What two
    // handovers do to the windows is chance (one per seed); the 2 s case below counts it over many. A schedule keeps
    // from congestion control what it covers, whatever took it: 7 s off a 15 s period covers nothing the link loses,
    // only what the queue drops then (two datagrams under BBR's probing on one seed).
    constexpr u64 total = 24U << 20U;
    for (usize seed = 0U; seed < 4U; ++seed)
    {
        LeoLink link;
        link.seed = seed;
        for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Cubic, CongestionAlgorithm::Bbr})
        {
            INFO("seed " << seed << ", algorithm " << static_cast<u32>(algorithm));
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            const LeoRun blind = leo_transfer(policy, total, link, Aware::None);
            const LeoRun aware = leo_transfer(policy, total, link, Aware::True);
            const LeoRun off = leo_transfer(policy, total, link, Aware::Wrong);
            INFO("blind: " << blind);
            INFO("aware: " << aware);
            INFO("off: " << off);
            // Both outages took datagrams both ways, and the schedule covered every client datagram taken. How many
            // is the ACK rule's: CUBIC sends only as ACKs come, so an outage takes the queue standing when it cuts
            // them, 27 to 32 datagrams under an ACK every second packet and 21 to 28 under a quarter window's (the
            // server holding up to 10 unacknowledged). BBR paces into the outage up to its window: 23 or 24, and 26
            // to 33 asking, its window larger.
            CHECK(blind.outages == 2U);
            CHECK(blind.outages_taking == blind.outages);
            CHECK(blind.outages_acking == blind.outages);
            CHECK(blind.handover_losses == 0U);
            CHECK(aware.outages_taking == aware.outages);
            CHECK(aware.after_covered == aware.after_taken);
            CHECK(off.covered_taken == 0U);
            // Every covered loss and nothing else: no handover's delay spike passed a covered packet for lost.
            CHECK(aware.handover_losses == aware.covered_taken + aware.covered_dropped);
            CHECK(off.handover_losses == off.covered_dropped);
            // The handovers' losses never pass for a black hole: the path MTU search keeps its size.
            CHECK(blind.min_mtu == kQuicDefaultMaxDatagram);
            CHECK(aware.min_mtu == kQuicDefaultMaxDatagram);
            CHECK(off.min_mtu == kQuicDefaultMaxDatagram);
        }
    }
}

namespace
{
// A LEO link handing over every 2 s, each handover's reductions counted net of those undone in the 500 ms after it.
LeoLink leo_every_2s(usize seed, u64 first_ms)
{
    LeoLink link;
    link.period_ns = 2000U * kMs;
    link.after_ns = 500U * kMs;
    link.first_ns = first_ms * kMs;
    link.seed = seed;
    return link;
}

i64 net_cuts(const LeoRun& run)
{
    return static_cast<i64>(run.after_reductions) - static_cast<i64>(run.after_undone);
}

// Whether `a` was cut less often than `b` per measured handover: two transfers whose lengths differ measure different
// numbers of them.
bool fewer_cuts_after(const LeoRun& a, const LeoRun& b)
{
    return a.measured != 0U && b.measured != 0U &&
           net_cuts(a) * static_cast<i64>(b.measured) < net_cuts(b) * static_cast<i64>(a.measured);
}
} // namespace

TEST_CASE("QUIC handover: over a LEO link handing over every 2 s, CUBIC and BBR are cut at nearly every handover "
          "without the schedule or with a wrong one and seldom with it, and BBR ends sooner with it",
          "[net][net-path][quic-connection][handover]")
{
    // About ten handovers a transfer. Each per-run claim held in all 160 runs of each algorithm over seeds 0 to 3 and
    // first handovers 3.0 to 4.9 s in 100 ms steps, before and after the packet's single entropy draw; these two are
    // among them, and the sums over them (a single run of BBR can be cut nearly as often either way). On a queue of
    // one bandwidth-delay product CUBIC's 0.7 cut still fills the pipe, so its speed either way is chance (blind less
    // aware from -248 to +286 ms) and no claim; BBR's is not (aware slower once in 160, by 107 ms).
    struct Leo
    {
        usize seed;
        u64 first_ms;
    };
    constexpr Leo runs[] = {{1U, 3500U}, {3U, 4400U}};
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Cubic, CongestionAlgorithm::Bbr})
    {
        const bool cubic = algorithm == CongestionAlgorithm::Cubic;
        CongestionPolicy policy;
        policy.algorithm = algorithm;
        i64 blind_cuts = 0;
        i64 aware_cuts = 0;
        u64 blind_ns = 0U;
        u64 aware_ns = 0U;
        u64 off_ns = 0U;
        for (const Leo& leo : runs)
        {
            INFO("algorithm " << static_cast<u32>(algorithm) << ", seed " << leo.seed << ", first handover "
                              << leo.first_ms << " ms");
            const LeoLink link = leo_every_2s(leo.seed, leo.first_ms);
            const LeoRun blind = leo_transfer(policy, 24U << 20U, link, Aware::None);
            const LeoRun aware = leo_transfer(policy, 24U << 20U, link, Aware::True);
            const LeoRun off = leo_transfer(policy, 24U << 20U, link, Aware::Wrong);
            INFO("blind: " << blind);
            INFO("aware: " << aware);
            INFO("off: " << off);
            const i64 measured = static_cast<i64>(aware.measured);
            CHECK(measured >= 9);
            // Without the schedule, or with one 1 s off every handover (7 s folds into the 2 s period), the
            // handovers' losses reach congestion control: a cut after every handover (CUBIC misses at most one,
            // BBR's probing adds more).
            const i64 at_least = cubic ? measured - 1 : measured;
            CHECK(net_cuts(blind) >= at_least);
            CHECK(net_cuts(off) >= at_least);
            CHECK(blind.handover_losses == 0U);
            // With it they are kept from it, about twenty a handover, and what still cuts is the queue's own
            // overflow (CUBIC about every 2.7 s here) and BBR's probing.
            CHECK(aware.handover_losses >= 10U * aware.measured);
            CHECK(net_cuts(aware) < net_cuts(blind));
            if (cubic)
            {
                CHECK(net_cuts(aware) * 2 <= measured);
                CHECK(net_cuts(aware) + 4 <= net_cuts(blind));
            }
            CHECK(blind.min_mtu == kQuicDefaultMaxDatagram);
            CHECK(aware.min_mtu == kQuicDefaultMaxDatagram);
            CHECK(off.min_mtu == kQuicDefaultMaxDatagram);
            blind_cuts += net_cuts(blind);
            aware_cuts += net_cuts(aware);
            blind_ns += blind.elapsed_ns;
            aware_ns += aware.elapsed_ns;
            off_ns += off.elapsed_ns;
        }
        INFO("algorithm " << static_cast<u32>(algorithm) << ": cuts " << blind_cuts << " blind, " << aware_cuts
                          << " aware; " << blind_ns / kMs << " ms blind, " << aware_ns / kMs << " ms aware, "
                          << off_ns / kMs << " ms off");
        CHECK(aware_cuts * 2 <= blind_cuts);
        if (!cubic)
        {
            CHECK(aware_ns < blind_ns);
            CHECK(aware_ns < off_ns);
        }
    }
}

TEST_CASE("QUIC handover: a LEO link's delay spikes every 2 s reorder trains behind small packets, which pass for no "
          "black hole",
          "[net][net-path][quic-connection][quic-pmtu][handover]")
{
    // Each spike's end lets a small packet sent after it overtake the paced train sent before it, and RFC 9002's time
    // threshold declares the train lost a packet a detection: three suspect detections within 2 ms, which the path MTU
    // search took for a black hole in 13 of 48 such runs before a black hole's losses had to span a round trip.
    struct Leo
    {
        CongestionAlgorithm algorithm;
        usize seed;
        u64 first_ms;
        Aware aware;
    };
    const Leo runs[] = {{CongestionAlgorithm::Cubic, 1U, 5000U, Aware::None},
                        {CongestionAlgorithm::Cubic, 1U, 5000U, Aware::True},
                        {CongestionAlgorithm::Bbr, 2U, 3500U, Aware::None}};
    for (const Leo& leo : runs)
    {
        INFO("algorithm " << static_cast<u32>(leo.algorithm) << ", seed " << leo.seed << ", first handover "
                          << leo.first_ms << " ms, schedule " << static_cast<u32>(leo.aware));
        CongestionPolicy policy;
        policy.algorithm = leo.algorithm;
        const LeoRun run = leo_transfer(policy, 24U << 20U, leo_every_2s(leo.seed, leo.first_ms), leo.aware);
        INFO(run);
        CHECK(run.handovers_lost >= 80U);
        CHECK(run.min_mtu == kQuicDefaultMaxDatagram);
    }
}

TEST_CASE("QUIC handover: SCReAM and GCC hold their target rates through a handover's delay spike, which reads as a "
          "queue without the schedule",
          "[net][net-path][quic-connection][handover]")
{
    // On every seed, one handover 3 s in: 40 ms down, then 80 ms more delay for 100 ms. Each run with the schedule
    // holds the target rate higher through it, reads at least 25 ms of the link more in the 2 s after (SCReAM 71 to
    // 76 KB, GCC 0.48 to 0.91 MB) and ends sooner (SCReAM 51 to 67 ms, GCC 0.65 to 2.3 s): blind, SCReAM answers the
    // handover's losses as an overflow, and GCC the spike as a queue for seconds. SCReAM's drift rule (section 4.5.1: a
    // queue that stays above a quarter of its 60 ms target, as the 40 ms buffer's does here, resets the base delay and
    // halves the rate for 0.2 s) fires once at each end in every run, with or without the schedule; the client's base
    // then holds the standing queue, and the overflows that follow it 0.4 to 0.5 s later are the blind run's only ones.
    constexpr u64 total = 16U << 20U;
    LeoLink spike;
    spike.outage_ns = 40U * kMs;
    spike.spike_ns = 80U * kMs;
    spike.spike_for_ns = 100U * kMs;
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Scream, CongestionAlgorithm::Gcc})
    {
        INFO("algorithm " << static_cast<u32>(algorithm));
        CongestionPolicy policy;
        policy.algorithm = algorithm;
        policy.target_rate_max = 2U * kLeoRate;
        u64 blind_ns = 0U;
        u64 aware_ns = 0U;
        for (usize seed = 0U; seed < 4U; ++seed)
        {
            INFO("seed " << seed);
            spike.seed = seed;
            const LeoRun blind = leo_transfer(policy, total, spike, Aware::None);
            const LeoRun aware = leo_transfer(policy, total, spike, Aware::True);
            INFO("blind: " << blind);
            INFO("aware: " << aware);
            CHECK(aware.handover_losses != 0U);
            CHECK(aware.min_target_rate > blind.min_target_rate);
            REQUIRE(blind.measured == 1U);
            REQUIRE(aware.measured == 1U);
            CHECK(aware.after_bytes >= blind.after_bytes + kLeoRate / 40U);
            CHECK(aware.elapsed_ns < blind.elapsed_ns);
            // The schedule only keeps the handover's losses from the controller, so the blind run answers them with
            // a reduction the aware run does not make: every loss answered, its queue overflows no more than the
            // aware run's (SCReAM 21 to 23 datagrams against 39 to 40, GCC none). SCReAM's losses hidden behind its
            // reductions for the queue delay left seed 0's blind run overflowing for 6 s, 509 dropped.
            CHECK(blind.overflowed <= aware.overflowed);
            // Both ends asking changes nothing: a real-time controller's path asks for the server's own rule.
            const LeoRun asking = leo_transfer(policy, total, spike, Aware::None, 0U, 3U);
            CHECK(asking.elapsed_ns == blind.elapsed_ns);
            CHECK(asking.state.reductions == blind.state.reductions);
            CHECK(asking.after_bytes == blind.after_bytes);
            CHECK(asking.min_target_rate == blind.min_target_rate);
            CHECK(asking.overflowed == blind.overflowed);
            blind_ns += blind.elapsed_ns;
            aware_ns += aware.elapsed_ns;
        }
        INFO("over the seeds: " << blind_ns / kMs << " ms blind, " << aware_ns / kMs << " ms aware");
        CHECK(aware_ns < blind_ns);
    }
    // GCC on the peer's receive times, through a 25 ms step alone: those of covered packets are no queue either.
    CongestionPolicy gcc;
    gcc.algorithm = CongestionAlgorithm::Gcc;
    gcc.target_rate_max = 2U * kLeoRate;
    LeoLink step;
    step.outage_ns = 0U;
    step.spike_ns = 25U * kMs;
    step.spike_for_ns = 100U * kMs;
    for (usize seed = 0U; seed < 4U; ++seed)
    {
        INFO("seed " << seed);
        step.seed = seed;
        const LeoRun blind = leo_transfer(gcc, total, step, Aware::None, kQuicMaxReceiveTimestamps);
        const LeoRun aware = leo_transfer(gcc, total, step, Aware::True, kQuicMaxReceiveTimestamps);
        INFO("timestamps, blind: " << blind);
        INFO("timestamps, aware: " << aware);
        CHECK(aware.min_target_rate > blind.min_target_rate);
        CHECK(blind.after_reductions != 0U);
        CHECK(aware.after_reductions == 0U);
        CHECK(aware.elapsed_ns < blind.elapsed_ns);
    }
}

TEST_CASE("QUIC handover: a schedule learned without a clock reading answers the handovers as the authored one does, "
          "on a skewed clock too",
          "[net][net-path][quic-connection][handover]")
{
    // A handover every 2 s from 3 s under BBR's own losses, on every seed: the learner locks within eight of them (by
    // 21 s), and from then each is measured for 1.5 s after it. From then a learned schedule covers every client
    // datagram the handovers take, as the authored one does, and keeps each from congestion control. What still cuts is
    // the queue's overflow and BBR's probing, chance in a run (cuts a measured handover: authored 1.0 to 2.0, blind 2.3
    // to 3.1, learned 1.1 to 2.3): each learned run is cut less often than the blind one, and over the four seeds at
    // a rate nearer the authored schedule's than the blind one's (1.8 learned, 1.7 skewed, 1.4 authored, 2.75 blind).
    constexpr u64 total = 40U << 20U;
    constexpr u64 locked_by = 21000U * kMs;
    CongestionPolicy policy;
    policy.algorithm = CongestionAlgorithm::Bbr;
    // Net cuts and measured handovers over the seeds: blind, authored, learned and skewed.
    i64 cuts[4] = {};
    i64 measured[4] = {};
    for (usize seed = 0U; seed < 4U; ++seed)
    {
        INFO("seed " << seed);
        LeoLink link;
        link.period_ns = 2000U * kMs;
        link.measure_from_ns = locked_by;
        link.after_ns = 1500U * kMs;
        link.seed = seed;
        const LeoRun blind = leo_transfer(policy, total, link, Aware::None);
        const LeoRun aware = leo_transfer(policy, total, link, Aware::True);
        const LeoRun learned = leo_transfer(policy, total, link, Aware::Learned);
        // The link's period 1000 ppm longer than the learner is told: 2 ms a period, 36 ms over the run.
        LeoLink skewed = link;
        skewed.period_ns = 2002U * kMs;
        skewed.learn_period_ns = 2000U * kMs;
        const LeoRun drifting = leo_transfer(policy, total, skewed, Aware::Learned);
        INFO("blind: " << blind);
        INFO("aware: " << aware);
        INFO("learned: " << learned);
        INFO("skewed: " << drifting);
        REQUIRE(learned.measured >= 6U);
        CHECK(blind.locks == 0U);
        CHECK(aware.after_taken != 0U);
        CHECK(aware.after_covered == aware.after_taken);
        CHECK(fewer_cuts_after(aware, blind));
        for (const LeoRun* run : {&learned, &drifting})
        {
            CHECK(run->locks == 1U);
            CHECK(run->lock_ns <= locked_by);
            CHECK(run->learned);
            CHECK(run->phase_offset_ns >= -15 * static_cast<i64>(kMs));
            CHECK(run->phase_offset_ns <= 15 * static_cast<i64>(kMs));
            CHECK(run->handover_losses >= 40U);
            CHECK(run->after_taken != 0U);
            CHECK(run->after_covered == run->after_taken);
            CHECK(run->after_kept >= run->after_covered);
            CHECK(fewer_cuts_after(*run, blind));
        }
        const LeoRun* runs[] = {&blind, &aware, &learned, &drifting};
        for (usize i = 0U; i < 4U; ++i)
        {
            cuts[i] += net_cuts(*runs[i]);
            measured[i] += static_cast<i64>(runs[i]->measured);
        }
    }
    INFO("cuts over measured handovers: blind " << cuts[0] << " over " << measured[0] << ", authored " << cuts[1]
                                                << " over " << measured[1] << ", learned " << cuts[2] << " over "
                                                << measured[2] << ", skewed " << cuts[3] << " over " << measured[3]);
    for (usize i = 2U; i < 4U; ++i)
    {
        // Its rate at most the mean of the authored and the blind rates, cross-multiplied.
        CHECK(2 * cuts[i] * measured[0] * measured[1] <= (cuts[1] * measured[0] + cuts[0] * measured[1]) * measured[i]);
    }
}

TEST_CASE("QUIC handover: a congested path that never hands over teaches no schedule, and a learned one is released "
          "once the handovers stop",
          "[net][net-path][quic-connection][handover]")
{
    // CUBIC and BBR filling a one-BDP drop-tail queue: their losses fall at no fixed phase of a 1 s or 2 s period.
    LeoLink quiet;
    quiet.outage_ns = 0U;
    quiet.spike_ns = 0U;
    quiet.guard_before_ns = 60U * kMs; // within an eighth of 1 s
    quiet.guard_after_ns = 60U * kMs;
    for (const CongestionAlgorithm algorithm : {CongestionAlgorithm::Cubic, CongestionAlgorithm::Bbr})
    {
        for (const u64 period : {1000U * kMs, 2000U * kMs})
        {
            INFO("algorithm " << static_cast<u32>(algorithm) << ", period " << period / kMs);
            CongestionPolicy policy;
            policy.algorithm = algorithm;
            quiet.period_ns = period;
            quiet.after_ns = period / 2U;
            const LeoRun run = leo_transfer(policy, 24U << 20U, quiet, Aware::Learned);
            INFO(run);
            CHECK(run.state.reductions != 0U);
            CHECK(run.locks == 0U);
            CHECK_FALSE(run.learned);
        }
    }
    // A handover every second from 3 s until 20 s. In 40 runs (seeds 0 to 3, first handovers 3.0 to 3.9 s) the lock
    // came within eleven handovers, by 14 s, and went 8 to 13 quiet periods after the last, as the handovers left the
    // 16-period history: the queue's own disturbances in its window (two-datagram RTT steps, losses) are refused as
    // background, where they had held it up to 26.
    LeoLink stopping;
    stopping.period_ns = 1000U * kMs;
    stopping.guard_before_ns = 60U * kMs;
    stopping.guard_after_ns = 60U * kMs;
    stopping.after_ns = 500U * kMs;
    stopping.stop_ns = 20000U * kMs;
    CongestionPolicy cubic;
    const LeoRun run = leo_transfer(cubic, 64U << 20U, stopping, Aware::Learned);
    INFO(run);
    REQUIRE(run.elapsed_ns >= 50000U * kMs);
    CHECK(run.locks == 1U);
    CHECK(run.lock_ns <= 15000U * kMs);
    CHECK(run.handover_losses >= 100U);
    CHECK(run.release_ns >= stopping.stop_ns + 7U * stopping.period_ns);
    CHECK(run.release_ns <= stopping.stop_ns + 14U * stopping.period_ns);
    CHECK_FALSE(run.learned);
    // Handovers that only lose packets, to the end: the lock holds on the losses its own schedule covers, which the
    // learner still sees. CUBIC fills the 40 ms queue, so the packets the outage takes left up to that much before
    // the event, and the learned phase is theirs (coverage is by send time): at most 40 ms early, never late.
    LeoLink losing = stopping;
    losing.spike_ns = 0U;
    losing.stop_ns = kNeverNs;
    const LeoRun held = leo_transfer(cubic, 30U << 20U, losing, Aware::Learned);
    INFO(held);
    REQUIRE(held.elapsed_ns >= 22000U * kMs);
    CHECK(held.locks == 1U);
    CHECK(held.lock_ns <= 13000U * kMs);
    CHECK(held.learned);
    CHECK(held.phase_offset_ns >= -45 * static_cast<i64>(kMs));
    CHECK(held.phase_offset_ns <= 5 * static_cast<i64>(kMs));
}

TEST_CASE("QUIC handover: an outage inside the guards reaches no persistent congestion; one that outlasts them does",
          "[net][net-path][quic-connection][handover]")
{
    // 1.2 s down: the probe timeout's probes are lost over more than three times the persistent congestion duration.
    constexpr u64 total = 8U << 20U;
    LeoLink outage;
    outage.outage_ns = 1200U * kMs;
    outage.spike_ns = 0U;
    outage.guard_after_ns = 1300U * kMs;
    CongestionPolicy policy;
    const LeoRun blind = leo_transfer(policy, total, outage, Aware::None);
    const LeoRun aware = leo_transfer(policy, total, outage, Aware::True);
    LeoLink short_guard = outage;
    short_guard.guard_after_ns = kStarlinkHandoverGuardNs;
    const LeoRun outlasting = leo_transfer(policy, total, short_guard, Aware::True);
    INFO("blind: " << blind);
    INFO("aware: " << aware);
    INFO("outlasting: " << outlasting);
    const u64 minimum = policy.minimum_packets * kQuicDefaultMaxDatagram;
    CHECK(blind.min_window == minimum);
    CHECK(outlasting.min_window == minimum);
    CHECK(aware.min_window >= 20U * minimum);
    CHECK(aware.handover_losses != 0U);
    CHECK(reads_more_after(aware, blind));
    CHECK(aware.elapsed_ns < blind.elapsed_ns);
}

TEST_CASE("QUIC handover: a handover's reordered packets acknowledged after their loss undo no genuine reduction",
          "[net][net-path][quic-connection][handover]")
{
    // A genuine loss 100 ms before the handover reduces the window; the handover only delays (30 ms for 150 ms), so the
    // packets sent at the end of the spike arrive after those sent once it ended, are declared lost and then arrive.
    constexpr u64 total = 8U << 20U;
    LeoLink reorder;
    reorder.outage_ns = 0U;
    reorder.genuine_at_ns = kLeoFirst - 100U * kMs;
    reorder.guard_after_ns = 200U * kMs; // the spike's packets, all covered
    CongestionPolicy policy;
    const LeoRun blind = leo_transfer(policy, total, reorder, Aware::None);
    const LeoRun aware = leo_transfer(policy, total, reorder, Aware::True);
    INFO("blind: " << blind);
    INFO("aware: " << aware);
    CHECK(aware.after_undone == 0U);
    CHECK(aware.handover_losses != 0U);
}

TEST_CASE("QUIC handover: no path MTU probe leaves while a handover may take it; the search follows once it passes",
          "[net][net-path][quic-connection][handover]")
{
    Pair pair(CongestionPolicy{}, 5U);
    pair.net->path[0].rate = kLeoRate;
    pair.net->path[0].buffer = kLeoRate / 1000U * 50U;
    HandoverSchedule covering;
    covering.period_ns = kStarlinkHandoverPeriodNs;
    covering.phase_ns = pair.net->now % kStarlinkHandoverPeriodNs;
    covering.after_ns = 1500U * kMs;
    REQUIRE(pair.client.set_handover(covering));
    pair.confirm();
    Bulk bulk{pair.client, pair.server, 8U << 20U};
    const u64 start = pair.net->now;
    REQUIRE(pair.net->run_until([&] { return bulk.step() || pair.net->now >= start + 1000U * kMs; }));
    CHECK(pair.client.counters().path_probes == 0U);
    CHECK(pair.client.path_mtu().size() == kQuicPmtuFloor);
    REQUIRE(pair.net->run_until([&] { return bulk.step() || pair.net->now >= start + 3000U * kMs; }));
    CHECK(pair.client.counters().path_probes != 0U);
    CHECK(pair.client.path_mtu().size() == pair.client.path_mtu().ceiling());
}

TEST_CASE("QUIC handover: schedules out of range are refused, and a move that restarts the congestion state clears "
          "one where a rebinding keeps it",
          "[net][net-path][quic-connection][handover]")
{
    HandoverSchedule bad;
    bad.phase_ns = 1U; // none names nothing else
    {
        Identity identity;
        CountingAllocator allocator;
        QuicConnectionConfig config = bulk_config(QuicSide::Client, identity, 0U);
        config.handover = bad;
        const QuicConnection refused(allocator, config);
        CHECK_FALSE(refused.ready());
        config.handover = starlink_handover_schedule(0U, 0U);
        const QuicConnection accepted(allocator, config);
        CHECK(accepted.ready());
        CHECK(accepted.handover() == config.handover);
        CHECK_FALSE(accepted.handover_learned());
        // An authored schedule and a learning together, or a learning past the share, are refused.
        config.handover_learning = starlink_handover_learning();
        const QuicConnection both(allocator, config);
        CHECK_FALSE(both.ready());
        config.handover = HandoverSchedule{};
        config.handover_learning.after_ns = kStarlinkHandoverPeriodNs / kHandoverMaxShare;
        const QuicConnection wide(allocator, config);
        CHECK_FALSE(wide.ready());
        config.handover_learning = starlink_handover_learning();
        const QuicConnection learning(allocator, config);
        CHECK(learning.ready());
        CHECK(learning.handover_learning() == starlink_handover_learning());
        CHECK(learning.handover() == HandoverSchedule{});
    }
    Pair pair(CongestionPolicy{}, 7U);
    Net& net = *pair.net;
    net.paths = true;
    net.path[0].rate = kLeoRate;
    net.path[0].buffer = kLeoRate / 1000U * 50U;
    pair.confirm();
    const HandoverSchedule schedule = starlink_handover_schedule(net.now, 0U, 20U * kMs);
    CHECK_FALSE(pair.server.set_handover(bad));
    HandoverSchedule wide = schedule;
    wide.after_ns = kStarlinkHandoverPeriodNs / kHandoverMaxShare;
    CHECK_FALSE(pair.server.set_handover(wide));
    CHECK(pair.server.handover() == HandoverSchedule{});
    REQUIRE(pair.server.set_handover(schedule));
    CHECK(pair.server.handover() == schedule);
    Bulk bulk{pair.client, pair.server, 4U << 20U};
    REQUIRE(net.run_until([&] { return bulk.step() || bulk.read >= bulk.total / 4U; }));
    net.client_at.port = 50001U; // a rebinding: the same link
    REQUIRE(net.run_until([&] { return bulk.step() || bulk.read >= bulk.total / 2U; }));
    REQUIRE(pair.server.path().peer == net.client_at);
    CHECK(pair.server.handover() == schedule);
    net.client_at = Endpoint{IpAddress::v4(203, 0, 113, 5), 40000U}; // another network
    REQUIRE(net.run_until(
        [&]
        {
            static_cast<void>(bulk.step());
            return pair.server.recovery().path_floor() != 0U;
        }));
    CHECK(pair.server.path().peer == net.client_at);
    CHECK(pair.server.handover() == HandoverSchedule{});
    REQUIRE(pair.server.set_handover(schedule)); // the application names the new link's, if it has one
    CHECK(pair.server.handover() == schedule);
    // Learning replaces the schedule and an authored one ends learning; a refused learning changes nothing.
    HandoverLearning wide_learning = starlink_handover_learning();
    wide_learning.before_ns = kStarlinkHandoverPeriodNs / kHandoverMaxShare;
    CHECK_FALSE(pair.server.set_handover_learning(wide_learning));
    CHECK(pair.server.handover() == schedule);
    REQUIRE(pair.server.set_handover_learning(starlink_handover_learning()));
    CHECK(pair.server.handover() == HandoverSchedule{});
    CHECK(pair.server.handover_learning() == starlink_handover_learning());
    REQUIRE(pair.server.set_handover(schedule));
    CHECK(pair.server.handover_learning() == HandoverLearning{});
    // A move that restarts the path's state starts the learning over on the new link: nothing learned, still learning.
    REQUIRE(pair.server.set_handover_learning(starlink_handover_learning()));
    const u64 floor = pair.server.recovery().path_floor();
    net.client_at = Endpoint{IpAddress::v4(198, 51, 100, 9), 40000U};
    REQUIRE(net.run_until(
        [&]
        {
            static_cast<void>(bulk.step());
            return pair.server.recovery().path_floor() != floor;
        }));
    CHECK(pair.server.handover_learning() == starlink_handover_learning());
    CHECK(pair.server.handover() == HandoverSchedule{});
    REQUIRE(pair.server.set_handover_learning(HandoverLearning{}));
    CHECK(pair.server.handover_learning() == HandoverLearning{});
    CHECK(pair.server.handover() == HandoverSchedule{});
    REQUIRE(net.run_until([&] { return bulk.step(); }));
}
