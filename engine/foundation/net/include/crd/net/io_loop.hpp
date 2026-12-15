#pragma once

// crd-net -- the transport's I/O loop and its two seams, the clock and the executor (4.2a; contract:
// docs/design/network-foundation.md#ingress).
//
//   clock     the loop reads time only through a TransportClock: HostClock in a process, NET-SIM's virtual clock in a
//             simulation, a test's own in a test. Nothing in the transport reads a host clock. Each receive's
//             datagrams are handed on at a time read after it returned, never older than their arrival: a QUIC
//             connection's receive times and its reading of the peer's rest on it (S73).
//   sockets   a loop serves the sockets of a SocketSet (udp.hpp): each turn reads every socket in order, each datagram
//             naming the one it arrived on (ReceivedDatagram::socket), and a stateless answer leaves by that socket.
//             A closed socket (a free slot, S84 decision 7) is not read: the turn costs it one look until it opens
//             in place, when the loop reads its features and serves it from storage provisioned for it at
//             construction (sockets_opened), or refuses it when that storage cannot hold what it reads
//             (sockets_refused); a socket that closes is a free slot again. A multiplex handler sharing the socket
//             is told each verdict (MultiplexHandler::on_slot).
//   executor  poll() is one bounded turn that never blocks: S0's batched receive (per socket, `batches_per_poll`
//             batches' worth of datagrams, a coalescing socket's trains counted by datagram, so timers run under a
//             flood), S1 to S3 through the Ingress, routed, admitted and early datagrams and short headers for no
//             connection to the handler, the stateless answers sent, the handler's timers. It returns when it next
//             needs to run. Who calls it is the executor: run() on a thread of its own (waiting in
//             SocketSet::wait_readable until that time or a datagram), a game's frame, a job, or NET-SIM stepping
//             virtual time. The transport takes no job system and starts no thread.
//   memory    receive slots and the answer queue (a SendQueue) come from the injected allocator at construction; a
//             turn allocates nothing. A socket that coalesces (SocketFeatures::coalesced_receive) reads into slots of
//             a whole train each, which the loop splits in place: each datagram of a train is handed on as its own,
//             its bytes where the host put them. A socket that lends (SocketFeatures::lent_receive) fills empty slots
//             with buffers of its own, handed on in place and cut to slot_bytes as a slot of that size would cut
//             them, so the loop holds no storage for it. An answer the host cannot take yet (Busy) waits in the
//             queue; when the queue is full, a new answer is dropped and counted (answers are stateless; the client's
//             retransmission asks again).
//   sharing   a socket of IoLoopConfig::multiplexed carries STUN beside QUIC, as ICE's checks and consent share the
//             path QUIC takes (RFC 9443 section 3; contract: docs/design/network-foundation.md#ice-host): each
//             datagram is classed by its first byte before any admission stage reads it, STUN (0 to 3) handed whole to
//             the loop's MultiplexHandler, QUIC (64 to 127, 192 to 255) on as above, anything else (DTLS, RTP, ZRTP,
//             a cleared QUIC bit) dropped and counted. TURN channel data (64 to 79) is told from QUIC only by its
//             source, a TURN server the socket allocated on: only on a socket the handler names as relaying
//             (MultiplexHandler::channel_sockets, read after each of its calls) is a datagram of that range offered
//             to it first (on_channel), so a socket with no allocation pays nothing for the test. The loop refuses
//             a multiplexed socket under a handler that greases the QUIC bit, which RFC 9443 forbids there.
//   relaying  a peer's QUIC that a TURN server relayed (in channel data, or a Data indication before the channel is
//             bound) is unwrapped by the handler in place (RelayedDatagram) and handed on as received on its
//             relayed socket (kFirstRelayedSocket on) from the peer, never offered to the handler again; a stateless
//             answer to it goes back through the relay (MultiplexHandler::path_relay), or is dropped when none stands.
//   threads   a loop runs on one thread at a time; its ingress, table, socket and handler are its own (the server's
//             HandshakeBuckets are shared, ingress.hpp).

#include <crd/core/types.hpp>
#include <crd/net/ingress.hpp>
#include <crd/net/udp.hpp>

#include <atomic>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
class TransportClock
{
public:
    virtual ~TransportClock() = default;
    // Nanoseconds on a clock that never steps back: every timer and rate of the transport.
    [[nodiscard]] virtual u64 monotonic_ns() const noexcept = 0;
    // Seconds since the Unix epoch on the fleet's clock: what address validation tokens carry between servers.
    [[nodiscard]] virtual u64 unix_seconds() const noexcept = 0;

protected:
    TransportClock() = default;
    TransportClock(const TransportClock&) = default;
    TransportClock(TransportClock&&) noexcept = default;
    TransportClock& operator=(const TransportClock&) = default;
    TransportClock& operator=(TransportClock&&) noexcept = default;
};

// The host's clocks: crd-time's TickClock and WallClock.
class HostClock final : public TransportClock
{
public:
    [[nodiscard]] u64 monotonic_ns() const noexcept override;
    [[nodiscard]] u64 unix_seconds() const noexcept override;
};

// What the loop hands on: the connection layer. A datagram's bytes are valid for the call, and the handler may decrypt
// them in place.
class IngressHandler
{
public:
    virtual ~IngressHandler() = default;
    // A datagram S2 routed to `decision.connection`.
    virtual void on_route(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns) noexcept = 0;
    // A client Initial S3 admitted: the handler makes the connection and routes its IDs (the client's original
    // Destination Connection ID among them) through the loop's table.
    virtual void on_admit(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns) noexcept = 0;
    // 0-RTT for no connection (IngressAction::Early): the handler may hold it until its Initial creates the
    // connection (RFC 9000 section 5.2.2), or drop it.
    virtual void on_early(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns) noexcept = 0;
    // A short header for no connection, before the ingress's stateless reset answers it, or one too short to be a
    // packet: true when it was a peer's stateless reset ending one of the handler's connections (RFC 9000 section
    // 10.3.1), which is not answered.
    [[nodiscard]] virtual bool on_unrouted(const IngressDecision& decision, const ReceivedDatagram& datagram,
                                           u64 now_ns) noexcept = 0;
    // The socket's report that a datagram sent to `report.peer` was too big for a hop (ReceivedDatagram::too_big),
    // which no admission stage reads: the handler matches it to its connections or drops it (the default).
    virtual void on_too_big(const ReceivedDatagram& report, u64 now_ns) noexcept;
    // Runs what is due at `now_ns`; returns when it next needs to run, kNeverNs for no timer.
    [[nodiscard]] virtual u64 on_timers(u64 now_ns) noexcept = 0;
    // Whether the handler's connections send grease_quic_bit (RFC 9287) and so may clear the QUIC bit: never on a
    // socket shared with STUN (RFC 9443 section 3).
    [[nodiscard]] virtual bool greases_quic_bit() const noexcept { return false; }

protected:
    IngressHandler() = default;
    IngressHandler(const IngressHandler&) = default;
    IngressHandler(IngressHandler&&) noexcept = default;
    IngressHandler& operator=(const IngressHandler&) = default;
    IngressHandler& operator=(IngressHandler&&) noexcept = default;
};

// The loop's verdict on a free slot (MultiplexHandler::on_slot).
enum class SlotTurn : u8
{
    Taken,   // opened in place, and read from this turn on
    Refused, // opened in place with what the loop's storage cannot serve: never read until it closes
    Closed,  // closed in place: a free slot again
};

// Relayed sockets (contract: docs/design/network-foundation.md#relayed-quic, S92). A TURN allocation's relayed address
// carries a connection's paths as a socket of its own, numbered after the set's from kFirstRelayedSocket, so a path
// through a relay is never the path from the set's socket under it: its consent, its peer and its size are its own.
inline constexpr u32 kFirstRelayedSocket = kMaxSetSockets;
inline constexpr u32 kMaxRelayedSockets = 16U;
// TURN ChannelData's header (RFC 8656 section 12.4): what a datagram on a relayed socket carries more to its server.
inline constexpr usize kRelayHeaderBytes = 4U;
static_assert(kFirstRelayedSocket + kMaxRelayedSockets <= 32U, "every socket a path names is a bit of a u32 mask");

[[nodiscard]] constexpr bool is_relayed_socket(u32 socket) noexcept
{
    return socket >= kFirstRelayedSocket;
}

// A peer's datagram a TURN server relayed that is no STUN of the multiplex handler's: the loop hands it on as QUIC,
// received on relayed socket `socket` from `peer`.
struct RelayedDatagram
{
    cont::ConstSpan<u8> bytes; // inside the datagram the handler was given; empty for none
    Endpoint peer;
    u32 socket = 0U;
    Ecn ecn = Ecn::NotEct;
};

// The set's socket of a relayed socket's allocation (its 5-tuple's) and that allocation's TURN server.
struct RelayRoute
{
    u32 socket = 0U;
    Endpoint server;
    // The largest datagram a path MTU probe from the relayed socket may carry (PathRelay::probe); 0 when its server did
    // not take DONT-FRAGMENT, so nothing sent through it can prove a size (S92 decision 2).
    u32 probe_bytes = 0U;
    // The allocation rides a stream connection (TURN over TCP): what is sent there the relay carries itself (wrap()
    // is Sent, never Wrapped), so `socket` neither carries it nor holds it back.
    bool stream = false;
};

// What a PathRelay remembers between one sender's datagrams (one per connection, value-initialised at first): the
// route and channel it found, kept while the relay's routes stand and the channel lives, so a datagram costs no search.
struct RelayHint
{
    u64 routes = 0U;   // the relay's routes revision it was found at; 0: none
    u64 until_ns = 0U; // the channel's expiry
    u32 socket = 0U;
    Endpoint peer;
    u16 channel = 0U;
    RelayRoute route;
};

enum class RelayWrap : u8
{
    Wrapped, // ChannelData: the header written, the whole to leave by RelayRoute::socket toward RelayRoute::server
    Sent,    // the relay sent it itself: a Send indication (no channel bound to the peer yet), or ChannelData over its
             // server's stream connection, which the datagram socket never carries
    Dropped, // neither: no allocation stands under the socket, or the relay refused it (counted by the relay)
};

// The reachability layer's relayed sockets (IceHost), which a QUIC host and its loop send on: called on the loop's
// thread.
class PathRelay
{
public:
    virtual ~PathRelay() = default;
    // The set's socket and the server under relayed socket `socket`; false when no allocation stands there now.
    [[nodiscard]] virtual bool relayed_route(u32 socket, RelayRoute& out) const noexcept = 0;
    // A datagram on relayed socket `socket` to `peer`: `datagram` is kRelayHeaderBytes of room, then its bytes. Wrapped
    // writes ChannelData's header into that room and names the route in `out`; Sent and Dropped leave nothing to send.
    // `hint` is the sender's own (RelayHint).
    [[nodiscard]] virtual RelayWrap wrap(u32 socket, const Endpoint& peer, cont::Span<u8> datagram, Ecn ecn, u64 now_ns,
                                         RelayHint& hint, RelayRoute& out) noexcept = 0;
    // A path MTU probe on relayed socket `socket` to `peer`, at most RelayRoute::probe_bytes: a Send indication of the
    // relay's own carrying DONT-FRAGMENT, so the server relays it with DF set (RFC 8656 section 11.2) and only a size
    // both legs carry whole arrives. Sent or Dropped.
    [[nodiscard]] virtual RelayWrap probe(u32 socket, const Endpoint& peer, cont::ConstSpan<u8> datagram, Ecn ecn,
                                          u64 now_ns) noexcept
    {
        static_cast<void>(socket);
        static_cast<void>(peer);
        static_cast<void>(datagram);
        static_cast<void>(ecn);
        static_cast<void>(now_ns);
        return RelayWrap::Dropped;
    }

protected:
    PathRelay() = default;
    PathRelay(const PathRelay&) = default;
    PathRelay(PathRelay&&) noexcept = default;
    PathRelay& operator=(const PathRelay&) = default;
    PathRelay& operator=(PathRelay&&) noexcept = default;
};

// What a socket shared with STUN hands on besides QUIC: the reachability layer (IceHost, ice_host.hpp).
class MultiplexHandler
{
public:
    virtual ~MultiplexHandler() = default;
    // A whole STUN datagram (first byte 0 to 3) on a socket of IoLoopConfig::multiplexed; its bytes are valid for the
    // call. A TURN server's Data indication carrying a peer's QUIC fills `relayed`, which the loop then hands on.
    virtual void on_stun(const ReceivedDatagram& datagram, u64 now_ns, RelayedDatagram& relayed) noexcept = 0;
    // A whole datagram whose first byte is 64 to 79 on a socket of channel_sockets(): true when it was TURN channel
    // data from a TURN server the socket allocated on (taken; RFC 9443 section 3), false for QUIC, which the loop
    // then hands on. Its bytes are valid for the call. Taken channel data carrying a peer's QUIC fills `relayed`.
    [[nodiscard]] virtual bool on_channel(const ReceivedDatagram& datagram, u64 now_ns,
                                          RelayedDatagram& relayed) noexcept
    {
        static_cast<void>(datagram);
        static_cast<void>(now_ns);
        static_cast<void>(relayed);
        return false;
    }
    // A Packet Too Big report (ReceivedDatagram::too_big) on a socket of channel_sockets() from a TURN server the
    // socket allocated on, quoting ChannelData or a Send indication one of the handler's relayed sockets sent there
    // (turn_read_quote): fills `relayed` with that relayed socket, the peer and the quoted start of the peer's
    // datagram (inside the report), and returns the limit left for such a datagram, the largest probe whose Send
    // indication toward that peer fits the report's limit (TurnClient::indication_room). 0 for any other report, or
    // one leaving no room, which goes on as it came.
    [[nodiscard]] virtual u32 relayed_too_big(const ReceivedDatagram& report, RelayedDatagram& relayed) noexcept
    {
        static_cast<void>(report);
        static_cast<void>(relayed);
        return 0U;
    }
    // Whether `peer` is one of the handler's TURN servers: a datagram of no connection from it on a multiplexed socket
    // (channel data its server sent before an allocation ended) draws no stateless reset, which is never a TURN
    // server's to read (its first byte may even read as channel data there).
    [[nodiscard]] virtual bool turn_server(const Endpoint& peer) const noexcept
    {
        static_cast<void>(peer);
        return false;
    }
    // A peer's QUIC a TURN server relayed over one of the handler's stream connections (TCP: RFC 8656 section 3.1),
    // asked at each turn after the sockets' datagrams and before the timers, until false or the turn's budget: the
    // handler serves its connections then (at most one look at them a turn) and fills `out` received on the relayed
    // socket from the peer, Not-ECT, its storage the handler's own, writable (a connection decrypts in place) and
    // valid until the next call into the handler. False when none is left this turn.
    [[nodiscard]] virtual bool next_streamed(u64 now_ns, ReceivedDatagram& out) noexcept
    {
        static_cast<void>(now_ns);
        static_cast<void>(out);
        return false;
    }
    // The handler's relayed sockets, through which the loop's stateless answers to a relayed datagram go; null for
    // none.
    [[nodiscard]] virtual PathRelay* path_relay() noexcept { return nullptr; }
    // The sockets on which TURN channel data may arrive now (bit i, socket i): those with a TURN allocation. Read by
    // the loop after each call into the handler; a socket left out loses its channel data to QUIC, which drops it.
    [[nodiscard]] virtual u32 channel_sockets() const noexcept { return 0U; }
    // Runs what is due at `now_ns` after the ingress handler's timers, each turn; returns when it next needs to run,
    // kNeverNs for no timer.
    [[nodiscard]] virtual u64 on_timers(u64 now_ns) noexcept = 0;
    // Sources of the handler's own the loop's wait also waits on (SocketSet::wait_readable's `also`: the host address
    // watch's, S84, and its TURN connections' stream set), at most kMaxWaitAlso written to `out`, kNoWaitHandle for
    // none; the count written. Asked right before each wait, so a source readies itself for it (StreamPoller::
    // wait_handle). When any is ready, on_wake() is called with bit i set for out[i] and the next turn runs.
    [[nodiscard]] virtual u32 wait_handles(cont::Span<u64> /*out*/) noexcept { return 0U; }
    virtual void on_wake(u32 /*woken*/) noexcept {}
    // The loop's verdict on a socket of IoLoopConfig::multiplexed at the start of its turn (S84 decision 7): a free
    // slot that opened in place is read from now on (Taken) or never until it closes (Refused), or a socket that was
    // read closed in place and is a free slot again (Closed). Each change is told once.
    virtual void on_slot(u32 socket, SlotTurn turn, u64 now_ns) noexcept
    {
        static_cast<void>(socket);
        static_cast<void>(turn);
        static_cast<void>(now_ns);
    }

protected:
    MultiplexHandler() = default;
    MultiplexHandler(const MultiplexHandler&) = default;
    MultiplexHandler(MultiplexHandler&&) noexcept = default;
    MultiplexHandler& operator=(const MultiplexHandler&) = default;
    MultiplexHandler& operator=(MultiplexHandler&&) noexcept = default;
};

// RFC 7675's consent on a socket shared with STUN, which a QUIC host enforces (QuicHost::guard_paths; contract:
// docs/design/network-foundation.md#ice-host): the reachability layer (IceHost) names the paths ICE pairs carry, and
// grants a path while its peer consents to it. Consent is the 5-tuple's (RFC 7675 section 1): any live session whose
// agent holds it on the path grants it. Sockets are numbered as in the loop's set.
class PathConsent
{
public:
    virtual ~PathConsent() = default;
    // Whether a pair of a live session runs to `peer` from socket `socket`, whatever its consent now: a connection on
    // such a path is guarded for its life.
    [[nodiscard]] virtual bool carries(u32 socket, const Endpoint& peer) const noexcept = 0;
    // Whether datagrams may go to `peer` from socket `socket` at `now_ns`: false on a path no live session consents
    // to, from the instant consent expires or is revoked, and once every session carrying it is gone. `hint` is the
    // caller's own (one per connection, any value at first): the session that granted its last question, asked first
    // and moved to whichever grants, so a connection's question costs one session however many the host holds. The
    // answer never depends on it.
    [[nodiscard]] virtual bool granted(u32 socket, const Endpoint& peer, u64 now_ns, u32& hint) const noexcept = 0;

protected:
    PathConsent() = default;
    PathConsent(const PathConsent&) = default;
    PathConsent(PathConsent&&) noexcept = default;
    PathConsent& operator=(const PathConsent&) = default;
    PathConsent& operator=(PathConsent&&) noexcept = default;
};

// Datagrams one send() of a SendQueue::flush hands a socket at most: two of the host's longest trains, so a call
// carries whole trains however a quantum's lie in it. A QUIC host's queue defaults to this many slots, so a send
// instant of two trains leaves in one call: at 64 slots the loopback board's sender, whose instants carry about 80
// datagrams, flushed each twice, and the receiver woke 13 times a MiB where it wakes 8 at this size (2026-12-04).
inline constexpr usize kSendQueueBatch = 2U * kMaxTrainDatagrams;

// What one SendQueue::flush did.
struct SendFlush
{
    usize sent = 0U;
    usize dropped = 0U; // refused for good
};

// A fixed queue of outgoing datagrams, each written in place into a slot of `slot_bytes` and naming the socket of a
// SocketSet it leaves by, handed to each socket in the order queued: what a socket cannot take yet (Busy) waits for
// the next flush without holding back another socket's (a connection's new path leaves while its old socket is
// busy), and a datagram the host refuses for good (an unreachable peer, a refused address) is dropped alone and
// counted, as is one naming a socket the flushed set lacks. Its storage comes from the injected allocator at
// construction; nothing is allocated after, and no datagram's bytes move once written.
//
// Lent slots: the queue hands its datagrams over with send_stable(), as its bytes stay put. A slot whose datagram a
// lending socket (SocketFeatures::lent_send) sent is lent until that socket's sends_released() passes it, read at
// each flush: the host may still be sending from it, so it is neither written nor reused meanwhile, and the queue's
// destructor waits until every socket that lent one holds none.
//
// Admission: the `sockets` sockets share the slots, each with a guaranteed share of slots / (2 * sockets), at least
// one where the slots allow one for each (none for fewer slots than sockets). A socket takes a free slot only while
// as many stay free as the other sockets' shares still lack, so a stalled socket fills at most the rest and every
// other socket always finds room for its share: a connection's datagrams for a working socket are never held behind a
// busy one's. A lent slot counts against its socket as a queued one does. A socket a flush with work finds closed (a
// free slot of the set) is owed no share until such a flush finds it open. A queue of one socket admits into every
// slot.
class SendQueue
{
public:
    // `slots` from 1 to 65536 of `slot_bytes` from 1 to kMaxUdpPayloadV6, shared by `sockets` from 1 to
    // kMaxSetSockets.
    SendQueue(memory::IAllocator& allocator, u32 slots, usize slot_bytes, u32 sockets = 1U) noexcept;
    ~SendQueue();
    SendQueue(const SendQueue&) = delete;
    SendQueue& operator=(const SendQueue&) = delete;
    SendQueue(SendQueue&&) = delete;
    SendQueue& operator=(SendQueue&&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_entries != nullptr; }
    // The slot a datagram for `socket` is written into; empty when admission holds that socket back (always when the
    // queue is full, lent slots included) or for a socket from `sockets` on.
    [[nodiscard]] cont::Span<u8> room(u32 socket) noexcept;
    // The sockets admission holds back now, bit i for socket i: all of them exactly when the queue is full.
    [[nodiscard]] u32 held() const noexcept;
    // Queues `bytes` of room(socket) from `offset` on for `peer` through the set's socket `socket`, its IP header
    // marked `ecn` (stateless answers go Not-ECT); false, queuing nothing, when room(socket) is empty or shorter. An
    // offset is room a relayed datagram's header would have taken (kRelayHeaderBytes) that a direct one leaves.
    [[nodiscard]] bool push(usize bytes, const Endpoint& peer, Ecn ecn = Ecn::NotEct, u32 socket = 0U,
                            usize offset = 0U) noexcept;
    // Hands each socket of `sockets` its queued datagrams until it is Busy or none of its own is left, and frees the
    // lent slots their sockets released.
    [[nodiscard]] SendFlush flush(const SocketSet& sockets) noexcept;
    // Drops every datagram queued for `socket`, the others keeping their order: its address left the host (IceHost,
    // S84), so none may leave by it once it returns. Its lent slots stay lent until its host releases them. The count
    // dropped.
    u32 discard(u32 socket) noexcept;

    [[nodiscard]] u32 queued() const noexcept { return m_queued; }
    // The datagrams queued for `socket` (below `sockets`), and the slots each socket is guaranteed beside the others
    // (0 for a queue of one socket).
    [[nodiscard]] u32 queued(u32 socket) const noexcept
    {
        // m_sockets never passes kMaxSetSockets: the second bound says so to GCC's LTO, which cannot prove it.
        return (socket < m_sockets && socket < kMaxSetSockets) ? m_per_socket[socket] : 0U;
    }
    // The slots whose datagrams the host may still be sending from, and those of `socket`.
    [[nodiscard]] u32 lent() const noexcept { return m_lent; }
    [[nodiscard]] u32 lent(u32 socket) const noexcept
    {
        return (socket < m_sockets && socket < kMaxSetSockets) ? m_lent_per_socket[socket] : 0U;
    }
    [[nodiscard]] u32 share() const noexcept { return m_share; }
    [[nodiscard]] bool full() const noexcept { return m_queued + m_lent == m_slots; }

private:
    // A slot's datagram and the socket it leaves by; `done` once it left or was dropped, until the flush ends, and
    // `lent` while the host may read it, the socket's datagram `number`.
    struct Entry
    {
        OutgoingDatagram datagram;
        u32 socket = 0U;
        bool done = false;
        bool lent = false;
        u64 number = 0U;
    };

    // What `socket`'s share still lacks (none for an idle socket), and what every socket's shares lack together.
    [[nodiscard]] u32 shortfall(u32 socket) const noexcept;
    [[nodiscard]] u32 owed() const noexcept;
    // Whether `socket` may take a free slot while the shares lack `lacking` slots together.
    [[nodiscard]] bool admits(u32 socket, u32 lacking) const noexcept;
    // Sends socket `index`'s datagrams in the order queued, marking each one that left or was dropped.
    void send_through(DatagramSocket& socket, u32 index, SendFlush& flushed) noexcept;

    memory::IAllocator& m_allocator;
    u32 m_slots = 0U;
    usize m_slot_bytes = 0U;
    u32 m_sockets = 0U;
    u32 m_share = 0U;
    u32 m_idle = 0U;            // bit i: socket i was closed at the last flush, and is owed no share
    Entry* m_entries = nullptr; // per slot
    u32* m_order = nullptr;     // the queued slots in order, the lent ones, then the free ones
    u8* m_bytes = nullptr;
    u32 m_queued = 0U;
    u32 m_lent = 0U;
    u32 m_per_socket[kMaxSetSockets] = {};
    u32 m_lent_per_socket[kMaxSetSockets] = {};
    DatagramSocket* m_lenders[kMaxSetSockets] = {}; // each socket that lent a slot, which outlives the queue
};

struct IoLoopConfig
{
    u32 batch = 32U;                // datagrams per receive
    u32 slot_bytes = 1500U;         // the largest datagram read whole; a longer one is truncated and dropped
    u32 train_slots = 4U;           // trains per receive of a coalescing socket, kMaxTrainBytes each
    u32 batches_per_poll = 4U;      // per socket a turn: batch * batches_per_poll datagrams handed on at most
    u32 queued_answers = 64U;       // answers waiting for the host at most
    u64 max_wait_ns = 100000000U;   // the longest run() waits without a turn (100 ms)
    u32 multiplexed = 0U;           // bit i: socket i carries STUN beside QUIC, for the loop's MultiplexHandler
};

struct IoLoopCounters
{
    u64 polls = 0U;
    u64 received = 0U;
    u64 too_big = 0U; // of those, the socket's Packet Too Big reports
    u64 trains = 0U;  // the trains coalescing sockets joined, each of their datagrams in `received`
    u64 receive_errors = 0U;
    u64 answers_sent = 0U;
    u64 answers_dropped = 0U; // the queue was full, or the host refused one for good
    u64 multiplexed = 0U;     // STUN datagrams handed to the MultiplexHandler
    u64 foreign = 0U;         // datagrams on a multiplexed socket neither STUN nor QUIC: dropped
    u64 stun_cut = 0U;        // STUN longer than slot_bytes, read cut short: dropped
    u64 channel_data = 0U;    // TURN channel data the MultiplexHandler took (on_channel)
    u64 relayed = 0U;         // peers' QUIC the MultiplexHandler took from a TURN server, handed on (RelayedDatagram)
    u64 streamed = 0U;        // of those, over the handler's stream connections (MultiplexHandler::next_streamed)
    u64 relayed_too_big = 0U; // Packet Too Big reports on a server's leg handed on as their relayed socket's
    u64 turn_unanswered = 0U; // datagrams of no connection from a TURN server of the MultiplexHandler: no reset sent
    u64 sockets_opened = 0U;  // free slots taken up once they opened
    u64 sockets_refused = 0U; // opened slots the loop holds no storage for (trains, lent or plain), or receive_bytes
};

class IoLoop
{
public:
    // `multiplex` serves the sockets of config.multiplexed; it outlives the loop.
    IoLoop(memory::IAllocator& allocator, const SocketSet& sockets, const TransportClock& clock, Ingress& ingress,
           IngressHandler& handler, const IoLoopConfig& config, MultiplexHandler* multiplex = nullptr) noexcept;
    ~IoLoop();
    IoLoop(const IoLoop&) = delete;
    IoLoop& operator=(const IoLoop&) = delete;
    IoLoop(IoLoop&&) = delete;
    IoLoop& operator=(IoLoop&&) = delete;

    // False when the configuration is out of range (a zero count, slots under 1200 or over 65527 bytes; train_slots
    // counts only where an open socket of the set coalesces), an open socket holds less than slot_bytes of a datagram
    // (SocketFeatures::receive_bytes), the socket set is empty or the allocator refused; or config.multiplexed names
    // a socket the set lacks, has no MultiplexHandler, or the handler greases the QUIC bit.
    [[nodiscard]] bool ready() const noexcept { return m_slots != nullptr; }

    // One turn (see the file comment); returns the monotonic time it next needs to run.
    [[nodiscard]] u64 poll() noexcept;
    // Waits until the monotonic time `until_ns` (at most max_wait_ns; a millisecond while answers wait for the host), a
    // datagram on any socket, or one of the MultiplexHandler's wait handles, whose on_wake() it then calls: what run() does
    // between turns, for an executor of its own.
    void wait(u64 until_ns) noexcept;
    // Turns until `stop` is set, waiting (wait()) between turns until the time poll() named.
    void run(const std::atomic<bool>& stop) noexcept;

    [[nodiscard]] const IoLoopCounters& counters() const noexcept { return m_counters; }
    [[nodiscard]] u32 queued_answers() const noexcept { return m_answers.queued(); }

private:
    // A closed socket of the set (m_closed) that has opened: true once its features fit the loop's storage, which then
    // reads it; false while it is closed or once refused.
    [[nodiscard]] bool take_up(u32 socket, u64 now_ns) noexcept;
    // Tells the multiplex handler the loop's verdict on `socket` when it shares the socket.
    void tell_slot(u32 socket, SlotTurn turn, u64 now_ns) noexcept;
    // One receive from `socket`, its datagrams handed on at the clock's time after it; true when it filled every slot,
    // so the host may hold more.
    [[nodiscard]] bool receive_batch(u32 socket, u64 unix_seconds, BatchResult& result) noexcept;
    void deliver(ReceivedDatagram& datagram, u64 now_ns, u64 unix_seconds) noexcept;
    // A Packet Too Big report to the ingress handler: one on a TURN server's leg quoting a relayed socket's datagram
    // as that relayed socket's (MultiplexHandler::relayed_too_big).
    void report_too_big(const ReceivedDatagram& report, u64 now_ns) noexcept;
    // The part of `datagram` the multiplex handler named in `relayed`, on its relayed socket; false (counted foreign)
    // for bytes outside the datagram or a socket that is no relayed one.
    [[nodiscard]] bool unwrap(const ReceivedDatagram& datagram, const RelayedDatagram& relayed,
                              ReceivedDatagram& out) noexcept;
    // S1 to S3 and the handler: a datagram that is QUIC.
    void admit(ReceivedDatagram& datagram, u64 now_ns, u64 unix_seconds) noexcept;
    // A datagram on a multiplexed socket: true when it was not QUIC for the ingress as it came (handed to the
    // MultiplexHandler, dropped, or a peer's QUIC a TURN server relayed, admitted from its relayed socket).
    [[nodiscard]] bool demultiplex(ReceivedDatagram& datagram, u64 now_ns, u64 unix_seconds) noexcept;
    // A peer's QUIC inside `datagram` the multiplex handler unwrapped, admitted as received on its relayed socket.
    void admit_relayed(const ReceivedDatagram& datagram, const RelayedDatagram& relayed, u64 now_ns,
                       u64 unix_seconds) noexcept;
    // Admits the peers' QUIC the multiplex handler's stream connections carried this turn, up to the turn's budget.
    void admit_streamed(u64 now_ns, u64 unix_seconds) noexcept;
    // Reads the multiplex handler's relaying sockets after a call into it.
    void read_channels() noexcept;
    void queue_answer(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns,
                      u64 unix_seconds) noexcept;
    void flush_answers() noexcept;

    memory::IAllocator& m_allocator;
    SocketSet m_sockets;
    const TransportClock& m_clock;
    Ingress& m_ingress;
    IngressHandler& m_handler;
    MultiplexHandler* m_multiplex = nullptr;
    IoLoopConfig m_config;
    ReceivedDatagram* m_slots = nullptr; // `batch` slots, with storage where a socket reads into it
    u8* m_buffers = nullptr;
    usize m_buffer_bytes = 0U;
    u32 m_coalescing = 0U; // bit i for socket i, which reads into the train slots unless it lends
    ReceivedDatagram* m_trains = nullptr;
    u8* m_train_buffers = nullptr;
    u32 m_train_count = 0U;
    u32 m_lending = 0U; // bit i for socket i, which lends its own buffers to the empty slots of m_lent
    ReceivedDatagram* m_lent = nullptr;
    u32 m_lent_count = 0U;
    u32 m_closed = 0U;   // bit i: socket i was closed when last looked at, and is not read
    u32 m_refused = 0U;  // bit i: socket i opened with features the storage cannot serve, and is not read until closed
    u32 m_channels = 0U; // bit i: multiplexed socket i may carry TURN channel data (channel_sockets)
    SendQueue m_answers; // `queued_answers` slots of kQuicMaxStatelessAnswerBytes after a relayed one's header
    IoLoopCounters m_counters;
};

} // namespace crd::net
