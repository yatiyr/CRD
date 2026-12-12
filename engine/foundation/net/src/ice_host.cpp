// crd-net -- ICE on the host's sockets (NET-REACH; docs/design/network-foundation.md#ice-host).

#include <crd/net/host_watch.hpp>
#include <crd/net/ice_host.hpp>
#include <crd/net/quota.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>

#include <algorithm>
#include <cstring>

namespace crd::net
{
namespace
{
constexpr u64 kMinFloorNs = 5'000'000U;  // section 14.2: never more often than once every 5 ms
constexpr u64 kSendRetryNs = 1'000'000U; // a datagram the host was too busy to take is offered again within 1 ms
} // namespace

usize ice_open_sockets(cont::Span<IceGathered> candidates, UdpOptions options, cont::Span<UdpSocket> sockets) noexcept
{
    const usize room = (sockets.size() < kMaxSetSockets) ? sockets.size() : kMaxSetSockets;
    usize bound = 0U;
    for (usize index = 0U; index < candidates.size() && bound < room; ++index)
    {
        IceGathered candidate = candidates[index];
        if (candidate.type != IceCandidateType::Host)
        {
            continue;
        }
        options.bind = candidate.address;
        options.dual_stack = false; // a socket bound to one IPv6 address carries no IPv4
        SocketError error = SocketError::Failed;
        UdpSocket socket = UdpSocket::open(options, error);
        if (error != SocketError::None || !socket.is_open())
        {
            continue;
        }
        candidate.address = socket.local_endpoint();
        candidate.base = candidate.address;
        sockets[bound] = static_cast<UdpSocket&&>(socket);
        candidates[bound] = candidate;
        ++bound;
    }
    return bound;
}

IceHost::IceHost(memory::IAllocator& allocator, const SocketSet& sockets, IceHostEvents& events,
                 const IceHostConfig& config) noexcept
    : m_sockets(sockets), m_events(events), m_queue(allocator, config.queued, kIceHostDatagram, sockets.size()),
      m_own_floor(config.floor_ns), m_floor((config.floor != nullptr) ? config.floor : &m_own_floor),
      m_watch(config.watch)
{
    if (!sockets.ready() || m_floor->interval_ns() < kMinFloorNs)
    {
        return;
    }
    m_valid = true;
    for (u32 socket = 0U; socket < sockets.size(); ++socket)
    {
        if (!sockets[socket].is_open())
        {
            m_free |= 1U << socket;
            continue;
        }
        m_bases[socket] = sockets[socket].local_endpoint();
    }
}

bool IceHost::serves(u32 socket) const noexcept
{
    return socket < m_sockets.size() && (((m_lost | m_free) >> socket) & 1U) == 0U;
}

IceHost::~IceHost()
{
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        remove(session);
    }
}

isize IceHost::socket_of(const Endpoint& base) const noexcept
{
    for (u32 socket = 0U; socket < m_sockets.size(); ++socket)
    {
        if (m_bases[socket] == base && serves(socket))
        {
            return static_cast<isize>(socket);
        }
    }
    return -1;
}

void IceHost::on_addresses(cont::ConstSpan<HostAddress> addresses, bool complete, u64 now_ns) noexcept
{
    for (u32 socket = 0U; socket < m_sockets.size(); ++socket)
    {
        if (slot_free(socket))
        {
            continue;
        }
        const Endpoint& base = m_bases[socket];
        const auto found =
            std::ranges::find_if(addresses, [&](const HostAddress& host) { return host.address == base.address; });
        const bool present = found != addresses.end();
        const bool gone = !base.address.is_unspecified() && (present ? found->unusable : complete);
        if (gone == base_lost(socket))
        {
            continue;
        }
        m_lost ^= 1U << socket;
        if (!gone)
        {
            ++m_counters.bases_restored; // its socket, still bound to the address, serves the sessions added from now
            continue;
        }
        ++m_counters.bases_lost;
        m_counters.send_dropped += m_queue.discard(socket); // nothing leaves by it, also once it returns
        for (u32 session = 0U; session < m_session_end; ++session)
        {
            const Entry& entry = m_sessions[session];
            if (entry.agent != nullptr)
            {
                static_cast<void>(entry.agent->lose_base(base, now_ns));
            }
            if (entry.gatherer != nullptr)
            {
                static_cast<void>(entry.gatherer->lose_base(base));
            }
        }
    }
    // The events last: the application may restart or remove sessions from them.
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        report(session);
    }
}

bool IceHost::carries(u32 socket, const Endpoint& peer) const noexcept
{
    return serves(socket) &&
           std::ranges::any_of(
               cont::ConstSpan<Entry>(m_sessions, m_session_end), [&](const Entry& entry)
               { return entry.agent != nullptr && entry.agent->carries(m_bases[socket], peer); });
}

bool IceHost::granted(u32 socket, const Endpoint& peer, u64 now_ns, u32& hint) const noexcept
{
    if (!serves(socket))
    {
        return false;
    }
    const auto consents = [&](u32 session)
    {
        const IceAgent* const agent = m_sessions[session].agent;
        return agent != nullptr && agent->consent(m_bases[socket], peer, now_ns);
    };
    // The session that granted the caller's last question first: a guarded connection's paths are one session's
    // pairs, so a datagram asks one agent, not every session's (2026-12-07: 64 sessions cost the board's guarded
    // sender 16% of its MiB per CPU-second walking them).
    if (hint < m_session_end && consents(hint))
    {
        return true;
    }
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        if (session != hint && consents(session))
        {
            hint = session;
            return true;
        }
    }
    return false;
}

isize IceHost::add(const IceSession& session, cont::ConstSpan<IceGathered> hosts) noexcept
{
    IceAgent* const agent = session.agent;
    if (!ready() || agent == nullptr || !agent->ready() ||
        (session.gatherer != nullptr && &session.gatherer->pacer() != &agent->pacer()) ||
        session_of(agent->local_ufrag()) >= 0)
    {
        return -1;
    }
    for (const IceGathered& host : hosts)
    {
        if (host.type != IceCandidateType::Host || host.address != host.base || socket_of(host.base) < 0)
        {
            return -1;
        }
    }
    u32 index = 0U;
    while (index < kIceMaxSessions && m_sessions[index].agent != nullptr)
    {
        ++index;
    }
    if (index == kIceMaxSessions)
    {
        return -1;
    }
    m_sessions[index] = Entry{agent, session.gatherer, agent->state(), false};
    m_session_end = (index + 1U > m_session_end) ? index + 1U : m_session_end;
    agent->pacer().floor = m_floor;
    for (const IceGathered& host : hosts)
    {
        IceCandidate candidate;
        if (agent->add_local(host, candidate) && !host.conceal)
        {
            m_events.on_candidate(index, candidate);
        }
        if (session.gatherer != nullptr)
        {
            static_cast<void>(session.gatherer->add_base(host));
        }
    }
    return static_cast<isize>(index);
}

void IceHost::remove(u32 session) noexcept
{
    if (session >= m_session_end || m_sessions[session].agent == nullptr)
    {
        return;
    }
    m_sessions[session].agent->pacer().floor = nullptr;
    m_sessions[session] = Entry{};
    while (m_session_end != 0U && m_sessions[m_session_end - 1U].agent == nullptr)
    {
        --m_session_end;
    }
}

isize IceHost::restart(u32 session, const IceSession& next, cont::ConstSpan<IceGathered> hosts) noexcept
{
    if (session >= m_session_end || m_sessions[session].agent == nullptr || next.agent == nullptr ||
        next.agent->role() != m_sessions[session].agent->role())
    {
        return -1;
    }
    const bool keeps = m_sessions[session].agent->state() == IceState::Completed;
    const isize index = add(next, hosts);
    if (index >= 0 && !keeps)
    {
        remove(session);
    }
    return index;
}

void IceHost::observed_address(u32 session, const Endpoint& base, const Endpoint& peer,
                               const Endpoint& observed) noexcept
{
    if (session >= m_session_end || m_sessions[session].gatherer == nullptr)
    {
        return;
    }
    IceGathered gathered;
    if (m_sessions[session].gatherer->on_observed_address(base, peer, observed, gathered))
    {
        take_candidate(session, gathered);
    }
}

isize IceHost::session_of(cont::ConstSpan<u8> username) const noexcept
{
    // A check's USERNAME is "RFRAG:LFRAG" (section 7.2.2): the receiving agent's fragment, a colon, the sender's.
    usize fragment = 0U;
    while (fragment < username.size() && username[fragment] != static_cast<u8>(':'))
    {
        ++fragment;
    }
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        const IceAgent* const agent = m_sessions[session].agent;
        if (agent == nullptr)
        {
            continue;
        }
        const cont::ConstSpan<u8> ufrag = agent->local_ufrag();
        if (ufrag.size() == fragment && std::memcmp(ufrag.data(), username.data(), fragment) == 0)
        {
            return static_cast<isize>(session);
        }
    }
    return -1;
}

void IceHost::take_candidate(u32 session, const IceGathered& gathered) noexcept
{
    IceCandidate candidate;
    if (m_sessions[session].agent->add_local(gathered, candidate) && !gathered.conceal)
    {
        m_events.on_candidate(session, candidate);
    }
}

void IceHost::report(u32 session) noexcept
{
    Entry& entry = m_sessions[session];
    if (entry.agent == nullptr)
    {
        return;
    }
    const bool gathered = entry.gatherer != nullptr && !entry.gathered && entry.gatherer->done();
    const IceState state = entry.agent->state();
    const bool changed = state != entry.state;
    entry.gathered = entry.gathered || gathered;
    entry.state = state;
    if (changed && state != IceState::Running && entry.gatherer != nullptr)
    {
        entry.gatherer->stop();
    }
    // The events come last: the application may remove the session from either.
    if (gathered)
    {
        m_events.on_gathered(session);
    }
    if (changed && m_sessions[session].agent != nullptr)
    {
        m_events.on_state(session, state);
    }
}

void IceHost::send(const IceTransmit& transmit) noexcept
{
    const isize socket = socket_of(transmit.from);
    const cont::Span<u8> room = (socket >= 0) ? m_queue.room(static_cast<u32>(socket)) : cont::Span<u8>();
    if (room.size() < transmit.bytes.size())
    {
        ++m_counters.send_dropped; // the path would have lost it as well: its transaction retransmits
        return;
    }
    std::memcpy(room.data(), transmit.bytes.data(), transmit.bytes.size());
    static_cast<void>(m_queue.push(transmit.bytes.size(), transmit.to, Ecn::NotEct, static_cast<u32>(socket)));
}

void IceHost::on_stun(const ReceivedDatagram& datagram, u64 now_ns) noexcept
{
    ++m_counters.received;
    const cont::ConstSpan<u8> bytes = datagram.storage.first(datagram.size);
    StunMessage message;
    if (!serves(datagram.socket) || message.parse(bytes) != StunRefusal::None ||
        message.method() != iana::kStunMethodBinding)
    {
        ++m_counters.unmatched;
        return;
    }
    const Endpoint& base = m_bases[datagram.socket];
    if (message.klass() == StunClass::Indication)
    {
        return; // a keepalive (section 11), which needs nothing
    }
    if (message.klass() == StunClass::Request)
    {
        StunAttribute username;
        const isize session =
            message.find(iana::kStunAttributeUsername, username) ? session_of(username.value) : isize{-1};
        if (session < 0)
        {
            ++m_counters.unmatched; // never answered: an unauthenticated source learns nothing and draws nothing
            return;
        }
        const IceTransmit reply = m_sessions[static_cast<usize>(session)].agent->on_datagram(
            base, datagram.peer, bytes, now_ns, cont::Span<u8>(m_scratch));
        if (!reply.bytes.empty())
        {
            send(reply);
        }
        report(static_cast<u32>(session));
        return;
    }
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        Entry& entry = m_sessions[session];
        if (entry.agent == nullptr)
        {
            continue;
        }
        if (entry.gatherer != nullptr)
        {
            IceGathered gathered;
            const IceGatherResult result = entry.gatherer->on_datagram(base, datagram.peer, bytes, now_ns, gathered);
            if (result == IceGatherResult::Candidate)
            {
                take_candidate(session, gathered);
            }
            if (result != IceGatherResult::Ignored)
            {
                report(session);
                return;
            }
        }
        if (entry.agent->awaits(message))
        {
            static_cast<void>(
                entry.agent->on_datagram(base, datagram.peer, bytes, now_ns, cont::Span<u8>(m_scratch)));
            report(session);
            return;
        }
    }
    ++m_counters.unmatched;
}

u64 IceHost::revision_of(const Entry& entry) noexcept
{
    return entry.agent->revision() + ((entry.gatherer != nullptr) ? entry.gatherer->revision() : 0U);
}

void IceHost::poll_session(u32 session, u64 now_ns) noexcept
{
    const cont::Span<u8> out(m_scratch);
    while (m_sessions[session].gatherer != nullptr)
    {
        const IceTransmit transmit = m_sessions[session].gatherer->poll(now_ns, out);
        if (transmit.bytes.empty())
        {
            break;
        }
        send(transmit);
    }
    while (m_sessions[session].agent != nullptr)
    {
        const IceTransmit transmit = m_sessions[session].agent->poll(now_ns, out);
        if (transmit.bytes.empty())
        {
            break;
        }
        send(transmit);
    }
    // What the polls left holds until the session changes again; the events come after, so a change their handlers
    // make is one (on_timers then asks for the next turn at once).
    Entry& entry = m_sessions[session];
    const u64 gatherer = (entry.gatherer != nullptr) ? entry.gatherer->deadline_ns() : kNeverNs;
    const u64 agent = entry.agent->deadline_ns();
    entry.due_ns = (gatherer < agent) ? gatherer : agent;
    entry.revision = revision_of(entry);
    report(session);
}

u64 IceHost::wait_handle() const noexcept
{
    return (m_watch != nullptr) ? m_watch->wait_handle() : kNoWaitHandle;
}

void IceHost::on_wake() noexcept
{
    if (m_watch != nullptr)
    {
        m_watch->notice();
    }
}

u64 IceHost::on_timers(u64 now_ns) noexcept
{
    // A read only when the watch noticed a change or is due (degraded): a turn otherwise costs one comparison.
    if (m_watch != nullptr && now_ns >= m_watch->deadline_ns() &&
        m_watch->poll(now_ns, cont::Span<HostAddressEvent>()) != 0U)
    {
        on_addresses(m_watch->addresses(), m_watch->complete(), now_ns);
    }
    SendFlush flushed = m_queue.flush(m_sockets);
    m_counters.sent += flushed.sent;
    m_counters.send_dropped += flushed.dropped;
    // In turn from the session after the one that last claimed the floor, which then waits for every other's turn. A
    // session is polled only when due or changed since its last poll (a datagram, the application's candidates): an
    // idle one costs a comparison a turn, not a poll (2026-12-07: polling 64 sessions every turn cost the loopback
    // board's guarded ends 1% to 2% of their CPU). Another session claiming the floor (another loop's included) only
    // delays a deadline, so one kept from before is at worst early, and the poll then finds nothing to send. Another
    // loop's claims never move this host's turn.
    const u32 sessions = m_session_end;
    const u32 first = (m_turn < sessions) ? m_turn : 0U;
    for (u32 step = 0U; step < sessions; ++step)
    {
        const u32 session = (first + step) % sessions;
        if (session >= m_session_end || m_sessions[session].agent == nullptr ||
            (now_ns < m_sessions[session].due_ns && m_sessions[session].revision == revision_of(m_sessions[session])))
        {
            continue;
        }
        const u64 claims = m_sessions[session].agent->pacer().claims;
        poll_session(session, now_ns);
        if (m_sessions[session].agent != nullptr && m_sessions[session].agent->pacer().claims != claims)
        {
            m_turn = session + 1U;
        }
    }
    flushed = m_queue.flush(m_sockets);
    m_counters.sent += flushed.sent;
    m_counters.send_dropped += flushed.dropped;
    u64 next = (m_queue.queued() != 0U) ? now_ns + kSendRetryNs : kNeverNs;
    next = (m_watch != nullptr && m_watch->deadline_ns() < next) ? m_watch->deadline_ns() : next;
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        const Entry& entry = m_sessions[session];
        if (entry.agent == nullptr)
        {
            continue;
        }
        // Changed since its poll (an event's handler, this turn): its deadline may not show what the change needs
        // (ending the local candidates is judged only by a poll), so it is polled at the next turn.
        const u64 due = (entry.revision == revision_of(entry)) ? entry.due_ns : now_ns;
        next = (due < next) ? due : next;
    }
    return next;
}

} // namespace crd::net
