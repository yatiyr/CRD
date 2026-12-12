#pragma once

// crd-net -- TURN (NET-REACH; contract: docs/design/network-foundation.md#turn; RFC 8656). The relay every product
// class falls back to when no direct path exists, as S80's STUN messages and the ChannelData message, and the server
// that keeps allocations, sans I/O.
//
//   wire     TURN's attributes over S80's reader and writer, and ChannelData (section 12.4): channels 0x4000 to
//            0x4FFF, the reserved range refused, the length held to the datagram.
//   server   TurnServer: allocations keyed by their 5-tuple (a listener and the client's address), each request
//            authenticated by S80's long-term server and bound to the user that made the allocation (441); one or two
//            relayed addresses (dual stack) with their lifetimes, permissions and channels; peers a policy refuses
//            (403, never a Teredo or 6to4 address); quotas per user (allocations: 486; relayed bytes per second: the
//            excess dropped) and per allocation (permissions and channels: 508); what each allocation relays,
//            reported when it ends (relay-cost accounting).
//   I/O      the host hands in datagrams, ICMP errors and times; the server answers through TurnServerOutput and opens
//            relayed addresses through TurnRelays (RFC 6056's random ports are the implementation's).
//   memory   every table from the injected allocator at construction; nothing after.
//   threads  one I/O loop owns a server.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/connection_table.hpp>
#include <crd/net/deadline_heap.hpp>
#include <crd/net/ecn.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/quota.hpp>
#include <crd/net/stun.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
inline constexpr u16 kTurnChannelFirst = 0x4000U;
inline constexpr u16 kTurnChannelLast = 0x4FFFU;
inline constexpr usize kTurnChannelHeaderBytes = 4U;
inline constexpr u8 kTurnProtocolUdp = 17U; // REQUESTED-TRANSPORT's only value (section 18.8)
inline constexpr u32 kTurnDefaultLifetimeS = 600U;
inline constexpr u32 kTurnMaxLifetimeS = 3600U; // section 7.2 recommends no more
inline constexpr u32 kTurnPermissionLifetimeS = 300U;
inline constexpr u32 kTurnChannelLifetimeS = 600U;
inline constexpr u32 kTurnReservationS = 30U; // section 7.2: a reserved port is held at least this long
inline constexpr usize kTurnTokenBytes = 8U;

// ---- The wire ----

// The comprehension-required attributes TURN defines (section 18), what its clients and servers understand beyond
// RFC 8489's; DONT-FRAGMENT among them only where DF can be set.
[[nodiscard]] cont::ConstSpan<u16> turn_understood(bool dont_fragment) noexcept;

struct TurnChannelData
{
    u16 channel = 0U;
    cont::ConstSpan<u8> data;
};

// Reads a ChannelData message from a UDP datagram (section 12.6): false for a channel outside 0x4000 to 0x4FFF, a
// datagram shorter than its length claims, or one longer than its padding to four bytes.
[[nodiscard]] bool turn_read_channel_data(cont::ConstSpan<u8> datagram, TurnChannelData& out) noexcept;
// Writes a ChannelData message, unpadded (UDP); its size, or 0 when `out` cannot hold it or the channel is not one.
[[nodiscard]] usize turn_write_channel_data(u16 channel, cont::ConstSpan<u8> data, cont::Span<u8> out) noexcept;

struct TurnIcmp
{
    u8 type = 0U;
    u8 code = 0U;
    u32 data = 0U; // the next hop's MTU for a Packet Too Big or fragmentation-needed error, else 0
};

// Typed values; each is false for a value not of the attribute's form.
// LIFETIME: 32-bit seconds.
[[nodiscard]] bool turn_read_lifetime(const StunAttribute& attribute, u32& seconds) noexcept;
// CHANNEL-NUMBER: the number, its RFFU ignored (any number: the range is the caller's check).
[[nodiscard]] bool turn_read_channel_number(const StunAttribute& attribute, u16& channel) noexcept;
// REQUESTED-TRANSPORT: the protocol number.
[[nodiscard]] bool turn_read_transport(const StunAttribute& attribute, u8& protocol) noexcept;
// REQUESTED-ADDRESS-FAMILY or ADDITIONAL-ADDRESS-FAMILY: the family byte, 0x01 or 0x02 being IPv4 and IPv6 (any value
// is read; the caller judges it).
[[nodiscard]] bool turn_read_family(const StunAttribute& attribute, u8& family) noexcept;
// EVEN-PORT: its R bit.
[[nodiscard]] bool turn_read_even_port(const StunAttribute& attribute, bool& reserve) noexcept;
// ICMP (section 18.13).
[[nodiscard]] bool turn_read_icmp(const StunAttribute& attribute, TurnIcmp& out) noexcept;
// ADDRESS-ERROR-CODE (section 18.12): the family byte and the code.
[[nodiscard]] bool turn_read_address_error(const StunAttribute& attribute, u8& family, u16& code) noexcept;

// The family byte of an address family (section 18.6).
[[nodiscard]] constexpr u8 turn_family(AddressFamily family) noexcept
{
    return (family == AddressFamily::V4) ? u8{0x01U} : u8{0x02U};
}

// Writers of the same values; each is the writer's add, false when it fails.
bool turn_add_lifetime(StunWriter& writer, u32 seconds) noexcept;
bool turn_add_channel_number(StunWriter& writer, u16 channel) noexcept;
bool turn_add_transport(StunWriter& writer, u8 protocol) noexcept;
bool turn_add_family(StunWriter& writer, u16 type, u8 family) noexcept;
bool turn_add_even_port(StunWriter& writer, bool reserve) noexcept;
bool turn_add_icmp(StunWriter& writer, const TurnIcmp& icmp) noexcept;
bool turn_add_address_error(StunWriter& writer, u8 family, u16 code) noexcept;

// ---- Which peers a server relays to (sections 10.2, 11.2, 12.2, 21.2.2 and 21.4) ----

// `allow` lifts the default refusals (loopback, private, shared, link-local and other special-purpose ranges) for the
// prefixes it lists, for a server that relays inside such a network; `deny` refuses more. The unspecified address,
// multicast, IPv4's broadcast and reserved range, IPv4-mapped and IPv4-compatible IPv6, Teredo (2001::/32) and 6to4
// (2002::/16) are refused whatever `allow` says: section 21.4 forbids the tunnels, and the rest relay nowhere a
// client may send.
struct TurnPeerPolicy
{
    cont::ConstSpan<IpPrefix> allow;
    cont::ConstSpan<IpPrefix> deny;
};

[[nodiscard]] bool turn_peer_allowed(const TurnPeerPolicy& policy, const IpAddress& peer) noexcept;

// ---- The server's I/O ----

enum class TurnPorts : u8
{
    Any,
    Even,     // EVEN-PORT with R 0
    EvenPair, // EVEN-PORT with R 1: N even for the allocation, N + 1 held for a later one
};

inline constexpr u32 kTurnNoRelay = ~u32{0};

struct TurnRelay
{
    u32 id = kTurnNoRelay; // the host's handle of the relayed socket
    Endpoint endpoint;     // the relayed transport address
};

// Opens and closes relayed addresses: sockets the host binds and reads, handing their datagrams to on_peer.
class TurnRelays
{
public:
    virtual ~TurnRelays() = default;
    // Opens a relayed address of `family` (section 7.2: from 49152 to 65535, never below 1024, chosen as RFC 6056
    // chooses), even under Even, and under EvenPair with the next port opened into `pair`; false when none can be.
    [[nodiscard]] virtual bool open(AddressFamily family, TurnPorts ports, TurnRelay& out,
                                    TurnRelay& pair) noexcept = 0;
    virtual void close(u32 relay) noexcept = 0;
};

// What one allocation relayed, for relay-cost accounting (counted as UDP payload bytes).
struct TurnUsage
{
    u64 started_ns = 0U;
    u64 ended_ns = 0U;
    u64 to_peer_bytes = 0U;
    u64 to_peer_datagrams = 0U;
    u64 to_client_bytes = 0U;
    u64 to_client_datagrams = 0U;
    u64 dropped_bytes = 0U; // over the user's rate
};

class TurnServerOutput
{
public:
    virtual ~TurnServerOutput() = default;
    // A datagram for the client on `listener`'s socket.
    virtual void to_client(u16 listener, const Endpoint& client, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept = 0;
    // A datagram from relayed socket `relay` to a peer, with the DF bit set when `dont_fragment`.
    virtual void to_peer(u32 relay, const Endpoint& peer, cont::ConstSpan<u8> bytes, Ecn ecn,
                         bool dont_fragment) noexcept = 0;
    // An allocation ended (deleted, expired, or the server destroyed): what it relayed.
    virtual void on_ended(u32 user, const TurnUsage& usage) noexcept
    {
        static_cast<void>(user);
        static_cast<void>(usage);
    }
};

struct TurnServerConfig
{
    StunLongTermConfig auth;      // its spans and users outlive the server
    cont::ConstSpan<u8> software; // SOFTWARE on authenticated responses (valid text); empty for none
    TurnPeerPolicy peers;
    u32 allocations = 1024U;                // the server's at once (508 past it)
    u32 user_allocations = 16U;             // one user's at once (486 past it)
    u32 permissions = 32U;                  // per relayed address (508 past it)
    u32 channels = 32U;                     // per allocation (508 past it)
    u32 reservations = 64U;                 // EVEN-PORT reservations held at once
    u32 max_lifetime_s = kTurnMaxLifetimeS; // kTurnDefaultLifetimeS to kTurnMaxLifetimeS
    u64 user_bytes_per_second = 0U;         // what one user's allocations relay, both ways; 0 for no bound
    bool ipv4 = true;                       // relayed address families the relays open (440 otherwise)
    bool ipv6 = true;
    bool dont_fragment = true; // the relays can set DF: DONT-FRAGMENT understood
    bool fingerprint = false;  // FINGERPRINT on what the server sends
};

struct TurnServerCounters
{
    u64 allocated = 0U;     // allocations created
    u64 ended = 0U;         // allocations ended
    u64 answered = 0U;      // success responses
    u64 refused = 0U;       // error responses
    u64 bindings = 0U;      // Binding requests answered
    u64 to_peer = 0U;       // datagrams relayed to peers
    u64 to_client = 0U;     // Data indications and ChannelData messages sent
    u64 icmp = 0U;          // ICMP errors relayed
    u64 not_turn = 0U;      // dropped: neither a STUN message nor ChannelData, or a method or class not TURN's
    u64 no_allocation = 0U; // dropped: an indication or ChannelData on no allocation's 5-tuple, a relay none holds
    u64 no_permission = 0U; // dropped: no live permission for the peer's address
    u64 no_channel = 0U;    // dropped: ChannelData on a channel not bound
    u64 refused_peer = 0U;  // dropped: a Send indication to a peer the policy refuses
    u64 malformed = 0U;     // dropped: an indication without its attributes, an unknown required one
    u64 over_rate = 0U;     // dropped: over the user's rate
    u64 too_large = 0U;     // dropped: a peer's datagram no Data indication can carry
};

// The server of section 7 to 12 over UDP, sans I/O.
class TurnServer
{
public:
    // ready() is false for a configuration out of its bounds or storage the allocator refuses.
    TurnServer(memory::IAllocator& allocator, const TurnServerConfig& config, TurnRelays& relays,
               TurnServerOutput& output) noexcept;
    // Ends every allocation (on_ended for each) and closes its relays.
    ~TurnServer();
    TurnServer(const TurnServer&) = delete;
    TurnServer& operator=(const TurnServer&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    // A datagram from `client` on the listener socket `listener`: a STUN message or ChannelData.
    void on_client(u16 listener, const Endpoint& client, cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns) noexcept;
    // A datagram from `peer` on relayed socket `relay`.
    void on_peer(u32 relay, const Endpoint& peer, cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns) noexcept;
    // An ICMP error (section 11.5) that a datagram from `relay` to `peer` met; `peer.port` 0 when the host cannot read
    // the quoted header's destination port.
    void on_icmp(u32 relay, const Endpoint& peer, const TurnIcmp& icmp, u64 now_ns) noexcept;
    // Expires allocations, permissions, channels and reservations due by `now_ns`; when to run again (kNeverNs: never).
    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept;

    [[nodiscard]] u32 allocations() const noexcept { return m_live; }
    [[nodiscard]] const TurnServerCounters& counters() const noexcept { return m_counters; }

private:
    struct Permission
    {
        IpAddress address;
        u64 expiry_ns = 0U; // 0: the entry is free
    };
    struct Channel
    {
        Endpoint peer;
        u64 expiry_ns = 0U; // 0: the entry is free
        u16 number = 0U;
    };
    struct Relayed
    {
        TurnRelay relay;
        u64 expiry_ns = 0U; // 0: no relayed address of this family
    };
    struct Allocation
    {
        Endpoint client;
        u16 listener = 0U;
        bool used = false;
        u32 user = 0U;
        u32 user_slot = 0U;
        StunId transaction; // the Allocate that made it (section 7.2's retransmission note)
        u8 token[kTurnTokenBytes] = {};
        bool token_sent = false; // RESERVATION-TOKEN in its success response
        u8 refused_family = 0U;  // ADDRESS-ERROR-CODE in its success response: the family, 0 for none
        u16 refused_code = 0U;
        Relayed relayed[2]; // IPv4, IPv6
        TurnUsage usage;
    };
    struct User
    {
        u32 user = 0U;
        u32 allocations = 0U;
        RateGate gate;
    };
    struct Reservation
    {
        u8 token[kTurnTokenBytes] = {};
        TurnRelay relay;
        u64 expiry_ns = 0U; // 0: the entry is free
    };
    struct Request; // a request being answered

    void on_request(Request& request) noexcept;
    void on_send(u16 listener, const Endpoint& client, const StunMessage& message, Ecn ecn, u64 now_ns) noexcept;
    void on_channel_data(u16 listener, const Endpoint& client, cont::ConstSpan<u8> datagram, Ecn ecn,
                         u64 now_ns) noexcept;
    void allocate(Request& request) noexcept;
    void refresh(Request& request, u32 index) noexcept;
    void create_permission(Request& request, u32 index) noexcept;
    void channel_bind(Request& request, u32 index) noexcept;

    [[nodiscard]] StunWriter start(const Request& request, StunClass klass) noexcept;
    void finish(StunWriter& writer, const Request& request) noexcept;
    void refuse(const Request& request, u16 code) noexcept;
    void answer_allocate(const Request& request, u32 index) noexcept;
    void send_to_client(Allocation& allocation, cont::ConstSpan<u8> bytes, usize payload, Ecn ecn) noexcept;

    [[nodiscard]] u32 find(u16 listener, const Endpoint& client) const noexcept;
    // The 5-tuple's allocation with what expired by `now_ns` reaped first; kNoConnection when none is left.
    [[nodiscard]] u32 find_live(u16 listener, const Endpoint& client, u64 now_ns) noexcept;
    [[nodiscard]] bool relayed_of(u32 relay, u64 now_ns, u32& index, u32& family) const noexcept;
    [[nodiscard]] Permission* permission(u32 index, u32 family, const IpAddress& address, u64 now_ns) noexcept;
    [[nodiscard]] u32 free_permissions(u32 index, u32 family, u64 now_ns) const noexcept;
    void install(u32 index, u32 family, const IpAddress& address, u64 now_ns) noexcept;
    [[nodiscard]] Channel* channel_by_number(u32 index, u16 number, u64 now_ns) noexcept;
    [[nodiscard]] Channel* channel_by_peer(u32 index, const Endpoint& peer, u64 now_ns) noexcept;
    [[nodiscard]] u16 judge_peer(const Allocation& allocation, const Endpoint& peer) const noexcept;
    [[nodiscard]] bool named_before(const StunMessage& message, const StunAttribute& current,
                                    const IpAddress& address) const noexcept;
    [[nodiscard]] bool admit_rate(Allocation& allocation, usize bytes, u64 now_ns) noexcept;
    [[nodiscard]] bool open_relays(const Request& request, Allocation& allocation, u32 families,
                                   TurnPorts ports) noexcept;
    [[nodiscard]] bool reserve(Allocation& allocation, const TurnRelay& pair, u64 now_ns) noexcept;
    void map_relay(u32 relay, u32 slot) noexcept;
    void unmap_relay(u32 relay) noexcept;
    void close_family(u32 index, u32 family) noexcept;
    void end(u32 index, u64 now_ns) noexcept;
    void schedule(u32 index) noexcept;
    void expire(u32 index, u64 now_ns) noexcept;
    [[nodiscard]] u32 lifetime_of(const StunMessage& message) const noexcept;

    memory::IAllocator& m_allocator;
    TurnServerConfig m_config;
    TurnRelays& m_relays;
    TurnServerOutput& m_output;
    StunLongTermServer m_auth;
    ConnectionIdTable m_tuples;  // 5-tuple -> allocation
    ConnectionIdTable m_relayed; // relay id -> allocation * 2 + family
    ConnectionIdTable m_users;   // user -> user slot
    DeadlineHeap m_deadlines;    // allocations, then reservations
    Allocation* m_allocations = nullptr;
    Permission* m_permissions = nullptr; // per allocation, per family, m_config.permissions
    Channel* m_channels = nullptr;       // per allocation, m_config.channels
    User* m_user_slots = nullptr;
    Reservation* m_reservations = nullptr;
    u32* m_due = nullptr;
    u32* m_free_allocations = nullptr; // a stack: the free indices, m_config.allocations - m_live of them
    u32* m_free_users = nullptr;
    u32 m_free_user_count = 0U;
    u8* m_scratch = nullptr; // kStunMaxBytes: every message the server writes
    u64 m_now_ns = 0U;       // the latest time given, for the destructor's ends
    u32 m_live = 0U;
    TurnServerCounters m_counters;
    bool m_ready = false;
};

} // namespace crd::net
