// crd-net -- ICE (NET-REACH; contract: docs/design/network-foundation.md#ice).

#include <crd/containers/wire_bytes.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/register_ids.hpp>

#include <algorithm>
#include <cstring>

namespace crd::net
{

namespace
{
using cont::wire_load;
using cont::wire_store;

constexpr u64 kMinCheckRtoNs = 500'000'000U; // section 14.3: never below 500 ms
constexpr u64 kMinConsentIntervalNs = 4'000'000'000U;
constexpr u16 kIceUnderstood[] = {iana::kStunAttributePriority, iana::kStunAttributeUseCandidate};
constexpr char kIceChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

[[nodiscard]] bool ice_char(u8 c) noexcept
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
}

// fe80::/10 (RFC 4291 section 2.5.6).
[[nodiscard]] bool link_local(const IpAddress& address) noexcept
{
    return address.family == AddressFamily::V6 && address.bytes[0] == 0xFEU && (address.bytes[1] & 0xC0U) == 0x80U;
}

// Section 6.1.2.2: the same family, and an IPv6 link-local address only with another.
[[nodiscard]] bool pairable(const Endpoint& local, const Endpoint& remote) noexcept
{
    return local.address.family == remote.address.family && link_local(local.address) == link_local(remote.address);
}

[[nodiscard]] bool usable(const Endpoint& endpoint) noexcept
{
    return endpoint.port != 0U && !endpoint.address.is_unspecified();
}

[[nodiscard]] bool same_ip(const Endpoint& a, const Endpoint& b) noexcept
{
    return a.address == b.address;
}

// RFC 6724 section 2.1's default policy table: a prefix of IPv6 (IPv4 as IPv4-mapped, section 3.2), its precedence
// and its label.
struct Policy
{
    u8 prefix[16];
    u32 bits;
    u32 precedence;
    u32 label;
};
constexpr Policy kPolicies[] = {
    {{0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U}, 128U, 50U, 0U},
    {{}, 0U, 40U, 1U},
    {{0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0xFFU, 0xFFU}, 96U, 35U, 4U},
    {{0x20U, 0x02U}, 16U, 30U, 2U},
    {{0x20U, 0x01U, 0U, 0U}, 32U, 5U, 5U},
    {{0xFCU}, 7U, 3U, 13U},
    {{}, 96U, 1U, 3U},
    {{0xFEU, 0xC0U}, 10U, 1U, 11U},
    {{0x3FU, 0xFEU}, 16U, 1U, 12U},
};

// The leading bits `a` and `b` share, at most `limit`.
[[nodiscard]] u32 common_bits(const u8* a, const u8* b, u32 limit) noexcept
{
    u32 bits = 0U;
    while (bits < limit && ((a[bits / 8U] ^ b[bits / 8U]) & (0x80U >> (bits % 8U))) == 0U)
    {
        ++bits;
    }
    return bits;
}

[[nodiscard]] const Policy& policy_of(const IpAddress& address) noexcept
{
    const IpAddress mapped = address.mapped();
    const Policy* best = &kPolicies[1]; // ::/0
    for (const Policy& policy : kPolicies)
    {
        if (policy.bits > best->bits && common_bits(policy.prefix, mapped.bytes, policy.bits) == policy.bits)
        {
            best = &policy;
        }
    }
    return *best;
}

// RFC 6724 sections 3.1 and 3.2: link-local (2) for loopback, fe80::/10 and 169.254/16, site-local (5) for
// fec0::/10, global (14) for the rest, unique local and private IPv4 addresses included.
[[nodiscard]] u32 scope_of(const IpAddress& address) noexcept
{
    const bool v4_link = address.family == AddressFamily::V4 && address.bytes[0] == 169U && address.bytes[1] == 254U;
    if (address.is_loopback() || link_local(address) || v4_link)
    {
        return 2U;
    }
    const bool site = address.family == AddressFamily::V6 && address.bytes[0] == 0xFEU &&
                      (address.bytes[1] & 0xC0U) == 0xC0U;
    return site ? 5U : 14U;
}

// RFC 6724 section 6's destination rules that two candidates' addresses decide (2, 5, 6, 8 and 9: rules 1, 3, 4 and 7
// rest on state a candidate does not carry, and rule 10 keeps the order): whether the pair from `a_local` to `a_remote`
// goes before the one from `b_local` to `b_remote`. Rule 9's prefix of the source is taken as IPv6's 64 bits and an
// IPv4 address's 32.
[[nodiscard]] bool rfc6724_before(const IpAddress& a_local, const IpAddress& a_remote, const IpAddress& b_local,
                                  const IpAddress& b_remote) noexcept
{
    const u32 scope_a = scope_of(a_remote);
    const u32 scope_b = scope_of(b_remote);
    const bool scoped_a = scope_a == scope_of(a_local);
    const bool scoped_b = scope_b == scope_of(b_local);
    if (scoped_a != scoped_b)
    {
        return scoped_a;
    }
    const Policy& policy_a = policy_of(a_remote);
    const Policy& policy_b = policy_of(b_remote);
    const bool labelled_a = policy_of(a_local).label == policy_a.label;
    const bool labelled_b = policy_of(b_local).label == policy_b.label;
    if (labelled_a != labelled_b)
    {
        return labelled_a;
    }
    if (policy_a.precedence != policy_b.precedence)
    {
        return policy_a.precedence > policy_b.precedence;
    }
    if (scope_a != scope_b)
    {
        return scope_a < scope_b;
    }
    if (a_remote.family != b_remote.family)
    {
        return false;
    }
    const u32 limit = (a_remote.family == AddressFamily::V6) ? 64U : 32U;
    return common_bits(a_local.bytes, a_remote.bytes, limit) > common_bits(b_local.bytes, b_remote.bytes, limit);
}

// Decimal text of `value` into a foundation.
void decimal_foundation(IceFoundation& out, u32 value, u8 prefix) noexcept
{
    u8 digits[10];
    usize count = 0U;
    do
    {
        digits[count++] = static_cast<u8>('0' + value % 10U);
        value /= 10U;
    } while (value != 0U);
    out.size = 0U;
    if (prefix != 0U)
    {
        out.bytes[out.size++] = prefix;
    }
    while (count != 0U)
    {
        out.bytes[out.size++] = digits[--count];
    }
}

[[nodiscard]] bool read_u32(const StunMessage& message, u16 type, u32& out) noexcept
{
    StunAttribute attribute;
    if (!message.find(type, attribute) || attribute.value.size() != 4U)
    {
        return false;
    }
    out = wire_load<u32>(attribute.value, 0U);
    return true;
}

[[nodiscard]] bool read_u64(const StunMessage& message, u16 type, u64& out) noexcept
{
    StunAttribute attribute;
    if (!message.find(type, attribute) || attribute.value.size() != 8U)
    {
        return false;
    }
    out = wire_load<u64>(attribute.value, 0U);
    return true;
}

[[nodiscard]] bool live(IcePairState state) noexcept
{
    return state == IcePairState::Frozen || state == IcePairState::Waiting || state == IcePairState::InProgress;
}
} // namespace

bool ice_chars(cont::ConstSpan<u8> text) noexcept
{
    return std::ranges::all_of(text, ice_char);
}

bool IceFoundation::assign(cont::ConstSpan<u8> text) noexcept
{
    size = 0U;
    if (text.empty() || text.size() > kIceMaxFoundation || !ice_chars(text))
    {
        return false;
    }
    std::memcpy(bytes, text.data(), text.size());
    size = static_cast<u8>(text.size());
    return true;
}

bool operator==(const IceFoundation& a, const IceFoundation& b) noexcept
{
    return a.size == b.size && std::memcmp(a.bytes, b.bytes, a.size) == 0;
}

// ---- Construction and entropy ----

bool IceAgent::Credentials::password(cont::ConstSpan<u8> username, cont::ConstSpan<u8>& out) const noexcept
{
    // Section 7.3: two values separated by a colon, the first this agent's username fragment.
    const usize fragment = sizeof(m_agent.m_ufrag);
    if (username.size() <= fragment + 1U || std::memcmp(username.data(), m_agent.m_ufrag, fragment) != 0 ||
        username[fragment] != ':')
    {
        return false;
    }
    out = cont::ConstSpan<u8>(m_agent.m_password, sizeof(m_agent.m_password));
    return true;
}

IceAgent::IceAgent(const IceConfig& config) noexcept
    : m_config(config), m_credentials(*this), m_client(StunClientConfig{})
{
    if (m_config.max_pairs == 0U || m_config.max_pairs > kIceMaxPairs)
    {
        m_config.max_pairs = kIceMaxPairs;
    }
    if (m_config.timers.consent_interval_ns < kMinConsentIntervalNs)
    {
        m_config.timers.consent_interval_ns = kMinConsentIntervalNs;
    }
    // Section 6.1.1: two full or two lite agents take the role the signalling gave; otherwise the full one controls.
    if (config.lite != config.peer_lite)
    {
        m_role = config.lite ? IceRole::Controlled : IceRole::Controlling;
    }
    else
    {
        m_role = config.role;
    }
    m_pacer = (config.pacer != nullptr) ? config.pacer : &m_own_pacer;
    m_ready = m_entropy.init(config.entropy_seed);
    u8 tiebreaker[8];
    m_ready = m_ready && draw(m_ufrag) && draw(m_password) && draw(tiebreaker);
    for (u8& c : m_ufrag)
    {
        c = static_cast<u8>(kIceChars[c & 63U]);
    }
    for (u8& c : m_password)
    {
        c = static_cast<u8>(kIceChars[c & 63U]);
    }
    m_tiebreaker = wire_load<u64>(tiebreaker, 0U);
}

IceAgent::~IceAgent()
{
    crypto::secure_zero(cont::Span<u8>(m_password, sizeof(m_password)));
    crypto::secure_zero(cont::Span<u8>(m_remote_password, sizeof(m_remote_password)));
}

bool IceEntropy::init(cont::ConstSpan<u8> seed) noexcept
{
    m_seeded = !seed.empty();
    m_counter = 0U;
    return !m_seeded || m_key.init(crypto::AlgorithmId::Siphash24, seed) == crypto::CryptoError::None;
}

bool IceEntropy::draw(cont::Span<u8> out) noexcept
{
    if (!m_seeded)
    {
        return crypto::random_bytes(out) == crypto::CryptoError::None;
    }
    for (usize at = 0U; at < out.size(); at += 8U)
    {
        u8 input[8];
        wire_store<u64>(input, 0U, m_counter++);
        u64 value = 0U;
        if (m_key.hash(input, value) != crypto::CryptoError::None)
        {
            return false;
        }
        for (usize index = 0U; index < 8U && at + index < out.size(); ++index)
        {
            out[at + index] = static_cast<u8>(value >> (8U * index));
        }
    }
    return true;
}

u64 IceAgent::draw_u64() noexcept
{
    u8 bytes[8] = {};
    if (!draw(bytes))
    {
        m_ready = false;
    }
    return wire_load<u64>(bytes, 0U);
}

cont::ConstSpan<u8> IceAgent::local_ufrag() const noexcept
{
    return cont::ConstSpan<u8>(m_ufrag, sizeof(m_ufrag));
}

cont::ConstSpan<u8> IceAgent::local_password() const noexcept
{
    return cont::ConstSpan<u8>(m_password, sizeof(m_password));
}

bool IceAgent::set_remote_credentials(cont::ConstSpan<u8> ufrag, cont::ConstSpan<u8> password) noexcept
{
    ++m_revision;
    if (m_remote_ufrag_size != 0U || ufrag.size() < kIceMinUfrag || ufrag.size() > kIceMaxCredential ||
        password.size() < kIceMinPassword || password.size() > kIceMaxCredential || !ice_chars(ufrag) ||
        !ice_chars(password))
    {
        return false;
    }
    std::memcpy(m_remote_ufrag, ufrag.data(), ufrag.size());
    std::memcpy(m_remote_password, password.data(), password.size());
    m_remote_ufrag_size = ufrag.size();
    m_remote_password_size = password.size();
    // Section 7.2.2: the peer's fragment, a colon, this agent's; the key is the peer's password.
    std::memcpy(m_username, ufrag.data(), ufrag.size());
    m_username[ufrag.size()] = ':';
    std::memcpy(m_username + ufrag.size() + 1U, m_ufrag, sizeof(m_ufrag));
    StunClientConfig client;
    client.mechanism = StunMechanism::ShortTerm;
    client.username = cont::ConstSpan<u8>(m_username, ufrag.size() + 1U + sizeof(m_ufrag));
    client.password = cont::ConstSpan<u8>(m_remote_password, m_remote_password_size);
    client.integrity = StunIntegrity::Sha1; // RFC 8445 section 7.3 names MESSAGE-INTEGRITY (decision S81.2)
    client.fingerprint = true;              // sections 7.2.4 and 7.3
    m_client.reset(client);
    return true;
}

// ---- Candidates and pairs ----

u64 IceAgent::priority_of(u32 local, u32 remote) const noexcept
{
    return (m_role == IceRole::Controlling) ? ice_pair_priority(local, remote) : ice_pair_priority(remote, local);
}

u64 IceAgent::pair_priority(const Pair& pair) const noexcept
{
    return priority_of(pair.local_priority, m_remote[pair.remote].candidate.priority);
}

u64 IceAgent::valid_priority(const Valid& valid) const noexcept
{
    return priority_of(m_local[valid.local].candidate.priority, m_remote[valid.remote].candidate.priority);
}

bool IceAgent::same_foundation(const Pair& a, const Pair& b) const noexcept
{
    return m_local[a.local].candidate.foundation == m_local[b.local].candidate.foundation &&
           m_remote[a.remote].candidate.foundation == m_remote[b.remote].candidate.foundation;
}

isize IceAgent::find_local(const Endpoint& address) const noexcept
{
    for (usize index = 0U; index < m_local.size(); ++index)
    {
        if (m_local[index].candidate.address == address)
        {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

isize IceAgent::find_base(const Endpoint& address) const noexcept
{
    for (usize index = 0U; index < m_local.size(); ++index)
    {
        const Local& local = m_local[index];
        if (local.base == address && local.candidate.address == address && !local.lost)
        {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

isize IceAgent::find_remote(const Endpoint& address) const noexcept
{
    for (usize index = 0U; index < m_remote.size(); ++index)
    {
        if (m_remote[index].candidate.address == address)
        {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

isize IceAgent::find_pair(usize local, usize remote) const noexcept
{
    for (usize index = 0U; index < m_pairs.size(); ++index)
    {
        if (m_pairs[index].local == local && m_pairs[index].remote == remote)
        {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

isize IceAgent::find_valid(usize local, usize remote) const noexcept
{
    for (usize index = 0U; index < m_valid.size(); ++index)
    {
        if (m_valid[index].local == local && m_valid[index].remote == remote)
        {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

// Section 5.1.1.3: one foundation per type, base IP address and server IP address (all over UDP).
void IceAgent::foundation_of(Local& local) noexcept
{
    const bool served =
        local.candidate.type == IceCandidateType::ServerReflexive || local.candidate.type == IceCandidateType::Relayed;
    for (const Local& other : m_local)
    {
        if (&other != &local && other.candidate.type == local.candidate.type && same_ip(other.base, local.base) &&
            (!served || same_ip(other.server, local.server)))
        {
            local.candidate.foundation = other.candidate.foundation;
            return;
        }
    }
    decimal_foundation(local.candidate.foundation, ++m_foundations, 0U);
}

bool IceAgent::add_local(const IceGathered& gathered, IceCandidate& out) noexcept
{
    ++m_revision;
    const bool own_base = gathered.type == IceCandidateType::Host || gathered.type == IceCandidateType::Relayed;
    if (!m_ready || m_local_ended || m_state != IceState::Running || m_local.full() ||
        gathered.type == IceCandidateType::PeerReflexive || !usable(gathered.address) ||
        (m_config.lite && gathered.type != IceCandidateType::Host) ||
        (own_base && !(gathered.base == gathered.address)) ||
        (!own_base && (find_base(gathered.base) < 0 || !usable(gathered.server))) ||
        (gathered.type == IceCandidateType::Relayed && !usable(gathered.server)))
    {
        return false;
    }
    const u32 priority = ice_priority(gathered.type, gathered.local_preference, 1U);
    for (const Local& other : m_local)
    {
        // RFC 8838 section 9: redundant whatever its priority; section 5.1.2: every priority unique; section 5.2: a
        // lite agent's one candidate per IP address.
        if ((other.candidate.address == gathered.address && other.base == gathered.base) ||
            other.candidate.priority == priority ||
            (m_config.lite && same_ip(other.candidate.address, gathered.address)))
        {
            return false;
        }
    }
    Local local;
    local.candidate.type = gathered.type;
    local.candidate.address = gathered.address;
    local.candidate.priority = priority;
    local.base = gathered.base;
    local.server = gathered.server;
    local.local_preference = gathered.local_preference;
    local.conceal = gathered.conceal;
    foundation_of(local);
    m_local.push_back(local);
    out = local.candidate;
    pair_local(m_local.size() - 1U);
    return true;
}

bool IceAgent::preference_used(IceCandidateType type, u16 local_preference) const noexcept
{
    const u32 priority = ice_priority(type, local_preference, 1U);
    return std::ranges::any_of(m_local, [&](const Local& local) { return local.candidate.priority == priority; });
}

bool IceAgent::add_remote(const IceCandidate& candidate, u32 component) noexcept
{
    ++m_revision;
    IceFoundation foundation;
    if (!m_ready || m_remote_ended || component != 1U || candidate.priority == 0U || candidate.priority > 0x7FFFFFFFU ||
        !usable(candidate.address) || !foundation.assign(candidate.foundation.span()))
    {
        return false;
    }
    const isize known = find_remote(candidate.address);
    if (known >= 0)
    {
        Remote& remote = m_remote[static_cast<usize>(known)];
        if (!remote.learnt)
        {
            return false;
        }
        // RFC 8838 section 11 item 4.A: the signalled candidate replaces the learnt one, its priority its pairs'.
        remote.candidate = candidate;
        remote.learnt = false;
        pair_remote(static_cast<usize>(known));
        return true;
    }
    if (m_remote.full())
    {
        return false;
    }
    m_remote.push_back(Remote{candidate, false});
    pair_remote(m_remote.size() - 1U);
    return true;
}

void IceAgent::pair_up(usize local, usize remote) noexcept
{
    // A lite agent keeps no checklist (sections 2.5 and 6.2): its pair comes from a nomination or from section 8.2.
    if (m_config.lite)
    {
        return;
    }
    // A concealed base and the peer-reflexive candidates learnt on either side are never paired by themselves
    // (sections 7.2.5.3.1 and 7.3.1.3); a server-reflexive candidate is replaced by its base (section 6.1.2.4).
    const Local& candidate = m_local[local];
    const isize base = find_base(candidate.base); // none once the base is lost
    if (base >= 0 && !candidate.conceal && candidate.candidate.type != IceCandidateType::PeerReflexive &&
        !m_remote[remote].learnt)
    {
        static_cast<void>(insert_pair(static_cast<usize>(base), remote, candidate.candidate.priority));
    }
}

void IceAgent::pair_local(usize local) noexcept
{
    for (usize remote = 0U; remote < m_remote.size(); ++remote)
    {
        pair_up(local, remote);
    }
}

void IceAgent::pair_remote(usize remote) noexcept
{
    for (usize local = 0U; local < m_local.size(); ++local)
    {
        pair_up(local, remote);
    }
}

isize IceAgent::insert_pair(usize local, usize remote, u32 local_priority) noexcept
{
    if (m_state != IceState::Running || !pairable(m_local[local].candidate.address, m_remote[remote].candidate.address))
    {
        return -1;
    }
    const isize existing = find_pair(local, remote);
    if (existing >= 0)
    {
        // RFC 8838 sections 10 and 11: pruned against a Waiting or Frozen pair only; a check in flight or ended
        // keeps its pair.
        Pair& pair = m_pairs[static_cast<usize>(existing)];
        if ((pair.state == IcePairState::Frozen || pair.state == IcePairState::Waiting) &&
            local_priority > pair.local_priority)
        {
            pair.local_priority = local_priority;
        }
        return -1;
    }
    Pair fresh;
    fresh.local = static_cast<u8>(local);
    fresh.remote = static_cast<u8>(remote);
    fresh.local_priority = local_priority;
    const u64 priority = pair_priority(fresh);
    usize slot = m_pairs.size();
    if (m_pairs.size() >= m_config.max_pairs)
    {
        // RFC 8838 item 6: a Failed pair makes room, else a lower-priority one not yet checked.
        isize victim = -1;
        for (usize index = 0U; index < m_pairs.size(); ++index)
        {
            const Pair& pair = m_pairs[index];
            if (pair.state == IcePairState::Failed && !pair.checks[0].active && !pair.checks[1].active &&
                (victim < 0 || m_pairs[static_cast<usize>(victim)].state != IcePairState::Failed ||
                 pair_priority(pair) < pair_priority(m_pairs[static_cast<usize>(victim)])))
            {
                victim = static_cast<isize>(index);
            }
        }
        if (victim < 0)
        {
            for (usize index = 0U; index < m_pairs.size(); ++index)
            {
                const Pair& pair = m_pairs[index];
                if ((pair.state == IcePairState::Frozen || pair.state == IcePairState::Waiting) && pair.queued == 0U &&
                    pair_priority(pair) < priority &&
                    (victim < 0 || pair_priority(pair) < pair_priority(m_pairs[static_cast<usize>(victim)])))
                {
                    victim = static_cast<isize>(index);
                }
            }
        }
        if (victim < 0)
        {
            return -1;
        }
        slot = static_cast<usize>(victim);
    }
    // RFC 8838 section 12: Waiting when a pair of its foundation succeeded or it heads its foundation; else Frozen.
    bool heads = true;
    bool succeeded = false;
    for (usize index = 0U; index < m_pairs.size(); ++index)
    {
        const Pair& pair = m_pairs[index];
        if (index != slot && !pair.removed && same_foundation(pair, fresh))
        {
            succeeded = succeeded || pair.state == IcePairState::Succeeded;
            heads = heads && pair_priority(pair) < priority;
        }
    }
    fresh.state = (heads || succeeded) ? IcePairState::Waiting : IcePairState::Frozen;
    if (slot == m_pairs.size())
    {
        m_pairs.push_back(fresh);
    }
    else
    {
        m_pairs[slot] = fresh;
    }
    return static_cast<isize>(slot);
}

void IceAgent::enqueue(Pair& pair) noexcept
{
    if (pair.queued == 0U)
    {
        pair.queued = ++m_queue_order;
    }
}

// ---- Receiving ----

IceTransmit IceAgent::on_datagram(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram,
                                  u64 now_ns, cont::Span<u8> out) noexcept
{
    ++m_revision;
    IceTransmit reply;
    StunMessage message;
    if (!m_ready || message.parse(datagram) != StunRefusal::None || message.method() != iana::kStunMethodBinding)
    {
        return reply;
    }
    if (message.klass() == StunClass::Request)
    {
        on_request(base, source, datagram, now_ns, out, reply);
    }
    else if (message.klass() == StunClass::Success || message.klass() == StunClass::Error)
    {
        on_response(base, source, message, now_ns);
    }
    update_state(now_ns);
    return reply;
}

void IceAgent::on_request(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram, u64 now_ns,
                          cont::Span<u8> out, IceTransmit& reply) noexcept
{
    StunServerConfig server;
    server.software = m_config.software;
    server.credentials = &m_credentials;
    server.understood = kIceUnderstood;
    server.fingerprint = true;
    StunBindingRequest request;
    const isize local = find_base(base);
    if (local < 0 || m_state == IceState::Failed || !stun_judge_binding(datagram, server, request))
    {
        return;
    }
    // Section 8.3.1: three seconds after completion only the selected pair's base still answers.
    if (m_state == IceState::Completed && now_ns >= m_completed_ns + m_config.timers.release_ns)
    {
        Endpoint selected_base;
        Endpoint selected_remote;
        if (!selected(selected_base, selected_remote) || !(selected_base == base))
        {
            return;
        }
    }
    u16 usage_error = 0U;
    u32 priority = 0U;
    u64 controlling = 0U;
    u64 controlled = 0U;
    const bool is_controlling = read_u64(request.message, iana::kStunAttributeIceControlling, controlling);
    const bool is_controlled = read_u64(request.message, iana::kStunAttributeIceControlled, controlled);
    if (request.error == 0U)
    {
        // Sections 7.1.1 and 7.1.3: PRIORITY and exactly one role attribute.
        if (!read_u32(request.message, iana::kStunAttributePriority, priority) || priority == 0U ||
            is_controlling == is_controlled)
        {
            usage_error = iana::kStunErrorBadRequest;
        }
        else if (!m_config.lite && m_role == IceRole::Controlling && is_controlling)
        {
            // Section 7.3.1.1 (a full agent's: a lite one keeps the role section 6.1.1 gave it): the larger tiebreaker
            // keeps the controlling role, which an agent facing a lite peer never gives up (section 6.1.1).
            if (m_config.peer_lite || m_tiebreaker >= controlling)
            {
                usage_error = iana::kStunErrorRoleConflict;
            }
            else
            {
                switch_role(IceRole::Controlled);
            }
        }
        else if (!m_config.lite && m_role == IceRole::Controlled && is_controlled)
        {
            if (m_tiebreaker >= controlled)
            {
                switch_role(IceRole::Controlling);
            }
            else
            {
                usage_error = iana::kStunErrorRoleConflict;
            }
        }
    }
    reply.from = base;
    reply.to = source;
    reply.bytes = stun_write_binding_answer(request, source, usage_error, server, out);
    if (request.error != 0U || usage_error != 0U)
    {
        return;
    }
    // A request of another session (another remote fragment: forking, decision S81.1) is answered and nothing more.
    const cont::ConstSpan<u8> remote_fragment =
        request.username.subspan(sizeof(m_ufrag) + 1U, request.username.size() - sizeof(m_ufrag) - 1U);
    if (m_remote_ufrag_size != 0U && (remote_fragment.size() != m_remote_ufrag_size ||
                                      std::memcmp(remote_fragment.data(), m_remote_ufrag, m_remote_ufrag_size) != 0))
    {
        return;
    }
    if (m_config.lite)
    {
        on_lite_request(static_cast<usize>(local), source, request, priority, is_controlling, now_ns);
        return;
    }
    StunAttribute attribute;
    const bool use_candidate = request.message.find(iana::kStunAttributeUseCandidate, attribute);
    const isize remote = learn_remote(source, priority);
    if (remote < 0)
    {
        return;
    }
    // Section 7.3.1.4: the pair the request came over.
    isize index = find_pair(static_cast<usize>(local), static_cast<usize>(remote));
    if (index < 0)
    {
        index = insert_pair(static_cast<usize>(local), static_cast<usize>(remote),
                            m_local[static_cast<usize>(local)].candidate.priority);
        if (index < 0)
        {
            return;
        }
    }
    Pair& pair = m_pairs[static_cast<usize>(index)];
    if (m_state == IceState::Running && !pair.removed && pair.state != IcePairState::Succeeded)
    {
        if (pair.state == IcePairState::InProgress && pair.checks[0].active)
        {
            // Cancelled: no more retransmissions, its answer still taken until its schedule ends.
            pair.checks[1] = pair.checks[0];
            pair.checks[1].transaction.cancel();
            pair.checks[0].active = false;
        }
        pair.state = IcePairState::Waiting;
        enqueue(pair);
    }
    // Section 7.3.1.5, and 8.1.1 for a peer that nominates more than once (RFC 5245's aggressive nomination).
    if (!use_candidate || m_role != IceRole::Controlled)
    {
        return;
    }
    if (pair.state != IcePairState::Succeeded)
    {
        pair.peer_nominated = true;
        return;
    }
    for (Valid& valid : m_valid)
    {
        if (valid.pair == index)
        {
            valid.nominated = true;
        }
    }
    if (m_state == IceState::Completed)
    {
        complete(now_ns);
    }
}

isize IceAgent::learn_remote(const Endpoint& source, u32 priority) noexcept
{
    const isize known = find_remote(source);
    if (known >= 0)
    {
        return known;
    }
    if (m_state != IceState::Running || m_remote.full())
    {
        return -1;
    }
    // Section 7.3.1.3: a peer-reflexive remote candidate, its foundation unlike any signalled one ('~' is no ice-char).
    Remote learnt;
    learnt.candidate.type = IceCandidateType::PeerReflexive;
    learnt.candidate.address = source;
    learnt.candidate.priority = priority;
    decimal_foundation(learnt.candidate.foundation, ++m_remote_learnt, '~');
    learnt.learnt = true;
    m_remote.push_back(learnt);
    return static_cast<isize>(m_remote.size() - 1U);
}

void IceAgent::on_lite_request(usize local, const Endpoint& source, const StunBindingRequest& request, u32 priority,
                               bool controlling, u64 now_ns) noexcept
{
    if (m_state == IceState::Completed)
    {
        // Decision S90.3: the peer's requests on the selected pair (its consent checks) keep this agent's consent,
        // and one after the expiry restores nothing (RFC 7675 section 5.1). A nomination of another pair changes
        // nothing (decision S90.2).
        Valid& valid = m_valid[static_cast<usize>(m_selected)];
        if (valid.local != local || !(m_remote[valid.remote].candidate.address == source))
        {
            return;
        }
        if (now_ns >= valid.answered_ns + m_config.timers.consent_expiry_ns)
        {
            fail(IceFailure::ConsentExpired);
            return;
        }
        valid.answered_ns = now_ns;
        return;
    }
    // Section 7.3.2: an accepted request with USE-CANDIDATE, which only a controlling peer sends (section 7.1.2).
    StunAttribute attribute;
    if (!controlling || m_role != IceRole::Controlled ||
        !request.message.find(iana::kStunAttributeUseCandidate, attribute))
    {
        return;
    }
    const isize remote = learn_remote(source, priority);
    if (remote >= 0)
    {
        static_cast<void>(select_lite(local, static_cast<usize>(remote), now_ns));
    }
}

bool IceAgent::select_lite(usize local, usize remote, u64 now_ns) noexcept
{
    isize index = find_pair(local, remote);
    if (index < 0)
    {
        if (m_pairs.full())
        {
            return false;
        }
        Pair pair;
        pair.local = static_cast<u8>(local);
        pair.remote = static_cast<u8>(remote);
        pair.local_priority = m_local[local].candidate.priority;
        m_pairs.push_back(pair);
        index = static_cast<isize>(m_pairs.size() - 1U);
    }
    m_pairs[static_cast<usize>(index)].state = IcePairState::Succeeded;
    // A lite agent's valid list holds one pair (RFC 8839 section 4.4.1.3), nominated (section 7.3.2).
    m_valid.clear();
    m_valid.push_back(Valid{static_cast<u8>(local), static_cast<u8>(remote), static_cast<u8>(index), true, now_ns});
    m_first_valid_ns = now_ns;
    complete(now_ns);
    return true;
}

void IceAgent::conclude_lite(u64 now_ns) noexcept
{
    // Section 8.2: the pairs of one family (one component, one transport); one is the valid pair, of several the
    // controlling agent selects by RFC 6724 and the controlled one waits for its updated candidates (conclude()).
    isize best_local = -1;
    isize best_remote = -1;
    usize count = 0U;
    for (usize local = 0U; local < m_local.size(); ++local)
    {
        if (m_local[local].lost || m_local[local].conceal)
        {
            continue;
        }
        for (usize remote = 0U; remote < m_remote.size(); ++remote)
        {
            const Endpoint& here = m_local[local].candidate.address;
            const Endpoint& there = m_remote[remote].candidate.address;
            if (!pairable(here, there))
            {
                continue;
            }
            ++count;
            if (best_local < 0 ||
                rfc6724_before(here.address, there.address,
                               m_local[static_cast<usize>(best_local)].candidate.address.address,
                               m_remote[static_cast<usize>(best_remote)].candidate.address.address))
            {
                best_local = static_cast<isize>(local);
                best_remote = static_cast<isize>(remote);
            }
        }
    }
    if (count == 0U)
    {
        fail(IceFailure::NoPath);
    }
    else if (count == 1U || m_role == IceRole::Controlling)
    {
        static_cast<void>(select_lite(static_cast<usize>(best_local), static_cast<usize>(best_remote), now_ns));
    }
}

bool IceAgent::conclude(const Endpoint& local, const Endpoint& remote, u64 now_ns) noexcept
{
    ++m_revision;
    if (!m_ready || !m_config.lite || !m_config.peer_lite || m_state == IceState::Failed)
    {
        return false;
    }
    const isize here = find_local(local);
    const isize there = find_remote(remote);
    if (here < 0 || there < 0 || m_local[static_cast<usize>(here)].lost || !pairable(local, remote))
    {
        return false;
    }
    m_role = IceRole::Controlled;
    return select_lite(static_cast<usize>(here), static_cast<usize>(there), now_ns);
}

void IceAgent::on_response(const Endpoint& base, const Endpoint& source, const StunMessage& response,
                           u64 now_ns) noexcept
{
    for (usize index = 0U; index < m_pairs.size(); ++index)
    {
        for (usize slot = 0U; slot < 2U; ++slot)
        {
            Check& check = m_pairs[index].checks[slot];
            if (check.active && check.transaction.matches(response))
            {
                const StunReply reply = m_client.on_response(check.attempt, check.transaction, response, now_ns);
                on_check_answer(index, slot, base, source, response, reply, now_ns);
                return;
            }
        }
    }
    for (Check& check : m_consent)
    {
        if (check.active && check.transaction.matches(response))
        {
            const StunReply reply = m_client.on_response(check.attempt, check.transaction, response, now_ns);
            if (reply.kind == StunReplyKind::Accepted || reply.kind == StunReplyKind::Failed)
            {
                check.active = false;
                on_consent_answer(base, source, reply, now_ns);
            }
            return;
        }
    }
}

bool IceAgent::awaits(const StunMessage& response) const noexcept
{
    const auto answers = [&response](const Check& check)
    { return check.active && check.transaction.matches(response); };
    const auto pair_answers = [&answers](const Pair& pair) { return std::ranges::any_of(pair.checks, answers); };
    return std::ranges::any_of(m_pairs, pair_answers) || std::ranges::any_of(m_consent, answers);
}

void IceAgent::on_check_answer(usize index, usize slot, const Endpoint& base, const Endpoint& source,
                               const StunMessage& response, const StunReply& reply, u64 now_ns) noexcept
{
    Pair& pair = m_pairs[index];
    Check& check = pair.checks[slot];
    if (reply.kind == StunReplyKind::Ignored || reply.kind == StunReplyKind::Discarded)
    {
        return;
    }
    if (reply.kind == StunReplyKind::Retry)
    {
        check.resend = slot == 0U; // section 6.3.4: a 5xx's request again, in a new transaction
        check.active = check.resend;
        return;
    }
    check.active = false;
    if (reply.kind == StunReplyKind::Failed)
    {
        if (slot != 0U || check.transaction.cancelled())
        {
            return; // a cancelled check fails nothing: its pair's new check, or completion, decided
        }
        // Facing a lite peer this agent keeps the controlling role (section 6.1.1): a 487 fails the pair.
        if (reply.failure == StunFailure::Rejected && reply.error == iana::kStunErrorRoleConflict &&
            !m_config.peer_lite)
        {
            // Section 7.2.5.1: take the role the request did not claim, a new tiebreaker, and check the pair again.
            switch_role(check.controlling ? IceRole::Controlled : IceRole::Controlling);
            m_tiebreaker = draw_u64();
            if (pair.state != IcePairState::Succeeded)
            {
                pair.state = IcePairState::Waiting;
            }
            if (pair.state != IcePairState::Succeeded || pair.nominate)
            {
                enqueue(pair);
            }
            return;
        }
        fail_pair(index, check);
        return;
    }
    // Section 7.2.5.2.1: the answer comes from where the request went, to where it came from.
    Endpoint mapped;
    const Local& local = m_local[pair.local];
    if (!(source == m_remote[pair.remote].candidate.address) || !(base == local.candidate.address) ||
        !stun_binding_address(response, {}, mapped))
    {
        fail_pair(index, check);
        return;
    }
    on_success(index, check, mapped, now_ns);
}

void IceAgent::on_success(usize index, const Check& check, const Endpoint& mapped, u64 now_ns) noexcept
{
    // Section 7.2.5.3.1: a mapped address no local candidate has is a peer-reflexive candidate on the pair's base.
    isize local = find_local(mapped);
    if (local < 0)
    {
        if (m_local.full())
        {
            fail_pair(index, check);
            return;
        }
        const Local& base = m_local[m_pairs[index].local];
        Local learnt;
        learnt.candidate.type = IceCandidateType::PeerReflexive;
        learnt.candidate.address = mapped;
        learnt.candidate.priority = check.priority;
        learnt.base = base.candidate.address;
        learnt.local_preference = base.local_preference;
        foundation_of(learnt);
        m_local.push_back(learnt);
        local = static_cast<isize>(m_local.size() - 1U);
    }
    Pair& pair = m_pairs[index];
    // Section 7.2.5.3.2: the valid pair is the mapped candidate with the remote one; when it is a checklist pair, that
    // pair succeeds too (7.2.5.3.3).
    const isize listed = find_pair(static_cast<usize>(local), pair.remote);
    isize valid = find_valid(static_cast<usize>(local), pair.remote);
    if (valid < 0)
    {
        if (m_valid.full())
        {
            fail_pair(index, check);
            return;
        }
        Valid fresh;
        fresh.local = static_cast<u8>(local);
        fresh.remote = pair.remote;
        fresh.pair = static_cast<u8>(index);
        m_valid.push_back(fresh);
        valid = static_cast<isize>(m_valid.size() - 1U);
    }
    Valid& entry = m_valid[static_cast<usize>(valid)];
    entry.answered_ns = now_ns;
    pair.state = IcePairState::Succeeded;
    pair.queued = 0U;
    if (listed >= 0)
    {
        m_pairs[static_cast<usize>(listed)].state = IcePairState::Succeeded;
        m_pairs[static_cast<usize>(listed)].queued = 0U;
    }
    for (Pair& other : m_pairs)
    {
        if (other.state == IcePairState::Frozen && same_foundation(other, pair))
        {
            other.state = IcePairState::Waiting;
        }
    }
    // Section 7.2.5.3.4: the nominating check's success, or a controlled agent's check triggered by a nomination.
    if (check.use_candidate || (m_role == IceRole::Controlled && pair.peer_nominated))
    {
        entry.nominated = true;
    }
    if (m_first_valid_ns == kNeverNs)
    {
        m_first_valid_ns = now_ns;
    }
}

void IceAgent::on_consent_answer(const Endpoint& base, const Endpoint& source, const StunReply& reply,
                                 u64 now_ns) noexcept
{
    Endpoint selected_base;
    Endpoint selected_remote;
    if (m_state != IceState::Completed || !selected(selected_base, selected_remote) || !(base == selected_base) ||
        !(source == selected_remote))
    {
        return;
    }
    Valid& valid = m_valid[static_cast<usize>(m_selected)];
    if (now_ns >= valid.answered_ns + m_config.timers.consent_expiry_ns)
    {
        fail(IceFailure::ConsentExpired); // an answer after expiry restores nothing (RFC 7675 section 5.1)
    }
    else if (reply.kind == StunReplyKind::Accepted)
    {
        valid.answered_ns = now_ns;
    }
    else if (reply.failure == StunFailure::Rejected && reply.error == iana::kStunErrorForbidden)
    {
        fail(IceFailure::ConsentRevoked);
    }
}

bool IceAgent::lose_base(const Endpoint& base, u64 now_ns) noexcept
{
    ++m_revision;
    bool any = false;
    for (Local& local : m_local)
    {
        if (local.base == base && !local.lost)
        {
            local.lost = true;
            any = true;
        }
    }
    if (!any)
    {
        return false;
    }
    bool nominated = false;
    for (Pair& pair : m_pairs)
    {
        if (!m_local[pair.local].lost)
        {
            continue;
        }
        nominated = nominated || pair.nominate || pair.peer_nominated;
        for (Check& check : pair.checks)
        {
            if (check.active)
            {
                check.transaction.cancel();
                check.active = false;
            }
        }
        pair.state = IcePairState::Failed;
        pair.queued = 0U;
    }
    // The valid pairs on it leave the list; the selected one's identity is kept across the removals.
    const bool completed = m_state == IceState::Completed;
    const Valid kept = completed ? m_valid[static_cast<usize>(m_selected)] : Valid{};
    bool selected_lost = false;
    for (usize index = m_valid.size(); index != 0U; --index)
    {
        const Valid& valid = m_valid[index - 1U];
        if (m_local[valid.local].lost)
        {
            selected_lost = selected_lost || (completed && static_cast<isize>(index - 1U) == m_selected);
            nominated = nominated || valid.nominated;
            m_valid.swap_remove(index - 1U);
        }
    }
    if (selected_lost || (m_state == IceState::Running && nominated))
    {
        fail(IceFailure::BaseLost);
        return true;
    }
    if (completed)
    {
        m_selected = find_valid(kept.local, kept.remote);
        return true;
    }
    m_first_valid_ns = m_valid.empty() ? kNeverNs : m_first_valid_ns;
    update_state(now_ns);
    return true;
}

void IceAgent::fail_pair(usize index, const Check& check) noexcept
{
    Pair& pair = m_pairs[index];
    const bool nominating = check.use_candidate || (m_role == IceRole::Controlled && pair.peer_nominated);
    pair.state = IcePairState::Failed;
    pair.queued = 0U;
    pair.checks[0].active = false;
    if (!nominating)
    {
        return;
    }
    // Section 7.2.5.3.4: a failed nomination leaves the valid list and fails the checklist.
    for (usize valid = m_valid.size(); valid != 0U; --valid)
    {
        if (m_valid[valid - 1U].pair == index)
        {
            m_valid.swap_remove(valid - 1U);
        }
    }
    fail(IceFailure::Nomination);
}

void IceAgent::switch_role(IceRole role) noexcept
{
    if (m_role == role)
    {
        return;
    }
    m_role = role;
    // Pair priorities follow the role (they are computed from it). A controlled agent nominates nothing.
    if (role == IceRole::Controlled)
    {
        m_nominating = false;
        for (Pair& pair : m_pairs)
        {
            pair.nominate = false;
        }
    }
}

// ---- Sending ----

cont::ConstSpan<u8> IceAgent::write_check(Check& check, cont::Span<u8> out) noexcept
{
    StunWriter writer(out, iana::kStunMethodBinding, StunClass::Request, check.transaction.id());
    u8 priority[4];
    u8 tiebreaker[8];
    wire_store<u32>(priority, 0U, check.priority);
    wire_store<u64>(tiebreaker, 0U, check.tiebreaker);
    static_cast<void>(writer.add(iana::kStunAttributePriority, priority));
    if (check.use_candidate)
    {
        static_cast<void>(writer.add(iana::kStunAttributeUseCandidate, {}));
    }
    static_cast<void>(writer.add(
        check.controlling ? iana::kStunAttributeIceControlling : iana::kStunAttributeIceControlled, tiebreaker));
    if (!m_client.seal(writer, check.attempt))
    {
        return {};
    }
    return writer.bytes();
}

u64 IceAgent::check_rto() const noexcept
{
    // Section 14.3, without its second factor N (decision S81.5): Ta times the checks waiting and in progress.
    u64 open = 0U;
    for (const Pair& pair : m_pairs)
    {
        if (!pair.removed && (pair.state == IcePairState::Waiting || pair.state == IcePairState::InProgress))
        {
            ++open;
        }
    }
    const u64 rto = m_config.timers.ta_ns * open;
    return (rto > kMinCheckRtoNs) ? rto : kMinCheckRtoNs;
}

bool IceAgent::start_check(Check& check, const Pair& pair, u64 rto_ns, u64 now_ns) noexcept
{
    StunId id;
    if (!draw(id.bytes))
    {
        return false;
    }
    check.transaction.start(id, iana::kStunMethodBinding, false, rto_ns, m_config.timers.stun, now_ns);
    check.priority = ice_priority(IceCandidateType::PeerReflexive, m_local[pair.local].local_preference, 1U);
    check.tiebreaker = m_tiebreaker;
    check.controlling = m_role == IceRole::Controlling;
    check.use_candidate = check.controlling && pair.nominate;
    check.resend = false;
    check.active = true;
    return true;
}

IceTransmit IceAgent::send_check(usize index, u64 now_ns, cont::Span<u8> out) noexcept
{
    IceTransmit transmit;
    if (!m_pacer->claim(now_ns, m_config.timers.ta_ns))
    {
        return transmit; // another loop claimed the host's floor first
    }
    Pair& pair = m_pairs[index];
    if (permission(pair) == IcePermission::Absent)
    {
        // Section 7.2.1: the permission first, in this check's Ta slot; the check goes once it is granted.
        const Local& local = m_local[pair.local];
        if (!m_config.permits->ask(local.base, m_remote[pair.remote].candidate.address.address, now_ns))
        {
            fail_pair(index, pair.checks[0]);
        }
        return transmit;
    }
    const u64 rto = check_rto();
    // A check still in flight here was moved to the other slot and cancelled by the request that queued this one.
    Check& check = pair.checks[0];
    check.attempt = StunAttempt{};
    if (!start_check(check, pair, rto, now_ns))
    {
        check.active = false;
        return transmit;
    }
    pair.queued = 0U;
    if (pair.state != IcePairState::Succeeded)
    {
        pair.state = IcePairState::InProgress;
    }
    transmit.from = m_local[pair.local].candidate.address;
    transmit.to = m_remote[pair.remote].candidate.address;
    transmit.bytes = write_check(check, out);
    return transmit;
}

IcePermission IceAgent::permission(const Pair& pair) const noexcept
{
    const Local& local = m_local[pair.local];
    if (m_config.permits == nullptr || local.candidate.type != IceCandidateType::Relayed)
    {
        return IcePermission::Granted;
    }
    return m_config.permits->permission(local.base, m_remote[pair.remote].candidate.address.address);
}

isize IceAgent::next_check() noexcept
{
    // Section 7.2.1: a pair whose permission was refused fails; one whose permission is in flight waits its answer.
    for (usize index = 0U; index < m_pairs.size(); ++index)
    {
        const Pair& pair = m_pairs[index];
        if (!pair.removed && (pair.queued != 0U || pair.state == IcePairState::Waiting) &&
            permission(pair) == IcePermission::Refused)
        {
            fail_pair(index, pair.checks[0]);
        }
    }
    // Section 6.1.4.2, step 1: the triggered-check queue, first in first out.
    isize best = -1;
    for (usize index = 0U; index < m_pairs.size(); ++index)
    {
        const Pair& pair = m_pairs[index];
        if (pair.queued != 0U && !pair.removed && permission(pair) != IcePermission::Asked &&
            (best < 0 || pair.queued < m_pairs[static_cast<usize>(best)].queued))
        {
            best = static_cast<isize>(index);
        }
    }
    if (best >= 0)
    {
        return best;
    }
    // Step 2: with none Waiting, each foundation with nothing Waiting or In-Progress unfreezes its best Frozen pair.
    bool waiting = false;
    for (const Pair& pair : m_pairs)
    {
        waiting = waiting || (!pair.removed && pair.state == IcePairState::Waiting);
    }
    if (!waiting)
    {
        for (usize index = 0U; index < m_pairs.size(); ++index)
        {
            Pair& candidate = m_pairs[index];
            if (candidate.removed || candidate.state != IcePairState::Frozen)
            {
                continue;
            }
            bool blocked = false;
            for (usize other = 0U; other < m_pairs.size(); ++other)
            {
                const Pair& pair = m_pairs[other];
                if (other != index && !pair.removed && same_foundation(pair, candidate) &&
                    (pair.state == IcePairState::Waiting || pair.state == IcePairState::InProgress ||
                     (pair.state == IcePairState::Frozen && pair_priority(pair) > pair_priority(candidate))))
                {
                    blocked = true;
                }
            }
            if (!blocked)
            {
                candidate.state = IcePairState::Waiting;
            }
        }
    }
    // Step 3: the highest-priority Waiting pair.
    for (usize index = 0U; index < m_pairs.size(); ++index)
    {
        const Pair& pair = m_pairs[index];
        if (!pair.removed && pair.state == IcePairState::Waiting && permission(pair) != IcePermission::Asked &&
            (best < 0 || pair_priority(pair) > pair_priority(m_pairs[static_cast<usize>(best)])))
        {
            best = static_cast<isize>(index);
        }
    }
    return best;
}

bool IceAgent::check_ready() const noexcept
{
    // What next_check() would find: a queued pair, a Waiting one, or a Frozen one step 2 unfreezes; a pair whose
    // permission is in flight waits for its answer, which changes the relay's revision, never for Ta. Step 2 runs only
    // while no pair is Waiting, so a Waiting pair whose permission is in flight leaves nothing ready (found by
    // crd-fuzz-net-ice-host, 2026-12-13: the agent's deadline stayed in the past, its host asking a turn at once).
    bool waiting = false;
    for (const Pair& pair : m_pairs)
    {
        if (!pair.removed && (pair.queued != 0U || pair.state == IcePairState::Waiting) &&
            permission(pair) != IcePermission::Asked)
        {
            return true;
        }
        waiting = waiting || (!pair.removed && pair.state == IcePairState::Waiting);
    }
    for (const Pair& candidate : m_pairs)
    {
        if (waiting || candidate.removed || candidate.state != IcePairState::Frozen)
        {
            continue;
        }
        bool blocked = false;
        for (const Pair& pair : m_pairs)
        {
            blocked = blocked || (&pair != &candidate && !pair.removed && pair.state == IcePairState::InProgress &&
                                  same_foundation(pair, candidate));
        }
        if (!blocked)
        {
            return true;
        }
    }
    return false;
}

bool IceAgent::checkable() const noexcept
{
    return m_ready && m_remote_ufrag_size != 0U && m_state == IceState::Running;
}

u64 IceAgent::consent_period() noexcept
{
    // RFC 7675 section 5.1: 0.8 to 1.2 of the interval, never below 4 s.
    const u64 interval = m_config.timers.consent_interval_ns;
    const u64 low = interval / 5U * 4U;
    const u64 span = interval / 5U * 2U;
    const u64 period = low + ((span != 0U) ? draw_u64() % (span + 1U) : 0U);
    return (period > kMinConsentIntervalNs) ? period : kMinConsentIntervalNs;
}

IceTransmit IceAgent::poll(u64 now_ns, cont::Span<u8> out) noexcept
{
    ++m_revision;
    IceTransmit transmit;
    if (!m_ready || m_state == IceState::Failed)
    {
        return transmit;
    }
    // Retransmissions and ends of the checks in flight.
    for (usize index = 0U; index < m_pairs.size(); ++index)
    {
        Pair& pair = m_pairs[index];
        for (usize slot = 0U; slot < 2U; ++slot)
        {
            Check& check = pair.checks[slot];
            if (!check.active)
            {
                continue;
            }
            if (check.resend)
            {
                // Section 6.3.4's request again is a new transaction: Ta and the host's floor pace it.
                if (!m_pacer->claim(now_ns, m_config.timers.ta_ns))
                {
                    continue;
                }
                if (!start_check(check, pair, check_rto(), now_ns))
                {
                    check.active = false;
                    continue;
                }
                transmit.from = m_local[pair.local].candidate.address;
                transmit.to = m_remote[pair.remote].candidate.address;
                transmit.bytes = write_check(check, out);
                return transmit;
            }
            if (check.transaction.on_timer(now_ns))
            {
                transmit.from = m_local[pair.local].candidate.address;
                transmit.to = m_remote[pair.remote].candidate.address;
                transmit.bytes = write_check(check, out);
                return transmit;
            }
            const StunOutcome outcome = check.transaction.outcome();
            if (outcome == StunOutcome::Pending)
            {
                continue;
            }
            check.active = false;
            if (slot == 0U && outcome != StunOutcome::Cancelled && outcome != StunOutcome::Answered)
            {
                fail_pair(index, check); // section 7.2.5.2.3
                if (m_state == IceState::Failed)
                {
                    return transmit;
                }
            }
        }
    }
    update_state(now_ns);
    if (m_state == IceState::Completed)
    {
        // Two lite agents send nothing, so neither obtains consent (decision S90.4).
        if (m_config.lite && m_config.peer_lite)
        {
            return transmit;
        }
        // RFC 7675: consent lapses 30 s after the last authenticated answer (a lite agent's: the peer's last request,
        // decision S90.3); a single-send request every 4 to 6 s, which a lite agent never sends.
        const Valid& valid = m_valid[static_cast<usize>(m_selected)];
        if (now_ns >= valid.answered_ns + m_config.timers.consent_expiry_ns)
        {
            fail(IceFailure::ConsentExpired);
            return transmit;
        }
        if (m_config.lite)
        {
            return transmit;
        }
        for (Check& check : m_consent)
        {
            if (check.active && !check.transaction.on_timer(now_ns) &&
                check.transaction.outcome() != StunOutcome::Pending)
            {
                check.active = false;
            }
        }
        if (now_ns < m_next_consent_ns || !m_pacer->claim_floor(now_ns))
        {
            return transmit;
        }
        m_next_consent_ns = now_ns + consent_period();
        const Pair& pair = m_pairs[valid.pair];
        Check& check = m_consent[m_consent_next];
        m_consent_next = (m_consent_next + 1U) % kIceConsentChecks;
        StunTimers once = m_config.timers.stun;
        once.requests = 1U;
        once.last_wait = 1U;
        check.attempt = StunAttempt{};
        StunId id;
        if (!draw(id.bytes))
        {
            return transmit;
        }
        check.transaction.start(id, iana::kStunMethodBinding, false, m_config.timers.consent_expiry_ns, once, now_ns);
        check.priority = ice_priority(IceCandidateType::PeerReflexive, m_local[pair.local].local_preference, 1U);
        check.tiebreaker = m_tiebreaker;
        check.controlling = m_role == IceRole::Controlling;
        check.use_candidate = false;
        check.resend = false;
        check.active = true;
        transmit.from = m_local[pair.local].candidate.address;
        transmit.to = m_remote[pair.remote].candidate.address;
        transmit.bytes = write_check(check, out);
        return transmit;
    }
    nominate(now_ns);
    if (checkable() && m_pacer->due(now_ns))
    {
        const isize index = next_check();
        if (index >= 0 && m_state == IceState::Running)
        {
            return send_check(static_cast<usize>(index), now_ns, out);
        }
    }
    return transmit;
}

void IceAgent::nominate(u64 now_ns) noexcept
{
    if (m_role != IceRole::Controlling || m_nominating || m_state != IceState::Running || m_valid.empty())
    {
        return;
    }
    // Section 8.1.1 (decision S81.6): the best valid pair, once no pair above it can still succeed or the wait ends.
    usize best = 0U;
    for (usize index = 1U; index < m_valid.size(); ++index)
    {
        if (valid_priority(m_valid[index]) > valid_priority(m_valid[best]))
        {
            best = index;
        }
    }
    const u64 priority = valid_priority(m_valid[best]);
    bool better_pending = false;
    for (const Pair& pair : m_pairs)
    {
        better_pending = better_pending || (!pair.removed && live(pair.state) && pair_priority(pair) > priority);
    }
    if (better_pending && now_ns < m_first_valid_ns + m_config.timers.nomination_wait_ns)
    {
        return;
    }
    Pair& pair = m_pairs[m_valid[best].pair];
    pair.nominate = true;
    enqueue(pair);
    m_nominating = true;
}

void IceAgent::update_state(u64 now_ns) noexcept
{
    if (m_state != IceState::Running)
    {
        return;
    }
    // A lite agent facing a full one runs until a nomination (section 6.1.1); two lite agents conclude once both
    // sides' candidates are in (section 8.2).
    if (m_config.lite)
    {
        if (m_config.peer_lite && m_local_ended && m_remote_ended)
        {
            conclude_lite(now_ns);
        }
        return;
    }
    for (const Valid& valid : m_valid)
    {
        if (valid.nominated)
        {
            complete(now_ns);
            return;
        }
    }
    // Section 7.2.5.4 with RFC 8838 section 8's two conditions: every pair ended, none valid, and both sides'
    // candidates all in.
    if (!m_local_ended || !m_remote_ended || !m_valid.empty())
    {
        return;
    }
    for (const Pair& pair : m_pairs)
    {
        if (!pair.removed && (live(pair.state) || pair.queued != 0U || pair.checks[0].active))
        {
            return;
        }
    }
    fail(IceFailure::NoPath);
}

void IceAgent::complete(u64 now_ns) noexcept
{
    // Section 8.1.1: of several nominated pairs (an RFC 5245 peer), the highest-priority one.
    isize best = -1;
    for (usize index = 0U; index < m_valid.size(); ++index)
    {
        if (m_valid[index].nominated &&
            (best < 0 || valid_priority(m_valid[index]) > valid_priority(m_valid[static_cast<usize>(best)])))
        {
            best = static_cast<isize>(index);
        }
    }
    m_selected = best;
    if (m_state == IceState::Completed)
    {
        return;
    }
    m_state = IceState::Completed;
    m_completed_ns = now_ns;
    // Section 8.1.2: the other pairs leave the checklist and the queue; checks in flight are cancelled.
    for (Pair& pair : m_pairs)
    {
        if (pair.state != IcePairState::Succeeded)
        {
            pair.removed = true;
        }
        pair.queued = 0U;
        pair.nominate = false;
        if (pair.checks[0].active && pair.state != IcePairState::Succeeded)
        {
            pair.checks[0].transaction.cancel();
        }
    }
    m_next_consent_ns = now_ns + consent_period();
}

void IceAgent::fail(IceFailure failure) noexcept
{
    m_state = IceState::Failed;
    m_failure = failure;
    m_next_consent_ns = kNeverNs;
    for (Pair& pair : m_pairs)
    {
        pair.checks[0].active = false;
        pair.checks[1].active = false;
        pair.queued = 0U;
    }
    for (Check& check : m_consent)
    {
        check.active = false; // RFC 7675: every outstanding consent transaction is discarded
    }
}

u64 IceAgent::deadline_ns() const noexcept
{
    if (!m_ready || m_state == IceState::Failed)
    {
        return kNeverNs;
    }
    u64 deadline = kNeverNs;
    const auto earliest = [&deadline](u64 at) noexcept
    {
        deadline = (at < deadline) ? at : deadline;
    };
    for (const Pair& pair : m_pairs)
    {
        for (const Check& check : pair.checks)
        {
            if (check.active)
            {
                earliest(check.resend ? m_pacer->at() : check.transaction.deadline_ns());
            }
        }
    }
    if (m_state == IceState::Completed && m_config.lite)
    {
        const u64 since = m_valid[static_cast<usize>(m_selected)].answered_ns;
        return m_config.peer_lite ? kNeverNs : since + m_config.timers.consent_expiry_ns;
    }
    if (m_state == IceState::Completed)
    {
        for (const Check& check : m_consent)
        {
            if (check.active)
            {
                earliest(check.transaction.deadline_ns());
            }
        }
        earliest((m_pacer->floor_at() > m_next_consent_ns) ? m_pacer->floor_at() : m_next_consent_ns);
        earliest(m_valid[static_cast<usize>(m_selected)].answered_ns + m_config.timers.consent_expiry_ns);
        return deadline;
    }
    if (m_role == IceRole::Controlling && !m_nominating && m_first_valid_ns != kNeverNs)
    {
        earliest(m_first_valid_ns + m_config.timers.nomination_wait_ns);
    }
    if (checkable() && check_ready())
    {
        earliest(m_pacer->at());
    }
    return deadline;
}

// ---- Inspection ----

bool IceAgent::selected(Endpoint& base, Endpoint& remote) const noexcept
{
    if (m_selected < 0 || m_state != IceState::Completed)
    {
        return false;
    }
    const Valid& valid = m_valid[static_cast<usize>(m_selected)];
    base = m_local[valid.local].base;
    remote = m_remote[valid.remote].candidate.address;
    return true;
}

bool IceAgent::consent(const Endpoint& base, const Endpoint& remote, u64 now_ns) const noexcept
{
    const auto fresh = [&](const Valid& valid)
    {
        return m_local[valid.local].base == base && m_remote[valid.remote].candidate.address == remote &&
               now_ns < valid.answered_ns + m_config.timers.consent_expiry_ns;
    };
    // Section 12.1: any valid pair before a pair is selected, only the selected one after; between two lite agents,
    // which send nothing, the selected pair for the session's life (decision S90.4).
    if (m_state == IceState::Completed)
    {
        const Valid& selected = m_valid[static_cast<usize>(m_selected)];
        if (m_config.lite && m_config.peer_lite)
        {
            return m_local[selected.local].base == base && m_remote[selected.remote].candidate.address == remote;
        }
        return fresh(selected);
    }
    return m_state != IceState::Failed && std::ranges::any_of(m_valid, fresh);
}

bool IceAgent::carries(const Endpoint& base, const Endpoint& remote) const noexcept
{
    const auto runs = [&](usize local, usize peer)
    {
        return m_local[local].base == base && m_remote[peer].candidate.address == remote;
    };
    return std::ranges::any_of(m_pairs, [&](const Pair& pair) { return runs(pair.local, pair.remote); }) ||
           std::ranges::any_of(m_valid, [&](const Valid& valid) { return runs(valid.local, valid.remote); });
}

IcePairInfo IceAgent::pair_info(usize index) const noexcept
{
    const Pair& pair = m_pairs[index];
    IcePairInfo info;
    info.local = m_local[pair.local].candidate;
    info.remote = m_remote[pair.remote].candidate;
    info.state = pair.state;
    info.priority = pair_priority(pair);
    info.removed = pair.removed;
    return info;
}

} // namespace crd::net
