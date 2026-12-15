// crd-net -- ICE on the host's sockets (NET-REACH; docs/design/network-foundation.md#ice-host).

#include <crd/memory/construct.hpp>
#include <crd/net/host_watch.hpp>
#include <crd/net/ice_host.hpp>
#include <crd/net/quota.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stream_poller.hpp>
#include <crd/net/stun.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>

namespace crd::net
{
namespace
{
constexpr u64 kMinFloorNs = 5'000'000U;  // section 14.2: never more often than once every 5 ms
constexpr u64 kSendRetryNs = 1'000'000U; // a datagram the host was too busy to take is offered again within 1 ms
// A gained address whose slot failed to open, or was refused, is tried again after 1 s, doubling to 32 s while it is
// wanted: a bind can fail for a moment (an address still settling) or for good, and either costs one bind per wait.
constexpr u64 kSlotRetryNs = 1'000'000'000U;
constexpr u64 kSlotRetryMaxNs = 32'000'000'000U;

static_assert(kIceMaxSessions <= kIceMaxRelayUsers, "every session of a host is a user of its relay");
static_assert(kIceRelayedSockets <= kMaxRelayedSockets, "every relayed address of the relay is a relayed socket");
static_assert(kRelayHeaderBytes == kTurnChannelHeaderBytes, "a relayed socket's datagrams are ChannelData");

// Binds `out`, closed, to `bind` from `options`: a socket bound to one IPv6 address carries no IPv4.
bool bind_host(UdpOptions options, const Endpoint& bind, UdpSocket& out) noexcept
{
    options.bind = bind;
    options.dual_stack = false;
    SocketError error = SocketError::Failed;
    UdpSocket socket = UdpSocket::open(options, error);
    if (error != SocketError::None || !socket.is_open())
    {
        return false;
    }
    out = static_cast<UdpSocket&&>(socket);
    return true;
}

// Whether a slot lacks what every open socket of the set carries: QuicHost judges ECN and DF from the set's open
// sockets when it builds a connection, so a slot without them would break a connection that moves onto it.
bool weaker(const SocketFeatures& slot, const SocketFeatures& set) noexcept
{
    return (set.ecn_reading && !slot.ecn_reading) || (set.ecn_marking && !slot.ecn_marking) ||
           (set.dont_fragment && !slot.dont_fragment) || (set.too_big_reports && !slot.too_big_reports);
}

// The local preference a gained host candidate takes in `agent`: the highest step of ice_host_candidates' grid at or
// below its rank that no host candidate of the agent holds, else the lowest above it (section 5.1.2: every priority
// unique; a base's server-reflexive candidates take the values under its own, decision S82.3). Unranked: from the
// bottom of the grid.
u16 free_preference(const IceAgent& agent, u16 rank) noexcept
{
    const u32 last = static_cast<u32>(kIceMaxLocal) - 1U;
    const u32 start = (rank != 0U && (65535U - rank) % kIceHostPreferenceStride == 0U)
                          ? (65535U - rank) / kIceHostPreferenceStride
                          : last;
    const auto step = [](u32 index)
    {
        return static_cast<u16>(65535U - (index * kIceHostPreferenceStride));
    };
    for (u32 index = (start < last) ? start : last; index <= last; ++index)
    {
        if (!agent.preference_used(IceCandidateType::Host, step(index)))
        {
            return step(index);
        }
    }
    for (u32 index = (start < last) ? start : last; index-- != 0U;)
    {
        if (!agent.preference_used(IceCandidateType::Host, step(index)))
        {
            return step(index);
        }
    }
    return step(last); // every step held: add_local refuses it, as the agent's table is full
}

// The lowest socket of `bits` below `count`, or kMaxSetSockets for none.
u32 lowest(u32 bits, u32 count) noexcept
{
    for (u32 socket = 0U; socket < count; ++socket)
    {
        if (((bits >> socket) & 1U) != 0U)
        {
            return socket;
        }
    }
    return kMaxSetSockets;
}
} // namespace

usize ice_open_sockets(cont::Span<IceGathered> candidates, UdpOptions options, cont::Span<UdpSocket> sockets) noexcept
{
    const usize room = (sockets.size() < kMaxSetSockets) ? sockets.size() : kMaxSetSockets;
    usize bound = 0U;
    for (usize index = 0U; index < candidates.size() && bound < room; ++index)
    {
        IceGathered candidate = candidates[index];
        if (candidate.type != IceCandidateType::Host || !bind_host(options, candidate.address, sockets[bound]))
        {
            continue;
        }
        candidate.address = sockets[bound].local_endpoint();
        candidate.base = candidate.address;
        candidates[bound] = candidate;
        ++bound;
    }
    return bound;
}

bool UdpSlotOpener::open(u32 socket, const IpAddress& address) noexcept
{
    return socket < m_sockets.size() && !m_sockets[socket].is_open() &&
           bind_host(m_options, Endpoint{address, 0U}, m_sockets[socket]);
}

void UdpSlotOpener::close(u32 socket) noexcept
{
    if (socket < m_sockets.size())
    {
        m_sockets[socket].close();
    }
}

IceHost::IceHost(memory::IAllocator& allocator, const SocketSet& sockets, IceHostEvents& events,
                 const IceHostConfig& config) noexcept
    : m_allocator(allocator), m_sockets(sockets), m_events(events),
      m_queue(allocator, config.queued, kIceHostSlotBytes, sockets.size()), m_own_floor(config.floor_ns),
      m_floor((config.floor != nullptr) ? config.floor : &m_own_floor), m_watch(config.watch), m_slots(config.slots),
      m_ipv6_only(config.ipv6_only), m_conceal_gained(config.conceal_gained), m_clock(config.clock)
{
    m_relay_output.host = this;
    if (!sockets.ready() || m_floor->interval_ns() < kMinFloorNs)
    {
        return;
    }
    if (!config.relay.servers.empty())
    {
        const bool streamed =
            std::ranges::any_of(config.relay.servers, [](const TurnClientConfig& server) { return server.stream; });
        if (m_clock == nullptr || (streamed && config.streams == nullptr))
        {
            return;
        }
        IceRelayConfig relay = config.relay;
        relay.allocator = &allocator;
        relay.users = kIceMaxSessions;
        relay.floor = m_floor;
        m_relay = memory::construct<IceRelay>(allocator, relay, m_relay_output);
        if (m_relay == nullptr || !m_relay->ready() || (streamed && !open_streams(config)))
        {
            return;
        }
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
        relay_base(socket);
    }
}

bool IceHost::open_streams(const IceHostConfig& config) noexcept
{
    // Over a stream no request goes twice (RFC 8489 section 6.2.2), so each connection keeps room for as many as any
    // stream server's client has in flight.
    TurnStreamConfig buffers = config.stream_buffers;
    buffers.requests = 0U;
    for (const TurnClientConfig& server : config.relay.servers)
    {
        buffers.requests =
            (server.stream && server.transactions > buffers.requests) ? server.transactions : buffers.requests;
    }
    m_streams = config.streams;
    for (u32 entry = 0U; entry < kIceMaxRelays; ++entry)
    {
        m_stream[entry] = memory::construct<TurnStream>(m_allocator, m_allocator, buffers, *m_streams, entry);
        if (m_stream[entry] == nullptr || !m_stream[entry]->ready())
        {
            return false;
        }
    }
    return true;
}

void IceHost::relay_base(u32 socket) noexcept
{
    if (m_relay == nullptr)
    {
        return;
    }
    IceGathered host;
    host.address = m_bases[socket];
    host.base = host.address;
    if (!m_relay->add_base(host))
    {
        ++m_counters.relay_bases_refused;
    }
}

bool IceHost::serves(u32 socket) const noexcept
{
    return socket < m_sockets.size() && (((m_lost | m_free | m_opening | m_closing) >> socket) & 1U) == 0U;
}

bool IceHost::base_of(u32 socket, Endpoint& out) const noexcept
{
    if (!is_relayed_socket(socket))
    {
        out = serves(socket) ? m_bases[socket] : out;
        return serves(socket);
    }
    IceRelayRoute route;
    if (m_relay == nullptr || !m_relay->relayed_route(socket - kFirstRelayedSocket, route))
    {
        return false;
    }
    out = route.relayed;
    return true;
}

IceHost::~IceHost()
{
    // The sessions leave the floor; the relay goes with the host, its allocations left to expire at their servers.
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        if (m_sessions[session].agent != nullptr)
        {
            m_sessions[session].agent->pacer().floor = nullptr;
        }
    }
    memory::destroy(m_allocator, m_relay);
    for (TurnStream* stream : m_stream)
    {
        memory::destroy(m_allocator, stream); // a connection still standing is reset
    }
}

usize IceHost::host_candidates(cont::Span<IceGathered> out) const noexcept
{
    u32 order[kMaxSetSockets] = {};
    u32 served = 0U;
    for (u32 socket = 0U; socket < m_sockets.size(); ++socket)
    {
        if (serves(socket))
        {
            order[served++] = socket;
        }
    }
    // Best first: ranked by the last read (the higher local preference first), the unranked after in socket order.
    for (u32 index = 1U; index < served; ++index) // an insertion sort, stable, of at most kMaxSetSockets
    {
        for (u32 at = index; at != 0U && m_rank[order[at]] > m_rank[order[at - 1U]]; --at)
        {
            std::swap(order[at], order[at - 1U]);
        }
    }
    usize written = 0U;
    for (; written < served && written < out.size(); ++written)
    {
        IceGathered& host = out[written];
        host = IceGathered{};
        host.address = m_bases[order[written]];
        host.base = host.address;
        host.local_preference = static_cast<u16>(65535U - (written * kIceHostPreferenceStride));
    }
    return written;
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
    const isize relayed = (m_relay != nullptr) ? m_relay->relayed_socket(base) : isize{-1};
    return (relayed < 0) ? isize{-1} : static_cast<isize>(kFirstRelayedSocket) + relayed;
}

bool IceHost::relayed_route(u32 socket, RelayRoute& out) const noexcept
{
    IceRelayRoute route;
    if (m_relay == nullptr || !is_relayed_socket(socket) ||
        !m_relay->relayed_route(socket - kFirstRelayedSocket, route))
    {
        return false;
    }
    // The set's socket of its 5-tuple: a base the relay holds an allocation on is served (a lost one's ended).
    const isize under = socket_of(route.base);
    if (under < 0 || is_relayed_socket(static_cast<u32>(under)))
    {
        return false;
    }
    // A probe's Send indication must fit the host's queue slot beside its STUN.
    out = RelayRoute{static_cast<u32>(under), route.server,
                     route.dont_fragment ? static_cast<u32>(kIceHostSlotBytes - kTurnSendIndicationBytes) : 0U,
                     route.stream};
    return true;
}

RelayWrap IceHost::wrap(u32 socket, const Endpoint& peer, cont::Span<u8> datagram, Ecn ecn, u64 now_ns, RelayHint& hint,
                        RelayRoute& out) noexcept
{
    // The route and channel found for this sender's last datagram, while the relay's routes and the binding stand: a
    // datagram costs no search (S92).
    if (m_relay != nullptr && hint.routes == m_relay->routes() && hint.socket == socket && now_ns < hint.until_ns &&
        hint.peer == peer && turn_wrap_channel_data(hint.channel, datagram))
    {
        if (hint.route.stream)
        {
            return stream_out(socket, datagram);
        }
        out = hint.route;
        ++m_counters.relayed_wrapped;
        return RelayWrap::Wrapped;
    }
    hint = RelayHint{};
    RelayRoute route;
    u64 until = 0U;
    if (datagram.size() < kRelayHeaderBytes || !relayed_route(socket, route))
    {
        ++m_counters.relayed_dropped;
        return RelayWrap::Dropped;
    }
    const u16 channel = m_relay->channel(socket - kFirstRelayedSocket, peer, now_ns, until);
    if (channel != 0U && turn_wrap_channel_data(channel, datagram))
    {
        hint = RelayHint{m_relay->routes(), until, socket, peer, channel, route};
        if (route.stream)
        {
            return stream_out(socket, datagram);
        }
        out = route;
        ++m_counters.relayed_wrapped;
        return RelayWrap::Wrapped;
    }
    // Before the channel is bound (RFC 8656 section 11).
    return indicate(socket, peer, datagram.subspan(kRelayHeaderBytes), ecn, now_ns, false);
}

RelayWrap IceHost::stream_out(u32 socket, cont::ConstSpan<u8> datagram) noexcept
{
    // The connection writes it padded at once, or queues it behind a blocked write; with no room it is dropped whole as
    // a full path drops a datagram, and QUIC's recovery answers for it.
    const u32 entry = (socket - kFirstRelayedSocket) / 2U;
    if (m_stream[entry]->send(datagram))
    {
        ++m_counters.relayed_streamed;
        return RelayWrap::Sent;
    }
    ++m_counters.relayed_dropped;
    // A write that failed ended the connection: the next turn, at once, tells the relay.
    m_stream_busy = m_stream_busy || m_stream[entry]->state() == TurnStreamState::Closed;
    return RelayWrap::Dropped;
}

u32 IceHost::relayed_too_big(const ReceivedDatagram& report, RelayedDatagram& relayed) noexcept
{
    TurnQuote quote;
    if (m_relay == nullptr || !turn_read_quote(report.storage.first(report.size), quote))
    {
        return 0U;
    }
    // The allocation whose 5-tuple the report came back on: its server, from the set's socket under it. ChannelData
    // names its peer by the channel that allocation holds.
    for (u32 number = 0U; number < kIceRelayedSockets; ++number)
    {
        // A stream allocation's leg is its connection, which no datagram socket's report quotes, even when its server
        // is also one over UDP from the same base.
        IceRelayRoute route;
        if (!m_relay->relayed_route(number, route) || route.stream || !(route.server == report.peer) ||
            socket_of(route.base) != static_cast<isize>(report.socket))
        {
            continue;
        }
        Endpoint peer = quote.peer;
        const TurnClient* const client = m_relay->client(route.relayed);
        if (client == nullptr || (quote.channel != 0U && !client->channel_peer(quote.channel, peer)))
        {
            return 0U;
        }
        // QUIC's limit is the largest probe that leg carries, a Send indication of this client's toward the peer's
        // family (S92 decision 2): a report leaving none is no limit.
        const usize room = client->indication_room(peer.address.family, report.too_big);
        if (route.relayed.address.family == peer.address.family && room != 0U)
        {
            relayed = RelayedDatagram{quote.data, peer, kFirstRelayedSocket + number, Ecn::NotEct};
            return static_cast<u32>(room);
        }
    }
    return 0U;
}

RelayWrap IceHost::probe(u32 socket, const Endpoint& peer, cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns) noexcept
{
    RelayRoute route;
    if (!relayed_route(socket, route) || datagram.size() > route.probe_bytes)
    {
        ++m_counters.relayed_dropped;
        return RelayWrap::Dropped;
    }
    const RelayWrap sent = indicate(socket, peer, datagram, ecn, now_ns, true);
    m_counters.relayed_probes += (sent == RelayWrap::Sent) ? 1U : 0U;
    return sent;
}

RelayWrap IceHost::indicate(u32 socket, const Endpoint& peer, cont::ConstSpan<u8> datagram, Ecn ecn, u64 now_ns,
                            bool dont_fragment) noexcept
{
    // Queued on the floor-free path of the host's own datagrams, toward a pair a session still using the relay
    // carries. The relay's own check is per address (a permission's), and it keeps a leaver's while another session
    // checks (S89's prune).
    Endpoint relayed;
    const auto carried = [&](const Entry& entry)
    {
        return entry.relayed && entry.agent->carries(relayed, peer);
    };
    if (!base_of(socket, relayed) || !std::ranges::any_of(cont::ConstSpan<Entry>(m_sessions, m_session_end), carried))
    {
        ++m_counters.relayed_dropped;
        return RelayWrap::Dropped;
    }
    const u64 routes = m_relay->routes();
    const TurnSend sent = m_relay->send(relayed, peer, datagram, ecn, now_ns, dont_fragment);
    note_routes(routes);
    m_counters.relayed_indicated += (sent == TurnSend::Sent && !dont_fragment) ? 1U : 0U;
    m_counters.relayed_dropped += (sent == TurnSend::Sent) ? 0U : 1U;
    return (sent == TurnSend::Sent) ? RelayWrap::Sent : RelayWrap::Dropped;
}

void IceHost::note_routes(u64 routes) noexcept
{
    // A send runs the allocation's timers, where its lifetime may pass: what ended reaches the sessions at this turn's
    // timers, and its socket stops taking channel data at once.
    if (m_relay->routes() != routes)
    {
        read_allocations();
        m_relay_due = true;
    }
}

void IceHost::on_addresses(cont::ConstSpan<HostAddress> addresses, bool complete, u64 now_ns) noexcept
{
    // What the host would offer a new session now: the wanted addresses and each base's rank come from it.
    IceGathered offered[kIceMaxLocal];
    const usize offers = ice_host_candidates(addresses, m_ipv6_only, cont::Span<IceGathered>(offered));
    const auto rank_of = [&](const IpAddress& address)
    {
        for (usize index = 0U; index < offers; ++index)
        {
            if (offered[index].address.address == address)
            {
                return offered[index].local_preference;
            }
        }
        return u16{0};
    };
    for (u32 socket = 0U; socket < m_sockets.size(); ++socket)
    {
        const u32 bit = 1U << socket;
        if (((m_free | m_closing) & bit) != 0U)
        {
            continue;
        }
        const Endpoint& base = m_bases[socket];
        m_rank[socket] = rank_of(base.address);
        if ((m_opening & bit) != 0U)
        {
            // No longer offered, or closed by another hand, before the loop took it up: free again, never a base.
            if (m_rank[socket] == 0U || !m_sockets[socket].is_open())
            {
                if (m_sockets[socket].is_open())
                {
                    m_slots->close(socket);
                }
                m_opening &= ~bit;
                m_free |= bit;
                m_bases[socket] = Endpoint{};
            }
            continue;
        }
        const auto found =
            std::ranges::find_if(addresses, [&](const HostAddress& host) { return host.address == base.address; });
        const bool present = found != addresses.end();
        const bool absent = !base.address.is_unspecified() && !present && complete;
        const bool gone = absent || (present && found->unusable);
        if (gone != base_lost(socket))
        {
            if (gone)
            {
                lose(socket, now_ns);
            }
            else
            {
                m_lost &= ~bit;
                ++m_counters.bases_restored; // its socket, still bound to the address, serves the sessions added now
                if (m_relay != nullptr && m_relay->restore_base(base, now_ns))
                {
                    // Its allocations come back for the sessions still gathering: their gathering runs again, and
                    // its end is told again.
                    for (u32 session = 0U; session < m_session_end; ++session)
                    {
                        if (m_sessions[session].relayed && !m_relay->done(session))
                        {
                            m_sessions[session].gathered = false;
                        }
                    }
                }
            }
        }
        m_gone = (gone && absent) ? (m_gone | bit) : (m_gone & ~bit);
    }
    // The addresses offered that no socket holds, best first, each opened in a free slot.
    m_wanted_count = 0U;
    for (usize index = 0U; m_slots != nullptr && index < offers && m_wanted_count < kMaxSetSockets; ++index)
    {
        const bool held =
            std::ranges::any_of(cont::ConstSpan<Endpoint>(m_bases, m_sockets.size()),
                                [&](const Endpoint& base) { return base.address == offered[index].address.address; });
        if (!held)
        {
            m_wanted[m_wanted_count++] = offered[index];
        }
    }
    m_backoff_ns = kSlotRetryNs;
    open_slots(now_ns);
    read_allocations();
    // The events last: the application may restart or remove sessions from them. A session failing here leaves the
    // relay, and what that sends goes now.
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        report(session, now_ns);
    }
    flush();
}

void IceHost::lose(u32 socket, u64 now_ns) noexcept
{
    const Endpoint& base = m_bases[socket];
    m_lost |= 1U << socket;
    ++m_counters.bases_lost;
    m_counters.send_dropped += m_queue.discard(socket); // nothing leaves by it, also once it returns
    if (m_relay != nullptr)
    {
        // Its relayed candidates reach the sessions as lost at their next poll, which every agent's lose_base() below
        // brings to the next turn.
        static_cast<void>(m_relay->lose_base(base));
    }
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

void IceHost::open_slots(u64 now_ns) noexcept
{
    m_retry_ns = kNeverNs;
    const u32 count = m_sockets.size();
    for (u32 want = 0U; m_slots != nullptr && want < m_wanted_count; ++want)
    {
        const IpAddress& address = m_wanted[want].address.address;
        if (std::ranges::any_of(cont::ConstSpan<Endpoint>(m_bases, count),
                                [&](const Endpoint& base) { return base.address == address; }))
        {
            continue; // opened at an earlier turn
        }
        u32 free = 0U;
        for (u32 socket = 0U; socket < count; ++socket)
        {
            free |= (slot_free(socket) && !m_sockets[socket].is_open()) ? (1U << socket) : 0U;
        }
        const u32 slot = lowest(free, count);
        if (slot == kMaxSetSockets)
        {
            // Decision S84.9: a socket whose address is gone carries nothing, so it is closed for the address the
            // host gained, and opened once the loop has seen it close (SlotTurn::Closed), never under a turn's reads.
            const u32 reclaim = lowest(m_gone & ~m_closing, count);
            if (reclaim != kMaxSetSockets && m_closing == 0U)
            {
                m_slots->close(reclaim);
                m_closing |= 1U << reclaim;
                ++m_counters.slots_reclaimed;
            }
            return;
        }
        const SocketFeatures before = m_sockets.features();
        const bool opened = m_slots->open(slot, address);
        if (!opened || !m_sockets[slot].is_open() || weaker(m_sockets[slot].features(), before))
        {
            if (opened)
            {
                m_slots->close(slot);
                ++m_counters.slots_refused;
            }
            else
            {
                ++m_counters.slots_failed;
            }
            m_retry_ns = now_ns + m_backoff_ns;
            m_backoff_ns = (m_backoff_ns < kSlotRetryMaxNs / 2U) ? m_backoff_ns * 2U : kSlotRetryMaxNs;
            return;
        }
        m_free &= ~(1U << slot);
        m_opening |= 1U << slot;
        m_bases[slot] = m_sockets[slot].local_endpoint();
        m_rank[slot] = m_wanted[want].local_preference;
    }
}

void IceHost::offer(u32 socket) noexcept
{
    relay_base(socket); // its allocations are made for the sessions still gathering
    IceGathered host;
    host.address = m_bases[socket];
    host.base = host.address;
    host.conceal = m_conceal_gained;
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        Entry& entry = m_sessions[session];
        if (entry.agent == nullptr)
        {
            continue;
        }
        host.local_preference = free_preference(*entry.agent, m_rank[socket]);
        IceCandidate candidate;
        if (!entry.agent->add_local(host, candidate))
        {
            continue; // its candidates ended, it completed or failed, or its table is full: the agent's verdict
        }
        const bool gathers = entry.gatherer != nullptr && entry.gatherer->add_base(host);
        if (gathers || (entry.relayed && !m_relay->done(session)))
        {
            entry.gathered = false; // gathering runs again, and its end is told again
        }
        if (!host.conceal)
        {
            m_events.on_candidate(session, candidate, nullptr); // last: the application may remove the session
        }
    }
}

void IceHost::on_slot(u32 socket, SlotTurn turn, u64 now_ns) noexcept
{
    const u32 bit = 1U << socket;
    if (socket >= m_sockets.size())
    {
        return;
    }
    if (turn == SlotTurn::Taken)
    {
        if ((m_opening & bit) != 0U)
        {
            m_opening &= ~bit;
            ++m_counters.slots_opened;
            offer(socket);
        }
        return; // a slot the application opened stays no base
    }
    if (turn == SlotTurn::Refused)
    {
        if ((m_opening & bit) != 0U)
        {
            m_slots->close(socket);
            m_opening &= ~bit;
            m_free |= bit;
            m_bases[socket] = Endpoint{};
            ++m_counters.slots_refused;
            m_retry_ns = now_ns + m_backoff_ns;
            m_backoff_ns = (m_backoff_ns < kSlotRetryMaxNs / 2U) ? m_backoff_ns * 2U : kSlotRetryMaxNs;
        }
        return;
    }
    // Closed: a socket the host reclaimed, or a base the application closed in place, which is lost first.
    if (((m_free | m_closing | m_lost) & bit) == 0U)
    {
        lose(socket, now_ns);
    }
    if (m_relay != nullptr)
    {
        // Its 5-tuple is gone for good: the relay's entries for it serve later bases (restore_base never comes) once
        // each session read their relayed candidates lost, at the poll its agent's lose_base (lose) brought.
        static_cast<void>(m_relay->remove_base(m_bases[socket]));
    }
    m_closing &= ~bit;
    m_lost &= ~bit;
    m_gone &= ~bit;
    m_free |= bit;
    m_bases[socket] = Endpoint{};
    m_rank[socket] = 0U;
    m_retry_ns = (m_wanted_count != 0U) ? now_ns : m_retry_ns; // taken for a wanted address at this turn's timers
    read_allocations();
    for (u32 session = 0U; session < m_session_end; ++session)
    {
        report(session, now_ns);
    }
}

bool IceHost::carries(u32 socket, const Endpoint& peer) const noexcept
{
    Endpoint base;
    return base_of(socket, base) &&
           std::ranges::any_of(cont::ConstSpan<Entry>(m_sessions, m_session_end), [&](const Entry& entry)
                               { return entry.agent != nullptr && entry.agent->carries(base, peer); });
}

bool IceHost::granted(u32 socket, const Endpoint& peer, u64 now_ns, u32& hint) const noexcept
{
    Endpoint relayed;
    const bool relaying = is_relayed_socket(socket);
    if (relaying ? !base_of(socket, relayed) : !serves(socket))
    {
        return false;
    }
    const Endpoint& base = relaying ? relayed : m_bases[socket];
    const auto consents = [&](u32 session)
    {
        const IceAgent* const agent = m_sessions[session].agent;
        return agent != nullptr && agent->consent(base, peer, now_ns);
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
    // A full agent's relayed checks ask the host's relay for their permissions (section 7.2.1): any other keeper
    // would answer for allocations this host never sends through.
    if (!ready() || agent == nullptr || !agent->ready() ||
        (session.gatherer != nullptr && &session.gatherer->pacer() != &agent->pacer()) ||
        session_of(agent->local_ufrag()) >= 0 || (!agent->lite() && agent->permits() != m_relay))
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
    m_sessions[index] = Entry{agent, session.gatherer, agent->state()};
    m_session_end = (index + 1U > m_session_end) ? index + 1U : m_session_end;
    agent->pacer().floor = m_floor;
    // A lite agent takes host candidates alone (section 5.2): it holds no allocation. One that already completed or
    // failed takes none either: no change of its state would ever complete or end its use, and section 8.3.1's
    // release would wait for it.
    m_sessions[index].relayed = m_relay != nullptr && !agent->lite() && agent->state() == IceState::Running &&
                                m_relay->join(index, agent->pacer(), session.gatherer);
    for (const IceGathered& host : hosts)
    {
        IceCandidate candidate;
        if (agent->add_local(host, candidate) && !host.conceal)
        {
            m_events.on_candidate(index, candidate, nullptr);
        }
        if (session.gatherer != nullptr)
        {
            static_cast<void>(session.gatherer->add_base(host));
        }
    }
    return static_cast<isize>(index);
}

void IceHost::leave(u32 session, u64 now_ns) noexcept
{
    if (m_sessions[session].relayed)
    {
        m_sessions[session].relayed = false;
        m_relay->leave(session, now_ns); // the user's pacer and gatherer are no longer the relay's from here on
        read_allocations();
    }
}

void IceHost::remove(u32 session) noexcept
{
    if (session >= kIceMaxSessions || session >= m_session_end || m_sessions[session].agent == nullptr)
    {
        return;
    }
    if (m_sessions[session].relayed)
    {
        // What leaving sends (section 8.3.1's deletes, a retry the relay's own Ta now pays) claims the floor now and
        // leaves now, not at the next turn beside that turn's own new transactions.
        leave(session, m_clock->monotonic_ns());
        flush();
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
    if (session >= m_session_end || m_sessions[session].agent == nullptr || next.agent == nullptr)
    {
        return -1;
    }
    // Sections 6.1.1 and 9: the roles are kept, unless either side changes between full and lite, when the next
    // generation takes the role section 6.1.1 gives (IceConfig::role).
    const IceAgent& previous = *m_sessions[session].agent;
    const bool redetermined = next.agent->lite() != previous.lite() || next.agent->peer_lite() != previous.peer_lite();
    if (!redetermined && next.agent->role() != previous.role())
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
        take_candidate(session, gathered, &gathered.base);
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

void IceHost::take_candidate(u32 session, const IceGathered& gathered, const Endpoint* related) noexcept
{
    IceCandidate candidate;
    if (m_sessions[session].agent->add_local(gathered, candidate) && !gathered.conceal)
    {
        m_events.on_candidate(session, candidate, related);
    }
}

void IceHost::take_relay_events(u32 session, u64 now_ns) noexcept
{
    IceRelayEvent event;
    // A handler may remove the session (which leaves the relay) from on_candidate.
    while (m_sessions[session].relayed && m_relay->next(session, event))
    {
        if (event.kind == IceRelayEventKind::Candidate)
        {
            // A lost candidate stays in the agent's table, so an allocation made anew in its entry (expired, lost, or
            // a closed base's entry taken by the next) takes the relay's preference kIceRelayedSockets lower until it
            // is free in this session: every priority unique (RFC 8445 section 5.1.2.1), as a gained base's
            // (free_preference).
            IceGathered relayed = event.candidate;
            while (relayed.type == IceCandidateType::Relayed && relayed.local_preference >= kIceRelayedSockets &&
                   m_sessions[session].agent->preference_used(IceCandidateType::Relayed, relayed.local_preference))
            {
                relayed.local_preference = static_cast<u16>(relayed.local_preference - kIceRelayedSockets);
            }
            take_candidate(session, relayed, &event.related);
        }
        else
        {
            static_cast<void>(m_sessions[session].agent->lose_base(event.candidate.address, now_ns));
        }
    }
}

void IceHost::report(u32 session, u64 now_ns) noexcept
{
    Entry& entry = m_sessions[session];
    if (entry.agent == nullptr)
    {
        return;
    }
    // Gathering ends once the gatherer's first transactions and the relay's first Allocates for the session did.
    const bool gathered = (entry.gatherer != nullptr || entry.relayed) && !entry.gathered &&
                          (entry.gatherer == nullptr || entry.gatherer->done()) &&
                          (!entry.relayed || m_relay->done(session));
    const IceState state = entry.agent->state();
    const bool changed = state != entry.state;
    entry.gathered = entry.gathered || gathered;
    entry.state = state;
    if (changed && state != IceState::Running && entry.gatherer != nullptr)
    {
        entry.gatherer->stop();
    }
    Endpoint base;
    Endpoint remote;
    if (changed && entry.relayed && state == IceState::Completed && entry.agent->selected(base, remote))
    {
        m_relay->complete(session, base, remote, now_ns); // a relayed base binds its channel (section 7.2.1)
        read_allocations();
    }
    else if (changed && state == IceState::Failed)
    {
        leave(session, now_ns); // its allocations' release waits for no failed session (section 8.3.1)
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

void IceHost::queue(const Endpoint& from, const Endpoint& to, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    const isize socket = socket_of(from);
    const cont::Span<u8> room = (socket >= 0) ? m_queue.room(static_cast<u32>(socket)) : cont::Span<u8>();
    if (room.size() < bytes.size())
    {
        ++m_counters.send_dropped; // the path would have lost it as well: its transaction retransmits
        return;
    }
    std::memcpy(room.data(), bytes.data(), bytes.size());
    static_cast<void>(m_queue.push(bytes.size(), to, ecn, static_cast<u32>(socket)));
}

void IceHost::flush() noexcept
{
    const SendFlush flushed = m_queue.flush(m_sockets);
    m_counters.sent += flushed.sent;
    m_counters.send_dropped += flushed.dropped;
}

void IceHost::RelayOutput::to_server(const Endpoint& base, const Endpoint& server, cont::ConstSpan<u8> bytes,
                                     Ecn ecn) noexcept
{
    host->queue(base, server, bytes, ecn);
}

void IceHost::RelayOutput::to_stream(u32 entry, const Endpoint& base, const Endpoint& server,
                                     cont::ConstSpan<u8> bytes) noexcept
{
    host->to_stream(entry, base, server, bytes);
}

void IceHost::RelayOutput::end_stream(u32 entry, bool reset) noexcept
{
    // The relay ended it: nothing of this connection's end is told back.
    if (entry < kIceMaxRelays && host->m_stream[entry] != nullptr)
    {
        host->m_stream[entry]->close(reset);
        host->m_stream_live &= ~(1U << entry);
    }
}

void IceHost::to_stream(u32 entry, const Endpoint& base, const Endpoint& server, cont::ConstSpan<u8> bytes) noexcept
{
    TurnStream* const stream = (entry < kIceMaxRelays) ? m_stream[entry] : nullptr;
    if (stream == nullptr)
    {
        ++m_counters.stream_dropped;
        return;
    }
    // A connection the relay has not heard end takes what it sends, or drops it once ended until the end is told: a
    // new connection then would carry the old allocation's requests on a 5-tuple that holds none. The next turn comes
    // at once, to look at a new connection or tell an end (a connect or write that failed, a request with no room).
    m_stream_busy = true;
    const u32 bit = 1U << entry;
    if ((m_stream_live & bit) == 0U)
    {
        m_stream_live |= bit; // a connection that cannot start ends Closed, told at the next turn
        SocketError error = SocketError::None;
        if (!stream->open(server, base.address, error))
        {
            ++m_counters.stream_dropped;
            return;
        }
        ++m_counters.streams_opened;
    }
    m_counters.stream_dropped += stream->send(bytes) ? 0U : 1U;
}

void IceHost::look_streams() noexcept
{
    StreamReady ready[kIceMaxRelays];
    const usize count = m_streams->wait(cont::Span<StreamReady>(ready), 0U);
    for (usize index = 0U; index < count; ++index)
    {
        const u32 entry = ready[index].token;
        if (entry < kIceMaxRelays && ((m_stream_live >> entry) & 1U) != 0U)
        {
            m_stream[entry]->serve(ready[index].ready);
        }
    }
    m_stream_busy = m_stream_busy || count != 0U;
}

void IceHost::tell_stream_ends(u64 now_ns) noexcept
{
    for (u32 entry = 0U; entry < kIceMaxRelays; ++entry)
    {
        const u32 bit = 1U << entry;
        if ((m_stream_live & bit) != 0U && m_stream[entry]->state() == TurnStreamState::Closed)
        {
            m_stream_live &= ~bit;
            ++m_counters.streams_ended;
            static_cast<void>(m_relay->on_stream_closed(entry, now_ns));
            m_relay_due = true; // its candidates lost reach the sessions at this turn's timers
        }
    }
}

bool IceHost::next_streamed(u64 now_ns, ReceivedDatagram& out) noexcept
{
    if (m_stream_live == 0U)
    {
        return false;
    }
    if (!m_stream_looked)
    {
        m_stream_looked = true;
        m_stream_at = 0U;
        look_streams();
    }
    for (; m_stream_at < kIceMaxRelays; ++m_stream_at)
    {
        const u32 entry = m_stream_at;
        cont::Span<u8> message;
        while (((m_stream_live >> entry) & 1U) != 0U && m_stream[entry]->next(message))
        {
            IceRelayed inner;
            const IceRelayResult result = m_relay->on_stream(entry, message, now_ns, inner);
            if (result == IceRelayResult::Ignored)
            {
                ++m_counters.unmatched;
                continue;
            }
            m_relay_due = true; // an answer, or what the relay found or lost, reaches the sessions at the timers
            RelayedDatagram quic;
            take_turn(result, inner, now_ns, quic);
            const auto start = reinterpret_cast<std::uintptr_t>(message.data());
            const auto inside = reinterpret_cast<std::uintptr_t>(quic.bytes.data());
            if (quic.bytes.empty() || quic.bytes.size() > message.size() || inside < start ||
                inside - start > message.size() - quic.bytes.size())
            {
                continue;
            }
            // In place, at the next call's stead: the connection keeps the message until next() moves past it.
            out = ReceivedDatagram{};
            out.storage = message.subspan(static_cast<usize>(inside - start), quic.bytes.size());
            out.size = quic.bytes.size();
            out.peer = quic.peer;
            out.socket = quic.socket;
            m_stream_busy = true; // the turn's budget may end here, leaving messages for the next turn
            return true;
        }
    }
    tell_stream_ends(now_ns);
    return false;
}

void IceHost::send(const IceTransmit& transmit, u64 now_ns) noexcept
{
    // From a relayed base: through its allocation (a check waits there for its permission, section 7.2.1).
    if (m_relay != nullptr && m_relay->client(transmit.from) != nullptr)
    {
        const u64 routes = m_relay->routes();
        const TurnSend sent = m_relay->send(transmit.from, transmit.to, transmit.bytes, Ecn::NotEct, now_ns);
        note_routes(routes);
        ++((sent == TurnSend::Sent) ? m_counters.relayed_sent : m_counters.send_dropped);
        return;
    }
    queue(transmit.from, transmit.to, transmit.bytes, Ecn::NotEct);
}

void IceHost::on_stun(const ReceivedDatagram& datagram, u64 now_ns, RelayedDatagram& relayed) noexcept
{
    ++m_counters.received;
    const cont::ConstSpan<u8> bytes = datagram.storage.first(datagram.size);
    StunMessage message;
    if (!serves(datagram.socket) || message.parse(bytes) != StunRefusal::None)
    {
        ++m_counters.unmatched;
        return;
    }
    const Endpoint& base = m_bases[datagram.socket];
    if (message.method() == iana::kStunMethodBinding)
    {
        // A STUN server's Binding answers go to the gatherers even when it is also a TURN server (RFC 8656 section
        // 7.2's servers answer both), so Binding is ICE's and the gatherers' alone.
        m_counters.unmatched += take_stun(base, datagram.peer, bytes, message, now_ns) ? 0U : 1U;
        return;
    }
    IceRelayed inner;
    const IceRelayResult result = (m_relay != nullptr)
                                      ? m_relay->on_datagram(base, datagram.peer, bytes, datagram.ecn, now_ns, inner)
                                      : IceRelayResult::Ignored;
    if (result == IceRelayResult::Ignored)
    {
        ++m_counters.unmatched;
        return;
    }
    read_allocations(); // an Allocate answered, or an allocation ended
    m_relay_due = true; // what it found or lost reaches the sessions at this turn's timers
    take_turn(result, inner, now_ns, relayed);
}

bool IceHost::on_channel(const ReceivedDatagram& datagram, u64 now_ns, RelayedDatagram& relayed) noexcept
{
    if (m_relay == nullptr || !serves(datagram.socket))
    {
        return false;
    }
    IceRelayed inner;
    const u64 routes = m_relay->routes();
    const IceRelayResult result = m_relay->on_datagram(
        m_bases[datagram.socket], datagram.peer, datagram.storage.first(datagram.size), datagram.ecn, now_ns, inner);
    if (result == IceRelayResult::Ignored)
    {
        return false; // QUIC's: not from a server the base allocated on
    }
    // Channel data that was no peer's datagram ran the allocation's timers, where its lifetime may pass.
    note_routes(routes);
    take_turn(result, inner, now_ns, relayed); // a peer's datagram, or channel data the relay drops
    return true;
}

void IceHost::take_turn(IceRelayResult result, const IceRelayed& relayed, u64 now_ns, RelayedDatagram& quic) noexcept
{
    ++m_counters.turn_received;
    if (result != IceRelayResult::Data || relayed.bytes.empty())
    {
        m_counters.relayed_unrouted += (result == IceRelayResult::Data) ? 1U : 0U;
        return;
    }
    // A peer's datagram relayed (RFC 9443 section 3 within): STUN reaches the session as on the relayed base, QUIC
    // the loop as received on the relayed base's socket (S92), anything else is dropped.
    const IceDatagram kind = ice_demultiplex(relayed.bytes[0], false);
    const isize socket = (kind == IceDatagram::Quic) ? socket_of(relayed.base) : isize{-1};
    if (socket >= 0 && is_relayed_socket(static_cast<u32>(socket)))
    {
        quic = RelayedDatagram{relayed.bytes, relayed.source, static_cast<u32>(socket), relayed.ecn};
        ++m_counters.relayed_quic;
        return;
    }
    StunMessage message;
    if (kind != IceDatagram::Stun || message.parse(relayed.bytes) != StunRefusal::None ||
        message.method() != iana::kStunMethodBinding ||
        !take_stun(relayed.base, relayed.source, relayed.bytes, message, now_ns))
    {
        ++m_counters.relayed_unrouted;
        return;
    }
    ++m_counters.relayed_received;
}

bool IceHost::take_stun(const Endpoint& base, const Endpoint& peer, cont::ConstSpan<u8> bytes,
                        const StunMessage& message, u64 now_ns) noexcept
{
    if (message.klass() == StunClass::Indication)
    {
        return true; // a keepalive (section 11), which needs nothing
    }
    if (message.klass() == StunClass::Request)
    {
        StunAttribute username;
        const isize session =
            message.find(iana::kStunAttributeUsername, username) ? session_of(username.value) : isize{-1};
        if (session < 0)
        {
            return false; // never answered: an unauthenticated source learns nothing and draws nothing
        }
        const IceTransmit reply = m_sessions[static_cast<usize>(session)].agent->on_datagram(
            base, peer, bytes, now_ns, cont::Span<u8>(m_scratch));
        if (!reply.bytes.empty())
        {
            send(reply, now_ns);
        }
        report(static_cast<u32>(session), now_ns);
        return true;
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
            const IceGatherResult result = entry.gatherer->on_datagram(base, peer, bytes, now_ns, gathered);
            if (result == IceGatherResult::Candidate)
            {
                take_candidate(session, gathered, &gathered.base);
            }
            if (result != IceGatherResult::Ignored)
            {
                report(session, now_ns);
                return true;
            }
        }
        if (entry.agent->awaits(message))
        {
            static_cast<void>(entry.agent->on_datagram(base, peer, bytes, now_ns, cont::Span<u8>(m_scratch)));
            report(session, now_ns);
            return true;
        }
    }
    return false;
}

void IceHost::read_allocations() noexcept
{
    u32 channels = 0U;
    for (u32 socket = 0U; m_relay != nullptr && socket < m_sockets.size(); ++socket)
    {
        channels |= (serves(socket) && m_relay->allocated_on(m_bases[socket])) ? (1U << socket) : 0U;
    }
    m_channels = channels;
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
        send(transmit, now_ns);
    }
    // The relay's candidates before the agent's poll, so they are paired at once.
    take_relay_events(session, now_ns);
    while (m_sessions[session].agent != nullptr)
    {
        const IceTransmit transmit = m_sessions[session].agent->poll(now_ns, out);
        if (transmit.bytes.empty())
        {
            break;
        }
        send(transmit, now_ns);
    }
    if (m_sessions[session].agent == nullptr)
    {
        return; // removed by the application from a candidate's event
    }
    // What the polls left holds until the session changes again; the events come after, so a change their handlers
    // make is one (on_timers then asks for the next turn at once).
    Entry& entry = m_sessions[session];
    const u64 gatherer = (entry.gatherer != nullptr) ? entry.gatherer->deadline_ns() : kNeverNs;
    const u64 agent = entry.agent->deadline_ns();
    entry.due_ns = (gatherer < agent) ? gatherer : agent;
    entry.revision = revision_of(entry);
    report(session, now_ns);
}

u32 IceHost::wait_handles(cont::Span<u64> out) noexcept
{
    static_assert(kMaxWaitAlso >= 2U, "the watch's handle and the stream set's");
    const bool streaming = m_stream_live != 0U;
    if (m_watch == nullptr && !streaming)
    {
        return 0U;
    }
    out[0] = (m_watch != nullptr) ? m_watch->wait_handle() : kNoWaitHandle;
    if (!streaming)
    {
        return 1U;
    }
    out[1] = m_streams->wait_handle();
    return 2U;
}

void IceHost::on_wake(u32 woken) noexcept
{
    if (m_watch != nullptr && (woken & 1U) != 0U)
    {
        m_watch->notice();
    }
    if (m_streams != nullptr && (woken & 2U) != 0U)
    {
        m_streams->woken();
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
    if (now_ns >= m_retry_ns)
    {
        open_slots(now_ns);
    }
    // The relay at its deadline and after a datagram it took: what it found or lost for a session (candidates,
    // permissions a waiting check needs) has that session polled at this turn.
    if (m_relay != nullptr && (m_relay_due || now_ns >= m_relay->deadline_ns()))
    {
        m_relay->poll(now_ns);
        m_relay_due = false;
        read_allocations();
        for (u32 session = 0U; session < m_session_end; ++session)
        {
            m_sessions[session].revision = m_sessions[session].relayed ? kNeverNs : m_sessions[session].revision;
        }
    }
    flush();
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
    flush();
    // The stream set is looked at again at the next turn: at once while this turn's look reported a connection or left
    // messages (it reports again what is left), else when the loop's wait finds its handle ready.
    const bool streams_now = m_stream_live != 0U && m_stream_busy;
    m_stream_looked = false;
    m_stream_busy = false;
    u64 next = (m_queue.queued() != 0U) ? now_ns + kSendRetryNs : kNeverNs;
    next = streams_now ? now_ns : next;
    next = (m_watch != nullptr && m_watch->deadline_ns() < next) ? m_watch->deadline_ns() : next;
    next = (m_retry_ns < next) ? m_retry_ns : next;
    if (m_relay != nullptr)
    {
        next = (m_relay->deadline_ns() < next) ? m_relay->deadline_ns() : next;
    }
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
