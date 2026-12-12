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
//   memory     the queue from the injected allocator at construction; nothing after.
//   threads    the loop's thread: add(), remove() and observed_address() too.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/udp.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
class HostAddressWatch;
struct HostAddress;

inline constexpr u32 kIceMaxSessions = 64U;
// The longest STUN datagram the host sends: IPv6's minimum MTU less its headers, so a check is never fragmented.
inline constexpr usize kIceHostDatagram = 1232U;

// Binds a UDP socket to each host candidate of `candidates` (ice_host_candidates' order: best first), from `options`
// (its bind and dual stack replaced), until `sockets` (at most kMaxSetSockets of them) are all bound. Each bound
// candidate takes its socket's address and port as address and base and moves to the front, in order; a candidate
// whose address no longer binds (a deprecated address gone) is left out. Returns the sockets bound: candidates and
// sockets [0, n) belong together.
[[nodiscard]] usize ice_open_sockets(cont::Span<IceGathered> candidates, UdpOptions options,
                                     cont::Span<UdpSocket> sockets) noexcept;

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
    // A local candidate of `session` for its peer (RFC 8838's trickle): a host candidate add() took, or a
    // server-reflexive one gathered.
    virtual void on_candidate(u32 session, const IceCandidate& candidate) noexcept = 0;
    // Every binding of the session's gatherer ended its first transaction: once nothing else is gathered, the
    // application ends the agent's local candidates and signals end-of-candidates. Once per session.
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
    // wait_handle()); an executor that turns the loop without it waits on wait_handle() itself and calls on_wake(), or
    // gives a degraded watch (HostWatchConfig::notices false), read every reread_ns at the turns. Null: the
    // application calls on_addresses() itself.
    HostAddressWatch* watch = nullptr;
};

struct IceHostCounters
{
    u64 received = 0U;     // STUN datagrams the loop handed on
    u64 unmatched = 0U;    // of those, not STUN Binding, a request naming no session, or a response none awaits
    u64 sent = 0U;         // datagrams the host took
    u64 send_dropped = 0U;   // dropped: their socket held back, unknown, lost, or refused by the host for good
    u64 bases_lost = 0U;     // on_addresses: a base's address left the host
    u64 bases_restored = 0U; // and came back
};

class IceHost final : public MultiplexHandler, public PathConsent
{
public:
    // `sockets`, `events` and every session added outlive the host. ready() is false when the configuration is out of
    // range (no queue slots, a floor under section 14.2's 5 ms, its own or shared), the socket set is empty or the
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
    // Ends `session`: nothing more is routed to or polled from it, and its pacer leaves the floor.
    void remove(u32 session) noexcept;
    // An ICE restart of `session` (RFC 8445 section 9): `next` is added as add() adds it, a new generation with its
    // own credentials (add() refuses the old fragment while `session` lives, and an agent draws both together) and
    // `session`'s current role (sections 6.1.1 and 9: roles are kept). A Completed `session` keeps its selected pair,
    // its consent and its answers until the application removes it (section 12.1: data stays on the previous pair
    // until the new one is selected, then moves: S83 decision 6); a Running or Failed one carries nothing on and is
    // removed now. The new index, or -1 with nothing changed when `session` is not live, `next`'s role differs from
    // its own, or add() refuses `next`. Callable from the host's own events.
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

    // The socket of the set whose address is `base` (the base of a selected pair: the socket a QUIC connection over it
    // opens on, QuicClientConnect::socket); -1 for none.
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

    // RFC 7675 section 5.1 enforced by the QUIC host beside this one (QuicHost::guard_paths), from the socket's base:
    // a path some session's pair carries (IceAgent::carries), granted while some session's agent consents to it
    // (IceAgent::consent). A removed session carries and grants nothing.
    [[nodiscard]] bool carries(u32 socket, const Endpoint& peer) const noexcept override;
    [[nodiscard]] bool granted(u32 socket, const Endpoint& peer, u64 now_ns, u32& hint) const noexcept override;

    void on_stun(const ReceivedDatagram& datagram, u64 now_ns) noexcept override;
    // Reads the watch first when it noticed a change (or degraded, when its re-read is due).
    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept override;
    // The watch's handle, which the loop waits on beside the sockets; on_wake() has its next turn read it.
    [[nodiscard]] u64 wait_handle() const noexcept override;
    void on_wake() noexcept override;

private:
    struct Entry
    {
        IceAgent* agent = nullptr; // null: a free entry
        IceGatherer* gatherer = nullptr;
        IceState state = IceState::Running;
        bool gathered = false;   // on_gathered was told
        u64 due_ns = 0U;         // the earlier of its agent's and gatherer's deadlines after its last poll
        u64 revision = kNeverNs; // their revisions' sum then: a change since has it polled at the next turn
    };

    // Whether `socket` is a base of the set that is neither lost nor a free slot.
    [[nodiscard]] bool serves(u32 socket) const noexcept;
    [[nodiscard]] isize session_of(cont::ConstSpan<u8> username) const noexcept;
    // Hands a gathered candidate to the session's agent and the application.
    void take_candidate(u32 session, const IceGathered& gathered) noexcept;
    // Reports what changed in the session since it was last looked at: gathering's end, the agent's state.
    void report(u32 session) noexcept;
    void send(const IceTransmit& transmit) noexcept;
    void poll_session(u32 session, u64 now_ns) noexcept;
    // The sum of the session's agent's and gatherer's revisions, which changes whenever either does.
    [[nodiscard]] static u64 revision_of(const Entry& entry) noexcept;

    SocketSet m_sockets;
    IceHostEvents& m_events;
    SendQueue m_queue;
    IceFloor m_own_floor;
    IceFloor* m_floor = &m_own_floor;
    HostAddressWatch* m_watch = nullptr;
    bool m_valid = false; // the configuration and the socket set
    Endpoint m_bases[kMaxSetSockets];
    u32 m_lost = 0U; // bit i: socket i's base is lost
    u32 m_free = 0U; // bit i: socket i is a free slot, closed, and no base
    Entry m_sessions[kIceMaxSessions];
    u32 m_session_end = 0U; // one past the highest entry in use
    u32 m_turn = 0U;        // the session the next turn polls first
    IceHostCounters m_counters;
    u8 m_scratch[kIceHostDatagram] = {};
};

} // namespace crd::net
