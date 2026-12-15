// crd-net -- a QUIC client host behind its I/O loop and a client's ingress (4.2a;
// docs/design/network-foundation.md#quic-client): its connections share a virtual socket and reach servers behind
// their own loops over seeded paths that lose, duplicate and reorder. Many connections to two servers in both versions
// echoed and closed with no allocation while serving; Version Negotiation followed once into the version the client
// prefers, a second one and one listing nothing it runs ending the connection; a Retry taken and the NEW_TOKEN token
// carried by the next connection, which is not retried; a ticket's 0-RTT written in the first service; another
// address dropped and the server's stateless reset ending the connection only from the server's address; the pool's
// bounds, stale handles, a TLS context per connection and the configurations refused; and a client host served over
// the host's loopback; a connection probing and moving to the host's second socket (the server following, a dead
// network reverted, a busy or gone first socket, serial moves, refusals, real sockets on the loopback); a client
// following its server's preferred address to the server's second real socket (RFC 9000 section 9.6); and, on Linux,
// a router's real Packet Too Big messages finding each direction's path MTU through private network namespaces
// ([.netns]).

#include "ingress_fixture.hpp"
#include "loop_fixture.hpp"
#include "quic_connection_fixture.hpp"
#include "quic_host_fixture.hpp"
#include "quic_stream_fixture.hpp"
#include "turn_fixture.hpp"

#include <crd/net/host_addresses.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_host.hpp>
#include <crd/net/quic_client.hpp>
#include <crd/net/quic_server.hpp>
#include <crd/net/stream_poller.hpp>
#include <crd/net/turn_host.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstring>
#include <memory>
#include <ostream>

#if CRD_OS_LINUX
#include "router_namespace_fixture.hpp"
#endif

namespace
{
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::crypto;
using namespace crd::net;
using namespace crd::net::testing;

constexpr u8 kClientSecret[kQuicResetKeyBytes] = {0xC5, 0xC6};
constexpr usize kClientCid = 8U;
constexpr usize kMaxServers = 2U;
const Endpoint kClientAt{IpAddress::v4(198, 51, 100, 7), 50000U};
const Endpoint kClientMovedAt{IpAddress::v4(203, 0, 113, 40), 61000U}; // the host's second socket (another network)
const Endpoint kStranger{IpAddress::v4(10, 0, 0, 9), 443U};
const Endpoint kTurnAt{IpAddress::v4(203, 0, 113, 50), 3478U};     // a TURN server the second socket allocated on
const Endpoint kRelayedAt{IpAddress::v4(203, 0, 113, 50), 49152U}; // and its relayed address

Endpoint server_at(usize index)
{
    return Endpoint{IpAddress::v4(10, 0, 0, static_cast<u8>(1U + index)), 443U};
}

// What IceHost is to a QUIC host for S92, without ICE: an allocation on the client's second socket at kTurnAt whose
// channel is bound to server 0, the relayed socket kFirstRelayedSocket's route; ChannelData from kTurnAt is a peer's
// QUIC from server 0 on that relayed socket. With `probe_bytes` set its server took DONT-FRAGMENT: a probe is kept in
// `last_probe` and lost on the way. A Packet Too Big report from kTurnAt on the second socket quoting the channel or a
// Send indication to server 0 is the relayed socket's. With `stream` the allocation rides a stream connection: wrap()
// counts each datagram `streamed` and loses it there, never queuing it on the second socket.
class TurnStandIn final : public MultiplexHandler, public PathRelay
{
public:
    void on_stun(const ReceivedDatagram&, u64, RelayedDatagram&) noexcept override {}
    [[nodiscard]] bool on_channel(const ReceivedDatagram& datagram, u64, RelayedDatagram& relayed) noexcept override
    {
        TurnChannelData data;
        if (!(datagram.peer == kTurnAt) || !turn_read_channel_data(datagram.storage.first(datagram.size), data))
        {
            return false;
        }
        relayed = RelayedDatagram{data.data, server_at(0U), kFirstRelayedSocket, datagram.ecn};
        return true;
    }
    [[nodiscard]] PathRelay* path_relay() noexcept override { return this; }
    [[nodiscard]] u32 channel_sockets() const noexcept override { return 1U << 1U; }
    [[nodiscard]] u64 on_timers(u64) noexcept override { return kNeverNs; }

    [[nodiscard]] u32 relayed_too_big(const ReceivedDatagram& report, RelayedDatagram& relayed) noexcept override
    {
        TurnQuote quote;
        if (report.socket != 1U || !(report.peer == kTurnAt) || report.too_big <= kTurnSendIndicationBytes ||
            !turn_read_quote(report.storage.first(report.size), quote) ||
            !(quote.channel == kTurnChannelFirst || (quote.channel == 0U && quote.peer == server_at(0U))))
        {
            return 0U;
        }
        relayed = RelayedDatagram{quote.data, server_at(0U), kFirstRelayedSocket, Ecn::NotEct};
        return report.too_big - static_cast<u32>(kTurnSendIndicationBytes);
    }

    [[nodiscard]] bool relayed_route(u32 socket, RelayRoute& out) const noexcept override
    {
        out = RelayRoute{1U, kTurnAt, probe_bytes, stream};
        return socket == kFirstRelayedSocket && !closed;
    }
    [[nodiscard]] RelayWrap wrap(u32 socket, const Endpoint& peer, Span<u8> datagram, Ecn, u64, RelayHint&,
                                 RelayRoute& out) noexcept override
    {
        if (!relayed_route(socket, out) || !(peer == server_at(0U)) ||
            !turn_wrap_channel_data(kTurnChannelFirst, datagram))
        {
            ++dropped;
            return RelayWrap::Dropped;
        }
        ++(stream ? streamed : wrapped);
        return stream ? RelayWrap::Sent : RelayWrap::Wrapped;
    }
    [[nodiscard]] RelayWrap probe(u32 socket, const Endpoint& peer, ConstSpan<u8> datagram, Ecn, u64) noexcept override
    {
        RelayRoute route;
        if (!relayed_route(socket, route) || !(peer == server_at(0U)) || datagram.size() > probe_bytes)
        {
            ++dropped;
            return RelayWrap::Dropped;
        }
        std::memcpy(last_probe.bytes, datagram.data(), datagram.size());
        last_probe.size = datagram.size();
        ++probes;
        return RelayWrap::Sent;
    }

    u32 probe_bytes = 0U;
    bool closed = false; // its allocation gone: the relayed socket stands no more
    bool stream = false; // its allocation rides a stream connection
    usize wrapped = 0U;
    usize streamed = 0U;
    usize dropped = 0U;
    usize probes = 0U;
    Datagram last_probe;
};

// The client's application: per slot it opens four streams, writes a seeded size of pattern `stream` on each and
// reads the server's echo (pattern stream + 1); what a restart threw away is written again.
class ClientApp final : public QuicClientEvents
{
public:
    struct State
    {
        u64 size[kStreams] = {};
        u64 sent[kStreams] = {};
        u64 read[kStreams] = {};
        bool done[kStreams] = {};
        usize opened = 0U;
        usize finished = 0U;
        bool closed = false;
        bool wrote_handshaking = false; // wrote stream data before the handshake completed (0-RTT)
        QuicCloseInfo close;
        QuicVersion version = QuicVersion::V1;
    };

    void begin(QuicHandle handle, u64 seed)
    {
        REQUIRE(handle.valid());
        State& state = m_state[handle.slot];
        state = State{};
        Rng sizes;
        sizes.state = seed + 100U;
        for (u64& size : state.size)
        {
            size = 1U + (sizes.next() % 20000U);
        }
    }

    void on_service(QuicHandle handle, QuicConnection& connection, u64) noexcept override
    {
        ++services;
        State& state = m_state[handle.slot];
        QuicStreamSet& set = connection.streams();
        u64 id = 0U;
        while (state.opened < kStreams && set.open(true, id) == QuicStreamError::None)
        {
            ++state.opened;
        }
        QuicStreamEvent event;
        while (set.poll(event))
        {
        }
        for (usize index = 0U; index < state.opened; ++index)
        {
            const u64 stream = 4U * index;
            const QuicSendState sending = set.send_state(stream);
            if (sending == QuicSendState::Ready || sending == QuicSendState::Send)
            {
                const u64 before = state.sent[index];
                static_cast<void>(write_pattern(set, stream, state.sent[index], state.size[index], stream));
                state.wrote_handshaking =
                    state.wrote_handshaking ||
                    (connection.state() == QuicConnectionState::Handshaking && state.sent[index] > before);
            }
            if (!state.done[index] && set.recv_state(stream) != QuicRecvState::None &&
                drain(set, stream, state.read[index], stream + 1U))
            {
                CHECK(state.read[index] == state.size[index]);
                state.done[index] = true;
                ++state.finished;
            }
        }
    }

    void on_restart(QuicHandle handle, QuicConnection&) noexcept override
    {
        ++restarts;
        State& state = m_state[handle.slot];
        State fresh;
        std::memcpy(fresh.size, state.size, sizeof(fresh.size));
        state = fresh;
    }

    void on_closed(QuicHandle handle, const QuicConnection& connection) noexcept override
    {
        ++closed;
        State& state = m_state[handle.slot];
        state.closed = true;
        state.close = connection.close_info();
        state.version = connection.version();
    }

    [[nodiscard]] const State& state(QuicHandle handle) const { return m_state[handle.slot]; }
    [[nodiscard]] bool echoed(QuicHandle handle) const { return m_state[handle.slot].finished == kStreams; }

    usize services = 0U;
    usize restarts = 0U;
    usize closed = 0U;

private:
    State m_state[kMaxSlots];
};

QuicClientConfig client_config(const Identity& identity, QuicVersion version, ConstSpan<u32> versions,
                               Tickets* tickets = nullptr)
{
    QuicClientConfig config;
    config.connection = config_for(QuicSide::Client, identity, version, 0U);
    config.connection.streams = limits();
    config.connection.versions = versions;
    config.connection.tickets = tickets;
    config.connections = 16U;
    return config;
}

IngressConfig client_ingress_config()
{
    IngressConfig config;
    config.local_cid_bytes = kClientCid;
    return config;
}

// A client host and `servers` server stacks on one virtual clock, joined by seeded impaired paths: what a client
// socket sends goes to the server whose address it names, what a server sends to a client socket's address goes back
// from the server's address. With `sockets` 2 the client host serves a second socket, `moved_socket`, on another
// network; a client socket marked `dead` loses everything to and from it, and one marked `stuck` takes no datagram.
class Network
{
public:
    static constexpr usize kFlights = 4096U;
    static constexpr usize kToClient = ~usize{0};
    static constexpr usize kToMoved = kToClient - 1U;

    // `relay`: the second socket holds a TURN allocation at kTurnAt (TurnStandIn), relaying server 0 to the client's
    // relayed socket as ChannelData both ways.
    Network(const Identity& identity, const Setup& setup, const QuicClientConfig& config, usize servers = 1U,
            usize sockets = 1U, TurnStandIn* relay = nullptr)
        : client_routes(client_allocator, 128U, ConstSpan<u8>(kHostPrf)),
          client_ingress(client_ingress_config(), client_routes),
          client(client_allocator, client_sockets(sockets), client_ingress, client_routes, client_reset, app, config),
          client_loop(client_allocator, client_sockets(sockets), client_clock, client_ingress, client,
                      IoLoopConfig{.slot_bytes = config.receive_bytes, .multiplexed = (relay != nullptr) ? 2U : 0U},
                      relay),
          m_servers(servers)
    {
        REQUIRE(client_reset.init(ConstSpan<u8>(kClientSecret)) == CryptoError::None);
        REQUIRE(client.ready());
        REQUIRE(client_loop.ready());
        client_socket.local = kClientAt;
        moved_socket.local = kClientMovedAt;
        client_clock.now = now;
        for (usize index = 0U; index < servers; ++index)
        {
            m_server[index] = std::make_unique<ServerStack>(identity, setup, server_at(index));
        }
    }

    [[nodiscard]] ServerStack& server(usize index) { return *m_server[index]; }

    // Opens the raw UDP path to server `index` with the stream sizes of `seed`.
    QuicHandle open_keyed(usize index, u64 seed, const QuicKeyedStart& start)
    {
        const QuicHandle handle = client.open_keyed(server_at(index), start, now);
        app.begin(handle, seed);
        m_client_next = now;
        return handle;
    }

    // Connects to server `index` with the stream sizes of `seed`.
    QuicHandle connect(usize index, u64 seed, const TlsContext* tls = nullptr)
    {
        QuicClientConnect request;
        request.server = server_at(index);
        request.tls = tls;
        const QuicHandle handle = client.connect(request, now);
        app.begin(handle, seed);
        m_client_next = now; // the client's loop has a connection to serve
        return handle;
    }

    // The live connection of `handle` (the test requires one).
    QuicConnection& live(QuicHandle handle)
    {
        QuicConnection* const connection = client.connection(handle);
        REQUIRE(connection != nullptr);
        return *connection;
    }

    // Moves every clock to `at` (no arrival is run), so a connection's paced datagram can leave.
    void set_clock(u64 at)
    {
        now = (at > now) ? at : now;
        client_clock.now = now;
        for (usize index = 0U; index < m_servers; ++index)
        {
            m_server[index]->clock.now = now;
        }
        m_client_next = now;
    }

    // The stateless reset server `index` sends, having lost its state, for the next 1-RTT datagram of `handle`: the
    // PING it owes leaves when its pacer lets it, so the client's loop runs at the connection's timers until it does.
    Datagram server_reset(QuicHandle handle, usize index = 0U)
    {
        live(handle).ping();
        wake(handle);
        Datagram ping;
        const ConstSpan<u8> dcid = live(handle).peer_cid();
        for (usize turn = 0U; turn < 8U && ping.size == 0U; ++turn)
        {
            Datagram sent[8];
            const usize count = poll_client(sent, 8U);
            for (usize at = 0U; at < count && ping.size == 0U; ++at)
            {
                const bool short_header = sent[at].size > dcid.size() && (sent[at].bytes[0] & 0x80U) == 0U;
                if (short_header && std::memcmp(sent[at].bytes + 1U, dcid.data(), dcid.size()) == 0)
                {
                    ping = sent[at];
                }
            }
            if (ping.size == 0U)
            {
                set_clock(live(handle).next_timer_ns());
            }
        }
        REQUIRE(ping.size != 0U);
        ServerStack& stack = server(index);
        ConnectionIdTable forgotten(stack.allocator, 16U, ConstSpan<u8>(kHostPrf));
        Ingress forgetful(IngressConfig{}, forgotten, stack.buckets, nullptr, nullptr, &stack.reset);
        const IngressDecision decision = forgetful.classify(ping.view(), false, kClientAt, now, kUnix);
        REQUIRE(decision.action == IngressAction::StatelessReset);
        Datagram reset;
        reset.size = forgetful.answer(decision, kClientAt, kUnix, Span<u8>(reset.bytes, kQuicMaxStatelessAnswerBytes));
        REQUIRE(reset.size != 0U);
        return reset;
    }

    // Server `index`'s live connection of `handle` (the test requires one).
    QuicConnection& served(usize index, QuicHandle handle)
    {
        QuicConnection* const connection = server(index).server.connection(handle);
        REQUIRE(connection != nullptr);
        return *connection;
    }

    // Puts what the sockets sent in the last turn on the path now, counted (sent_from, sent_to, sent_by), as the next
    // turn would first: a count read after run_until then holds every datagram sent so far.
    void take_sent() { send_all(); }

    // Wakes a connection the test wrote to or closed.
    void wake(QuicHandle handle)
    {
        client.wake(handle);
        m_client_next = now;
    }

    // A datagram from `from` reaching the client's socket at once.
    void deliver_to_client(ConstSpan<u8> bytes, const Endpoint& from)
    {
        Datagram datagram;
        std::memcpy(datagram.bytes, bytes.data(), bytes.size());
        datagram.size = bytes.size();
        client_socket.deliver(datagram, from);
    }

    // One client turn, then what it sent, taken off its socket (no path carries it).
    usize poll_client(Datagram* out, usize room)
    {
        static_cast<void>(client_loop.poll());
        const usize count = (client_socket.sent_count < room) ? client_socket.sent_count : room;
        for (usize index = 0U; index < count; ++index)
        {
            out[index] = client_socket.sent[index].datagram;
        }
        client_socket.sent_count = 0U;
        return count;
    }

    template <typename Done> bool run_until(Done done, u64 limit_ns = 120000U * kMs)
    {
        const u64 until = now + limit_ns;
        while (!done())
        {
            const u64 next = next_event();
            if (now > until || next == kNeverNs)
            {
                return done();
            }
            run_at(next);
        }
        return true;
    }

    Path path;
    Rng rng;
    u64 now = kStartNs;
    bool busy = false; // the client's host takes one datagram per send call at most, and none every other turn
    usize stray = 0U;  // datagrams sent to no one
    bool dead[2] = {};  // per client socket: its network carries nothing
    bool stuck[2] = {}; // per client socket: the host takes no datagram from it (Busy)
    usize sent_from[2] = {}; // datagrams each client socket sent
    usize sent_to[kMaxServers] = {}; // datagrams the client sent each server, before the path
    usize sent_by[kMaxServers] = {}; // datagrams each server sent the client, before the path
    usize relayed_largest = 0U;      // the largest datagram the client sent its TURN server, ChannelData's header in

    CountingAllocator client_allocator;
    ConnectionIdTable client_routes;
    QuicResetKey client_reset;
    Ingress client_ingress;
    VirtualSocket client_socket;
    VirtualSocket moved_socket;
    TestClock client_clock;
    ClientApp app;
    QuicClient client;
    IoLoop client_loop;

private:
    // The client host's first `count` sockets.
    SocketSet client_sockets(usize count)
    {
        DatagramSocket* const sockets[] = {&client_socket, &moved_socket};
        return SocketSet(ConstSpan<DatagramSocket*>(sockets, count));
    }

    struct Flight
    {
        u8 bytes[kDatagram] = {};
        usize size = 0U;
        u64 at = 0U;
        usize to = 0U;
        Endpoint from;
    };

    void enqueue(usize to, ConstSpan<u8> datagram, const Endpoint& from)
    {
        if (rng.chance(path.loss))
        {
            return;
        }
        for (u32 copies = rng.chance(path.duplicate) ? 2U : 1U; copies != 0U; --copies)
        {
            REQUIRE(m_count < kFlights);
            Flight& flight = m_flights[m_count++];
            std::memcpy(flight.bytes, datagram.data(), datagram.size());
            flight.size = datagram.size();
            const u64 jitter = (path.jitter_ns == 0U) ? 0U : rng.next() % path.jitter_ns;
            flight.at = now + path.delay_ns + jitter;
            flight.to = to;
            flight.from = from;
        }
    }

    void send_all()
    {
        VirtualSocket* const sockets[] = {&client_socket, &moved_socket};
        for (usize from = 0U; from < 2U; ++from)
        {
            VirtualSocket& socket = *sockets[from];
            sent_from[from] += socket.sent_count;
            for (usize index = 0U; index < socket.sent_count && !dead[from]; ++index)
            {
                const VirtualSocket::Outbound& out = socket.sent[index];
                TurnChannelData relayed;
                if (out.peer == kTurnAt && turn_read_channel_data(out.datagram.view(), relayed))
                {
                    ++sent_to[0];
                    relayed_largest = (out.datagram.size > relayed_largest) ? out.datagram.size : relayed_largest;
                    enqueue(0U, relayed.data, kRelayedAt); // the relay's server sends it on from the relayed address
                    continue;
                }
                usize to = m_servers;
                for (usize target = 0U; target < m_servers; ++target)
                {
                    to = (server_at(target) == out.peer) ? target : to;
                }
                if (to == m_servers)
                {
                    ++stray;
                    continue;
                }
                ++sent_to[to];
                enqueue(to, out.datagram.view(), socket.local);
            }
            socket.sent_count = 0U;
        }
        for (usize index = 0U; index < m_servers; ++index)
        {
            VirtualSocket& socket = m_server[index]->socket;
            sent_by[index] += socket.sent_count;
            for (usize sent = 0U; sent < socket.sent_count; ++sent)
            {
                const VirtualSocket::Outbound& out = socket.sent[sent];
                if (out.peer == kClientAt)
                {
                    send_to_client(0U, out.datagram.view(), server_at(index));
                }
                else if (out.peer == kClientMovedAt)
                {
                    send_to_client(1U, out.datagram.view(), server_at(index));
                }
                else if (out.peer == kRelayedAt)
                {
                    Datagram wrapped;
                    wrapped.size = turn_write_channel_data(kTurnChannelFirst, out.datagram.view(),
                                                           Span<u8>(wrapped.bytes, sizeof(wrapped.bytes)));
                    REQUIRE(wrapped.size != 0U);
                    send_to_client(1U, wrapped.view(), kTurnAt);
                }
                else
                {
                    ++stray;
                }
            }
            socket.sent_count = 0U;
        }
    }

    // A server's datagram toward client socket `socket`, lost while its network is dead.
    void send_to_client(usize socket, ConstSpan<u8> datagram, const Endpoint& from)
    {
        if (!dead[socket])
        {
            enqueue((socket == 0U) ? kToClient : kToMoved, datagram, from);
        }
    }

    // Where a flight arrives.
    VirtualSocket& arrival(usize to)
    {
        if (to == kToClient)
        {
            return client_socket;
        }
        if (to == kToMoved)
        {
            return moved_socket;
        }
        return m_server[to]->socket;
    }

    u64 next_event()
    {
        send_all();
        const bool arrived = client_socket.wait_readable(0U) || moved_socket.wait_readable(0U);
        u64 next = (arrived || m_client_next <= now) ? now : m_client_next;
        for (usize index = 0U; index < m_servers; ++index)
        {
            if (m_server[index]->socket.wait_readable(0U) || m_server_next[index] <= now)
            {
                next = now;
            }
            next = (m_server_next[index] < next) ? m_server_next[index] : next;
        }
        for (usize index = 0U; index < m_count; ++index)
        {
            next = (m_flights[index].at < next) ? m_flights[index].at : next;
        }
        return next;
    }

    void run_at(u64 at)
    {
        m_stalled = (at <= now && m_count == 0U) ? m_stalled + 1U : 0U;
        REQUIRE(m_stalled < 256U);
        now = (at > now) ? at : now;
        client_clock.now = now;
        for (usize index = 0U; index < m_servers; ++index)
        {
            m_server[index]->clock.now = now;
        }
        // Due flights arrive in the order they were sent (a path without jitter keeps it); the rest keep theirs.
        usize kept = 0U;
        for (usize index = 0U; index < m_count; ++index)
        {
            const Flight& flight = m_flights[index];
            if (flight.at > now)
            {
                if (kept != index)
                {
                    m_flights[kept] = flight;
                }
                ++kept;
                continue;
            }
            VirtualSocket& socket = arrival(flight.to);
            if (socket.pending() == VirtualSocket::kQueue)
            {
                continue; // the host's buffer is full: dropped, as a kernel drops it
            }
            Datagram datagram;
            std::memcpy(datagram.bytes, flight.bytes, flight.size);
            datagram.size = flight.size;
            socket.deliver(datagram, flight.from);
        }
        m_count = kept;
        m_turn = !m_turn;
        client_socket.throttle(busy, m_turn);
        moved_socket.throttle(busy, m_turn);
        client_socket.busy_after = stuck[0] ? 0U : client_socket.busy_after;
        moved_socket.busy_after = stuck[1] ? 0U : moved_socket.busy_after;
        m_client_next = client_loop.poll();
        for (usize index = 0U; index < m_servers; ++index)
        {
            m_server_next[index] = m_server[index]->loop.poll();
        }
    }

    std::unique_ptr<ServerStack> m_server[kMaxServers];
    usize m_servers = 0U;
    u64 m_server_next[kMaxServers] = {kNeverNs, kNeverNs};
    u64 m_client_next = kNeverNs;
    Flight m_flights[kFlights];
    usize m_count = 0U;
    usize m_stalled = 0U;
    bool m_turn = false;
};

constexpr usize kServerIds = 16U; // the ingress's default length

// A session secret and the start that opens it on a host, which fills its own ID length.
struct HostKey
{
    u8 secret[kQuicKeyedSecretBytes] = {};
    QuicKeyedStart start;

    explicit HostKey(usize peer_id_bytes, u8 fill = 0x5BU)
    {
        std::memset(secret, fill, sizeof(secret));
        start.secret = Span<u8>(secret, sizeof(secret));
        start.peer_id_bytes = peer_id_bytes;
    }

    [[nodiscard]] bool zeroed() const
    {
        constexpr u8 none[kQuicKeyedSecretBytes] = {};
        return std::memcmp(secret, none, sizeof(secret)) == 0;
    }
};

// A datagram from nowhere for the connection ID `id`: nothing in it opens.
Datagram forged_for(ConstSpan<u8> id)
{
    Datagram forged;
    forged.size = 64U;
    std::memset(forged.bytes, 0x3C, forged.size);
    forged.bytes[0] = 0x40U;
    std::memcpy(forged.bytes + 1U, id.data(), id.size());
    return forged;
}

// The keys a server and a client host need, ready before either is made.
struct HostKeys
{
    HostKeys()
    {
        REQUIRE(reset.init(ConstSpan<u8>(kResetSecret)) == CryptoError::None);
        REQUIRE(tokens.init(ConstSpan<u8>(kTokenKey), {}) == CryptoError::None);
        REQUIRE(client_reset.init(ConstSpan<u8>(kClientSecret)) == CryptoError::None);
    }

    QuicResetKey reset;
    QuicTokenKeys tokens;
    QuicResetKey client_reset;
};

// `preferred` (port 0: none) is an IPv4 preferred address the server's socket 1 is at (RFC 9000 section 9.6).
QuicServerConfig echo_server_config(const Identity& identity, const Endpoint& preferred = {})
{
    QuicServerConfig config;
    config.connection = config_for(QuicSide::Server, identity, QuicVersion::V1, 1U);
    config.connection.streams = limits();
    config.connection.entropy_seed = {};
    if (preferred.port != 0U)
    {
        QuicTransportParameters& parameters = config.connection.parameters;
        parameters.has_preferred_address = true;
        std::memcpy(parameters.preferred_address.ipv4, preferred.address.bytes, 4U);
        parameters.preferred_address.ipv4_port = preferred.port;
        config.connection.preferred_socket = 1U;
    }
    return config;
}

QuicClientConfig real_client_config(const Identity& identity)
{
    QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
    config.connection.entropy_seed = {};
    return config;
}

// A host's configuration with its sockets shared with STUN (`shared`): no grease_quic_bit (RFC 9443 section 3).
template <class Config> Config sharing(Config config, const MultiplexHandler* shared)
{
    config.connection.grease_quic_bit = config.connection.grease_quic_bit && shared == nullptr;
    return config;
}

IoLoopConfig shared_loop(const SocketSet& sockets, const MultiplexHandler* shared)
{
    IoLoopConfig config;
    config.multiplexed = (shared != nullptr) ? (1U << sockets.size()) - 1U : 0U;
    return config;
}

// An echoing server host and a client host, each behind its own loop on real UDP sockets and the host's clock: the
// server's are `server_sockets` (its second at `preferred`, its preferred address, when that has a port), the
// client's `client_sockets`; a loop given a MultiplexHandler shares all its sockets with it (ICE beside QUIC).
// What a case's server admits: its handshake rules and its live connections at most (0 for the configuration's own).
struct ServerTerms
{
    HandshakeRules rules;
    u32 connections = 0U;
};

QuicServerConfig with_terms(QuicServerConfig config, const ServerTerms& terms)
{
    config.connections = (terms.connections != 0U) ? terms.connections : config.connections;
    return config;
}

struct RealHosts : HostKeys
{
    RealHosts(const SocketSet& server_sockets, const SocketSet& client_sockets, const Endpoint& preferred = {},
              MultiplexHandler* server_shared = nullptr, MultiplexHandler* client_shared = nullptr,
              const ServerTerms& terms = {})
        : buckets(allocator, terms.rules),
          server(allocator, server_sockets, clock, ingress, routes, reset, &tokens, echo,
                 with_terms(sharing(echo_server_config(identity, preferred), server_shared), terms)),
          server_loop(allocator, server_sockets, clock, ingress, server, shared_loop(server_sockets, server_shared),
                      server_shared),
          client(allocator, client_sockets, client_ingress, client_routes, client_reset, app,
                 sharing(real_client_config(identity), client_shared)),
          client_loop(allocator, client_sockets, clock, client_ingress, client,
                      shared_loop(client_sockets, client_shared), client_shared),
          m_server_sockets(server_sockets), m_client_sockets(client_sockets)
    {
        REQUIRE(server.ready());
        REQUIRE(server_loop.ready());
        REQUIRE(client.ready());
        REQUIRE(client_loop.ready());
    }

    // Serves both ends until `done` holds or `seconds` pass: whether it held.
    template <class Done> bool serve_until(Done done, u64 seconds)
    {
        const u64 deadline = clock.monotonic_ns() + (seconds * kNanosPerSecond);
        while (!done())
        {
            if (clock.monotonic_ns() >= deadline)
            {
                return false;
            }
            static_cast<void>(client_loop.poll());
            static_cast<void>(m_server_sockets.wait_readable(kMs));
            static_cast<void>(server_loop.poll());
            static_cast<void>(m_client_sockets.wait_readable(kMs));
        }
        return true;
    }

    Identity identity;
    CountingAllocator allocator;
    HostClock clock;
    ConnectionIdTable routes{allocator, 64U};
    HandshakeBuckets buckets;
    Ingress ingress{IngressConfig{}, routes, buckets, &tokens, nullptr, &reset};
    EchoApp echo;
    QuicServer server;
    IoLoop server_loop;
    ConnectionIdTable client_routes{allocator, 64U};
    Ingress client_ingress{client_ingress_config(), client_routes};
    ClientApp app;
    QuicClient client;
    IoLoop client_loop;

private:
    SocketSet m_server_sockets;
    SocketSet m_client_sockets;
};

void hostile(Network& network, u64 seed)
{
    network.rng.state = seed;
    network.path.loss = 40U;
    network.path.duplicate = 30U;
    network.path.jitter_ns = 8U * kMs;
}
} // namespace

TEST_CASE("QUIC client: many connections over one socket reach two servers in both versions over hostile paths, "
          "serve without allocation and leave nothing routed when they close",
          "[net][4.2a][quic-client]")
{
    for (u64 round = 0U; round < 3U; ++round)
    {
        for (const QuicVersion version : kVersions)
        {
            INFO("round " << round << ", version " << static_cast<u32>(version));
            Identity identity;
            auto network = std::make_unique<Network>(identity, Setup{}, client_config(identity, version, {}), 2U);
            if (round != 0U)
            {
                hostile(*network, (round * 10U) + static_cast<u64>(version));
            }
            network->busy = round == 2U;
            static constexpr usize kConnections = 12U;
            QuicHandle handles[kConnections];
            for (usize index = 0U; index < kConnections; ++index)
            {
                handles[index] = network->connect(index % 2U, index);
                REQUIRE(handles[index].valid());
            }
            CHECK(network->client.live() == kConnections);
            // Serving allocates nothing but stream buffers, as each connection's slots first hold streams and grow:
            // every other buffer was taken by connect().
            const auto others = [&]
            {
                usize calls = network->client_allocator.calls();
                for (const QuicHandle handle : handles)
                {
                    const QuicConnection* const connection = network->client.connection(handle);
                    calls -= (connection != nullptr) ? connection->buffer_allocations() : 0U;
                }
                return calls;
            };
            const usize allocations = others();
            REQUIRE(network->run_until(
                [&]
                {
                    for (const QuicHandle handle : handles)
                    {
                        const QuicConnection* const connection = network->client.connection(handle);
                        if (connection == nullptr || !network->app.echoed(handle) || !connection->confirmed())
                        {
                            return false;
                        }
                    }
                    return !network->client.token_for(server_at(0U), version).empty() &&
                           !network->client.token_for(server_at(1U), version).empty();
                }));
            CHECK(others() == allocations);
            CHECK(network->server(0U).server.live() == kConnections / 2U);
            CHECK(network->server(1U).server.live() == kConnections / 2U);
            for (const QuicHandle handle : handles)
            {
                CHECK(network->live(handle).version() == version);
            }
            const QuicClientCounters counters = network->client.counters();
            CHECK(counters.connected == kConnections);
            CHECK(counters.foreign_path == 0U);
            CHECK(counters.restarts == 0U);
            CHECK(counters.tokens_kept >= 2U);
            CHECK(network->stray == 0U);
            if (round == 2U)
            {
                CHECK(network->client_socket.send_calls > counters.datagrams_sent / 2U);
            }

            // Every connection closes: both ends reclaim their slots and the client routes nothing more.
            for (const QuicHandle handle : handles)
            {
                network->live(handle).close(0U, {}, network->now);
                network->wake(handle);
            }
            REQUIRE(network->run_until(
                [&]
                {
                    return network->client.live() == 0U && network->server(0U).server.live() == 0U &&
                           network->server(1U).server.live() == 0U;
                }));
            CHECK(network->app.closed == kConnections);
            CHECK(network->client.counters().closed == kConnections);
            CHECK(network->client_routes.size() == 0U);
            for (const QuicHandle handle : handles)
            {
                CHECK(network->client.connection(handle) == nullptr);
                CHECK(network->app.state(handle).close.local);
            }
        }
    }
}

TEST_CASE("QUIC client: Version Negotiation is followed once into the version the client prefers, and ends a "
          "connection when it lists none of the client's or comes again",
          "[net][4.2a][quic-client]")
{
    Identity identity;
    Setup setup;
    setup.only_v2 = true;
    {
        // A client of version 1 that also runs version 2 is answered by a server of version 2 alone.
        auto network = std::make_unique<Network>(
            identity, setup, client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
        hostile(*network, 31U);
        const QuicHandle handle = network->connect(0U, 3U);
        REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
        CHECK(network->app.restarts == 1U);
        CHECK(network->client.counters().restarts == 1U);
        CHECK(network->server(0U).ingress.counters().negotiations >= 1U);
        CHECK(network->live(handle).version() == QuicVersion::V2);
        CHECK(network->live(handle).confirmed());
        CHECK(network->app.closed == 0U);
        // The connection that followed answers to its server's address: its stateless reset ends it.
        const Datagram reset = network->server_reset(handle);
        network->deliver_to_client(reset.view(), server_at(0U));
        static_cast<void>(network->client_loop.poll());
        CHECK(network->client.counters().peer_resets == 1U);
    }
    {
        // A second Version Negotiation, to the connection that followed the first, ends it.
        auto network = std::make_unique<Network>(
            identity, setup, client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
        const QuicHandle handle = network->connect(0U, 4U);
        REQUIRE(network->run_until([&] { return network->app.restarts == 1U; }));
        Datagram sent[8];
        const usize count = network->poll_client(sent, 8U);
        REQUIRE(count >= 1U);
        QuicHeader header;
        REQUIRE(parse_quic_header(sent[0].view(), kClientCid, header) == QuicHeaderError::None);
        REQUIRE(header.type == QuicPacketType::Initial);
        REQUIRE(header.version == static_cast<u32>(QuicVersion::V2));
        const u32 offered[] = {static_cast<u32>(QuicVersion::V1)};
        u8 answer[kQuicMaxVersionNegotiationBytes];
        const usize bytes =
            write_version_negotiation(header.dcid, header.scid, ConstSpan<u32>(offered), 0x1234U, Span<u8>(answer));
        REQUIRE(bytes != 0U);
        network->deliver_to_client(ConstSpan<u8>(answer, bytes), server_at(0U));
        static_cast<void>(network->client_loop.poll());
        static_cast<void>(network->client_loop.poll());
        CHECK(network->app.closed == 1U);
        CHECK(network->app.state(handle).close.version_negotiation);
        CHECK(network->app.state(handle).close.retry_version == static_cast<u32>(QuicVersion::V1));
        CHECK(network->client.counters().restarts == 1U);
        CHECK(network->client.live() == 0U);
        CHECK(network->client.connection(handle) == nullptr);
    }
    {
        // A client of version 1 alone gets nothing it runs: the connection ends.
        auto network = std::make_unique<Network>(identity, setup, client_config(identity, QuicVersion::V1, {}));
        const QuicHandle handle = network->connect(0U, 5U);
        REQUIRE(network->run_until([&] { return network->app.closed == 1U; }));
        CHECK(network->app.state(handle).close.version_negotiation);
        CHECK(network->app.state(handle).close.retry_version == 0U);
        CHECK(network->client.counters().restarts == 0U);
        CHECK(network->client.live() == 0U);
    }
}

TEST_CASE("QUIC client: a Retry is taken, and the NEW_TOKEN token it is given proves the next connection's address "
          "once",
          "[net][4.2a][quic-client]")
{
    for (const QuicVersion version : kVersions)
    {
        INFO("version " << static_cast<u32>(version));
        Identity identity;
        Setup setup;
        setup.always_retry = true;
        auto network = std::make_unique<Network>(identity, setup, client_config(identity, version, {}));
        hostile(*network, 41U + static_cast<u64>(version));
        const QuicHandle first = network->connect(0U, 1U);
        REQUIRE(network->run_until(
            [&] { return network->app.echoed(first) && !network->client.token_for(server_at(0U), version).empty(); }));
        CHECK(network->live(first).retried());
        const IngressCounters& ingress = network->server(0U).ingress.counters();
        CHECK(ingress.retries >= 1U);
        const u64 retries = ingress.retries;
        network->live(first).close(0U, {}, network->now);
        network->wake(first);
        REQUIRE(network->run_until([&] { return network->client.live() == 0U; }));

        const QuicHandle second = network->connect(0U, 2U);
        CHECK(network->client.counters().tokens_used == 1U);
        CHECK(network->client.token_for(server_at(0U), version).empty()); // carried once
        REQUIRE(network->run_until([&] { return network->app.echoed(second); }));
        CHECK_FALSE(network->live(second).retried());
        CHECK(ingress.retries == retries);
        CHECK(ingress.admitted_validated == 2U);
    }
}

TEST_CASE("QUIC client: a ticket's 0-RTT is written in the connection's first service and read by the server before "
          "the handshake completes",
          "[net][4.2a][quic-client][quic-early]")
{
    for (const QuicVersion version : kVersions)
    {
        INFO("version " << static_cast<u32>(version));
        ReadyFilter early;
        Identity identity(false, &early.filter);
        Setup setup;
        setup.early_context = kAppContext;
        setup.early_context_bytes = sizeof(kAppContext);
        Tickets tickets;
        auto network = std::make_unique<Network>(identity, setup, client_config(identity, version, {}, &tickets));
        const QuicHandle first = network->connect(0U, 1U);
        REQUIRE(network->run_until([&] { return network->app.echoed(first) && tickets.holds(); }));
        CHECK_FALSE(network->app.state(first).wrote_handshaking);

        const QuicHandle second = network->connect(0U, 2U);
        REQUIRE(network->live(second).handshake().early_data() == TlsEarlyData::Offered);
        REQUIRE(network->run_until([&] { return network->app.echoed(second); }));
        CHECK(network->live(second).handshake().early_data() == TlsEarlyData::Accepted);
        CHECK(network->app.state(second).wrote_handshaking);
        CHECK(network->server(0U).app.read_handshaking);
        CHECK(network->server(0U).app.early_bytes != 0U);
    }
}

TEST_CASE("QUIC client: the host searches the path MTU only through a socket that forbids fragmentation, and gives "
          "an IPv6 server its 1280-byte floor",
          "[net][net-path][quic-client][quic-pmtu]")
{
    for (const bool forbids : {true, false})
    {
        INFO("socket forbids fragmentation " << forbids);
        Identity identity;
        auto network = std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}));
        network->client_socket.offers.dont_fragment = forbids;
        const QuicHandle handle = network->connect(0U, 0U);
        REQUIRE(handle.valid());
        REQUIRE(network->run_until(
            [&]
            {
                const QuicConnection& connection = network->live(handle);
                return network->app.echoed(handle) &&
                       (connection.path_mtu().state() == QuicPmtuState::SearchComplete || !forbids);
            }));
        const QuicConnection& connection = network->live(handle);
        CHECK(connection.path_mtu().state() == (forbids ? QuicPmtuState::SearchComplete : QuicPmtuState::Disabled));
        CHECK(connection.path_mtu().size() == (forbids ? kQuicDefaultMaxDatagram : kQuicPmtuFloor));
        CHECK((connection.counters().path_probes != 0U) == forbids);

        // Toward an IPv6 server: its base is IPv6's floor, probed first, or asserted where nothing can be probed.
        QuicClientConnect request;
        request.server = Endpoint{IpAddress::v6_loopback(), 443U};
        const QuicHandle v6 = network->client.connect(request, network->now);
        REQUIRE(v6.valid());
        const QuicPathMtu& path = network->live(v6).path_mtu();
        CHECK(path.state() == (forbids ? QuicPmtuState::Base : QuicPmtuState::Disabled));
        CHECK(path.size() == (forbids ? kQuicPmtuFloor : kQuicIpv6BaseDatagram));
        CHECK(path.ceiling() == kQuicDefaultMaxDatagram);
    }
}

TEST_CASE("QUIC client: a host of two sockets searches the path MTU only where both forbid fragmentation",
          "[net][net-path][quic-client][quic-pmtu][client-migration]")
{
    for (const bool second_can : {true, false})
    {
        INFO("the second socket forbids fragmentation " << second_can);
        Identity identity;
        auto network =
            std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 1U, 2U);
        network->client_socket.offers.dont_fragment = true;
        network->moved_socket.offers.dont_fragment = second_can;
        const QuicHandle handle = network->connect(0U, 11U);
        REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
        const QuicConnection& connection = network->live(handle);
        CHECK((connection.path_mtu().state() != QuicPmtuState::Disabled) == second_can);
        CHECK((connection.counters().path_probes != 0U) == second_can);
    }
}

TEST_CASE("QUIC hosts: each end advertises its loop's receive slot as max_udp_payload_size, which bounds the "
          "other's path MTU search",
          "[net][net-path][quic-client][quic-pmtu]")
{
    Identity identity;
    Setup setup;
    setup.receive_bytes = 1300U;
    QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
    config.receive_bytes = 1350U;
    auto network = std::make_unique<Network>(identity, setup, config);
    network->client_socket.offers.dont_fragment = true;
    const QuicHandle handle = network->connect(0U, 0U);
    REQUIRE(handle.valid());
    REQUIRE(network->run_until(
        [&]
        {
            const QuicConnection& connection = network->live(handle);
            return network->app.echoed(handle) && connection.path_mtu().state() == QuicPmtuState::SearchComplete;
        }));
    const QuicConnection& client = network->live(handle);
    REQUIRE(client.peer_parameters_known());
    CHECK(client.peer_parameters().max_udp_payload_size == 1300U);
    CHECK(client.path_mtu().ceiling() == 1300U);
    CHECK(client.path_mtu().size() == 1300U);
    QuicConnection* const server = network->server(0U).server.connection(network->server(0U).app.last);
    REQUIRE(server != nullptr);
    REQUIRE(server->peer_parameters_known());
    CHECK(server->peer_parameters().max_udp_payload_size == 1350U);
    CHECK(server->path_mtu().ceiling() == 1350U);

    // The default slot, 1500 bytes, is above the search's 1472-byte ceiling, which it leaves.
    auto plain = std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}));
    const QuicHandle other = plain->connect(0U, 0U);
    REQUIRE(plain->run_until([&] { return plain->app.echoed(other); }));
    CHECK(plain->live(other).peer_parameters().max_udp_payload_size == 1500U);
    CHECK(plain->live(other).path_mtu().ceiling() == kQuicDefaultMaxDatagram);
}

TEST_CASE("QUIC client: the server's stateless reset ends a connection only from the server's address",
          "[net][4.2a][quic-client]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{},
                                             client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
    const QuicHandle handle = network->connect(0U, 1U);
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    QuicConnection& connection = network->live(handle);
    const Datagram reset = network->server_reset(handle);

    // The reset from another address ends nothing, nor do its last 20 or 9 bytes from the server's (a reset is at
    // least 21 bytes); the whole reset from the server's address drains the connection.
    network->deliver_to_client(reset.view(), kStranger);
    static_cast<void>(network->client_loop.poll());
    for (const usize tail : {usize{20}, usize{9}})
    {
        Datagram cut;
        cut.bytes[0] = reset.bytes[0];
        std::memcpy(cut.bytes + 1U, reset.bytes + reset.size - (tail - 1U), tail - 1U);
        cut.size = tail;
        network->deliver_to_client(cut.view(), server_at(0U));
        static_cast<void>(network->client_loop.poll());
    }
    CHECK(network->client.counters().peer_resets == 0U);
    CHECK(connection.state() == QuicConnectionState::Established);
    network->deliver_to_client(reset.view(), server_at(0U));
    static_cast<void>(network->client_loop.poll());
    CHECK(network->client.counters().peer_resets == 1U);
    REQUIRE(network->run_until([&] { return network->app.closed == 1U; }));
    CHECK(network->app.state(handle).close.stateless_reset);
    CHECK(network->client.live() == 0U);
}

TEST_CASE("QUIC client: a stateless reset is matched by its token among all the connections to one server",
          "[net][4.2a][quic-client]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{},
                                             client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
    QuicHandle handles[3];
    for (usize index = 0U; index < 3U; ++index)
    {
        handles[index] = network->connect(0U, index + 1U);
    }
    REQUIRE(network->run_until(
        [&]
        {
            return network->app.echoed(handles[0]) && network->app.echoed(handles[1]) &&
                   network->app.echoed(handles[2]);
        }));
    CHECK(network->client.live_tokens() == 3U);

    // Each of the three is a connection of the same address: the reset names the last, and the others stay.
    const Datagram reset = network->server_reset(handles[2]);
    network->deliver_to_client(reset.view(), server_at(0U));
    static_cast<void>(network->client_loop.poll());
    CHECK(network->client.counters().peer_resets == 1U);
    CHECK(network->live(handles[0]).state() == QuicConnectionState::Established);
    CHECK(network->live(handles[1]).state() == QuicConnectionState::Established);
    REQUIRE(network->run_until([&] { return network->app.closed == 1U; }));
    CHECK(network->app.state(handles[2]).close.stateless_reset);
    CHECK(network->client.live() == 2U);
    CHECK(network->client.live_tokens() == 2U);
}

TEST_CASE("QUIC client: a Packet Too Big report reaches the one connection to its address whose packet it quotes",
          "[net][net-path][quic-client]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{},
                                             client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
    QuicHandle handles[3];
    for (usize index = 0U; index < 3U; ++index)
    {
        handles[index] = network->connect(0U, index + 1U);
    }
    REQUIRE(network->run_until(
        [&]
        {
            return network->app.echoed(handles[0]) && network->app.echoed(handles[1]) &&
                   network->app.echoed(handles[2]);
        }));
    // A connection sends a PING no path carries, and the datagram that holds it is the one a hop reports.
    Datagram out[16];
    const auto ping = [&](QuicHandle handle) -> Datagram
    {
        QuicConnection& connection = network->live(handle);
        const ConstSpan<u8> id = connection.peer_cid();
        connection.ping();
        network->client.wake(handle);
        const usize count = network->poll_client(out, 16U);
        for (usize index = count; index > 0U; --index)
        {
            const Datagram& sent = out[index - 1U];
            if (sent.size > id.size() && (sent.bytes[0] & 0x80U) == 0U &&
                std::memcmp(sent.bytes + 1U, id.data(), id.size()) == 0)
            {
                return sent;
            }
        }
        FAIL("the connection sent no short header");
        return Datagram{};
    };

    // The middle one of three connections to one address.
    const Datagram sent = ping(handles[1]);
    Datagram forged = sent;
    forged.bytes[1U + network->live(handles[1]).peer_cid().size()] ^= 0x01U; // its tag guessed wrong
    network->client_socket.deliver(sent, server_at(1U), Ecn::NotEct, 1200U); // from an address it was not sent to
    network->client_socket.deliver(forged, server_at(0U), Ecn::NotEct, 1200U);
    network->client_socket.deliver(sent, server_at(0U), Ecn::NotEct, 1200U);
    static_cast<void>(network->client_loop.poll());
    CHECK(network->client_loop.counters().too_big == 3U);
    CHECK(network->client.counters().too_big == 1U);
    CHECK(network->client.counters().too_big_refused == 2U);
    // The PING fits the reported limit: matched, and the search finds the report inconsistent.
    CHECK(network->live(handles[1]).path_mtu().counters().hints_ignored == 1U);
    CHECK(network->live(handles[0]).path_mtu().counters().hints_ignored == 0U);
    CHECK(network->live(handles[2]).path_mtu().counters().hints_ignored == 0U);

    // A connection that ends leaves its address's list, and its siblings are still reached.
    network->live(handles[0]).close(0U, {}, network->now);
    REQUIRE(network->run_until([&] { return network->client.live() == 2U; }));
    network->client_socket.deliver(ping(handles[2]), server_at(0U), Ecn::NotEct, 1200U);
    static_cast<void>(network->client_loop.poll());
    CHECK(network->client.counters().too_big == 2U);
    CHECK(network->live(handles[2]).path_mtu().counters().hints_ignored == 1U);
}

TEST_CASE("QUIC client: its own ticket cache resumes the next connection once, may be off, or replaced by a store",
          "[net][4.2a][quic-client][quic-early]")
{
    const auto early_network = [](Identity& identity, const QuicClientConfig& config)
    {
        Setup setup;
        setup.early_context = kAppContext;
        setup.early_context_bytes = sizeof(kAppContext);
        return std::make_unique<Network>(identity, setup, config);
    };
    for (const QuicVersion version : kVersions)
    {
        INFO("version " << static_cast<u32>(version));
        ReadyFilter early;
        Identity identity(false, &early.filter);
        auto network = early_network(identity, client_config(identity, version, {}));
        const QuicHandle first = network->connect(0U, 1U);
        REQUIRE(
            network->run_until([&] { return network->app.echoed(first) && network->client.tickets().size() != 0U; }));
        const u32 held = network->client.tickets().size();

        const QuicHandle second = network->connect(0U, 2U);
        REQUIRE(network->live(second).handshake().early_data() == TlsEarlyData::Offered);
        CHECK(network->client.tickets().size() == held - 1U);
        CHECK(network->client.tickets().counters().taken == 1U);
        REQUIRE(network->run_until([&] { return network->app.echoed(second); }));
        CHECK(network->live(second).handshake().early_data() == TlsEarlyData::Accepted);
    }
    {
        // Entries 0: nothing is kept, and the next connection offers none.
        ReadyFilter early;
        Identity identity(false, &early.filter);
        QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
        config.tickets.entries = 0U;
        auto network = early_network(identity, config);
        const QuicHandle first = network->connect(0U, 1U);
        REQUIRE(network->run_until([&] { return network->app.echoed(first); }));
        CHECK(network->client.tickets().counters().kept == 0U);
        const QuicHandle second = network->connect(0U, 2U);
        CHECK(network->live(second).handshake().early_data() == TlsEarlyData::None);
    }
    {
        // A store of the caller's takes the tickets; the client's own stays empty.
        ReadyFilter early;
        Identity identity(false, &early.filter);
        Tickets tickets;
        auto network = early_network(identity, client_config(identity, QuicVersion::V1, {}, &tickets));
        const QuicHandle first = network->connect(0U, 1U);
        REQUIRE(network->run_until([&] { return network->app.echoed(first) && tickets.holds(); }));
        CHECK(network->client.tickets().counters().kept == 0U);
    }
    for (const bool turn : {true, false})
    {
        // A ticket past the age limit is gone within a turn, or before the next connection would offer it.
        INFO("turn " << turn);
        ReadyFilter early;
        Identity identity(false, &early.filter);
        QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
        config.tickets.max_age_ns = 1000U * kMs;
        auto network = early_network(identity, config);
        const QuicHandle first = network->connect(0U, 1U);
        REQUIRE(
            network->run_until([&] { return network->app.echoed(first) && network->client.tickets().size() != 0U; }));
        if (turn)
        {
            REQUIRE(network->run_until([&] { return network->client.tickets().size() == 0U; }));
        }
        else
        {
            network->now += 2000U * kMs;
            const QuicHandle second = network->connect(0U, 2U);
            CHECK(network->live(second).handshake().early_data() == TlsEarlyData::None);
            CHECK(network->client.tickets().size() == 0U);
        }
        CHECK(network->client.tickets().counters().expired != 0U);
    }
}

TEST_CASE("QUIC client: a datagram for a connection from another address than its server's opens nothing and is "
          "counted",
          "[net][4.2a][quic-client]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{},
                                             client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
    const QuicHandle handle = network->connect(0U, 1U);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
    // The server's next datagram, copied: the copy arrives from another address first.
    QuicConnection* const served = network->server(0U).server.connection(network->server(0U).app.last);
    REQUIRE(served != nullptr);
    served->ping();
    network->server(0U).server.wake(network->server(0U).app.last);
    VirtualSocket& socket = network->server(0U).socket;
    // The PING leaves when the server connection's pacer lets it.
    for (usize turn = 0U; turn < 8U && socket.sent_count == 0U; ++turn)
    {
        static_cast<void>(network->server(0U).loop.poll());
        if (socket.sent_count == 0U)
        {
            network->set_clock(served->next_timer_ns());
        }
    }
    REQUIRE(socket.sent_count >= 1U);
    const Datagram copy = socket.sent[0].datagram;
    const QuicConnectionCounters before = network->live(handle).counters();
    network->deliver_to_client(copy.view(), kStranger);
    static_cast<void>(network->client_loop.poll());
    // A client takes nothing from an address its server never used (RFC 9000 section 9), and keeps its path.
    CHECK(network->client.counters().foreign_path == 1U);
    CHECK(network->live(handle).counters().foreign_datagrams == before.foreign_datagrams + 1U);
    CHECK(network->live(handle).counters().packets_opened == before.packets_opened);
    CHECK(network->live(handle).path().peer == server_at(0U));
    network->deliver_to_client(copy.view(), server_at(0U));
    static_cast<void>(network->client_loop.poll());
    CHECK(network->live(handle).counters().packets_opened == before.packets_opened + 1U);
}

TEST_CASE("QUIC client: the pool's bounds, stale handles, a TLS context per connection and the configurations "
          "refused",
          "[net][4.2a][quic-client]")
{
    Identity identity;
    Identity stranger(true); // a client context pinning another key
    {
        QuicClientConfig config = client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions));
        config.connections = 2U;
        auto network = std::make_unique<Network>(identity, Setup{}, config);
        const QuicHandle a = network->connect(0U, 1U);
        const QuicHandle b = network->connect(0U, 2U, &stranger.client);
        REQUIRE(a.valid());
        REQUIRE(b.valid());
        QuicClientConnect request;
        request.server = server_at(0U);
        CHECK_FALSE(network->client.connect(request, network->now).valid()); // the pool is full
        CHECK(network->client.counters().refused == 1U);

        // The connection given the stranger's context refuses the server's key; the other completes.
        REQUIRE(network->run_until([&] { return network->app.echoed(a) && network->app.closed == 1U; }));
        CHECK(network->app.state(b).close.error_code >= 0x100U);
        CHECK(network->app.state(b).close.error_code < 0x200U);
        CHECK(network->client.connection(b) == nullptr);
        network->client.wake(b); // a stale handle wakes nothing

        const QuicHandle c = network->connect(0U, 3U);
        REQUIRE(c.valid());
        CHECK(c.slot == b.slot);
        CHECK(c.generation == b.generation + 1U);
        CHECK(network->client.connection(b) == nullptr);
        CHECK(network->client.connection(c) != nullptr);

        network->live(c).close(0U, {}, network->now);
        network->wake(c);
        REQUIRE(network->run_until([&] { return network->client.live() == 1U; }));
        request.server = Endpoint{IpAddress::v4(10, 0, 0, 1), 0U};
        CHECK_FALSE(network->client.connect(request, network->now).valid()); // port 0
        u8 long_token[kQuicMaxCarriedTokenBytes + 1U] = {};
        request.server = server_at(0U);
        request.token = ConstSpan<u8>(long_token);
        CHECK_FALSE(network->client.connect(request, network->now).valid());
        CHECK(network->client.counters().refused == 3U);

        // A connect refused any allocation, its handshake keys included, takes no slot and holds nothing: each call
        // refused in turn until one connects.
        request.token = {};
        CountingAllocator& allocator = network->client_allocator;
        bool connected = false;
        usize refusals = 0U;
        for (usize allowed = 0U; !connected && allowed < 64U; ++allowed)
        {
            const usize held = allocator.live();
            allocator.refuse_call(allocator.calls() + allowed);
            connected = network->client.connect(request, network->now).valid();
            allocator.refuse_call(~usize{0});
            if (!connected)
            {
                ++refusals;
                CHECK(allocator.live() == held);
                CHECK(network->client.live() == 1U);
            }
        }
        CHECK(connected);
        CHECK(refusals != 0U);
        CHECK(network->client.live() == 2U);

        // A client's ingress produces no admission and no early datagram; were one handed over, it is dropped.
        network->client.on_admit(IngressDecision{}, ReceivedDatagram{}, network->now);
        network->client.on_early(IngressDecision{}, ReceivedDatagram{}, network->now);
        CHECK(network->client.counters().unexpected == 2U);
    }

    CountingAllocator allocator;
    ConnectionIdTable routes(allocator, 64U, ConstSpan<u8>(kHostPrf));
    QuicResetKey reset;
    REQUIRE(reset.init(ConstSpan<u8>(kClientSecret)) == CryptoError::None);
    Ingress ingress(client_ingress_config(), routes);
    IngressConfig v1_only = client_ingress_config();
    v1_only.version_count = 1U;
    Ingress narrow(v1_only, routes);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    Ingress server_ingress(IngressConfig{}, routes, buckets, nullptr, nullptr);
    VirtualSocket socket;
    ClientApp app;
    const QuicClientConfig good = client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions));
    const auto ready = [&](const QuicClientConfig& config, const Ingress& with)
    {
        const QuicClient client(allocator, socket, with, routes, reset, app, config);
        return client.ready();
    };
    CHECK(ready(good, ingress));
    CHECK_FALSE(ready(good, server_ingress));
    CHECK_FALSE(ready(good, narrow)); // version 2 is in its preference
    const auto refused = [&](auto change)
    {
        QuicClientConfig config = good;
        change(config);
        return !ready(config, ingress);
    };
    CHECK(refused([](QuicClientConfig& c) { c.connection.side = QuicSide::Server; }));
    CHECK(refused([](QuicClientConfig& c) { c.connection.tls = nullptr; }));
    CHECK(refused([](QuicClientConfig& c) { c.connection.max_datagram_bytes = 1199U; }));
    CHECK(refused([](QuicClientConfig& c) { c.connection.entropy_seed = ConstSpan<u8>(kHostPrf, 5U); }));
    CHECK(refused([](QuicClientConfig& c) { c.connections = 0U; }));
    CHECK(refused([](QuicClientConfig& c) { c.connections = kQuicMaxHostConnections + 1U; }));
    CHECK(refused([](QuicClientConfig& c) { c.tokens = kQuicMaxClientTokens + 1U; }));
    CHECK(refused([](QuicClientConfig& c) { c.tickets.per_binding = 0U; }));
    CHECK(refused([](QuicClientConfig& c) { c.send_slots = 0U; }));
    CHECK(refused([](QuicClientConfig& c) { c.send_retry_ns = 0U; }));
    CHECK(refused([](QuicClientConfig& c) { c.receive_bytes = 1199U; }));
    CHECK(refused([](QuicClientConfig& c) { c.receive_bytes = 65528U; }));
    CHECK_FALSE(refused([](QuicClientConfig& c) { c.receive_bytes = 65527U; }));
    CHECK_FALSE(refused([](QuicClientConfig& c) { c.tokens = 0U; }));

    // Every allocation it makes, refused in turn, leaves it not ready (and leaks nothing: the sanitizers' lanes).
    bool built = false;
    usize refusals = 0U;
    for (usize allowed = 0U; !built && allowed < 64U; ++allowed)
    {
        allocator.refuse_after(allocator.calls() + allowed);
        built = ready(good, ingress);
        allocator.refuse_after(~usize{0});
        refusals += built ? 0U : 1U;
    }
    CHECK(built);
    CHECK(refusals > 6U);
}

TEST_CASE("QUIC hosts: the raw UDP path shares a socket with TLS connections, over hostile paths",
          "[net][4.2a][raw-path]")
{
    const u64 seed = GENERATE(11U, 12U, 13U);
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{},
                                             client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
    hostile(*network, seed);
    HostKey at_server(kClientCid);
    HostKey at_client(kServerIds);
    const QuicHandle served = network->server(0U).server.open_keyed(Endpoint{}, at_server.start, network->now);
    REQUIRE(served.valid());
    CHECK(at_server.zeroed());
    const QuicHandle keyed = network->open_keyed(0U, seed, at_client.start);
    REQUIRE(keyed.valid());
    CHECK(at_client.zeroed());
    const QuicHandle tls = network->connect(0U, seed + 100U);
    REQUIRE(network->run_until([&] { return network->app.echoed(keyed) && network->app.echoed(tls); }));
    QuicConnection& server = network->served(0U, served);
    CHECK(server.address_validated());
    CHECK(server.peer_parameters_known());
    CHECK(network->live(keyed).confirmed());
    CHECK(network->live(keyed).new_token().empty()); // a keyed path proves its address by the session
    CHECK(network->stray == 0U);
}

TEST_CASE("QUIC hosts: a server opened with no peer takes the first address whose packet opens, and only that",
          "[net][4.2a][raw-path]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{},
                                             client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
    HostKey at_server(kClientCid);
    HostKey at_client(kServerIds);
    u8 server_id[kServerIds];
    REQUIRE(quic_keyed_connection_id(ConstSpan<u8>(at_server.secret), QuicSide::Server,
                                     Span<u8>(server_id, sizeof(server_id))) == CryptoError::None);
    ServerStack& stack = network->server(0U);
    const QuicHandle served = stack.server.open_keyed(Endpoint{}, at_server.start, network->now);
    REQUIRE(served.valid());
    QuicConnection& server = network->served(0U, served);

    // A forgery from anywhere reaches the connection, opens nothing, binds nothing and draws no answer.
    const Datagram forged = forged_for(ConstSpan<u8>(server_id, sizeof(server_id)));
    stack.socket.deliver(forged, kStranger);
    static_cast<void>(stack.loop.poll());
    CHECK(server.counters().packets_opened == 0U);
    CHECK(server.counters().packets_dropped != 0U);
    CHECK(stack.server.counters().foreign_path == 0U);
    CHECK(stack.socket.sent_count == 0U);

    const QuicHandle keyed = network->open_keyed(0U, 21U, at_client.start);
    REQUIRE(network->run_until([&] { return network->app.echoed(keyed); }));
    CHECK(server.counters().packets_opened != 0U);

    // Bound: the same forgery is now a datagram from another address, which opens nothing, so no path joins and
    // nothing is sent there.
    const QuicConnectionCounters before = server.counters();
    const usize sent = stack.socket.sent_count;
    stack.socket.deliver(forged, kStranger);
    static_cast<void>(stack.loop.poll());
    CHECK(stack.server.counters().foreign_path == 1U);
    CHECK(server.counters().datagrams_received == before.datagrams_received + 1U);
    CHECK(server.counters().packets_opened == before.packets_opened);
    CHECK(server.paths().find(QuicPath{0U, kStranger}) == kQuicNoPath);
    CHECK(server.path().peer != kStranger);
    CHECK(stack.socket.sent_count == sent);
}

TEST_CASE("QUIC hosts: a raw UDP path refused leaves its slot and route free and its secret zeroed",
          "[net][4.2a][raw-path]")
{
    Identity identity;
    Setup setup;
    setup.connections = 1U;
    QuicClientConfig settings = client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions));
    settings.connections = 1U;
    auto network = std::make_unique<Network>(identity, setup, settings);
    ServerStack& stack = network->server(0U);

    SECTION("a client asked for port 0")
    {
        HostKey key(kServerIds);
        CHECK_FALSE(network->client.open_keyed(Endpoint{server_at(0U).address, 0U}, key.start, network->now).valid());
        CHECK(key.zeroed());
        CHECK(network->client.counters().refused == 1U);
    }
    SECTION("an AEAD the connection refuses: the route goes with it, and the slot takes the next")
    {
        HostKey key(kClientCid);
        key.start.aead = AlgorithmId::X25519;
        const usize routes = stack.routes.size();
        CHECK_FALSE(stack.server.open_keyed(Endpoint{}, key.start, network->now).valid());
        CHECK(key.zeroed());
        CHECK(stack.routes.size() == routes);
        CHECK(stack.server.live() == 0U);
        HostKey good(kClientCid);
        CHECK(stack.server.open_keyed(Endpoint{}, good.start, network->now).valid());
        CHECK(stack.server.live() == 1U);
    }
    SECTION("a full pool")
    {
        HostKey first(kClientCid);
        const QuicHandle held = stack.server.open_keyed(Endpoint{}, first.start, network->now);
        REQUIRE(held.valid());
        HostKey second(kClientCid, 0x99U);
        CHECK_FALSE(stack.server.open_keyed(Endpoint{}, second.start, network->now).valid());
        CHECK(second.zeroed());
        CHECK(stack.server.counters().refused == 1U);
        CHECK(stack.server.connection(held) != nullptr);
    }
}

TEST_CASE("QUIC hosts: a server without a TLS context serves the raw UDP path and refuses every handshake",
          "[net][4.2a][raw-path]")
{
    Identity identity;
    Setup setup;
    setup.raw_only = true;
    auto network = std::make_unique<Network>(identity, setup,
                                             client_config(identity, QuicVersion::V1, ConstSpan<u32>(kBothVersions)));
    HostKey at_server(kClientCid);
    HostKey at_client(kServerIds);
    REQUIRE(network->server(0U).server.open_keyed(Endpoint{}, at_server.start, network->now).valid());
    const QuicHandle keyed = network->open_keyed(0U, 31U, at_client.start);
    const QuicHandle tls = network->connect(0U, 32U);
    REQUIRE(network->run_until([&] { return network->app.echoed(keyed) && network->app.state(tls).closed; }));
    CHECK(network->app.state(tls).close.error_code == static_cast<u64>(QuicTransportError::ConnectionRefused));
    CHECK(network->server(0U).server.counters().refused != 0U);
}

TEST_CASE("QUIC client: a client host is served over the host's loopback through real UDP sockets",
          "[net][4.2a][quic-client]")
{
    const bool raw_path = GENERATE(false, true);
    // Windows' Registered I/O carries the hosts as the plain path does (a no-op elsewhere): posted buffers for the
    // bursts, each a datagram of the loop's slots.
    const bool registered = GENERATE(false, true);
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    options.registered_io = registered;
    options.ring_buffers = registered ? 1024U : options.ring_buffers;
    options.ring_datagram_bytes = registered ? 1500U : 0U;
    SocketError error = SocketError::Failed;
    UdpSocket server_socket = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client_socket = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
#if CRD_OS_WINDOWS
    CHECK(server_socket.features().lent_receive == registered);
    CHECK(client_socket.features().lent_receive == registered);
#endif
    RealHosts hosts(server_socket, client_socket);

    QuicClientConnect request;
    request.server = server_socket.local_endpoint();
    HostKey at_server(kClientCid);
    HostKey at_client(kServerIds);
    if (raw_path)
    {
        REQUIRE(hosts.server.open_keyed(Endpoint{}, at_server.start, hosts.clock.monotonic_ns()).valid());
    }
    const QuicHandle handle = raw_path
                                  ? hosts.client.open_keyed(request.server, at_client.start, hosts.clock.monotonic_ns())
                                  : hosts.client.connect(request, hosts.clock.monotonic_ns());
    hosts.app.begin(handle, 9U);
    CHECK(hosts.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    CHECK(hosts.server.live() == 1U);
    const QuicConnection* const connection = hosts.client.connection(handle);
    REQUIRE(connection != nullptr);
    CHECK(connection->confirmed());
    CHECK(hosts.client.counters().datagrams_sent != 0U);
    if (raw_path)
    {
        return;
    }
    // The server's NEW_TOKEN token is remembered for its address.
    CHECK(hosts.serve_until([&] { return !hosts.client.token_for(request.server, QuicVersion::V1).empty(); }, 5U));
}

// What the ICE hosts of the shared-socket case tell their application: candidates to signal to the other side.
class SignalledIce final : public IceHostEvents
{
public:
    void on_candidate(u32 session, const IceCandidate& candidate, const Endpoint*) noexcept override
    {
        REQUIRE(signalled.try_push_back(candidate));
        REQUIRE(sessions.try_push_back(session));
    }
    void on_gathered(u32) noexcept override { ++gathered; }
    void on_state(u32, IceState state) noexcept override { last = state; }

    crd::containers::FixedArray<IceCandidate, 8> signalled;
    crd::containers::FixedArray<u32, 8> sessions; // each candidate's session
    usize gathered = 0U;
    IceState last = IceState::Running;
};

TEST_CASE("QUIC hosts: ICE finds the path over the hosts' real UDP sockets, and a QUIC connection takes the selected "
          "pair's socket beside its consent checks",
          "[net][4.2a][quic-client][ice][ice-host][net-reach]")
{
    // One host candidate each on the loopback, a socket bound to it (decision S83.1), shared by QUIC and ICE.
    IceGathered server_host;
    server_host.address = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    server_host.base = server_host.address;
    IceGathered client_hosts[2] = {server_host, server_host};
    UdpSocket server_socket;
    UdpSocket client_sockets[2];
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(client_hosts), UdpOptions{}, Span<UdpSocket>(client_sockets)) == 2U);
    client_hosts[0].local_preference = 65279U; // the client's second socket is its better candidate
    DatagramSocket* const client_set[] = {&client_sockets[0], &client_sockets[1]};
    const SocketSet server_sockets(server_socket);
    const SocketSet client_sockets_set{ConstSpan<DatagramSocket*>(client_set)};

    // The agents before the hosts: a host outlives none of its sessions. The server's is full or lite (S90): a lite
    // server sends no check, and the client's consent checks keep both sides' grants.
    const bool lite = GENERATE(false, true);
    INFO("lite server " << lite);
    IceConfig controlling;
    controlling.peer_lite = lite;
    IceConfig controlled;
    controlled.role = IceRole::Controlled;
    controlled.lite = lite;
    IceAgent client_agent(controlling);
    IceAgent server_agent(controlled);
    CountingAllocator ice_allocator;
    SignalledIce server_events;
    SignalledIce client_events;
    IceHost server_ice(ice_allocator, server_sockets, server_events, IceHostConfig{});
    IceHost client_ice(ice_allocator, client_sockets_set, client_events, IceHostConfig{});
    REQUIRE(server_ice.ready());
    REQUIRE(client_ice.ready());
    RealHosts hosts(server_sockets, client_sockets_set, {}, &server_ice, &client_ice);

    REQUIRE(client_agent.set_remote_credentials(server_agent.local_ufrag(), server_agent.local_password()));
    REQUIRE(server_agent.set_remote_credentials(client_agent.local_ufrag(), client_agent.local_password()));
    REQUIRE(server_ice.add(IceSession{&server_agent, nullptr}, ConstSpan<IceGathered>(&server_host, 1U)) == 0);
    REQUIRE(client_ice.add(IceSession{&client_agent, nullptr}, ConstSpan<IceGathered>(client_hosts)) == 0);
    for (const IceCandidate& candidate : client_events.signalled)
    {
        REQUIRE(server_agent.add_remote(candidate));
    }
    for (const IceCandidate& candidate : server_events.signalled)
    {
        REQUIRE(client_agent.add_remote(candidate));
    }
    client_agent.end_of_local_candidates();
    client_agent.end_of_remote_candidates();
    server_agent.end_of_local_candidates();
    server_agent.end_of_remote_candidates();
    CHECK(hosts.serve_until([&] { return client_events.last != IceState::Running && server_events.last !=
                                                                                        IceState::Running; },
                            10U));
    REQUIRE(client_agent.state() == IceState::Completed);
    REQUIRE(server_agent.state() == IceState::Completed);
    Endpoint base;
    Endpoint remote;
    REQUIRE(client_agent.selected(base, remote));
    CHECK(remote == server_socket.local_endpoint());
    const crd::isize socket = client_ice.socket_of(base);
    CHECK(socket == 1); // the better candidate's socket, not socket 0
    CHECK(client_agent.consent(base, remote, hosts.clock.monotonic_ns()));

    // QUIC over the selected pair, each host guarded by its ICE host (RFC 7675 section 5.1): the connection opens on
    // the base's socket, and both loops keep demultiplexing.
    hosts.client.guard_paths(client_ice);
    hosts.server.guard_paths(server_ice);
    const u64 stun_before = hosts.server_loop.counters().multiplexed;
    QuicClientConnect request;
    request.server = remote;
    request.socket = static_cast<u32>(socket);
    const QuicHandle handle = hosts.client.connect(request, hosts.clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 9U);
    CHECK(hosts.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    const QuicConnection* const connection = hosts.client.connection(handle);
    REQUIRE(connection != nullptr);
    CHECK(connection->confirmed());
    CHECK(connection->path().socket == 1U);
    CHECK(hosts.server.live() == 1U);
    // Consent's first request comes 4 to 6 s after completion: wait for it while QUIC is idle on the same sockets.
    CHECK(hosts.serve_until([&] { return hosts.server_loop.counters().multiplexed > stun_before; }, 8U));
    CHECK(client_agent.state() == IceState::Completed);
    CHECK(hosts.client_loop.counters().foreign == 0U);
    CHECK(hosts.server_loop.counters().foreign == 0U);
    CHECK(server_ice.counters().unmatched == 0U);
    CHECK(client_ice.counters().unmatched == 0U);
    CHECK(client_ice.counters().send_dropped == 0U);
    CHECK(hosts.client.counters().guarded == 1U);
    CHECK(hosts.server.counters().guarded == 1U);
    CHECK(hosts.client.counters().consent_refused == 0U);
    CHECK(hosts.server.counters().consent_refused == 0U);
    CHECK((server_agent.pacer().claims == 0U) == lite);

    // The server ends its session: its connection's datagrams stop at once, though the client's pings still arrive.
    // QUIC datagrams are counted (STUN answers already on their way may land), after what was in flight settled.
    const auto quic_heard = [](const IoLoop& loop) { return loop.counters().received - loop.counters().multiplexed; };
    QuicConnection* const live = hosts.client.connection(handle);
    REQUIRE(live != nullptr);
    server_ice.remove(0U);
    REQUIRE_FALSE(hosts.serve_until([] { return false; }, 1U));
    const u64 heard = quic_heard(hosts.client_loop);
    const u64 server_heard = quic_heard(hosts.server_loop);
    live->ping();
    hosts.client.wake(handle);
    CHECK(hosts.serve_until([&] { return hosts.server.counters().consent_refused != 0U; }, 5U));
    CHECK(quic_heard(hosts.server_loop) > server_heard);
    CHECK(quic_heard(hosts.client_loop) == heard);
    // The client ends its own: nothing more reaches the server, QUIC or STUN.
    client_ice.remove(0U);
    REQUIRE_FALSE(hosts.serve_until([] { return false; }, 1U));
    const u64 server_after = hosts.server_loop.counters().received;
    live->ping();
    hosts.client.wake(handle);
    CHECK(hosts.serve_until([&] { return hosts.client.counters().consent_refused != 0U; }, 5U));
    REQUIRE_FALSE(hosts.serve_until([] { return false; }, 1U));
    CHECK(hosts.server_loop.counters().received == server_after);
    CHECK(quic_heard(hosts.client_loop) == heard);

    // A greasing QUIC host cannot share its sockets with STUN.
    IoLoopConfig shared;
    shared.multiplexed = 1U;
    QuicClient greasing(hosts.allocator, server_sockets, hosts.client_ingress, hosts.client_routes, hosts.client_reset,
                        hosts.app, real_client_config(hosts.identity));
    REQUIRE(greasing.greases_quic_bit());
    CHECK_FALSE(IoLoop(hosts.allocator, server_sockets, hosts.clock, hosts.client_ingress, greasing, shared,
                       &server_ice)
                    .ready());
}

namespace
{
// Runs a relaying case's TURN server here, in the case's own network namespace.
struct TurnHere
{
    template <class Work> void operator()(const Work& work) const { work(); }
};

// S85's TURN server, relaying from `relay` (its one relayed family) to `peers`, and an echoing server host and a client
// host on one real UDP socket each, guarded by their ICE hosts and relaying through them. One side is relay-only
// through the TURN server, signalling its relayed candidate alone, the other its host candidate. The case gives the
// sockets, the listener, the relayed and peers' addresses and where the TURN server runs: `AtTurn` runs work there, and
// each socket the server opens (a relayed one at each Allocate) opens there. `terms` are the QUIC server's.
template <class AtTurn> struct RelayedWorld
{
    // `stream`: the relaying side's TURN server is over TCP (RFC 8656 section 3.1), its connections on `streams`.
    RelayedWorld(UdpSocket& server_socket, UdpSocket& client_socket, const Endpoint& listener, const IpAddress& relay,
                 const IpPrefix& peers, bool server_relays_in, bool dont_fragment, AtTurn at_turn = {},
                 const ServerTerms& terms = {}, bool stream = false)
        : server_relays(server_relays_in), m_listener(listener), m_peers(peers), m_at_turn(at_turn),
          turn_config(streamed(relaying_server(m_listener, relay, m_peers), m_listener, stream)),
          turn(open_turn(m_at_turn, turn_allocator, clock, turn_config)),
          server_entry(entry_of(*turn, relay.family, dont_fragment, stream)), server_sockets(server_socket),
          client_sockets(client_socket), relaying(relaying_for(server_entry, clock, stream ? &streams : nullptr)),
          server_ice(ice_allocator, server_sockets, server_events, server_relays ? relaying : IceHostConfig{}),
          client_ice(ice_allocator, client_sockets, client_events, server_relays ? IceHostConfig{} : relaying),
          hosts(server_sockets, client_sockets, {}, &server_ice, &client_ice, terms)
    {
        REQUIRE(server_ice.ready());
        REQUIRE(client_ice.ready());
        client_agent = agent(IceRole::Controlling, client_ice);
        server_agent = agent(IceRole::Controlled, server_ice);
        hosts.client.guard_paths(client_ice);
        hosts.server.guard_paths(server_ice);
        hosts.client.relay_paths(client_ice);
        hosts.server.relay_paths(server_ice);
        // The relaying side signals its relayed candidate alone (a relay-only policy), the other its host candidate.
        REQUIRE(client_agent->set_remote_credentials(server_agent->local_ufrag(), server_agent->local_password()));
        REQUIRE(server_agent->set_remote_credentials(client_agent->local_ufrag(), client_agent->local_password()));
        IceGathered server_host;
        server_host.address = server_socket.local_endpoint();
        server_host.base = server_host.address;
        IceGathered client_host;
        client_host.address = client_socket.local_endpoint();
        client_host.base = client_host.address;
        const ConstSpan<IceGathered> none;
        REQUIRE(server_ice.add(IceSession{server_agent.get(), nullptr},
                               server_relays ? none : ConstSpan<IceGathered>(&server_host, 1U)) == 0);
        REQUIRE(client_ice.add(IceSession{client_agent.get(), nullptr},
                               server_relays ? ConstSpan<IceGathered>(&client_host, 1U) : none) == 0);
        REQUIRE(serve_until(
            [&] { return client_events.last != IceState::Running && server_events.last != IceState::Running; }, 10U));
        REQUIRE(client_agent->state() == IceState::Completed);
        REQUIRE(server_agent->state() == IceState::Completed);
    }

    RelayedWorld(const RelayedWorld&) = delete;
    RelayedWorld& operator=(const RelayedWorld&) = delete;

    IceAgent& relaying_agent() { return server_relays ? *server_agent : *client_agent; }
    const IceCandidate& direct_candidate() const
    {
        return (server_relays ? client_events : server_events).signalled[0];
    }
    IceAgent& direct_agent() { return server_relays ? *client_agent : *server_agent; }
    IceHost& relaying_ice() { return server_relays ? server_ice : client_ice; }

    // Serves the TURN server and both hosts until `done` holds or `seconds` pass: whether it held. Between turns, the
    // application's signalling: candidates as they come, and the relaying side's end once it gathered.
    template <class Done> bool serve_until(Done done, u64 seconds)
    {
        const u64 deadline = clock.monotonic_ns() + (seconds * kNanosPerSecond);
        while (!done())
        {
            if (clock.monotonic_ns() >= deadline)
            {
                return false;
            }
            // Session 0's candidates: a later session of the relaying side has no peer here.
            for (; m_client_told < client_events.signalled.size(); ++m_client_told)
            {
                if (client_events.sessions[m_client_told] == 0U)
                {
                    REQUIRE(server_agent->add_remote(client_events.signalled[m_client_told]));
                }
            }
            for (; m_server_told < server_events.signalled.size(); ++m_server_told)
            {
                if (server_events.sessions[m_server_told] == 0U)
                {
                    REQUIRE(client_agent->add_remote(server_events.signalled[m_server_told]));
                }
            }
            if (!m_direct_ended)
            {
                m_direct_ended = true;
                direct_agent().end_of_local_candidates(); // its host candidate, signalled at once
                relaying_agent().end_of_remote_candidates();
            }
            if (!m_ended && (server_relays ? server_events : client_events).gathered != 0U)
            {
                m_ended = true;
                relaying_agent().end_of_local_candidates();
                direct_agent().end_of_remote_candidates();
            }
            m_at_turn([&] { static_cast<void>(turn->poll()); });
            static_cast<void>(hosts.client_loop.poll());
            static_cast<void>(hosts.server_loop.poll());
            static_cast<void>(client_sockets.wait_readable(kMs / 4U));
        }
        return true;
    }

    // The TURN server restarted on its listener's port: a server that holds none of the allocations before it.
    void restart_turn()
    {
        m_listener = turn->listener(0U);
        m_at_turn([&] { turn.reset(); });
        turn = open_turn(m_at_turn, turn_allocator, clock, turn_config);
        REQUIRE(turn->listener(0U) == m_listener);
    }

    // A second session of the relaying side on its allocation, relay-only, whose one remote candidate is `peer`: a
    // permission its TURN client asks for at once. Its index.
    crd::isize add_unpeered(const IceCandidate& peer)
    {
        IceHost& ice = relaying_ice();
        late_agent = agent(relaying_agent().role(), ice);
        REQUIRE(late_agent->set_remote_credentials(direct_agent().local_ufrag(), direct_agent().local_password()));
        const crd::isize index = ice.add(IceSession{late_agent.get(), nullptr}, ConstSpan<IceGathered>());
        REQUIRE(late_agent->add_remote(peer));
        return index;
    }

    bool server_relays; // the server relays (its host has the relay), else the client

private:
    static std::unique_ptr<TurnServerHost> open_turn(AtTurn& at_turn, CountingAllocator& allocator, HostClock& clock,
                                                     const TurnHostConfig& config)
    {
        std::unique_ptr<TurnServerHost> out;
        at_turn([&] { out = std::make_unique<TurnServerHost>(allocator, clock, config); });
        REQUIRE(out->ready());
        return out;
    }

    static IceHostConfig relaying_for(const TurnClientConfig& entry, HostClock& clock, StreamPoller* streams)
    {
        IceHostConfig config;
        config.relay.servers = ConstSpan<TurnClientConfig>(&entry, 1U);
        config.clock = &clock;
        config.streams = streams;
        return config;
    }

    // With `stream`, the server listens on TCP at `listener` too.
    static TurnHostConfig streamed(TurnHostConfig config, const Endpoint& listener, bool stream)
    {
        config.tcp_listeners = stream ? ConstSpan<Endpoint>(&listener, 1U) : ConstSpan<Endpoint>();
        return config;
    }

    // The relaying side's server entry: its UDP listener, or with `stream` its TCP one.
    static TurnClientConfig entry_of(const TurnServerHost& turn, AddressFamily family, bool dont_fragment, bool stream)
    {
        TurnClientConfig entry =
            first_user_entry(stream ? turn.tcp_listener(0U) : turn.listener(0U), family, dont_fragment);
        entry.stream = stream;
        return entry;
    }

    // An agent made once its host names its permits.
    static std::unique_ptr<IceAgent> agent(IceRole role, IceHost& host)
    {
        IceConfig config;
        config.role = role;
        config.permits = host.permits();
        return std::make_unique<IceAgent>(config);
    }

    Endpoint m_listener;
    IpPrefix m_peers;
    AtTurn m_at_turn;
    usize m_client_told = 0U;
    usize m_server_told = 0U;
    bool m_ended = false;
    bool m_direct_ended = false;

public:
    CountingAllocator turn_allocator;
    HostClock clock;
    TurnHostConfig turn_config;
    std::unique_ptr<TurnServerHost> turn;
    TurnClientConfig server_entry;
    SocketSet server_sockets;
    SocketSet client_sockets;
    // The agents before the hosts: a host outlives none of its sessions.
    std::unique_ptr<IceAgent> client_agent;
    std::unique_ptr<IceAgent> server_agent;
    std::unique_ptr<IceAgent> late_agent;
    CountingAllocator ice_allocator;
    SignalledIce server_events;
    SignalledIce client_events;
    CountingAllocator stream_allocator;
    TcpPoller streams{stream_allocator, kIceMaxRelays, nullptr}; // the relaying side's TURN connections, with `stream`
    IceHostConfig relaying;
    IceHost server_ice;
    IceHost client_ice;
    RealHosts hosts;
};
} // namespace

TEST_CASE("QUIC hosts: a relay-only side completes ICE through a TURN server on the loopback, and QUIC runs on the "
          "relayed pair as ChannelData both ways, guarded by its consent, over real UDP sockets",
          "[net][net-reach][quic-client][ice][ice-host][ice-relay][relayed-quic]")
{
    // 0: the client relays alone; 1: the server; 2: the client, its server taking DONT-FRAGMENT where the host can.
    const u32 mode = GENERATE(0U, 1U, 2U);
    const bool server_relays = mode == 1U;
    INFO("mode " << mode);
    // S85's server on the loopback, relaying to loopback peers.
    IceGathered server_host;
    server_host.address = Endpoint{IpAddress::v4_loopback(), 0U};
    server_host.base = server_host.address;
    IceGathered client_host = server_host;
    UdpSocket server_socket;
    UdpSocket client_socket;
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(&client_host, 1U), UdpOptions{}, Span<UdpSocket>(&client_socket, 1U)) ==
            1U);
    RelayedWorld<TurnHere> world(server_socket, client_socket, Endpoint{IpAddress::v4_loopback(), 0U},
                                 IpAddress::v4_loopback(), IpPrefix{IpAddress::v4(127U, 0U, 0U, 0U), 8U}, server_relays,
                                 mode == 2U);
    HostClock& clock = world.clock;
    TurnServerHost& turn = *world.turn;
    RealHosts& hosts = world.hosts;
    IceHost& server_ice = world.server_ice;
    IceHost& client_ice = world.client_ice;
    IceAgent& relaying_agent = world.relaying_agent();
    Endpoint base;
    Endpoint remote;
    REQUIRE(world.client_agent->selected(base, remote));
    const crd::isize socket = client_ice.socket_of(base);
    REQUIRE(socket >= 0);
    // The relaying side's pair is from its relayed socket: never the set's socket under it.
    CHECK(is_relayed_socket(static_cast<u32>(socket)) == !server_relays);
    Endpoint relaying_base;
    Endpoint relaying_remote;
    REQUIRE(relaying_agent.selected(relaying_base, relaying_remote));
    const IceHost& relaying_ice = world.relaying_ice();
    CHECK(relaying_ice.socket_of(relaying_base) == static_cast<crd::isize>(kFirstRelayedSocket));

    QuicClientConnect request;
    request.server = remote;
    request.socket = static_cast<u32>(socket);
    const QuicHandle handle = hosts.client.connect(request, clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 9U);
    CHECK(world.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    QuicConnection* const connection = hosts.client.connection(handle);
    REQUIRE(connection != nullptr);
    CHECK(connection->confirmed());
    CHECK(connection->path().socket == static_cast<u32>(socket));
    if (server_relays)
    {
        // What the relayed server reads whole holds the header too.
        CHECK(connection->peer_parameters().max_udp_payload_size == 1500U - kRelayHeaderBytes);
    }
    else if (mode == 0U || !client_ice.relay()->client(relaying_base)->dont_fragment())
    {
        // ChannelData carries no DF, so its server may fragment it on the peer's leg (RFC 8656 section 13): through a
        // server that did not take DONT-FRAGMENT no probe would prove a size, so the relayed client sends none, and
        // its largest datagram is the queue's slot less the header.
        CHECK(connection->counters().path_probes == 0U);
        CHECK(connection->path_mtu().state() == QuicPmtuState::Disabled);
        CHECK(connection->path_mtu().ceiling() <= kQuicDefaultMaxDatagram - kRelayHeaderBytes);
        CHECK(client_ice.counters().relayed_probes == 0U);
    }
    else
    {
        // Through a server that took it, each probe is a Send indication carrying DONT-FRAGMENT (decision S92.2), at
        // most what the host's queue slot holds beside it (above the slot less ChannelData's header here); the
        // server's 1500-byte slot cuts every indication above it, so the search ends where an IPv4 peer's indication
        // (40 bytes of STUN and DATA's padding) still fits.
        CHECK(world.serve_until([&] { return connection->path_mtu().state() == QuicPmtuState::SearchComplete; }, 20U));
        CHECK(connection->counters().path_probes != 0U);
        CHECK(client_ice.counters().relayed_probes == connection->counters().path_probes);
        CHECK(kIceHostSlotBytes - kTurnSendIndicationBytes > kQuicDefaultMaxDatagram - kRelayHeaderBytes);
        CHECK(connection->path_mtu().ceiling() == kQuicDefaultMaxDatagram - kRelayHeaderBytes);
        const u32 found = connection->path_mtu().size();
        CHECK(found > kQuicPmtuFloor);
        CHECK(found + 40U + ((4U - (found % 4U)) % 4U) <= 1500U);
        CHECK(turn.counters().truncated != 0U);
    }
    // QuicClient and QuicServer give their counters by value: a field of the server's or the client's, read afresh.
    const auto counted = [&](bool server, u64 QuicHostCounters::* field)
    {
        return server ? hosts.server.counters().*field : hosts.client.counters().*field;
    };
    const auto relaying_quic = [&](u64 QuicHostCounters::* field)
    {
        return counted(server_relays, field);
    };
    const auto direct_quic = [&](u64 QuicHostCounters::* field)
    {
        return counted(!server_relays, field);
    };
    // The relaying side's datagrams: Send indications until its channel was bound, then ChannelData written in place
    // (a fast host's echo may end before the bind, which the floor paces: decision S92.5; the ping below is
    // ChannelData); its peer's came back through the relay to the connection.
    const IceHostCounters& relayed = relaying_ice.counters();
    CHECK(relayed.relayed_wrapped + relayed.relayed_indicated != 0U);
    CHECK(relayed.relayed_dropped == 0U);
    CHECK(relayed.relayed_quic != 0U);
    CHECK(relayed.relayed_unrouted == 0U);
    CHECK(relaying_quic(&QuicHostCounters::relayed) == relayed.relayed_wrapped);
    CHECK(relaying_quic(&QuicHostCounters::relay_dropped) == 0U);
    CHECK(direct_quic(&QuicHostCounters::relayed) == 0U);
    // Both connections guarded by their pair's consent: the relayed pair's on the relaying side.
    CHECK(relaying_quic(&QuicHostCounters::guarded) == 1U);
    CHECK(direct_quic(&QuicHostCounters::guarded) == 1U);
    CHECK(relaying_quic(&QuicHostCounters::consent_refused) == 0U);
    CHECK(direct_quic(&QuicHostCounters::consent_refused) == 0U);
    CHECK(hosts.client_loop.counters().foreign == 0U);
    CHECK(hosts.server_loop.counters().foreign == 0U);
    // Only the relaying side may cut a Data indication its slot cannot hold (S92 decision 5).
    CHECK((server_relays ? hosts.client_loop : hosts.server_loop).counters().stun_cut == 0U);
    CHECK((server_relays ? hosts.server_loop : hosts.client_loop).counters().relayed == relayed.relayed_quic);
    // A ping and its acknowledgement: the relaying side's datagram is ChannelData once its channel is bound.
    // A second later its channel is bound (completion's ChannelBind waits one floor, then a server round trip).
    REQUIRE_FALSE(world.serve_until([] { return false; }, 1U));
    const u64 indicated = relayed.relayed_indicated;
    u64 wrapped = relayed.relayed_wrapped;
    connection->ping();
    hosts.client.wake(handle);
    CHECK(world.serve_until([&] { return relayed.relayed_wrapped > wrapped; }, 2U));
    CHECK(relayed.relayed_indicated == indicated);

    // The relaying side ends its session: its relayed pair's consent goes at once and its allocation is deleted, so
    // nothing more of its connection leaves through the relay (a relaying client's ping is refused at once).
    (server_relays ? server_ice : client_ice).remove(0U);
    wrapped = relayed.relayed_wrapped;
    connection->ping();
    hosts.client.wake(handle);
    if (!server_relays)
    {
        CHECK(world.serve_until([&] { return relaying_quic(&QuicHostCounters::consent_refused) != 0U; }, 2U));
    }
    CHECK(world.serve_until([&] { return relaying_ice.channel_sockets() == 0U; }, 2U));
    REQUIRE_FALSE(world.serve_until([] { return false; }, 1U));
    CHECK(relayed.relayed_wrapped == wrapped);
    CHECK(relayed.relayed_indicated == indicated);
}

TEST_CASE("QUIC hosts: a relay-only side completes ICE through a TURN server over TCP on the loopback, and QUIC runs "
          "on the relayed pair as ChannelData through the connection both ways, never its datagram socket, over real "
          "sockets",
          "[net][net-reach][quic-client][ice][ice-host][ice-relay][relayed-quic][turn-stream]")
{
    // 0: the client relays; 1: the server.
    const bool server_relays = GENERATE(false, true);
    INFO("server relays " << server_relays);
    IceGathered server_host;
    server_host.address = Endpoint{IpAddress::v4_loopback(), 0U};
    server_host.base = server_host.address;
    IceGathered client_host = server_host;
    UdpSocket server_socket;
    UdpSocket client_socket;
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(&client_host, 1U), UdpOptions{}, Span<UdpSocket>(&client_socket, 1U)) ==
            1U);
    RelayedWorld<TurnHere> world(server_socket, client_socket, Endpoint{IpAddress::v4_loopback(), 0U},
                                 IpAddress::v4_loopback(), IpPrefix{IpAddress::v4(127U, 0U, 0U, 0U), 8U}, server_relays,
                                 false, TurnHere{}, ServerTerms{}, true);
    HostClock& clock = world.clock;
    RealHosts& hosts = world.hosts;
    IceHost& relaying_ice = world.relaying_ice();
    Endpoint base;
    Endpoint remote;
    REQUIRE(world.client_agent->selected(base, remote));
    const crd::isize socket = world.client_ice.socket_of(base);
    REQUIRE(socket >= 0);
    CHECK(is_relayed_socket(static_cast<u32>(socket)) == !server_relays);
    Endpoint relaying_base;
    Endpoint relaying_remote;
    REQUIRE(world.relaying_agent().selected(relaying_base, relaying_remote));
    const crd::isize relayed_socket = relaying_ice.socket_of(relaying_base);
    REQUIRE(relayed_socket == static_cast<crd::isize>(kFirstRelayedSocket));
    RelayRoute route;
    REQUIRE(relaying_ice.relayed_route(static_cast<u32>(relayed_socket), route));
    CHECK(route.stream);

    QuicClientConnect request;
    request.server = remote;
    request.socket = static_cast<u32>(socket);
    const QuicHandle handle = hosts.client.connect(request, clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 9U);
    CHECK(world.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    QuicConnection* const connection = hosts.client.connection(handle);
    REQUIRE(connection != nullptr);
    CHECK(connection->confirmed());
    // A ping once the channel is bound: ChannelData through the connection.
    REQUIRE_FALSE(world.serve_until([] { return false; }, 1U));
    const IceHostCounters& relayed = relaying_ice.counters();
    const u64 streamed = relayed.relayed_streamed;
    connection->ping();
    hosts.client.wake(handle);
    CHECK(world.serve_until([&] { return relayed.relayed_streamed > streamed; }, 2U));

    // One connection carried the allocation; every relayed datagram went through it, as ChannelData or a Send
    // indication, and every one the peer sent came back through it, none through the datagram socket.
    CHECK(relayed.streams_opened == 1U);
    CHECK(relayed.streams_ended == 0U);
    CHECK(relayed.stream_dropped == 0U);
    CHECK(relayed.relayed_streamed != 0U);
    CHECK(relayed.relayed_wrapped == 0U);
    CHECK(relayed.relayed_dropped == 0U);
    CHECK(relayed.relayed_quic != 0U);
    CHECK(relayed.relayed_unrouted == 0U);
    CHECK(relaying_ice.channel_sockets() == 0U);
    IoLoop& relaying_loop = server_relays ? hosts.server_loop : hosts.client_loop;
    CHECK(relaying_loop.counters().streamed == relayed.relayed_quic);
    CHECK(relaying_loop.counters().relayed == relayed.relayed_quic);
    CHECK(relaying_loop.counters().channel_data == 0U);
    CHECK(relaying_loop.counters().foreign == 0U);
    const auto relaying_quic = [&](u64 QuicHostCounters::* field)
    {
        return server_relays ? hosts.server.counters().*field : hosts.client.counters().*field;
    };
    CHECK(relaying_quic(&QuicHostCounters::relayed) == 0U); // nothing queued on the datagram socket
    CHECK(relaying_quic(&QuicHostCounters::relay_dropped) == 0U);
    CHECK(relaying_quic(&QuicHostCounters::guarded) == 1U);
    CHECK(relaying_quic(&QuicHostCounters::consent_refused) == 0U);

    // The relaying loop sleeps in its wait on the stream set's handle (its datagram socket hears nothing): what its
    // server writes on the connection ends the wait at once, far inside the loop's 100 ms, and an idle connection
    // wakes it no more than its timers do.
    IoLoop& direct_loop = server_relays ? hosts.client_loop : hosts.server_loop;
    const u64 quic_streamed = relaying_loop.counters().streamed;
    connection->ping();
    hosts.client.wake(handle);
    static_cast<void>(hosts.client_loop.poll()); // the ping leaves, either way
    for (u32 turn = 0U; turn < 150U; ++turn)    // the peer's answer reaches the connection, the relaying loop unturned
    {
        static_cast<void>(world.turn->poll());
        static_cast<void>(direct_loop.poll());
        direct_loop.wait(clock.monotonic_ns() + kMs);
    }
    const u64 slept = clock.monotonic_ns();
    relaying_loop.wait(slept + (2U * kNanosPerSecond));
    CHECK(clock.monotonic_ns() - slept < 50U * kMs);
    static_cast<void>(relaying_loop.poll());
    CHECK(relaying_loop.counters().streamed > quic_streamed);
    const u64 polls = relaying_loop.counters().polls;
    const u64 idle_end = clock.monotonic_ns() + kNanosPerSecond;
    while (clock.monotonic_ns() < idle_end)
    {
        relaying_loop.wait(relaying_loop.poll());
    }
    CHECK(relaying_loop.counters().polls - polls < 400U);

    // The relaying side ends its session: the allocation is deleted through the connection, which then ends, and the
    // host stops looking at its stream set.
    relaying_ice.remove(0U);
    CHECK(world.serve_until(
        [&]
        {
            crd::u64 handles[kMaxWaitAlso] = {};
            return relaying_ice.wait_handles(Span<crd::u64>(handles)) == 0U;
        },
        2U));
    CHECK(relayed.streams_ended == 0U);
}

TEST_CASE("QUIC hosts: a live relayed connection whose TURN server restarted loses its allocation at the 437 a second "
          "session's permission meets, its relayed socket's route and consent at once, and its session fails on the "
          "lost base, over real UDP sockets",
          "[net][net-reach][quic-client][ice][ice-host][ice-relay][relayed-quic]")
{
    const bool server_relays = GENERATE(false, true);
    INFO("the server relays: " << server_relays);
    IceGathered server_host;
    server_host.address = Endpoint{IpAddress::v4_loopback(), 0U};
    server_host.base = server_host.address;
    IceGathered client_host = server_host;
    UdpSocket server_socket;
    UdpSocket client_socket;
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(&client_host, 1U), UdpOptions{}, Span<UdpSocket>(&client_socket, 1U)) ==
            1U);
    RelayedWorld<TurnHere> world(server_socket, client_socket, Endpoint{IpAddress::v4_loopback(), 0U},
                                 IpAddress::v4_loopback(), IpPrefix{IpAddress::v4(127U, 0U, 0U, 0U), 8U}, server_relays,
                                 false);
    RealHosts& hosts = world.hosts;
    IceHost& relaying_ice = world.relaying_ice();
    IceAgent& relaying_agent = world.relaying_agent();
    Endpoint base;
    Endpoint remote;
    REQUIRE(world.client_agent->selected(base, remote));
    Endpoint relaying_base;
    Endpoint relaying_remote;
    REQUIRE(relaying_agent.selected(relaying_base, relaying_remote));
    REQUIRE(relaying_ice.socket_of(relaying_base) == static_cast<crd::isize>(kFirstRelayedSocket));
    const TurnClient* const turn_client = relaying_ice.relay()->client(relaying_base);
    REQUIRE(turn_client != nullptr);

    QuicClientConnect request;
    request.server = remote;
    request.socket = static_cast<u32>(world.client_ice.socket_of(base));
    const QuicHandle handle = hosts.client.connect(request, world.clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 9U);
    REQUIRE(world.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    QuicConnection* const connection = hosts.client.connection(handle);
    REQUIRE(connection != nullptr);
    // A second later the relaying side's channel is bound, and a ping crosses as ChannelData.
    REQUIRE_FALSE(world.serve_until([] { return false; }, 1U));
    const IceHostCounters& relayed = relaying_ice.counters();
    u64 wrapped = relayed.relayed_wrapped;
    connection->ping();
    hosts.client.wake(handle);
    REQUIRE(world.serve_until([&] { return relayed.relayed_wrapped > wrapped; }, 2U));
    const auto relaying_quic = [&](u64 QuicHostCounters::* field)
    {
        return server_relays ? hosts.server.counters().*field : hosts.client.counters().*field;
    };

    // The TURN server restarts on its port. Nothing tells the client: a relaying client's ChannelData reaches the new
    // server, which holds no allocation for it, and the session stands with its relayed socket.
    world.restart_turn();
    const TurnServer& restarted = world.turn->server();
    if (!server_relays)
    {
        wrapped = relayed.relayed_wrapped;
        connection->ping();
        hosts.client.wake(handle);
        CHECK(world.serve_until([&] { return restarted.counters().no_allocation != 0U; }, 2U));
        CHECK(relayed.relayed_wrapped > wrapped);
    }
    CHECK(relaying_agent.state() == IceState::Completed);
    CHECK(turn_client->state() == TurnClientState::Allocated);
    CHECK(relaying_ice.socket_of(relaying_base) == static_cast<crd::isize>(kFirstRelayedSocket));

    // A second session on the allocation asks a permission for a new peer: the new server answers 437 (RFC 8656
    // section 8.3), the allocation ends, and with it the relayed socket's route, channel and consent, at once.
    IceCandidate stranger = world.direct_candidate();
    stranger.address.address = IpAddress::v4(127U, 0U, 0U, 2U);
    REQUIRE(world.add_unpeered(stranger) == 1);
    bool stood = true;
    REQUIRE(world.serve_until(
        [&]
        {
            const bool ended = turn_client->state() != TurnClientState::Allocated;
            stood = stood && (ended || relaying_agent.state() == IceState::Completed);
            return ended;
        },
        5U));
    CHECK(stood);
    CHECK(turn_client->end() == TurnEnd::Lost);
    CHECK(turn_client->state() == TurnClientState::Idle);
    CHECK(restarted.counters().refused != 0U);
    CHECK(restarted.counters().allocated == 0U);
    CHECK(restarted.allocations() == 0U);
    CHECK(relaying_ice.socket_of(relaying_base) == -1);
    CHECK(relaying_ice.channel_sockets() == 0U);
    RelayRoute route;
    CHECK_FALSE(relaying_ice.relayed_route(kFirstRelayedSocket, route));
    u32 granted = 0U;
    CHECK_FALSE(relaying_ice.granted(kFirstRelayedSocket, relaying_remote, world.clock.monotonic_ns(), granted));

    // The session fails at its next turn on the lost base; the relaying side's connection sends nothing more through
    // the relay (a relaying client's ping is refused at once), and nothing reaches either loop from the old relay.
    REQUIRE(world.serve_until([&] { return relaying_agent.state() == IceState::Failed; }, 2U));
    CHECK(relaying_agent.failure() == IceFailure::BaseLost);
    CHECK(world.late_agent->state() != IceState::Completed);
    wrapped = relayed.relayed_wrapped;
    const u64 indicated = relayed.relayed_indicated;
    const u64 relayed_quic = relayed.relayed_quic;
    const u64 refused = relaying_quic(&QuicHostCounters::consent_refused);
    connection->ping();
    hosts.client.wake(handle);
    if (!server_relays)
    {
        CHECK(world.serve_until([&] { return relaying_quic(&QuicHostCounters::consent_refused) > refused; }, 2U));
    }
    REQUIRE_FALSE(world.serve_until([] { return false; }, 1U));
    CHECK(relayed.relayed_wrapped == wrapped);
    CHECK(relayed.relayed_indicated == indicated);
    CHECK(relayed.relayed_quic == relayed_quic);
    CHECK(restarted.counters().to_peer == 0U);
    CHECK(restarted.counters().to_client == 0U);
    CHECK(hosts.client_loop.counters().foreign == 0U);
    CHECK(hosts.server_loop.counters().foreign == 0U);
}

TEST_CASE("QUIC hosts: a relay-only server's answers to Initials go back through its TURN server over real UDP "
          "sockets: a Retry the client follows, and a full host's CONNECTION_REFUSED, which ends the client's next "
          "connection",
          "[net][net-reach][quic-client][ice][ice-host][ice-relay][relayed-quic]")
{
    // S85's server on the loopback; the QUIC server relays alone, proves every address by a Retry and serves one
    // connection at most.
    IceGathered server_host;
    server_host.address = Endpoint{IpAddress::v4_loopback(), 0U};
    server_host.base = server_host.address;
    IceGathered client_host = server_host;
    UdpSocket server_socket;
    UdpSocket client_socket;
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(&client_host, 1U), UdpOptions{}, Span<UdpSocket>(&client_socket, 1U)) ==
            1U);
    ServerTerms terms;
    terms.rules.always_retry = true;
    terms.connections = 1U;
    RelayedWorld<TurnHere> world(server_socket, client_socket, Endpoint{IpAddress::v4_loopback(), 0U},
                                 IpAddress::v4_loopback(), IpPrefix{IpAddress::v4(127U, 0U, 0U, 0U), 8U}, true, false,
                                 TurnHere{}, terms);
    RealHosts& hosts = world.hosts;
    Endpoint base;
    Endpoint remote;
    REQUIRE(world.client_agent->selected(base, remote));
    const crd::isize socket = world.client_ice.socket_of(base);
    REQUIRE(socket == 0);
    const auto connect = [&](u64 seed)
    {
        QuicClientConnect request;
        request.server = remote; // the server's relayed address
        request.socket = 0U;
        const QuicHandle handle = hosts.client.connect(request, world.clock.monotonic_ns());
        REQUIRE(handle.valid());
        hosts.app.begin(handle, seed);
        return handle;
    };

    // The first Initial is answered by a Retry from the server's relayed socket; the client's next Initial carries its
    // token, which proves the address the relay gave the server, and the connection is served there.
    const QuicHandle first = connect(9U);
    CHECK(world.serve_until([&] { return hosts.app.echoed(first); }, 10U));
    const QuicConnection* const served = hosts.client.connection(first);
    REQUIRE(served != nullptr);
    CHECK(served->retried());
    // A Retry answers each datagram of the client's first flight (a hybrid key share's ClientHello fills two), and
    // the client follows the first.
    const u64 flight = hosts.ingress.counters().retries;
    CHECK(flight >= 1U);
    CHECK(hosts.ingress.counters().admitted_validated == 1U);

    // The server's one connection is live: the next client's Initial, proven by its own Retry, is refused, and the
    // CONNECTION_REFUSED close crosses the relay to end it.
    const IceHostCounters& relayed = world.server_ice.counters();
    const u64 relayed_before = relayed.relayed_wrapped + relayed.relayed_indicated;
    const QuicHandle second = connect(10U);
    CHECK(world.serve_until([&] { return hosts.app.state(second).closed; }, 10U));
    const QuicCloseInfo& close = hosts.app.state(second).close;
    CHECK_FALSE(close.local);
    CHECK_FALSE(close.application);
    CHECK(close.error_code == static_cast<u64>(QuicTransportError::ConnectionRefused));
    CHECK(hosts.ingress.counters().retries == 2U * flight);
    CHECK(hosts.ingress.counters().refusals == flight);
    CHECK(hosts.server.counters().refused == flight);

    // Every answer left through the relay (its Retries and its refusals at least) and reached the client from the
    // server's relayed address: nothing from the set's socket under it, nothing dropped.
    CHECK(relayed.relayed_wrapped + relayed.relayed_indicated - relayed_before >= 2U * flight);
    CHECK(relayed.relayed_dropped == 0U);
    CHECK(relayed.relayed_unrouted == 0U);
    CHECK(hosts.server.counters().relay_dropped == 0U);
    CHECK(hosts.server_loop.counters().answers_dropped == 0U);
    CHECK(hosts.client_loop.counters().foreign == 0U);
    CHECK(hosts.client.counters().consent_refused == 0U);
    CHECK(hosts.server.counters().consent_refused == 0U);
    CHECK_FALSE(hosts.app.state(first).closed);
}

namespace
{
// A client's first datagram refused for want of consent (QuicHostCounters::consent_refused leaving 0), as a case
// records it between turns, so a failing check names where it came: the step under way, the ICE generation, and the
// connection's active path's socket and its fallback path then (kQuicNoPath for none).
struct FirstRefusal
{
    const char* step = nullptr;
    usize generation = 0U;
    u32 active = 0U;
    usize fallback = kQuicNoPath;
};

std::ostream& operator<<(std::ostream& out, const FirstRefusal& refusal)
{
    if (refusal.step == nullptr)
    {
        return out << "no client refusal";
    }
    return out << "the client's first refusal in step '" << refusal.step << "' of generation " << refusal.generation
               << ", the active path on socket " << refusal.active << ", fallback path " << refusal.fallback;
}
} // namespace

TEST_CASE("QUIC hosts: ICE restarts move a guarded connection from a direct pair to a relayed one and back over real "
          "UDP sockets through a TURN server, each path taking its socket's sizes and searching where it may",
          "[net][net-reach][quic-client][ice][ice-host][ice-relay][relayed-quic][client-migration]")
{
    // S85's server on the loopback, relaying to loopback peers; the client relays, the server is direct. The client's
    // Allocate asks for DONT-FRAGMENT or not: through a server that took it the relayed path searches once moved to.
    const bool dont_fragment = GENERATE(false, true);
    INFO("the client asks its TURN server for DONT-FRAGMENT: " << dont_fragment);
    CountingAllocator turn_allocator;
    HostClock clock;
    const Endpoint any_port{IpAddress::v4_loopback(), 0U};
    const IpPrefix loopback{IpAddress::v4(127U, 0U, 0U, 0U), 8U};
    const TurnHostConfig turn_config = relaying_server(any_port, IpAddress::v4_loopback(), loopback);
    TurnServerHost turn(turn_allocator, clock, turn_config);
    REQUIRE(turn.ready());
    const TurnClientConfig server_entry = first_user_entry(turn.listener(0U), AddressFamily::V4, dont_fragment);

    IceGathered server_host;
    server_host.address = any_port;
    server_host.base = any_port;
    IceGathered client_host = server_host;
    UdpSocket server_socket;
    UdpSocket client_socket;
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(&client_host, 1U), UdpOptions{}, Span<UdpSocket>(&client_socket, 1U)) ==
            1U);
    const SocketSet server_sockets(server_socket);
    const SocketSet client_sockets(client_socket);
    // Three generations' agents before the hosts (a host outlives its sessions), made once the client names its
    // permits.
    std::unique_ptr<IceAgent> client_agents[3];
    std::unique_ptr<IceAgent> server_agents[3];
    CountingAllocator ice_allocator;
    SignalledIce server_events;
    SignalledIce client_events;
    IceHostConfig relaying;
    relaying.relay.servers = ConstSpan<TurnClientConfig>(&server_entry, 1U);
    relaying.clock = &clock;
    IceHost server_ice(ice_allocator, server_sockets, server_events, IceHostConfig{});
    IceHost client_ice(ice_allocator, client_sockets, client_events, relaying);
    REQUIRE(server_ice.ready());
    REQUIRE(client_ice.ready());
    for (usize generation = 0U; generation < 3U; ++generation)
    {
        IceConfig controlling;
        controlling.permits = client_ice.permits();
        IceConfig controlled;
        controlled.role = IceRole::Controlled;
        controlled.permits = server_ice.permits();
        client_agents[generation] = std::make_unique<IceAgent>(controlling);
        server_agents[generation] = std::make_unique<IceAgent>(controlled);
    }
    RealHosts hosts(server_sockets, client_sockets, {}, &server_ice, &client_ice);
    hosts.client.guard_paths(client_ice);
    hosts.server.guard_paths(server_ice);
    hosts.client.relay_paths(client_ice);
    hosts.server.relay_paths(server_ice);

    // The generation under way: its candidates signalled as they come, the server's end at once, the client's once
    // it gathered (its relayed candidate comes from the TURN server).
    usize current = 0U;
    usize client_told = 0U;
    usize server_told = 0U;
    usize gathered_before = 0U;
    bool server_ended = false;
    bool client_ended = false;
    // The relay leg held: the TURN server forwards nothing while it is set, so whatever crosses it lands later.
    bool relay_held = false;
    // The step under way and the connection, for the client's first refusal.
    const char* step = "connect";
    const QuicConnection* watched = nullptr;
    FirstRefusal refusal;
    const auto serve_until = [&](auto done, u64 seconds)
    {
        IceAgent& client_agent = *client_agents[current];
        IceAgent& server_agent = *server_agents[current];
        const u64 deadline = clock.monotonic_ns() + (seconds * kNanosPerSecond);
        while (!done())
        {
            if (clock.monotonic_ns() >= deadline)
            {
                return false;
            }
            for (; client_told < client_events.signalled.size(); ++client_told)
            {
                REQUIRE(server_agent.add_remote(client_events.signalled[client_told]));
            }
            for (; server_told < server_events.signalled.size(); ++server_told)
            {
                REQUIRE(client_agent.add_remote(server_events.signalled[server_told]));
            }
            if (!server_ended)
            {
                server_ended = true;
                server_agent.end_of_local_candidates();
                client_agent.end_of_remote_candidates();
            }
            if (!client_ended && client_events.gathered > gathered_before)
            {
                client_ended = true;
                client_agent.end_of_local_candidates();
                server_agent.end_of_remote_candidates();
            }
            if (!relay_held)
            {
                static_cast<void>(turn.poll());
            }
            static_cast<void>(hosts.client_loop.poll());
            static_cast<void>(hosts.server_loop.poll());
            if (refusal.step == nullptr && hosts.client.counters().consent_refused != 0U)
            {
                refusal = FirstRefusal{step, current, watched != nullptr ? watched->path().socket : 0U,
                                       watched != nullptr ? watched->paths().fallback() : kQuicNoPath};
            }
            static_cast<void>(client_sockets.wait_readable(kMs / 4U));
        }
        return true;
    };
    // A generation: the client offering its host candidate or none (relay-only), the server its own; generation 0
    // added, the next ones restarting the last (RFC 8445 section 9).
    const ConstSpan<IceGathered> none;
    u32 client_sessions[3] = {};
    u32 server_sessions[3] = {};
    const auto begin_generation = [&](usize generation, bool client_direct)
    {
        IceAgent& client_agent = *client_agents[generation];
        IceAgent& server_agent = *server_agents[generation];
        REQUIRE(client_agent.set_remote_credentials(server_agent.local_ufrag(), server_agent.local_password()));
        REQUIRE(server_agent.set_remote_credentials(client_agent.local_ufrag(), client_agent.local_password()));
        client_events.signalled.clear();
        server_events.signalled.clear();
        current = generation;
        client_told = 0U;
        server_told = 0U;
        gathered_before = client_events.gathered;
        server_ended = false;
        client_ended = false;
        const ConstSpan<IceGathered> client_offer = client_direct ? ConstSpan<IceGathered>(&client_host, 1U) : none;
        const IceSession client_session{&client_agent, nullptr};
        const IceSession server_session{&server_agent, nullptr};
        const crd::isize client_index =
            (generation == 0U) ? client_ice.add(client_session, client_offer)
                               : client_ice.restart(client_sessions[generation - 1U], client_session, client_offer);
        const crd::isize server_index = (generation == 0U)
                                            ? server_ice.add(server_session, ConstSpan<IceGathered>(&server_host, 1U))
                                            : server_ice.restart(server_sessions[generation - 1U], server_session,
                                                                 ConstSpan<IceGathered>(&server_host, 1U));
        REQUIRE(client_index >= 0);
        REQUIRE(server_index >= 0);
        client_sessions[generation] = static_cast<u32>(client_index);
        server_sessions[generation] = static_cast<u32>(server_index);
    };
    const auto completed = [&](usize generation)
    {
        return client_agents[generation]->state() == IceState::Completed &&
               server_agents[generation]->state() == IceState::Completed;
    };
    const Endpoint server_address = server_socket.local_endpoint();
    // The selected pair's socket and base on the client, its remote the server's one address throughout (S83
    // decision 6).
    struct Selected
    {
        u32 socket = 0U;
        Endpoint base;
    };
    const auto selected_socket = [&](usize generation)
    {
        Endpoint base;
        Endpoint remote;
        REQUIRE(client_agents[generation]->selected(base, remote));
        CHECK(remote == server_address);
        const crd::isize socket = client_ice.socket_of(base);
        REQUIRE(socket >= 0);
        return Selected{static_cast<u32>(socket), base};
    };

    begin_generation(0U, true);
    REQUIRE(serve_until([&] { return completed(0U); }, 10U));
    REQUIRE(selected_socket(0U).socket == 0U);
    QuicClientConnect request;
    request.server = server_address;
    const QuicHandle handle = hosts.client.connect(request, clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 9U);
    REQUIRE(serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    QuicConnection* const live = hosts.client.connection(handle);
    REQUIRE(live != nullptr);
    watched = live;
    const QuicPmtuState direct_state = live->path_mtu().state();
    const u32 direct_ceiling = live->path_mtu().ceiling();
    CHECK(direct_ceiling > kQuicDefaultMaxDatagram - kRelayHeaderBytes);
    // The direct path's search settles first, so every probe after the move is the relayed path's.
    if (direct_state != QuicPmtuState::Disabled)
    {
        REQUIRE(serve_until([&] { return live->path_mtu().state() == QuicPmtuState::SearchComplete; }, 20U));
    }
    const auto answered = [&]
    {
        const u64 before = live->counters().datagrams_received;
        live->ping();
        hosts.client.wake(handle);
        return serve_until([&] { return live->counters().datagrams_received > before; }, 2U);
    };
    // A generation's move (S83 decision 6): the client migrates to its selected socket and retires the last generation
    // once its QUIC forgot the path it left, a validation timeout after the server followed: until then the server's
    // check of that path (RFC 9000 section 9.3.3) is answered there (section 8.2.2), with the generation's consent;
    // from the relayed pair that check reaches the client a TURN hop after the direct path's validation. The server
    // retires its own once that check ended. `hold_relay` holds the relay leg from the generation's start to the new
    // path's validation, so the check crossing it lands after that; `at_validation` retires the instant the path
    // validated (the rule before a97505578), when that answer is refused and the check fails.
    const auto move_to = [&](usize generation, bool client_direct, bool hold_relay, bool at_validation)
    {
        const QuicConnection* const first_served = hosts.server.connection(hosts.echo.last);
        REQUIRE(first_served != nullptr);
        const u64 failed = first_served->counters().path_failures;
        relay_held = hold_relay;
        step = "ICE";
        begin_generation(generation, client_direct);
        REQUIRE(serve_until([&] { return completed(generation); }, 10U));
        const auto [socket, base] = selected_socket(generation);
        CHECK(is_relayed_socket(socket) == !client_direct);
        REQUIRE(hosts.client.migrate(handle, socket, clock.monotonic_ns()) == QuicMigration::Started);
        step = "validation of the new path";
        REQUIRE(serve_until(
            [&]
            {
                const QuicPaths& paths = live->paths();
                return paths.path(paths.active()).socket == socket && paths.validated(paths.active());
            },
            5U));
        if (at_validation)
        {
            client_ice.remove(client_sessions[generation - 1U]);
        }
        relay_held = false;
        step = "ping on the new path";
        CHECK(answered());
        QuicConnection* const served = hosts.server.connection(hosts.echo.last);
        REQUIRE(served != nullptr);
        step = "the server's follow";
        REQUIRE(serve_until([&] { return served->path().peer == base; }, 5U));
        const auto checking_left = [&]
        {
            const QuicPaths& paths = served->paths();
            bool checking = false;
            for (usize index = 0U; index < kQuicMaxPaths; ++index)
            {
                checking =
                    checking || (paths.used(index) && !(paths.path(index).peer == base) && paths.validating(index));
            }
            return checking;
        };
        step = "the server's check of the path left";
        CHECK(serve_until([&] { return !checking_left(); }, 5U));
        CHECK((served->counters().path_failures == failed) == !at_validation);
        server_ice.remove(server_sessions[generation - 1U]);
        if (!at_validation)
        {
            step = "the client forgetting the path left";
            CHECK(serve_until([&] { return live->paths().fallback() == kQuicNoPath; }, 10U));
            client_ice.remove(client_sessions[generation - 1U]);
        }
        CHECK(hosts.server.counters().consent_refused == 0U);
        step = "pings";
    };

    // To the relayed pair: 4 bytes under the slot, at the base both legs carry. Through a server that did not take
    // DONT-FRAGMENT never probed; through one that did, searched by probes the relay sends as Send indications carrying
    // it (decision S92.2), up to where the server's 1500-byte slot still holds an IPv4 peer's indication, as on a
    // connection that began there.
    const u64 probes_direct = live->counters().path_probes;
    const u64 relayed_probes = client_ice.counters().relayed_probes;
    move_to(1U, false, false, false);
    {
        INFO(refusal);
        CHECK(hosts.client.counters().consent_refused == 0U);
    }
    CHECK(live->path().socket == kFirstRelayedSocket);
    CHECK(live->path_mtu().ceiling() <= kQuicDefaultMaxDatagram - kRelayHeaderBytes);
    const TurnClient* const allocation = client_ice.relay()->client(selected_socket(1U).base);
    REQUIRE(allocation != nullptr);
    // The server takes DONT-FRAGMENT where its host can set DF, and the client searches where its own sockets can.
    CHECK((dont_fragment || !allocation->dont_fragment()));
    if (allocation->dont_fragment() && direct_state != QuicPmtuState::Disabled)
    {
        CHECK(serve_until([&] { return live->path_mtu().state() == QuicPmtuState::SearchComplete; }, 20U));
        CHECK(live->path_mtu().ceiling() == kQuicDefaultMaxDatagram - kRelayHeaderBytes);
        const u32 found = live->path_mtu().size();
        CHECK(found > kQuicPmtuFloor);
        CHECK(found + 40U + ((4U - (found % 4U)) % 4U) <= 1500U);
        CHECK(live->counters().path_probes > probes_direct);
        CHECK(client_ice.counters().relayed_probes - relayed_probes == live->counters().path_probes - probes_direct);
        CHECK(turn.counters().truncated != 0U);
    }
    else
    {
        CHECK(live->path_mtu().state() == QuicPmtuState::Disabled);
        CHECK(client_ice.counters().relayed_probes == relayed_probes);
    }
    const u64 probes = live->counters().path_probes;
    // What left through the relay: ChannelData, or Send indications until the generation's channel is bound.
    const auto through_relay = [&]
    {
        return client_ice.counters().relayed_wrapped + client_ice.counters().relayed_indicated;
    };
    const u64 relayed = through_relay();
    for (usize ping = 0U; ping < 3U; ++ping)
    {
        CHECK(answered());
    }
    CHECK(live->counters().path_probes == probes);
    CHECK(through_relay() > relayed);
    CHECK(client_ice.counters().relayed_quic != 0U);

    // Back to the direct pair, the relay leg held past the direct path's validation (S83 decision 6's regression
    // case): retired at validation, the client's answer to the server's check of the relayed path it left is refused.
    if (!dont_fragment)
    {
        SECTION("retired at validation, the answer to the check of the relayed path left is refused")
        {
            move_to(2U, true, true, true);
            INFO(refusal);
            CHECK(hosts.client.counters().consent_refused != 0U);
            CHECK(refusal.step != nullptr);
            return;
        }
    }
    // Kept a validation timeout, that answer leaves; then the direct pair's sizes and its search as before.
    move_to(2U, true, true, false);
    {
        INFO(refusal);
        CHECK(hosts.client.counters().consent_refused == 0U);
    }
    CHECK(live->path().socket == 0U);
    CHECK((live->path_mtu().state() == QuicPmtuState::Disabled) == (direct_state == QuicPmtuState::Disabled));
    CHECK(live->path_mtu().ceiling() == direct_ceiling);
    const u64 relayed_after = through_relay();
    for (usize ping = 0U; ping < 3U; ++ping)
    {
        CHECK(answered());
    }
    CHECK(through_relay() == relayed_after);
    CHECK_FALSE(hosts.app.state(handle).closed);
    CHECK(hosts.client.counters().guarded == 1U);
    CHECK(hosts.server.counters().guarded == 1U);
    {
        INFO(refusal);
        CHECK(hosts.client.counters().consent_refused == 0U);
    }
    CHECK(hosts.server.counters().consent_refused == 0U);
    CHECK(hosts.client.counters().relay_dropped == 0U);
    CHECK(hosts.client.counters().send_dropped == 0U);
    CHECK(hosts.server.counters().send_dropped == 0U);
}

TEST_CASE("QUIC hosts: a guarded connection whose ICE base leaves the host sends nothing more from that instant, over "
          "real UDP sockets",
          "[net][net-reach][quic-client][ice][ice-host][host-watch]")
{
    IceGathered server_host;
    server_host.address = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    server_host.base = server_host.address;
    IceGathered client_host = server_host;
    UdpSocket server_socket;
    UdpSocket client_socket;
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(&client_host, 1U), UdpOptions{}, Span<UdpSocket>(&client_socket, 1U)) ==
            1U);
    const SocketSet server_sockets(server_socket);
    const SocketSet client_sockets(client_socket);
    IceConfig controlling;
    IceConfig controlled;
    controlled.role = IceRole::Controlled;
    IceAgent client_agent(controlling);
    IceAgent server_agent(controlled);
    CountingAllocator ice_allocator;
    SignalledIce server_events;
    SignalledIce client_events;
    IceHost server_ice(ice_allocator, server_sockets, server_events, IceHostConfig{});
    IceHost client_ice(ice_allocator, client_sockets, client_events, IceHostConfig{});
    RealHosts hosts(server_sockets, client_sockets, {}, &server_ice, &client_ice);
    REQUIRE(client_agent.set_remote_credentials(server_agent.local_ufrag(), server_agent.local_password()));
    REQUIRE(server_agent.set_remote_credentials(client_agent.local_ufrag(), client_agent.local_password()));
    REQUIRE(server_ice.add(IceSession{&server_agent, nullptr}, ConstSpan<IceGathered>(&server_host, 1U)) == 0);
    REQUIRE(client_ice.add(IceSession{&client_agent, nullptr}, ConstSpan<IceGathered>(&client_host, 1U)) == 0);
    REQUIRE(server_agent.add_remote(client_events.signalled[0]));
    REQUIRE(client_agent.add_remote(server_events.signalled[0]));
    for (IceAgent* agent : {&client_agent, &server_agent})
    {
        agent->end_of_local_candidates();
        agent->end_of_remote_candidates();
    }
    REQUIRE(hosts.serve_until(
        [&] { return client_events.last != IceState::Running && server_events.last != IceState::Running; }, 10U));
    REQUIRE(client_agent.state() == IceState::Completed);
    hosts.client.guard_paths(client_ice);
    hosts.server.guard_paths(server_ice);
    QuicClientConnect request;
    request.server = server_socket.local_endpoint();
    const QuicHandle handle = hosts.client.connect(request, hosts.clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 9U);
    REQUIRE(hosts.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    CHECK(hosts.client.counters().guarded == 1U);
    CHECK(hosts.client.counters().consent_refused == 0U);

    // The client's address leaves the host (a read of its addresses without 127.0.0.1): ICE fails at that instant and
    // the connection's next datagram is refused, while the server keeps its consent until it lapses.
    client_ice.on_addresses(ConstSpan<HostAddress>(), true, hosts.clock.monotonic_ns());
    CHECK(client_ice.base_lost(0U));
    CHECK(client_agent.state() == IceState::Failed);
    CHECK(client_agent.failure() == IceFailure::BaseLost);
    CHECK(client_events.last == IceState::Failed);
    QuicConnection* const live = hosts.client.connection(handle);
    REQUIRE(live != nullptr);
    const u64 server_received = hosts.server_loop.counters().received;
    live->ping();
    hosts.client.wake(handle);
    CHECK(hosts.serve_until([&] { return hosts.client.counters().consent_refused != 0U; }, 5U));
    REQUIRE_FALSE(hosts.serve_until([] { return false; }, 1U));
    CHECK(hosts.server_loop.counters().received == server_received); // nothing more, QUIC or STUN
    CHECK(server_agent.state() == IceState::Completed);
}

TEST_CASE("QUIC hosts: an ICE restart moves a guarded connection to the next generation's pair over real UDP "
          "sockets, the previous pair carrying it until then",
          "[net][net-reach][quic-client][ice][ice-host][client-migration]")
{
    // As above: the client's second socket is its better candidate, so the first generation selects it.
    IceGathered server_host;
    server_host.address = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    server_host.base = server_host.address;
    IceGathered client_hosts[2] = {server_host, server_host};
    UdpSocket server_socket;
    UdpSocket client_sockets[2];
    REQUIRE(ice_open_sockets(Span<IceGathered>(&server_host, 1U), UdpOptions{}, Span<UdpSocket>(&server_socket, 1U)) ==
            1U);
    REQUIRE(ice_open_sockets(Span<IceGathered>(client_hosts), UdpOptions{}, Span<UdpSocket>(client_sockets)) == 2U);
    client_hosts[0].local_preference = 65279U;
    DatagramSocket* const client_set[] = {&client_sockets[0], &client_sockets[1]};
    const SocketSet server_sockets(server_socket);
    const SocketSet client_sockets_set{ConstSpan<DatagramSocket*>(client_set)};
    // Both generations' agents before the hosts: a host outlives none of its sessions, and the next generation's are
    // still sessions when the test ends.
    IceConfig controlling;
    IceConfig controlled;
    controlled.role = IceRole::Controlled;
    IceAgent client_first(controlling);
    IceAgent server_first(controlled);
    IceAgent client_next(controlling);
    IceAgent server_next(controlled);
    CountingAllocator ice_allocator;
    SignalledIce server_events;
    SignalledIce client_events;
    IceHost server_ice(ice_allocator, server_sockets, server_events, IceHostConfig{});
    IceHost client_ice(ice_allocator, client_sockets_set, client_events, IceHostConfig{});
    REQUIRE(server_ice.ready());
    REQUIRE(client_ice.ready());
    RealHosts hosts(server_sockets, client_sockets_set, {}, &server_ice, &client_ice);
    hosts.client.guard_paths(client_ice);
    hosts.server.guard_paths(server_ice);

    // A generation: its agents' credentials, then (both added) the candidates signalled and ended both ways.
    const auto credentials = [](IceAgent& client_agent, IceAgent& server_agent)
    {
        REQUIRE(client_agent.set_remote_credentials(server_agent.local_ufrag(), server_agent.local_password()));
        REQUIRE(server_agent.set_remote_credentials(client_agent.local_ufrag(), client_agent.local_password()));
    };
    const auto exchange = [&](IceAgent& client_agent, IceAgent& server_agent)
    {
        for (const IceCandidate& candidate : client_events.signalled)
        {
            REQUIRE(server_agent.add_remote(candidate));
        }
        for (const IceCandidate& candidate : server_events.signalled)
        {
            REQUIRE(client_agent.add_remote(candidate));
        }
        client_events.signalled.clear();
        server_events.signalled.clear();
        client_agent.end_of_local_candidates();
        client_agent.end_of_remote_candidates();
        server_agent.end_of_local_candidates();
        server_agent.end_of_remote_candidates();
    };
    const auto completed = [](const IceAgent& client_agent, const IceAgent& server_agent)
    {
        return client_agent.state() == IceState::Completed && server_agent.state() == IceState::Completed;
    };

    credentials(client_first, server_first);
    REQUIRE(server_ice.add(IceSession{&server_first, nullptr}, ConstSpan<IceGathered>(&server_host, 1U)) == 0);
    REQUIRE(client_ice.add(IceSession{&client_first, nullptr}, ConstSpan<IceGathered>(client_hosts)) == 0);
    exchange(client_first, server_first);
    REQUIRE(hosts.serve_until([&] { return completed(client_first, server_first); }, 10U));
    Endpoint base;
    Endpoint remote;
    REQUIRE(client_first.selected(base, remote));
    REQUIRE(client_ice.socket_of(base) == 1);
    const Endpoint server_address = server_socket.local_endpoint();
    REQUIRE(remote == server_address);
    QuicClientConnect request;
    request.server = remote;
    request.socket = 1U;
    const QuicHandle handle = hosts.client.connect(request, hosts.clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 9U);
    REQUIRE(hosts.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
    QuicConnection* const live = hosts.client.connection(handle);
    REQUIRE(live != nullptr);
    // A ping the server acknowledges: QUIC datagrams the client hears beside STUN.
    const auto answered = [&]
    {
        const auto heard = [&]
        {
            return hosts.client_loop.counters().received - hosts.client_loop.counters().multiplexed;
        };
        const u64 before = heard();
        live->ping();
        hosts.client.wake(handle);
        return hosts.serve_until([&] { return heard() > before; }, 2U);
    };

    // The next generation (RFC 8445 section 9): new agents and credentials, roles kept, the client offering its first
    // socket alone. Until it completes the data stays on the previous pair (section 12.1), pings answered there.
    credentials(client_next, server_next);
    REQUIRE(client_ice.restart(0U, IceSession{&client_next, nullptr}, ConstSpan<IceGathered>(client_hosts, 1U)) == 1);
    REQUIRE(server_ice.restart(0U, IceSession{&server_next, nullptr}, ConstSpan<IceGathered>(&server_host, 1U)) == 1);
    exchange(client_next, server_next);
    usize rounds = 0U;
    while (!completed(client_next, server_next) && rounds < 100U)
    {
        CHECK(answered());
        CHECK(live->path().socket == 1U);
        ++rounds;
    }
    REQUIRE(completed(client_next, server_next));
    CHECK(completed(client_first, server_first));
    REQUIRE(client_next.selected(base, remote));
    REQUIRE(client_ice.socket_of(base) == 0);
    CHECK(remote == server_address);

    // The client moves its data to the selected pair's socket and retires the previous generation once its QUIC forgot
    // the path left (S83 decision 6): a validation that failed would fall back to the previous pair, and the server's
    // check of the path left is answered there.
    REQUIRE(hosts.client.migrate(handle, 0U, hosts.clock.monotonic_ns()) == QuicMigration::Started);
    CHECK(answered());
    CHECK(hosts.serve_until(
        [&]
        {
            const QuicPaths& paths = live->paths();
            return paths.path(paths.active()).socket == 0U && paths.validated(paths.active());
        },
        5U));
    CHECK(answered());
    CHECK(live->path().socket == 0U);
    QuicConnection* const served = hosts.server.connection(hosts.echo.last);
    REQUIRE(served != nullptr);
    CHECK(hosts.serve_until([&] { return served->path().peer == client_sockets[0].local_endpoint(); }, 5U));
    // Following, the server checks the path it left (RFC 9000 section 9.3.3). It retires its generation once that
    // check ended: sooner, the check's resends would be refused there.
    const Endpoint left = client_sockets[1].local_endpoint();
    const auto checking_left = [&]
    {
        const QuicPaths& paths = served->paths();
        bool checking = false;
        for (usize index = 0U; index < kQuicMaxPaths; ++index)
        {
            checking = checking || (paths.used(index) && paths.path(index).peer == left && paths.validating(index));
        }
        return checking;
    };
    CHECK(hosts.serve_until([&] { return !checking_left(); }, 5U));
    CHECK(hosts.server.counters().consent_refused == 0U);
    server_ice.remove(0U);
    CHECK(hosts.serve_until([&] { return live->paths().fallback() == kQuicNoPath; }, 10U));
    client_ice.remove(0U);
    for (usize ping = 0U; ping < 3U; ++ping)
    {
        CHECK(answered());
    }
    CHECK(completed(client_next, server_next));
    CHECK_FALSE(hosts.app.state(handle).closed);
    CHECK(hosts.client.counters().guarded == 1U);
    CHECK(hosts.server.counters().guarded == 1U);
    CHECK(hosts.client.counters().consent_refused == 0U);
    CHECK(hosts.server.counters().consent_refused == 0U);
    u32 hint = 0U;
    CHECK_FALSE(client_ice.granted(1U, server_address, hosts.clock.monotonic_ns(), hint));
    CHECK(client_ice.granted(0U, server_address, hosts.clock.monotonic_ns(), hint));
    CHECK(client_ice.counters().send_dropped == 0U);
    CHECK(hosts.client_loop.counters().foreign == 0U);
    CHECK(hosts.server_loop.counters().foreign == 0U);
}

TEST_CASE("QUIC hosts: streams over real UDP sockets leave in segmented trains and arrive as coalesced ones",
          "[net][net-path][quic-client]")
{
    // The trains read from lent buffers: Windows' Registered I/O, and Linux's io_uring where the host runs it.
    const bool lent = GENERATE(false, true);
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    options.coalesce_receive = true;
    options.registered_io = lent;
    options.ring_trains = lent;
    SocketError error = SocketError::Failed;
    UdpSocket server_socket = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client_socket = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
#if CRD_OS_WINDOWS
    CHECK(server_socket.features().lent_receive == lent);
    CHECK(client_socket.features().lent_receive == lent);
#else
    CHECK((lent || !server_socket.features().lent_receive));
    CHECK((lent || !client_socket.features().lent_receive));
#endif
    RealHosts hosts(server_socket, client_socket);
    QuicClientConnect request;
    request.server = server_socket.local_endpoint();
    const QuicHandle handle = hosts.client.connect(request, hosts.clock.monotonic_ns());
    hosts.app.begin(handle, 9U);
    REQUIRE(hosts.serve_until([&] { return hosts.app.echoed(handle); }, 10U));
#if CRD_OS_LINUX || CRD_OS_WINDOWS
    // Both hosts' bursts leave as trains (UDP_SEGMENT, USO), and each loop splits the trains its socket joined.
    REQUIRE(server_socket.features().segmented_send);
    REQUIRE(client_socket.features().coalesced_receive);
    CHECK(server_socket.offload_counters().trains_sent != 0U);
    CHECK(client_socket.offload_counters().trains_sent != 0U);
    CHECK(hosts.client_loop.counters().trains == client_socket.offload_counters().trains_received);
    CHECK(hosts.server_loop.counters().trains == server_socket.offload_counters().trains_received);
    CHECK(server_socket.offload_counters().trains_refused == 0U);
#endif
#if CRD_OS_LINUX
    CHECK(client_socket.offload_counters().trains_received != 0U); // Windows' loopback hands URO datagrams singly
#elif !CRD_OS_WINDOWS
    CHECK(hosts.client_loop.counters().trains == 0U);
#endif
}

TEST_CASE("QUIC client: a connection probes the host's second socket, then moves there; the server follows and every "
          "stream finishes over hostile paths",
          "[net][net-path][quic-client][client-migration]")
{
    for (u64 seed = 1U; seed <= 3U; ++seed)
    {
        INFO("seed " << seed);
        Identity identity;
        auto network =
            std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 1U, 2U);
        hostile(*network, seed);
        CHECK(network->client.sockets() == 2U);
        const QuicHandle handle = network->connect(0U, seed);
        REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
        const QuicPath second{1U, server_at(0U)};

        // A probe validates the second socket's path and moves nothing (RFC 9000 section 9.1).
        REQUIRE(network->client.probe_path(handle, 1U, network->now) == QuicMigration::Started);
        REQUIRE(network->run_until(
            [&]
            {
                const QuicPaths& paths = network->live(handle).paths();
                const usize index = paths.find(second);
                return index != kQuicNoPath && paths.proven(index);
            }));
        CHECK(network->live(handle).path().socket == 0U);
        CHECK(network->sent_from[1] != 0U);
        const QuicConnection& served = network->served(0U, network->server(0U).app.last);
        CHECK(served.path().peer == kClientAt);

        // The move: the client's datagrams leave by the second socket and the server follows its new address.
        REQUIRE(network->client.migrate(handle, 1U, network->now) == QuicMigration::Started);
        CHECK(network->live(handle).path() == second);
        REQUIRE(network->run_until(
            [&]
            {
                return network->app.echoed(handle) &&
                       network->served(0U, network->server(0U).app.last).path().peer == kClientMovedAt;
            }));
        CHECK(network->live(handle).path() == second);
        CHECK(network->live(handle).counters().path_failures == 0U);
        CHECK(network->client.counters().send_dropped == 0U);

        // Once the server is proven to follow, the path left behind is kept a validation timeout, answering the
        // server's check of it (RFC 9000 sections 9.3.3 and 8.2.2), then goes quiet: nothing more leaves the first
        // socket.
        network->live(handle).ping();
        network->wake(handle);
        REQUIRE(network->run_until([&] { return network->live(handle).paths().fallback() == kQuicNoPath; }));
        CHECK(network->served(0U, network->server(0U).app.last).counters().path_failures == 0U);
        const usize first_before = network->sent_from[0];
        const usize second_before = network->sent_from[1];
        network->live(handle).ping();
        network->wake(handle);
        REQUIRE(network->run_until([&] { return network->sent_from[1] > second_before + 1U; }));
        CHECK(network->sent_from[0] == first_before);
        CHECK(network->stray == 0U);
    }
}

TEST_CASE("QUIC client: a move to a socket the host lacks, of a stale handle or before confirmation changes nothing",
          "[net][net-path][quic-client][client-migration]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 1U, 2U);
    const QuicHandle handle = network->connect(0U, 4U);
    CHECK(network->client.migrate(handle, 1U, network->now) == QuicMigration::NotConfirmed);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
    CHECK(network->client.migrate(handle, 2U, network->now) == QuicMigration::NoSocket);
    CHECK(network->client.probe_path(handle, kMaxSetSockets, network->now) == QuicMigration::NoSocket);
    CHECK(network->client.migrate(handle, 0U, network->now) == QuicMigration::ActivePath);
    CHECK(network->client.migrate(QuicHandle{}, 1U, network->now) == QuicMigration::NoConnection);
    u64 path_id = 9U;
    CHECK(network->client.add_path(QuicHandle{}, 1U, network->now, path_id) == QuicMigration::NoConnection);
    CHECK(path_id == 0U);
    CHECK(network->client.add_path(handle, 2U, network->now, path_id) == QuicMigration::NoSocket);
    CHECK(network->client.add_path(handle, 1U, network->now, path_id) == QuicMigration::NoMultipath);
    // A closed socket of the set is a free slot (S84 decision 7): no path moves to or opens on it, nor a connection.
    network->moved_socket.open = false;
    CHECK_FALSE(network->client.socket_open(1U));
    CHECK(network->client.socket_open(0U));
    CHECK(network->client.migrate(handle, 1U, network->now) == QuicMigration::NoSocket);
    CHECK(network->client.probe_path(handle, 1U, network->now) == QuicMigration::NoSocket);
    CHECK(network->client.add_path(handle, 1U, network->now, path_id) == QuicMigration::NoSocket);
    QuicClientConnect on_slot;
    on_slot.server = server_at(0U);
    on_slot.socket = 1U;
    const u64 refused = network->client.counters().refused;
    CHECK_FALSE(network->client.connect(on_slot, network->now).valid());
    CHECK(network->client.counters().refused == refused + 1U);
    network->moved_socket.open = true;
    QuicHandle stale = handle;
    ++stale.generation;
    CHECK(network->client.probe_path(stale, 1U, network->now) == QuicMigration::NoConnection);
    CHECK(network->live(handle).path().socket == 0U);
    CHECK(network->live(handle).paths().find(QuicPath{1U, server_at(0U)}) == kQuicNoPath);
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    CHECK(network->sent_from[1] == 0U);

    // A host of one socket has no second to move to.
    Identity alone_identity;
    auto alone = std::make_unique<Network>(alone_identity, Setup{}, client_config(alone_identity, QuicVersion::V1, {}));
    CHECK(alone->client.sockets() == 1U);
    const QuicHandle only = alone->connect(0U, 5U);
    REQUIRE(alone->run_until([&] { return alone->live(only).confirmed(); }));
    CHECK(alone->client.migrate(only, 1U, alone->now) == QuicMigration::NoSocket);
}

TEST_CASE("QUIC client: a multipath path from the host's second socket reaches the server's ingress by its path ID's "
          "ID, opens there and validates both ways while the streams finish over hostile paths",
          "[net][net-path][quic-client][multipath]")
{
    // RFC 10069 section 3.1, through QuicClient's and QuicServer's loops and ingresses.
    for (u64 seed = 1U; seed <= 2U; ++seed)
    {
        INFO("seed " << seed);
        Identity identity;
        Setup setup;
        setup.multipath = true;
        QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
        config.connection.parameters.has_initial_max_path_id = true;
        config.connection.parameters.initial_max_path_id = 2U;
        auto network = std::make_unique<Network>(identity, setup, config, 1U, 2U);
        hostile(*network, seed);
        const QuicHandle handle = network->connect(0U, seed);
        REQUIRE(network->run_until(
            [&] { return network->live(handle).confirmed() && network->live(handle).peer_cid_count(1U) != 0U; }));
        REQUIRE(network->live(handle).multipath());
        u64 path_id = 0U;
        REQUIRE(network->client.add_path(handle, 1U, network->now, path_id) == QuicMigration::Started);
        CHECK(path_id == 1U);
        REQUIRE(network->run_until(
            [&]
            {
                const QuicPaths& paths = network->live(handle).paths(1U);
                return paths.proven(paths.active());
            }));
        const QuicConnection& served = network->served(0U, network->server(0U).app.last);
        CHECK(served.counters().paths_opened == 1U);
        const QuicPaths& theirs = served.paths(1U);
        CHECK(theirs.path(theirs.active()).peer == kClientMovedAt);
        REQUIRE(network->run_until([&] { return network->app.echoed(handle) && theirs.validated(theirs.active()); }));
        CHECK(network->live(handle).path().socket == 0U);
        CHECK(served.path().peer == kClientAt);
        CHECK(network->sent_from[1] != 0U);
        CHECK(network->live(handle).counters().path_failures == 0U);
        CHECK(network->stray == 0U);
    }
}

TEST_CASE("QUIC client: a path open the server's limit refuses is served at once and tells the server so",
          "[net][net-path][quic-client][multipath]")
{
    // RFC 10069 section 4.7: the refusal owes a PATHS_BLOCKED frame, which leaves in the loop's next turn, not at
    // the connection's next timer.
    Identity identity;
    Setup setup;
    setup.multipath = true; // the server's limit is path ID 2
    QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
    config.connection.parameters.has_initial_max_path_id = true;
    config.connection.parameters.initial_max_path_id = 3U;
    auto network = std::make_unique<Network>(identity, setup, config, 1U, 2U);
    const QuicHandle handle = network->connect(0U, 7U);
    REQUIRE(network->run_until(
        [&]
        {
            const QuicConnection& live = network->live(handle);
            return live.confirmed() && live.peer_cid_count(1U) != 0U && live.peer_cid_count(2U) != 0U;
        }));
    u64 path_id = 0U;
    REQUIRE(network->client.add_path(handle, 1U, network->now, path_id) == QuicMigration::Started);
    REQUIRE(network->client.add_path(handle, 1U, network->now, path_id) == QuicMigration::Started);
    CHECK(path_id == 2U);
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    const QuicConnection& served = network->served(0U, network->server(0U).app.last);
    REQUIRE(served.counters().paths_blocked == 0U);
    // Quiet first: no timer of the client's comes within the bound below.
    REQUIRE(network->run_until([&] { return network->live(handle).next_timer_ns() > network->now + 400U * kMs; }));
    const u64 asked = network->now;
    CHECK(network->client.add_path(handle, 1U, network->now, path_id) == QuicMigration::NoPathId);
    network->set_clock(network->now); // the loop's next turn, with no connection timer due
    REQUIRE(network->run_until([&] { return served.counters().paths_blocked == 1U; }));
    CHECK(network->now - asked < 100U * kMs);
}

// A path consent the test sets (an IceHost's part): it carries the paths to `peer` from any socket and grants them,
// from the sockets of `sockets` (bit i: socket i), while `consents`.
class SetConsent final : public PathConsent
{
public:
    explicit SetConsent(const Endpoint& carried) : peer(carried) {}

    [[nodiscard]] bool carries(u32, const Endpoint& at) const noexcept override
    {
        ++asked;
        return at == peer;
    }
    [[nodiscard]] bool granted(u32 socket, const Endpoint& at, u64, u32& hint) const noexcept override
    {
        ++grants;
        // A connection's first question brings the host's 0; each later one the hint this answer left.
        hints = hints && (hint == 0U || hint == kHint);
        kept += (hint == kHint) ? 1U : 0U;
        hint = kHint;
        return consents && at == peer && ((sockets >> socket) & 1U) != 0U;
    }

    Endpoint peer;
    bool consents = true;
    u32 sockets = ~0U;
    mutable usize asked = 0U;
    mutable usize grants = 0U;
    mutable usize kept = 0U; // questions that brought back the hint an earlier answer left
    mutable bool hints = true;
    static constexpr u32 kHint = 7U;
};

TEST_CASE("QUIC hosts: a connection over an ICE pair sends nothing once its peer's consent lapses, its close and a new "
          "connection there included, while a connection on another path carries on",
          "[net][net-reach][quic-client][ice-host]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 2U);
    SetConsent client_consent(server_at(0U));
    SetConsent server_consent(kClientAt);
    network->client.guard_paths(client_consent);
    network->server(0U).server.guard_paths(server_consent);
    const QuicHandle carried = network->connect(0U, 11U);
    const QuicHandle direct = network->connect(1U, 12U);
    REQUIRE(network->run_until([&] { return network->app.echoed(carried) && network->app.echoed(direct); }));
    // Each connection was asked about once, before its first datagram: the pair's is guarded, the other is free.
    CHECK(client_consent.asked == 2U);
    CHECK(server_consent.asked == 1U);
    CHECK(client_consent.grants != 0U);
    // Each guarded datagram's question brought back the hint the last answer left for its connection.
    CHECK(client_consent.hints);
    CHECK(client_consent.kept + 1U == client_consent.grants);
    CHECK(network->client.counters().guarded == 1U);
    CHECK(network->server(0U).server.counters().guarded == 1U);
    CHECK(network->client.counters().consent_refused == 0U);
    CHECK(network->server(0U).server.counters().consent_refused == 0U);

    // The server's consent lapses: the client's ping still arrives, and the server's acknowledgement never leaves.
    server_consent.consents = false;
    network->take_sent();
    const usize answered = network->sent_by[0];
    network->live(carried).ping();
    network->wake(carried);
    REQUIRE(network->run_until([&] { return network->server(0U).server.counters().consent_refused != 0U; }));
    CHECK(network->sent_by[0] == answered);

    // The client's lapses too: from that instant nothing leaves for server 0, while the free connection's ping reaches
    // server 1 and is answered.
    client_consent.consents = false;
    network->take_sent();
    const usize to_carried = network->sent_to[0];
    const usize to_direct = network->sent_to[1];
    const usize from_direct = network->sent_by[1];
    network->live(carried).ping();
    network->wake(carried);
    network->live(direct).ping();
    network->wake(direct);
    REQUIRE(network->run_until(
        [&] { return network->client.counters().consent_refused != 0U && network->sent_by[1] > from_direct; }));
    CHECK(network->sent_to[0] == to_carried);
    CHECK(network->sent_to[1] > to_direct);
    CHECK_FALSE(network->app.state(direct).closed);
    // Its close never leaves either, nor its closing state's resends: the connection ends silently on its own side.
    const u64 refused = network->client.counters().consent_refused;
    network->live(carried).close(0U, {}, network->now);
    network->wake(carried);
    REQUIRE(network->run_until([&] { return network->app.state(carried).closed; }));
    CHECK(network->sent_to[0] == to_carried);
    CHECK(network->client.counters().consent_refused > refused);

    // A new connection on the lapsed path is guarded from its first datagram: its Initial never leaves.
    const QuicHandle again = network->connect(0U, 13U);
    REQUIRE(network->run_until([&] { return network->app.state(again).closed; }));
    CHECK(client_consent.asked == 3U);
    CHECK(network->sent_to[0] == to_carried);
}

TEST_CASE("QUIC hosts: a guarded connection's move to a path its peer never consented to sends nothing there, fails, "
          "and the streams finish on the consented path",
          "[net][net-reach][quic-client][ice-host][client-migration]")
{
    // QUIC's own migration does not lend consent: the PATH_CHALLENGE to the second socket's path is refused like any
    // datagram there, written in the same drains as the first path's stream data.
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 1U, 2U);
    SetConsent consent(server_at(0U));
    consent.sockets = 1U; // socket 0 alone
    network->client.guard_paths(consent);
    const QuicHandle handle = network->connect(0U, 14U);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
    REQUIRE(network->client.migrate(handle, 1U, network->now) == QuicMigration::Started);
    REQUIRE(network->run_until([&] { return network->live(handle).counters().path_failures != 0U; }));
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    CHECK(network->sent_from[1] == 0U);
    CHECK(network->sent_from[0] != 0U);
    CHECK(network->client.counters().consent_refused != 0U);
    CHECK(network->live(handle).path().socket == 0U);
    CHECK(network->served(0U, network->server(0U).app.last).path().peer == kClientAt);
    CHECK_FALSE(network->app.state(handle).closed);
}

TEST_CASE("QUIC hosts: a guarded multipath connection whose second path loses consent sends nothing more there while "
          "the first carries on, each datagram judged by its own path",
          "[net][net-reach][quic-client][ice-host][multipath]")
{
    // RFC 10069 paths taken in turn: one drain writes for both paths, so each datagram's path is asked about, not the
    // drain's first.
    Identity identity;
    Setup setup;
    setup.multipath = true;
    QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
    config.connection.parameters.has_initial_max_path_id = true;
    config.connection.parameters.initial_max_path_id = 2U;
    config.connection.path_choice = QuicPathChoice::Turns;
    auto network = std::make_unique<Network>(identity, setup, config, 1U, 2U);
    SetConsent consent(server_at(0U));
    network->client.guard_paths(consent);
    const QuicHandle handle = network->connect(0U, 15U);
    REQUIRE(network->run_until(
        [&] { return network->live(handle).confirmed() && network->live(handle).peer_cid_count(1U) != 0U; }));
    u64 path_id = 0U;
    REQUIRE(network->client.add_path(handle, 1U, network->now, path_id) == QuicMigration::Started);
    REQUIRE(network->run_until(
        [&]
        {
            const QuicPaths& paths = network->live(handle).paths(1U);
            return paths.proven(paths.active()) && network->app.echoed(handle);
        }));
    REQUIRE(network->sent_from[1] != 0U);
    CHECK(network->client.counters().consent_refused == 0U);

    consent.sockets = 1U; // the second socket's path loses consent
    network->take_sent();
    const usize moved = network->sent_from[1];
    for (usize round = 0U; round < 16U; ++round)
    {
        const usize answered = network->sent_by[0];
        network->live(handle).ping();
        network->wake(handle);
        REQUIRE(network->run_until([&] { return network->sent_by[0] > answered; }));
    }
    CHECK(network->sent_from[1] == moved);
    CHECK(network->client.counters().consent_refused != 0U);
    CHECK_FALSE(network->app.state(handle).closed);
}

TEST_CASE("QUIC client: a move to a socket whose network carries nothing reverts to the first, and the streams finish",
          "[net][net-path][quic-client][client-migration]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 1U, 2U);
    const QuicHandle handle = network->connect(0U, 6U);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
    network->dead[1] = true;
    REQUIRE(network->client.migrate(handle, 1U, network->now) == QuicMigration::Started);
    REQUIRE(network->run_until([&] { return network->live(handle).counters().path_failures != 0U; }));
    CHECK(network->live(handle).path().socket == 0U);
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    CHECK(network->live(handle).path().socket == 0U);
    CHECK(network->served(0U, network->server(0U).app.last).path().peer == kClientAt);
    CHECK_FALSE(network->app.state(handle).closed);
}

TEST_CASE("QUIC client: a move leaves while the first socket's host takes nothing, and after the first network goes",
          "[net][net-path][quic-client][client-migration]")
{
    for (const bool gone : {false, true})
    {
        INFO("first network gone " << gone);
        Identity identity;
        auto network =
            std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 1U, 2U);
        network->path.loss = 20U;
        const QuicHandle handle = network->connect(0U, 7U);
        REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
        REQUIRE(network->client.migrate(handle, 1U, network->now) == QuicMigration::Started);
        network->stuck[0] = !gone; // its datagrams wait in the host's queue, holding back none of the second's
        network->dead[0] = gone;
        REQUIRE(network->run_until(
            [&]
            {
                return network->app.echoed(handle) &&
                       network->served(0U, network->server(0U).app.last).path().peer == kClientMovedAt;
            }));
        CHECK(network->live(handle).path().socket == 1U);
        CHECK(network->live(handle).counters().path_failures == 0U);
        CHECK_FALSE(network->app.state(handle).closed);
    }
}

TEST_CASE("QUIC client: a first socket that stalls fills only its part of the host's queue, so the move leaves at once",
          "[net][net-path][quic-client][client-migration]")
{
    Identity identity;
    QuicClientConfig config = client_config(identity, QuicVersion::V1, {});
    config.send_slots = 8U; // the second socket's share is 2
    auto network = std::make_unique<Network>(identity, Setup{}, config, 1U, 2U);
    const QuicHandle handle = network->connect(0U, 9U);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));

    // The first socket takes nothing: the streams' datagrams wait for it until it has all but the second's share.
    network->stuck[0] = true;
    REQUIRE(network->run_until([&] { return network->client.queued(0U) == 6U; }));
    const u64 until = network->now + (50U * kMs);
    REQUIRE(network->run_until([&] { return network->now >= until; }));
    CHECK(network->client.queued(0U) == 6U);
    CHECK(network->client.queued() == 6U);

    // The move's datagrams leave by the second socket while the first's backlog stands.
    const usize second_before = network->sent_from[1];
    REQUIRE(network->client.migrate(handle, 1U, network->now) == QuicMigration::Started);
    REQUIRE(network->run_until(
        [&]
        {
            return network->app.echoed(handle) &&
                   network->served(0U, network->server(0U).app.last).path().peer == kClientMovedAt;
        }));
    CHECK(network->sent_from[1] > second_before);
    CHECK(network->client.queued(0U) == 6U);
    CHECK(network->live(handle).path().socket == 1U);
    CHECK(network->live(handle).counters().path_failures == 0U);
    CHECK(network->client.counters().send_dropped == 0U);
    CHECK_FALSE(network->app.state(handle).closed);
}

TEST_CASE("QUIC client: a relayed connection whose TURN server's socket backs up under bulk data waits for it, writing "
          "into no other socket's room, and goes on once it drains; over a stream connection it never waits for it",
          "[net][net-reach][quic-client][relayed-quic]")
{
    // The relayed socket's datagrams leave by the second socket (its allocation's 5-tuple); the first is free. A
    // connection written into the first socket's room while the second is held could only be dropped (S92).
    Identity identity;
    TurnStandIn relay;
    QuicClientConfig config = sharing(client_config(identity, QuicVersion::V1, {}), &relay);
    config.send_slots = 8U; // each socket's share is 2
    auto network = std::make_unique<Network>(identity, Setup{}, config, 1U, 2U, &relay);
    network->client.relay_paths(relay);
    QuicClientConnect request;
    request.server = server_at(0U);
    request.socket = kFirstRelayedSocket;
    const QuicHandle handle = network->client.connect(request, network->now);
    REQUIRE(handle.valid());
    network->app.begin(handle, 9U);
    network->wake(handle);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
    CHECK(network->live(handle).path().socket == kFirstRelayedSocket);
    CHECK(relay.wrapped != 0U);

    // The second socket takes nothing: the streams' datagrams wait for it until it has all but the first's share, and
    // none is written into the first socket's room.
    network->stuck[1] = true;
    REQUIRE(network->run_until([&] { return network->client.queued(1U) == 6U; }));
    const u64 until = network->now + (50U * kMs);
    REQUIRE(network->run_until([&] { return network->now >= until; }));
    CHECK(network->client.queued(1U) == 6U);
    CHECK(network->client.queued() == 6U);
    CHECK(network->client.counters().send_dropped == 0U);
    CHECK(network->sent_from[0] == 0U);

    // Over a stream connection the datagram socket under the route neither carries nor holds back what is sent there:
    // with it still backed up, the connection writes again (what the stand-in's connection loses is sent again).
    relay.stream = true;
    network->live(handle).ping();
    network->wake(handle);
    REQUIRE(network->run_until([&] { return relay.streamed != 0U; }));
    CHECK(network->client.queued(1U) == 6U);
    relay.stream = false;

    // Drained, the transfer completes through the relay alone.
    network->stuck[1] = false;
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    CHECK(network->client.counters().send_dropped == 0U);
    CHECK(network->client.counters().relay_dropped == 0U);
    CHECK(network->client.counters().relayed == relay.wrapped);
    CHECK(relay.dropped == 0U);
    CHECK(network->sent_from[0] == 0U);
    CHECK(network->stray == 0U);
    CHECK_FALSE(network->app.state(handle).closed);
}

TEST_CASE("QUIC client: a relayed socket that closes under a live connection takes nothing more of it, each datagram "
          "counted dropped at the relay and none put on a socket, and the connection moves to the direct path",
          "[net][net-reach][quic-client][relayed-quic][client-migration]")
{
    Identity identity;
    TurnStandIn relay;
    auto network = std::make_unique<Network>(
        identity, Setup{}, sharing(client_config(identity, QuicVersion::V1, {}), &relay), 1U, 2U, &relay);
    network->client.relay_paths(relay);
    QuicClientConnect request;
    request.server = server_at(0U);
    request.socket = kFirstRelayedSocket;
    const QuicHandle handle = network->client.connect(request, network->now);
    REQUIRE(handle.valid());
    network->app.begin(handle, 9U);
    network->wake(handle);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
    REQUIRE(network->live(handle).path().socket == kFirstRelayedSocket);
    REQUIRE(relay.wrapped != 0U);
    REQUIRE_FALSE(network->app.echoed(handle));

    // The allocation goes with the transfer under way: the relayed socket has no route, and the TURN server relays
    // nothing either way. The connection's datagrams, its probe timeouts' among them, reach no socket.
    relay.closed = true;
    network->dead[1] = true;
    const usize wrapped = relay.wrapped;
    // What the host wrapped before the close still leaves: queued, or taken by the socket and not yet on the wire.
    const usize to_server = network->sent_from[1] + network->moved_socket.sent_count + network->client.queued(1U);
    const u64 until = network->now + (2000U * kMs);
    REQUIRE(network->run_until([&] { return network->now >= until; }));
    CHECK(relay.dropped != 0U);
    CHECK(network->client.counters().relay_dropped == relay.dropped);
    CHECK(relay.wrapped == wrapped);
    CHECK(network->sent_from[1] == to_server);
    CHECK(network->sent_from[0] == 0U);
    CHECK(network->client.counters().send_dropped == 0U);
    CHECK_FALSE(network->app.state(handle).closed);

    // A move to the direct socket: the transfer completes there, and the path left takes nothing more either.
    REQUIRE(network->client.migrate(handle, 0U, network->now) == QuicMigration::Started);
    REQUIRE(network->run_until(
        [&]
        {
            return network->app.echoed(handle) &&
                   network->served(0U, network->server(0U).app.last).path().peer == kClientAt;
        }));
    CHECK(network->live(handle).path().socket == 0U);
    CHECK(network->sent_from[0] != 0U);
    CHECK(network->sent_from[1] == to_server);
    CHECK(relay.wrapped == wrapped);
    CHECK(network->client.counters().relay_dropped == relay.dropped);
    CHECK(network->client.counters().send_dropped == 0U);
    CHECK(network->stray == 0U);
    CHECK_FALSE(network->app.state(handle).closed);
}

TEST_CASE("QUIC client: a connection moves from a direct path to a relayed one and back, each path taking its "
          "socket's sizes: the whole datagram searched directly, the header's room relayed, searched by the relay's "
          "probes only through a server that took DONT-FRAGMENT",
          "[net][net-reach][quic-client][relayed-quic][client-migration]")
{
    // A host with a relay writes every datagram behind ChannelData's room, so the move's path validation leaves on
    // whichever path it names (decision S92.4), and each path starts with its socket's sizes (QuicPathLimits).
    const bool dont_fragment = GENERATE(false, true);
    INFO("the TURN server took DONT-FRAGMENT: " << dont_fragment);
    Identity identity;
    TurnStandIn relay;
    relay.probe_bytes = dont_fragment ? 1400U : 0U;
    QuicClientConfig config = sharing(client_config(identity, QuicVersion::V1, {}), &relay);
    config.send_slots = 2U; // a slot each: one datagram waiting holds a socket back
    auto network = std::make_unique<Network>(identity, Setup{}, config, 1U, 2U, &relay);
    network->client.relay_paths(relay);
    network->client_socket.offers.dont_fragment = true;
    network->moved_socket.offers.dont_fragment = true;
    const QuicHandle handle = network->connect(0U, 9U);
    REQUIRE(handle.valid());
    const auto searched = [&]
    {
        const QuicConnection& connection = network->live(handle);
        return connection.confirmed() && connection.path_mtu().state() == QuicPmtuState::SearchComplete;
    };
    // The direct path's search reaches the whole datagram: the header's room is beside it in the queue's slot.
    REQUIRE(network->run_until(searched));
    CHECK(network->live(handle).path_mtu().size() == kQuicDefaultMaxDatagram);
    CHECK(network->client.counters().relayed == 0U);

    // The relayed path probed first, its data staying direct (RFC 9000 section 9.1): the validation leaves on the
    // relayed socket though the active path is direct. While the TURN server's 5-tuple's socket is held back the
    // probe's resends wait for it, written into no other socket's room.
    network->stuck[1] = true;
    REQUIRE(network->run_until(
        [&]
        { return network->client.probe_path(handle, kFirstRelayedSocket, network->now) == QuicMigration::Started; }));
    const u64 until = network->now + (1500U * kMs);
    REQUIRE(network->run_until([&] { return network->now >= until; }));
    CHECK(network->client.queued(1U) == 1U);
    CHECK(network->client.counters().send_dropped == 0U);
    network->stuck[1] = false;
    // Both ends prove it: the client its relayed socket's path, the server the relayed address (its own challenge).
    const auto proven = [](const QuicPaths& paths, auto match)
    {
        bool found = false;
        for (usize index = 0U; index < kQuicMaxPaths; ++index)
        {
            found = found || (paths.used(index) && match(paths.path(index)) && paths.validated(index));
        }
        return found;
    };
    REQUIRE(network->run_until(
        [&]
        {
            const QuicConnection& served = network->served(0U, network->server(0U).app.last);
            return proven(network->live(handle).paths(),
                          [](const QuicPath& path) { return path.socket == kFirstRelayedSocket; }) &&
                   proven(served.paths(), [](const QuicPath& path) { return path.peer == kRelayedAt; });
        }));
    CHECK(network->live(handle).path().socket == 0U);
    CHECK(network->relayed_largest != 0U);

    // To the relayed socket: 4 bytes under the slot, at its base; probed only through a server that took
    // DONT-FRAGMENT, each probe the relay's own (decision S92.2), never ChannelData. The stand-in's relay loses every
    // probe, so that search ends at the base, the connection's data unharmed.
    const usize relay_probes = relay.probes;
    const usize relay_wrapped = relay.wrapped;
    const auto moved_to = [&](u32 socket, const Endpoint& seen)
    {
        REQUIRE(network->run_until(
            [&] { return network->client.migrate(handle, socket, network->now) == QuicMigration::Started; }));
        network->live(handle).ping();
        network->wake(handle);
        return network->run_until(
            [&]
            {
                const QuicPaths& paths = network->live(handle).paths();
                const QuicConnection& served = network->served(0U, network->server(0U).app.last);
                return paths.path(paths.active()).socket == socket && paths.validated(paths.active()) &&
                       paths.fallback() == kQuicNoPath && served.path().peer == seen;
            });
    };
    const u64 probes_direct = network->live(handle).counters().path_probes;
    CHECK(probes_direct != 0U);
    REQUIRE(moved_to(kFirstRelayedSocket, kRelayedAt));
    const QuicPathMtu& relayed_mtu = network->live(handle).path_mtu();
    CHECK(relayed_mtu.size() == kQuicPmtuFloor);
    if (dont_fragment)
    {
        CHECK(relayed_mtu.ceiling() == relay.probe_bytes);
        REQUIRE(network->run_until([&] { return relayed_mtu.state() == QuicPmtuState::SearchComplete; }));
        CHECK(relayed_mtu.size() == kQuicPmtuFloor);
        CHECK(relayed_mtu.counters().probes_lost == relayed_mtu.counters().probes_sent);
        CHECK(relayed_mtu.counters().probes_sent != 0U);
        CHECK(relay.probes - relay_probes == network->live(handle).counters().path_probes - probes_direct);
        CHECK(relay.last_probe.size > kQuicPmtuFloor);
        CHECK(relay.last_probe.size <= relay.probe_bytes);
    }
    else
    {
        CHECK(relayed_mtu.state() == QuicPmtuState::Disabled);
        CHECK(relayed_mtu.ceiling() == kQuicDefaultMaxDatagram - kRelayHeaderBytes);
        CHECK(relay.probes == relay_probes);
    }
    CHECK(relay.wrapped > relay_wrapped);
    const u64 probes = network->live(handle).counters().path_probes;
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    const auto answered = [&]
    {
        const u64 before = network->live(handle).counters().datagrams_received;
        network->live(handle).ping();
        network->wake(handle);
        return network->run_until([&] { return network->live(handle).counters().datagrams_received > before; });
    };
    for (usize ping = 0U; ping < 3U; ++ping)
    {
        CHECK(answered());
    }
    CHECK(network->live(handle).counters().path_probes == probes);
    CHECK(network->client.counters().relayed == relay.wrapped);
    CHECK(relay.wrapped != 0U);
    CHECK(network->relayed_largest != 0U);
    CHECK(network->relayed_largest <= kQuicDefaultMaxDatagram);

    // Back to the direct socket: its search, and the whole datagram, again.
    REQUIRE(moved_to(0U, kClientAt));
    REQUIRE(network->run_until(searched));
    CHECK(network->live(handle).path_mtu().size() == kQuicDefaultMaxDatagram);
    CHECK(network->live(handle).counters().path_probes > probes);
    CHECK(answered());
    CHECK(network->client.counters().relay_dropped == 0U);
    CHECK(network->client.counters().send_dropped == 0U);
    CHECK(relay.dropped == 0U);
    CHECK(network->stray == 0U);
    CHECK(network->live(handle).counters().path_failures == 0U);
    CHECK_FALSE(network->app.state(handle).closed);
}

TEST_CASE("QUIC client: a relayed path searches by probes its relay sends apart through a server that took "
          "DONT-FRAGMENT, and a Packet Too Big report on the server's leg quoting one, or ChannelData, is its "
          "connection's",
          "[net][net-reach][quic-client][relayed-quic][net-path]")
{
    // Sockets that cannot set DF: a probe the client's own leg may fragment proves nothing (RFC 8899 section 3).
    const bool host_df = GENERATE(true, false);
    INFO("the host's sockets set DF: " << host_df);
    Identity identity;
    TurnStandIn relay;
    relay.probe_bytes = 1400U;
    QuicClientConfig config = sharing(client_config(identity, QuicVersion::V1, {}), &relay);
    auto network = std::make_unique<Network>(identity, Setup{}, config, 1U, 2U, &relay);
    network->client.relay_paths(relay);
    network->client_socket.offers.dont_fragment = host_df;
    network->moved_socket.offers.dont_fragment = host_df;
    QuicClientConnect request;
    request.server = server_at(0U);
    request.socket = kFirstRelayedSocket;
    const QuicHandle handle = network->client.connect(request, network->now);
    REQUIRE(handle.valid());
    network->app.begin(handle, 9U);
    network->wake(handle);
    if (!host_df)
    {
        REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
        const QuicConnection& connection = network->live(handle);
        CHECK(connection.path().socket == kFirstRelayedSocket);
        CHECK(connection.path_mtu().state() == QuicPmtuState::Disabled);
        CHECK(connection.counters().path_probes == 0U);
        CHECK(relay.probes == 0U);
        CHECK(relay.wrapped != 0U);
        return;
    }
    // The first probe tries the most a probe through the relay may carry (RelayRoute::probe_bytes), and is lost.
    REQUIRE(network->run_until([&] { return relay.probes == 1U; }));
    QuicConnection& connection = network->live(handle);
    CHECK(connection.path().socket == kFirstRelayedSocket);
    CHECK(connection.path_mtu().ceiling() == 1400U);
    CHECK(relay.last_probe.size == 1400U);
    CHECK(relay.wrapped != 0U); // its data is ChannelData

    // The hop under the server's leg carries 1420 bytes: the report quotes the probe's Send indication (1440 bytes
    // and more), cut after the packet's first bytes as an ICMP message may be.
    u8 indication[1536] = {};
    StunWriter writer(Span<u8>(indication), crd::net::iana::kStunMethodSend, StunClass::Indication, StunId{});
    static_cast<void>(writer.add_address(crd::net::iana::kStunAttributeXorPeerAddress, server_at(0U), true));
    static_cast<void>(writer.add(crd::net::iana::kStunAttributeData, relay.last_probe.view()));
    static_cast<void>(writer.add(crd::net::iana::kStunAttributeDontFragment, {}));
    REQUIRE(writer.ok());
    const usize header = 20U + 12U + 4U; // the STUN header, an IPv4 XOR-PEER-ADDRESS, DATA's header
    const usize cid = connection.peer_cid().size();
    Datagram quote;
    quote.size = header + 1U + cid + 4U;
    std::memcpy(quote.bytes, writer.bytes().data(), quote.size);
    const auto report = [&](VirtualSocket& socket, const Datagram& quoted, const Endpoint& from, u32 limit)
    {
        socket.deliver(quoted, from, Ecn::NotEct, limit);
        static_cast<void>(network->client_loop.poll());
    };
    // From another address than the 5-tuple's server, and on the socket holding no allocation: as they came, which no
    // connection takes. Under what a Send indication puts around a datagram: no limit is left.
    report(network->moved_socket, quote, server_at(0U), 1420U);
    report(network->client_socket, quote, kTurnAt, 1420U);
    report(network->moved_socket, quote, kTurnAt, static_cast<u32>(kTurnSendIndicationBytes));
    CHECK(network->client_loop.counters().relayed_too_big == 0U);
    CHECK(network->client.counters().too_big_refused == 3U);
    report(network->moved_socket, quote, kTurnAt, 1420U);
    CHECK(network->client_loop.counters().relayed_too_big == 1U);
    CHECK(network->client.counters().too_big == 1U);
    CHECK(connection.path_mtu().counters().hints == 1U);
    // The search goes on under the limit less a Send indication's most.
    REQUIRE(network->run_until([&] { return relay.probes == 2U; }));
    CHECK(relay.last_probe.size <= 1420U - kTurnSendIndicationBytes);
    CHECK(relay.last_probe.size > kQuicPmtuFloor);

    // A datagram of the connection's as ChannelData, quoted whole; then with its tag guessed wrong.
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    connection.ping();
    network->client.wake(handle);
    static_cast<void>(network->client_loop.poll());
    Datagram channel;
    for (usize index = 0U; index < network->moved_socket.sent_count; ++index)
    {
        const VirtualSocket::Outbound& out = network->moved_socket.sent[index];
        TurnChannelData data;
        if (out.peer == kTurnAt && turn_read_channel_data(out.datagram.view(), data) && data.data.size() > 1U + cid &&
            (data.data[0] & 0x80U) == 0U)
        {
            channel = out.datagram;
        }
    }
    network->moved_socket.sent_count = 0U; // lost: it stays unacknowledged
    REQUIRE(channel.size != 0U);
    Datagram forged = channel;
    forged.bytes[kRelayHeaderBytes + 1U + cid] ^= 0x01U;
    report(network->moved_socket, forged, kTurnAt, 1200U);
    CHECK(network->client_loop.counters().relayed_too_big == 2U);
    CHECK(network->client.counters().too_big == 1U);
    CHECK(network->client.counters().too_big_refused == 4U);
    report(network->moved_socket, channel, kTurnAt, 1200U);
    CHECK(network->client_loop.counters().relayed_too_big == 3U);
    CHECK(network->client.counters().too_big == 2U);
    // A ping fits any limit QUIC takes: matched, and the search finds the report inconsistent.
    CHECK(connection.path_mtu().counters().hints_ignored == 1U);
    CHECK(network->client.counters().relay_dropped == 0U);
    CHECK(relay.dropped == 0U);
}

TEST_CASE("QUIC client: serial moves among the host's sockets each reach the server, back to the first",
          "[net][net-path][quic-client][client-migration]")
{
    Identity identity;
    auto network = std::make_unique<Network>(identity, Setup{}, client_config(identity, QuicVersion::V1, {}), 1U, 2U);
    hostile(*network, 21U);
    const QuicHandle handle = network->connect(0U, 8U);
    REQUIRE(network->run_until([&] { return network->live(handle).confirmed(); }));
    for (u32 move = 0U; move < 4U; ++move)
    {
        const u32 socket = (move % 2U == 0U) ? 1U : 0U;
        const Endpoint& address = (socket == 1U) ? kClientMovedAt : kClientAt;
        INFO("move " << move);
        // The next move needs an ID the server issued once the last one retired; it is asked again until one comes.
        REQUIRE(network->run_until(
            [&] { return network->client.migrate(handle, socket, network->now) == QuicMigration::Started; }));
        network->live(handle).ping();
        network->wake(handle);
        REQUIRE(network->run_until(
            [&]
            {
                const QuicConnection& served = network->served(0U, network->server(0U).app.last);
                return served.path().peer == address && network->live(handle).paths().fallback() == kQuicNoPath;
            }));
        CHECK(network->live(handle).path().socket == socket);
    }
    REQUIRE(network->run_until([&] { return network->app.echoed(handle); }));
    CHECK(network->live(handle).counters().path_failures == 0U);
}

TEST_CASE("QUIC client: a client host moves its connection to a second real UDP socket over the host's loopback",
          "[net][net-path][quic-client][client-migration]")
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    SocketError error = SocketError::Failed;
    UdpSocket server_socket = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket first = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket second = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    DatagramSocket* const both[] = {&first, &second};
    RealHosts hosts(server_socket, SocketSet(ConstSpan<DatagramSocket*>(both)));

    QuicClientConnect request;
    request.server = server_socket.local_endpoint();
    const QuicHandle handle = hosts.client.connect(request, hosts.clock.monotonic_ns());
    hosts.app.begin(handle, 10U);
    REQUIRE(hosts.serve_until(
        [&]
        {
            const QuicConnection* const connection = hosts.client.connection(handle);
            return connection != nullptr && connection->confirmed();
        },
        10U));
    REQUIRE(hosts.client.migrate(handle, 1U, hosts.clock.monotonic_ns()) == QuicMigration::Started);
    CHECK(hosts.serve_until(
        [&]
        {
            const QuicConnection* const served = hosts.server.connection(hosts.echo.last);
            return hosts.app.echoed(handle) && served != nullptr && served->path().peer == second.local_endpoint();
        },
        10U));
    const QuicConnection* const connection = hosts.client.connection(handle);
    REQUIRE(connection != nullptr);
    CHECK(connection->path().socket == 1U);
    CHECK(connection->counters().path_validations != 0U);
}

TEST_CASE("QUIC hosts: a client follows its server's preferred address to the server's second real UDP socket over "
          "the host's loopback, and the server moves there once it has validated the client's path",
          "[net][net-path][quic-client][preferred-address]")
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
    SocketError error = SocketError::Failed;
    UdpSocket first = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket preferred = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client_socket = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    DatagramSocket* const both[] = {&first, &preferred};
    RealHosts hosts(SocketSet(ConstSpan<DatagramSocket*>(both)), client_socket, preferred.local_endpoint());

    QuicClientConnect request;
    request.server = first.local_endpoint();
    const QuicHandle handle = hosts.client.connect(request, hosts.clock.monotonic_ns());
    hosts.app.begin(handle, 10U);
    const auto moved = [&]
    {
        const QuicConnection* const connection = hosts.client.connection(handle);
        const QuicConnection* const served = hosts.server.connection(hosts.echo.last);
        return hosts.app.echoed(handle) && connection != nullptr && served != nullptr &&
               connection->on_preferred_address() && served->on_preferred_address();
    };
    REQUIRE(hosts.serve_until(moved, 10U));
    QuicConnection& connection = *hosts.client.connection(handle);
    const QuicConnection& served = *hosts.server.connection(hosts.echo.last);
    CHECK(connection.path() == QuicPath{0U, preferred.local_endpoint()});
    CHECK(served.path() == QuicPath{1U, client_socket.local_endpoint()});
    CHECK(served.paths().validated(served.paths().active()));
    CHECK(connection.counters().path_failures == 0U);
    // Once the server's datagrams come from there, the client forgets the server's first address.
    const QuicPath left{0U, first.local_endpoint()};
    REQUIRE(hosts.serve_until(
        [&]
        {
            connection.ping();
            hosts.client.wake(handle);
            return connection.paths().find(left) == kQuicNoPath;
        },
        10U));
}

#if CRD_OS_LINUX
TEST_CASE("QUIC hosts: a router's real Packet Too Big messages find each direction's path MTU without a black hole",
          "[.netns]")
{
    RouterPath& path = RouterPath::get();
    const bool v6 = GENERATE(false, true);
    INFO("IPv6 " << v6);
    UdpSocket server_socket = path.open(RouterPath::Far, v6);
    UdpSocket client_socket = path.open(RouterPath::Near, v6);
    RealHosts hosts(server_socket, client_socket);
    QuicClientConnect request;
    request.server = server_socket.local_endpoint();
    const QuicHandle handle = hosts.client.connect(request, hosts.clock.monotonic_ns());
    hosts.app.begin(handle, 21U);
    QuicConnection* client = nullptr;
    QuicConnection* server = nullptr;
    const auto searched = [&]
    {
        client = hosts.client.connection(handle);
        server = hosts.echo.accepted != 0U ? hosts.server.connection(hosts.echo.last) : nullptr;
        return hosts.app.echoed(handle) && client != nullptr && server != nullptr &&
               client->path_mtu().state() == QuicPmtuState::SearchComplete &&
               server->path_mtu().state() == QuicPmtuState::SearchComplete;
    };
    const bool done = hosts.serve_until(searched, 30U);
    REQUIRE(client != nullptr);
    REQUIRE(server != nullptr);
    INFO("echoed " << hosts.app.echoed(handle) << "; client " << static_cast<u32>(client->path_mtu().state()) << " at "
                   << client->path_mtu().size() << ", server " << static_cast<u32>(server->path_mtu().state()) << " at "
                   << server->path_mtu().size());
    REQUIRE(done);
    // Toward the far host the router's hop carries 1280 bytes, which its reports name; back, the 1500-byte links.
    CHECK(client->path_mtu().size() == RouterPath::kHopMtu - (v6 ? 48U : 28U));
    CHECK(server->path_mtu().size() == RouterPath::kLinkMtu - (v6 ? 48U : 28U));
    CHECK(client->path_mtu().counters().hints >= 1U);
    CHECK(server->path_mtu().counters().hints == 0U);
    for (const QuicConnection* const end : {client, server})
    {
        CHECK(end->path_mtu().counters().black_holes == 0U);
    }
    CHECK(hosts.client_loop.counters().too_big >= 1U);
    CHECK(hosts.client.counters().too_big == hosts.client_loop.counters().too_big);
    CHECK(hosts.client.counters().too_big_refused == 0U);
}

TEST_CASE("QUIC hosts: a router's real Packet Too Big on the leg from a relaying client to its TURN server is its "
          "relayed connection's, whose search ends at the largest probe that leg carries, in every family",
          "[.netns]")
{
    // The client relays from the near host through a TURN server on the far host, the router's hop toward it carrying
    // kHopMtu bytes; QUIC's server is on the far host too, so the relay's leg to it and every datagram back cross
    // links of 1500 bytes. Each arm: the client's leg to the TURN server, the relayed address's (and so QUIC's
    // server's) family, and whether the server took DONT-FRAGMENT.
    struct Arm
    {
        bool v6_leg;
        bool v6_peer;
        bool dont_fragment;
    };
    constexpr Arm arms[] = {{false, false, true}, {false, true, true}, {true, true, true}, {true, true, false}};
    const Arm arm = arms[GENERATE(0U, 1U, 2U, 3U)];
    INFO("IPv6 leg " << arm.v6_leg << ", IPv6 peer " << arm.v6_peer << ", DONT-FRAGMENT " << arm.dont_fragment);
    RouterPath& path = RouterPath::get();
    UdpSocket server_socket = path.open(RouterPath::Far, arm.v6_peer);
    UdpSocket client_socket = path.open(RouterPath::Near, arm.v6_leg);
    const IpAddress& server_address = server_socket.local_endpoint().address;
    const auto at_far = [&path](const auto& work)
    {
        path.inside(RouterPath::Far, work);
    };
    RelayedWorld world(server_socket, client_socket, RouterPath::at(RouterPath::Far, arm.v6_leg, 0U), server_address,
                       IpPrefix{server_address, arm.v6_peer ? u8{128U} : u8{32U}}, false, arm.dont_fragment, at_far);
    RealHosts& hosts = world.hosts;
    Endpoint base;
    Endpoint remote;
    REQUIRE(world.client_agent->selected(base, remote));
    CHECK(remote == server_socket.local_endpoint());
    const crd::isize socket = world.client_ice.socket_of(base);
    REQUIRE(socket >= 0);
    REQUIRE(is_relayed_socket(static_cast<u32>(socket)));
    const TurnClient* const turn = world.client_ice.relay()->client(base);
    REQUIRE(turn != nullptr);
    REQUIRE(turn->dont_fragment() == arm.dont_fragment);

    QuicClientConnect request;
    request.server = remote;
    request.socket = static_cast<u32>(socket);
    const QuicHandle handle = hosts.client.connect(request, world.clock.monotonic_ns());
    REQUIRE(handle.valid());
    hosts.app.begin(handle, 21U);
    QuicConnection* connection = nullptr;
    // The reports QUIC refused while the relayed socket's channel was not yet bound: its datagrams went as Send
    // indications then, and an IPv6 leg's 1280 bytes do not hold one of a 1200-byte Initial, which QUIC's PTO resends,
    // by then as ChannelData (S92 decision 1).
    u64 refused_unbound = 0U;
    const QuicPmtuState settled = arm.dont_fragment ? QuicPmtuState::SearchComplete : QuicPmtuState::Disabled;
    const bool done = world.serve_until(
        [&]
        {
            if (world.relaying_ice().counters().relayed_wrapped == 0U)
            {
                refused_unbound = hosts.client.counters().too_big_refused;
            }
            connection = hosts.client.connection(handle);
            return hosts.app.echoed(handle) && connection != nullptr && connection->path_mtu().state() == settled;
        },
        30U);
    REQUIRE(connection != nullptr);
    const QuicPathMtu& found = connection->path_mtu();
    INFO("echoed " << hosts.app.echoed(handle) << "; state " << static_cast<u32>(found.state()) << " at "
                   << found.size() << ", hints " << found.counters().hints << ", ignored "
                   << found.counters().hints_ignored << ", probes " << connection->counters().path_probes);
    REQUIRE(done);
    // The hop's reports quote the probes' Send indications, and each is the relayed connection's: its limit is the
    // largest probe whose indication toward the peer's family fits what the leg carries (the hop less the IP and UDP
    // headers): 20 + 12 (an IPv6 peer: 24) + 4 + 4 bytes around DATA, padded to 4 bytes, no FINGERPRINT.
    const usize leg = RouterPath::kHopMtu - (arm.v6_leg ? 48U : 28U);
    const usize room = (leg - (arm.v6_peer ? 52U : 40U)) & ~usize{3U};
    CHECK(turn->indication_room(server_address.family, leg) == room);
    CHECK(hosts.client.counters().too_big + hosts.client.counters().too_big_refused ==
          hosts.client_loop.counters().relayed_too_big);
    // Once ChannelData carries the connection, every report quotes one of its packets on the path.
    CHECK(hosts.client.counters().too_big_refused == refused_unbound);
    CHECK(found.counters().black_holes == 0U);
    CHECK(world.relaying_ice().counters().relayed_probes == connection->counters().path_probes);
    if (!arm.v6_leg)
    {
        // An IPv4 leg's 1252 bytes hold every Send indication of the handshake. The first report from the hop sets
        // the search's limit, at the peer's family's room (an IPv6 peer's at the base, where the search ends), which
        // the next probe proves: no later probe draws a report.
        CHECK(refused_unbound == 0U);
        CHECK(found.counters().hints == 1U);
        CHECK(found.counters().hints_ignored == 0U);
        CHECK(found.size() == room);
        CHECK(room == (arm.v6_peer ? kQuicPmtuFloor : 1212U));
    }
    else if (arm.dont_fragment)
    {
        // An IPv6 leg is sure of 1280 bytes, which no probe's indication above QUIC's floor fits: the search starts
        // from the floor, each report is under it and ignored, and the search ends there.
        CHECK(room < kQuicPmtuFloor);
        CHECK(hosts.client_loop.counters().relayed_too_big >= 1U);
        CHECK(found.counters().hints == 0U);
        CHECK(found.counters().hints_ignored >= 1U);
        CHECK(found.size() == kQuicPmtuFloor);
    }
    else
    {
        // Without DONT-FRAGMENT nothing is probed: the base is what both legs carry, ChannelData of 1228 bytes filling
        // the IPv6 leg's 1232, and no datagram of the connection's draws a report once its channel is bound.
        CHECK(connection->counters().path_probes == 0U);
        CHECK(found.size() == kQuicIpv6BaseDatagram - kRelayHeaderBytes);
        CHECK(hosts.client.counters().too_big == 0U);
    }
}
#endif
