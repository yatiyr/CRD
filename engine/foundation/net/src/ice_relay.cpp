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

static_assert(kIceMaxRelays <= 32U, "a user's owed relays are a 32-bit mask");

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

[[nodiscard]] bool live(TurnClientState state) noexcept
{
    return state != TurnClientState::Idle;
}

// S89 decision 6: how long a selected pair whose ChannelBind was refused waits before asking again. A refusal of the
// binding itself (403: the server's policy for that peer; 420: a server without channels) stands for the allocation;
// any other (508's capacity, a 5xx, a challenge that never passed) asks again after section 7.4's minute.
[[nodiscard]] u64 channel_wait(const TurnError& error) noexcept
{
    return (error.code == iana::kStunErrorForbidden || error.code == iana::kStunErrorUnknownAttribute)
               ? kNeverNs
               : TurnClient::kServerWaitNs;
}

} // namespace

// ---- The clients' output ----

void IceRelay::Output::to_server(u32 socket, const Endpoint& server, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    static_cast<void>(socket);
    const Relay& owner = relay->m_relays[index];
    if (relay->streamed(owner))
    {
        relay->m_output.to_stream(index, owner.base, server, bytes); // Not-ECT: nothing carries ECN over a stream
        return;
    }
    relay->m_output.to_server(owner.base, server, bytes, ecn);
}

void IceRelay::Output::on_data(const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn) noexcept
{
    // Taken back by on_datagram once the client returns: the agent's answer never re-enters the client.
    relay->m_data_seen = true;
    relay->m_data_peer = peer;
    relay->m_data = data;
    relay->m_data_ecn = ecn;
}

void IceRelay::Output::on_channel(const Endpoint& peer, u16 channel, const TurnError& error) noexcept
{
    static_cast<void>(channel);
    ++relay->m_routes; // bound, or no longer: a route a sender found before is found again
    if (error.code == 0U && error.outcome == StunOutcome::Answered)
    {
        return;
    }
    // Refused (with an answer: on_datagram's call into the client), timed by the rebind() of the timers() it runs next.
    for (u32 user = 0U; user < relay->m_config.users; ++user)
    {
        if (relay->selecting(user, index) && relay->m_users[user].remote == peer)
        {
            relay->m_users[user].refused_wait_ns = channel_wait(error);
            relay->m_relays[index].refused = true;
        }
    }
}

void IceRelay::Output::on_state(TurnClientState state) noexcept
{
    relay->on_state(relay->m_relays[index], state);
}

// A permission installed is Granted; one whose lifetime passed unrefreshed (a refresh's answers lost, or a base away
// past it, restore_base) is Asked while its client asks again, so no check goes through it before the server holds
// it again; a refusal fails its pairs.
void IceRelay::Output::on_permission(const IpAddress& peer, const TurnError& error) noexcept
{
    Relay& owner = relay->m_relays[index];
    IcePermission state = IcePermission::Refused;
    if (error.code == 0U && error.outcome == StunOutcome::Answered)
    {
        state = IcePermission::Granted;
    }
    else if (error.code == 0U && error.outcome == StunOutcome::Pending)
    {
        state = IcePermission::Asked;
    }
    for (u32 entry = 0U; entry < owner.asked_count; ++entry)
    {
        if (owner.asked[entry].peer == peer)
        {
            owner.asked[entry].state = state;
        }
    }
    ++relay->m_revision;
}

// Section 5.1.1.2: a request again after a recoverable error is a new transaction of the Ta of the user it gathers
// for; every other one the client starts (a refresh, a delete, completion's ChannelBind) the host's floor alone
// (section 14.2), as consent.
bool IceRelay::Output::pace(TurnPace pace, u64 now_ns) noexcept
{
    if (relay->m_claimed)
    {
        relay->m_claimed = false;
        return true;
    }
    return (pace == TurnPace::Retry) ? relay->retry_pacer(relay->m_relays[index]).claim(now_ns, relay->m_config.ta_ns)
                                     : relay->m_own_pacer.claim_floor(now_ns);
}

u64 IceRelay::Output::pace_at_ns(TurnPace pace) const noexcept
{
    return (pace == TurnPace::Retry) ? relay->retry_pacer(relay->m_relays[index]).at() : relay->m_own_pacer.floor_at();
}

// ---- The relay ----

IceRelay::IceRelay(const IceRelayConfig& config, IceRelayOutput& output) noexcept : m_config(config), m_output(output)
{
    m_own_pacer.floor = config.floor;
    m_ready = config.allocator != nullptr && config.servers.size() <= kIceMaxServers && config.users != 0U &&
              config.users <= kIceMaxRelayUsers;
    if (m_ready)
    {
        m_users = memory::try_construct_array<User>(*config.allocator, config.users);
        m_ready = m_users != nullptr;
    }
}

IceRelay::~IceRelay()
{
    if (m_config.allocator == nullptr)
    {
        return;
    }
    for (Relay& relay : m_relays)
    {
        memory::destroy(*m_config.allocator, relay.client);
        memory::deallocate_array(*m_config.allocator, relay.held);
        memory::destroy_array(*m_config.allocator, relay.asked, m_config.servers[relay.server].permissions);
    }
    memory::destroy_array(*m_config.allocator, m_users, m_config.users);
}

bool IceRelay::joined(u32 user) const noexcept
{
    return m_users != nullptr && user < m_config.users && m_users[user].pacer != nullptr;
}

IcePacer& IceRelay::retry_pacer(const Relay& relay) noexcept
{
    return joined(relay.starter) ? *m_users[relay.starter].pacer : m_own_pacer;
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
        known || m_bases.full())
    {
        return false;
    }
    m_bases.push_back(host);
    bool held = true;
    for (usize server = 0U; server < m_config.servers.size(); ++server)
    {
        if (!same_family(host.address, m_config.servers[server].server))
        {
            continue;
        }
        const isize index = free_entry();
        held = held && index >= 0;
        if (index >= 0)
        {
            make(static_cast<usize>(index), host.address, server);
        }
    }
    return held;
}

isize IceRelay::free_entry() noexcept
{
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        bool told = false; // a user still to be told the candidates of the base that held it lost (next())
        for (u32 user = 0U; user < m_config.users; ++user)
        {
            told = told || m_users[user].told[index][0].port != 0U || m_users[user].told[index][1].port != 0U;
        }
        if (m_relays[index].base.port == 0U && !told)
        {
            return static_cast<isize>(index);
        }
    }
    if (m_relays.full())
    {
        return -1;
    }
    m_relays.push_back(Relay{});
    return static_cast<isize>(m_relays.size() - 1U);
}

void IceRelay::make(usize index, const Endpoint& base, usize server) noexcept
{
    Relay& relay = m_relays[index];
    relay.base = base;
    relay.server = static_cast<u8>(server);
    relay.output.relay = this;
    relay.output.index = static_cast<u8>(index);
    const TurnClientConfig& config = m_config.servers[server];
    relay.client = memory::construct<TurnClient>(*m_config.allocator, *m_config.allocator, config, relay.output);
    relay.held = memory::try_allocate_array<u8>(*m_config.allocator, kIceMaxHeldBytes);
    relay.asked = memory::try_construct_array<Asked>(*m_config.allocator, config.permissions);
    relay.lost = relay.client == nullptr || !relay.client->ready() || relay.held == nullptr || relay.asked == nullptr;
    if (relay.lost)
    {
        return; // a configuration out of its bounds, or no storage: never made
    }
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        if (joined(user) && !m_users[user].completed)
        {
            m_users[user].owed |= 1U << index;
        }
    }
    revive(index);
}

bool IceRelay::remove_base(const Endpoint& base) noexcept
{
    const auto known = std::ranges::find_if(m_bases, [&](const IceGathered& each) { return each.address == base; });
    if (base.port == 0U || known == m_bases.end())
    {
        return false;
    }
    m_bases.swap_remove(static_cast<usize>(known - m_bases.begin()));
    static_cast<void>(lose_base(base)); // a socket closed in place, its address never read gone
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        Relay& relay = m_relays[index];
        if (!(relay.base == base))
        {
            continue;
        }
        memory::destroy(*m_config.allocator, relay.client);
        memory::deallocate_array(*m_config.allocator, relay.held);
        memory::destroy_array(*m_config.allocator, relay.asked, m_config.servers[relay.server].permissions);
        // Free: its server stays, which next() names in the Lost events still owed, and so does its epoch, so no
        // user's epoch or selection matches the next base's allocation in it.
        relay.base = Endpoint{};
        relay.client = nullptr;
        relay.held = nullptr;
        relay.held_size = 0U;
        relay.asked = nullptr;
        relay.asked_count = 0U;
        relay.carried = false;
        relay.refused = false;
        relay.bind_ns = kNeverNs;
        for (u32 user = 0U; user < m_config.users; ++user)
        {
            User& each = m_users[user];
            if (each.selected == static_cast<isize>(index))
            {
                each.selected = -1; // its pair is gone with the base: nothing of it is unbound, routed or kept
                each.bind_ns = kNeverNs;
                each.refused_wait_ns = 0U;
            }
        }
    }
    return true;
}

bool IceRelay::join(u32 user, IcePacer& pacer, IceGatherer* gatherer) noexcept
{
    ++m_revision;
    if (!m_ready || user >= m_config.users || joined(user))
    {
        return false;
    }
    m_users[user] = User{};
    m_users[user].pacer = &pacer;
    m_users[user].gatherer = gatherer;
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        const Relay& relay = m_relays[index];
        // An allocation made is its candidates at once (next()); any other it waits for, made again if it ended.
        if (!relay.lost && relay.phase != Phase::Allocated)
        {
            m_users[user].owed |= 1U << index;
            revive(index);
        }
    }
    return true;
}

// An allocation that ended is made again for the users waiting for it once its client is idle (a delete answered);
// the credentials' refusal (403) clears with it, as a new session's gathering asks anew, and so do the permissions
// asked for: they were the ended allocation's (section 9), and the new one's server holds none.
void IceRelay::revive(usize index) noexcept
{
    Relay& relay = m_relays[index];
    if (relay.lost || relay.phase != Phase::Ended || live(relay.client->state()))
    {
        return;
    }
    bool wanted = false;
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        wanted = wanted || (joined(user) && (m_users[user].owed & (1U << index)) != 0U);
    }
    if (wanted && relay.client->reset(m_config.servers[relay.server]))
    {
        relay.phase = Phase::Due;
        relay.released = false;
        relay.due_ns = kNeverNs;
        relay.asked_count = 0U;
    }
}

void IceRelay::leave(u32 user, u64 now_ns) noexcept
{
    ++m_revision;
    if (!joined(user))
    {
        return;
    }
    ++m_routes; // the leaver's selected channel is a route no more (channel()), so no sender keeps it (RelayHint)
    User& leaving = m_users[user];
    if (leaving.selected >= 0)
    {
        bool shared = false;
        for (u32 other = 0U; other < m_config.users; ++other)
        {
            shared = shared || (other != user && joined(other) && m_users[other].selected == leaving.selected &&
                                m_users[other].remote == leaving.remote);
        }
        // Whatever its phase: a channel a lost base's client still holds is no one's once it resumes.
        if (!shared)
        {
            m_relays[static_cast<usize>(leaving.selected)].client->unbind(leaving.remote);
        }
    }
    leaving = User{};
    for (Relay& relay : m_relays)
    {
        if (relay.starter == user && (relay.phase == Phase::Allocating || relay.phase == Phase::Allocated))
        {
            timers(relay, now_ns); // a retry its Ta held goes on the relay's own
        }
    }
    prune(now_ns);
}

void IceRelay::timers(Relay& relay, u64 now_ns) noexcept
{
    if (relay.phase == Phase::Allocating || relay.phase == Phase::Allocated ||
        (relay.released && live(relay.client->state())))
    {
        // First, so what it binds is in the client's next time. A refusal arrives only with an answer, so the
        // client's timers report none (what goes unanswered it asks again itself).
        const u64 bind_ns = rebind(relay, now_ns);
        const u64 client_ns = relay.client->on_timers(now_ns);
        relay.due_ns = (bind_ns < client_ns) ? bind_ns : client_ns;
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
    bool settled = false;
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        User& each = m_users[user];
        if (joined(user) && each.completed && !each.settled && now_ns >= each.settle_ns)
        {
            each.settled = true;
            settled = true;
        }
    }
    if (settled)
    {
        prune(now_ns);
    }
    // Section 5.1.1.2: one new Allocate per Ta of a user waiting for it, sharing that session's budget with its
    // gathering and checks. One nobody waits for any more (each completed or left) stays due, unmade, until one does.
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        Relay& relay = m_relays[index];
        for (u32 user = 0U; user < m_config.users && relay.phase == Phase::Due; ++user)
        {
            if (!joined(user) || (m_users[user].owed & (1U << index)) == 0U ||
                !m_users[user].pacer->claim(now_ns, m_config.ta_ns))
            {
                continue;
            }
            relay.starter = user;
            m_claimed = true;
            const bool started = relay.client->allocate(0U, now_ns) == TurnStart::Started;
            m_claimed = false;
            relay.phase = started ? Phase::Allocating : Phase::Ended;
            timers(relay, now_ns);
            for (u32 waiting = 0U; waiting < m_config.users && !started; ++waiting)
            {
                m_users[waiting].owed &= ~(1U << index); // its outcome, without a candidate
            }
        }
    }
}

u64 IceRelay::deadline_ns() const noexcept
{
    u64 deadline = kNeverNs;
    for (u32 user = 0U; m_ready && user < m_config.users; ++user)
    {
        const User& each = m_users[user];
        if (joined(user) && each.completed && !each.settled)
        {
            deadline = (each.settle_ns < deadline) ? each.settle_ns : deadline;
        }
    }
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        const Relay& relay = m_relays[index];
        u64 at = relay.due_ns;
        for (u32 user = 0U; relay.phase == Phase::Due && user < m_config.users; ++user)
        {
            if (joined(user) && (m_users[user].owed & (1U << index)) != 0U)
            {
                const u64 claim = m_users[user].pacer->at();
                at = (claim < at) ? claim : at;
            }
        }
        deadline = (at < deadline) ? at : deadline;
    }
    return deadline;
}

IceRelayResult IceRelay::on_datagram(const Endpoint& base, const Endpoint& source, cont::ConstSpan<u8> datagram,
                                     Ecn ecn, u64 now_ns, IceRelayed& out) noexcept
{
    for (Relay& relay : m_relays)
    {
        // A stream server's allocation takes its connection's messages alone: a datagram from its address is none of
        // its own, though the same server may also be configured over UDP.
        if (relay.base == base && relay.client != nullptr && !streamed(relay) &&
            m_config.servers[relay.server].server == source && relay.phase != Phase::Due)
        {
            return take(relay, source, datagram, ecn, now_ns, out);
        }
    }
    return IceRelayResult::Ignored;
}

IceRelayResult IceRelay::on_stream(u32 entry, cont::ConstSpan<u8> message, u64 now_ns, IceRelayed& out) noexcept
{
    if (entry >= m_relays.size() || m_relays[entry].client == nullptr || !streamed(m_relays[entry]) ||
        m_relays[entry].phase == Phase::Due)
    {
        return IceRelayResult::Ignored;
    }
    Relay& relay = m_relays[entry];
    return take(relay, m_config.servers[relay.server].server, message, Ecn::NotEct, now_ns, out);
}

IceRelayResult IceRelay::take(Relay& relay, const Endpoint& source, cont::ConstSpan<u8> message, Ecn ecn, u64 now_ns,
                              IceRelayed& out) noexcept
{
    if (relay.phase == Phase::Ended && !relay.released)
    {
        // A late answer to an allocation that ended, or one on a base the host lost: the server's, so taken and never
        // offered to the agent, but not handed to the client, which sends nothing more from there.
        return IceRelayResult::Taken;
    }
    ++m_revision;
    m_data_seen = false;
    relay.client->on_datagram(0U, source, message, ecn, now_ns);
    if (!m_data_seen)
    {
        // An answer may grant a held answer's permission and start, end or retime a transaction. A peer's data
        // retimes nothing, so its datagrams (the relayed path's every one) leave the timers to poll at due_ns.
        flush(relay, now_ns);
        timers(relay, now_ns);
    }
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

bool IceRelay::on_stream_closed(u32 entry, u64 now_ns) noexcept
{
    if (entry >= m_relays.size() || m_relays[entry].client == nullptr || !streamed(m_relays[entry]) ||
        !live(m_relays[entry].client->state()))
    {
        return false;
    }
    ++m_revision;
    Relay& relay = m_relays[entry];
    close_stream(relay, false);
    timers(relay, now_ns);
    return true;
}

void IceRelay::close_stream(Relay& relay, bool tell) noexcept
{
    m_quiet = true;
    relay.client->on_closed(0U); // its state's report ends the relay's allocation (on_state)
    m_quiet = false;
    if (tell)
    {
        m_output.end_stream(static_cast<u32>(&relay - m_relays.data()), true);
    }
}

TurnSend IceRelay::send(const Endpoint& relayed, const Endpoint& peer, cont::ConstSpan<u8> data, Ecn ecn, u64 now_ns,
                        bool dont_fragment) noexcept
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
    // Only toward a peer some user asked for: one whose permission the users dropped (prune) may still be installed
    // at the server until it expires, but the relay believes in none and sends nothing there.
    const IcePermission permitted = permission(relayed, peer.address);
    if (permitted == IcePermission::Absent)
    {
        return TurnSend::NoPermission;
    }
    const TurnSend sent = relay.client->send(peer, data, ecn, dont_fragment, now_ns);
    if (sent == TurnSend::NoPermission && !dont_fragment && data.size() <= kIceMaxHeldBytes &&
        permitted == IcePermission::Asked)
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

bool IceRelay::owes(const User& user) const noexcept
{
    if (user.reflexive_due)
    {
        return true;
    }
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        const Relay& relay = m_relays[index];
        const bool current = relay.phase == Phase::Allocated && user.epoch[index] == relay.epoch;
        for (u32 slot = 0U; slot < 2U; ++slot)
        {
            const Endpoint now = current ? relay.relayed[slot] : Endpoint{};
            if (!(user.told[index][slot] == now) || (relay.phase == Phase::Allocated && !current))
            {
                return true;
            }
        }
    }
    return false;
}

// Level-triggered: what `user` was told of each allocation against what it holds now. An allocation lost is told
// first (its candidates Lost), then a new one's candidates, the allocation's reflexive candidate after them.
bool IceRelay::next(u32 user, IceRelayEvent& out) noexcept
{
    if (!joined(user))
    {
        return false;
    }
    User& each = m_users[user];
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        const Relay& relay = m_relays[index];
        const bool current = relay.phase == Phase::Allocated && each.epoch[index] == relay.epoch;
        for (u32 slot = 0U; slot < 2U; ++slot)
        {
            Endpoint& told = each.told[index][slot];
            if (told.port == 0U || (current && told == relay.relayed[slot]))
            {
                continue;
            }
            out = IceRelayEvent{};
            out.kind = IceRelayEventKind::Lost;
            out.candidate.type = IceCandidateType::Relayed;
            out.candidate.address = told;
            out.candidate.base = told;
            out.candidate.server = m_config.servers[relay.server].server;
            told = Endpoint{};
            return true;
        }
        if (relay.phase != Phase::Allocated)
        {
            continue;
        }
        if (!current)
        {
            each.epoch[index] = relay.epoch;
            // The Allocate's XOR-MAPPED-ADDRESS is the base's server-reflexive address, under the gatherer's
            // preferences: told after the allocation's relayed candidates.
            // A stream server's is the connection's mapping, never a UDP one.
            each.reflexive_due = each.gatherer != nullptr && !streamed(relay) &&
                                 each.gatherer->on_observed_address(relay.base, m_config.servers[relay.server].server,
                                                                    relay.client->mapped(), each.reflexive);
        }
        for (u32 slot = 0U; slot < 2U; ++slot)
        {
            Endpoint& told = each.told[index][slot];
            if (relay.relayed[slot].port == 0U || told == relay.relayed[slot])
            {
                continue;
            }
            told = relay.relayed[slot];
            out = IceRelayEvent{};
            out.kind = IceRelayEventKind::Candidate;
            out.candidate.type = IceCandidateType::Relayed;
            out.candidate.address = told;
            out.candidate.base = told;
            out.candidate.server = m_config.servers[relay.server].server;
            // Unique among relayed candidates: two per allocation, the more preferred server's and base's first.
            out.candidate.local_preference = static_cast<u16>(65535U - index * 2U - slot);
            out.related = relay.client->mapped();
            return true;
        }
        if (each.reflexive_due)
        {
            each.reflexive_due = false;
            out = IceRelayEvent{};
            out.kind = IceRelayEventKind::Candidate;
            out.candidate = each.reflexive;
            out.related = each.reflexive.base;
            return true;
        }
    }
    return false;
}

bool IceRelay::done(u32 user) const noexcept
{
    return joined(user) && m_users[user].owed == 0U && !owes(m_users[user]);
}

void IceRelay::complete(u32 user, const Endpoint& base, const Endpoint& remote, u64 now_ns) noexcept
{
    ++m_revision;
    if (!joined(user) || m_users[user].completed)
    {
        return;
    }
    User& each = m_users[user];
    each.completed = true;
    each.owed = 0U; // nothing is allocated for it once ICE completed
    each.settle_ns = now_ns + m_config.release_ns;
    each.selected = find_relayed(base);
    each.remote = remote;
    if (each.selected < 0)
    {
        return;
    }
    Relay& relay = m_relays[static_cast<usize>(each.selected)];
    each.selected_epoch = relay.epoch;
    // RFC 8445 section 7.2.1 defers channels until completion: the selected pair's data then goes as ChannelData. The
    // channel asks for its peer's permission too, which permission() reports from here on.
    const bool bound = bind(relay, each, now_ns);
    relay.bind_ns = (each.bind_ns < relay.bind_ns) ? each.bind_ns : relay.bind_ns;
    if (bound && relay.client->permitted(remote.address, now_ns))
    {
        note(relay, remote.address, IcePermission::Granted);
    }
    else if (relay.phase == Phase::Allocated)
    {
        note(relay, remote.address, IcePermission::Asked);
    }
    timers(relay, now_ns);
}

bool IceRelay::selecting(u32 user, usize index) const noexcept
{
    // Completed implies joined: complete() asks it, and leave() resets the user (a relay stands only with the users).
    const Relay& relay = m_relays[index];
    return m_users[user].completed && m_users[user].selected == static_cast<isize>(index) &&
           m_users[user].selected_epoch == relay.epoch && relay.phase == Phase::Allocated;
}

bool IceRelay::bind(Relay& relay, User& user, u64 now_ns) noexcept
{
    const bool bound = relay.client->bind(user.remote, now_ns) != 0U;
    user.bind_ns = bound ? kNeverNs : now_ns + TurnClient::kServerWaitNs; // a number may free meanwhile (section 12)
    return bound;
}

u64 IceRelay::rebind(Relay& relay, u64 now_ns) noexcept
{
    if (!relay.refused && now_ns < relay.bind_ns)
    {
        return relay.bind_ns; // the per-datagram case: nothing refused, nothing due
    }
    const usize index = static_cast<usize>(&relay - m_relays.data());
    relay.refused = false;
    relay.bind_ns = kNeverNs;
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        if (!selecting(user, index))
        {
            continue;
        }
        User& each = m_users[user];
        if (each.refused_wait_ns != 0U)
        {
            each.bind_ns = (each.refused_wait_ns == kNeverNs) ? kNeverNs : now_ns + each.refused_wait_ns;
            each.refused_wait_ns = 0U;
        }
        else if (now_ns >= each.bind_ns)
        {
            // Another user on the same pair re-wanted it already: bind() then returns its number, asking nothing.
            static_cast<void>(bind(relay, each, now_ns));
        }
        relay.bind_ns = (each.bind_ns < relay.bind_ns) ? each.bind_ns : relay.bind_ns;
    }
    return relay.bind_ns;
}

void IceRelay::prune(u64 now_ns) noexcept
{
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        if (joined(user) && !m_users[user].settled)
        {
            return; // a user still gathers or checks: every allocation and permission may serve it
        }
    }
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        Relay& relay = m_relays[index];
        if (relay.phase != Phase::Allocating && relay.phase != Phase::Allocated)
        {
            continue;
        }
        bool selected = false;
        for (u32 user = 0U; user < m_config.users; ++user)
        {
            selected = selected || (joined(user) && m_users[user].selected == static_cast<isize>(index));
        }
        if (!selected)
        {
            delete_allocation(relay, now_ns);
            continue;
        }
        for (u32 entry = relay.asked_count; entry > 0U; --entry)
        {
            const IpAddress peer = relay.asked[entry - 1U].peer;
            bool kept = false;
            for (u32 user = 0U; user < m_config.users; ++user)
            {
                kept = kept || (joined(user) && m_users[user].selected == static_cast<isize>(index) &&
                                m_users[user].remote.address == peer);
            }
            if (!kept)
            {
                relay.client->forget(peer);
                relay.asked[entry - 1U] = relay.asked[relay.asked_count - 1U];
                --relay.asked_count;
            }
        }
    }
}

void IceRelay::delete_allocation(Relay& relay, u64 now_ns) noexcept
{
    relay.released = true;
    relay.carried = relay.phase == Phase::Allocated;
    relay.client->release(now_ns);
    end(relay);
    timers(relay, now_ns);
}

void IceRelay::release(u64 now_ns) noexcept
{
    ++m_revision;
    for (u32 user = 0U; user < m_config.users && m_users != nullptr; ++user)
    {
        m_users[user] = User{};
    }
    for (Relay& relay : m_relays)
    {
        if (relay.phase == Phase::Allocating || relay.phase == Phase::Allocated)
        {
            delete_allocation(relay, now_ns);
        }
        else if (relay.phase == Phase::Due)
        {
            relay.phase = Phase::Ended;
        }
    }
}

bool IceRelay::lose_base(const Endpoint& base) noexcept
{
    ++m_revision;
    bool lost = false;
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        Relay& relay = m_relays[index];
        if (!(relay.base == base))
        {
            continue;
        }
        lost = true;
        relay.lost = true;
        if (streamed(relay) && relay.client != nullptr && live(relay.client->state()))
        {
            close_stream(relay, true); // its connection leaves from the gone address: reset, the allocation with it
        }
        relay.released = false; // nothing more leaves a gone address, a delete included
        end(relay);
        relay.due_ns = kNeverNs;
        for (u32 user = 0U; user < m_config.users; ++user)
        {
            m_users[user].owed &= ~(1U << index);
        }
    }
    return lost;
}

bool IceRelay::restore_base(const Endpoint& base, u64 now_ns) noexcept
{
    ++m_revision;
    bool wanted = false; // section 8.3.1: a user still gathers or checks
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        wanted = wanted || (joined(user) && !m_users[user].settled);
    }
    bool restored = false;
    for (usize index = 0U; index < m_relays.size(); ++index)
    {
        Relay& relay = m_relays[index];
        if (!(relay.base == base) || !relay.lost || relay.client == nullptr || !relay.client->ready() ||
            relay.held == nullptr || relay.asked == nullptr)
        {
            continue; // another base's, standing, or never made (no storage)
        }
        restored = true;
        relay.lost = false;
        for (u32 user = 0U; user < m_config.users; ++user)
        {
            if (joined(user) && !m_users[user].completed)
            {
                m_users[user].owed |= 1U << index; // every user still gathering waits for it, as for a base added
            }
        }
        if (wanted && relay.client->resume(now_ns))
        {
            relay.phase = Phase::Allocating; // its candidates once the server answers (on_state)
            timers(relay, now_ns);
        }
        else if (live(relay.client->state()))
        {
            // Wanted by none, its lifetime passed here (the server's copy may outlive it: a refresh it took whose
            // answer was lost) or a request on the wire when it left: deleted, a 437 to the delete as good (section
            // 8.3), and made anew for the users waiting once that is answered.
            delete_allocation(relay, now_ns);
        }
        else
        {
            revive(index);
        }
    }
    return restored;
}

IcePermission IceRelay::permission(const Endpoint& relayed, const IpAddress& peer) const noexcept
{
    const isize index = find_relayed(relayed);
    if (index < 0 || m_relays[static_cast<usize>(index)].phase != Phase::Allocated)
    {
        return IcePermission::Refused; // its allocation is gone: the pair fails
    }
    const Relay& relay = m_relays[static_cast<usize>(index)];
    for (u32 entry = 0U; entry < relay.asked_count; ++entry)
    {
        if (relay.asked[entry].peer == peer)
        {
            return relay.asked[entry].state;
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
    if (relay.phase != Phase::Allocated || relay.asked_count == m_config.servers[relay.server].permissions)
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
    for (u32 entry = 0U; entry < relay.asked_count; ++entry)
    {
        Asked& asked = relay.asked[entry];
        if (asked.peer == peer)
        {
            asked.state = (asked.state == IcePermission::Granted) ? asked.state : state;
            return;
        }
    }
    if (relay.asked_count < m_config.servers[relay.server].permissions)
    {
        relay.asked[relay.asked_count++] = Asked{peer, state};
    }
}

const TurnClient* IceRelay::client(const Endpoint& relayed) const noexcept
{
    const isize index = find_relayed(relayed);
    return (index < 0) ? nullptr : m_relays[static_cast<usize>(index)].client;
}

bool IceRelay::is_server(const Endpoint& address) const noexcept
{
    return std::ranges::any_of(m_config.servers,
                               [&](const TurnClientConfig& entry) { return entry.server == address; });
}

bool IceRelay::allocated_on(const Endpoint& base) const noexcept
{
    // One being deleted that stood is still the server's until its delete is answered, so what it relays meanwhile is
    // taken. One whose Allocate was unanswered or whose base was lost meanwhile is none: the relay never named it to
    // the loop, and a release names nothing more (the application's remove and address read are no calls of the
    // loop's, which reads MultiplexHandler::channel_sockets() only after its own).
    return std::ranges::any_of(
        m_relays,
        [&](const Relay& relay)
        {
            return relay.base == base && !streamed(relay) &&
                   (relay.phase == Phase::Allocated ||
                    (relay.released && relay.carried && relay.client != nullptr && live(relay.client->state())));
        });
}

isize IceRelay::relayed_socket(const Endpoint& relayed) const noexcept
{
    const isize index = find_relayed(relayed);
    return (index < 0 || m_relays[static_cast<usize>(index)].phase != Phase::Allocated)
               ? isize{-1}
               : (2 * index) + static_cast<isize>(family_slot(relayed.address.family));
}

bool IceRelay::relayed_route(u32 number, IceRelayRoute& out) const noexcept
{
    const usize index = number / 2U;
    if (index >= m_relays.size() || m_relays[index].phase != Phase::Allocated ||
        m_relays[index].relayed[number % 2U].port == 0U)
    {
        return false;
    }
    const Relay& relay = m_relays[index];
    out = IceRelayRoute{relay.relayed[number % 2U], relay.base, m_config.servers[relay.server].server,
                        relay.client->dont_fragment(), streamed(relay)};
    return true;
}

u16 IceRelay::channel(u32 number, const Endpoint& peer, u64 now_ns, u64& until_ns) const noexcept
{
    const usize index = number / 2U;
    if (index >= m_relays.size() || m_relays[index].phase != Phase::Allocated ||
        m_relays[index].relayed[number % 2U].port == 0U || family_slot(peer.address.family) != number % 2U)
    {
        return 0U;
    }
    // A channel a user that left selected stays bound at the server until it expires (section 12), but it is a route
    // only while a joined user's selected pair runs over it: the relay sends to no peer no live session asked for.
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        if (joined(user) && m_users[user].selected == static_cast<isize>(index) && m_users[user].remote == peer)
        {
            return m_relays[index].client->channel(peer, now_ns, until_ns);
        }
    }
    return 0U;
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

void IceRelay::on_state(Relay& relay, TurnClientState state) noexcept
{
    ++m_revision;
    const usize index = static_cast<usize>(&relay - m_relays.data());
    if (state == TurnClientState::Idle && streamed(relay) && !m_quiet)
    {
        // The allocation ended and its connection with it: reset after a request unanswered for Ti (the connection
        // does not work), a FIN after any other end (deleted, expired, lost, refused). The server ends what the
        // connection carried with it (S85 decision 10), so no 5-tuple of it is kept against the next allocation's,
        // which goes on a new connection (a delete refused keeps one over UDP).
        m_output.end_stream(static_cast<u32>(index), relay.client->end() == TurnEnd::Closed);
        relay.client->on_closed(0U);
    }
    if (state == TurnClientState::Allocated && relay.phase == Phase::Allocating)
    {
        relay.phase = Phase::Allocated;
        on_allocated(relay);
        return;
    }
    if (state == TurnClientState::Deleting && relay.phase == Phase::Allocated && !relay.released)
    {
        // A delete of the client's own (section 12.3's out-of-sync ChannelBind): its routes and candidates go now,
        // and its answer still reaches the client.
        relay.released = true;
        relay.carried = true;
        end(relay);
        return;
    }
    if (state == TurnClientState::Deleting && relay.phase == Phase::Allocating && !relay.released)
    {
        // An Allocate that failed leaving unknown whether the server made the allocation, or a success the client
        // cannot use: the client deletes it. Its users have their outcome now, without a candidate, and a user that
        // joins has it made anew once the delete is answered.
        relay.released = true;
        end(relay);
        for (u32 user = 0U; user < m_config.users; ++user)
        {
            m_users[user].owed &= ~(1U << index);
        }
        return;
    }
    if (state != TurnClientState::Idle)
    {
        return;
    }
    if (relay.phase == Phase::Allocating)
    {
        // A resumed allocation the server no longer holds (a 437 to restore_base's refresh, the one way an allocation
        // ends Lost while the relay waits for it): made anew for the users waiting.
        const bool anew = relay.client->end() == TurnEnd::Lost;
        relay.phase = Phase::Ended;
        if (anew)
        {
            revive(index);
            return;
        }
        for (u32 user = 0U; user < m_config.users; ++user)
        {
            m_users[user].owed &= ~(1U << index); // its outcome, without a candidate
        }
        // Section 5.1.1.2: a server that lacks the resources asked for (486, 508) is asked for the base's mapping
        // by a Binding request instead, by each user that waited for it; over UDP alone, the mapping a UDP
        // candidate needs.
        const u16 code = relay.client->error().code;
        if (!streamed(relay) &&
            (code == iana::kStunErrorAllocationQuotaReached || code == iana::kStunErrorInsufficientCapacity))
        {
            for (u32 user = 0U; user < m_config.users; ++user)
            {
                if (joined(user) && !m_users[user].completed && m_users[user].gatherer != nullptr)
                {
                    static_cast<void>(
                        m_users[user].gatherer->add_binding(relay.base, m_config.servers[relay.server].server));
                }
            }
        }
        return;
    }
    if (relay.phase == Phase::Allocated)
    {
        end(relay); // expired, lost (437) or out of sync: its candidates are gone
        return;
    }
    if (relay.released)
    {
        revive(index); // its delete answered: made again for a user that joined meanwhile
    }
}

void IceRelay::on_allocated(Relay& relay) noexcept
{
    const usize index = static_cast<usize>(&relay - m_relays.data());
    ++relay.epoch;
    ++m_routes;
    for (u32 user = 0U; user < m_config.users; ++user)
    {
        m_users[user].owed &= ~(1U << index);
    }
    for (const AddressFamily family : kFamilies)
    {
        const Endpoint& relayed = relay.client->relayed(family);
        bool host = false;
        for (const IceGathered& base : m_bases)
        {
            host = host || base.address == relayed;
        }
        // Section 5.1.1.2: a relayed address identical to a host candidate is discarded.
        relay.relayed[family_slot(family)] = (relayed.port == 0U || host) ? Endpoint{} : relayed;
    }
}

void IceRelay::end(Relay& relay) noexcept
{
    ++m_revision;
    ++m_routes;
    relay.phase = Phase::Ended;
    for (Endpoint& relayed : relay.relayed)
    {
        relayed = Endpoint{}; // each user is told its candidates are lost at its next()
    }
}

} // namespace crd::net
