// crd-net -- ICE's relayed candidates (docs/design/network-foundation.md#ice-relay).

#include <crd/memory/construct.hpp>
#include <crd/net/ice_relay.hpp>
#include <crd/net/register_ids.hpp>

#include <algorithm>
#include <cstring>

namespace crd::net
{
namespace
{

constexpr AddressFamily kFamilies[2] = {AddressFamily::V4, AddressFamily::V6}; // a relay's two relayed slots

[[nodiscard]] u32 family_slot(AddressFamily family) noexcept
{
    return (family == AddressFamily::V4) ? 0U : 1U;
}

// Section 5.1.1.2: a host candidate pairs with the TURN servers it can reach, those of its family.
[[nodiscard]] bool same_family(const Endpoint& a, const Endpoint& b) noexcept
{
    return a.address.family == b.address.family;
}

} // namespace

// ---- The clients' output ----

void IceRelay::Output::to_server(u32 socket, const Endpoint& server, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    static_cast<void>(socket);
    relay->m_output.to_server(relay->m_relays[index].base, server, bytes, ecn);
}

void IceRelay::Output::on_data(const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn) noexcept
{
    // Taken back by on_datagram once the client returns: the agent's answer never re-enters the client.
    relay->m_data_seen = true;
    relay->m_data_peer = peer;
    relay->m_data = data;
    relay->m_data_ecn = ecn;
}

void IceRelay::Output::on_state(TurnClientState state) noexcept
{
    relay->on_state(relay->m_relays[index], state);
}

void IceRelay::Output::on_permission(const IpAddress& peer, const TurnError& error) noexcept
{
    Relay& owner = relay->m_relays[index];
    const bool granted = error.code == 0U && error.outcome == StunOutcome::Answered;
    for (Asked& asked : owner.asked)
    {
        if (asked.peer == peer)
        {
            asked.state = granted ? IcePermission::Granted : IcePermission::Refused;
        }
    }
    ++relay->m_revision;
}

// Section 5.1.1.2: a request again after a recoverable error is a new transaction of the session's Ta; every other one
// the client starts (a refresh, a delete, completion's ChannelBind) the host's floor alone (section 14.2), as consent.
bool IceRelay::Output::pace(TurnPace pace, u64 now_ns) noexcept
{
    if (relay->m_claimed)
    {
        relay->m_claimed = false;
        return true;
    }
    return (pace == TurnPace::Retry) ? relay->m_pacer->claim(now_ns, relay->m_config.ta_ns)
                                     : relay->m_pacer->claim_floor(now_ns);
}

u64 IceRelay::Output::pace_at_ns(TurnPace pace) const noexcept
{
    return (pace == TurnPace::Retry) ? relay->m_pacer->at() : relay->m_pacer->floor_at();
}

// ---- The relay ----

IceRelay::IceRelay(const IceRelayConfig& config, IceRelayOutput& output) noexcept : m_config(config), m_output(output)
{
    m_pacer = (config.pacer != nullptr) ? config.pacer : &m_own_pacer;
    m_ready = config.allocator != nullptr && config.servers.size() <= kIceMaxServers;
}

IceRelay::~IceRelay()
{
    for (Relay& relay : m_relays)
    {
        memory::destroy(*m_config.allocator, relay.client);
        memory::deallocate_array(*m_config.allocator, relay.held);
    }
}

bool IceRelay::add_base(const IceGathered& host) noexcept
{
    ++m_revision;
    bool known = false;
    for (const IceGathered& base : m_bases)
    {
        known = known || base.address == host.address;
    }
    if (!m_ready || host.type != IceCandidateType::Host || host.address.port == 0U || !(host.address == host.base) ||
        known || m_bases.full() || m_completed)
    {
        return false;
    }
    m_bases.push_back(host);
    for (usize server = 0U; server < m_config.servers.size(); ++server)
    {
        if (!same_family(host.address, m_config.servers[server].server) || m_relays.full())
        {
            continue;
        }
        m_relays.push_back(Relay{});
        Relay& relay = m_relays.back();
        relay.base = host.address;
        relay.server = static_cast<u8>(server);
        relay.output.relay = this;
        relay.output.index = static_cast<u8>(m_relays.size() - 1U);
        relay.client = memory::construct<TurnClient>(*m_config.allocator, *m_config.allocator, m_config.servers[server],
                                                     relay.output);
        relay.held = memory::try_allocate_array<u8>(*m_config.allocator, kIceMaxHeldBytes);
        if (relay.client == nullptr || !relay.client->ready() || relay.held == nullptr)
        {
            relay.phase = Phase::Ended; // a configuration out of its bounds, or no storage: no candidate from it
            relay.first_ended = true;
        }
    }
    return true;
}

void IceRelay::timers(Relay& relay, u64 now_ns) noexcept
{
    if (relay.phase == Phase::Allocating || relay.phase == Phase::Allocated ||
        (relay.released && relay.client->state() != TurnClientState::Idle))
    {
        relay.due_ns = relay.client->on_timers(now_ns);
    }
    else
    {
        relay.due_ns = kNeverNs;
    }
}

void IceRelay::poll(u64 now_ns) noexcept
{
    ++m_revision;
    if (!m_ready)
    {
        return;
    }
    for (Relay& relay : m_relays)
    {
        if (now_ns >= relay.due_ns)
        {
            timers(relay, now_ns);
        }
        flush(relay, now_ns);
    }
    if (now_ns >= m_release_at_ns)
    {
        // Section 8.3.1: every allocation completion left unselected is deleted; the selected one keeps the remote's
        // permission (and its channel) alone.
        m_release_at_ns = kNeverNs;
        for (usize index = 0U; index < m_relays.size(); ++index)
        {
            Relay& relay = m_relays[index];
            if (static_cast<isize>(index) != m_selected)
            {
                if (relay.phase == Phase::Allocating || relay.phase == Phase::Allocated)
                {
                    relay.released = true;
                    relay.client->release(now_ns);
                    end(relay);
                    timers(relay, now_ns);
                }
                continue;
            }
            for (const Asked& asked : relay.asked)
            {
                if (!(asked.peer == m_selected_peer))
                {
                    relay.client->forget(asked.peer);
                }
            }
        }
    }
    // Section 5.1.1.2: one new Allocate per Ta, sharing the session's budget with gathering and checks.
    for (Relay& relay : m_relays)
    {
        if (relay.phase != Phase::Due)
        {
            continue;
        }
        if (!m_pacer->claim(now_ns, m_config.ta_ns))
        {
            break;
        }
        m_claimed = true;
        const bool started = relay.client->allocate(0U, now_ns) == TurnStart::Started;
        m_claimed = false;
        if (started)
        {
            relay.phase = Phase::Allocating;
            timers(relay, now_ns);
        }
        else
        {
            relay.phase = Phase::Ended;
            relay.first_ended = true;
        }
        break;
    }
}

u64 IceRelay::deadline_ns() const noexcept
{
    u64 deadline = m_release_at_ns;
    for (const Relay& relay : m_relays)
    {
        const u64 at = (relay.phase == Phase::Due) ? m_pacer->at() : relay.due_ns;
        deadline = (at < deadline) ? at : deadline;
    }
    return deadline;
}

IceRelayResult IceRelay::on_datagram(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram,
                                     Ecn ecn, u64 now_ns, IceRelayed& out) noexcept
{
    for (Relay& relay : m_relays)
    {
        if (!(relay.base == base) || relay.client == nullptr || !(m_config.servers[relay.server].server == source) ||
            relay.phase == Phase::Due)
        {
            continue;
        }
        if (relay.phase == Phase::Ended && !relay.released)
        {
            // A late answer to an allocation that ended, or one on a base the host lost: the server's, so taken and
            // never offered to the agent, but not handed to the client, which sends nothing more from there.
            return IceRelayResult::Taken;
        }
        ++m_revision;
        m_data_seen = false;
        relay.client->on_datagram(0U, source, datagram, ecn, now_ns);
        flush(relay, now_ns);
        timers(relay, now_ns);
        if (!m_data_seen || relay.phase != Phase::Allocated)
        {
            return IceRelayResult::Taken;
        }
        m_data_seen = false;
        out.base = relay.relayed[family_slot(m_data_peer.address.family)];
        out.source = m_data_peer;
        out.bytes = m_data;
        out.ecn = m_data_ecn;
        return IceRelayResult::Data;
    }
    return IceRelayResult::Ignored;
}

TurnSend IceRelay::send(const Endpoint& relayed, const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn,
                        u64 now_ns) noexcept
{
    const isize index = find_relayed(relayed);
    if (index < 0)
    {
        return TurnSend::NoAllocation;
    }
    Relay& relay = m_relays[static_cast<usize>(index)];
    if (!(relay.relayed[family_slot(peer.address.family)] == relayed))
    {
        return TurnSend::Family;
    }
    const TurnSend sent = relay.client->send(peer, data, ecn, false, now_ns);
    if (sent == TurnSend::NoPermission && data.size() <= kIceMaxHeldBytes &&
        permission(relayed, peer.address) == IcePermission::Asked)
    {
        if (!data.empty())
        {
            std::memcpy(relay.held, data.data(), data.size());
        }
        relay.held_size = data.size();
        relay.held_peer = peer;
        relay.held_ecn = ecn;
        return TurnSend::Sent;
    }
    timers(relay, now_ns); // the send moved the keepalive's time
    return sent;
}

// An answer held for its peer's permission goes once the permission is granted, and is dropped once it is refused.
void IceRelay::flush(Relay& relay, u64 now_ns) noexcept
{
    if (relay.held_size == 0U || relay.relayed[family_slot(relay.held_peer.address.family)].port == 0U)
    {
        relay.held_size = 0U;
        return;
    }
    const IcePermission state =
        permission(relay.relayed[family_slot(relay.held_peer.address.family)], relay.held_peer.address);
    if (state == IcePermission::Asked)
    {
        return;
    }
    if (state == IcePermission::Granted)
    {
        m_held_answers += (relay.client->send(relay.held_peer, cont::ConstSpan<u8>(relay.held, relay.held_size),
                                              relay.held_ecn, false, now_ns) == TurnSend::Sent)
                              ? 1U
                              : 0U;
    }
    relay.held_size = 0U;
}

bool IceRelay::next(IceRelayEvent& out) noexcept
{
    if (m_event_next >= m_events.size())
    {
        m_events.clear();
        m_event_next = 0U;
        return false;
    }
    out = m_events[m_event_next++];
    return true;
}

bool IceRelay::done() const noexcept
{
    if (m_event_next < m_events.size())
    {
        return false; // a candidate not yet taken is still to come for the agent
    }
    return std::ranges::all_of(m_relays, [](const Relay& relay) { return relay.first_ended; });
}

void IceRelay::complete(const Endpoint& base, const Endpoint& remote, u64 now_ns) noexcept
{
    ++m_revision;
    m_completed = true;
    for (Relay& relay : m_relays)
    {
        if (relay.phase == Phase::Due)
        {
            relay.phase = Phase::Ended; // nothing is allocated once ICE completed: no deadline waits for Ta
            relay.first_ended = true;
        }
    }
    m_selected = find_relayed(base);
    m_selected_peer = remote.address;
    m_release_at_ns = now_ns + m_config.release_ns;
    if (m_selected >= 0)
    {
        Relay& relay = m_relays[static_cast<usize>(m_selected)];
        // RFC 8445 section 7.2.1 defers channels until completion: the selected pair's data then goes as ChannelData.
        // The channel asks for its peer's permission too, which permission() reports from here on.
        if (relay.client->bind(remote, now_ns) != 0U && relay.client->permitted(remote.address, now_ns))
        {
            note(relay, remote.address, IcePermission::Granted);
        }
        else if (relay.phase == Phase::Allocated)
        {
            note(relay, remote.address, IcePermission::Asked);
        }
        timers(relay, now_ns);
    }
}

void IceRelay::release(u64 now_ns) noexcept
{
    ++m_revision;
    m_completed = true;
    m_selected = -1;
    m_release_at_ns = kNeverNs;
    for (Relay& relay : m_relays)
    {
        if (relay.phase == Phase::Allocating || relay.phase == Phase::Allocated)
        {
            relay.released = true;
            relay.client->release(now_ns);
            end(relay);
            timers(relay, now_ns);
        }
        else if (relay.phase == Phase::Due)
        {
            relay.phase = Phase::Ended;
            relay.first_ended = true;
        }
    }
}

bool IceRelay::lose_base(const Endpoint& base) noexcept
{
    ++m_revision;
    bool lost = false;
    for (Relay& relay : m_relays)
    {
        if (!(relay.base == base))
        {
            continue;
        }
        lost = true;
        relay.released = false; // nothing more leaves a gone address, a delete included
        end(relay);
        relay.due_ns = kNeverNs;
    }
    return lost;
}

IcePermission IceRelay::permission(const Endpoint& relayed, const IpAddress& peer) const noexcept
{
    const isize index = find_relayed(relayed);
    if (index < 0 || m_relays[static_cast<usize>(index)].phase != Phase::Allocated)
    {
        return IcePermission::Refused; // its allocation is gone: the pair fails
    }
    for (const Asked& asked : m_relays[static_cast<usize>(index)].asked)
    {
        if (asked.peer == peer)
        {
            return asked.state;
        }
    }
    return IcePermission::Absent;
}

bool IceRelay::ask(const Endpoint& relayed, const IpAddress& peer, u64 now_ns) noexcept
{
    ++m_revision;
    const isize index = find_relayed(relayed);
    if (index < 0)
    {
        return false;
    }
    Relay& relay = m_relays[static_cast<usize>(index)];
    if (relay.phase != Phase::Allocated || relay.asked.full())
    {
        return false;
    }
    m_claimed = true; // the check's Ta slot, which IceAgent claimed
    const bool asked = relay.client->permit(peer, now_ns);
    m_claimed = false;
    if (!asked)
    {
        return false;
    }
    note(relay, peer, IcePermission::Asked);
    timers(relay, now_ns);
    return true;
}

// Where the permission toward `peer` stands, once asked for: kept in place, or recorded while the table has room.
void IceRelay::note(Relay& relay, const IpAddress& peer, IcePermission state) noexcept
{
    for (Asked& asked : relay.asked)
    {
        if (asked.peer == peer)
        {
            asked.state = (asked.state == IcePermission::Granted) ? asked.state : state;
            return;
        }
    }
    if (!relay.asked.full())
    {
        relay.asked.push_back(Asked{peer, state});
    }
}

const TurnClient* IceRelay::client(const Endpoint& relayed) const noexcept
{
    const isize index = find_relayed(relayed);
    return (index < 0) ? nullptr : m_relays[static_cast<usize>(index)].client;
}

isize IceRelay::find_relayed(const Endpoint& relayed) const noexcept
{
    if (relayed.port == 0U)
    {
        return -1;
    }
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        if (m_relays[index].relayed[family_slot(relayed.address.family)] == relayed)
        {
            return static_cast<isize>(index);
        }
    }
    return -1;
}

void IceRelay::push(IceRelayEventKind kind, const IceGathered& candidate, const Endpoint& related) noexcept
{
    if (!m_events.full())
    {
        m_events.push_back(IceRelayEvent{kind, candidate, related});
    }
}

void IceRelay::on_state(Relay& relay, TurnClientState state) noexcept
{
    ++m_revision;
    if (state == TurnClientState::Allocated && relay.phase == Phase::Allocating)
    {
        relay.phase = Phase::Allocated;
        relay.first_ended = true;
        on_allocated(relay);
        return;
    }
    if (state != TurnClientState::Idle)
    {
        return;
    }
    if (relay.phase == Phase::Allocating)
    {
        relay.phase = Phase::Ended;
        relay.first_ended = true;
        // Section 5.1.1.2: a server that lacks the resources asked for (486, 508) is asked for the base's mapping
        // by a Binding request instead.
        const u16 code = relay.client->error().code;
        if ((code == iana::kStunErrorAllocationQuotaReached || code == iana::kStunErrorInsufficientCapacity) &&
            m_config.gatherer != nullptr)
        {
            static_cast<void>(m_config.gatherer->add_binding(relay.base, m_config.servers[relay.server].server));
        }
        return;
    }
    if (relay.phase == Phase::Allocated)
    {
        end(relay); // expired, lost (437) or out of sync: its candidates are gone
    }
}

void IceRelay::on_allocated(Relay& relay) noexcept
{
    const Endpoint& server = m_config.servers[relay.server].server;
    const u16 index = static_cast<u16>(&relay - m_relays.data());
    for (const AddressFamily family : kFamilies)
    {
        const Endpoint& relayed = relay.client->relayed(family);
        bool host = false;
        for (const IceGathered& base : m_bases)
        {
            host = host || base.address == relayed;
        }
        // Section 5.1.1.2: a relayed address identical to a host candidate is discarded.
        if (relayed.port == 0U || host)
        {
            continue;
        }
        relay.relayed[family_slot(family)] = relayed;
        IceGathered candidate;
        candidate.type = IceCandidateType::Relayed;
        candidate.address = relayed;
        candidate.base = relayed;
        candidate.server = server;
        // Unique among relayed candidates: two per allocation, the more preferred server's and base's first.
        candidate.local_preference = static_cast<u16>(65535U - index * 2U - family_slot(family));
        push(IceRelayEventKind::Candidate, candidate, relay.client->mapped());
    }
    // The Allocate's XOR-MAPPED-ADDRESS is the base's server-reflexive address, under the gatherer's preferences.
    IceGathered reflexive;
    if (m_config.gatherer != nullptr &&
        m_config.gatherer->on_observed_address(relay.base, server, relay.client->mapped(), reflexive))
    {
        push(IceRelayEventKind::Candidate, reflexive, reflexive.base);
    }
}

void IceRelay::end(Relay& relay) noexcept
{
    ++m_revision;
    const bool reported = relay.phase == Phase::Allocated;
    relay.phase = Phase::Ended;
    relay.first_ended = true;
    for (Endpoint& relayed : relay.relayed)
    {
        if (reported && relayed.port != 0U)
        {
            IceGathered lost;
            lost.type = IceCandidateType::Relayed;
            lost.address = relayed;
            lost.base = relayed;
            lost.server = m_config.servers[relay.server].server;
            push(IceRelayEventKind::Lost, lost, Endpoint{});
        }
        relayed = Endpoint{};
    }
}

} // namespace crd::net
