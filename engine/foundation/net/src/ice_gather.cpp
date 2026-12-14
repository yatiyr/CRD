// crd-net -- ICE gathering (NET-REACH; docs/design/network-foundation.md#ice-gathering).

#include <crd/net/ice_gather.hpp>
#include <crd/net/register_ids.hpp>

#include <algorithm>

namespace crd::net
{

namespace
{

constexpr usize kMaxConsidered = 128U; // host addresses ordered at most: the first ones the enumeration gave
constexpr u32 kRanks = 7U;
constexpr u32 kDefaultPrivacyPrefix = 64U; // SLAAC's prefix when the host states none
// RFC 5389 section 12.1: the comprehension-required attributes an RFC 3489 server may put in a Binding response
// (RESPONSE-ADDRESS, SOURCE-ADDRESS, CHANGED-ADDRESS, REFLECTED-FROM), which a client ignores.
constexpr u16 kClassicAttributes[] = {0x0002U, 0x0004U, 0x0005U, 0x000BU};

[[nodiscard]] bool link_local(const IpAddress& address) noexcept
{
    if (address.family == AddressFamily::V4)
    {
        return address.bytes[0] == 169U && address.bytes[1] == 254U;
    }
    return address.bytes[0] == 0xFEU && (address.bytes[1] & 0xC0U) == 0x80U;
}

// Section 5.1.1.1's exclusions, and addresses no candidate can have (multicast, class E, unusable or deprecated).
[[nodiscard]] bool excluded(const HostAddress& host, bool ipv6_only) noexcept
{
    const IpAddress& address = host.address;
    if (host.unusable || host.deprecated || host.link == HostLink::Loopback || address.is_loopback() ||
        address.is_unspecified())
    {
        return true;
    }
    if (address.family == AddressFamily::V4)
    {
        return address.bytes[0] >= 224U;
    }
    if (address.bytes[0] == 0xFFU || (address.bytes[0] == 0xFEU && (address.bytes[1] & 0xC0U) == 0xC0U))
    {
        return true; // multicast, and site-local fec0::/10 (RFC 3879)
    }
    if (address.is_v4_mapped())
    {
        return !ipv6_only;
    }
    for (usize index = 0U; index < 12U; ++index)
    {
        if (address.bytes[index] != 0U)
        {
            return false;
        }
    }
    return true; // IPv4-compatible ::/96 (RFC 4291 section 2.5.5.1)
}

[[nodiscard]] bool global_v6(const HostAddress& host) noexcept
{
    return host.address.family == AddressFamily::V6 && !link_local(host.address) && !host.address.is_v4_mapped();
}

// RFC 7721's table 1: temporary, stable semantically opaque, cryptographically generated and DHCPv6 addresses prevent
// location tracking; IEEE-identifier, static and constant ones allow it. No address's bits tell which, so only what
// the host reports counts (decision S82.4).
[[nodiscard]] bool untrackable(const HostAddress& host) noexcept
{
    return global_v6(host) && (host.temporary || host.stable_privacy);
}

[[nodiscard]] u32 rank(HostLink link) noexcept
{
    switch (link)
    {
        case HostLink::Wired:
            return 0U;
        case HostLink::Wireless:
            return 1U;
        case HostLink::Unknown:
            return 2U;
        case HostLink::Virtual:
            return 3U;
        case HostLink::Tunnel:
            return 4U;
        case HostLink::Cellular:
            return 5U;
        case HostLink::Loopback:
            return 6U;
    }
    return 6U;
}

// Within a family: temporary addresses first (RFC 6724 rule 7), link-local ones last.
[[nodiscard]] u32 order_in_family(const HostAddress& host) noexcept
{
    if (link_local(host.address))
    {
        return 2U;
    }
    return host.temporary ? 0U : 1U;
}

// Appends the addresses of `family` in `rank_wanted`, ordered within the family, to `list`.
void collect(cont::ConstSpan<HostAddress> addresses, const bool* kept, u32 rank_wanted, AddressFamily family, u16* list,
             usize& size) noexcept
{
    for (u32 order = 0U; order < 3U; ++order)
    {
        for (usize index = 0U; index < addresses.size(); ++index)
        {
            const HostAddress& host = addresses[index];
            if (kept[index] && rank(host.link) == rank_wanted && host.address.family == family &&
                order_in_family(host) == order)
            {
                list[size++] = static_cast<u16>(index);
            }
        }
    }
}

[[nodiscard]] bool same_family(const Endpoint& a, const Endpoint& b) noexcept
{
    return a.address.unmapped().family == b.address.unmapped().family;
}

} // namespace

usize ice_host_candidates(cont::ConstSpan<HostAddress> addresses, bool ipv6_only, cont::Span<IceGathered> out) noexcept
{
    const cont::ConstSpan<HostAddress> considered =
        addresses.first((addresses.size() < kMaxConsidered) ? addresses.size() : kMaxConsidered);
    bool kept[kMaxConsidered] = {};
    bool untracked = false;
    for (usize index = 0U; index < considered.size(); ++index)
    {
        kept[index] = !excluded(considered[index], ipv6_only);
        untracked = untracked || (kept[index] && untrackable(considered[index]));
    }
    // RFC 7721's rule (section 5.1.1.1): beside an untrackable address, no trackable one of its interface and prefix,
    // and no IPv6 link-local address at all.
    for (usize index = 0U; index < considered.size(); ++index)
    {
        const HostAddress& host = considered[index];
        if (!kept[index] || host.address.family != AddressFamily::V6)
        {
            continue;
        }
        if (untracked && link_local(host.address))
        {
            kept[index] = false;
            continue;
        }
        for (usize other = 0U; other < considered.size() && global_v6(host) && !untrackable(host); ++other)
        {
            const HostAddress& privacy = considered[other];
            const u32 bits = (privacy.prefix_length != 0U) ? privacy.prefix_length : kDefaultPrivacyPrefix;
            if (kept[other] && untrackable(privacy) && privacy.interface_index == host.interface_index &&
                privacy.address.prefix(bits) == host.address.prefix(bits))
            {
                kept[index] = false;
            }
        }
    }
    // RFC 8421: by interface kind, then IPv6 first with IPv4 intermingled after a head start of
    // Hi = (N_4 + N_6) / N_4 IPv6 addresses per IPv4 one.
    const usize capacity = (out.size() < kIceMaxLocal) ? out.size() : kIceMaxLocal;
    usize written = 0U;
    for (u32 level = 0U; level < kRanks && written < capacity; ++level)
    {
        u16 v6[kMaxConsidered];
        u16 v4[kMaxConsidered];
        usize n6 = 0U;
        usize n4 = 0U;
        collect(considered, kept, level, AddressFamily::V6, v6, n6);
        collect(considered, kept, level, AddressFamily::V4, v4, n4);
        const usize head = (n4 != 0U) ? (n4 + n6) / n4 : n6;
        usize placed6 = 0U;
        usize placed4 = 0U;
        while ((placed6 < n6 || placed4 < n4) && written < capacity)
        {
            const bool take4 = placed4 < n4 && (placed6 == n6 || placed6 >= head * (placed4 + 1U));
            const HostAddress& host = considered[take4 ? v4[placed4++] : v6[placed6++]];
            IceGathered& candidate = out[written];
            candidate = IceGathered{};
            candidate.type = IceCandidateType::Host;
            candidate.address = Endpoint{host.address, 0U};
            candidate.base = candidate.address;
            candidate.local_preference = static_cast<u16>(65535U - written * kIceHostPreferenceStride);
            ++written;
        }
    }
    return written;
}

// ---- IceGatherer ----

IceGatherer::IceGatherer(const IceGatherConfig& config) noexcept
    : m_config(config), m_client(
                            []
                            {
                                StunClientConfig client;
                                client.understood = cont::ConstSpan<u16>(kClassicAttributes);
                                return client;
                            }())
{
    m_pacer = (config.pacer != nullptr) ? config.pacer : &m_own_pacer;
    m_ready = m_entropy.init(config.entropy_seed);
    for (const Endpoint& server : config.servers)
    {
        if (!m_servers.full())
        {
            m_servers.push_back(server);
        }
    }
}

isize IceGatherer::find_base(const Endpoint& address) const noexcept
{
    for (usize index = 0U; index < m_bases.size(); ++index)
    {
        if (m_bases[index].address == address)
        {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

bool IceGatherer::add_base(const IceGathered& host) noexcept
{
    ++m_revision;
    if (host.type != IceCandidateType::Host || host.address.port == 0U || !(host.address == host.base) ||
        find_base(host.address) >= 0 || m_bases.full() || m_stopped)
    {
        return false;
    }
    const u8 base_slot = static_cast<u8>(m_bases.size());
    m_bases.push_back(Base{host.address, host.local_preference});
    for (usize slot = 0U; slot < m_config.servers.size() && slot < m_servers.size(); ++slot)
    {
        if (same_family(host.address, m_servers[slot]) && !m_bindings.full())
        {
            Binding binding;
            binding.base = host.address;
            binding.server = m_servers[slot];
            binding.base_slot = base_slot;
            binding.server_slot = static_cast<u8>(slot);
            m_bindings.push_back(binding);
        }
    }
    return true;
}

bool IceGatherer::add_binding(const Endpoint& base, const Endpoint& server) noexcept
{
    ++m_revision;
    const isize base_slot = find_base(base);
    if (base_slot < 0 || m_bases[static_cast<usize>(base_slot)].lost || m_stopped || m_bindings.full() ||
        !same_family(base, server) || server.port == 0U || server.address.is_unspecified())
    {
        return false;
    }
    isize server_slot = -1;
    for (usize slot = 0U; slot < m_servers.size(); ++slot)
    {
        server_slot = (server_slot < 0 && m_servers[slot] == server) ? static_cast<isize>(slot) : server_slot;
    }
    for (const Binding& binding : m_bindings)
    {
        if (binding.base == base && binding.server == server)
        {
            return false;
        }
    }
    if (server_slot < 0)
    {
        if (m_servers.full())
        {
            return false;
        }
        server_slot = static_cast<isize>(m_servers.size());
        m_servers.push_back(server);
    }
    Binding binding;
    binding.base = base;
    binding.server = server;
    binding.base_slot = static_cast<u8>(base_slot);
    binding.server_slot = static_cast<u8>(server_slot);
    m_bindings.push_back(binding);
    return true;
}

u64 IceGatherer::rto_ns(const Binding& binding, u64 now_ns) const noexcept
{
    // Section 14.3: MAX(500 ms, Ta x the server-reflexive candidates gathered), and never below what the server's own
    // estimate (S80's StunRto, from 500 ms) asks.
    const u64 paced = m_config.ta_ns * m_bindings.size();
    const u64 learnt = m_rto[binding.server_slot].rto_ns(m_config.stun, now_ns);
    return (paced > learnt) ? paced : learnt;
}

IceTransmit IceGatherer::start(Binding& binding, u64 now_ns, cont::Span<u8> out) noexcept
{
    IceTransmit transmit;
    StunId id;
    if (!m_pacer->claim(now_ns, m_config.ta_ns) || !m_entropy.draw(id.bytes))
    {
        return transmit; // another loop claimed the host's floor first, or no entropy
    }
    StunWriter writer(out, iana::kStunMethodBinding, StunClass::Request, id);
    if (!m_client.seal(writer, binding.attempt))
    {
        return transmit;
    }
    binding.transaction.start(id, iana::kStunMethodBinding, false, rto_ns(binding, now_ns), m_config.stun, now_ns);
    binding.phase = Phase::InFlight;
    transmit.from = binding.base;
    transmit.to = binding.server;
    transmit.bytes = writer.bytes();
    return transmit;
}

IceTransmit IceGatherer::poll(u64 now_ns, cont::Span<u8> out) noexcept
{
    ++m_revision;
    IceTransmit transmit;
    if (m_stopped)
    {
        return transmit;
    }
    for (Binding& binding : m_bindings)
    {
        if (binding.phase != Phase::InFlight || now_ns < binding.transaction.deadline_ns())
        {
            continue;
        }
        if (binding.transaction.on_timer(now_ns))
        {
            // A retransmission carries the same request: no attributes, so the same bytes from the same ID.
            StunWriter writer(out, iana::kStunMethodBinding, StunClass::Request, binding.transaction.id());
            if (m_client.seal(writer, binding.attempt))
            {
                transmit.from = binding.base;
                transmit.to = binding.server;
                transmit.bytes = writer.bytes();
                return transmit;
            }
        }
        else if (binding.transaction.outcome() != StunOutcome::Pending)
        {
            m_rto[binding.server_slot].on_transaction(now_ns);
            end_transaction(binding, false, now_ns);
        }
    }
    if (!m_pacer->due(now_ns))
    {
        return transmit;
    }
    // Section 5.1.1.2: one new transaction per Ta, a first request before any refresh, in the order bases and servers
    // were given (their preference).
    for (u32 pass = 0U; pass < 2U; ++pass)
    {
        const bool refresh = pass == 1U;
        for (Binding& binding : m_bindings)
        {
            const bool due = refresh ? (binding.phase == Phase::Refreshed && now_ns >= binding.refresh_at_ns)
                                     : binding.phase == Phase::Due;
            if (due)
            {
                if (refresh)
                {
                    binding.attempt = StunAttempt{};
                }
                return start(binding, now_ns, out);
            }
        }
    }
    return transmit;
}

u64 IceGatherer::deadline_ns() const noexcept
{
    u64 deadline = kNeverNs;
    if (m_stopped)
    {
        return deadline;
    }
    for (const Binding& binding : m_bindings)
    {
        u64 at = kNeverNs;
        if (binding.phase == Phase::InFlight)
        {
            at = binding.transaction.deadline_ns();
        }
        else if (binding.phase == Phase::Due)
        {
            at = m_pacer->at();
        }
        else if (binding.phase == Phase::Refreshed)
        {
            at = (binding.refresh_at_ns > m_pacer->at()) ? binding.refresh_at_ns : m_pacer->at();
        }
        deadline = (at < deadline) ? at : deadline;
    }
    return deadline;
}

void IceGatherer::end_transaction(Binding& binding, bool answered, u64 now_ns) noexcept
{
    binding.first_ended = true;
    // A binding once answered keeps being refreshed through a server's silence; one never answered is given up.
    if (answered || binding.mapped_known)
    {
        binding.phase = Phase::Refreshed;
        binding.refresh_at_ns = now_ns + m_config.refresh_ns;
    }
    else
    {
        binding.phase = Phase::Ended;
    }
}

bool IceGatherer::report(u8 base_slot, u8 server_slot, u32 mapping, const Endpoint& mapped,
                         IceGathered& out) const noexcept
{
    if (mapping >= kIceMaxMappings)
    {
        return false;
    }
    const Base& base = m_bases[base_slot];
    out = IceGathered{};
    out.type = IceCandidateType::ServerReflexive;
    out.address = mapped;
    out.base = base.address;
    out.server = m_servers[server_slot];
    // Decision S82.3: below the base's own, by server and then by the mappings that server reported.
    const u32 below = 1U + server_slot + static_cast<u32>(kIceMaxServers) * mapping;
    out.local_preference = static_cast<u16>((base.local_preference > below) ? base.local_preference - below : 0U);
    return true;
}

IceGatherResult IceGatherer::on_datagram(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram,
                                         u64 now_ns, IceGathered& out) noexcept
{
    ++m_revision;
    StunMessage message;
    if (m_stopped || message.parse(datagram) != StunRefusal::None ||
        (message.klass() != StunClass::Success && message.klass() != StunClass::Error))
    {
        return IceGatherResult::Ignored;
    }
    Binding* found = nullptr;
    for (Binding& binding : m_bindings)
    {
        if (binding.phase == Phase::InFlight && binding.transaction.matches(message))
        {
            found = &binding;
            break;
        }
    }
    if (found == nullptr)
    {
        return IceGatherResult::Ignored;
    }
    Binding& binding = *found;
    // The transaction's ID, but not from where its request went: a forgery, dropped.
    if (!(binding.base == base) || !(binding.server == source))
    {
        return IceGatherResult::Taken;
    }
    const StunReply reply = m_client.on_response(binding.attempt, binding.transaction, message, now_ns);
    if (reply.rtt_ns != 0U)
    {
        m_rto[binding.server_slot].on_sample(reply.rtt_ns, now_ns);
    }
    else if (reply.kind == StunReplyKind::Accepted || reply.kind == StunReplyKind::Retry ||
             reply.kind == StunReplyKind::Failed)
    {
        m_rto[binding.server_slot].on_transaction(now_ns);
    }
    if (reply.kind == StunReplyKind::Retry)
    {
        binding.phase = Phase::Due; // section 5.1.1.2: a retry is a new transaction, paced by Ta
        return IceGatherResult::Taken;
    }
    if (reply.kind == StunReplyKind::Failed)
    {
        end_transaction(binding, false, now_ns);
        return IceGatherResult::Taken;
    }
    if (reply.kind != StunReplyKind::Accepted)
    {
        return IceGatherResult::Taken;
    }
    // RFC 5389 section 12.1: XOR-MAPPED-ADDRESS, or a classic server's MAPPED-ADDRESS.
    Endpoint mapped;
    StunAttribute attribute;
    const bool read = (message.find(iana::kStunAttributeXorMappedAddress, attribute) &&
                       stun_read_address(message, attribute, true, mapped)) ||
                      (!message.find(iana::kStunAttributeXorMappedAddress, attribute) &&
                       message.find(iana::kStunAttributeMappedAddress, attribute) &&
                       stun_read_address(message, attribute, false, mapped));
    if (!read || mapped.port == 0U || mapped.address.is_unspecified())
    {
        end_transaction(binding, false, now_ns);
        return IceGatherResult::Taken;
    }
    if (mapped == binding.base)
    {
        binding.first_ended = true;
        binding.phase = Phase::Ended; // no NAT: the host candidate is the path, and nothing needs keeping alive
        return IceGatherResult::Taken;
    }
    const bool fresh = !binding.mapped_known || !(mapped == binding.mapped);
    const bool reported = fresh && report(binding.base_slot, binding.server_slot, binding.mappings, mapped, out);
    binding.mappings = static_cast<u8>(binding.mappings + ((fresh && binding.mappings < kIceMaxMappings) ? 1U : 0U));
    binding.mapped = mapped;
    binding.mapped_known = true;
    end_transaction(binding, true, now_ns);
    return reported ? IceGatherResult::Candidate : IceGatherResult::Taken;
}

bool IceGatherer::on_observed_address(const Endpoint& base, const Endpoint& peer, const Endpoint& observed,
                                      IceGathered& out) noexcept
{
    ++m_revision;
    const isize base_slot = find_base(base);
    if (base_slot < 0 || m_bases[static_cast<usize>(base_slot)].lost || m_stopped || observed == base ||
        observed.port == 0U || observed.address.is_unspecified())
    {
        return false;
    }
    isize server_slot = -1;
    for (usize slot = m_config.servers.size(); slot < m_servers.size(); ++slot)
    {
        server_slot = (m_servers[slot] == peer) ? static_cast<isize>(slot) : server_slot;
    }
    if (server_slot < 0)
    {
        if (m_servers.full())
        {
            return false;
        }
        server_slot = static_cast<isize>(m_servers.size());
        m_servers.push_back(peer);
    }
    u32 mappings = 0U;
    for (const Observed& seen : m_observed)
    {
        if (seen.base_slot == base_slot && seen.server_slot == server_slot)
        {
            if (seen.mapped == observed)
            {
                return false;
            }
            ++mappings;
        }
    }
    if (m_observed.full() || !report(static_cast<u8>(base_slot), static_cast<u8>(server_slot), mappings, observed, out))
    {
        return false;
    }
    m_observed.push_back(Observed{static_cast<u8>(base_slot), static_cast<u8>(server_slot), observed});
    return true;
}

bool IceGatherer::lose_base(const Endpoint& base) noexcept
{
    ++m_revision;
    const isize slot = find_base(base);
    if (slot < 0 || m_bases[static_cast<usize>(slot)].lost)
    {
        return false;
    }
    m_bases[static_cast<usize>(slot)].lost = true;
    for (Binding& binding : m_bindings)
    {
        if (binding.base_slot == static_cast<u8>(slot))
        {
            binding.phase = Phase::Ended;
            binding.first_ended = true;
        }
    }
    return true;
}

bool IceGatherer::done() const noexcept
{
    return std::ranges::all_of(m_bindings, [](const Binding& binding) { return binding.first_ended; });
}

void IceGatherer::stop() noexcept
{
    ++m_revision;
    m_stopped = true;
    for (Binding& binding : m_bindings)
    {
        binding.phase = Phase::Ended;
    }
}

} // namespace crd::net
