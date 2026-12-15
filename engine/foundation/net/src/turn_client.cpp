// crd-net -- TURN's client (NET-REACH; docs/design/network-foundation.md#turn-client; RFC 8656).

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/turn.hpp>

#include <cstring>

namespace crd::net
{
namespace
{
constexpr u32 kNone = ~0U;
constexpr u8 kFamilyIpv4 = 0x01U;
constexpr u8 kFamilyIpv6 = 0x02U;
constexpr u64 kPermissionNs = u64{kTurnPermissionLifetimeS} * kNanosPerSecond;
constexpr u64 kChannelNs = u64{kTurnChannelLifetimeS} * kNanosPerSecond;
constexpr u32 kMaxPermissions = 1024U;
constexpr u32 kMaxTransactions = 64U;

[[nodiscard]] u32 family_index(AddressFamily family) noexcept
{
    return (family == AddressFamily::V4) ? 0U : 1U;
}

[[nodiscard]] u8 family_bit(u32 index) noexcept
{
    return static_cast<u8>(1U << index);
}

// The families a configuration handles (section 7.3), as bits.
[[nodiscard]] u8 handled(const TurnClientConfig& config) noexcept
{
    return static_cast<u8>((config.ipv4 ? 1U : 0U) | (config.ipv6 ? 2U : 0U));
}

// The families an Allocate asks for, as bits; 0 for a reservation token, whose port's family the client never learnt.
[[nodiscard]] u8 asked(const TurnClientConfig& config) noexcept
{
    if (!config.token.empty())
    {
        return 0U;
    }
    switch (config.families)
    {
        case TurnFamilies::V6:
            return 2U;
        case TurnFamilies::Dual:
            return 3U;
        case TurnFamilies::Default:
        case TurnFamilies::V4:
            break;
    }
    return 1U;
}

// Section 7.1's combinations: no family attribute beside a reservation token, no EVEN-PORT with one, and no
// ADDITIONAL-ADDRESS-FAMILY beside EVEN-PORT's R.
[[nodiscard]] bool valid(const TurnClientConfig& config) noexcept
{
    const u8 asks = asked(config);
    const bool token = config.token.size() == kTurnTokenBytes && config.families == TurnFamilies::Default &&
                       config.ports == TurnPorts::Any;
    return config.stun.mechanism == StunMechanism::LongTerm && config.server.port != 0U &&
           !config.server.address.is_unspecified() && handled(config) != 0U && (asks & ~handled(config)) == 0U &&
           (config.token.empty() || token) &&
           !(config.families == TurnFamilies::Dual && config.ports == TurnPorts::EvenPair) &&
           config.permissions != 0U && config.permissions <= kMaxPermissions && config.channels != 0U &&
           config.channels <= u32{kTurnChannelLast - kTurnChannelFirst + 1U} && config.transactions != 0U &&
           config.transactions <= kMaxTransactions &&
           (config.keepalive_ns == 0U || config.keepalive_ns >= kTurnMinKeepaliveNs);
}

// TURN's own STUN rules: its attributes understood, SHA-256 whenever offered beside MD5 (section 6).
[[nodiscard]] StunClientConfig turn_stun(const StunClientConfig& stun) noexcept
{
    StunClientConfig config = stun;
    config.understood = turn_understood(true);
    config.sha256_first = true;
    return config;
}

[[nodiscard]] TurnClientConfig with_turn_stun(const TurnClientConfig& config) noexcept
{
    TurnClientConfig out = config;
    out.stun = turn_stun(config.stun);
    return out;
}

// When a grant of `lifetime_ns` from `first_ns` is refreshed: a minute before it ends (section 8), or halfway
// through a shorter one.
[[nodiscard]] u64 refresh_at(u64 first_ns, u64 lifetime_ns) noexcept
{
    const u64 lead = (lifetime_ns / 2U < TurnClient::kRefreshLeadNs) ? lifetime_ns / 2U : TurnClient::kRefreshLeadNs;
    return first_ns + lifetime_ns - lead;
}

// The longest lifetime the server could grant this client's Allocate or Refresh (sections 7.2 and 8.2: the one asked
// for, never below the default).
[[nodiscard]] u64 longest_lifetime_ns(const TurnClientConfig& config) noexcept
{
    const u32 lifetime_s = (config.lifetime_s > kTurnDefaultLifetimeS) ? config.lifetime_s : kTurnDefaultLifetimeS;
    return u64{lifetime_s} * kNanosPerSecond;
}

void earliest(u64& next, u64 at) noexcept
{
    next = (at < next) ? at : next;
}

// A transaction that ended without an answer.
[[nodiscard]] bool unanswered(const TurnError& error) noexcept
{
    return error.code == 0U && error.failure == StunFailure::None;
}

// Whether a failed Allocate leaves unknown if one of its sends made the allocation (S91 decision 4). One that carried
// credentials may have, and only a success or a refusal the server sealed says: an unanswered request, a 401 (which
// any altered copy draws) or a 438 to a request sent more than once (an earlier send may have come before the nonce
// went stale) says nothing of the other sends. A request without credentials makes none.
[[nodiscard]] bool allocation_unknown(StunIntegrity sealed, u32 sends, const TurnError& error) noexcept
{
    return sealed != StunIntegrity::None && (unanswered(error) || error.code == iana::kStunErrorUnauthenticated ||
                                             (error.code == iana::kStunErrorStaleNonce && sends > 1U));
}

// UNKNOWN-ATTRIBUTES lists DONT-FRAGMENT (section 7.4's 420).
[[nodiscard]] bool lists_dont_fragment(const StunMessage& message) noexcept
{
    StunAttribute attribute;
    u16 types[kStunListedUnknown] = {};
    usize count = 0U;
    if (!message.find(iana::kStunAttributeUnknownAttributes, attribute) ||
        !stun_read_types(attribute, cont::Span<u16>(types, kStunListedUnknown), count))
    {
        return false;
    }
    const usize listed = (count < kStunListedUnknown) ? count : kStunListedUnknown;
    for (usize index = 0U; index < listed; ++index)
    {
        if (types[index] == iana::kStunAttributeDontFragment)
        {
            return true;
        }
    }
    return false;
}
} // namespace

TurnClient::TurnClient(memory::IAllocator& allocator, const TurnClientConfig& config, TurnClientOutput& output) noexcept
    : m_allocator(allocator), m_config(with_turn_stun(config)), m_output(output), m_stun(m_config.stun)
{
    if (!valid(config))
    {
        return;
    }
    m_slots = memory::try_construct_array<Pending>(m_allocator, config.transactions);
    m_requests = memory::try_construct_array<u8>(m_allocator, usize{config.transactions} * kTurnRequestBytes);
    m_permissions = memory::try_construct_array<Permission>(m_allocator, config.permissions);
    m_channels = memory::try_construct_array<Channel>(m_allocator, config.channels);
    m_scratch = memory::try_construct_array<u8>(m_allocator, kStunMaxBytes);
    m_ready = m_slots != nullptr && m_requests != nullptr && m_permissions != nullptr && m_channels != nullptr &&
              m_scratch != nullptr;
}

TurnClient::~TurnClient()
{
    memory::destroy_array(m_allocator, m_slots, m_config.transactions);
    memory::destroy_array(m_allocator, m_requests, usize{m_config.transactions} * kTurnRequestBytes);
    memory::destroy_array(m_allocator, m_permissions, m_config.permissions);
    memory::destroy_array(m_allocator, m_channels, m_config.channels);
    memory::destroy_array(m_allocator, m_scratch, kStunMaxBytes);
}

bool TurnClient::reset(const TurnClientConfig& config) noexcept
{
    if (!m_ready || m_state != TurnClientState::Idle || !valid(config) || !(config.server == m_config.server) ||
        config.stream != m_config.stream || config.transactions != m_config.transactions ||
        config.permissions != m_config.permissions || config.channels != m_config.channels)
    {
        return false;
    }
    // A 5-tuple kept because an Allocate under these credentials may have made an allocation there that no delete
    // reached (delete_unknown) guards nothing under new ones, the application's answer to their refusal: what the
    // old ones may have made meets their Allocate as 437. One kept for an allocation the client held stays.
    const auto same = [](cont::ConstSpan<u8> a, cont::ConstSpan<u8> b)
    {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
    };
    if (!same(config.stun.username, m_config.stun.username) || !same(config.stun.password, m_config.stun.password))
    {
        for (Kept& kept : m_kept)
        {
            kept.until_ns = kept.unknown ? 0U : kept.until_ns;
        }
    }
    m_config = with_turn_stun(config);
    m_stun.reset(m_config.stun);
    m_blocked = false;
    m_error = TurnError{};
    m_end = TurnEnd::None;
    return true;
}

// ---- Requests ----

u64 TurnClient::hold_ns() const noexcept
{
    u64 hold = m_hold_ns;
    const u8 asks = asked(m_config);
    for (u32 family = 0U; family < 2U; ++family)
    {
        if ((asks & family_bit(family)) != 0U && m_family_hold_ns[family] > hold)
        {
            hold = m_family_hold_ns[family];
        }
    }
    return hold;
}

TurnStart TurnClient::refusal(u32 socket, u64 now_ns) const noexcept
{
    if (m_state != TurnClientState::Idle)
    {
        return TurnStart::Busy;
    }
    if (m_blocked)
    {
        return TurnStart::Blocked;
    }
    if ((asked(m_config) & m_never) != 0U)
    {
        return TurnStart::Family;
    }
    if (now_ns < hold_ns())
    {
        return TurnStart::Waiting;
    }
    for (const Kept& kept : m_kept)
    {
        if (kept.socket == socket && now_ns < kept.until_ns)
        {
            return TurnStart::SameTuple;
        }
    }
    return TurnStart::Started;
}

u32 TurnClient::free_slot() const noexcept
{
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        if (m_slots[slot].kind == Kind::None)
        {
            return slot;
        }
    }
    return kNone;
}

cont::Span<u8> TurnClient::request_bytes(u32 slot) const noexcept
{
    return cont::Span<u8>(m_requests + usize{slot} * kTurnRequestBytes, kTurnRequestBytes);
}

bool TurnClient::write(u32 slot, const StunId& id, u16& method) noexcept
{
    Pending& pending = m_slots[slot];
    method = iana::kStunMethodAllocate;
    switch (pending.kind)
    {
        case Kind::Refresh:
            method = iana::kStunMethodRefresh;
            break;
        case Kind::Permission:
            method = iana::kStunMethodCreatepermission;
            break;
        case Kind::Channel:
            method = iana::kStunMethodChannelbind;
            break;
        case Kind::Allocate:
        case Kind::None:
            break;
    }
    StunWriter writer(request_bytes(slot), method, StunClass::Request, id);
    switch (pending.kind)
    {
        case Kind::Allocate:
            static_cast<void>(turn_add_transport(writer, kTurnProtocolUdp));
            if (m_config.families == TurnFamilies::V4 || m_config.families == TurnFamilies::V6)
            {
                const u8 family = (m_config.families == TurnFamilies::V4) ? kFamilyIpv4 : kFamilyIpv6;
                static_cast<void>(turn_add_family(writer, iana::kStunAttributeRequestedAddressFamily, family));
            }
            else if (m_config.families == TurnFamilies::Dual)
            {
                static_cast<void>(turn_add_family(writer, iana::kStunAttributeAdditionalAddressFamily, kFamilyIpv6));
            }
            if (m_config.lifetime_s != 0U)
            {
                static_cast<void>(turn_add_lifetime(writer, m_config.lifetime_s));
            }
            if (pending.dont_fragment)
            {
                static_cast<void>(writer.add(iana::kStunAttributeDontFragment, {}));
            }
            if (m_config.ports != TurnPorts::Any)
            {
                static_cast<void>(turn_add_even_port(writer, m_config.ports == TurnPorts::EvenPair));
            }
            if (!m_config.token.empty())
            {
                static_cast<void>(writer.add(iana::kStunAttributeReservationToken, m_config.token));
            }
            break;
        case Kind::Refresh:
            if (pending.family != 0U)
            {
                static_cast<void>(turn_add_family(writer, iana::kStunAttributeRequestedAddressFamily, pending.family));
            }
            if (pending.deletes || m_config.lifetime_s != 0U)
            {
                static_cast<void>(turn_add_lifetime(writer, pending.deletes ? 0U : m_config.lifetime_s));
            }
            break;
        case Kind::Permission:
            // Section 10.1: the port is ignored.
            static_cast<void>(writer.add_address(iana::kStunAttributeXorPeerAddress,
                                                 Endpoint{m_permissions[pending.target].address, 0U}, true));
            break;
        case Kind::Channel:
            static_cast<void>(turn_add_channel_number(writer, static_cast<u16>(kTurnChannelFirst + pending.target)));
            static_cast<void>(
                writer.add_address(iana::kStunAttributeXorPeerAddress, m_channels[pending.target].peer, true));
            break;
        case Kind::None:
            break;
    }
    if (!m_stun.seal(writer, pending.attempt))
    {
        return false;
    }
    pending.size = writer.bytes().size();
    return true;
}

void TurnClient::to_server(cont::ConstSpan<u8> bytes, Ecn ecn, u64 now_ns) noexcept
{
    m_sent_ns = now_ns;
    m_output.to_server(m_socket, m_config.server, bytes, m_config.stream ? Ecn::NotEct : ecn); // TCP carries none
}

// Section 9's note: a Binding indication holds the NAT's binding toward the server; the server answers nothing.
void TurnClient::keepalive(u64 now_ns) noexcept
{
    StunId id;
    if (!stun_new_id(id))
    {
        m_sent_ns = now_ns; // no entropy now: the next keepalive is a period away, never a spin
        return;
    }
    StunWriter writer(cont::Span<u8>(m_scratch, kStunMaxBytes), iana::kStunMethodBinding, StunClass::Indication, id);
    if (m_config.stun.fingerprint)
    {
        static_cast<void>(writer.add_fingerprint());
    }
    to_server(writer.bytes(), Ecn::NotEct, now_ns);
    ++m_counters.keepalives;
}

void TurnClient::transmit(u32 slot, u64 now_ns) noexcept
{
    to_server(cont::ConstSpan<u8>(request_bytes(slot).data(), m_slots[slot].size), Ecn::NotEct, now_ns);
    ++m_counters.requests;
}

bool TurnClient::start(u32 slot, u64 now_ns) noexcept
{
    StunId id;
    u16 method = 0U;
    if (!stun_new_id(id) || !write(slot, id, method))
    {
        return false;
    }
    Pending& pending = m_slots[slot];
    pending.first_ns = (pending.first_ns == 0U) ? now_ns : pending.first_ns;
    pending.transaction.start(id, method, m_config.stream, m_rto.rto_ns(m_config.timers, now_ns), m_config.timers,
                              now_ns);
    transmit(slot, now_ns);
    return true;
}

bool TurnClient::launch(u32 slot, TurnPace pace, u64 now_ns) noexcept
{
    Pending& pending = m_slots[slot];
    if (!m_output.pace(pace, now_ns))
    {
        m_counters.paced += pending.held ? 0U : 1U;
        pending.held = true;
        pending.pace = pace;
        return true;
    }
    pending.held = false;
    return start(slot, now_ns);
}

u32 TurnClient::open(const Pending& request, TurnPace pace, u64 now_ns) noexcept
{
    const u32 slot = free_slot();
    if (slot == kNone)
    {
        return kNone;
    }
    m_slots[slot] = request;
    if (!launch(slot, pace, now_ns))
    {
        m_slots[slot] = Pending{};
        return kNone;
    }
    if (request.kind == Kind::Permission)
    {
        m_permissions[request.target].pending = slot;
    }
    else if (request.kind == Kind::Channel)
    {
        m_channels[request.target].pending = slot;
    }
    return slot;
}

void TurnClient::abandon(u32 slot) noexcept
{
    const Pending& pending = m_slots[slot];
    if (pending.kind == Kind::Permission)
    {
        m_permissions[pending.target].pending = kNone;
    }
    else if (pending.kind == Kind::Channel)
    {
        m_channels[pending.target].pending = kNone;
    }
    m_slots[slot] = Pending{};
}

TurnStart TurnClient::allocate(u32 socket, u64 now_ns) noexcept
{
    if (!m_ready)
    {
        return TurnStart::Failed;
    }
    const TurnStart refused = refusal(socket, now_ns);
    if (refused != TurnStart::Started)
    {
        return refused;
    }
    m_socket = socket;
    m_error = TurnError{};
    m_end = TurnEnd::None;
    m_state = TurnClientState::Allocating; // before the request leaves: an Allocate is only ever sent allocating
    m_unknown = false;
    m_again = false;
    m_cleared = false;
    m_clearing = false;
    Pending request;
    request.kind = Kind::Allocate;
    request.dont_fragment = m_config.dont_fragment;
    if (open(request, TurnPace::New, now_ns) == kNone)
    {
        m_state = TurnClientState::Idle;
        return TurnStart::Failed;
    }
    return TurnStart::Started;
}

void TurnClient::remove(TurnEnd end, u64 now_ns) noexcept
{
    // An Allocate waiting for its pace was refused the last time it went (a challenge, or a 420): the server holds no
    // allocation, so none is deleted. One on the wire is kept: a delete sent beside it may reach the server first and
    // leave the allocation the Allocate then makes on the 5-tuple, which no one deletes and which blocks it until it
    // expires (section 7.2's one allocation per 5-tuple). Its success is deleted when it comes, and so is what an end
    // that leaves the allocation unknown may hide (allocation_unknown); any other refusal made none.
    bool refused = false;
    bool unanswered = false;
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        const bool allocate = m_slots[slot].kind == Kind::Allocate;
        refused = refused || (allocate && m_slots[slot].held);
        unanswered = unanswered || (allocate && !m_slots[slot].held);
        if (!allocate || m_slots[slot].held)
        {
            abandon(slot);
        }
    }
    if (refused)
    {
        ended(end);
        return;
    }
    m_end = end;
    m_resuming = false;
    m_again = false;
    m_state = TurnClientState::Deleting;
    if (!unanswered)
    {
        send_delete(now_ns);
    }
    m_output.on_state(m_state); // nothing more reaches a peer from here, by a sender's channel either
}

void TurnClient::send_delete(u64 now_ns) noexcept
{
    // A delete answered or met by 437 ends it (section 8.3); one that cannot even be sent ends it now, the server's
    // copy expiring on its own.
    Pending request;
    request.kind = Kind::Refresh;
    request.deletes = true;
    if (open(request, TurnPace::New, now_ns) == kNone)
    {
        keep_tuple(now_ns);
        ended(m_end);
    }
}

void TurnClient::delete_unknown(bool again, u64 now_ns) noexcept
{
    // The longest lifetime the server could have granted, counted from now, after every send: kept that long from an
    // Allocate should the delete fail.
    m_expiry_ns = now_ns + longest_lifetime_ns(m_config);
    m_unknown = true;
    m_again = again && m_state == TurnClientState::Allocating; // still allocating, as the retry it replaces would be
    if (!m_again && m_state != TurnClientState::Deleting)
    {
        m_state = TurnClientState::Deleting;
        m_output.on_state(m_state);
    }
    send_delete(now_ns);
}

void TurnClient::deleted(u64 now_ns) noexcept
{
    m_clearing = false;
    if (!m_again)
    {
        ended(m_end);
        return;
    }
    m_again = false;
    m_unknown = false;
    m_expiry_ns = 0U;
    m_error = TurnError{}; // the Allocate's answer is the outcome now
    Pending request;
    request.kind = Kind::Allocate;
    request.dont_fragment = m_config.dont_fragment;
    if (open(request, TurnPace::Retry, now_ns) == kNone)
    {
        ended(m_end);
    }
}

void TurnClient::keep_tuple(u64 now_ns) noexcept
{
    // The socket's own entry, else the one that ends first (a lapsed one ends in the past).
    Kept* entry = &m_kept[0];
    for (Kept& kept : m_kept)
    {
        if (kept.socket == m_socket)
        {
            entry = &kept;
            break;
        }
        entry = (kept.until_ns < entry->until_ns) ? &kept : entry;
    }
    *entry = Kept{m_socket, m_expiry_ns, m_unknown};
    if (m_clearing)
    {
        m_clearing = false;
        mismatched(now_ns); // the 437 its delete was to clear stands: this 5-tuple tried (section 7.4)
    }
}

void TurnClient::mismatched(u64 now_ns) noexcept
{
    if (++m_mismatches == kMismatchTuples)
    {
        m_hold_ns = now_ns + kMismatchWaitNs;
        m_mismatches = 0U;
    }
}

void TurnClient::release(u64 now_ns) noexcept
{
    if (m_ready && (m_state == TurnClientState::Allocating || m_state == TurnClientState::Allocated))
    {
        remove(TurnEnd::Deleted, now_ns);
    }
}

void TurnClient::release_family(AddressFamily family, u64 now_ns) noexcept
{
    const u32 index = family_index(family);
    if (!m_ready || m_state != TurnClientState::Allocated || m_relayed[index].port == 0U)
    {
        return;
    }
    if (m_relayed[1U - index].port == 0U)
    {
        remove(TurnEnd::Deleted, now_ns); // the last family: the allocation itself
        return;
    }
    // Section 8.1: deleting one family destroys its permissions and channels, never the other's.
    drop_family(index, now_ns);
    Pending request;
    request.kind = Kind::Refresh;
    request.deletes = true;
    request.family = (index == 0U) ? kFamilyIpv4 : kFamilyIpv6;
    static_cast<void>(open(request, TurnPace::New, now_ns));
}

bool TurnClient::resume(u64 now_ns) noexcept
{
    if (!m_ready || m_state != TurnClientState::Allocated || now_ns >= m_expiry_ns)
    {
        return false;
    }
    // What was on the wire when the 5-tuple stopped carrying went nowhere, and its answers would come to no one.
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        const Pending& pending = m_slots[slot];
        if (pending.kind == Kind::Permission)
        {
            m_permissions[pending.target].again = true;
        }
        else if (pending.kind == Kind::Channel)
        {
            m_channels[pending.target].again = true;
        }
        abandon(slot);
    }
    m_resuming = true;
    m_refresh_ns = now_ns;
    m_refresh_again = false;
    settle(now_ns);
    return true;
}

void TurnClient::resumed(u64 now_ns) noexcept
{
    if (!m_resuming)
    {
        return;
    }
    m_resuming = false;
    settle(now_ns); // what waited for the answer: the permissions and channels due meanwhile
    m_output.on_state(m_state);
}

void TurnClient::drop_family(u32 family, u64 now_ns) noexcept
{
    m_relayed[family] = Endpoint{};
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        const Pending& pending = m_slots[slot];
        const bool permission =
            pending.kind == Kind::Permission && family_index(m_permissions[pending.target].address.family) == family;
        const bool channel =
            pending.kind == Kind::Channel && family_index(m_channels[pending.target].peer.address.family) == family;
        if (permission || channel)
        {
            abandon(slot);
        }
    }
    for (u32 index = 0U; index < m_config.permissions; ++index)
    {
        if (m_permissions[index].used && family_index(m_permissions[index].address.family) == family)
        {
            m_permissions[index] = Permission{};
        }
    }
    // A number stays quiet as after an expiry, so no stale ChannelData is taken for another peer.
    for (u32 index = 0U; index < m_config.channels; ++index)
    {
        Channel& channel = m_channels[index];
        if (channel.used && family_index(channel.peer.address.family) == family)
        {
            channel.expiry_ns = 0U;
            channel.wanted = false;
            channel.quiet_ns = now_ns + kChannelQuietNs;
        }
    }
}

void TurnClient::ended(TurnEnd end) noexcept
{
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        abandon(slot);
    }
    for (u32 index = 0U; index < m_config.permissions; ++index)
    {
        m_permissions[index] = Permission{};
    }
    for (u32 index = 0U; index < m_config.channels; ++index)
    {
        m_channels[index] = Channel{};
    }
    m_relayed[0] = Endpoint{};
    m_relayed[1] = Endpoint{};
    m_dual = false;
    m_expiry_ns = 0U;
    m_refresh_ns = kNeverNs;
    m_token_held = false;
    m_resuming = false;
    m_again = false;
    m_end = end;
    m_state = TurnClientState::Idle;
    m_output.on_state(m_state);
}

void TurnClient::on_closed(u32 socket) noexcept
{
    if (!m_ready || !m_config.stream)
    {
        return;
    }
    for (Kept& kept : m_kept)
    {
        kept.until_ns = (kept.socket == socket) ? 0U : kept.until_ns;
    }
    if (socket == m_socket && m_state != TurnClientState::Idle)
    {
        closed(StunOutcome::Failed);
    }
}

void TurnClient::closed(StunOutcome outcome) noexcept
{
    // No delete: nothing more goes on the connection, and the server ends the allocation with it (S85 decision 10).
    m_error = TurnError{0U, StunFailure::None, outcome};
    m_clearing = false;
    ended(TurnEnd::Closed);
}

// ---- Permissions and channels ----

// Allocated, and its lifetime not yet passed: an expiry ends it only at the next on_timers.
bool TurnClient::live(u64 now_ns) const noexcept
{
    return m_ready && m_state == TurnClientState::Allocated && now_ns < m_expiry_ns;
}

bool TurnClient::relays(const IpAddress& address) const noexcept
{
    return m_state == TurnClientState::Allocated && m_relayed[family_index(address.family)].port != 0U &&
           !address.is_unspecified();
}

u32 TurnClient::find_permission(const IpAddress& address) const noexcept
{
    for (u32 index = 0U; index < m_config.permissions; ++index)
    {
        if (m_permissions[index].used && m_permissions[index].address == address)
        {
            return index;
        }
    }
    return kNone;
}

u32 TurnClient::find_channel(const Endpoint& peer) const noexcept
{
    for (u32 index = 0U; index < m_config.channels; ++index)
    {
        if (m_channels[index].used && m_channels[index].peer == peer)
        {
            return index;
        }
    }
    return kNone;
}

u32 TurnClient::hold_permission(const IpAddress& address) noexcept
{
    const u32 found = find_permission(address);
    if (found != kNone)
    {
        return found;
    }
    for (u32 index = 0U; index < m_config.permissions; ++index)
    {
        if (!m_permissions[index].used)
        {
            m_permissions[index] = Permission{};
            m_permissions[index].address = address;
            m_permissions[index].used = true;
            return index;
        }
    }
    return kNone;
}

bool TurnClient::permit(const IpAddress& peer, u64 now_ns) noexcept
{
    if (!m_ready || !relays(peer))
    {
        return false;
    }
    const u32 index = hold_permission(peer);
    if (index == kNone)
    {
        return false;
    }
    m_permissions[index].wanted = true;
    settle(now_ns); // asks for it now; a full set of transactions asks at a later turn
    return true;
}

void TurnClient::forget(const IpAddress& peer) noexcept
{
    const u32 index = m_ready ? find_permission(peer) : kNone;
    if (index != kNone)
    {
        m_permissions[index].wanted = false; // no more refreshes: it expires on its own
    }
}

u16 TurnClient::bind(const Endpoint& peer, u64 now_ns) noexcept
{
    if (!m_ready || !relays(peer.address) || peer.port == 0U)
    {
        return 0U;
    }
    // Section 12: a peer keeps its number through the quiet time after its binding expires.
    u32 index = find_channel(peer);
    for (u32 candidate = 0U; index == kNone && candidate < m_config.channels; ++candidate)
    {
        const Channel& channel = m_channels[candidate];
        if (!channel.used ||
            (channel.expiry_ns == 0U && channel.pending == kNone && !channel.wanted && now_ns >= channel.quiet_ns))
        {
            index = candidate;
        }
    }
    if (index == kNone)
    {
        return 0U;
    }
    Channel& channel = m_channels[index];
    if (!channel.wanted)
    {
        const u32 permission = hold_permission(peer.address);
        if (permission == kNone)
        {
            return 0U;
        }
        if (!(channel.used && channel.peer == peer))
        {
            channel = Channel{};
            channel.peer = peer;
            channel.used = true;
        }
        channel.wanted = true;
        ++m_permissions[permission].holds;
    }
    settle(now_ns);
    return static_cast<u16>(kTurnChannelFirst + index);
}

void TurnClient::unbind(const Endpoint& peer) noexcept
{
    const u32 index = m_ready ? find_channel(peer) : kNone;
    if (index == kNone || !m_channels[index].wanted)
    {
        return;
    }
    m_channels[index].wanted = false; // no more refreshes: it expires, then stays quiet
    const u32 permission = find_permission(peer.address);
    if (permission != kNone && m_permissions[permission].holds != 0U)
    {
        --m_permissions[permission].holds;
    }
}

void TurnClient::install(u32 index, u64 until_ns, bool report, u64 now_ns) noexcept
{
    Permission& permission = m_permissions[index];
    const bool fresh = permission.expiry_ns <= now_ns;
    permission.expiry_ns = (permission.expiry_ns > until_ns) ? permission.expiry_ns : until_ns;
    // An answer later than its request's lifetime (the client not run meanwhile) installs nothing the client believes.
    if (fresh && report && permission.expiry_ns > now_ns)
    {
        m_output.on_permission(permission.address, TurnError{0U, StunFailure::None, StunOutcome::Answered});
    }
}

bool TurnClient::permitted(const IpAddress& peer, u64 now_ns) const noexcept
{
    const u32 index = m_ready ? find_permission(peer) : kNone;
    return index != kNone && m_permissions[index].expiry_ns > now_ns;
}

u16 TurnClient::channel(const Endpoint& peer, u64 now_ns) const noexcept
{
    u64 until = 0U;
    return channel(peer, now_ns, until);
}

u16 TurnClient::channel(const Endpoint& peer, u64 now_ns, u64& until_ns) const noexcept
{
    // Nothing while resumed and unanswered: a sender's hint is found again once the server answers.
    const u32 index = (live(now_ns) && !m_resuming) ? find_channel(peer) : kNone;
    if (index == kNone || m_channels[index].expiry_ns <= now_ns)
    {
        return 0U;
    }
    // A sender keeping the number keeps it no longer than the allocation lasts unrefreshed (RelayHint).
    until_ns = (m_expiry_ns < m_channels[index].expiry_ns) ? m_expiry_ns : m_channels[index].expiry_ns;
    return static_cast<u16>(kTurnChannelFirst + index);
}

bool TurnClient::channel_peer(u16 number, Endpoint& out) const noexcept
{
    const u32 index = u32{number} - kTurnChannelFirst;
    if (!m_ready || number < kTurnChannelFirst || index >= m_config.channels || !m_channels[index].used)
    {
        return false;
    }
    out = m_channels[index].peer;
    return true;
}

// Whether data from `address` is taken: a permission the client believes live, or one being asked for (the server
// may relay as soon as it installs it, before its answer arrives).
bool TurnClient::hears(const IpAddress& address, u64 now_ns) const noexcept
{
    const u32 index = find_permission(address);
    return index != kNone && (m_permissions[index].expiry_ns > now_ns || m_permissions[index].pending != kNone);
}

const Endpoint& TurnClient::relayed(AddressFamily family) const noexcept
{
    return m_relayed[family_index(family)];
}

cont::ConstSpan<u8> TurnClient::token() const noexcept
{
    return m_token_held ? cont::ConstSpan<u8>(m_token, kTurnTokenBytes) : cont::ConstSpan<u8>{};
}

// ---- Data ----

usize TurnClient::indication_room(AddressFamily family, usize bytes) const noexcept
{
    // XOR-PEER-ADDRESS holds 8 bytes of an IPv4 address or 20 of an IPv6 one, and DATA's value pads to 4 bytes: the
    // datagrams that fit are those whose padded size fits beside the rest.
    const usize peer = (family == AddressFamily::V6) ? 20U : 8U;
    const usize around = kStunHeaderBytes + (4U + peer) + 4U + 4U + (m_config.stun.fingerprint ? 4U + 4U : 0U);
    return (bytes > around) ? (bytes - around) & ~usize{3U} : 0U;
}

TurnSend TurnClient::send(const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn, bool dont_fragment,
                          u64 now_ns) noexcept
{
    if (!live(now_ns) || m_resuming)
    {
        return TurnSend::NoAllocation; // resumed and unanswered too: nothing is carried before the server answers
    }
    if (!relays(peer.address))
    {
        return TurnSend::Family;
    }
    if (!permitted(peer.address, now_ns))
    {
        return TurnSend::NoPermission;
    }
    if (dont_fragment && !m_dont_fragment)
    {
        return TurnSend::NoDontFragment;
    }
    // ChannelData carries no DF: a datagram that must not be fragmented goes as a Send indication.
    const u16 number = dont_fragment ? u16{0U} : channel(peer, now_ns);
    cont::ConstSpan<u8> bytes;
    if (number != 0U)
    {
        const usize size =
            turn_write_channel_data(number, data, cont::Span<u8>(m_scratch, kTurnChannelHeaderBytes + 0xFFFFU));
        // Section 12.5: on a stream the next message starts at a multiple of four (kStunMaxBytes holds the padding).
        const usize padded = m_config.stream ? turn_stream_bytes(size) : size;
        std::memset(m_scratch + size, 0, padded - size);
        bytes = cont::ConstSpan<u8>(m_scratch, padded);
    }
    else
    {
        // RFC 8489 section 5: every indication takes a fresh transaction ID from the CSPRNG.
        StunId id;
        if (!stun_new_id(id))
        {
            return TurnSend::Failed;
        }
        StunWriter writer(cont::Span<u8>(m_scratch, kStunMaxBytes), iana::kStunMethodSend, StunClass::Indication, id);
        static_cast<void>(writer.add_address(iana::kStunAttributeXorPeerAddress, peer, true));
        static_cast<void>(writer.add(iana::kStunAttributeData, data));
        if (dont_fragment)
        {
            static_cast<void>(writer.add(iana::kStunAttributeDontFragment, {}));
        }
        if (m_config.stun.fingerprint)
        {
            static_cast<void>(writer.add_fingerprint());
        }
        bytes = writer.bytes();
    }
    if (bytes.empty())
    {
        return TurnSend::TooLarge;
    }
    to_server(bytes, ecn, now_ns);
    ++m_counters.to_peer;
    return TurnSend::Sent;
}

void TurnClient::on_datagram(u32 socket, const Endpoint& source, cont::ConstSpan<u8> datagram, Ecn ecn,
                             u64 now_ns) noexcept
{
    // Only the 5-tuple's datagrams are the server's: nothing else is taken as TURN.
    if (!m_ready || m_state == TurnClientState::Idle || socket != m_socket || !(source == m_config.server))
    {
        ++m_counters.not_turn;
        return;
    }
    // Section 12: a first byte of 64 to 79 is ChannelData.
    if (!datagram.empty() && (datagram[0] & 0xF0U) == 0x40U)
    {
        on_channel_data(datagram, ecn, now_ns);
        return;
    }
    StunMessage message;
    if (message.parse(datagram) != StunRefusal::None || (m_config.stun.fingerprint && !message.fingerprinted()))
    {
        ++m_counters.not_turn;
        return;
    }
    const StunClass klass = message.klass();
    if (klass == StunClass::Success || klass == StunClass::Error)
    {
        for (u32 slot = 0U; slot < m_config.transactions; ++slot)
        {
            if (m_slots[slot].kind != Kind::None && !m_slots[slot].held && m_slots[slot].transaction.matches(message))
            {
                on_response(slot, message, now_ns);
                settle(now_ns); // a transaction ended: what waited for one starts now
                return;
            }
        }
        ++m_counters.unmatched;
        return;
    }
    if (klass == StunClass::Indication && message.method() == iana::kStunMethodData &&
        m_state == TurnClientState::Allocated)
    {
        on_data_indication(message, ecn, now_ns);
        return;
    }
    ++m_counters.not_turn;
}

void TurnClient::on_data_indication(const StunMessage& message, Ecn ecn, u64 now_ns) noexcept
{
    // Section 11.4: XOR-PEER-ADDRESS, a peer the client believes permitted, then DATA or ICMP (section 11.6).
    StunAttribute attribute;
    Endpoint peer;
    if (message.unknown_required(turn_understood(true), {}) != 0U ||
        !message.find(iana::kStunAttributeXorPeerAddress, attribute) ||
        !stun_read_address(message, attribute, true, peer))
    {
        ++m_counters.malformed;
        return;
    }
    if (!hears(peer.address, now_ns))
    {
        ++m_counters.no_permission;
        return;
    }
    TurnIcmp icmp;
    if (message.find(iana::kStunAttributeIcmp, attribute))
    {
        if (!turn_read_icmp(attribute, icmp))
        {
            ++m_counters.malformed;
            return;
        }
        ++m_counters.icmp;
        m_output.on_icmp(peer, icmp);
        return;
    }
    if (!message.find(iana::kStunAttributeData, attribute))
    {
        ++m_counters.malformed;
        return;
    }
    ++m_counters.from_peer;
    m_output.on_data(peer, attribute.value, ecn);
}

void TurnClient::on_channel_data(cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns) noexcept
{
    TurnChannelData data;
    if (m_state != TurnClientState::Allocated || !turn_read_channel_data(datagram, data))
    {
        ++m_counters.not_turn;
        return;
    }
    // Section 12.6: a channel bound, or being bound (its data may come before the answer); the peer's permission.
    const u32 index = u32{data.channel} - kTurnChannelFirst;
    if (index >= m_config.channels || !m_channels[index].used ||
        (m_channels[index].expiry_ns <= now_ns && m_channels[index].pending == kNone))
    {
        ++m_counters.no_channel;
        return;
    }
    const Endpoint peer = m_channels[index].peer;
    if (!hears(peer.address, now_ns))
    {
        ++m_counters.no_permission;
        return;
    }
    ++m_counters.from_peer;
    m_output.on_data(peer, data.data, ecn);
}

// ---- Responses ----

void TurnClient::on_response(u32 slot, const StunMessage& message, u64 now_ns) noexcept
{
    Pending& pending = m_slots[slot];
    const StunReply reply = m_stun.on_response(pending.attempt, pending.transaction, message, now_ns);
    if (reply.rtt_ns != 0U)
    {
        m_rto.on_sample(reply.rtt_ns, now_ns);
    }
    else if (reply.kind != StunReplyKind::Ignored && reply.kind != StunReplyKind::Discarded)
    {
        m_rto.on_transaction(now_ns);
    }
    switch (reply.kind)
    {
        case StunReplyKind::Ignored:
            ++m_counters.unmatched;
            return;
        case StunReplyKind::Discarded:
            if (pending.transaction.outcome() != StunOutcome::Pending)
            {
                on_failed(slot, TurnError{0U, StunFailure::None, pending.transaction.outcome()}, nullptr, now_ns);
            }
            return;
        case StunReplyKind::Retry:
            // A challenge or a 5xx is sent again as a new transaction, paced as one; 508 never is (section 7.4,
            // decision S85.7), nor an Allocate released while it went. One that may have made the allocation the retry
            // would meet as another's (437) deletes it first and is asked again once that is answered.
            if (pending.kind == Kind::Allocate && m_state == TurnClientState::Allocating &&
                allocation_unknown(pending.attempt.sent, pending.transaction.sent(),
                                   TurnError{reply.error, reply.failure, StunOutcome::Answered}))
            {
                abandon(slot);
                delete_unknown(true, now_ns);
                return;
            }
            if (reply.error == iana::kStunErrorInsufficientCapacity ||
                (pending.kind == Kind::Allocate && m_state == TurnClientState::Deleting) ||
                !launch(slot, TurnPace::Retry, now_ns))
            {
                on_failed(slot, TurnError{reply.error, reply.failure, StunOutcome::Answered}, &message, now_ns);
            }
            return;
        case StunReplyKind::Failed:
            on_failed(slot, TurnError{reply.error, reply.failure, pending.transaction.outcome()}, &message, now_ns);
            return;
        case StunReplyKind::Accepted:
            break;
    }
    const Pending done = pending;
    m_slots[slot] = Pending{};
    switch (done.kind)
    {
        case Kind::Allocate:
            if (m_state == TurnClientState::Deleting)
            {
                // Released while it went: the allocation it made goes at once, kept until its lifetime ends should
                // the delete fail.
                StunAttribute lifetime;
                u32 lifetime_s = 0U;
                m_expiry_ns = (message.find(iana::kStunAttributeLifetime, lifetime) &&
                               turn_read_lifetime(lifetime, lifetime_s))
                                  ? done.first_ns + u64{lifetime_s} * kNanosPerSecond
                                  : done.first_ns + u64{kTurnDefaultLifetimeS} * kNanosPerSecond;
                send_delete(now_ns);
                break;
            }
            on_allocated(done, message, now_ns);
            break;
        case Kind::Refresh:
            on_refreshed(done, message, now_ns);
            break;
        case Kind::Permission:
            m_permissions[done.target].pending = kNone;
            install(done.target, done.first_ns + kPermissionNs, true, now_ns);
            break;
        case Kind::Channel:
        {
            Channel& channel = m_channels[done.target];
            const bool fresh = channel.expiry_ns <= now_ns;
            channel.pending = kNone;
            channel.expiry_ns = done.first_ns + kChannelNs;
            // Section 12.3: the binding installed or refreshed the peer's permission too, which a wanted one that had
            // lapsed is reported by (its CreatePermission's answer, coming later, finds it live).
            const u32 permission = find_permission(channel.peer.address);
            if (permission != kNone)
            {
                install(permission, done.first_ns + kPermissionNs, m_permissions[permission].wanted, now_ns);
            }
            if (fresh)
            {
                m_output.on_channel(channel.peer, static_cast<u16>(kTurnChannelFirst + done.target),
                                    TurnError{0U, StunFailure::None, StunOutcome::Answered});
            }
            break;
        }
        case Kind::None:
            break;
    }
}

void TurnClient::on_failed(u32 slot, const TurnError& error, const StunMessage* message, u64 now_ns) noexcept
{
    const Pending done = m_slots[slot];
    abandon(slot);
    switch (done.kind)
    {
        case Kind::Allocate:
        {
            const bool unknown = allocation_unknown(done.attempt.sent, done.transaction.sent(), error);
            if (m_state != TurnClientState::Deleting)
            {
                fail_allocate(done, error, message, unknown, now_ns);
            }
            else if (unknown)
            {
                delete_unknown(false, now_ns); // released while it went, and what it made unknown
            }
            else
            {
                ended(m_end); // released while it went, and refused: nothing was allocated
            }
            return;
        }
        case Kind::Refresh:
            if (done.deletes)
            {
                // Section 8.3: a delete that met 437 succeeded; one that failed otherwise leaves the server's copy to
                // expire, and an Allocate on the 5-tuple before then would meet 437. A family's delete only ends the
                // allocation when the server holds none.
                if (done.family == 0U && error.code == iana::kStunErrorAllocationMismatch)
                {
                    deleted(now_ns);
                }
                else if (done.family == 0U)
                {
                    keep_tuple(now_ns);
                    ended(m_end);
                }
                else if (error.code == iana::kStunErrorAllocationMismatch)
                {
                    m_error = error;
                    ended(TurnEnd::Lost);
                }
                return;
            }
            m_error = error;
            if (error.code == iana::kStunErrorAllocationMismatch)
            {
                ended(TurnEnd::Lost);
                return;
            }
            if (m_resuming && error.code != iana::kStunErrorWrongCredentials &&
                error.code != iana::kStunErrorPeerAddressFamilyMismatch)
            {
                // Unanswered, or refused before the server looked the 5-tuple up (section 5 answers 441 and 443 only
                // for an allocation it holds): whether it still does is unknown, so it ends here, and no Allocate goes
                // on the 5-tuple before it would have expired.
                keep_tuple(now_ns);
                ended(TurnEnd::Expired);
                return;
            }
            // Unanswered, it is asked again at once as a retry (the allocation still lives); refused, it runs to its
            // expiry, the server's still when that answers a resume.
            m_refresh_ns = unanswered(error) ? now_ns : kNeverNs;
            m_refresh_again = unanswered(error);
            resumed(now_ns);
            return;
        case Kind::Permission:
        case Kind::Channel:
            break;
        case Kind::None:
            return;
    }
    if (error.code == iana::kStunErrorAllocationMismatch)
    {
        m_error = error;
        ended(TurnEnd::Lost);
        return;
    }
    if (done.kind == Kind::Channel && error.code == iana::kStunErrorBadRequest)
    {
        m_error = error;
        remove(TurnEnd::OutOfSync, now_ns); // section 12.3: out of sync, so start afresh
        return;
    }
    if (unanswered(error))
    {
        // Asked again by settle while still wanted, as a retry.
        if (done.kind == Kind::Permission)
        {
            m_permissions[done.target].again = true;
        }
        else
        {
            m_channels[done.target].again = true;
        }
        return;
    }
    if (done.kind == Kind::Permission)
    {
        Permission& permission = m_permissions[done.target];
        permission.wanted = false;
        m_output.on_permission(permission.address, error);
        return;
    }
    Channel& channel = m_channels[done.target];
    unbind(channel.peer);
    m_output.on_channel(channel.peer, static_cast<u16>(kTurnChannelFirst + done.target), error);
}

void TurnClient::fail_allocate(const Pending& done, const TurnError& error, const StunMessage* message, bool unknown,
                               u64 now_ns) noexcept
{
    // Section 7.4: a 420 naming DONT-FRAGMENT is retried at once without it.
    if (error.code == iana::kStunErrorUnknownAttribute && done.dont_fragment && message != nullptr &&
        lists_dont_fragment(*message))
    {
        Pending request;
        request.kind = Kind::Allocate;
        if (open(request, TurnPace::Retry, now_ns) != kNone)
        {
            return;
        }
    }
    m_error = error;
    switch (error.code)
    {
        case iana::kStunErrorAllocationMismatch:
            // Section 7.2: the server holds an allocation on the 5-tuple. One under these credentials is the client's
            // own, whose answer it lost or that a replayed Allocate made (section 7.2's note): deleted, a 437 to that
            // as good (section 8.3), and the Allocate asked again. Once: a 437 after that, or a delete that fails
            // (another user's allocation, 441), leaves this 5-tuple for another until what stands there may expire,
            // and counts toward section 7.4's three before two minutes away from this server.
            if (!m_cleared)
            {
                m_cleared = true;
                m_clearing = true;
                delete_unknown(true, now_ns);
                return;
            }
            m_expiry_ns = now_ns + longest_lifetime_ns(m_config);
            m_unknown = false;
            keep_tuple(now_ns);
            m_expiry_ns = 0U;
            mismatched(now_ns);
            break;
        case iana::kStunErrorAddressFamilyNotSupported:
            m_never = static_cast<u8>(m_never | asked(m_config));
            break;
        case iana::kStunErrorAllocationQuotaReached:
            m_hold_ns = now_ns + kServerWaitNs;
            break;
        case iana::kStunErrorInsufficientCapacity:
            // With EVEN-PORT or a reservation token the request may change and go again at once.
            if (m_config.ports == TurnPorts::Any && m_config.token.empty())
            {
                m_hold_ns = now_ns + kServerWaitNs;
            }
            break;
        case iana::kStunErrorTryAlternate:
        case iana::kStunErrorBadRequest:
        case iana::kStunErrorUnauthenticated:
        case iana::kStunErrorForbidden:
        case iana::kStunErrorUnknownAttribute:
        case iana::kStunErrorWrongCredentials:
        case iana::kStunErrorUnsupportedTransportProtocol:
            m_blocked = true;
            break;
        default:
            // A server whose answers the client cannot use (or that bids down) is not asked again until reset().
            m_blocked = error.failure == StunFailure::UnknownAttributes || error.failure == StunFailure::NoErrorCode ||
                        error.failure == StunFailure::BidDown || error.failure == StunFailure::NoAlgorithm ||
                        error.failure == StunFailure::Unusable || error.failure == StunFailure::Refused;
            break;
    }
    if (unknown)
    {
        delete_unknown(false, now_ns); // Idle once the delete is answered, with this error
        return;
    }
    m_state = TurnClientState::Idle;
    m_output.on_state(m_state);
}

void TurnClient::on_allocated(const Pending& done, const StunMessage& message, u64 now_ns) noexcept
{
    // Section 7.3: every address of a family the client handles and asked for, with the lifetime.
    const u8 asks = asked(m_config);
    const u8 allowed = (asks != 0U) ? asks : handled(m_config);
    Endpoint relayed[2];
    bool usable = true;
    usize at = 0U;
    StunAttribute attribute;
    while (message.next(at, attribute))
    {
        Endpoint address;
        if (attribute.type != iana::kStunAttributeXorRelayedAddress)
        {
            continue;
        }
        const u32 family =
            stun_read_address(message, attribute, true, address) ? family_index(address.address.family) : 2U;
        usable = usable && family < 2U && (allowed & handled(m_config) & family_bit(family)) != 0U &&
                 relayed[family].port == 0U && address.port != 0U && !address.address.is_unspecified();
        if (usable)
        {
            relayed[family] = address;
        }
    }
    u32 lifetime_s = 0U;
    Endpoint mapped;
    u8 refused_family = 0U;
    u16 refused_code = 0U;
    const bool refusal = message.find(iana::kStunAttributeAddressErrorCode, attribute);
    usable = usable && (relayed[0].port != 0U || relayed[1].port != 0U) &&
             message.find(iana::kStunAttributeLifetime, attribute) && turn_read_lifetime(attribute, lifetime_s) &&
             lifetime_s != 0U && message.find(iana::kStunAttributeXorMappedAddress, attribute) &&
             stun_read_address(message, attribute, true, mapped) &&
             (handled(m_config) & family_bit(family_index(mapped.address.family))) != 0U &&
             (!refusal || (message.find(iana::kStunAttributeAddressErrorCode, attribute) &&
                           turn_read_address_error(attribute, refused_family, refused_code) &&
                           (refused_family == kFamilyIpv4 || refused_family == kFamilyIpv6) &&
                           relayed[(refused_family == kFamilyIpv6) ? 1U : 0U].port == 0U));
    const bool token = message.find(iana::kStunAttributeReservationToken, attribute);
    usable = usable && (!token || attribute.value.size() == kTurnTokenBytes);
    m_relayed[0] = relayed[0];
    m_relayed[1] = relayed[1];
    m_dual = relayed[0].port != 0U && relayed[1].port != 0U;
    m_mapped = mapped;
    if (!usable)
    {
        // The server made an allocation the client cannot use: deleted, and the server not asked again.
        m_blocked = true;
        remove(TurnEnd::Unusable, now_ns);
        return;
    }
    if (token)
    {
        std::memcpy(m_token, attribute.value.data(), kTurnTokenBytes);
    }
    m_token_held = token;
    if (refusal)
    {
        const u32 family = (refused_family == kFamilyIpv6) ? 1U : 0U;
        if (refused_code == iana::kStunErrorAddressFamilyNotSupported)
        {
            m_never = static_cast<u8>(m_never | family_bit(family));
        }
        else if (refused_code == iana::kStunErrorInsufficientCapacity)
        {
            m_family_hold_ns[family] = now_ns + kServerWaitNs;
        }
    }
    const u64 lifetime_ns = u64{lifetime_s} * kNanosPerSecond;
    m_expiry_ns = done.first_ns + lifetime_ns;
    m_refresh_ns = refresh_at(done.first_ns, lifetime_ns);
    m_dont_fragment = done.dont_fragment;
    m_mismatches = 0U;
    m_state = TurnClientState::Allocated;
    m_output.on_state(m_state);
}

void TurnClient::on_refreshed(const Pending& done, const StunMessage& message, u64 now_ns) noexcept
{
    if (done.deletes)
    {
        if (done.family == 0U)
        {
            deleted(now_ns);
        }
        return;
    }
    StunAttribute attribute;
    u32 lifetime_s = 0U;
    if (!message.find(iana::kStunAttributeLifetime, attribute) || !turn_read_lifetime(attribute, lifetime_s) ||
        lifetime_s == 0U)
    {
        m_refresh_ns = kNeverNs; // an answer without a lifetime grants nothing: the allocation runs to its expiry
    }
    else
    {
        const u64 lifetime_ns = u64{lifetime_s} * kNanosPerSecond;
        m_expiry_ns = done.first_ns + lifetime_ns;
        m_refresh_ns = refresh_at(done.first_ns, lifetime_ns);
    }
    resumed(now_ns);
}

// ---- Time ----

void TurnClient::settle(u64 now_ns) noexcept
{
    if (m_state != TurnClientState::Allocated)
    {
        return;
    }
    if (now_ns >= m_expiry_ns)
    {
        ended(TurnEnd::Expired);
        return;
    }
    bool refreshing = false;
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        refreshing = refreshing || m_slots[slot].kind == Kind::Refresh;
    }
    if (!refreshing && now_ns >= m_refresh_ns)
    {
        // A dual allocation left with one family names it (section 8.1).
        Pending request;
        request.kind = Kind::Refresh;
        if (m_dual && (m_relayed[0].port == 0U) != (m_relayed[1].port == 0U))
        {
            request.family = (m_relayed[0].port != 0U) ? kFamilyIpv4 : kFamilyIpv6;
        }
        if (open(request, m_refresh_again ? TurnPace::Retry : TurnPace::New, now_ns) != kNone)
        {
            m_refresh_ns = kNeverNs;
            m_refresh_again = false;
        }
    }
    for (u32 index = 0U; index < m_config.permissions; ++index)
    {
        Permission& permission = m_permissions[index];
        if (!permission.used)
        {
            continue;
        }
        if (permission.expiry_ns != 0U && now_ns >= permission.expiry_ns)
        {
            // Its refreshes went unanswered, or nothing ran the client (resume): no longer believed live, and asked
            // again below while wanted, which the application hears before it sends there again.
            permission.expiry_ns = 0U;
            if (permission.wanted)
            {
                m_output.on_permission(permission.address, TurnError{0U, StunFailure::None, StunOutcome::Pending});
            }
        }
        const bool kept = permission.wanted || permission.holds != 0U;
        if (!kept && permission.expiry_ns == 0U && permission.pending == kNone)
        {
            permission = Permission{};
        }
        else if (kept && !m_resuming && permission.pending == kNone &&
                 (permission.expiry_ns == 0U || now_ns + kRefreshLeadNs >= permission.expiry_ns))
        {
            Pending request;
            request.kind = Kind::Permission;
            request.target = index;
            if (open(request, permission.again ? TurnPace::Retry : TurnPace::New, now_ns) != kNone)
            {
                permission.again = false;
            }
        }
    }
    for (u32 index = 0U; index < m_config.channels; ++index)
    {
        Channel& channel = m_channels[index];
        if (!channel.used)
        {
            continue;
        }
        if (channel.expiry_ns != 0U && now_ns >= channel.expiry_ns)
        {
            channel.quiet_ns = channel.expiry_ns + kChannelQuietNs; // section 12's five minutes
            channel.expiry_ns = 0U;
        }
        if (!channel.wanted && channel.expiry_ns == 0U && channel.pending == kNone && now_ns >= channel.quiet_ns)
        {
            channel = Channel{};
        }
        else if (channel.wanted && !m_resuming && channel.pending == kNone &&
                 (channel.expiry_ns == 0U || now_ns + kRefreshLeadNs >= channel.expiry_ns))
        {
            Pending request;
            request.kind = Kind::Channel;
            request.target = index;
            if (open(request, channel.again ? TurnPace::Retry : TurnPace::New, now_ns) != kNone)
            {
                channel.again = false;
            }
        }
    }
}

u64 TurnClient::on_timers(u64 now_ns) noexcept
{
    if (!m_ready)
    {
        return kNeverNs;
    }
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        Pending& pending = m_slots[slot];
        if (pending.held)
        {
            if (m_output.pace(pending.pace, now_ns))
            {
                pending.held = false;
                if (!start(slot, now_ns))
                {
                    on_failed(slot, TurnError{0U, StunFailure::None, StunOutcome::Failed}, nullptr, now_ns);
                }
            }
            continue;
        }
        if (pending.kind == Kind::None || now_ns < pending.transaction.deadline_ns())
        {
            continue;
        }
        if (pending.transaction.on_timer(now_ns))
        {
            transmit(slot, now_ns); // the same request's bytes (RFC 8489 section 6.2.1)
            ++m_counters.retransmissions;
        }
        else if (pending.transaction.outcome() == StunOutcome::TimedOut && m_config.stream)
        {
            // RFC 8489 section 6.2.2: TCP retransmits, and the server answers every request, so a request unanswered
            // for Ti means the connection does not work; the host resets it.
            closed(StunOutcome::TimedOut);
        }
        else if (pending.transaction.outcome() != StunOutcome::Pending)
        {
            m_rto.on_transaction(now_ns);
            on_failed(slot, TurnError{0U, StunFailure::None, pending.transaction.outcome()}, nullptr, now_ns);
        }
    }
    settle(now_ns);
    u64 next = kNeverNs;
    for (u32 slot = 0U; slot < m_config.transactions; ++slot)
    {
        if (m_slots[slot].held)
        {
            earliest(next, m_output.pace_at_ns(m_slots[slot].pace)); // after now: its pace was refused at now
        }
        else if (m_slots[slot].kind != Kind::None)
        {
            earliest(next, m_slots[slot].transaction.deadline_ns());
        }
    }
    if (m_state != TurnClientState::Allocated)
    {
        return next;
    }
    // A refresh already due was not started for want of a free transaction: settle starts it once one ends, so it
    // sets no time of its own.
    const auto due = [&next, now_ns](u64 at) noexcept
    {
        if (at > now_ns)
        {
            earliest(next, at);
        }
    };
    if (m_config.keepalive_ns != 0U)
    {
        if (now_ns >= m_sent_ns + m_config.keepalive_ns)
        {
            keepalive(now_ns);
        }
        earliest(next, m_sent_ns + m_config.keepalive_ns);
    }
    earliest(next, m_expiry_ns);
    due(m_refresh_ns);
    for (u32 index = 0U; index < m_config.permissions; ++index)
    {
        const Permission& permission = m_permissions[index];
        if (permission.used && permission.expiry_ns != 0U)
        {
            earliest(next, permission.expiry_ns);
            if (permission.wanted || permission.holds != 0U)
            {
                due(permission.expiry_ns - kRefreshLeadNs);
            }
        }
    }
    for (u32 index = 0U; index < m_config.channels; ++index)
    {
        const Channel& channel = m_channels[index];
        if (channel.used && channel.expiry_ns != 0U)
        {
            earliest(next, channel.expiry_ns);
            if (channel.wanted)
            {
                due(channel.expiry_ns - kRefreshLeadNs);
            }
        }
        else if (channel.used && !channel.wanted)
        {
            due(channel.quiet_ns);
        }
    }
    return (next < now_ns) ? now_ns : next;
}

} // namespace crd::net
