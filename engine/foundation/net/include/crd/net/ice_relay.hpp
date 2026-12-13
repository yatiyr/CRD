#pragma once

// crd-net -- ICE's relayed candidates (NET-REACH; contract: docs/design/network-foundation.md#ice-relay; RFC 8445
// sections 5.1.1.2, 7.2.1, 7.3.1.2 and 8.3, RFC 8656). One TURN allocation (S86's TurnClient) from each host candidate
// to each TURN server of its family: its relayed addresses are relayed candidates, its mapped address a server-
// reflexive one, the permissions IceAgent's checks from a relayed base need are asked in those checks' Ta slots, and
// what an agent or a connection sends from a relayed base goes through it. Sans I/O like IceAgent and IceGatherer:
// datagrams and times in, datagrams to the servers out through IceRelayOutput.

#include <crd/containers/fixed_array.hpp>
#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/turn.hpp>

namespace crd::memory
{
class IAllocator;
} // namespace crd::memory

namespace crd::net
{

inline constexpr usize kIceMaxRelays = 8U; // allocations one session holds: host candidates x TURN servers
// An answer held for a permission in flight (IceRelay::send): a Binding success with SOFTWARE fits.
inline constexpr usize kIceMaxHeldBytes = 1200U;

struct IceRelayConfig
{
    memory::IAllocator* allocator = nullptr; // each allocation's tables (TurnClient); required
    // The TURN servers, the most preferred first (at most kIceMaxServers): each one's address, long-term credentials
    // and allocation options. Its spans outlive the relay.
    cont::ConstSpan<TurnClientConfig> servers;
    u64 ta_ns = 50'000'000U;         // section 14.2: an Allocate is a new transaction of the session's Ta
    u64 release_ns = 3'000'000'000U; // section 8.3.1: allocations not selected are deleted this long after completion
    IcePacer* pacer = nullptr;       // the session's Ta budget, shared with its IceAgent and IceGatherer; null: its own
    // The session's gatherer: it reports each allocation's mapped address as a server-reflexive candidate under its
    // preferences, and takes section 5.1.1.2's Binding request when a server lacks the resources for an allocation.
    // Null: neither (relayed candidates only).
    IceGatherer* gatherer = nullptr;
};

class IceRelayOutput
{
public:
    virtual ~IceRelayOutput() = default;
    // A datagram for TURN server `server` from host candidate `base`'s socket.
    virtual void to_server(const Endpoint& base, const Endpoint& server, cont::ConstSpan<u8> bytes,
                           Ecn ecn) noexcept = 0;
};

enum class IceRelayEventKind : u8
{
    Candidate, // a relayed or server-reflexive candidate for IceAgent::add_local (and the peer, through signalling)
    Lost,      // the relayed candidate at `candidate.address` is gone (expired, lost, released): IceAgent::lose_base
};

struct IceRelayEvent
{
    IceRelayEventKind kind = IceRelayEventKind::Candidate;
    IceGathered candidate;
    // A relayed candidate's related address for its signalled text (RFC 8839 section 5.1's rel-addr and rel-port,
    // write_ice_candidate): the mapped address of the Allocate that gave it. The base for a server-reflexive one.
    Endpoint related;
};

// A peer's datagram a TURN server relayed, as if it arrived on the relayed base from the peer (section 7.3.1.2: the
// source is the peer's address as the server sees it).
struct IceRelayed
{
    Endpoint base;             // the relayed candidate it arrived on
    Endpoint source;           // the peer
    cont::ConstSpan<u8> bytes; // points into the datagram given to on_datagram
    Ecn ecn = Ecn::NotEct;
};

enum class IceRelayResult : u8
{
    Ignored, // not from a TURN server of this relay on that base: offer it to the IceAgent
    Taken,   // a TURN server's, consumed
    Data,    // a peer's datagram the server relayed, in `out`: STUN to the IceAgent on out.base, else the connection
};

class IceRelay final : public IcePermits
{
public:
    // The spans of `config` must outlive the relay. ready() is false without an allocator or with too many servers.
    IceRelay(const IceRelayConfig& config, IceRelayOutput& output) noexcept;
    ~IceRelay() override;
    IceRelay(const IceRelay&) = delete;
    IceRelay& operator=(const IceRelay&) = delete;
    IceRelay(IceRelay&&) = delete;
    IceRelay& operator=(IceRelay&&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    // A host candidate bound to its socket: an allocation from it to each TURN server of its family, each Allocate a
    // transaction of the session's Ta. False when it is not a host candidate with a port, it is known, the relay
    // stopped, or the table is full.
    bool add_base(const IceGathered& host) noexcept;

    // Starts the next Allocate Ta allows, runs every allocation's retransmissions, refreshes and keepalives, and
    // deletes the allocations completion left unselected; call again at deadline_ns(), and after on_datagram().
    void poll(u64 now_ns) noexcept;
    [[nodiscard]] u64 deadline_ns() const noexcept;
    // Changes with every call that may change what the relay sends, or what IcePermits reports (a permission answered
    // lets a waiting check go: poll the IceAgent again).
    [[nodiscard]] u64 revision() const noexcept { return m_revision; }

    // A datagram received on host candidate `base` from `source`. A TURN server's is taken (its answers, and the peers'
    // data it relays, returned in `out`); anything else is Ignored. The gatherer is offered a datagram first (a STUN
    // server's Binding answers), then the relay, then the IceAgent.
    [[nodiscard]] IceRelayResult on_datagram(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram,
                                             Ecn ecn, u64 now_ns, IceRelayed& out) noexcept;
    // Sends `data` from relayed candidate `relayed` to `peer`: a check or its answer, or a connection's datagram on a
    // selected relayed pair (ChannelData once complete() bound its channel). The peer's check can arrive once the
    // server installed the permission and before its answer reaches the client: the agent's answer to it (at most
    // kIceMaxHeldBytes, the latest one) is held and sent when the permission is granted, counted as Sent.
    [[nodiscard]] TurnSend send(const Endpoint& relayed, const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn,
                                u64 now_ns) noexcept;

    // The next candidate found or lost since the last call; false when none is.
    bool next(IceRelayEvent& out) noexcept;
    // Every allocation's first Allocate has ended (allocated, refused or timed out) and next() has given every
    // candidate found, so none is still to come: with IceGatherer::done(), the agent's end of local candidates.
    [[nodiscard]] bool done() const noexcept;

    // ICE completed on (base, remote) (section 8.3.1). A relayed base binds a channel to the remote (RFC 8445 section
    // 7.2.1 defers channels until completion); release_ns later every other allocation is deleted and the selected one
    // keeps only the remote's permission.
    void complete(const Endpoint& base, const Endpoint& remote, u64 now_ns) noexcept;
    // The session ended: every allocation is deleted.
    void release(u64 now_ns) noexcept;
    // The host's address under `base` is gone (S84): its allocations end at once, nothing more leaves them, and their
    // relayed candidates are reported Lost. False when no allocation was made from it.
    bool lose_base(const Endpoint& base) noexcept;

    // IcePermits (section 7.2.1), for IceConfig::permits.
    [[nodiscard]] IcePermission permission(const Endpoint& relayed, const IpAddress& peer) const noexcept override;
    [[nodiscard]] bool ask(const Endpoint& relayed, const IpAddress& peer, u64 now_ns) noexcept override;

    [[nodiscard]] usize relay_count() const noexcept { return m_relays.size(); }
    // Answers send() held for a permission in flight and sent once it was granted.
    [[nodiscard]] u64 held_answers() const noexcept { return m_held_answers; }
    // The allocation behind relayed candidate `relayed`, for its counters and state; null when none is.
    [[nodiscard]] const TurnClient* client(const Endpoint& relayed) const noexcept;

private:
    enum class Phase : u8
    {
        Due,        // its Allocate waits for Ta
        Allocating, // in flight
        Allocated,
        Ended, // refused, timed out, expired, lost, released, or its base gone
    };

    struct Asked
    {
        IpAddress peer;
        IcePermission state = IcePermission::Asked;
    };

    class Output final : public TurnClientOutput
    {
    public:
        void to_server(u32 socket, const Endpoint& server, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept override;
        void on_data(const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn) noexcept override;
        void on_state(TurnClientState state) noexcept override;
        void on_permission(const IpAddress& peer, const TurnError& error) noexcept override;
        [[nodiscard]] bool pace(TurnPace pace, u64 now_ns) noexcept override;
        [[nodiscard]] u64 pace_at_ns(TurnPace pace) const noexcept override;

        IceRelay* relay = nullptr;
        u8 index = 0U;
    };

    struct Relay
    {
        Endpoint base;
        u8 server = 0U; // index in IceRelayConfig::servers
        Phase phase = Phase::Due;
        bool first_ended = false;
        bool released = false; // deleted by this relay, never reported as lost by the server
        Endpoint relayed[2];   // IPv4, IPv6 (port 0 for none), as reported
        u64 due_ns = kNeverNs; // the client's next timer
        TurnClient* client = nullptr;
        Output output;
        u8* held = nullptr; // kIceMaxHeldBytes: an answer waiting for its peer's permission
        usize held_size = 0U;
        Endpoint held_peer;
        Ecn held_ecn = Ecn::NotEct;
        cont::FixedArray<Asked, kIceMaxRemote> asked;
    };

    [[nodiscard]] isize find_relayed(const Endpoint& relayed) const noexcept;
    void push(IceRelayEventKind kind, const IceGathered& candidate, const Endpoint& related) noexcept;
    void on_state(Relay& relay, TurnClientState state) noexcept;
    void on_allocated(Relay& relay) noexcept;
    void end(Relay& relay) noexcept;
    void timers(Relay& relay, u64 now_ns) noexcept;
    void flush(Relay& relay, u64 now_ns) noexcept;
    void note(Relay& relay, const IpAddress& peer, IcePermission state) noexcept;

    IceRelayConfig m_config;
    IceRelayOutput& m_output;
    IcePacer m_own_pacer;
    IcePacer* m_pacer = &m_own_pacer;
    bool m_ready = false;
    // A Ta slot already claimed for the request the next call into a client asks for: the first Allocate's, or the
    // check's whose permission IceAgent asks (section 7.2.1). Taken by that request's pace, else dropped after the
    // call.
    bool m_claimed = false;
    u64 m_revision = 0U;
    u64 m_held_answers = 0U;
    bool m_completed = false;       // complete() was called: nothing more is allocated
    u64 m_release_at_ns = kNeverNs; // complete()'s release_ns, then kNeverNs once done
    isize m_selected = -1;          // the relay complete() selected, -1 for none
    IpAddress m_selected_peer;
    // What a client's on_data reported during on_datagram: the peer and its bytes.
    bool m_data_seen = false;
    Endpoint m_data_peer;
    cont::ConstSpan<u8> m_data;
    Ecn m_data_ecn = Ecn::NotEct;
    cont::FixedArray<Relay, kIceMaxRelays> m_relays;
    cont::FixedArray<IceGathered, kIceMaxLocal> m_bases;
    cont::FixedArray<IceRelayEvent, kIceMaxRelays * 5U> m_events; // an allocation: 2 relayed, 1 reflexive, 2 lost
    usize m_event_next = 0U;
};

} // namespace crd::net
