#pragma once

// crd-net -- ICE's relayed candidates (NET-REACH; contract: docs/design/network-foundation.md#ice-relay; RFC 8445
// sections 5.1.1.2, 7.2.1, 7.3.1.2 and 8.3, RFC 8656). One TURN allocation (S86's TurnClient) from each host candidate
// to each TURN server of its family, shared by every ICE session of the host that uses it (its users: RFC 8656
// section 7.2 makes one allocation per 5-tuple, and the sessions share the host's sockets): its relayed addresses are
// relayed candidates of each user, its mapped address a server-reflexive one, the permissions IceAgent's checks from a
// relayed base need are asked in those checks' Ta slots, and what an agent or a connection sends from a relayed base
// goes through it. Sans I/O like IceAgent and IceGatherer: datagrams and times in, datagrams to the servers out
// through IceRelayOutput. A server over a stream (TCP or TLS: TurnClientConfig::stream; S89 decision 8) carries each
// allocation on a connection of its own, which ends with it; its mapped address is the connection's, never a UDP
// server-reflexive candidate, and a server without the resources is asked for no Binding instead.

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

inline constexpr usize kIceMaxRelays = 8U;    // allocations one relay holds: host candidates x TURN servers
inline constexpr u32 kIceRelayedSockets = 2U * kIceMaxRelays; // relayed addresses: an IPv4 and an IPv6 one each
inline constexpr u32 kIceMaxRelayUsers = 64U; // sessions sharing them: every session of an IceHost
// An answer held for a permission in flight (IceRelay::send): a Binding success with SOFTWARE fits.
inline constexpr usize kIceMaxHeldBytes = 1200U;

struct IceRelayConfig
{
    memory::IAllocator* allocator = nullptr; // each allocation's tables (TurnClient) and the users'; required
    // The TURN servers, the most preferred first (at most kIceMaxServers): each one's address, long-term credentials
    // and allocation options, every user's (an allocation keeps the credentials it was made with: section 7.2). Its
    // spans outlive the relay.
    cont::ConstSpan<TurnClientConfig> servers;
    u32 users = kIceMaxRelayUsers;   // users at once, numbered from 0: 1 to kIceMaxRelayUsers
    u64 ta_ns = 50'000'000U;         // section 14.2: an Allocate is a new transaction of a user's Ta
    u64 release_ns = 3'000'000'000U; // section 8.3.1: what completion leaves unselected is deleted this long after
    // The host's floor (section 14.2), which every transaction no user's Ta pays claims (refreshes, deletes, channels,
    // and the retries of an allocation whose user left); null: none.
    IceFloor* floor = nullptr;
};

class IceRelayOutput
{
public:
    virtual ~IceRelayOutput() = default;
    // A datagram for TURN server `server` over UDP from host candidate `base`'s socket.
    virtual void to_server(const Endpoint& base, const Endpoint& server, cont::ConstSpan<u8> bytes,
                           Ecn ecn) noexcept = 0;
    // One whole message, unpadded, for TURN server `server` over a stream (TurnClientConfig::stream) on entry
    // `entry`'s connection (below kIceMaxRelays): the owner makes the connection from host candidate `base`'s address
    // when none stands (the entry's first message since its connection ended), writes the message padded to four, and
    // hands each whole message the server sends to on_stream().
    virtual void to_stream(u32 entry, const Endpoint& base, const Endpoint& server,
                           cont::ConstSpan<u8> bytes) noexcept = 0;
    // Entry `entry`'s allocation ended, and its connection with it (one connection per allocation): a FIN after what
    // was written, or with `reset` a reset (a request unanswered for Ti, RFC 8489 section 6.2.2, or a base lost or
    // closed). Never called for an end the owner reported (on_stream_closed), and the owner calls nothing of the
    // relay's from inside it.
    virtual void end_stream(u32 entry, bool reset) noexcept = 0;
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

// A relayed socket's (IceRelay::relayed_socket) address, the host candidate its allocation is made from and its TURN
// server.
struct IceRelayRoute
{
    Endpoint relayed;
    Endpoint base;
    Endpoint server;
    bool dont_fragment = false; // the server took DONT-FRAGMENT (TurnClient::dont_fragment)
    bool stream = false;        // the allocation rides its entry's stream connection (TurnClientConfig::stream)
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
    // The spans of `config` must outlive the relay. ready() is false without an allocator, with too many servers or
    // users, or when the allocator refuses the users' table.
    IceRelay(const IceRelayConfig& config, IceRelayOutput& output) noexcept;
    ~IceRelay() override;
    IceRelay(const IceRelay&) = delete;
    IceRelay& operator=(const IceRelay&) = delete;
    IceRelay(IceRelay&&) = delete;
    IceRelay& operator=(IceRelay&&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    // A host candidate bound to its socket: an allocation from it to each TURN server of its family, which every user
    // still gathering (joined and not completed) waits for, each in an entry of its own: a new one, or one a removed
    // base freed (remove_base) once every user was told its candidates lost. False when it is not a host candidate
    // with a port, it is known, the relay knows kIceMaxLocal bases, or a server of its family finds no entry (the
    // others are made).
    bool add_base(const IceGathered& host) noexcept;
    // The socket of host candidate `base` is closed (S84 decision 9's reclaim, or the application's): lost (lose_base)
    // if it was not, its entries freed for later bases and the base forgotten, each user that selected a pair on them
    // left with none. Nothing is sent: the 5-tuple is gone, and what its server holds expires there. False when the
    // relay does not know it.
    bool remove_base(const Endpoint& base) noexcept;

    // Session `user` takes the relay's allocations (section 5.1.1.2), its Ta `pacer` (shared with its agent and
    // gatherer) paying for each Allocate it waits for: those already made are its candidates at once (next()), any
    // other is made again for it, a first Allocate a transaction of the Ta of a user waiting for it. Its `gatherer`
    // takes each allocation's mapped address as a server-reflexive candidate under its preferences, and section
    // 5.1.1.2's Binding request when a server lacks the resources for an allocation; null: neither. `pacer` and
    // `gatherer` outlive the user's leave(). False when `user` is out of range or joined.
    bool join(u32 user, IcePacer& pacer, IceGatherer* gatherer) noexcept;
    // Session `user` ended: its channel is unbound unless another user selected the same, and it holds nothing more.
    void leave(u32 user, u64 now_ns) noexcept;

    // Starts the next Allocate each waiting user's Ta allows, runs every allocation's retransmissions, refreshes and
    // keepalives, and deletes what completion left unselected; call again at deadline_ns(), and after on_datagram().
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
    // A whole message (turn_frame's, its padding included) on stream entry `entry`'s connection (to_stream), taken as
    // on_datagram takes a UDP server's datagram; Ignored for an entry that is no stream server's or has no connection.
    [[nodiscard]] IceRelayResult on_stream(u32 entry, cont::ConstSpan<u8> message, u64 now_ns,
                                           IceRelayed& out) noexcept;
    // Stream entry `entry`'s connection ended (the server's end, a reset or failure, a connection never made): its
    // allocation ends with it (TurnClient::on_closed), its relayed candidates are lost, and a user joining has it made
    // anew on a new connection. False when the entry is no stream server's or its allocation had ended.
    bool on_stream_closed(u32 entry, u64 now_ns) noexcept;
    // Sends `data` from relayed candidate `relayed` to `peer`: a check or its answer, or a connection's datagram on a
    // selected relayed pair (ChannelData once complete() bound its channel). The peer's check can arrive once the
    // server installed the permission and before its answer reaches the client: the agent's answer to it (at most
    // kIceMaxHeldBytes, the latest one) is held and sent when the permission is granted, counted as Sent.
    // `dont_fragment`: a Send indication carrying DONT-FRAGMENT, never ChannelData and never held (a path MTU probe).
    [[nodiscard]] TurnSend send(const Endpoint& relayed, const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn,
                                u64 now_ns, bool dont_fragment = false) noexcept;

    // The next candidate of `user` found or lost since its last call; false when none is.
    bool next(u32 user, IceRelayEvent& out) noexcept;
    // Every allocation `user` waited for has ended its first Allocate (allocated, refused or timed out) and next() has
    // given it every candidate found, so none is still to come: with IceGatherer::done(), the agent's end of local
    // candidates. False for a user not joined.
    [[nodiscard]] bool done(u32 user) const noexcept;

    // ICE of `user` completed on (base, remote) (section 8.3.1): it waits for no allocation more. A relayed base binds
    // a channel to the remote (RFC 8445 section 7.2.1 defers channels until completion), asked for again while the
    // pair stays selected on that allocation if the server refused it or no number was free (S89 decision 6; the data
    // goes as Send indications meanwhile). release_ns later the user is settled; once every joined user is, each
    // allocation no settled user selected is deleted, and a selected one keeps the permissions of its users' remotes
    // alone.
    void complete(u32 user, const Endpoint& base, const Endpoint& remote, u64 now_ns) noexcept;
    // Every user leaves and every allocation is deleted.
    void release(u64 now_ns) noexcept;
    // The host's address under `base` is gone (S84): its allocations end at once, nothing more leaves them, and their
    // relayed candidates are reported Lost. False when no allocation was made from it.
    bool lose_base(const Endpoint& base) noexcept;
    // The address is back under the same socket (S84), every allocation its loss ended made the relay's again, each
    // user still gathering waiting for it as for a base added: one whose lifetime has not passed is resumed by a
    // refresh at once while a user still gathers or checks (TurnClient::resume; the 5-tuple's allocation outlived the
    // absence, so an Allocate would meet 437), its relayed candidates told anew once the server answers, or made anew
    // after a 437 (the server holds none); any other the server may hold is deleted (a 437 to that as good, section
    // 8.3) and made anew once that is answered; one with none is made anew. False when none was lost there.
    bool restore_base(const Endpoint& base, u64 now_ns) noexcept;

    // IcePermits (section 7.2.1), for IceConfig::permits.
    [[nodiscard]] IcePermission permission(const Endpoint& relayed, const IpAddress& peer) const noexcept override;
    [[nodiscard]] bool ask(const Endpoint& relayed, const IpAddress& peer, u64 now_ns) noexcept override;

    [[nodiscard]] usize relay_count() const noexcept { return m_relays.size(); }
    // The relay's own Ta budget on the host's floor: what its refreshes, deletes and channels claim, and the retries of
    // an allocation whose user left.
    [[nodiscard]] const IcePacer& pacer() const noexcept { return m_own_pacer; }
    // Answers send() held for a permission in flight and sent once it was granted.
    [[nodiscard]] u64 held_answers() const noexcept { return m_held_answers; }
    // Whether `address` is one of its TURN servers (IceRelayConfig::servers).
    [[nodiscard]] bool is_server(const Endpoint& address) const noexcept;
    // The allocation behind relayed candidate `relayed`, for its counters and state; null when none is.
    [[nodiscard]] const TurnClient* client(const Endpoint& relayed) const noexcept;
    // Whether an allocation from host candidate `base` is made, or one that stood has its delete unanswered: its
    // server's channel data may arrive there (RFC 9443 section 3, MultiplexHandler::channel_sockets). An allocation
    // that expired or met 437, or is deleted before its Allocate's answer or after its base was lost, is none: what its
    // server sends then reaches QUIC as a datagram of no connection.
    [[nodiscard]] bool allocated_on(const Endpoint& base) const noexcept;

    // Relayed sockets (S92): each relayed address a standing allocation holds is numbered 2 x its entry + its family's
    // (IPv4 0, IPv6 1), below kIceRelayedSockets; an entry keeps its number until remove_base frees it, and a later
    // base's allocation in it takes the number on.
    // The number of relayed address `relayed`; -1 when no allocation holds it now.
    [[nodiscard]] isize relayed_socket(const Endpoint& relayed) const noexcept;
    // Relayed socket `number`'s route; false when no allocation holds it now.
    [[nodiscard]] bool relayed_route(u32 number, IceRelayRoute& out) const noexcept;
    // The channel bound from relayed socket `number` to `peer`, and until when in `until_ns`; 0 for none, for a peer of
    // the other family, and for one no joined user selected (a leaver's, still bound at the server until it expires).
    [[nodiscard]] u16 channel(u32 number, const Endpoint& peer, u64 now_ns, u64& until_ns) const noexcept;
    // Changes whenever an allocation is made or ends, a channel is bound or fails, and a user leaves: what a route
    // found before (RelayHint) rests on, with its channel's expiry.
    [[nodiscard]] u64 routes() const noexcept { return m_routes; }

private:
    enum class Phase : u8
    {
        Due,        // its Allocate waits for the Ta of a user waiting for it
        Allocating, // in flight
        Allocated,
        Ended, // none: refused, timed out, expired, lost, released or never wanted; made again for a user joining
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
        void on_channel(const Endpoint& peer, u16 channel, const TurnError& error) noexcept override;
        [[nodiscard]] bool pace(TurnPace pace, u64 now_ns) noexcept override;
        [[nodiscard]] u64 pace_at_ns(TurnPace pace) const noexcept override;

        IceRelay* relay = nullptr;
        u8 index = 0U;
    };

    struct Relay
    {
        Endpoint base;  // port 0: a free entry (remove_base), with no client
        u8 server = 0U; // index in IceRelayConfig::servers
        Phase phase = Phase::Ended;
        bool lost = false;     // its base is gone: never made again unless restore_base resumes it
        bool carried = false;  // released while allocated: what its server relays until the delete's answer is taken
        bool released = false; // deleted by this relay or its client, never reported as lost by the server
        bool refused = false;  // its client reported a selected pair's ChannelBind refused since rebind() last ran
        u32 starter = 0U;      // the user whose Ta paid for its Allocate: its retries are that user's
        // Counts the times the entry was allocated, whatever its base: what each user was told of is of one of them.
        u32 epoch = 0U;
        Endpoint relayed[2];   // IPv4, IPv6 (port 0 for none), as reported
        u64 due_ns = kNeverNs; // the client's next timer, or bind_ns if earlier
        TurnClient* client = nullptr;
        Output output;
        u8* held = nullptr; // kIceMaxHeldBytes: an answer waiting for its peer's permission
        usize held_size = 0U;
        Endpoint held_peer;
        Ecn held_ecn = Ecn::NotEct;
        Asked* asked = nullptr; // this allocation's, the server's TurnClientConfig::permissions of them at most
        u32 asked_count = 0U;
        u64 bind_ns = kNeverNs; // the earliest bind_ns of the users selecting it
    };

    struct User
    {
        IcePacer* pacer = nullptr; // null: not joined
        IceGatherer* gatherer = nullptr;
        u32 owed = 0U;          // bit i: it waits for relay i's first outcome
        bool completed = false; // complete() was called
        bool settled = false;   // and release_ns has passed since
        u64 settle_ns = kNeverNs;
        isize selected = -1;             // the relay complete() selected, -1 for none
        u32 selected_epoch = 0U;         // and its epoch then: a later allocation of that relay is not the pair's
        Endpoint remote;                 // and its remote
        u64 bind_ns = kNeverNs;          // when the pair's channel, refused or never given a number, is asked again
        u64 refused_wait_ns = 0U;        // a refusal rebind() has not timed yet: its wait (kNeverNs: none again)
        u32 epoch[kIceMaxRelays] = {};   // the relay's epoch it was last told of
        Endpoint told[kIceMaxRelays][2]; // the relayed candidates it was told of and not told lost
        bool reflexive_due = false;      // a server-reflexive candidate waits for next()
        IceGathered reflexive;
    };

    [[nodiscard]] isize find_relayed(const Endpoint& relayed) const noexcept;
    // Whether relay `relay`'s server is over a stream.
    [[nodiscard]] bool streamed(const Relay& relay) const noexcept { return m_config.servers[relay.server].stream; }
    // What on_datagram and on_stream do with a message of relay `relay`'s server.
    [[nodiscard]] IceRelayResult take(Relay& relay, const Endpoint& source, cont::ConstSpan<u8> message, Ecn ecn,
                                      u64 now_ns, IceRelayed& out) noexcept;
    // Ends the stream allocation of relay `relay` with its connection (TurnClient::on_closed): with `tell` the owner
    // resets the connection (end_stream), without it the end is the owner's own report.
    void close_stream(Relay& relay, bool tell) noexcept;
    // An entry for a new base's allocation: a free one no user still has to be told lost, else a new one; -1 for none.
    [[nodiscard]] isize free_entry() noexcept;
    // Entry `index`'s allocation from `base` to server `server`, which every user still gathering waits for.
    void make(usize index, const Endpoint& base, usize server) noexcept;
    [[nodiscard]] bool joined(u32 user) const noexcept;
    // Whether `user`'s completion selected a pair on relay `index`'s allocation, which stands.
    [[nodiscard]] bool selecting(u32 user, usize index) const noexcept;
    // Binds the channel of `user`'s selected pair; with no number given, asks again TurnClient::kServerWaitNs later.
    [[nodiscard]] bool bind(Relay& relay, User& user, u64 now_ns) noexcept;
    // Times the refusals reported since its last run and binds each selected pair whose bind_ns is due: the
    // relay's bind_ns, its earliest next.
    [[nodiscard]] u64 rebind(Relay& relay, u64 now_ns) noexcept;
    // Whether next() has something for `user`: a relayed candidate, lost or found, or a reflexive one.
    [[nodiscard]] bool owes(const User& user) const noexcept;
    // Makes relay `index` due again for the users joined since it ended, when its client is idle.
    void revive(usize index) noexcept;
    void on_state(Relay& relay, TurnClientState state) noexcept;
    void on_allocated(Relay& relay) noexcept;
    void end(Relay& relay) noexcept;
    void delete_allocation(Relay& relay, u64 now_ns) noexcept;
    void timers(Relay& relay, u64 now_ns) noexcept;
    void flush(Relay& relay, u64 now_ns) noexcept;
    void note(Relay& relay, const IpAddress& peer, IcePermission state) noexcept;
    // Section 8.3.1 once no joined user still gathers or checks: deletes each allocation no settled user selected and
    // forgets every permission but those of the selected ones' remotes.
    void prune(u64 now_ns) noexcept;
    // The pacer that pays for relay `index`'s retries: its starter's while joined, else the relay's own on the floor.
    [[nodiscard]] IcePacer& retry_pacer(const Relay& relay) noexcept;

    IceRelayConfig m_config;
    IceRelayOutput& m_output;
    IcePacer m_own_pacer;
    bool m_ready = false;
    // A Ta slot already claimed for the request the next call into a client asks for: the first Allocate's, or the
    // check's whose permission IceAgent asks (section 7.2.1). Taken by that request's pace, else dropped after the
    // call.
    bool m_claimed = false;
    // A stream allocation's end the owner already knows of is being taken (on_stream_closed, close_stream): its
    // client's end tells the owner nothing.
    bool m_quiet = false;
    u64 m_revision = 0U;
    u64 m_routes = 1U; // never 0, which a RelayHint holds for none
    u64 m_held_answers = 0U;
    // What a client's on_data reported during on_datagram: the peer and its bytes.
    bool m_data_seen = false;
    Endpoint m_data_peer;
    cont::ConstSpan<u8> m_data;
    Ecn m_data_ecn = Ecn::NotEct;
    User* m_users = nullptr; // m_config.users of them
    cont::FixedArray<Relay, kIceMaxRelays> m_relays;
    cont::FixedArray<IceGathered, kIceMaxLocal> m_bases;
};

} // namespace crd::net
