#pragma once

// crd-net -- what the two QUIC hosts share, the server (quic_server.hpp) and the client (quic_client.hpp): the
// connections behind an I/O loop (4.2a; contract: docs/design/network-foundation.md#quic-client). Sources: RFC 9000
// sections 9 and 10.3.
//
//   pool      a fixed pool of connections with a free list. A handle carries its slot's generation, so a stale one
//             finds nothing. The connections' storage holds one more than the pool: the spare, where a connection is
//             built before it goes live, and where a client's successor is built while its predecessor still stands
//             (after Version Negotiation), so a refused successor leaves the predecessor to be reported.
//   route     a connection takes the datagrams routed to it from any address, on any of the host's sockets (its
//             SocketSet), as arriving on that path, and the host's peer address follows the connection's path
//             (QuicConnection::path(), section 9: a server follows its client's migration or NAT rebinding once the
//             path validates, a client drops datagrams from an unknown server address or on a socket it never
//             probed, a server those on any socket but its path's and its preferred address's until it moved there,
//             section 9.6). Each datagram goes on the path the connection named (sent_path()), by its socket; one
//             naming a socket the set lacks is dropped and counted. A keyed server's slot opened with no peer takes
//             the address of the first packet that opens (S55).
//   features  ECN and path MTU discovery run only where every socket of the set offers them (SocketSet::features),
//             so a connection that moves to another socket keeps what it was built with.
//   service   a connection that received, whose timer is due or that the application woke is served in on_timers,
//             once per turn: its timeout, the host's service (the application's turn), then its datagrams into the
//             host's SendQueue until it has none or the host is busy (served again within `send_retry_ns`). It writes
//             only for the sockets the queue admits (SendQueue's shares), so a stalled socket's backlog holds back no
//             path on another. The deadlines are a binary min-heap, so a turn costs O(log n) per connection served,
//             never a scan.
//   reset     a short header for no connection is looked up by its last 16 bytes among every connection's live peer
//             tokens, a table under a secret SipHash key whose walk says nothing of a token's value, and checked as a
//             stateless reset by the connection the token belongs to, in constant time and only from that
//             connection's peer address (sections 10.3.1 and 21.11).
//   close     a Closed connection is reported (QuicHostEvents::on_closed), destroyed (its IDs leave the table) and
//             its slot reused under a new generation.
//   memory    the pool, the heap and the send queue come from the injected allocator at construction; a connection's
//             own buffers come from it when the connection is built, so a host bounds them with its allocator.
//             Routing and serving allocate nothing.
//   threads   the loop's thread: the events, wake() and connection() too.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/crypto/quic.hpp>
#include <crd/net/connection_table.hpp>
#include <crd/net/deadline_heap.hpp>
#include <crd/net/host_handle.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/quic_connection.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
// The peer tokens a connection can have live per path ID it keeps open: one per peer ID it holds there.
inline constexpr u32 kQuicHostTokensPerPath = static_cast<u32>(kQuicMaxPeerConnectionIds);

// The application's side of either host, called on the loop's thread.
class QuicHostEvents
{
public:
    virtual ~QuicHostEvents() = default;
    // The connection received, timed out or was woken: the application reads and writes its streams and datagrams;
    // what it writes is sent right after.
    virtual void on_service(QuicHandle handle, QuicConnection& connection, u64 now_ns) noexcept = 0;
    // The connection is Closed and is destroyed after this call.
    virtual void on_closed(QuicHandle handle, const QuicConnection& connection) noexcept = 0;

protected:
    QuicHostEvents() = default;
    QuicHostEvents(const QuicHostEvents&) = default;
    QuicHostEvents(QuicHostEvents&&) noexcept = default;
    QuicHostEvents& operator=(const QuicHostEvents&) = default;
    QuicHostEvents& operator=(QuicHostEvents&&) noexcept = default;
};

// What a host's configuration gives the pool.
struct QuicHostLimits
{
    u32 connections = 0U;      // live connections at most (1 to kQuicMaxHostConnections)
    u32 send_slots = 0U;       // datagrams waiting for the host at most
    usize datagram_bytes = 0U; // the largest datagram a connection sends, at most 65504 (16 bytes of room before it)
    // The largest datagram the loop reads whole (IoLoopConfig::slot_bytes), 1200 to 65527: every connection
    // advertises at most this as its max_udp_payload_size (RFC 9000 section 18.2), so no peer sends one the loop drops.
    u32 receive_bytes = 0U;
    u64 send_retry_ns = 0U;    // a connection the busy host held back is served again within this
    // The path IDs a connection keeps open at once (RFC 10069), 1 to kQuicMaxPaths: every connection's
    // initial_max_path_id is kept below it, and the host watches that many path IDs' peer tokens per connection.
    u32 path_ids = 1U;
};

// The path IDs a connection of `parameters` keeps open at once: 1 + its initial_max_path_id when it offers
// multipath (QuicHostLimits::path_ids; past kQuicMaxPaths for a limit QuicConnectionConfig refuses).
[[nodiscard]] constexpr u32 quic_path_ids(const QuicTransportParameters& parameters) noexcept
{
    const u64 limit = (parameters.initial_max_path_id < kQuicMaxPaths) ? parameters.initial_max_path_id : kQuicMaxPaths;
    return parameters.has_initial_max_path_id ? static_cast<u32>(limit) + 1U : 1U;
}

struct QuicHostCounters
{
    u64 closed = 0U;
    u64 foreign_path = 0U;    // datagrams routed to a connection on a path other than its active one
    u64 peer_resets = 0U;     // a peer's stateless reset ended a connection
    u64 too_big = 0U;         // Packet Too Big reports a connection to their address matched (on_too_big)
    u64 too_big_refused = 0U; // and those none did: forged, stale or for a packet already acknowledged
    u64 datagrams_sent = 0U;
    u64 send_dropped = 0U;    // datagrams the host refused for good
    u64 guarded = 0U;         // connections an ICE pair carried when their first datagram left (guard_paths)
    u64 consent_refused = 0U; // datagrams of a guarded connection dropped on a path without consent (guard_paths)
    u64 relayed = 0U;         // datagrams on relayed paths queued as ChannelData (relay_paths)
    u64 relay_dropped = 0U;   // and those no relay took: none stands under the socket
};

class QuicHost : public IngressHandler, private QuicPathLimits
{
public:
    ~QuicHost() override;
    QuicHost(const QuicHost&) = delete;
    QuicHost& operator=(const QuicHost&) = delete;
    QuicHost(QuicHost&&) = delete;
    QuicHost& operator=(QuicHost&&) = delete;

    void on_route(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns) noexcept final;
    [[nodiscard]] bool on_unrouted(const IngressDecision& decision, const ReceivedDatagram& datagram,
                                   u64 now_ns) noexcept final;
    // Offered to each connection whose peer is the report's address until one matches its quote.
    void on_too_big(const ReceivedDatagram& report, u64 now_ns) noexcept final;
    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept final;

    // The live connection `handle` names; null for a stale or unknown handle.
    [[nodiscard]] QuicConnection* connection(QuicHandle handle) noexcept;
    // Serves the connection in the next turn (the application wrote to it outside on_service).
    void wake(QuicHandle handle) noexcept;
    // RFC 7675 section 5.1 in the host (`consent`, the loop's IceHost, outlives the host): a connection whose path an
    // ICE pair carries when its first datagram leaves is guarded for its life, and from then on a datagram of it leaves
    // only on a path `consent` grants; any other, its close and its probes included, is dropped and counted as the
    // path would drop it, so no byte reaches a peer that withdrew consent. Any other connection keeps QUIC's own
    // rules. The loop's stateless answers (resets, Version Negotiation, Retry) and a server's refusals
    // stay outside: each answers its address's own datagram and is never larger (RFC 9000 sections 8.1 and 10.3).
    void guard_paths(const PathConsent& consent) noexcept { m_consent = &consent; }
    // The relayed sockets of the loop's IceHost (`relay` outlives the host; S92): a path on a relayed socket
    // (kFirstRelayedSocket on) is a TURN allocation's, its datagrams ChannelData to its server by the set's socket
    // under it, written behind kRelayHeaderBytes of room in place (a Send indication of the relay's own until the
    // channel is bound). A path on one writes 4 bytes less (its largest datagram cut by the header), starts at what
    // both legs carry and probes only through a server that took DONT-FRAGMENT, each probe a Send indication carrying
    // it (QuicPathLimits, PathRelay::probe, decision S92.2), and a connection built on one advertises
    // max_udp_payload_size cut by the header. Every datagram of a host with a relay is written behind 16 bytes of
    // room, the header in its last 4 (the queue's slots hold it beside the largest datagram, so a direct path keeps its
    // whole size), so a connection moves between a direct and a relayed path with each path's sizes (an ICE restart's
    // move, decision S92.4).
    void relay_paths(PathRelay& relay) noexcept { m_relay = &relay; }

    [[nodiscard]] u32 live() const noexcept { return m_live; }
    // The sockets of the host's set: a connection's paths name sockets 0 to sockets() - 1, each open (a free slot
    // carries no path until it opens: S84 decision 7), or a relayed socket where an allocation stands (relay_paths).
    [[nodiscard]] u32 sockets() const noexcept { return m_sockets.size(); }
    [[nodiscard]] bool socket_open(u32 socket) const noexcept;
    // The datagrams waiting in the host's queue, all of them or socket `socket`'s.
    [[nodiscard]] u32 queued() const noexcept { return m_queue.queued(); }
    [[nodiscard]] u32 queued(u32 socket) const noexcept { return m_queue.queued(socket); }
    // The peer tokens the host matches stateless resets against (diagnostics and tests).
    [[nodiscard]] u32 live_tokens() const noexcept { return m_peer_tokens.size(); }

protected:
    // `sockets` are the loop's, `routes` its table, `reset` derives the stateless reset tokens of the IDs the host
    // issues; they and `events` outlive the host. Nothing is allocated before open_pool().
    QuicHost(memory::IAllocator& allocator, const SocketSet& sockets, ConnectionIdTable& routes,
             const crypto::QuicResetKey& reset, QuicHostEvents& events, const QuicHostLimits& limits) noexcept;

    // Allocates the pool (a derived host's constructor calls it once its own checks passed); false, holding nothing,
    // when the limits are out of range, the socket set is empty, the table or queue is not ready, or the allocator
    // refused.
    [[nodiscard]] bool open_pool() noexcept;
    [[nodiscard]] bool pool_open() const noexcept { return m_slots != nullptr; }
    [[nodiscard]] memory::IAllocator& allocator() noexcept { return m_allocator; }

    // The slot a new connection takes; kNoConnection when every one is in use.
    [[nodiscard]] u32 free_slot() const noexcept { return m_free; }
    // The routed IDs of slot `index`: a new connection issues its sequence 0 through them before it starts.
    [[nodiscard]] QuicRoutedIds& ids(u32 index) noexcept { return m_ids[index]; }
    // Opens a keyed connection (QuicConnection::open_keyed, the handshake of `config` dropped) to `peer` in a free
    // slot, its sequence 0 ID routed first; an invalid handle when the pool is full, that ID cannot be routed or the
    // connection refuses it. A `peer` of port 0 stays unbound until a packet that opens names it. `start.secret` is
    // zeroed in every case.
    [[nodiscard]] QuicHandle start_keyed(QuicConnectionConfig config, const Endpoint& peer, const QuicKeyedStart& start,
                                         u64 now_ns) noexcept;
    // Builds a connection of `config` on `path` for slot `index` in the spare storage, its further IDs routed to the
    // slot and a non-empty entropy seed varied by the count of connections built (a deterministic run stays
    // deterministic without two connections drawing alike), its codepoint and path MTU discovery as the socket set
    // allows and an IPv6 peer's base size; null, destroying it, when it is not ready.
    [[nodiscard]] QuicConnection* build(u32 index, QuicConnectionConfig config, const QuicPath& path) noexcept;
    // Destroys a built connection that went live nowhere.
    void discard(QuicConnection& connection) noexcept;
    // A built connection of the free slot `index` goes live on its path and is served now.
    void enlist(u32 index, QuicConnection& connection, u64 now_ns) noexcept;
    // From replace(): slot `index`'s Closed connection is destroyed and `successor`, built for it, takes its place
    // under the same handle and peer, served now.
    void succeed(u32 index, QuicConnection& successor, u64 now_ns) noexcept;

    [[nodiscard]] QuicHandle handle_of(u32 index) const noexcept;
    [[nodiscard]] const Endpoint& peer_of(u32 index) const noexcept;
    // The live connection in `index`; null for none.
    [[nodiscard]] QuicConnection* live_connection(u32 index) noexcept;
    void schedule(u32 index, u64 due_ns) noexcept;
    // Queues one datagram the host writes itself (a server's refusal) through socket `socket`, a relayed one through
    // its relay: room() flushes once when the queue holds that socket back.
    [[nodiscard]] cont::Span<u8> room(u32 socket) noexcept;
    void push(usize bytes, const Endpoint& peer, u32 socket, u64 now_ns) noexcept;
    [[nodiscard]] const QuicHostCounters& host_counters() const noexcept { return m_counters; }
    [[nodiscard]] QuicHostEvents& events() noexcept { return m_events; }

private:
    // Whether a connection's datagrams wait for consent (guard_paths).
    enum class Guard : u8
    {
        Untried,   // not yet asked: no datagram left while the host was guarded
        Free,      // no ICE pair carried its first path
        Consented, // each datagram's path must be granted
    };

    struct Slot
    {
        QuicConnection* connection = nullptr; // live: in `cell`
        QuicConnection* cell = nullptr;       // the storage this slot holds
        Endpoint peer;
        u32 socket = 0U; // the socket of the connection's active path
        u32 generation = 0U;
        u32 next_free = kNoConnection;
        u32 same_peer = kNoConnection; // the next live slot whose bound peer is this one's (m_peer_paths)
        Guard guard = Guard::Untried;
        u32 consent_hint = 0U; // the PathConsent's hint for the connection's datagrams
        RelayHint relay_hint;  // the PathRelay's for its relayed datagrams
    };

    // Serves the connection of slot `index` before its datagrams are sent: the application's turn and what the host
    // adds to it.
    virtual void service(u32 index, QuicConnection& connection, u64 now_ns) noexcept = 0;
    // Slot `index`'s connection is Closed: true when the host replaced it through succeed(), so it is not reported.
    [[nodiscard]] virtual bool replace(u32 index, QuicConnection& connection, u64 now_ns) noexcept;
    // Slot `index`'s connection was reported closed and is destroyed next: the host lets go of what it keeps for it.
    virtual void release(u32 index, const QuicConnection& connection) noexcept;
    // Every turn, after the due connections were served and the queue flushed.
    virtual void after_turn(u64 now_ns) noexcept;

    void serve(u32 index, u64 now_ns) noexcept;
    // The slot's bound peer and socket follow its connection's path.
    void follow_path(u32 index) noexcept;
    // Whether the connection's datagrams are all queued (false: the host is busy and the queue full).
    [[nodiscard]] bool drain(Slot& slot, u64 now_ns) noexcept;
    // Queues `written` bytes a connection wrote on relayed `path` into `room` from `at` (at least kRelayHeaderBytes)
    // as ChannelData, its header just before them; `hint` is the sender's. A path MTU probe (`probe`) the relay sends
    // apart (PathRelay::probe).
    void queue_relayed(cont::Span<u8> room, usize at, usize written, const QuicPath& path, Ecn ecn, bool probe,
                       RelayHint& hint, u64 now_ns) noexcept;
    // The relayed sockets whose set's socket admission holds back in `held` (a relay stands); never a stream route's,
    // whose connection carries what it sends.
    [[nodiscard]] u32 relay_held(u32 held) const noexcept;
    [[nodiscard]] QuicPathSizes limit(const QuicPath& path, const QuicPathSizes& own) const noexcept override;
    void flush() noexcept;
    void reclaim(u32 index, u64 now_ns) noexcept;
    // Slot `index`'s bound peer joins or leaves m_peer_paths (an unbound one, port 0, is in neither).
    void index_peer(u32 index) noexcept;
    void unindex_peer(u32 index) noexcept;

    memory::IAllocator& m_allocator;
    SocketSet m_sockets;
    ConnectionIdTable& m_routes;
    const crypto::QuicResetKey& m_reset;
    QuicHostEvents& m_events;
    QuicHostLimits m_limits;
    const PathConsent* m_consent = nullptr;
    PathRelay* m_relay = nullptr;
    ConnectionIdTable m_peer_tokens; // every connection's live stateless reset tokens to its slot
    ConnectionIdTable m_peer_paths;  // each bound peer address to the first of its slots (Slot::same_peer)
    SendQueue m_queue;
    DeadlineHeap m_heap; // the live connections by their deadlines
    Slot* m_slots = nullptr;
    QuicConnection* m_storage = nullptr; // uninitialised storage for `connections` + 1
    QuicConnection* m_spare = nullptr;   // the cell no slot holds
    QuicRoutedIds* m_ids = nullptr;      // one per slot
    u32* m_due = nullptr; // the slots one turn serves
    u32 m_free = kNoConnection;
    u32 m_live = 0U;
    u64 m_built = 0U;
    QuicHostCounters m_counters;
};

} // namespace crd::net
