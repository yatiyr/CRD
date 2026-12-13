#pragma once

// crd-net -- ICE gathering (NET-REACH; contract: docs/design/network-foundation.md#ice-gathering; RFC 8445 sections
// 5.1.1 and 5.1.2, RFC 8421, RFC 7721, RFC 5389 section 12). What an IceAgent pairs: the host candidates chosen from
// the host's addresses and ordered for dual stack, and the server-reflexive candidates STUN servers and QUIC address
// discovery report for them, kept alive until ICE completes. Sans I/O like IceAgent: datagrams and times in, requests
// out, every table fixed in size.
//
//   ice_host_candidates  section 5.1.1.1's exclusions, RFC 7721's privacy rule and RFC 8421's order: host candidates
//                        with unique local preferences, ready for their sockets' ports.
//   IceGatherer          section 5.1.1.2's Binding requests from each host candidate to each STUN server of its
//                        family, paced by Ta, and section 5.1.1.4's keepalives.

#include <crd/containers/fixed_array.hpp>
#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/host_addresses.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/stun.hpp>

namespace crd::net
{

inline constexpr usize kIceMaxServers = 8U;   // STUN servers and QUIC peers whose reports one gatherer takes
inline constexpr usize kIceMaxBindings = 64U; // host candidate and STUN server pairs, each one binding kept alive
// Host local preferences are this far apart; a base's server-reflexive ones take the values below its own (decision
// S82.3), so every candidate's local preference is unique within its type as section 5.1.2.1 requires.
inline constexpr u32 kIceHostPreferenceStride = 256U;
inline constexpr u32 kIceMaxMappings = (kIceHostPreferenceStride - 1U) / kIceMaxServers; // per base and server

// The host candidates to gather from `addresses` (section 5.1.1.1): loopback, deprecated, tentative and duplicate
// addresses, IPv4-compatible and site-local IPv6 ones and (unless the application is IPv6-only) IPv4-mapped ones are
// left out; once an address that prevents location tracking (RFC 7721: a temporary or stable one, not a modified
// EUI-64 interface identifier) is gathered, the EUI-64 addresses on its interface and prefix and every IPv6 link-local
// address are left out too. The rest are ordered by interface kind (RFC 8421 section 3: wired, wireless, unknown,
// virtual, tunnel, cellular), within a kind IPv6 first and IPv4 intermingled with RFC 8421 section 4's head start, and
// within a family temporary addresses first (RFC 6724 rule 7) and link-local ones last. Each is written to `out` as a
// host candidate with port 0 (its address and base take the port of the socket bound to it) and a local preference
// from 65535 down in steps of kIceHostPreferenceStride. Returns the count written: the best out.size(), at most
// kIceMaxLocal.
[[nodiscard]] usize ice_host_candidates(cont::ConstSpan<HostAddress> addresses, bool ipv6_only,
                                        cont::Span<IceGathered> out) noexcept;

struct IceGatherConfig
{
    cont::ConstSpan<Endpoint> servers; // STUN servers, the most preferred first (at most kIceMaxServers)
    u64 ta_ns = 50'000'000U;           // section 14.2: one new transaction per Ta, shared through `pacer`
    // Section 5.1.1.4: a binding is refreshed by another Binding request this long after the last answer, below the
    // 30 s a NAT may keep an idle UDP mapping (RFC 4787 REQ-5's floor is 2 minutes; deployed NATs keep less).
    u64 refresh_ns = 15'000'000'000U;
    StunTimers stun;
    cont::ConstSpan<u8> entropy_seed; // kPrfKeyBytes for a deterministic run; empty: the CSPRNG
    IcePacer* pacer = nullptr;        // the session's Ta budget shared with its IceAgent; null: the gatherer's own
};

enum class IceGatherResult : u8
{
    Ignored,   // not a response to this gatherer's requests: offer the datagram to the IceAgent
    Taken,     // a response, consumed, with no new candidate
    Candidate, // a response that reported a new server-reflexive candidate, written to `out`
};

class IceGatherer
{
public:
    // The spans of `config` must outlive the gatherer. ready() is false when the entropy could not be drawn.
    explicit IceGatherer(const IceGatherConfig& config) noexcept;
    IceGatherer(const IceGatherer&) = delete;
    IceGatherer& operator=(const IceGatherer&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    // A host candidate bound to its socket (its address with the port): a Binding request goes from it to each STUN
    // server of its family. False when it is not a host candidate with a port, it is known, or the table is full.
    bool add_base(const IceGathered& host) noexcept;

    // Section 5.1.1.2: a TURN server that lacks the resources for an allocation (486, 508) is asked for the base's
    // server-reflexive address by a Binding request instead (IceRelay): a binding from `base` to `server`, paced, kept
    // alive and reported as a configured server's. False when the base is unknown or lost, of another family than the
    // server, the binding exists, the gatherer stopped, or a table is full.
    bool add_binding(const Endpoint& base, const Endpoint& server) noexcept;

    // The next request due now (a retransmission, a new or retried transaction paced by Ta, a keepalive), written into
    // `out`; empty bytes when none is. Call until it returns none, then again at deadline_ns().
    [[nodiscard]] IceTransmit poll(u64 now_ns, cont::Span<u8> out) noexcept;
    [[nodiscard]] u64 deadline_ns() const noexcept;
    // Changes with every call that may change what the gatherer sends or when (each non-const one but pacer()), as
    // IceAgent::revision.
    [[nodiscard]] u64 revision() const noexcept { return m_revision; }

    // A STUN datagram received on the local socket `base` from `source`. A Binding response of this gatherer's from
    // the server its request went to (RFC 5389 section 12.1's classic answer, MAPPED-ADDRESS, taken too; ALTERNATE-
    // SERVER ignored) reports the base's mapped address: a new one is a server-reflexive candidate. A mapped address
    // equal to the base is no candidate (no NAT: section 5.1.3 would remove it as redundant) and needs no keepalive.
    [[nodiscard]] IceGatherResult on_datagram(const Endpoint& base, const Endpoint& source,
                                              cont::ConstSpan<u8> datagram, u64 now_ns, IceGathered& out) noexcept;

    // QUIC address discovery (S77): `peer`, a QUIC peer of the connection on `base`, reported `observed` as the base's
    // address. True with a new server-reflexive candidate in `out` (its server the peer); false when it is the base
    // itself, already reported by that peer, the base is unknown or lost, or the peers' table is full.
    bool on_observed_address(const Endpoint& base, const Endpoint& peer, const Endpoint& observed,
                             IceGathered& out) noexcept;

    // The host's address under `base` is gone (S84, IceAgent::lose_base): its bindings end at once, their first
    // transactions too (nothing more is gathered there, so done() no longer waits for them), no keepalive leaves it,
    // and an address a QUIC peer observes for it is no candidate. It stays known, so add_base() refuses it when it
    // returns. False when the base is unknown or already lost.
    bool lose_base(const Endpoint& base) noexcept;

    // Every binding's first transaction has ended (answered, failed or timed out): the agent's end of local candidates
    // may be signalled once nothing else is gathered.
    [[nodiscard]] bool done() const noexcept;
    // ICE completed (section 5.1.1.4 with 8.3): no more keepalives; consent keeps the selected pair's path alive.
    void stop() noexcept;

    [[nodiscard]] usize binding_count() const noexcept { return m_bindings.size(); }
    // The Ta budget the gatherer spends (IceGatherConfig::pacer, or its own): its agent's, joined to a host's floor.
    [[nodiscard]] IcePacer& pacer() noexcept { return *m_pacer; }

private:
    enum class Phase : u8
    {
        Due,       // a new transaction waits for Ta
        InFlight,  // a transaction is pending
        Refreshed, // waits for its next refresh
        Ended,     // no NAT, failed, or stopped
    };

    struct Binding
    {
        Endpoint base;
        Endpoint server;
        u8 base_slot = 0U;
        u8 server_slot = 0U;
        Phase phase = Phase::Due;
        bool first_ended = false;
        bool mapped_known = false;
        u8 mappings = 0U; // distinct mapped addresses reported so far
        Endpoint mapped;
        u64 refresh_at_ns = 0U;
        StunTransaction transaction;
        StunAttempt attempt;
    };

    struct Base
    {
        Endpoint address;
        u16 local_preference = 0U;
        bool lost = false; // lose_base
    };

    struct Observed
    {
        u8 base_slot = 0U;
        u8 server_slot = 0U;
        Endpoint mapped;
    };

    [[nodiscard]] isize find_base(const Endpoint& address) const noexcept;
    [[nodiscard]] IceTransmit start(Binding& binding, u64 now_ns, cont::Span<u8> out) noexcept;
    [[nodiscard]] u64 rto_ns(const Binding& binding, u64 now_ns) const noexcept;
    void end_transaction(Binding& binding, bool answered, u64 now_ns) noexcept;
    [[nodiscard]] bool report(u8 base_slot, u8 server_slot, u32 mapping, const Endpoint& mapped,
                              IceGathered& out) const noexcept;

    IceGatherConfig m_config;
    StunClient m_client; // no credentials: section 5.1.1.2's requests to a STUN server are not authenticated
    IceEntropy m_entropy;
    IcePacer m_own_pacer;
    IcePacer* m_pacer = &m_own_pacer;
    bool m_ready = false;
    bool m_stopped = false;
    u64 m_revision = 0U;
    cont::FixedArray<Endpoint, kIceMaxServers> m_servers; // the configured servers, then the QUIC peers that reported
    StunRto m_rto[kIceMaxServers];
    cont::FixedArray<Base, kIceMaxLocal> m_bases;
    cont::FixedArray<Binding, kIceMaxBindings> m_bindings;
    cont::FixedArray<Observed, kIceMaxLocal> m_observed;
};

} // namespace crd::net
