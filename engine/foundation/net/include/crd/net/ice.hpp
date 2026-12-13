#pragma once

// crd-net -- ICE (NET-REACH; contract: docs/design/network-foundation.md#ice; RFC 8445, Trickle ICE RFC 8838, consent
// freshness RFC 7675, the shared socket's demultiplexing RFC 9443). The agent that finds a path between two hosts
// behind NATs: it pairs the candidates both sides gathered and trickled, checks each pair with an authenticated STUN
// Binding transaction on the socket QUIC uses, learns peer-reflexive candidates from the checks, nominates one valid
// pair (the controlling side) and keeps the peer's consent on it. Sans I/O and allocation-free like STUN: datagrams
// and times in, datagrams out, every table fixed in size.
//
//   ice_priority, ice_pair_priority  sections 5.1.2.1 and 6.1.2.3.
//   ice_demultiplex                  the first byte of a datagram on the shared socket: STUN, TURN channel data or
//                                    QUIC (RFC 9443; the socket sends no grease_quic_bit, decision S80.3).
//   IceAgent                         one ICE session: one data stream of one component (decision S81.1), full or
//                                    lite (sections 2.5, 5.2, 6.2, 7.3.2 and 8.2: host candidates alone, no checks).

#include <crd/containers/fixed_array.hpp>
#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/crypto/provider.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/stun.hpp>

#include <atomic>

namespace crd::net
{

enum class IceCandidateType : u8
{
    Host,
    ServerReflexive,
    PeerReflexive,
    Relayed,
};

// Section 5.1.2.2's recommended type preferences: 126 host, 110 peer reflexive, 100 server reflexive, 0 relayed.
[[nodiscard]] constexpr u32 ice_type_preference(IceCandidateType type) noexcept
{
    switch (type)
    {
        case IceCandidateType::Host:
            return 126U;
        case IceCandidateType::PeerReflexive:
            return 110U;
        case IceCandidateType::ServerReflexive:
            return 100U;
        case IceCandidateType::Relayed:
            return 0U;
    }
    return 0U;
}

// Section 5.1.2.1: 2^24 type preference + 2^8 local preference (0 to 65535) + 256 - component ID (1 to 256).
[[nodiscard]] constexpr u32 ice_priority(IceCandidateType type, u32 local_preference, u32 component) noexcept
{
    return (ice_type_preference(type) << 24U) + ((local_preference & 0xFFFFU) << 8U) + (256U - component);
}

// Section 6.1.2.3: 2^32 MIN(G, D) + 2 MAX(G, D) + (G > D ? 1 : 0), G the controlling agent's candidate's priority.
[[nodiscard]] constexpr u64 ice_pair_priority(u32 controlling, u32 controlled) noexcept
{
    const u64 low = (controlling < controlled) ? controlling : controlled;
    const u64 high = (controlling < controlled) ? controlled : controlling;
    return (low << 32U) + 2U * high + ((controlling > controlled) ? 1U : 0U);
}

enum class IceDatagram : u8
{
    Stun,        // 0 to 3
    TurnChannel, // 64 to 79 from a TURN server this socket uses
    Quic,        // 64 to 127 (from anyone else) and 192 to 255: the QUIC bit set
    Other,       // DTLS, RTP, ZRTP or nothing: never on a Cerid shared socket, dropped
};

// RFC 9443 section 3's demultiplexing of a datagram whose first byte is `first`, arriving from a TURN server this
// socket allocated on (`from_turn_server`) or from anyone else.
[[nodiscard]] constexpr IceDatagram ice_demultiplex(u8 first, bool from_turn_server) noexcept
{
    if (first <= 3U)
    {
        return IceDatagram::Stun;
    }
    if (first >= 64U && first <= 79U && from_turn_server)
    {
        return IceDatagram::TurnChannel;
    }
    return ((first >= 64U && first <= 127U) || first >= 192U) ? IceDatagram::Quic : IceDatagram::Other;
}

inline constexpr usize kIceMaxFoundation = 32U; // RFC 8839: 1 to 32 ice-chars
inline constexpr usize kIceMinUfrag = 4U;       // RFC 8839 section 5.4: 4 to 256 ice-chars
inline constexpr usize kIceMinPassword = 22U;   // 22 to 256 ice-chars
inline constexpr usize kIceMaxCredential = 256U;
inline constexpr usize kIceMaxPairs = 100U;    // section 6.1.2.5's default limit, the most a session holds
inline constexpr usize kIceMaxLocal = 32U;     // gathered and learnt peer-reflexive local candidates
inline constexpr usize kIceMaxRemote = 32U;    // signalled and learnt peer-reflexive remote candidates
inline constexpr usize kIceConsentChecks = 8U; // outstanding consent requests: 30 s of 4 s periods

// ice-char text: ALPHA / DIGIT / "+" / "/" (RFC 8839 section 5.1).
[[nodiscard]] bool ice_chars(cont::ConstSpan<u8> text) noexcept;

struct IceFoundation
{
    u8 bytes[kIceMaxFoundation] = {};
    u8 size = 0U;

    [[nodiscard]] cont::ConstSpan<u8> span() const noexcept { return cont::ConstSpan<u8>(bytes, size); }
    // 1 to 32 ice-chars; false (and empty) otherwise.
    bool assign(cont::ConstSpan<u8> text) noexcept;
    friend bool operator==(const IceFoundation&, const IceFoundation&) noexcept;
};

struct IceCandidate
{
    IceCandidateType type = IceCandidateType::Host;
    Endpoint address; // the transport address
    u32 priority = 0U;
    IceFoundation foundation;
};

// A candidate this host gathered (section 5.1.1): a host candidate on a local socket, a server-reflexive one a STUN
// server reported for that socket, or a relayed one a TURN server allocated.
struct IceGathered
{
    IceCandidateType type = IceCandidateType::Host; // never PeerReflexive: those are learnt from checks
    Endpoint address;
    Endpoint base;   // the local socket it was gathered on: the address itself for host and relayed candidates
    Endpoint server; // the STUN or TURN server for reflexive and relayed candidates (their foundation's input)
    u16 local_preference = 65535U; // section 5.1.2.1: unique among candidates of one type (RFC 8421 for dual stack)
    // A base the agent sends from and answers on but never signals or pairs itself (a private host address kept from
    // the peer; its server-reflexive candidate is paired through it).
    bool conceal = false;
};

enum class IceRole : u8
{
    Controlling,
    Controlled,
};

enum class IceState : u8
{
    Running,
    Completed, // a pair is selected
    Failed,
};

enum class IceFailure : u8
{
    None,
    NoPath,         // every pair failed, both sides' candidates are all in and no pair is valid
    Nomination,     // a nominating check failed (section 7.2.5.3.4)
    ConsentExpired, // no authenticated answer on the selected pair for the consent expiry (RFC 7675 section 5.1)
    ConsentRevoked, // an authenticated 403 on the selected pair (RFC 7675 section 5.2)
    BaseLost,       // the selected pair's base, or the nominated one's, left the host (lose_base): restart (section 9)
};

enum class IcePairState : u8
{
    Frozen,
    Waiting,
    InProgress,
    Succeeded,
    Failed,
};

// Section 14.2's floor across sessions: the new transactions of every agent a host drives together go at most once per
// interval (5 ms), "as though there were one global Ta value for pacing all agents". A host's own (IceHost), or one
// shared by the hosts of a process's I/O loops (IceHostConfig::floor: decision S83.5), which must read one monotonic
// clock. Joined to each session's IcePacer. A transaction claims it: two claims, from any threads, never both succeed
// within an interval.
class IceFloor
{
public:
    explicit IceFloor(u64 interval_ns = 5'000'000U) noexcept : m_interval_ns(interval_ns) {}
    IceFloor(const IceFloor&) = delete;
    IceFloor& operator=(const IceFloor&) = delete;
    IceFloor(IceFloor&&) = delete;
    IceFloor& operator=(IceFloor&&) = delete;
    ~IceFloor() = default;

    [[nodiscard]] u64 interval_ns() const noexcept { return m_interval_ns; }
    // When the next new transaction of any session may go.
    [[nodiscard]] u64 next_ns() const noexcept { return m_next_ns.load(std::memory_order_relaxed); }
    // A new transaction at `now_ns`: true, and every session waits until now_ns + the interval, when `now_ns` reached
    // the floor's next time and no other claim took it first.
    [[nodiscard]] bool claim(u64 now_ns) noexcept
    {
        u64 next = m_next_ns.load(std::memory_order_relaxed);
        while (now_ns >= next)
        {
            if (m_next_ns.compare_exchange_weak(next, now_ns + m_interval_ns, std::memory_order_relaxed))
            {
                return true;
            }
        }
        return false;
    }

private:
    u64 m_interval_ns;
    std::atomic<u64> m_next_ns{0U};
};

// Section 14.2's Ta budget: one new STUN transaction (a gathering request or a check) per Ta in one session. The
// session's IceGatherer and IceAgent share one, so trickled gathering and checks never together exceed it; each
// claims it at its own Ta. Joined to a host's IceFloor, every new transaction also claims the floor: a consent request
// (paced by its own period, not by Ta) the floor alone. A claim comes before anything the transaction starts.
struct IcePacer
{
    u64 next_ns = 0U;          // when the session's next new transaction may go
    IceFloor* floor = nullptr; // the host's floor across sessions; null: none (a session driven alone)
    u64 claims = 0U;           // the transactions that claimed it: what a host's turn order follows

    // When the next transaction Ta paces may go: the later of the session's Ta and the host's floor.
    [[nodiscard]] u64 at() const noexcept
    {
        return (floor_at() > next_ns) ? floor_at() : next_ns;
    }
    [[nodiscard]] bool due(u64 now_ns) const noexcept { return now_ns >= at(); }
    // When any new transaction may go by the host's floor alone.
    [[nodiscard]] u64 floor_at() const noexcept { return (floor != nullptr) ? floor->next_ns() : 0U; }
    // A new transaction Ta paces at `now_ns`: true, the session then waiting `ta_ns` and every session of the host the
    // floor, when both allow it; false, nothing spent, when either holds it (another loop may claim the floor first).
    [[nodiscard]] bool claim(u64 now_ns, u64 ta_ns) noexcept
    {
        if (now_ns < next_ns || !claim_floor(now_ns))
        {
            return false;
        }
        next_ns = now_ns + ta_ns;
        return true;
    }
    // Another new transaction at `now_ns`: true, every session of the host then waiting the floor, when it allows it.
    [[nodiscard]] bool claim_floor(u64 now_ns) noexcept
    {
        if (floor != nullptr && !floor->claim(now_ns))
        {
            return false;
        }
        ++claims;
        return true;
    }
};

// The session's randomness: the CSPRNG, or for a deterministic run (tests, the fuzz targets, NET-SIM) a SipHash PRF
// over a counter under a kPrfKeyBytes seed, as QUIC's entropy_seed.
class IceEntropy
{
public:
    // False when the seed is not a PRF key.
    [[nodiscard]] bool init(cont::ConstSpan<u8> seed) noexcept;
    [[nodiscard]] bool draw(cont::Span<u8> out) noexcept;

private:
    crypto::PrfKey m_key;
    u64 m_counter = 0U;
    bool m_seeded = false;
};

// Section 7.2.1: a check from a relayed candidate goes only once its TURN server holds a permission toward the remote
// candidate's IP address. Where that permission stands, as IceRelay keeps it.
enum class IcePermission : u8
{
    Absent,  // never asked, or no longer kept: ask() in the check's Ta slot
    Asked,   // its CreatePermission is in flight: the check waits, spending no Ta
    Granted, // installed and kept until ICE concludes: the check goes
    Refused, // refused, timed out or lost with its allocation: the pair fails
};

class IcePermits
{
public:
    virtual ~IcePermits() = default;
    [[nodiscard]] virtual IcePermission permission(const Endpoint& relayed, const IpAddress& peer) const noexcept = 0;
    // Sends the CreatePermission (a TURN transaction, paced as the check it precedes); false when it cannot be asked
    // (no allocation behind `relayed`, a full table): the pair fails.
    [[nodiscard]] virtual bool ask(const Endpoint& relayed, const IpAddress& peer, u64 now_ns) noexcept = 0;
};

struct IceTimers
{
    u64 ta_ns = 50'000'000U; // section 14.2: one new check per Ta
    // Controlling: the best valid pair is nominated once no pair of higher priority can still succeed, or this long
    // after the first valid pair (section 8.1.1 leaves the stopping criterion to the agent; decision S81.6).
    u64 nomination_wait_ns = 500'000'000U;
    u64 consent_interval_ns = 5'000'000'000U; // RFC 7675: 5 s, each period drawn from 0.8 to 1.2 of it, never < 4 s
    u64 consent_expiry_ns = 30'000'000'000U;  // RFC 7675: consent lasts 30 s from the last authenticated answer
    u64 release_ns = 3'000'000'000U;          // section 8.3.1: other bases stop answering this long after completion
    StunTimers stun;                          // a check's retransmissions (the RTO from section 14.3, >= 500 ms)
};

struct IceConfig
{
    // Section 6.1.1: the initiating agent's side controls when both agents are full or both lite; otherwise the full
    // agent controls and the lite one is controlled, whatever this says.
    IceRole role = IceRole::Controlling;
    bool peer_lite = false; // the peer is a lite agent (RFC 8839's "ice-lite")
    // This agent is a lite implementation (S90): host candidates alone, one per IP address; it sends no check and no
    // consent request and answers the peer's, a full peer's first authenticated nomination selecting its pair.
    bool lite = false;
    usize max_pairs = kIceMaxPairs; // section 6.1.2.5's configurable limit, at most kIceMaxPairs
    IceTimers timers;
    cont::ConstSpan<u8> software;     // SOFTWARE on responses (valid text); empty for none
    cont::ConstSpan<u8> entropy_seed; // kPrfKeyBytes for a deterministic run (tests, NET-SIM); empty: the CSPRNG
    IcePacer* pacer = nullptr;        // the session's Ta budget shared with its IceGatherer; null: the agent's own
    // Relayed bases' TURN permissions (IceRelay), asked before a check from one (section 7.2.1); null: checks from a
    // relayed base go at once (its relay keeps the permissions itself).
    IcePermits* permits = nullptr;
};

// A datagram to send: from the local socket `from` (a base) to `to`.
struct IceTransmit
{
    Endpoint from;
    Endpoint to;
    cont::ConstSpan<u8> bytes; // empty when there is nothing to send
};

struct IcePairInfo
{
    IceCandidate local; // the candidate checks are sent from (a base)
    IceCandidate remote;
    IcePairState state = IcePairState::Frozen;
    u64 priority = 0U;
    bool removed = false; // taken off the checklist by completion
};

class IceAgent
{
public:
    // The spans of `config` must outlive the agent. ready() is false when the entropy could not be drawn.
    explicit IceAgent(const IceConfig& config) noexcept;
    ~IceAgent();
    IceAgent(const IceAgent&) = delete;
    IceAgent& operator=(const IceAgent&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_ready; }
    // This session's credentials (RFC 8839: an 8-character username fragment, a 24-character password, from the
    // CSPRNG: 48 and 144 bits).
    [[nodiscard]] cont::ConstSpan<u8> local_ufrag() const noexcept;
    [[nodiscard]] cont::ConstSpan<u8> local_password() const noexcept;

    // The peer's credentials, once: false when they are not ice-chars of RFC 8839's lengths, or already set.
    bool set_remote_credentials(cont::ConstSpan<u8> ufrag, cont::ConstSpan<u8> password) noexcept;

    // A gathered candidate (RFC 8838 section 9): its priority and foundation computed and written to `out` for the
    // using protocol to trickle (unless concealed), and paired with the remote candidates known. False when the form is
    // wrong (a peer-reflexive type, no port, a server-reflexive base no host candidate has), it is redundant (its
    // address and base those of a known candidate), the table is full, or after end_of_local_candidates() or
    // completion (sections 13 of RFC 8838: nothing is trickled after either).
    bool add_local(const IceGathered& gathered, IceCandidate& out) noexcept;
    void end_of_local_candidates() noexcept
    {
        m_local_ended = true;
        ++m_revision;
    }

    // A trickled remote candidate (RFC 8838 section 11): paired with the local candidates. False when malformed (a
    // priority outside 1 to 2^31 - 1, a foundation not 1 to 32 ice-chars, no port), already known, of a component
    // other than 1 (left out: this agent's data stream has one, decision S81.1), after end_of_remote_candidates(), or
    // the table is full. One with a learnt peer-reflexive candidate's address takes that candidate's place (section 11
    // item 4.A), and so the priority of its pairs.
    bool add_remote(const IceCandidate& candidate, u32 component = 1U) noexcept;
    void end_of_remote_candidates() noexcept
    {
        m_remote_ended = true;
        ++m_revision;
    }

    // The host's address under `base` is gone (S84: removed, or its link lost): every local candidate on it, reflexive
    // ones included, is lost for this generation. Its pairs fail with their checks in flight, its valid pairs leave
    // the valid list (so consent() refuses them at once), and nothing is sent from or answered on it again; a candidate
    // trickled on it later is refused, as is the base's own when it returns (a restart's next generation takes it). A
    // selected pair on it, or a pair being nominated by either side, fails the agent (BaseLost, section 9: the
    // application restarts both sides, as the peer may already have selected that pair). False when no candidate has
    // that base.
    bool lose_base(const Endpoint& base, u64 now_ns) noexcept;
    // Whether a local candidate of `type` holds `local_preference`, so that add_local() would refuse another of that
    // type with it (section 5.1.2: every priority unique): how a base the host gains picks a free one (S84).
    [[nodiscard]] bool preference_used(IceCandidateType type, u16 local_preference) const noexcept;

    // A datagram ice_demultiplex classed as STUN, received on the local socket `base` from `source`. Returns the
    // response to send (from `base` to `source`, written into `out`), or empty bytes.
    [[nodiscard]] IceTransmit on_datagram(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram,
                                          u64 now_ns, cont::Span<u8> out) noexcept;
    // The next request due now (a retransmission, a check paced by Ta, a consent request), written into `out`; empty
    // bytes when none is. Call until it returns none, then again at deadline_ns().
    [[nodiscard]] IceTransmit poll(u64 now_ns, cont::Span<u8> out) noexcept;
    [[nodiscard]] u64 deadline_ns() const noexcept;
    // Changes with every call that may change what the agent sends or when (each non-const one but pacer()): until
    // it does, deadline_ns() holds, so a host polls an agent only when it changed or is due (IceHost::on_timers).
    [[nodiscard]] u64 revision() const noexcept { return m_revision; }
    // Whether `response` answers a check or consent request of this agent still taking answers: a host of several
    // sessions routes responses by it (requests by their username's first fragment, local_ufrag()).
    [[nodiscard]] bool awaits(const StunMessage& response) const noexcept;
    // The Ta budget the agent spends (IceConfig::pacer, or its own): a host joins it to its IceFloor.
    [[nodiscard]] IcePacer& pacer() noexcept { return *m_pacer; }
    // Where its relayed bases' permissions are kept (IceConfig::permits): a host holding the relay checks it.
    [[nodiscard]] const IcePermits* permits() const noexcept { return m_config.permits; }

    [[nodiscard]] IceState state() const noexcept { return m_state; }
    [[nodiscard]] IceFailure failure() const noexcept { return m_failure; }
    [[nodiscard]] IceRole role() const noexcept { return m_role; }
    [[nodiscard]] bool lite() const noexcept { return m_config.lite; }
    [[nodiscard]] bool peer_lite() const noexcept { return m_config.peer_lite; }
    // Two lite agents' updated candidate exchange (section 8.2, RFC 8839 sections 4.4.1.3 and 4.4.2.2): the pair the
    // controlling agent selected, from this agent's candidate at `local` (the "remote-candidates" it signalled) to the
    // peer's at `remote` (its default destination), becomes the one valid and selected pair, and this agent, which
    // takes the peer's choice, the controlled one (the signalling resolved any glare). False with nothing changed
    // unless both agents are lite, the agent has not failed, and both are known candidates of one family, the local
    // one's base still on the host.
    bool conclude(const Endpoint& local, const Endpoint& remote, u64 now_ns) noexcept;
    // The selected pair: the local base to send from and the remote address to send to.
    [[nodiscard]] bool selected(Endpoint& base, Endpoint& remote) const noexcept;
    // Whether application data may go from `base` to `remote` now (RFC 7675, RFC 8445 section 12.1): a valid pair
    // answered authentically within the consent expiry, only the selected pair once there is one, never once failed.
    [[nodiscard]] bool consent(const Endpoint& base, const Endpoint& remote, u64 now_ns) const noexcept;
    // Whether a pair of the agent, checked or valid, runs from `base` to `remote`, whatever its state or consent: the
    // path a QUIC connection over it is bound to (IceHost's PathConsent).
    [[nodiscard]] bool carries(const Endpoint& base, const Endpoint& remote) const noexcept;

    [[nodiscard]] usize pair_count() const noexcept { return m_pairs.size(); }
    [[nodiscard]] IcePairInfo pair_info(usize index) const noexcept;
    [[nodiscard]] usize valid_count() const noexcept { return m_valid.size(); }
    [[nodiscard]] usize local_count() const noexcept { return m_local.size(); }
    [[nodiscard]] const IceCandidate& local(usize index) const noexcept { return m_local[index].candidate; }
    [[nodiscard]] usize remote_count() const noexcept { return m_remote.size(); }
    [[nodiscard]] const IceCandidate& remote(usize index) const noexcept { return m_remote[index].candidate; }

private:
    // One Binding transaction and what its request carried.
    struct Check
    {
        StunTransaction transaction;
        StunAttempt attempt;
        u64 tiebreaker = 0U;
        u32 priority = 0U;
        bool controlling = false;
        bool use_candidate = false;
        bool resend = false; // a 5xx asked for the request again in a new transaction
        bool active = false; // sent, and its end not yet handled
    };

    struct Remote
    {
        IceCandidate candidate;
        bool learnt = false; // peer reflexive from a request (section 7.3.1.3): never paired by itself
    };

    struct Local
    {
        IceCandidate candidate;
        Endpoint base;
        Endpoint server;
        u16 local_preference = 0U;
        bool conceal = false;
        bool lost = false; // its base left the host (lose_base)
    };

    struct Pair
    {
        u8 local = 0U; // the base checks are sent from
        u8 remote = 0U;
        u32 local_priority = 0U; // the priority of the candidate it was formed from (a server-reflexive one's)
        IcePairState state = IcePairState::Frozen;
        bool nominate = false;       // controlling: the next check carries USE-CANDIDATE
        bool peer_nominated = false; // controlled: a request with USE-CANDIDATE arrived on it
        bool removed = false;
        u32 queued = 0U; // the triggered-check queue's order, 0 when not queued
        Check checks[2]; // the current check and one cancelled by a triggered check, still taking its answer
    };

    struct Valid
    {
        u8 local = 0U; // the mapped address's candidate (reflexive behind a NAT)
        u8 remote = 0U;
        u8 pair = 0U; // the pair whose check produced it
        bool nominated = false;
        u64 answered_ns = 0U; // the last authenticated answer: consent's start (RFC 7675)
    };

    class Credentials final : public StunCredentials
    {
    public:
        explicit Credentials(const IceAgent& agent) noexcept : m_agent(agent) {}
        [[nodiscard]] bool password(cont::ConstSpan<u8> username, cont::ConstSpan<u8>& out) const noexcept override;

    private:
        const IceAgent& m_agent;
    };

    [[nodiscard]] bool draw(cont::Span<u8> out) noexcept { return m_entropy.draw(out); }
    [[nodiscard]] u64 draw_u64() noexcept;

    [[nodiscard]] u64 priority_of(u32 local, u32 remote) const noexcept;
    [[nodiscard]] u64 pair_priority(const Pair& pair) const noexcept;
    [[nodiscard]] u64 valid_priority(const Valid& valid) const noexcept;
    [[nodiscard]] bool same_foundation(const Pair& a, const Pair& b) const noexcept;
    [[nodiscard]] isize find_local(const Endpoint& address) const noexcept;
    [[nodiscard]] isize find_base(const Endpoint& address) const noexcept;
    [[nodiscard]] isize find_remote(const Endpoint& address) const noexcept;
    [[nodiscard]] isize find_pair(usize local, usize remote) const noexcept;
    [[nodiscard]] isize find_valid(usize local, usize remote) const noexcept;
    void foundation_of(Local& local) noexcept;

    void pair_up(usize local, usize remote) noexcept;
    void pair_local(usize local) noexcept;
    void pair_remote(usize remote) noexcept;
    // Pairs `local` (a base, formed from a candidate of `local_priority`) with `remote` (RFC 8838 sections 10 to 12):
    // the pair's index, or -1 when it was redundant or found no room.
    isize insert_pair(usize local, usize remote, u32 local_priority) noexcept;
    void enqueue(Pair& pair) noexcept;

    void on_request(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram, u64 now_ns,
                    cont::Span<u8> out, IceTransmit& reply) noexcept;
    void on_response(const Endpoint& base, const Endpoint& source, const StunMessage& response, u64 now_ns) noexcept;
    void on_check_answer(usize index, usize slot, const Endpoint& base, const Endpoint& source,
                         const StunMessage& response, const StunReply& reply, u64 now_ns) noexcept;
    void on_consent_answer(const Endpoint& base, const Endpoint& source, const StunReply& reply, u64 now_ns) noexcept;
    void on_lite_request(usize local, const Endpoint& source, const StunBindingRequest& request, u32 priority,
                         bool controlling, u64 now_ns) noexcept;
    // Section 7.3.1.3: the remote candidate at `source`, learnt as peer reflexive with `priority` when unknown; -1
    // when it is unknown and cannot be learnt (the agent no longer running, or the table full).
    [[nodiscard]] isize learn_remote(const Endpoint& source, u32 priority) noexcept;
    // Sections 7.3.2 and 8.2: the pair from `local` to `remote` the one valid, nominated and selected pair of a lite
    // agent, which completes; false when no room is left for it.
    bool select_lite(usize local, usize remote, u64 now_ns) noexcept;
    // Section 8.2 between two lite agents, once both sides' candidates are in.
    void conclude_lite(u64 now_ns) noexcept;
    void on_success(usize pair, const Check& check, const Endpoint& mapped, u64 now_ns) noexcept;
    void fail_pair(usize pair, const Check& check) noexcept;
    void switch_role(IceRole role) noexcept;

    [[nodiscard]] cont::ConstSpan<u8> write_check(Check& check, cont::Span<u8> out) noexcept;
    [[nodiscard]] bool start_check(Check& check, const Pair& pair, u64 rto_ns, u64 now_ns) noexcept;
    [[nodiscard]] IceTransmit send_check(usize pair, u64 now_ns, cont::Span<u8> out) noexcept;
    [[nodiscard]] isize next_check() noexcept;
    [[nodiscard]] IcePermission permission(const Pair& pair) const noexcept;
    [[nodiscard]] u64 check_rto() const noexcept;
    void nominate(u64 now_ns) noexcept;
    void update_state(u64 now_ns) noexcept;
    void complete(u64 now_ns) noexcept;
    void fail(IceFailure failure) noexcept;
    [[nodiscard]] u64 consent_period() noexcept;
    [[nodiscard]] bool checkable() const noexcept;
    [[nodiscard]] bool check_ready() const noexcept;

    IceConfig m_config;
    Credentials m_credentials;
    StunClient m_client;
    IceEntropy m_entropy;
    IcePacer m_own_pacer;
    IcePacer* m_pacer = &m_own_pacer;
    bool m_ready = false;

    IceRole m_role = IceRole::Controlling;
    IceState m_state = IceState::Running;
    IceFailure m_failure = IceFailure::None;
    u64 m_tiebreaker = 0U;
    u8 m_ufrag[8] = {};
    u8 m_password[24] = {};
    u8 m_remote_ufrag[kIceMaxCredential] = {};
    u8 m_remote_password[kIceMaxCredential] = {};
    usize m_remote_ufrag_size = 0U;
    usize m_remote_password_size = 0U;
    u8 m_username[kIceMaxCredential + 1U + sizeof(m_ufrag)] = {}; // "RFRAG:LFRAG" for this agent's checks
    u64 m_revision = 0U;
    bool m_local_ended = false;
    bool m_remote_ended = false;
    u32 m_foundations = 0U;   // local foundations assigned
    u32 m_remote_learnt = 0U; // peer-reflexive remote foundations assigned
    u32 m_queue_order = 0U;

    cont::FixedArray<Local, kIceMaxLocal> m_local;
    cont::FixedArray<Remote, kIceMaxRemote> m_remote;
    cont::FixedArray<Pair, kIceMaxPairs> m_pairs;
    cont::FixedArray<Valid, kIceMaxPairs> m_valid;

    u64 m_first_valid_ns = kNeverNs;
    bool m_nominating = false; // controlling: a nomination is in flight or done
    isize m_selected = -1;     // the selected valid pair
    u64 m_completed_ns = 0U;
    Check m_consent[kIceConsentChecks];
    usize m_consent_next = 0U; // the ring slot the next consent request takes
    u64 m_next_consent_ns = kNeverNs;
};

} // namespace crd::net
