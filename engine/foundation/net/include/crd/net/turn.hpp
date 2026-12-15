#pragma once

// crd-net -- TURN (NET-REACH; contract: docs/design/network-foundation.md#turn; RFC 8656). The relay every product
// class falls back to when no direct path exists, as S80's STUN messages and the ChannelData message, and the server
// that keeps allocations, sans I/O.
//
//   wire     TURN's attributes over S80's reader and writer, and ChannelData (section 12.4): channels 0x4000 to
//            0x4FFF, the reserved range refused, the length held to the datagram; and each message's frame on a
//            stream (TCP or TLS), ChannelData padded there.
//   server   TurnServer: allocations keyed by their 5-tuple (a listener and the client's address), each request
//            authenticated by S80's long-term server and bound to the user that made the allocation (441); one or two
//            relayed addresses (dual stack) with their lifetimes, permissions and channels; peers a policy refuses
//            (403, never a Teredo or 6to4 address); quotas per user (allocations: 486; relayed bytes per second: the
//            excess dropped) and per allocation (permissions and channels: 508); what each allocation relays,
//            reported when it ends (relay-cost accounting).
//   I/O      the host hands in datagrams, ICMP errors and times; the server answers through TurnServerOutput and opens
//            relayed addresses through TurnRelays (RFC 6056's random ports are the implementation's).
//   client   TurnClient: one allocation on one server over one 5-tuple, sans I/O like the server: the Allocate with
//            section 7.4's waits, refreshes before expiry, permissions and channels kept while the application wants
//            them, Send and ChannelData out, Data indications and ChannelData in from permitted peers only; over UDP or
//            a stream (no retransmissions, Ti, padded ChannelData, a connection's end ending its allocation).
//   memory   every table from the injected allocator at construction; nothing after.
//   threads  one I/O loop owns a server or a client.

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
// The most a Send indication puts around its DATA (section 11.1): the header, an IPv6 XOR-PEER-ADDRESS, DATA's own
// header and padding, DONT-FRAGMENT and FINGERPRINT.
inline constexpr usize kTurnSendIndicationBytes = kStunHeaderBytes + (4U + 20U) + (4U + 3U) + 4U + (4U + 4U);
inline constexpr u8 kTurnProtocolUdp = 17U; // REQUESTED-TRANSPORT's only value (section 18.8)
inline constexpr u32 kTurnDefaultLifetimeS = 600U;
inline constexpr u32 kTurnMaxLifetimeS = 3600U; // section 7.2 recommends no more
inline constexpr u32 kTurnPermissionLifetimeS = 300U;
inline constexpr u32 kTurnChannelLifetimeS = 600U;
inline constexpr u32 kTurnReservationS = 30U; // section 7.2: a reserved port is held at least this long
inline constexpr usize kTurnTokenBytes = 8U;
// The largest request the client writes: USERNAME, REALM, NONCE and PASSWORD-ALGORITHMS at their limits, TURN's
// attributes, both integrity attributes and FINGERPRINT.
inline constexpr usize kTurnRequestBytes = kStunHeaderBytes + (4U + kStunMaxUsername) +
                                           3U * (4U + ((kStunMaxReadText + 3U) & ~usize{3U})) + 8U + 96U + 24U + 36U +
                                           8U;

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
// Wraps the data already in `message` after its first kTurnChannelHeaderBytes, in place: the header written there.
// False, writing nothing, when `message` is shorter than the header, its data longer than a message carries, or the
// channel is not one.
[[nodiscard]] bool turn_wrap_channel_data(u16 channel, cont::Span<u8> message) noexcept;

// Over a stream (TCP or TLS-over-TCP: RFC 8489 section 6.2.2, RFC 8656 section 12.5) TURN's messages follow one
// another unframed, each told by its own header.
enum class TurnFrameKind : u8
{
    Partial,     // more bytes must come before the message is whole
    Stun,        // a STUN message: its first two bits 0, RFC 8489's magic cookie, a length that is a whole of fours
    ChannelData, // ChannelData of a channel number, padded to four
    Invalid,     // neither: no stream is read past it, so its connection closes
};

struct TurnFrame
{
    TurnFrameKind kind = TurnFrameKind::Partial;
    // The message's bytes on the stream with its padding; when Partial, as many as are known to be needed (the
    // header's while it is not whole), so a reader refuses a message larger than it holds before it comes.
    usize bytes = 0U;
};

// The message at the start of `stream`.
[[nodiscard]] TurnFrame turn_frame(cont::ConstSpan<u8> stream) noexcept;
// What a message of `bytes` takes on a stream: padded with zeros to four (section 12.5; a STUN message is already).
[[nodiscard]] constexpr usize turn_stream_bytes(usize bytes) noexcept
{
    return (bytes + 3U) & ~usize{3U};
}

// What an ICMP error quotes of a datagram a client sent its server, which may be cut anywhere (RFC 8656 sections 11 and
// 12): ChannelData's channel (peer unset), or a Send indication's XOR-PEER-ADDRESS (channel 0); `data` the start of
// the peer's datagram it carried, as much of it as the quote holds.
struct TurnQuote
{
    u16 channel = 0U;
    Endpoint peer;
    cont::ConstSpan<u8> data;
};

// Reads `quote`: ChannelData of a channel number, or a Send indication whose header (RFC 8489's cookie) and
// XOR-PEER-ADDRESS are whole and whose DATA starts inside the quote, the attributes walked as far as they are.
// False for anything else, or no byte of the peer's datagram.
[[nodiscard]] bool turn_read_quote(cont::ConstSpan<u8> quote, TurnQuote& out) noexcept;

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
    Endpoint client; // the 5-tuple: the client's address on `listener`
    u16 listener = 0U;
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
    u64 closed = 0U;        // of them, ended as their client's connection closed
    u64 answered = 0U;      // success responses
    u64 refused = 0U;       // error responses
    u64 bindings = 0U;      // Binding requests answered
    u64 keepalives = 0U;    // Binding indications taken, unanswered (a client's NAT keepalive)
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

// The server of section 7 to 12 over UDP or a stream (each message framed by turn_frame), sans I/O.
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
    // `client`'s connection on the stream listener `listener` closed: the allocation of its 5-tuple ends, as nothing
    // can refresh or use it any more (RFC 8489 section 6.2.2: what a client learns over a connection lasts while it
    // is open).
    void on_closed(u16 listener, const Endpoint& client, u64 now_ns) noexcept;
    // Whether `client`'s 5-tuple on `listener` holds an allocation (one past its lifetime until on_timers ends it).
    [[nodiscard]] bool allocated(u16 listener, const Endpoint& client) const noexcept;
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

// ---- The client (sections 6, 7.1, 7.3, 7.4, 8, 9, 10.1, 10.3, 11.1, 11.4, 11.6 and 12) ----

// The relayed address families an Allocate asks for (section 7.1).
enum class TurnFamilies : u8
{
    Default, // no family attribute: the server's IPv4 (section 7.2)
    V4,      // REQUESTED-ADDRESS-FAMILY IPv4
    V6,      // REQUESTED-ADDRESS-FAMILY IPv6
    Dual,    // ADDITIONAL-ADDRESS-FAMILY IPv6: an IPv4 and an IPv6 relayed address
};

struct TurnClientConfig
{
    Endpoint server;       // the server's transport address: the 5-tuple's far end
    StunClientConfig stun; // LongTerm; its spans outlive the client (its understood list and sha256_first are TURN's)
    StunTimers timers;
    TurnFamilies families = TurnFamilies::Default;
    bool ipv4 = true; // the address families the client handles (section 7.3)
    bool ipv6 = true;
    u32 lifetime_s = 0U;              // LIFETIME asked for in Allocate and Refresh; 0 for none (the server's default)
    bool dont_fragment = false;       // DONT-FRAGMENT in the Allocate, so a Send may set DF if the server takes it
    TurnPorts ports = TurnPorts::Any; // EVEN-PORT
    cont::ConstSpan<u8> token;        // RESERVATION-TOKEN (kTurnTokenBytes) for a reserved port; empty for none
    u32 permissions = 32U;            // peer addresses at once
    u32 channels = 32U;               // channels at once, numbered from kTurnChannelFirst (at most 4096)
    u32 transactions = 8U;            // requests in flight at once
    // Section 9's note: NATs forget a UDP binding long before an allocation's refreshes are due, so a Binding
    // indication goes to the server whenever nothing else has for this long while allocated (RFC 8445 section 11's
    // Tr, 15 s; at least kTurnMinKeepaliveNs); 0 for none (a path without a NAT, or one kept alive otherwise).
    u64 keepalive_ns = 15'000'000'000U;
    // The 5-tuple is a TCP or TLS-over-TCP connection (RFC 8489 section 6.2.2, RFC 8656 sections 3.1, 12.5 and 15):
    // no request is sent twice, each timing out after timers.reliable_timeout_ns (Ti), ChannelData goes padded to
    // four, and nothing carries ECN. The host frames what arrives with turn_frame, hands each message to on_datagram
    // and reports the connection's end through on_closed.
    bool stream = false;
};

inline constexpr u64 kTurnMinKeepaliveNs = 1'000'000'000U;

enum class TurnClientState : u8
{
    Idle,       // no allocation: allocate() may make one (error() and end() say why the last one failed or ended)
    Allocating, // the Allocate is in flight
    Allocated,
    Deleting, // the delete is in flight, or the Allocate a release met on the wire; nothing is sent to peers
};

// Why an allocation ended.
enum class TurnEnd : u8
{
    None,
    Deleted,   // release(), or every family released (a delete that met 437 included: section 8.3)
    Expired,   // its lifetime passed without a refresh answered
    Lost,      // a request met 437: the server holds no allocation on the 5-tuple (section 8.3)
    OutOfSync, // a ChannelBind met 400 (section 12.3): deleted, for a fresh allocation
    Unusable,  // section 7.3: an address of a family the client does not handle or did not ask for, or a success
               // without its relayed address or lifetime: deleted, and no Allocate until reset()
    Closed,    // over a stream, its connection ended (on_closed, error() Failed), or a request on it went unanswered
               // for Ti (error() TimedOut), so the connection does not work and the host resets it (RFC 8489 section
               // 6.2.2): the server ends an allocation with its connection, and the next needs a new one
};

// Why a request failed: the error response's code, or the STUN client's verdict, or the transaction's end.
struct TurnError
{
    u16 code = 0U; // the error code, 0 for none
    StunFailure failure = StunFailure::None;
    StunOutcome outcome = StunOutcome::Pending; // Answered, TimedOut, IntegrityViolated or Failed (Pending: a lapse)
};

enum class TurnStart : u8
{
    Started,
    Busy,      // an allocation is being made, held or deleted
    Waiting,   // section 7.3's or 7.4's wait on this server, or on a family asked for: until hold_ns()
    Blocked,   // the server refused what only a new configuration fixes (400, 401, 403, 420, 441, 442, 300, or an
               // unusable answer): until reset()
    SameTuple, // a delete on this socket's 5-tuple failed, so what it was to delete may stand until its lifetime ends
               // (section 7.2's one allocation per 5-tuple; a 437 the client's delete could not clear included):
               // another client transport address
    Family,    // 440 refused a family asked for: never again on this server (section 7.4)
    Failed,    // no free transaction, no entropy, or the request does not fit
};

enum class TurnSend : u8
{
    Sent,
    NoAllocation,   // not Allocated
    Family,         // no relayed address of the peer's family (section 11.1)
    NoPermission,   // no live permission for the peer's address (section 11.1's MUST)
    NoDontFragment, // DF asked for, and the server did not take DONT-FRAGMENT (section 7.4's 420)
    TooLarge,       // more than a Send indication or a ChannelData message carries
    Failed,         // no entropy for the indication's transaction ID
};

// What a new transaction the client starts is, for TurnClientOutput::pace (RFC 8445 sections 5.1.1.2 and 14.2).
enum class TurnPace : u8
{
    New,   // a request asked for (allocate, permit, bind, release) or a refresh: a host's floor
    Retry, // a request again as a new transaction, after a challenge, a stale nonce, a 5xx, section 7.4's 420 or no
           // answer: an ICE session's Ta (section 5.1.1.2)
};

struct TurnClientCounters
{
    u64 requests = 0U;        // requests sent, retries included
    u64 retransmissions = 0U; // of them, the same request again
    u64 to_peer = 0U;         // Send indications and ChannelData sent
    u64 from_peer = 0U;       // peers' data delivered
    u64 icmp = 0U;            // ICMP errors delivered
    u64 not_turn = 0U;        // dropped: not from the 5-tuple, not STUN or ChannelData, or a method or class not TURN's
    u64 unmatched = 0U;       // dropped: a response no pending request has
    u64 no_permission = 0U;   // dropped: data or ICMP from a peer without a permission (sections 11.4 and 12.6)
    u64 no_channel = 0U;      // dropped: ChannelData on a channel neither bound nor being bound
    u64 malformed = 0U;       // dropped: a Data indication without its attributes, or an unknown required one
    u64 keepalives = 0U;      // Binding indications sent to hold the NAT's binding (TurnClientConfig::keepalive_ns)
    u64 paced = 0U;           // new transactions held for TurnClientOutput::pace
};

class TurnClientOutput
{
public:
    virtual ~TurnClientOutput() = default;
    // A datagram for the server on the 5-tuple's socket.
    virtual void to_server(u32 socket, const Endpoint& server, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept = 0;
    // A peer's datagram, relayed by the server.
    virtual void on_data(const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn) noexcept = 0;
    // An ICMP error a datagram toward `peer` met (section 11.6); its type and code read by the peer's family.
    virtual void on_icmp(const Endpoint& peer, const TurnIcmp& icmp) noexcept
    {
        static_cast<void>(peer);
        static_cast<void>(icmp);
    }
    // Whether a new transaction may leave now: an ICE session's Ta and a host's floor (RFC 8445 sections 5.1.1.2 and
    // 14.2). Refused, it waits in its transaction slot and is asked again at pace_at_ns(pace), which is then after
    // `now_ns`. Retransmissions are never asked. By default every one goes at once.
    [[nodiscard]] virtual bool pace(TurnPace pace, u64 now_ns) noexcept
    {
        static_cast<void>(pace);
        static_cast<void>(now_ns);
        return true;
    }
    [[nodiscard]] virtual u64 pace_at_ns(TurnPace pace) const noexcept
    {
        static_cast<void>(pace);
        return 0U;
    }
    // The client's state changed: Allocated (relayed(), mapped(), lifetime), Deleting (end(): release(), or a delete
    // of the client's own, section 12.3's out-of-sync ChannelBind or section 7.3's unusable answer), or Idle (error(),
    // end()).
    virtual void on_state(TurnClientState state) noexcept { static_cast<void>(state); }
    // A permission was installed (error.code 0 and outcome Answered), a wanted one's lifetime passed unrefreshed and
    // it is asked for again (error.code 0 and outcome Pending: not believed live until an Answered), or a request for
    // it failed: no longer kept.
    virtual void on_permission(const IpAddress& peer, const TurnError& error) noexcept
    {
        static_cast<void>(peer);
        static_cast<void>(error);
    }
    // A channel was bound, or its ChannelBind failed: no longer kept.
    virtual void on_channel(const Endpoint& peer, u16 channel, const TurnError& error) noexcept
    {
        static_cast<void>(peer);
        static_cast<void>(channel);
        static_cast<void>(error);
    }
};

// The client of sections 7 to 12 over UDP or a stream, sans I/O: one allocation on one server over one 5-tuple at a
// time.
// Lifetimes count from each request's first send, so the client never believes in a permission, a channel or an
// allocation the server has already dropped.
class TurnClient
{
public:
    static constexpr u64 kRefreshLeadNs = 60'000'000'000U;   // section 8: refresh about a minute before expiry
    static constexpr u64 kServerWaitNs = 60'000'000'000U;    // section 7.4's 486 and 508, section 7.3's 508
    static constexpr u64 kMismatchWaitNs = 120'000'000'000U; // section 7.4: after 437 on three 5-tuples
    static constexpr u32 kMismatchTuples = 3U;
    static constexpr u64 kChannelQuietNs = 300'000'000'000U; // section 12: an expired binding's number and peer

    // ready() is false for a configuration out of its bounds or storage the allocator refuses.
    TurnClient(memory::IAllocator& allocator, const TurnClientConfig& config, TurnClientOutput& output) noexcept;
    ~TurnClient();
    TurnClient(const TurnClient&) = delete;
    TurnClient& operator=(const TurnClient&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_ready; }

    // Sends the Allocate on `socket`'s 5-tuple toward the server. A 437 (section 7.2's one allocation per 5-tuple:
    // one whose answer the client lost, or that a replayed Allocate made) is answered once per call by a delete under
    // the client's credentials, and the Allocate is asked again once that is answered (a 437 to the delete as good,
    // section 8.3); a delete refused (another user's allocation: 441) or unanswered leaves the 5-tuple SameTuple for
    // the longest lifetime the server could have granted, as does a second 437.
    [[nodiscard]] TurnStart allocate(u32 socket, u64 now_ns) noexcept;
    // Targets new credentials or allocation options at the same server, clearing a Blocked refusal; false while not
    // Idle or for a configuration that changes the server, its transport, the table sizes or leaves its bounds. Waits,
    // 440's families and 437's 5-tuples are the server's facts, kept.
    [[nodiscard]] bool reset(const TurnClientConfig& config) noexcept;
    // Deletes the allocation (a Refresh with LIFETIME 0); every other request is abandoned. An Allocate still on the
    // wire is not: no delete goes before its answer, and only a success is then deleted (section 7.2).
    void release(u64 now_ns) noexcept;
    // Deletes one family of a dual allocation (section 8.1), its permissions and channels with it.
    void release_family(AddressFamily family, u64 now_ns) noexcept;
    // The 5-tuple carries again after a time it could not (the host's address under its socket back, S84), during
    // which nothing ran the client: the requests then on the wire are abandoned (a permission's or channel's asked
    // again as a retry), and the allocation is refreshed at once (section 8: the server's answer tells whether it still
    // holds it). Until that answer nothing more is asked; then on_state(Allocated) reports it again, as does a 441 or
    // 443 (section 5 answers them only for an allocation it holds), or a 437 ends it Lost (section 8.3). Unanswered
    // through its transaction, or refused otherwise, it ends Expired, and its 5-tuple takes no Allocate until it would
    // have expired (SameTuple). False, and nothing sent, unless Allocated with its lifetime not yet passed.
    [[nodiscard]] bool resume(u64 now_ns) noexcept;

    // Installs a permission for `peer` and keeps it refreshed until forget(); false when not Allocated, for a family
    // with no relayed address, or a full table.
    [[nodiscard]] bool permit(const IpAddress& peer, u64 now_ns) noexcept;
    void forget(const IpAddress& peer) noexcept;
    // Binds a channel to `peer` (its permission with it) and keeps both refreshed until unbind(); the channel number,
    // or 0 when not Allocated, for a family with no relayed address, or with no number free (section 12's quiet
    // time included).
    [[nodiscard]] u16 bind(const Endpoint& peer, u64 now_ns) noexcept;
    void unbind(const Endpoint& peer) noexcept;

    // Sends `data` to `peer`: as ChannelData on a bound channel, else as a Send indication (DF only that way).
    [[nodiscard]] TurnSend send(const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn, bool dont_fragment,
                                u64 now_ns) noexcept;
    // A datagram that arrived on `socket` from `source` (over a stream, one whole message as turn_frame frames it,
    // its padding included, Not-ECT): only the 5-tuple's are taken.
    void on_datagram(u32 socket, const Endpoint& source, cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns) noexcept;
    // Over a stream, `socket`'s connection ended: closed, reset, failed or never made (RFC 8489 section 6.2.2). Every
    // transaction on it fails, and an allocation on it ends Closed with nothing sent, the server ending it with the
    // connection; a 5-tuple kept from an Allocate (SameTuple) went with it, the next connection being another.
    void on_closed(u32 socket) noexcept;
    // Retransmissions, refreshes and expiries due by `now_ns`; when to run again (kNeverNs: never).
    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept;

    [[nodiscard]] TurnClientState state() const noexcept { return m_state; }
    // The relayed address of `family`; port 0 for none.
    [[nodiscard]] const Endpoint& relayed(AddressFamily family) const noexcept;
    // XOR-MAPPED-ADDRESS: the client's server-reflexive address on the 5-tuple.
    [[nodiscard]] const Endpoint& mapped() const noexcept { return m_mapped; }
    // RESERVATION-TOKEN of the allocation's success response; empty for none.
    [[nodiscard]] cont::ConstSpan<u8> token() const noexcept;
    [[nodiscard]] u64 expiry_ns() const noexcept { return m_expiry_ns; }
    // The server took DONT-FRAGMENT: a Send may set DF.
    [[nodiscard]] bool dont_fragment() const noexcept { return m_dont_fragment; }
    // The largest datagram toward a peer of `family` whose Send indication carrying DONT-FRAGMENT, as this client
    // writes it (section 11.1: the header, XOR-PEER-ADDRESS, DATA's header and padding, DONT-FRAGMENT, its
    // FINGERPRINT), fits in `bytes`; 0 for none. Never under `bytes` less kTurnSendIndicationBytes.
    [[nodiscard]] usize indication_room(AddressFamily family, usize bytes) const noexcept;
    [[nodiscard]] const TurnError& error() const noexcept { return m_error; }
    [[nodiscard]] TurnEnd end() const noexcept { return m_end; }
    // No Allocate of the configured families before this time (sections 7.3 and 7.4's waits); 0 for none.
    [[nodiscard]] u64 hold_ns() const noexcept;
    // Whether the peer's address has a permission the client believes live.
    [[nodiscard]] bool permitted(const IpAddress& peer, u64 now_ns) const noexcept;
    // The channel bound to `peer` (a success answered and not expired) while allocated and unexpired; 0 for none.
    [[nodiscard]] u16 channel(const Endpoint& peer, u64 now_ns) const noexcept;
    // The same, with when that binding or the allocation expires unless refreshed, the earlier, in `until_ns` (left
    // alone for none).
    [[nodiscard]] u16 channel(const Endpoint& peer, u64 now_ns, u64& until_ns) const noexcept;
    // The peer channel `number` holds (bound, being bound, or quiet after either), for what quotes it: false for none.
    [[nodiscard]] bool channel_peer(u16 number, Endpoint& out) const noexcept;
    [[nodiscard]] const TurnClientCounters& counters() const noexcept { return m_counters; }

private:
    enum class Kind : u8
    {
        None,
        Allocate,
        Refresh,
        Permission,
        Channel,
    };
    struct Pending
    {
        Kind kind = Kind::None;
        u32 target = 0U;            // Permission and Channel: the table's index
        u8 family = 0U;             // Refresh: REQUESTED-ADDRESS-FAMILY's byte, 0 for every family
        bool deletes = false;       // Refresh: LIFETIME 0
        bool dont_fragment = false; // Allocate: DONT-FRAGMENT carried
        bool held = false;          // waiting for TurnClientOutput::pace: not sent, and no answer is its
        TurnPace pace = TurnPace::New;
        u64 first_ns = 0U; // the request's first send: what it grants counts from here
        usize size = 0U;   // its bytes, kept for retransmissions
        StunTransaction transaction;
        StunAttempt attempt;
    };
    struct Permission
    {
        IpAddress address;
        u64 expiry_ns = 0U;  // installed until, 0 for not installed
        u32 pending = ~0U;   // the slot of its CreatePermission, ~0U for none
        u32 holds = 0U;      // wanted channels on the address
        bool wanted = false; // permit()ed
        bool used = false;
        bool again = false; // its last request went unanswered: the next is a retry
    };
    struct Channel
    {
        Endpoint peer;
        u64 expiry_ns = 0U; // bound until, 0 for not bound
        u64 quiet_ns = 0U;  // section 12: neither number nor peer binds elsewhere before this
        u32 pending = ~0U;  // the slot of its ChannelBind
        bool wanted = false;
        bool used = false;  // holds a peer: bound, being bound or quiet
        bool again = false; // its last ChannelBind went unanswered: the next is a retry
    };

    [[nodiscard]] TurnStart refusal(u32 socket, u64 now_ns) const noexcept;
    [[nodiscard]] u32 free_slot() const noexcept;
    [[nodiscard]] cont::Span<u8> request_bytes(u32 slot) const noexcept;
    // Writes the request in `slot` under `id`; `method` its STUN method.
    [[nodiscard]] bool write(u32 slot, const StunId& id, u16& method) noexcept;
    [[nodiscard]] bool start(u32 slot, u64 now_ns) noexcept;
    // Sends the request in `slot` as a new transaction when the output's pace lets it go now, else holds it there;
    // false when it cannot be sent.
    [[nodiscard]] bool launch(u32 slot, TurnPace pace, u64 now_ns) noexcept;
    // Takes a free transaction for `request` and launches it: its slot, or ~0U when none is free or it cannot be sent.
    u32 open(const Pending& request, TurnPace pace, u64 now_ns) noexcept;
    void transmit(u32 slot, u64 now_ns) noexcept;
    void to_server(cont::ConstSpan<u8> bytes, Ecn ecn, u64 now_ns) noexcept;
    void keepalive(u64 now_ns) noexcept;
    void abandon(u32 slot) noexcept;
    void remove(TurnEnd end, u64 now_ns) noexcept;
    void send_delete(u64 now_ns) noexcept;
    // An Allocate ended without saying whether one of its sends made the allocation: deleted all the same, then
    // reported (Deleting, then Idle) or, for a retry's challenge, asked again once the delete is answered.
    void delete_unknown(bool again, u64 now_ns) noexcept;
    // A delete answered or met by 437: the Allocate asked again (delete_unknown's retry), or the end.
    void deleted(u64 now_ns) noexcept;
    // A delete failed: no Allocate on the 5-tuple before the allocation it was to delete expires (m_expiry_ns).
    void keep_tuple(u64 now_ns) noexcept;
    // Section 7.4: a 437 left on this 5-tuple, counted toward the three before the server's two-minute wait.
    void mismatched(u64 now_ns) noexcept;
    void ended(TurnEnd end) noexcept;
    // Over a stream, the connection under the allocation ended or does not work: everything ends Closed.
    void closed(StunOutcome outcome) noexcept;
    void drop_family(u32 family, u64 now_ns) noexcept;
    void on_response(u32 slot, const StunMessage& message, u64 now_ns) noexcept;
    void on_failed(u32 slot, const TurnError& error, const StunMessage* message, u64 now_ns) noexcept;
    void fail_allocate(const Pending& done, const TurnError& error, const StunMessage* message, bool unknown,
                       u64 now_ns) noexcept;
    void on_allocated(const Pending& done, const StunMessage& message, u64 now_ns) noexcept;
    void on_refreshed(const Pending& done, const StunMessage& message, u64 now_ns) noexcept;
    // The server answered resume()'s refresh without a 437: the allocation is reported again.
    void resumed(u64 now_ns) noexcept;
    void on_data_indication(const StunMessage& message, Ecn ecn, u64 now_ns) noexcept;
    void on_channel_data(cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns) noexcept;
    void settle(u64 now_ns) noexcept;
    [[nodiscard]] bool live(u64 now_ns) const noexcept;
    [[nodiscard]] bool relays(const IpAddress& address) const noexcept;
    [[nodiscard]] u32 find_permission(const IpAddress& address) const noexcept;
    [[nodiscard]] u32 find_channel(const Endpoint& peer) const noexcept;
    // The address's permission entry, taken when it has none; ~0U for a full table.
    [[nodiscard]] u32 hold_permission(const IpAddress& address) noexcept;
    // Permission `index` installed until `until_ns` by a success sent at its time (a CreatePermission's, or a
    // ChannelBind's, section 12.3): reported when it was not believed live, is now, and `report`.
    void install(u32 index, u64 until_ns, bool report, u64 now_ns) noexcept;
    [[nodiscard]] bool hears(const IpAddress& address, u64 now_ns) const noexcept;

    memory::IAllocator& m_allocator;
    TurnClientConfig m_config;
    TurnClientOutput& m_output;
    StunClient m_stun;
    StunRto m_rto;
    Pending* m_slots = nullptr;
    u8* m_requests = nullptr; // m_config.transactions * kTurnRequestBytes
    Permission* m_permissions = nullptr;
    Channel* m_channels = nullptr;
    u8* m_scratch = nullptr; // kStunMaxBytes: every Send indication and ChannelData message
    TurnClientState m_state = TurnClientState::Idle;
    u32 m_socket = 0U;
    Endpoint m_relayed[2]; // IPv4, IPv6
    bool m_dual = false;   // the allocation was made with both families
    Endpoint m_mapped;
    u64 m_expiry_ns = 0U;
    u64 m_refresh_ns = kNeverNs;  // when the next Refresh is due
    bool m_refresh_again = false; // the last Refresh went unanswered: the next is a retry
    bool m_resuming = false;      // resume()'s refresh is unanswered: nothing else is asked
    u64 m_sent_ns = 0U;           // the last datagram to the server: the keepalive counts from it
    u8 m_token[kTurnTokenBytes] = {};
    bool m_token_held = false;
    bool m_dont_fragment = false;
    bool m_blocked = false;
    u8 m_never = 0U;              // families 440 refused: bit 0 IPv4, bit 1 IPv6
    u64 m_family_hold_ns[2] = {}; // section 7.3's 508 per family
    u64 m_hold_ns = 0U;
    // A 5-tuple the server may hold an allocation on that no delete of the client's reached, until `until_ns`.
    struct Kept
    {
        u32 socket = 0U;
        u64 until_ns = 0U;
        bool unknown = false; // one an Allocate under the credentials then may have made (delete_unknown)
    };
    Kept m_kept[kMismatchTuples] = {};
    u32 m_mismatches = 0U;   // 5-tuples 437 left since the last allocation made (section 7.4's three)
    bool m_unknown = false;  // the allocation being deleted is one an Allocate may have made (delete_unknown)
    bool m_again = false;    // the Allocate is asked again once that delete is answered
    bool m_cleared = false;  // this allocate()'s 437 was answered by a delete (fail_allocate): never twice
    bool m_clearing = false; // and that delete is unanswered
    TurnError m_error;
    TurnEnd m_end = TurnEnd::None;
    TurnClientCounters m_counters;
    bool m_ready = false;
};

} // namespace crd::net
