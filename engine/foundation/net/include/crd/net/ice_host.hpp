#pragma once

// crd-net -- ICE on the host's sockets (NET-REACH; contract: docs/design/network-foundation.md#ice-host; RFC 8445
// sections 5.1.1.1 and 14.2, RFC 9443 section 3). Drives S81's agents and S82's gatherers from the I/O loop, on the
// sockets the session's QUIC connection then takes.
//
//   sockets    ice_open_sockets binds one UDP socket per host candidate (a UDP socket sends from the one address it
//              binds), best first, at most kMaxSetSockets of them (decision S83.1): the set the I/O loop, its QUIC
//              host and the IceHost serve together, every socket of it multiplexed (IoLoopConfig::multiplexed).
//   receiving  the loop hands the IceHost every STUN datagram of the set (MultiplexHandler): a request goes to the
//              session whose fragment its USERNAME names first (local_ufrag), a response to the session whose
//              gatherer or agent sent its request; anything else is dropped and counted.
//   sending    each turn the host polls its sessions in turn into a SendQueue of its own over the set, each datagram
//              by the socket of its base; a datagram for a socket the queue holds back is dropped as the path would
//              drop it (its transaction retransmits), so a stalled socket holds back no other base.
//   pacing     one IceFloor across the sessions (section 14.2: 5 ms), the host's own or one shared by several loops'
//              hosts, joined to each session's IcePacer; the turn starts after the session that last claimed it, so the
//              floor is shared in turn.
//   events     candidates to signal, gathering's end and each change of state, on the loop's thread. Completion
//              and failure stop the session's gatherer (section 5.1.1.4: consent keeps the selected path alive).
//   restarts   restart() adds a session's next generation beside it (RFC 8445 section 9), its role kept; a completed
//              one keeps its pair and consent until the application, having moved its data, removes it.
//   addresses  the host's addresses (S84: IceHostConfig::watch, read when it notices a change, its handle in the
//              loop's wait): a base whose address leaves the host is lost in every session (IceAgent::lose_base), its
//              socket kept bound and idle until the address returns and later sessions take it again. A closed socket
//              of the set is a free slot (S84 decision 7) and no base: never named, routed, sent from or granted.
//   slots      an address the host gains (one ice_host_candidates offers that no socket holds) takes a free slot,
//              opened in place by the IceSlotOpener (IceHostConfig::slots) and a base once the loop takes it up
//              (MultiplexHandler::on_slot): its host candidate goes to every session still gathering, under a local
//              preference free in each, and to its gatherer. With no free slot, a socket whose address is gone is
//              closed and taken once the loop has seen it close.
//   relaying   with TURN servers (IceHostConfig::relay), one IceRelay over the host's bases (S89 decision 3): every
//              full session is a user of it under its index (its agent's IceConfig::permits is the host's, permits()),
//              its relayed and server-reflexive candidates go to the agent and on_candidate, gathering ends once
//              the relay's first Allocates did too, completion binds the selected pair's channel and failure or
//              removal leaves. A non-Binding STUN datagram (TURN's answers and Data indications) goes to the relay,
//              and so does channel data from a server on a socket with an allocation (on_channel; the loop asks only
//              on those, channel_sockets); a peer's STUN the server relayed reaches the session as if it arrived on
//              the relayed base, and what a session sends from a relayed base leaves through the relay. A peer's QUIC
//              the server relayed goes back to the loop as received on the relayed base's socket (S92: a relayed
//              socket, kFirstRelayedSocket on, socket_of() of a relayed base), whose datagrams the host wraps as
//              ChannelData for the QUIC host (PathRelay; QuicHost::relay_paths) and whose consent is the relayed
//              pair's. Once no session uses an allocation it is deleted on the wire (section 8.3.1), so an application
//              ending the host removes its sessions and turns the loop until channel_sockets() is 0; a host destroyed
//              with allocations leaves them to expire at their servers. What leaving sends, from remove() between
//              turns too, claims the floor at the loop clock's time and is sent at once (IceHostConfig::clock).
//   streams    a TURN server over TCP (TurnClientConfig::stream; S89 decision 8) carries each allocation on a
//              connection of its own, a TurnStream in slot i of IceHostConfig::streams for the relay's entry i, made
//              from the entry's base at its first message. The stream set's handle joins the loop's wait after the
//              watch's; while a connection stands the host looks at the set once a turn (the loop waits only when idle)
//              and hands the peers' QUIC it carries to the loop in place (MultiplexHandler::next_streamed), TURN's own
//              messages to the relay. A relayed QUIC datagram on such an allocation is ChannelData through the
//              connection, padded, never the datagram socket; one the connection has no room for is dropped whole, as a
//              full path drops it. A connection that ends under the relay (the server's end, a reset, a connect or
//              write that failed, a request with no room) is told to it at the next look, never inside its call; an
//              end found inside a send asks for that turn at once.
//   memory     the queue from the injected allocator at construction, the stream connections' buffers with a stream
//              server, and the relay's tables per base when it joins (at construction, and a slot taken up); nothing
//              else after.
//   threads    the loop's thread: add(), remove() and observed_address() too.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/ice_relay.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/turn_stream.hpp>
#include <crd/net/udp.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
class HostAddressWatch;
class StreamPoller;
struct HostAddress;

inline constexpr u32 kIceMaxSessions = 64U;
// The longest STUN datagram the host sends: IPv6's minimum MTU less its headers, so a check is never fragmented.
inline constexpr usize kIceHostDatagram = 1232U;
// A slot of the host's queue: a check, or the Send indication a relayed QUIC datagram of up to 1472 bytes (QUIC's
// default largest) takes before its channel is bound, with 64 bytes of STUN around it.
inline constexpr usize kIceHostSlotBytes = 1536U;

// Binds a UDP socket to each host candidate of `candidates` (ice_host_candidates' order: best first), from `options`
// (its bind and dual stack replaced), until `sockets` (at most kMaxSetSockets of them) are all bound. Each bound
// candidate takes its socket's address and port as address and base and moves to the front, in order; a candidate
// whose address no longer binds (a deprecated address gone) is left out. Returns the sockets bound: candidates and
// sockets [0, n) belong together.
[[nodiscard]] usize ice_open_sockets(cont::Span<IceGathered> candidates, UdpOptions options,
                                     cont::Span<UdpSocket> sockets) noexcept;

// Opens a free slot of an IceHost's set in place (S84 decision 7), on the loop's thread: the socket object every
// holder names stays where it is, so every index keeps naming it.
class IceSlotOpener
{
public:
    virtual ~IceSlotOpener() = default;
    // Opens the set's closed socket `socket` bound to `address` (a port the host chooses); false when it stays closed.
    virtual bool open(u32 socket, const IpAddress& address) noexcept = 0;
    // Closes the set's socket `socket` in place: a free slot again.
    virtual void close(u32 socket) noexcept = 0;

protected:
    IceSlotOpener() = default;
    IceSlotOpener(const IceSlotOpener&) = default;
    IceSlotOpener(IceSlotOpener&&) noexcept = default;
    IceSlotOpener& operator=(const IceSlotOpener&) = default;
    IceSlotOpener& operator=(IceSlotOpener&&) noexcept = default;
};

// The host's sockets: slot i of the set is `sockets[i]`, opened as ice_open_sockets binds one, from `options`.
class UdpSlotOpener final : public IceSlotOpener
{
public:
    // `sockets` outlives the opener.
    UdpSlotOpener(cont::Span<UdpSocket> sockets, const UdpOptions& options) noexcept
        : m_sockets(sockets), m_options(options)
    {
    }
    bool open(u32 socket, const IpAddress& address) noexcept override;
    void close(u32 socket) noexcept override;

private:
    cont::Span<UdpSocket> m_sockets;
    UdpOptions m_options;
};

struct IceSession
{
    IceAgent* agent = nullptr;
    IceGatherer* gatherer = nullptr; // null: the session's host candidates alone (no STUN server)
};

// What the host tells the application, on the loop's thread.
class IceHostEvents
{
public:
    virtual ~IceHostEvents() = default;
    // A local candidate of `session` for its peer (RFC 8838's trickle): a host candidate add() took or the host
    // gained (IceHostConfig::slots), or a server-reflexive or relayed one gathered. `related` is what its signalled
    // text names (write_ice_candidate's raddr and rport): a server-reflexive candidate's base, a relayed one's mapped
    // address; null for a host candidate.
    virtual void on_candidate(u32 session, const IceCandidate& candidate, const Endpoint* related) noexcept = 0;
    // Every binding of the session's gatherer ended its first transaction: once nothing else is gathered, the
    // application ends the agent's local candidates and signals end-of-candidates. Once each time gathering ends: a
    // base the host gains while the agent's candidates are open is gathered from too, and told again when it ends.
    virtual void on_gathered(u32 session) noexcept = 0;
    // The session's agent changed state: Completed (selected() names the pair) or Failed (failure()).
    virtual void on_state(u32 session, IceState state) noexcept = 0;

protected:
    IceHostEvents() = default;
    IceHostEvents(const IceHostEvents&) = default;
    IceHostEvents(IceHostEvents&&) noexcept = default;
    IceHostEvents& operator=(const IceHostEvents&) = default;
    IceHostEvents& operator=(IceHostEvents&&) noexcept = default;
};

struct IceHostConfig
{
    u32 queued = 64U;          // datagrams waiting for the host at most
    u64 floor_ns = 5'000'000U; // section 14.2: every session's new transactions together, once per 5 ms at most
    // Section 14.2's floor shared with the hosts of the process's other I/O loops (decision S83.5), which outlives the
    // host and replaces floor_ns; every loop sharing it reads one monotonic clock (HostClock). Null: the host's own.
    IceFloor* floor = nullptr;
    // The host's addresses (S84), read by the host at the loop's turns, which outlives it: each read that changes them
    // reaches on_addresses(). A watch's notices reach the host through the loop's wait (IoLoop::wait and run(), on
    // wait_handles()); an executor that turns the loop without it waits on them itself and calls on_wake(), or
    // gives a degraded watch (HostWatchConfig::notices false), read every reread_ns at the turns. Null: the
    // application calls on_addresses() itself.
    HostAddressWatch* watch = nullptr;
    // Opens the set's free slots for the addresses the host gains (S84 decision 7), which outlives the host. Null:
    // none is opened, and a gained address waits for the application's restart.
    IceSlotOpener* slots = nullptr;
    bool ipv6_only = false;      // ice_host_candidates' rule for the gained addresses
    bool conceal_gained = false; // a gained host candidate is a base alone (IceGathered::conceal), never signalled
    // The host's TURN servers and their allocations' timing (S89): with servers, the host's one IceRelay over its
    // bases, whose allocator, users (one per session) and floor (the host's) the host sets. No servers: no relay.
    IceRelayConfig relay;
    // The connections of the TURN servers over a stream (TurnClientConfig::stream), which outlives the host: its slots
    // 0 to kIceMaxRelays - 1 are the host's, the relay's entry i in slot i (the host's TcpPoller; NET-SIM's virtual
    // streams, a test's pipes). Required with a stream server. Each connection's buffers are `stream_buffers`, its
    // requests' room the most transactions of any stream server.
    StreamPoller* streams = nullptr;
    TurnStreamConfig stream_buffers;
    // The loop's clock, which outlives the host; required with TURN servers: remove() and restart(), the
    // application's calls between turns, leave the relay at its time, and what that sends claims the floor then.
    const TransportClock* clock = nullptr;
};

struct IceHostCounters
{
    u64 received = 0U;     // STUN datagrams the loop handed on
    // Of those, not STUN Binding, a request naming no session, or a response none awaits; and stream messages the
    // relay ignored.
    u64 unmatched = 0U;
    u64 sent = 0U;         // datagrams the host took
    u64 send_dropped = 0U;   // dropped: their socket held back, unknown, lost, or refused by the host for good
    u64 bases_lost = 0U;     // on_addresses: a base's address left the host
    u64 bases_restored = 0U; // and came back

    // Free slots for gained addresses (S84 decision 7).
    u64 slots_opened = 0U;    // taken up by the loop as bases
    u64 slots_refused = 0U;   // opened but closed again: weaker than the set's open sockets, or refused by the loop
    u64 slots_failed = 0U;    // opens that failed (retried after 1 s, doubling to 32 s, while the address is wanted)
    u64 slots_reclaimed = 0U; // sockets whose address was gone closed for a gained one

    // The relay (IceHostConfig::relay).
    u64 turn_received = 0U;       // datagrams and stream messages of the host's TURN servers the relay took
    u64 relayed_received = 0U;    // of those, a peer's STUN relayed to a session
    u64 relayed_unrouted = 0U;    // a peer's datagram relayed that no session takes (not STUN, or STUN none awaits)
    u64 relayed_quic = 0U;        // a peer's QUIC relayed, handed back to the loop on its relayed socket (S92)
    u64 relayed_sent = 0U;        // datagrams a session sent from a relayed base through the relay
    u64 relayed_wrapped = 0U;     // QUIC datagrams on a relayed socket wrapped as ChannelData in place (PathRelay)
    u64 relayed_indicated = 0U;   // and those sent as Send indications, before their channel was bound
    u64 relayed_dropped = 0U;     // and those neither took: no allocation stands, or the relay refused them
    u64 relayed_probes = 0U;      // path MTU probes on a relayed socket sent as Send indications carrying DONT-FRAGMENT
    u64 relayed_streamed = 0U;    // QUIC datagrams on a relayed socket sent as ChannelData through a stream connection
    // Bases the relay could not take whole (IceRelay::add_base: a server of its family found no entry free).
    u64 relay_bases_refused = 0U;

    // Stream servers' connections (IceHostConfig::streams).
    u64 streams_opened = 0U; // connections the relay asked for, started
    u64 streams_ended = 0U;  // ended under the relay (the server's end, a reset, a failed connect or write) and told
    u64 stream_dropped = 0U; // messages a connection did not take: no room, or its end not yet told to the relay
};

class IceHost final : public MultiplexHandler, public PathConsent, public PathRelay
{
public:
    // `sockets`, `events` and every session added outlive the host. ready() is false when the configuration is out of
    // range (no queue slots, a floor under section 14.2's 5 ms, its own or shared, TURN servers without a clock or
    // more than a relay takes, a stream server without IceHostConfig::streams), the socket set is empty or the
    // allocator refused.
    IceHost(memory::IAllocator& allocator, const SocketSet& sockets, IceHostEvents& events,
            const IceHostConfig& config) noexcept;
    ~IceHost() override;
    IceHost(const IceHost&) = delete;
    IceHost& operator=(const IceHost&) = delete;
    IceHost(IceHost&&) = delete;
    IceHost& operator=(IceHost&&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_queue.ready() && m_valid; }

    // A session over `hosts`, its host candidates in ice_host_candidates' order, each based on a socket of the set:
    // each goes to the agent (and is signalled through on_candidate unless concealed) and to the gatherer, and the
    // session's pacer joins the host's floor. Its index, or -1 when the host is full or not ready, the agent is not
    // ready, the gatherer spends another pacer than the agent's, another session holds the agent's fragment, or a
    // host candidate's base is no socket of the set or the agent refuses it (nothing then is added).
    [[nodiscard]] isize add(const IceSession& session, cont::ConstSpan<IceGathered> hosts) noexcept;
    // Ends `session`: nothing more is routed to or polled from it, its pacer leaves the floor, and it leaves the relay
    // at once (IceHostConfig::clock's time), what that sends sent at once on the floor.
    void remove(u32 session) noexcept;
    // An ICE restart of `session` (RFC 8445 section 9): `next` is added as add() adds it, a new generation with its
    // own credentials (add() refuses the old fragment while `session` lives, and an agent draws both together) and
    // `session`'s current role (sections 6.1.1 and 9: roles are kept, unless either side changes between full and
    // lite, IceAgent::lite and peer_lite, when `next` takes section 6.1.1's). A Completed `session` keeps its selected
    // pair, its consent and its answers until the application removes it (section 12.1: data stays on the previous
    // pair until the new one is selected, then moves: S83 decision 6); a Running or Failed one carries nothing on and
    // is removed now. The new index, or -1 with nothing changed when `session` is not live, `next`'s role differs from
    // its own where it is kept, or add() refuses `next`. Callable from the host's own events.
    [[nodiscard]] isize restart(u32 session, const IceSession& next, cont::ConstSpan<IceGathered> hosts) noexcept;
    // QUIC address discovery (S77): `peer`, the QUIC peer of a connection on `base`, reported `observed` as that
    // base's address: a new server-reflexive candidate of `session`'s gatherer goes to its agent and on_candidate.
    void observed_address(u32 session, const Endpoint& base, const Endpoint& peer, const Endpoint& observed) noexcept;
    // The host's addresses now (S84: HostAddressWatch::addresses() after a read that changed them; `complete` when the
    // read held all of them). A base whose address is gone, or unusable (its duplicate address detection failed), is
    // lost: every session's agent and gatherer lose it (IceAgent::lose_base: a session whose selected pair it carried
    // fails with BaseLost, which on_state tells), socket_of() no longer names it and nothing is routed to or sent from
    // its socket. A deprecated address stays a base (RFC 4862 section 5.5.4: communication under way continues on it;
    // ice_host_candidates offers it to no new session), as does one an incomplete read left out, and one bound to the
    // unspecified address. A lost base whose address returns is restored for the sessions added after (a restart's
    // next generation): its socket is still bound to it. Callable from the host's own events.
    void on_addresses(cont::ConstSpan<HostAddress> addresses, bool complete, u64 now_ns) noexcept;

    // The bases the host serves now (neither lost, free nor opening), best first (the last address read's
    // ice_host_candidates order, the unranked after in socket order), each a host candidate with a local preference
    // from 65535 down in steps of kIceHostPreferenceStride: what add() and restart() take. The count written.
    [[nodiscard]] usize host_candidates(cont::Span<IceGathered> out) const noexcept;
    // The socket of the set whose address is `base` (the base of a selected pair: the socket a QUIC connection over it
    // opens on, QuicClientConnect::socket), or the relayed socket of a relayed base where its allocation stands (S92);
    // -1 for none.
    [[nodiscard]] isize socket_of(const Endpoint& base) const noexcept;
    // Whether the base of `socket` is lost (on_addresses).
    [[nodiscard]] bool base_lost(u32 socket) const noexcept
    {
        return socket < kMaxSetSockets && ((m_lost >> socket) & 1U) != 0U;
    }
    // Whether `socket` is a free slot of the set: closed, no base.
    [[nodiscard]] bool slot_free(u32 socket) const noexcept
    {
        return socket < kMaxSetSockets && ((m_free >> socket) & 1U) != 0U;
    }
    [[nodiscard]] const IceHostCounters& counters() const noexcept { return m_counters; }
    [[nodiscard]] const IceFloor& floor() const noexcept { return *m_floor; }
    // The host's relay, for IceConfig::permits of every full session's agent (add() refuses another); null without
    // TURN servers.
    [[nodiscard]] IcePermits* permits() noexcept { return m_relay; }
    [[nodiscard]] const IceRelay* relay() const noexcept { return m_relay; }

    // RFC 7675 section 5.1 enforced by the QUIC host beside this one (QuicHost::guard_paths), from the socket's base
    // (a relayed socket's, its relayed address): a path some session's pair carries (IceAgent::carries), granted while
    // some session's agent consents to it (IceAgent::consent). A removed session carries and grants nothing.
    [[nodiscard]] bool carries(u32 socket, const Endpoint& peer) const noexcept override;
    [[nodiscard]] bool granted(u32 socket, const Endpoint& peer, u64 now_ns, u32& hint) const noexcept override;

    // The relayed sockets (S92), for QuicHost::relay_paths: ChannelData once the relayed pair's channel is bound, a
    // Send indication through the relay before; only toward a pair of a session still using the relay (a removed or
    // failed session's peer is never sent to, whether or not its server still holds the permission or channel).
    // A path MTU probe goes as a Send indication carrying DONT-FRAGMENT through a server that took it, whose Send
    // indication the host's queue slot holds (RelayRoute::probe_bytes), under the same rule.
    [[nodiscard]] bool relayed_route(u32 socket, RelayRoute& out) const noexcept override;
    [[nodiscard]] RelayWrap wrap(u32 socket, const Endpoint& peer, cont::Span<u8> datagram, Ecn ecn, u64 now_ns,
                                 RelayHint& hint, RelayRoute& out) noexcept override;
    [[nodiscard]] RelayWrap probe(u32 socket, const Endpoint& peer, cont::ConstSpan<u8> datagram, Ecn ecn,
                                  u64 now_ns) noexcept override;
    [[nodiscard]] PathRelay* path_relay() noexcept override { return (m_relay != nullptr) ? this : nullptr; }
    // One of the relay's TURN servers (IceHostConfig::relay).
    [[nodiscard]] bool turn_server(const Endpoint& peer) const noexcept override
    {
        return m_relay != nullptr && m_relay->is_server(peer);
    }

    void on_stun(const ReceivedDatagram& datagram, u64 now_ns, RelayedDatagram& relayed) noexcept override;
    // Channel data from a TURN server the socket's base allocated on, taken by the relay; false for anything else.
    [[nodiscard]] bool on_channel(const ReceivedDatagram& datagram, u64 now_ns,
                                  RelayedDatagram& relayed) noexcept override;
    // A Packet Too Big report from the TURN server of an allocation on the report's socket, quoting ChannelData of one
    // of its channels or a Send indication: the relayed socket of the peer's family on that allocation (S92).
    [[nodiscard]] u32 relayed_too_big(const ReceivedDatagram& report, RelayedDatagram& relayed) noexcept override;
    // The sockets whose base holds an allocation, kept as the relay changes.
    [[nodiscard]] u32 channel_sockets() const noexcept override { return m_channels; }
    // A peer's QUIC over a stream connection, in place in its receive buffer: the first call of a turn looks at the
    // stream set and serves what it reports; TURN's messages go to the relay, a peer's STUN to its session.
    [[nodiscard]] bool next_streamed(u64 now_ns, ReceivedDatagram& out) noexcept override;
    // Reads the watch first when it noticed a change (or degraded, when its re-read is due).
    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept override;
    // The watch's handle (kNoWaitHandle without one), then the stream set's while a connection stands, which the loop
    // waits on beside the sockets; on_wake() has its next turn read the watch, and the set's next look find what woke.
    [[nodiscard]] u32 wait_handles(cont::Span<u64> out) noexcept override;
    void on_wake(u32 woken) noexcept override;
    // A slot the host opened becomes a base once Taken (its candidate offered to the sessions gathering) or is closed
    // again once Refused; a reclaimed socket is free once Closed; another base closed in place is lost and free (its
    // address, while the host still has it, is wanted again at the next read).
    void on_slot(u32 socket, SlotTurn turn, u64 now_ns) noexcept override;

private:
    // What the relay sends to its servers, queued on its base's socket.
    class RelayOutput final : public IceRelayOutput
    {
    public:
        void to_server(const Endpoint& base, const Endpoint& server, cont::ConstSpan<u8> bytes,
                       Ecn ecn) noexcept override;
        void to_stream(u32 entry, const Endpoint& base, const Endpoint& server,
                       cont::ConstSpan<u8> bytes) noexcept override;
        void end_stream(u32 entry, bool reset) noexcept override;

        IceHost* host = nullptr;
    };

    struct Entry
    {
        IceAgent* agent = nullptr; // null: a free entry
        IceGatherer* gatherer = nullptr;
        IceState state = IceState::Running;
        bool relayed = false;    // a user of the relay (joined, not left)
        bool gathered = false;   // on_gathered was told
        u64 due_ns = 0U;         // the earlier of its agent's and gatherer's deadlines after its last poll
        u64 revision = kNeverNs; // their revisions' sum then: a change since has it polled at the next turn
    };

    // A ChannelData `datagram` (its header written) of relayed socket `socket` through its entry's stream connection.
    [[nodiscard]] RelayWrap stream_out(u32 socket, cont::ConstSpan<u8> datagram) noexcept;
    // Starts entry `entry`'s connection when the relay's first message since its last one ended asks for one, and
    // queues `bytes` there (IceRelayOutput::to_stream).
    void to_stream(u32 entry, const Endpoint& base, const Endpoint& server, cont::ConstSpan<u8> bytes) noexcept;
    // Builds the stream connections for the relay's entries; false when the allocator refused one.
    [[nodiscard]] bool open_streams(const IceHostConfig& config) noexcept;
    // Looks at the stream set and serves the connections it reports.
    void look_streams() noexcept;
    // Tells the relay of each connection that ended under it (on_stream_closed), outside any call of its: at the end
    // of each turn's reading of the connections.
    void tell_stream_ends(u64 now_ns) noexcept;
    // Whether `socket` is a base of the set that is neither lost nor a free slot.
    [[nodiscard]] bool serves(u32 socket) const noexcept;
    // The base of `socket`: a served socket of the set's, or a relayed socket's relayed address; false for neither.
    [[nodiscard]] bool base_of(u32 socket, Endpoint& out) const noexcept;
    // A relayed socket's datagram to `peer` as a Send indication of the relay's, toward a pair a session still using
    // the relay carries; carrying DONT-FRAGMENT when `dont_fragment`.
    [[nodiscard]] RelayWrap indicate(u32 socket, const Endpoint& peer, cont::ConstSpan<u8> datagram, Ecn ecn,
                                     u64 now_ns, bool dont_fragment) noexcept;
    // Every session's agent and gatherer lose the base of `socket`, and nothing more leaves by it.
    void lose(u32 socket, u64 now_ns) noexcept;
    // Opens free slots for the wanted addresses, best first, reclaiming a socket whose address is gone if none is free.
    void open_slots(u64 now_ns) noexcept;
    // Offers the base of `socket`, just taken up, to every session whose agent still takes local candidates.
    void offer(u32 socket) noexcept;
    [[nodiscard]] isize session_of(cont::ConstSpan<u8> username) const noexcept;
    // Hands a gathered candidate to the session's agent and the application, with its related address.
    void take_candidate(u32 session, const IceGathered& gathered, const Endpoint* related) noexcept;
    // Reports what changed in the session since it was last looked at: gathering's end (the relay's too), the
    // agent's state, which completes or leaves its use of the relay.
    void report(u32 session, u64 now_ns) noexcept;
    // Session `session` leaves the relay.
    void leave(u32 session, u64 now_ns) noexcept;
    // Sends what the queue holds and the sockets take.
    void flush() noexcept;
    // The relay's candidates found and lost for the session since it last looked.
    void take_relay_events(u32 session, u64 now_ns) noexcept;
    // A STUN Binding datagram `message` on `base` (a socket's, or a relayed one) from `peer`: to the session it names
    // or whose gatherer or agent awaits it. False when none takes it.
    bool take_stun(const Endpoint& base, const Endpoint& peer, cont::ConstSpan<u8> bytes, const StunMessage& message,
                   u64 now_ns) noexcept;
    // What the relay made of a TURN server's datagram: a peer's STUN it relayed goes to take_stun, a peer's QUIC on a
    // relayed socket into `quic` for the loop.
    void take_turn(IceRelayResult result, const IceRelayed& relayed, u64 now_ns, RelayedDatagram& quic) noexcept;
    // After a send through the relay that changed its routes (an allocation it ended): read and polled.
    void note_routes(u64 routes) noexcept;
    // Keeps channel_sockets() to the relay's allocations.
    void read_allocations() noexcept;
    // The base of `socket` joins the relay, which makes its allocations for the sessions still gathering.
    void relay_base(u32 socket) noexcept;
    // Queues a datagram on the socket whose base is `from`; dropped and counted when none is or it is full.
    void queue(const Endpoint& from, const Endpoint& to, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept;
    // A session's datagram: from a relayed base through the relay, else queued.
    void send(const IceTransmit& transmit, u64 now_ns) noexcept;
    void poll_session(u32 session, u64 now_ns) noexcept;
    // The sum of the session's agent's and gatherer's revisions, which changes whenever either does.
    [[nodiscard]] static u64 revision_of(const Entry& entry) noexcept;

    memory::IAllocator& m_allocator;
    SocketSet m_sockets;
    IceHostEvents& m_events;
    SendQueue m_queue;
    RelayOutput m_relay_output;
    IceRelay* m_relay = nullptr; // from m_allocator, with TURN servers
    bool m_relay_due = false;    // a TURN message taken since its last poll: polled at this turn's timers
    u32 m_channels = 0U;         // bit i: socket i's base holds an allocation
    IceFloor m_own_floor;
    IceFloor* m_floor = &m_own_floor;
    HostAddressWatch* m_watch = nullptr;
    IceSlotOpener* m_slots = nullptr;
    bool m_ipv6_only = false;
    bool m_conceal_gained = false;
    const TransportClock* m_clock = nullptr;  // what remove() reads the time at (IceHostConfig::clock)
    StreamPoller* m_streams = nullptr;        // with a stream server (IceHostConfig::streams)
    TurnStream* m_stream[kIceMaxRelays] = {}; // the relay's entry i's connection, from m_allocator
    u32 m_stream_live = 0U;       // bit i: entry i's connection was started for the relay, which has not heard it end
    u32 m_stream_at = 0U;         // the entry next_streamed reads next this turn
    bool m_stream_looked = false; // this turn's look at the stream set was made
    bool m_stream_busy = false;   // that look reported a connection, or a turn's budget left messages unread
    bool m_valid = false;         // the configuration and the socket set
    Endpoint m_bases[kMaxSetSockets];
    u32 m_lost = 0U;    // bit i: socket i's base is lost
    u32 m_free = 0U;    // bit i: socket i is a free slot, closed, and no base
    u32 m_gone = 0U;    // bit i: socket i's base is lost and its address absent from the last complete read
    u32 m_opening = 0U; // bit i: a free slot the host opened, awaiting the loop's verdict
    u32 m_closing = 0U; // bit i: a socket the host closed to reclaim, awaiting the loop's Closed
    u16 m_rank[kMaxSetSockets] = {};      // each base's local preference in the last read's order; 0 unranked
    IceGathered m_wanted[kMaxSetSockets]; // gained addresses no socket holds, best first
    u32 m_wanted_count = 0U;
    u64 m_retry_ns = ~u64{0}; // when open_slots runs again (kNeverNs: nothing to do)
    u64 m_backoff_ns = 0U;    // the next wait after a failed open
    Entry m_sessions[kIceMaxSessions];
    u32 m_session_end = 0U; // one past the highest entry in use
    u32 m_turn = 0U;        // the session the next turn polls first
    IceHostCounters m_counters;
    u8 m_scratch[kIceHostDatagram] = {};
};

} // namespace crd::net
