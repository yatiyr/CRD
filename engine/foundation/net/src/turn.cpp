// crd-net -- TURN (NET-REACH; docs/design/network-foundation.md#turn; RFC 8656).

#include <crd/containers/wire_bytes.hpp>
#include <crd/crypto/provider.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/turn.hpp>

#include <algorithm>
#include <cstring>

namespace crd::net
{
namespace
{
using cont::wire_load;
using cont::wire_store;

constexpr u32 kFamilies = 2U; // IPv4, IPv6
constexpr usize kTupleKeyBytes = 20U;
constexpr u8 kFamilyIpv4 = 0x01U;
constexpr u8 kFamilyIpv6 = 0x02U;

// The comprehension-required attributes TURN defines (section 18), DONT-FRAGMENT last.
constexpr u16 kUnderstoodDf[] = {
    iana::kStunAttributeChannelNumber,     iana::kStunAttributeLifetime,
    iana::kStunAttributeXorPeerAddress,    iana::kStunAttributeData,
    iana::kStunAttributeXorRelayedAddress, iana::kStunAttributeRequestedAddressFamily,
    iana::kStunAttributeEvenPort,          iana::kStunAttributeRequestedTransport,
    iana::kStunAttributeReservationToken,  iana::kStunAttributeDontFragment,
};

[[nodiscard]] u32 family_index(AddressFamily family) noexcept
{
    return (family == AddressFamily::V4) ? 0U : 1U;
}

[[nodiscard]] u64 seconds_ns(u64 seconds) noexcept
{
    return seconds * kNanosPerSecond;
}

// The 5-tuple's key: the client's address in its IPv4-mapped form, its port and the listener.
void tuple_key(u16 listener, const Endpoint& client, u8 (&out)[kTupleKeyBytes]) noexcept
{
    const IpAddress address = client.address.mapped();
    std::memcpy(out, address.bytes, 16U);
    wire_store<u16>(out, 16U, client.port);
    wire_store<u16>(out, 18U, listener);
}

void u32_key(u32 value, u8 (&out)[4]) noexcept
{
    wire_store<u32>(out, 0U, value);
}

[[nodiscard]] bool read_u32(const StunAttribute& attribute, u32& out) noexcept
{
    if (attribute.value.size() != 4U)
    {
        return false;
    }
    out = wire_load<u32>(attribute.value, 0U);
    return true;
}

struct Range
{
    u8 family; // 4 or 6
    u8 bits;
    u8 bytes[4]; // the prefix's first bytes; the rest are zero
};

[[nodiscard]] bool in_range(const IpAddress& address, const Range& range) noexcept
{
    const AddressFamily family = (range.family == 4U) ? AddressFamily::V4 : AddressFamily::V6;
    IpAddress base;
    base.family = family;
    std::memcpy(base.bytes, range.bytes, 4U);
    return IpPrefix{base, range.bits}.contains(address);
}

// Section 21.4's tunnels: Teredo (RFC 4380) and 6to4 (RFC 3056).
constexpr Range kTunnels[] = {
    {6U, 32U, {0x20U, 0x01U, 0x00U, 0x00U}},
    {6U, 16U, {0x20U, 0x02U, 0U, 0U}},
};

// Relayed nowhere (the tunnels too, below), destinations no client may send to.
constexpr Range kNever[] = {
    {4U, 8U, {0U, 0U, 0U, 0U}},    // "this network" (RFC 791)
    {4U, 4U, {224U, 0U, 0U, 0U}},  // multicast
    {4U, 4U, {240U, 0U, 0U, 0U}},  // reserved, and the limited broadcast address
    {6U, 8U, {0xFFU, 0U, 0U, 0U}}, // multicast
};

// Refused unless the policy allows them (RFC 6890's special-purpose ranges a public relay must not reach).
constexpr Range kSpecial[] = {
    {4U, 8U, {10U, 0U, 0U, 0U}},
    {4U, 10U, {100U, 64U, 0U, 0U}}, // shared address space (carrier-grade NAT)
    {4U, 8U, {127U, 0U, 0U, 0U}},
    {4U, 16U, {169U, 254U, 0U, 0U}},
    {4U, 12U, {172U, 16U, 0U, 0U}},
    {4U, 24U, {192U, 0U, 0U, 0U}}, // IETF protocol assignments
    {4U, 16U, {192U, 168U, 0U, 0U}},
    {4U, 15U, {198U, 18U, 0U, 0U}},          // benchmarking
    {6U, 7U, {0xFCU, 0U, 0U, 0U}},           // unique local
    {6U, 10U, {0xFEU, 0x80U, 0U, 0U}},       // link-local
    {6U, 10U, {0xFEU, 0xC0U, 0U, 0U}},       // site-local
    {6U, 64U, {0x01U, 0x00U, 0U, 0U}},       // discard-only
    {6U, 32U, {0x00U, 0x64U, 0xFFU, 0x9BU}}, // NAT64's well-known and local-use prefixes reach IPv4
};

[[nodiscard]] bool in_any(const IpAddress& address, cont::ConstSpan<Range> ranges) noexcept
{
    return std::ranges::any_of(ranges, [&address](const Range& range) { return in_range(address, range); });
}

[[nodiscard]] bool in_any(const IpAddress& address, cont::ConstSpan<IpPrefix> prefixes) noexcept
{
    return std::ranges::any_of(prefixes, [&address](const IpPrefix& prefix) { return prefix.contains(address); });
}

// ::/96 apart from ::1: the unspecified and IPv4-compatible addresses.
[[nodiscard]] bool compatible(const IpAddress& address) noexcept
{
    for (usize index = 0U; index < 12U; ++index)
    {
        if (address.bytes[index] != 0U)
        {
            return false;
        }
    }
    return !address.is_loopback();
}
} // namespace

// ---- The wire ----

cont::ConstSpan<u16> turn_understood(bool dont_fragment) noexcept
{
    const cont::ConstSpan<u16> all(kUnderstoodDf);
    return dont_fragment ? all : all.first(all.size() - 1U);
}

bool turn_read_channel_data(cont::ConstSpan<u8> datagram, TurnChannelData& out) noexcept
{
    if (datagram.size() < kTurnChannelHeaderBytes)
    {
        return false;
    }
    const u16 channel = wire_load<u16>(datagram, 0U);
    const usize end = kTurnChannelHeaderBytes + wire_load<u16>(datagram, 2U);
    if (channel < kTurnChannelFirst || channel > kTurnChannelLast || datagram.size() < end ||
        datagram.size() > ((end + 3U) & ~usize{3U}))
    {
        return false;
    }
    out.channel = channel;
    out.data = datagram.subspan(kTurnChannelHeaderBytes, end - kTurnChannelHeaderBytes);
    return true;
}

bool turn_read_quote(cont::ConstSpan<u8> quote, TurnQuote& out) noexcept
{
    if (quote.size() <= kTurnChannelHeaderBytes)
    {
        return false;
    }
    const u16 first = wire_load<u16>(quote, 0U);
    if (first >= kTurnChannelFirst && first <= kTurnChannelLast)
    {
        const usize length = wire_load<u16>(quote, 2U);
        const usize held = quote.size() - kTurnChannelHeaderBytes;
        if (length == 0U)
        {
            return false;
        }
        out = TurnQuote{first, Endpoint{}, quote.subspan(kTurnChannelHeaderBytes, (length < held) ? length : held)};
        return true;
    }
    if (quote.size() <= kStunHeaderBytes || first != stun_type(iana::kStunMethodSend, StunClass::Indication) ||
        wire_load<u32>(quote, 4U) != kStunMagicCookie)
    {
        return false;
    }
    // Each attribute's first occurrence (RFC 8489 section 14), as much of it as the quote holds.
    TurnQuote read;
    bool addressed = false;
    bool carried = false;
    for (usize at = kStunHeaderBytes; at + 4U <= quote.size();)
    {
        const u16 type = wire_load<u16>(quote, at);
        const usize length = wire_load<u16>(quote, at + 2U);
        const usize held = quote.size() - (at + 4U);
        const StunAttribute attribute{type, quote.subspan(at + 4U, (length < held) ? length : held)};
        if (type == iana::kStunAttributeXorPeerAddress && !addressed)
        {
            addressed = true;
            if (length > held || !stun_read_address(quote, attribute, true, read.peer))
            {
                return false;
            }
        }
        else if (type == iana::kStunAttributeData && !carried)
        {
            carried = true;
            read.data = attribute.value;
        }
        at += 4U + ((length + 3U) & ~usize{3U});
    }
    if (!addressed || read.data.empty())
    {
        return false;
    }
    out = read;
    return true;
}

usize turn_write_channel_data(u16 channel, cont::ConstSpan<u8> data, cont::Span<u8> out) noexcept
{
    const usize size = kTurnChannelHeaderBytes + data.size();
    if (channel < kTurnChannelFirst || channel > kTurnChannelLast || data.size() > 0xFFFFU || out.size() < size)
    {
        return 0U;
    }
    if (!data.empty())
    {
        std::memcpy(out.data() + kTurnChannelHeaderBytes, data.data(), data.size());
    }
    return turn_wrap_channel_data(channel, out.first(size)) ? size : 0U;
}

bool turn_wrap_channel_data(u16 channel, cont::Span<u8> message) noexcept
{
    if (channel < kTurnChannelFirst || channel > kTurnChannelLast || message.size() < kTurnChannelHeaderBytes ||
        message.size() - kTurnChannelHeaderBytes > 0xFFFFU)
    {
        return false;
    }
    wire_store<u16>(message, 0U, channel);
    wire_store<u16>(message, 2U, static_cast<u16>(message.size() - kTurnChannelHeaderBytes));
    return true;
}

TurnFrame turn_frame(cont::ConstSpan<u8> stream) noexcept
{
    if (stream.empty())
    {
        return TurnFrame{TurnFrameKind::Partial, kTurnChannelHeaderBytes};
    }
    // Section 12's first byte: 64 to 79 ChannelData, 0 to 63 STUN, the rest (the reserved range, RTP and anything
    // else past it) nothing. A TLS or DTLS record (20 to 63) takes the STUN branch and fails its length or cookie.
    if ((stream[0] & 0xF0U) == 0x40U)
    {
        if (stream.size() < kTurnChannelHeaderBytes)
        {
            return TurnFrame{TurnFrameKind::Partial, kTurnChannelHeaderBytes};
        }
        const usize bytes = turn_stream_bytes(kTurnChannelHeaderBytes + wire_load<u16>(stream, 2U));
        return TurnFrame{(stream.size() < bytes) ? TurnFrameKind::Partial : TurnFrameKind::ChannelData, bytes};
    }
    if (stream[0] > 0x3FU || (stream.size() >= 4U && (wire_load<u16>(stream, 2U) & 3U) != 0U) ||
        (stream.size() >= 8U && wire_load<u32>(stream, 4U) != kStunMagicCookie))
    {
        return TurnFrame{TurnFrameKind::Invalid, 0U};
    }
    const usize bytes = kStunHeaderBytes + ((stream.size() >= 4U) ? usize{wire_load<u16>(stream, 2U)} : 0U);
    return TurnFrame{(stream.size() < bytes) ? TurnFrameKind::Partial : TurnFrameKind::Stun, bytes};
}

bool turn_read_lifetime(const StunAttribute& attribute, u32& seconds) noexcept
{
    return read_u32(attribute, seconds);
}

bool turn_read_channel_number(const StunAttribute& attribute, u16& channel) noexcept
{
    u32 value = 0U;
    if (!read_u32(attribute, value))
    {
        return false;
    }
    channel = static_cast<u16>(value >> 16U);
    return true;
}

bool turn_read_transport(const StunAttribute& attribute, u8& protocol) noexcept
{
    u32 value = 0U;
    if (!read_u32(attribute, value))
    {
        return false;
    }
    protocol = static_cast<u8>(value >> 24U);
    return true;
}

bool turn_read_family(const StunAttribute& attribute, u8& family) noexcept
{
    u32 value = 0U;
    if (!read_u32(attribute, value))
    {
        return false;
    }
    family = static_cast<u8>(value >> 24U);
    return true;
}

bool turn_read_even_port(const StunAttribute& attribute, bool& reserve) noexcept
{
    if (attribute.value.size() != 1U)
    {
        return false;
    }
    reserve = (attribute.value[0] & 0x80U) != 0U;
    return true;
}

bool turn_read_icmp(const StunAttribute& attribute, TurnIcmp& out) noexcept
{
    if (attribute.value.size() != 8U)
    {
        return false;
    }
    out.type = attribute.value[2];
    out.code = attribute.value[3];
    out.data = wire_load<u32>(attribute.value, 4U);
    return true;
}

bool turn_read_address_error(const StunAttribute& attribute, u8& family, u16& code) noexcept
{
    // The family, 13 reserved bits, the class (3 to 6) and the number (0 to 99), then a reason phrase of text.
    if (attribute.value.size() < 4U || attribute.value.size() > 4U + kStunMaxReadText)
    {
        return false;
    }
    const u32 klass = attribute.value[2] & 0x07U;
    const u32 number = attribute.value[3];
    if (klass < 3U || klass > 6U || number > 99U)
    {
        return false;
    }
    family = attribute.value[0];
    code = static_cast<u16>((klass * 100U) + number);
    return true;
}

bool turn_add_lifetime(StunWriter& writer, u32 seconds) noexcept
{
    u8 value[4] = {};
    wire_store<u32>(value, 0U, seconds);
    return writer.add(iana::kStunAttributeLifetime, value);
}

bool turn_add_channel_number(StunWriter& writer, u16 channel) noexcept
{
    u8 value[4] = {};
    wire_store<u16>(value, 0U, channel);
    return writer.add(iana::kStunAttributeChannelNumber, value);
}

bool turn_add_transport(StunWriter& writer, u8 protocol) noexcept
{
    const u8 value[4] = {protocol, 0U, 0U, 0U};
    return writer.add(iana::kStunAttributeRequestedTransport, value);
}

bool turn_add_family(StunWriter& writer, u16 type, u8 family) noexcept
{
    const u8 value[4] = {family, 0U, 0U, 0U};
    return writer.add(type, value);
}

bool turn_add_even_port(StunWriter& writer, bool reserve) noexcept
{
    const u8 value[1] = {reserve ? u8{0x80U} : u8{0U}};
    return writer.add(iana::kStunAttributeEvenPort, value);
}

bool turn_add_icmp(StunWriter& writer, const TurnIcmp& icmp) noexcept
{
    u8 value[8] = {0U, 0U, icmp.type, icmp.code};
    wire_store<u32>(value, 4U, icmp.data);
    return writer.add(iana::kStunAttributeIcmp, value);
}

bool turn_add_address_error(StunWriter& writer, u8 family, u16 code) noexcept
{
    const cont::ConstSpan<u8> reason = stun_reason_phrase(code);
    if (code < 300U || code > 699U || reason.size() > kStunMaxCharacters)
    {
        return false;
    }
    u8 value[4U + kStunMaxCharacters] = {family, 0U, static_cast<u8>(code / 100U), static_cast<u8>(code % 100U)};
    if (!reason.empty())
    {
        std::memcpy(value + 4U, reason.data(), reason.size());
    }
    return writer.add(iana::kStunAttributeAddressErrorCode, cont::ConstSpan<u8>(value, 4U + reason.size()));
}

// ---- The peer policy ----

bool turn_peer_allowed(const TurnPeerPolicy& policy, const IpAddress& peer) noexcept
{
    const bool v6 = peer.family == AddressFamily::V6;
    if (peer.is_unspecified() || in_any(peer, kNever) || in_any(peer, kTunnels) ||
        (v6 && (peer.is_v4_mapped() || compatible(peer))) || in_any(peer, policy.deny))
    {
        return false;
    }
    if (in_any(peer, policy.allow))
    {
        return true;
    }
    return !peer.is_loopback() && !in_any(peer, kSpecial);
}

// ---- The server ----

struct TurnServer::Request
{
    u16 listener = 0U;
    Endpoint client;
    StunMessage message;
    StunLongTermVerdict verdict;
    u64 now_ns = 0U;
    usize unknowns = 0U;
    u16 unknown[kStunListedUnknown] = {};
};

TurnServer::TurnServer(memory::IAllocator& allocator, const TurnServerConfig& config, TurnRelays& relays,
                       TurnServerOutput& output) noexcept
    : m_allocator(allocator), m_config(config), m_relays(relays), m_output(output), m_auth(config.auth),
      m_tuples(allocator, config.allocations), m_relayed(allocator, config.allocations * kFamilies),
      m_users(allocator, config.allocations), m_deadlines(allocator)
{
    const bool valid = m_auth.ready() && config.allocations != 0U && config.allocations <= (1U << 20U) &&
                       config.user_allocations != 0U && config.permissions != 0U && config.permissions <= 1024U &&
                       config.channels != 0U && config.channels <= 4096U && config.reservations <= (1U << 20U) &&
                       config.max_lifetime_s >= kTurnDefaultLifetimeS && config.max_lifetime_s <= kTurnMaxLifetimeS &&
                       (config.ipv4 || config.ipv6) && config.software.size() <= kStunMaxReadText;
    if (!valid || !m_tuples.ready() || !m_relayed.ready() || !m_users.ready())
    {
        return;
    }
    const usize permissions = usize{config.allocations} * kFamilies * config.permissions;
    const usize channels = usize{config.allocations} * config.channels;
    const u32 timed = config.allocations + config.reservations;
    m_allocations = memory::try_construct_array<Allocation>(m_allocator, config.allocations);
    m_permissions = memory::try_construct_array<Permission>(m_allocator, permissions);
    m_channels = memory::try_construct_array<Channel>(m_allocator, channels);
    m_user_slots = memory::try_construct_array<User>(m_allocator, config.allocations);
    m_reservations = (config.reservations != 0U)
                         ? memory::try_construct_array<Reservation>(m_allocator, config.reservations)
                         : nullptr;
    m_due = memory::try_construct_array<u32>(m_allocator, timed);
    m_free_allocations = memory::try_construct_array<u32>(m_allocator, config.allocations);
    m_free_users = memory::try_construct_array<u32>(m_allocator, config.allocations);
    m_scratch = memory::try_construct_array<u8>(m_allocator, kStunMaxBytes);
    m_ready = m_allocations != nullptr && m_permissions != nullptr && m_channels != nullptr &&
              m_user_slots != nullptr && (m_reservations != nullptr || config.reservations == 0U) && m_due != nullptr &&
              m_free_allocations != nullptr && m_free_users != nullptr && m_scratch != nullptr &&
              m_deadlines.init(timed);
    // The free indices, the next one taken last: allocation i is the stack's entry allocations - 1 - live.
    for (u32 index = 0U; m_ready && index < config.allocations; ++index)
    {
        m_free_allocations[config.allocations - 1U - index] = index;
        m_free_users[index] = index;
    }
    m_free_user_count = config.allocations;
}

TurnServer::~TurnServer()
{
    if (m_ready)
    {
        for (u32 index = 0U; index < m_config.allocations; ++index)
        {
            if (m_allocations[index].used)
            {
                end(index, m_now_ns);
            }
        }
        for (u32 index = 0U; index < m_config.reservations; ++index)
        {
            if (m_reservations[index].expiry_ns != 0U)
            {
                m_relays.close(m_reservations[index].relay.id);
            }
        }
    }
    const usize permissions = usize{m_config.allocations} * kFamilies * m_config.permissions;
    memory::destroy_array(m_allocator, m_allocations, m_config.allocations);
    memory::destroy_array(m_allocator, m_permissions, permissions);
    memory::destroy_array(m_allocator, m_channels, usize{m_config.allocations} * m_config.channels);
    memory::destroy_array(m_allocator, m_user_slots, m_config.allocations);
    memory::destroy_array(m_allocator, m_reservations, m_config.reservations);
    memory::destroy_array(m_allocator, m_due, m_config.allocations + m_config.reservations);
    memory::destroy_array(m_allocator, m_free_allocations, m_config.allocations);
    memory::destroy_array(m_allocator, m_free_users, m_config.allocations);
    memory::destroy_array(m_allocator, m_scratch, kStunMaxBytes);
}

u32 TurnServer::find(u16 listener, const Endpoint& client) const noexcept
{
    u8 key[kTupleKeyBytes] = {};
    tuple_key(listener, client, key);
    return m_tuples.find(key);
}

bool TurnServer::allocated(u16 listener, const Endpoint& client) const noexcept
{
    return m_ready && find(listener, client) != kNoConnection;
}

u32 TurnServer::find_live(u16 listener, const Endpoint& client, u64 now_ns) noexcept
{
    // What expired before on_timers ran is gone for a request too: a Refresh never revives it, and a new Allocate on
    // its 5-tuple is no mismatch.
    const u32 index = find(listener, client);
    if (index == kNoConnection)
    {
        return index;
    }
    expire(index, now_ns);
    return m_allocations[index].used ? index : kNoConnection;
}

TurnServer::Permission* TurnServer::permission(u32 index, u32 family, const IpAddress& address, u64 now_ns) noexcept
{
    Permission* const first = m_permissions + ((usize{index} * kFamilies) + family) * m_config.permissions;
    for (u32 entry = 0U; entry < m_config.permissions; ++entry)
    {
        if (first[entry].expiry_ns > now_ns && first[entry].address == address)
        {
            return first + entry;
        }
    }
    return nullptr;
}

bool TurnServer::admit_rate(Allocation& allocation, usize bytes, u64 now_ns) noexcept
{
    if (m_config.user_bytes_per_second == 0U)
    {
        return true;
    }
    const GateRule rule{m_config.user_bytes_per_second, kNanosPerSecond};
    RateGate& gate = m_user_slots[allocation.user_slot].gate;
    if (gate.open_at(rule) > now_ns)
    {
        allocation.usage.dropped_bytes += bytes;
        ++m_counters.over_rate;
        return false;
    }
    gate.charge(static_cast<u32>(bytes), rule, now_ns);
    return true;
}

StunWriter TurnServer::start(const Request& request, StunClass klass) noexcept
{
    return StunWriter(cont::Span<u8>(m_scratch, kStunMaxBytes), request.message.method(), klass, request.message.id());
}

void TurnServer::finish(StunWriter& writer, const Request& request) noexcept
{
    // A request that authenticated is answered with SOFTWARE and integrity (RFC 8656 section 5, RFC 8489 section
    // 9.2.4), its errors included; one that did not gets neither, so a forged request draws as little as it can
    // (decision S85.8).
    if (request.verdict.answer != StunIntegrity::None)
    {
        if (!m_config.software.empty())
        {
            static_cast<void>(writer.add_text(iana::kStunAttributeSoftware, m_config.software));
        }
        static_cast<void>(m_auth.seal(writer, request.verdict));
    }
    if (m_config.fingerprint)
    {
        static_cast<void>(writer.add_fingerprint());
    }
    if (writer.ok())
    {
        m_output.to_client(request.listener, request.client, writer.bytes(), Ecn::NotEct);
    }
}

void TurnServer::refuse(const Request& request, u16 code) noexcept
{
    StunWriter writer = start(request, StunClass::Error);
    static_cast<void>(writer.add_error_code(code, stun_reason_phrase(code)));
    if (code == iana::kStunErrorUnauthenticated || code == iana::kStunErrorStaleNonce)
    {
        static_cast<void>(m_auth.challenge(writer, request.client, request.now_ns));
    }
    else if (code == iana::kStunErrorUnknownAttribute)
    {
        const usize listed = (request.unknowns < kStunListedUnknown) ? request.unknowns : kStunListedUnknown;
        static_cast<void>(
            writer.add_types(iana::kStunAttributeUnknownAttributes, cont::ConstSpan<u16>(request.unknown, listed)));
    }
    finish(writer, request);
    ++m_counters.refused;
}

void TurnServer::send_to_client(Allocation& allocation, cont::ConstSpan<u8> bytes, usize payload, Ecn ecn) noexcept
{
    m_output.to_client(allocation.listener, allocation.client, bytes, ecn);
    allocation.usage.to_client_bytes += payload;
    ++allocation.usage.to_client_datagrams;
    ++m_counters.to_client;
}

void TurnServer::on_client(u16 listener, const Endpoint& client, cont::ConstSpan<u8> datagram, Ecn ecn,
                           u64 now_ns) noexcept
{
    if (!m_ready)
    {
        return;
    }
    m_now_ns = now_ns;
    // Section 12: a first byte of 64 to 79 is ChannelData; 0 to 3 is STUN; anything else is no TURN message.
    if (!datagram.empty() && (datagram[0] & 0xF0U) == 0x40U)
    {
        on_channel_data(listener, client, datagram, ecn, now_ns);
        return;
    }
    Request request;
    request.listener = listener;
    request.client = client;
    request.now_ns = now_ns;
    if (request.message.parse(datagram) != StunRefusal::None)
    {
        ++m_counters.not_turn;
        return;
    }
    const u16 method = request.message.method();
    const StunClass klass = request.message.klass();
    if (klass == StunClass::Indication && method == iana::kStunMethodSend)
    {
        on_send(listener, client, request.message, ecn, now_ns);
        return;
    }
    if (klass == StunClass::Indication && method == iana::kStunMethodBinding)
    {
        ++m_counters.keepalives; // a client holding its NAT's binding (section 9's note): nothing to answer
        return;
    }
    // RFC 8489 section 6.3: a method this server does not support, or a class its method does not allow, is dropped.
    const bool turn_request = method == iana::kStunMethodAllocate || method == iana::kStunMethodRefresh ||
                              method == iana::kStunMethodCreatepermission || method == iana::kStunMethodChannelbind;
    if (klass != StunClass::Request || (!turn_request && method != iana::kStunMethodBinding))
    {
        ++m_counters.not_turn;
        return;
    }
    if (method == iana::kStunMethodBinding)
    {
        // A TURN server is a STUN server (section 5): Binding is answered without credentials.
        StunServerConfig binding; // without SOFTWARE, as every unauthenticated answer (decision S85.8)
        const cont::ConstSpan<u8> answer =
            stun_answer_binding(datagram, client, binding, cont::Span<u8>(m_scratch, kStunMaxBytes));
        if (!answer.empty())
        {
            m_output.to_client(listener, client, answer, Ecn::NotEct);
            ++m_counters.bindings;
        }
        return;
    }
    on_request(request);
}

void TurnServer::on_request(Request& request) noexcept
{
    // RFC 8489 section 6.3: the long-term mechanism's checks, then the comprehension-required attributes.
    m_auth.judge(request.message, request.client, request.now_ns, request.verdict);
    if (request.verdict.error != 0U)
    {
        refuse(request, request.verdict.error);
        return;
    }
    // Without DF at the relays, DONT-FRAGMENT is an unknown required attribute (sections 7.2 and 11.2).
    request.unknowns = request.message.unknown_required(turn_understood(m_config.dont_fragment), request.unknown);
    if (request.unknowns != 0U)
    {
        refuse(request, iana::kStunErrorUnknownAttribute);
        return;
    }
    const u16 method = request.message.method();
    // Section 21.4: no allocation or channel binding for a client behind Teredo or 6to4.
    if ((method == iana::kStunMethodAllocate || method == iana::kStunMethodChannelbind) &&
        in_any(request.client.address, cont::ConstSpan<Range>(kTunnels)))
    {
        refuse(request, iana::kStunErrorForbidden);
        return;
    }
    if (method == iana::kStunMethodAllocate)
    {
        allocate(request);
        return;
    }
    // Section 5: every other request needs the 5-tuple's allocation, made by the same user.
    const u32 index = find_live(request.listener, request.client, request.now_ns);
    if (index == kNoConnection)
    {
        refuse(request, iana::kStunErrorAllocationMismatch);
        return;
    }
    if (m_allocations[index].user != request.verdict.user)
    {
        refuse(request, iana::kStunErrorWrongCredentials);
        return;
    }
    if (method == iana::kStunMethodRefresh)
    {
        refresh(request, index);
    }
    else if (method == iana::kStunMethodCreatepermission)
    {
        create_permission(request, index);
    }
    else
    {
        channel_bind(request, index);
    }
}

u32 TurnServer::lifetime_of(const StunMessage& message) const noexcept
{
    // Section 7.2: the client's lifetime capped by the server's, and never below the default.
    StunAttribute attribute;
    u32 requested = 0U;
    if (!message.find(iana::kStunAttributeLifetime, attribute) || !turn_read_lifetime(attribute, requested))
    {
        return kTurnDefaultLifetimeS;
    }
    const u32 capped = (requested < m_config.max_lifetime_s) ? requested : m_config.max_lifetime_s;
    return (capped > kTurnDefaultLifetimeS) ? capped : kTurnDefaultLifetimeS;
}

void TurnServer::map_relay(u32 relay, u32 slot) noexcept
{
    u8 key[4] = {};
    u32_key(relay, key);
    static_cast<void>(m_relayed.insert(key, slot));
}

void TurnServer::unmap_relay(u32 relay) noexcept
{
    u8 key[4] = {};
    u32_key(relay, key);
    static_cast<void>(m_relayed.erase(key));
}

void TurnServer::allocate(Request& request) noexcept
{
    const StunMessage& message = request.message;
    // Section 7.2's checks, in their order.
    const u32 existing = find_live(request.listener, request.client, request.now_ns);
    if (existing != kNoConnection)
    {
        // A retransmission of the Allocate that made the allocation is answered again; any other is a mismatch.
        const Allocation& allocation = m_allocations[existing];
        if (allocation.transaction == message.id() && allocation.user == request.verdict.user)
        {
            answer_allocate(request, existing);
            return;
        }
        refuse(request, iana::kStunErrorAllocationMismatch);
        return;
    }
    StunAttribute attribute;
    u8 protocol = 0U;
    if (!message.find(iana::kStunAttributeRequestedTransport, attribute) || !turn_read_transport(attribute, protocol))
    {
        refuse(request, iana::kStunErrorBadRequest);
        return;
    }
    if (protocol != kTurnProtocolUdp)
    {
        refuse(request, iana::kStunErrorUnsupportedTransportProtocol);
        return;
    }
    StunAttribute token;
    StunAttribute even;
    StunAttribute requested;
    StunAttribute additional;
    const bool has_token = message.find(iana::kStunAttributeReservationToken, token);
    const bool has_even = message.find(iana::kStunAttributeEvenPort, even);
    const bool has_requested = message.find(iana::kStunAttributeRequestedAddressFamily, requested);
    const bool has_additional = message.find(iana::kStunAttributeAdditionalAddressFamily, additional);
    bool reserve = false;
    u8 requested_family = 0U;
    u8 additional_family = 0U;
    if ((has_even && !turn_read_even_port(even, reserve)) ||
        (has_requested && !turn_read_family(requested, requested_family)) ||
        (has_additional && !turn_read_family(additional, additional_family)) ||
        (has_token && token.value.size() != kTurnTokenBytes) ||
        (has_token && (has_even || has_requested || has_additional)) || (has_requested && has_additional))
    {
        refuse(request, iana::kStunErrorBadRequest);
        return;
    }
    Reservation* reservation = nullptr;
    if (has_token)
    {
        for (u32 index = 0U; index < m_config.reservations && reservation == nullptr; ++index)
        {
            Reservation& held = m_reservations[index];
            if (held.expiry_ns > request.now_ns &&
                crypto::constant_time_equal(cont::ConstSpan<u8>(held.token), token.value))
            {
                reservation = &held;
            }
        }
        if (reservation == nullptr)
        {
            refuse(request, iana::kStunErrorInsufficientCapacity);
            return;
        }
    }
    // The families to open: bit 0 IPv4, bit 1 IPv6.
    u32 families = 0U;
    if (has_requested)
    {
        if ((requested_family == kFamilyIpv4 && m_config.ipv4) || (requested_family == kFamilyIpv6 && m_config.ipv6))
        {
            families = (requested_family == kFamilyIpv4) ? 1U : 2U;
        }
        else
        {
            refuse(request, iana::kStunErrorAddressFamilyNotSupported);
            return;
        }
    }
    else if (!has_token)
    {
        if (!m_config.ipv4)
        {
            refuse(request, iana::kStunErrorAddressFamilyNotSupported);
            return;
        }
        families = 1U;
    }
    if ((has_even && reserve && has_additional) || (has_additional && additional_family != kFamilyIpv6))
    {
        refuse(request, iana::kStunErrorBadRequest);
        return;
    }
    // Section 5's quota per user, then the server's capacity.
    u8 user_key[4] = {};
    u32_key(request.verdict.user, user_key);
    const u32 user_slot = m_users.find(user_key);
    if (user_slot != kNoConnection && m_user_slots[user_slot].allocations >= m_config.user_allocations)
    {
        refuse(request, iana::kStunErrorAllocationQuotaReached);
        return;
    }
    if (m_live == m_config.allocations)
    {
        refuse(request, iana::kStunErrorInsufficientCapacity);
        return;
    }
    const u32 index = m_free_allocations[m_config.allocations - 1U - m_live];
    Allocation& allocation = m_allocations[index];
    allocation = Allocation{};
    if (reservation != nullptr)
    {
        allocation.relayed[family_index(reservation->relay.endpoint.address.family)].relay = reservation->relay;
        m_deadlines.unschedule(m_config.allocations + static_cast<u32>(reservation - m_reservations));
        *reservation = Reservation{};
    }
    else
    {
        if (has_additional)
        {
            families = (m_config.ipv6 ? 3U : 1U);
            if (!m_config.ipv6)
            {
                allocation.refused_family = kFamilyIpv6;
                allocation.refused_code = iana::kStunErrorAddressFamilyNotSupported;
            }
        }
        TurnPorts ports = TurnPorts::Any;
        if (has_even)
        {
            ports = reserve ? TurnPorts::EvenPair : TurnPorts::Even;
        }
        if (!open_relays(request, allocation, families, ports))
        {
            allocation = Allocation{};
            refuse(request, iana::kStunErrorInsufficientCapacity);
            return;
        }
    }
    // The allocation is made: its 5-tuple, user, relays and lifetime.
    u8 tuple[kTupleKeyBytes] = {};
    tuple_key(request.listener, request.client, tuple);
    u32 slot = user_slot;
    if (slot == kNoConnection)
    {
        slot = m_free_users[--m_free_user_count];
        m_user_slots[slot] = User{};
        m_user_slots[slot].user = request.verdict.user;
        static_cast<void>(m_users.insert(user_key, slot));
    }
    ++m_user_slots[slot].allocations;
    allocation.used = true;
    allocation.client = request.client;
    allocation.listener = request.listener;
    allocation.user = request.verdict.user;
    allocation.user_slot = slot;
    allocation.transaction = message.id();
    allocation.usage.client = request.client;
    allocation.usage.listener = request.listener;
    allocation.usage.started_ns = request.now_ns;
    const u64 expiry = request.now_ns + seconds_ns(lifetime_of(message));
    for (u32 family = 0U; family < kFamilies; ++family)
    {
        if (allocation.relayed[family].relay.id != kTurnNoRelay)
        {
            allocation.relayed[family].expiry_ns = expiry;
            map_relay(allocation.relayed[family].relay.id, (index * kFamilies) + family);
        }
    }
    static_cast<void>(m_tuples.insert(tuple, index));
    ++m_live;
    ++m_counters.allocated;
    schedule(index);
    answer_allocate(request, index);
}

bool TurnServer::open_relays(const Request& request, Allocation& allocation, u32 families, TurnPorts ports) noexcept
{
    u32 opened = 0U;
    for (u32 family = 0U; family < kFamilies; ++family)
    {
        if ((families & (1U << family)) == 0U)
        {
            continue;
        }
        TurnRelay relay;
        TurnRelay pair;
        const AddressFamily address_family = (family == 0U) ? AddressFamily::V4 : AddressFamily::V6;
        if (!m_relays.open(address_family, ports, relay, pair))
        {
            // A dual allocation may stand on one family, the other reported (section 7.2, check 9).
            allocation.refused_family = (family == 0U) ? kFamilyIpv4 : kFamilyIpv6;
            allocation.refused_code = iana::kStunErrorInsufficientCapacity;
            continue;
        }
        allocation.relayed[family].relay = relay;
        ++opened;
        if (ports == TurnPorts::EvenPair && !reserve(allocation, pair, request.now_ns))
        {
            m_relays.close(pair.id);
            m_relays.close(relay.id);
            return false;
        }
    }
    return opened != 0U; // with one of two families open, the refused one is reported
}

bool TurnServer::reserve(Allocation& allocation, const TurnRelay& pair, u64 now_ns) noexcept
{
    for (u32 index = 0U; index < m_config.reservations; ++index)
    {
        Reservation& held = m_reservations[index];
        if (held.expiry_ns == 0U)
        {
            if (crypto::random_bytes(held.token) != crypto::CryptoError::None)
            {
                return false;
            }
            held.relay = pair;
            held.expiry_ns = now_ns + seconds_ns(kTurnReservationS);
            std::memcpy(allocation.token, held.token, kTurnTokenBytes);
            allocation.token_sent = true;
            m_deadlines.schedule(m_config.allocations + index, held.expiry_ns);
            return true;
        }
    }
    return false;
}

void TurnServer::answer_allocate(const Request& request, u32 index) noexcept
{
    const Allocation& allocation = m_allocations[index];
    StunWriter writer = start(request, StunClass::Success);
    u64 expiry = 0U;
    for (const Relayed& relayed : allocation.relayed)
    {
        if (relayed.expiry_ns != 0U)
        {
            static_cast<void>(writer.add_address(iana::kStunAttributeXorRelayedAddress, relayed.relay.endpoint, true));
            expiry = (relayed.expiry_ns > expiry) ? relayed.expiry_ns : expiry;
        }
    }
    const u64 left = (expiry > request.now_ns) ? expiry - request.now_ns : 0U;
    static_cast<void>(turn_add_lifetime(writer, static_cast<u32>((left + kNanosPerSecond - 1U) / kNanosPerSecond)));
    if (allocation.token_sent)
    {
        static_cast<void>(writer.add(iana::kStunAttributeReservationToken, allocation.token));
    }
    if (allocation.refused_family != 0U)
    {
        static_cast<void>(turn_add_address_error(writer, allocation.refused_family, allocation.refused_code));
    }
    static_cast<void>(writer.add_address(iana::kStunAttributeXorMappedAddress, request.client, true));
    finish(writer, request);
    ++m_counters.answered;
}

void TurnServer::refresh(Request& request, u32 index) noexcept
{
    Allocation& allocation = m_allocations[index];
    StunAttribute attribute;
    u32 target = 3U; // the families refreshed: both unless REQUESTED-ADDRESS-FAMILY names one
    if (request.message.find(iana::kStunAttributeRequestedAddressFamily, attribute))
    {
        u8 family = 0U;
        if (!turn_read_family(attribute, family))
        {
            refuse(request, iana::kStunErrorBadRequest);
            return;
        }
        const u32 slot = (family == kFamilyIpv6) ? 1U : 0U;
        if ((family != kFamilyIpv4 && family != kFamilyIpv6) || allocation.relayed[slot].expiry_ns == 0U)
        {
            refuse(request, iana::kStunErrorPeerAddressFamilyMismatch);
            return;
        }
        target = 1U << slot;
    }
    // Section 8.2's desired lifetime: zero deletes; otherwise as an Allocate's.
    u32 desired = kTurnDefaultLifetimeS;
    if (request.message.find(iana::kStunAttributeLifetime, attribute))
    {
        u32 requested = 0U;
        if (!turn_read_lifetime(attribute, requested))
        {
            refuse(request, iana::kStunErrorBadRequest);
            return;
        }
        desired = (requested == 0U) ? 0U : lifetime_of(request.message);
    }
    StunWriter writer = start(request, StunClass::Success);
    static_cast<void>(turn_add_lifetime(writer, desired));
    for (u32 family = 0U; family < kFamilies; ++family)
    {
        if ((target & (1U << family)) == 0U || allocation.relayed[family].expiry_ns == 0U)
        {
            continue;
        }
        if (desired == 0U)
        {
            close_family(index, family);
        }
        else
        {
            allocation.relayed[family].expiry_ns = request.now_ns + seconds_ns(desired);
        }
    }
    if (allocation.relayed[0].expiry_ns == 0U && allocation.relayed[1].expiry_ns == 0U)
    {
        end(index, request.now_ns);
    }
    else
    {
        schedule(index);
    }
    finish(writer, request);
    ++m_counters.answered;
}

u16 TurnServer::judge_peer(const Allocation& allocation, const Endpoint& peer) const noexcept
{
    if (allocation.relayed[family_index(peer.address.family)].expiry_ns == 0U)
    {
        return iana::kStunErrorPeerAddressFamilyMismatch;
    }
    return turn_peer_allowed(m_config.peers, peer.address) ? u16{0U} : iana::kStunErrorForbidden;
}

void TurnServer::create_permission(Request& request, u32 index) noexcept
{
    const Allocation& allocation = m_allocations[index];
    const StunMessage& message = request.message;
    // Section 10.2: every XOR-PEER-ADDRESS valid, of a relayed family, allowed, and room for the new ones, before any
    // is installed. More addresses than both families' permissions can hold are refused for capacity at once.
    u32 peers = 0U;
    u32 fresh[kFamilies] = {};
    usize at = 0U;
    StunAttribute attribute;
    u16 error = 0U;
    while (error == 0U && message.next(at, attribute))
    {
        if (attribute.type != iana::kStunAttributeXorPeerAddress)
        {
            continue;
        }
        Endpoint peer;
        if (!stun_read_address(message, attribute, true, peer))
        {
            error = iana::kStunErrorBadRequest;
            break;
        }
        if (++peers > m_config.permissions * kFamilies)
        {
            error = iana::kStunErrorInsufficientCapacity;
            break;
        }
        error = judge_peer(allocation, peer);
        // A new address counts once, however often the request names it.
        const u32 family = family_index(peer.address.family);
        if (error == 0U && permission(index, family, peer.address, request.now_ns) == nullptr &&
            !named_before(message, attribute, peer.address))
        {
            ++fresh[family];
        }
    }
    if (error == 0U && peers == 0U)
    {
        error = iana::kStunErrorBadRequest;
    }
    for (u32 family = 0U; error == 0U && family < kFamilies; ++family)
    {
        if (free_permissions(index, family, request.now_ns) < fresh[family])
        {
            error = iana::kStunErrorInsufficientCapacity;
        }
    }
    if (error != 0U)
    {
        refuse(request, error);
        return;
    }
    at = 0U;
    while (message.next(at, attribute))
    {
        Endpoint peer;
        if (attribute.type == iana::kStunAttributeXorPeerAddress && stun_read_address(message, attribute, true, peer))
        {
            install(index, family_index(peer.address.family), peer.address, request.now_ns);
        }
    }
    schedule(index);
    StunWriter writer = start(request, StunClass::Success);
    finish(writer, request);
    ++m_counters.answered;
}

bool TurnServer::named_before(const StunMessage& message, const StunAttribute& current,
                              const IpAddress& address) const noexcept
{
    usize at = 0U;
    StunAttribute attribute;
    while (message.next(at, attribute) && attribute.value.data() != current.value.data())
    {
        Endpoint peer;
        if (attribute.type == iana::kStunAttributeXorPeerAddress && stun_read_address(message, attribute, true, peer) &&
            peer.address == address)
        {
            return true;
        }
    }
    return false;
}

u32 TurnServer::free_permissions(u32 index, u32 family, u64 now_ns) const noexcept
{
    const Permission* const first = m_permissions + ((usize{index} * kFamilies) + family) * m_config.permissions;
    u32 count = 0U;
    for (u32 entry = 0U; entry < m_config.permissions; ++entry)
    {
        count += (first[entry].expiry_ns <= now_ns) ? 1U : 0U;
    }
    return count;
}

void TurnServer::install(u32 index, u32 family, const IpAddress& address, u64 now_ns) noexcept
{
    // Section 9: a permission is created or refreshed for Permission Lifetime.
    Permission* entry = permission(index, family, address, now_ns);
    if (entry == nullptr)
    {
        Permission* const first = m_permissions + ((usize{index} * kFamilies) + family) * m_config.permissions;
        for (u32 at = 0U; at < m_config.permissions && entry == nullptr; ++at)
        {
            entry = (first[at].expiry_ns <= now_ns) ? first + at : nullptr;
        }
    }
    if (entry == nullptr)
    {
        return; // the request counted a free permission for every address before it installs any
    }
    entry->address = address;
    entry->expiry_ns = now_ns + seconds_ns(kTurnPermissionLifetimeS);
}

TurnServer::Channel* TurnServer::channel_by_number(u32 index, u16 number, u64 now_ns) noexcept
{
    Channel* const first = m_channels + (usize{index} * m_config.channels);
    for (u32 entry = 0U; entry < m_config.channels; ++entry)
    {
        if (first[entry].expiry_ns > now_ns && first[entry].number == number)
        {
            return first + entry;
        }
    }
    return nullptr;
}

TurnServer::Channel* TurnServer::channel_by_peer(u32 index, const Endpoint& peer, u64 now_ns) noexcept
{
    Channel* const first = m_channels + (usize{index} * m_config.channels);
    for (u32 entry = 0U; entry < m_config.channels; ++entry)
    {
        if (first[entry].expiry_ns > now_ns && first[entry].peer == peer)
        {
            return first + entry;
        }
    }
    return nullptr;
}

void TurnServer::channel_bind(Request& request, u32 index) noexcept
{
    const Allocation& allocation = m_allocations[index];
    const StunMessage& message = request.message;
    const u64 now_ns = request.now_ns;
    // Section 12.2: both attributes, a number in range, bound to no other peer, the peer bound to no other number.
    StunAttribute number_attribute;
    StunAttribute peer_attribute;
    u16 number = 0U;
    Endpoint peer;
    if (!message.find(iana::kStunAttributeChannelNumber, number_attribute) ||
        !message.find(iana::kStunAttributeXorPeerAddress, peer_attribute) ||
        !turn_read_channel_number(number_attribute, number) ||
        !stun_read_address(message, peer_attribute, true, peer) || number < kTurnChannelFirst ||
        number > kTurnChannelLast)
    {
        refuse(request, iana::kStunErrorBadRequest);
        return;
    }
    Channel* const by_number = channel_by_number(index, number, now_ns);
    Channel* const by_peer = channel_by_peer(index, peer, now_ns);
    if ((by_number != nullptr && !(by_number->peer == peer)) || (by_peer != nullptr && by_peer->number != number))
    {
        refuse(request, iana::kStunErrorBadRequest);
        return;
    }
    u16 error = judge_peer(allocation, peer);
    if (error == 0U && peer.port == 0U)
    {
        error = iana::kStunErrorForbidden; // no datagram can be relayed to port 0
    }
    const u32 family = family_index(peer.address.family);
    Channel* entry = by_number;
    if (error == 0U && entry == nullptr)
    {
        Channel* const first = m_channels + (usize{index} * m_config.channels);
        for (u32 at = 0U; at < m_config.channels && entry == nullptr; ++at)
        {
            entry = (first[at].expiry_ns <= now_ns) ? first + at : nullptr;
        }
    }
    if (error == 0U && (entry == nullptr || (permission(index, family, peer.address, now_ns) == nullptr &&
                                             free_permissions(index, family, now_ns) == 0U)))
    {
        error = iana::kStunErrorInsufficientCapacity;
    }
    if (error != 0U)
    {
        refuse(request, error);
        return;
    }
    entry->peer = peer;
    entry->number = number;
    entry->expiry_ns = now_ns + seconds_ns(kTurnChannelLifetimeS);
    install(index, family, peer.address, now_ns);
    schedule(index);
    StunWriter writer = start(request, StunClass::Success);
    finish(writer, request);
    ++m_counters.answered;
}

void TurnServer::on_send(u16 listener, const Endpoint& client, const StunMessage& message, Ecn ecn, u64 now_ns) noexcept
{
    const u32 index = find(listener, client);
    if (index == kNoConnection)
    {
        ++m_counters.no_allocation;
        return;
    }
    // Section 11.2: known attributes only, XOR-PEER-ADDRESS and DATA, a relayed family, an allowed peer and port, and
    // a live permission; a Send indication never refreshes one.
    StunAttribute peer_attribute;
    StunAttribute data;
    StunAttribute dont_fragment;
    Endpoint peer;
    if (message.unknown_required(turn_understood(m_config.dont_fragment), {}) != 0U ||
        !message.find(iana::kStunAttributeXorPeerAddress, peer_attribute) ||
        !message.find(iana::kStunAttributeData, data) || !stun_read_address(message, peer_attribute, true, peer))
    {
        ++m_counters.malformed;
        return;
    }
    Allocation& allocation = m_allocations[index];
    const u32 family = family_index(peer.address.family);
    if (peer.port == 0U || !turn_peer_allowed(m_config.peers, peer.address))
    {
        ++m_counters.refused_peer;
        return;
    }
    if (allocation.relayed[family].expiry_ns <= now_ns || permission(index, family, peer.address, now_ns) == nullptr)
    {
        ++m_counters.no_permission;
        return;
    }
    if (!admit_rate(allocation, data.value.size(), now_ns))
    {
        return;
    }
    // DONT-FRAGMENT sets DF in IPv4-to-IPv4 relaying alone (section 14): a translation between the families, or IPv6
    // to IPv6, ignores it and follows the host's default (section 13).
    const bool df = client.address.family == AddressFamily::V4 && peer.address.family == AddressFamily::V4 &&
                    message.find(iana::kStunAttributeDontFragment, dont_fragment);
    m_output.to_peer(allocation.relayed[family].relay.id, peer, data.value, ecn, df);
    allocation.usage.to_peer_bytes += data.value.size();
    ++allocation.usage.to_peer_datagrams;
    ++m_counters.to_peer;
}

void TurnServer::on_channel_data(u16 listener, const Endpoint& client, cont::ConstSpan<u8> datagram, Ecn ecn,
                                 u64 now_ns) noexcept
{
    TurnChannelData message;
    if (!turn_read_channel_data(datagram, message))
    {
        ++m_counters.malformed;
        return;
    }
    const u32 index = find(listener, client);
    if (index == kNoConnection)
    {
        ++m_counters.no_allocation;
        return;
    }
    // Section 12.6: a bound channel; its peer's permission still lives (decision S85.3), and neither is refreshed.
    const Channel* const channel = channel_by_number(index, message.channel, now_ns);
    if (channel == nullptr)
    {
        ++m_counters.no_channel;
        return;
    }
    Allocation& allocation = m_allocations[index];
    const u32 family = family_index(channel->peer.address.family);
    if (allocation.relayed[family].expiry_ns <= now_ns ||
        permission(index, family, channel->peer.address, now_ns) == nullptr)
    {
        ++m_counters.no_permission;
        return;
    }
    if (!admit_rate(allocation, message.data.size(), now_ns))
    {
        return;
    }
    m_output.to_peer(allocation.relayed[family].relay.id, channel->peer, message.data, ecn, false);
    allocation.usage.to_peer_bytes += message.data.size();
    ++allocation.usage.to_peer_datagrams;
    ++m_counters.to_peer;
}

bool TurnServer::relayed_of(u32 relay, u64 now_ns, u32& index, u32& family) const noexcept
{
    u8 key[4] = {};
    u32_key(relay, key);
    const u32 slot = m_relayed.find(key);
    if (slot == kNoConnection)
    {
        return false;
    }
    index = slot / kFamilies;
    family = slot % kFamilies;
    return m_allocations[index].relayed[family].expiry_ns > now_ns;
}

void TurnServer::on_peer(u32 relay, const Endpoint& peer, cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns) noexcept
{
    if (!m_ready)
    {
        return;
    }
    m_now_ns = now_ns;
    u32 index = 0U;
    u32 family = 0U;
    if (!relayed_of(relay, now_ns, index, family))
    {
        ++m_counters.no_allocation;
        return;
    }
    // Sections 9 and 11.3: the source address's permission, ports not compared.
    if (permission(index, family, peer.address, now_ns) == nullptr)
    {
        ++m_counters.no_permission;
        return;
    }
    Allocation& allocation = m_allocations[index];
    if (!admit_rate(allocation, datagram.size(), now_ns))
    {
        return;
    }
    // Section 12.7: ChannelData on the channel bound to the peer, else a Data indication.
    const Channel* const channel = channel_by_peer(index, peer, now_ns);
    if (channel != nullptr)
    {
        const usize size = turn_write_channel_data(channel->number, datagram, cont::Span<u8>(m_scratch, kStunMaxBytes));
        if (size == 0U)
        {
            ++m_counters.too_large;
            return;
        }
        send_to_client(allocation, cont::ConstSpan<u8>(m_scratch, size), datagram.size(), ecn);
        return;
    }
    StunId id;
    if (!stun_new_id(id))
    {
        return;
    }
    StunWriter writer(cont::Span<u8>(m_scratch, kStunMaxBytes), iana::kStunMethodData, StunClass::Indication, id);
    static_cast<void>(writer.add_address(iana::kStunAttributeXorPeerAddress, peer, true));
    static_cast<void>(writer.add(iana::kStunAttributeData, datagram));
    if (m_config.fingerprint)
    {
        static_cast<void>(writer.add_fingerprint());
    }
    if (!writer.ok())
    {
        ++m_counters.too_large;
        return;
    }
    send_to_client(allocation, writer.bytes(), datagram.size(), ecn);
}

void TurnServer::on_closed(u16 listener, const Endpoint& client, u64 now_ns) noexcept
{
    if (!m_ready)
    {
        return;
    }
    m_now_ns = now_ns;
    const u32 index = find_live(listener, client, now_ns); // one past its lifetime ends as expired, not closed
    if (index != kNoConnection)
    {
        end(index, now_ns);
        ++m_counters.closed;
    }
}

void TurnServer::on_icmp(u32 relay, const Endpoint& peer, const TurnIcmp& icmp, u64 now_ns) noexcept
{
    if (!m_ready)
    {
        return;
    }
    m_now_ns = now_ns;
    u32 index = 0U;
    u32 family = 0U;
    if (!relayed_of(relay, now_ns, index, family) || family != family_index(peer.address.family))
    {
        ++m_counters.no_allocation;
        return;
    }
    // Section 11.5: ICMPv4 types 3 and 11, ICMPv6 types 1 to 3, and the quoted destination's permission.
    const bool v4 = family == 0U;
    const bool relayed = v4 ? (icmp.type == 3U || icmp.type == 11U) : (icmp.type >= 1U && icmp.type <= 3U);
    if (!relayed)
    {
        ++m_counters.malformed;
        return;
    }
    if (permission(index, family, peer.address, now_ns) == nullptr)
    {
        ++m_counters.no_permission;
        return;
    }
    // Section 18.13: the error data is the next hop's MTU for Packet Too Big and fragmentation needed, else zero.
    TurnIcmp sent = icmp;
    const bool mtu = v4 ? (icmp.type == 3U && icmp.code == 4U) : icmp.type == 2U;
    sent.data = mtu ? icmp.data : 0U;
    StunId id;
    if (!stun_new_id(id))
    {
        return;
    }
    StunWriter writer(cont::Span<u8>(m_scratch, kStunMaxBytes), iana::kStunMethodData, StunClass::Indication, id);
    static_cast<void>(writer.add_address(iana::kStunAttributeXorPeerAddress, peer, true));
    static_cast<void>(turn_add_icmp(writer, sent));
    if (m_config.fingerprint)
    {
        static_cast<void>(writer.add_fingerprint());
    }
    Allocation& allocation = m_allocations[index];
    if (writer.ok())
    {
        m_output.to_client(allocation.listener, allocation.client, writer.bytes(), Ecn::NotEct);
        ++m_counters.icmp;
    }
}

void TurnServer::close_family(u32 index, u32 family) noexcept
{
    // Section 8.1: one family's deletion takes its permissions and channels, and leaves the other family's.
    Relayed& relayed = m_allocations[index].relayed[family];
    if (relayed.relay.id != kTurnNoRelay)
    {
        unmap_relay(relayed.relay.id);
        m_relays.close(relayed.relay.id);
    }
    relayed = Relayed{};
    Permission* const permissions = m_permissions + ((usize{index} * kFamilies) + family) * m_config.permissions;
    for (u32 entry = 0U; entry < m_config.permissions; ++entry)
    {
        permissions[entry] = Permission{};
    }
    Channel* const channels = m_channels + (usize{index} * m_config.channels);
    for (u32 entry = 0U; entry < m_config.channels; ++entry)
    {
        if (channels[entry].expiry_ns != 0U && family_index(channels[entry].peer.address.family) == family)
        {
            channels[entry] = Channel{};
        }
    }
}

void TurnServer::end(u32 index, u64 now_ns) noexcept
{
    Allocation& allocation = m_allocations[index];
    for (u32 family = 0U; family < kFamilies; ++family)
    {
        close_family(index, family);
    }
    u8 tuple[kTupleKeyBytes] = {};
    tuple_key(allocation.listener, allocation.client, tuple);
    static_cast<void>(m_tuples.erase(tuple));
    User& user = m_user_slots[allocation.user_slot];
    if (--user.allocations == 0U)
    {
        u8 key[4] = {};
        u32_key(user.user, key);
        static_cast<void>(m_users.erase(key));
        m_free_users[m_free_user_count++] = allocation.user_slot;
    }
    m_deadlines.unschedule(index);
    allocation.usage.ended_ns = now_ns;
    const u32 owner = allocation.user;
    const TurnUsage usage = allocation.usage;
    allocation = Allocation{};
    --m_live;
    m_free_allocations[m_config.allocations - 1U - m_live] = index;
    ++m_counters.ended;
    m_output.on_ended(owner, usage);
}

void TurnServer::schedule(u32 index) noexcept
{
    // The allocation's next event: a relayed address, a permission or a channel expiring.
    u64 due = kNeverNs;
    const auto earlier = [&due](u64 expiry_ns)
    {
        if (expiry_ns != 0U && expiry_ns < due)
        {
            due = expiry_ns;
        }
    };
    const Allocation& allocation = m_allocations[index];
    for (u32 family = 0U; family < kFamilies; ++family)
    {
        earlier(allocation.relayed[family].expiry_ns);
    }
    const Permission* const permissions = m_permissions + (usize{index} * kFamilies * m_config.permissions);
    for (u32 entry = 0U; entry < kFamilies * m_config.permissions; ++entry)
    {
        earlier(permissions[entry].expiry_ns);
    }
    const Channel* const channels = m_channels + (usize{index} * m_config.channels);
    for (u32 entry = 0U; entry < m_config.channels; ++entry)
    {
        earlier(channels[entry].expiry_ns);
    }
    m_deadlines.schedule(index, due);
}

void TurnServer::expire(u32 index, u64 now_ns) noexcept
{
    Allocation& allocation = m_allocations[index];
    for (u32 family = 0U; family < kFamilies; ++family)
    {
        if (allocation.relayed[family].expiry_ns != 0U && allocation.relayed[family].expiry_ns <= now_ns)
        {
            close_family(index, family);
        }
    }
    if (allocation.relayed[0].expiry_ns == 0U && allocation.relayed[1].expiry_ns == 0U)
    {
        end(index, now_ns);
        return;
    }
    Permission* const permissions = m_permissions + (usize{index} * kFamilies * m_config.permissions);
    for (u32 entry = 0U; entry < kFamilies * m_config.permissions; ++entry)
    {
        if (permissions[entry].expiry_ns <= now_ns)
        {
            permissions[entry] = Permission{};
        }
    }
    Channel* const channels = m_channels + (usize{index} * m_config.channels);
    for (u32 entry = 0U; entry < m_config.channels; ++entry)
    {
        if (channels[entry].expiry_ns <= now_ns)
        {
            channels[entry] = Channel{};
        }
    }
    schedule(index);
}

u64 TurnServer::on_timers(u64 now_ns) noexcept
{
    if (!m_ready)
    {
        return kNeverNs;
    }
    m_now_ns = now_ns;
    const u32 count =
        m_deadlines.take_due(now_ns, cont::Span<u32>(m_due, m_config.allocations + m_config.reservations));
    for (u32 at = 0U; at < count; ++at)
    {
        const u32 index = m_due[at];
        if (index < m_config.allocations)
        {
            if (m_allocations[index].used)
            {
                expire(index, now_ns);
            }
            continue;
        }
        Reservation& held = m_reservations[index - m_config.allocations];
        if (held.expiry_ns != 0U)
        {
            m_relays.close(held.relay.id);
            held = Reservation{};
        }
    }
    return m_deadlines.next_due();
}

} // namespace crd::net
