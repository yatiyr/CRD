// crd-net -- what the two QUIC hosts share: the connections behind an I/O loop (4.2a;
// docs/design/network-foundation.md#quic-client).

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/quic_host.hpp>
#include <crd/net/stun.hpp>

#include <cstring>
#include <new>

namespace crd::net
{
static_assert(kMaxSetSockets <= kQuicMaxPaths, "a connection knows a path through each socket of its host");

namespace
{
// A peer address as m_peer_paths keys it: the address's own bytes, then the port (6 or 18 bytes, so the families
// never meet). The scope is left out: the walk compares whole endpoints.
struct PathKey
{
    u8 bytes[18] = {};
    usize size = 0U;

    [[nodiscard]] cont::ConstSpan<u8> view() const noexcept { return cont::ConstSpan<u8>(bytes, size); }
};

[[nodiscard]] PathKey path_key(const Endpoint& peer) noexcept
{
    PathKey key;
    const cont::ConstSpan<u8> address = peer.address.view();
    std::memcpy(key.bytes, address.data(), address.size());
    key.bytes[address.size()] = static_cast<u8>(peer.port >> 8U);
    key.bytes[address.size() + 1U] = static_cast<u8>(peer.port & 0xFFU);
    key.size = address.size() + 2U;
    return key;
}

bool limits_valid(const QuicHostLimits& limits) noexcept
{
    return limits.connections != 0U && limits.connections <= kQuicMaxHostConnections && limits.send_retry_ns != 0U &&
           limits.datagram_bytes >= kQuicMinInitialDatagram && limits.receive_bytes >= kQuicMinInitialDatagram &&
           limits.receive_bytes <= kMaxUdpPayloadV6 && limits.path_ids != 0U && limits.path_ids <= kQuicMaxPaths;
}

// The room a host with a relay leaves before every datagram it writes (S92): ChannelData's header at its end for a
// relayed one. 16 bytes, not the header's 4, so each datagram starts where a slot does modulo 16, as without a relay
// (the loopback board's fixed 64 KiB rows lost 2% with slots and datagrams moved 4 bytes apart).
constexpr usize kRelayRoom = 16U;
static_assert(kRelayRoom >= kRelayHeaderBytes, "the room holds ChannelData's header");

// A queue slot: the room, then the largest datagram, a multiple of the room so every slot keeps the first's alignment;
// a direct path keeps its whole size.
[[nodiscard]] usize slot_bytes(usize datagram_bytes) noexcept
{
    return (datagram_bytes + (2U * kRelayRoom) - 1U) / kRelayRoom * kRelayRoom;
}

// The lowest socket whose bit `held` leaves clear.
[[nodiscard]] u32 lowest_clear(u32 held) noexcept
{
    u32 socket = 0U;
    while (((held >> socket) & 1U) != 0U)
    {
        ++socket;
    }
    return socket;
}
} // namespace

QuicHost::QuicHost(memory::IAllocator& allocator, const SocketSet& sockets, ConnectionIdTable& routes,
                   const crypto::QuicResetKey& reset, QuicHostEvents& events, const QuicHostLimits& limits) noexcept
    : m_allocator(allocator), m_sockets(sockets), m_routes(routes), m_reset(reset), m_events(events), m_limits(limits),
      m_peer_tokens(allocator,
                    limits_valid(limits) ? limits.connections * limits.path_ids * kQuicHostTokensPerPath : 1U),
      m_peer_paths(allocator, limits_valid(limits) ? limits.connections : 1U),
      m_queue(allocator, limits.send_slots, slot_bytes(limits.datagram_bytes), sockets.size()), m_heap(allocator)
{
}

bool QuicHost::open_pool() noexcept
{
    const u32 count = m_limits.connections;
    if (m_slots != nullptr || !limits_valid(m_limits) || !m_sockets.ready() || !m_routes.ready() ||
        !m_peer_tokens.ready() || !m_peer_paths.ready() || !m_queue.ready())
    {
        return false;
    }
    Slot* const slots = memory::try_construct_array<Slot>(m_allocator, count);
    QuicConnection* const storage = memory::try_allocate_array<QuicConnection>(m_allocator, usize{count} + 1U);
    QuicRoutedIds* const ids = memory::try_allocate_array<QuicRoutedIds>(m_allocator, count);
    u32* const due = memory::try_construct_array<u32>(m_allocator, count);
    if (slots == nullptr || storage == nullptr || ids == nullptr || due == nullptr || !m_heap.init(count))
    {
        memory::destroy_array(m_allocator, slots, count);
        if (storage != nullptr)
        {
            memory::deallocate_array(m_allocator, storage);
        }
        if (ids != nullptr)
        {
            memory::deallocate_array(m_allocator, ids);
        }
        memory::destroy_array(m_allocator, due, count);
        return false;
    }
    for (u32 index = 0U; index < count; ++index)
    {
        ::new (static_cast<void*>(ids + index)) QuicRoutedIds(m_routes, m_reset, index, &m_peer_tokens);
        slots[index].cell = storage + index;
        slots[index].next_free = (index + 1U < count) ? index + 1U : kNoConnection;
    }
    m_slots = slots;
    m_storage = storage;
    m_spare = storage + count;
    m_ids = ids;
    m_due = due;
    m_free = 0U;
    return true;
}

QuicHost::~QuicHost()
{
    if (m_slots == nullptr)
    {
        return;
    }
    const u32 count = m_limits.connections;
    for (u32 index = 0U; index < count; ++index)
    {
        if (m_slots[index].connection != nullptr)
        {
            m_slots[index].connection->~QuicConnection(); // its IDs leave the table
        }
        m_ids[index].~QuicRoutedIds();
    }
    memory::destroy_array(m_allocator, m_slots, count);
    memory::deallocate_array(m_allocator, m_storage);
    memory::deallocate_array(m_allocator, m_ids);
    memory::destroy_array(m_allocator, m_due, count);
}

// ---- Building connections ----

QuicConnection* QuicHost::build(u32 index, QuicConnectionConfig config, const QuicPath& path) noexcept
{
    u8 seed[crypto::kPrfKeyBytes] = {};
    const Endpoint& peer = path.peer;
    config.ids = &m_ids[index];
    config.path = path;
    // A relayed path's datagrams carry ChannelData's header on the server's leg both ways (S92): what the loop reads
    // whole is 4 bytes less for the connection's own, and the path's sizes are the relayed socket's (limit()).
    const bool relayed = is_relayed_socket(path.socket);
    if (relayed && !socket_open(path.socket))
    {
        return nullptr;
    }
    const usize headroom = relayed ? kRelayHeaderBytes : 0U;
    if (config.parameters.max_udp_payload_size > m_limits.receive_bytes - headroom)
    {
        config.parameters.max_udp_payload_size = m_limits.receive_bytes - headroom; // what the loop reads whole
    }
    if (config.max_datagram_bytes > m_limits.datagram_bytes)
    {
        config.max_datagram_bytes = static_cast<u32>(m_limits.datagram_bytes);
    }
    config.path_limits = this;
    if (config.parameters.initial_max_path_id >= m_limits.path_ids)
    {
        config.parameters.initial_max_path_id = m_limits.path_ids - 1U; // the path IDs whose tokens the host watches
    }
    const SocketFeatures features = m_sockets.features();
    if (!features.ecn_marking)
    {
        config.ecn = false; // marks the socket would drop would only fail the path's validation
    }
    // Probes the host may fragment prove nothing (RFC 8899 section 3). An IPv6 path carries 1280 bytes.
    config.path_mtu_discovery = config.path_mtu_discovery && features.dont_fragment;
    if (peer.address.unmapped().family == AddressFamily::V6 && config.base_datagram_bytes < kQuicIpv6BaseDatagram)
    {
        config.base_datagram_bytes =
            (config.max_datagram_bytes < kQuicIpv6BaseDatagram) ? config.max_datagram_bytes : kQuicIpv6BaseDatagram;
    }
    if (config.entropy_seed.size() == sizeof(seed))
    {
        std::memcpy(seed, config.entropy_seed.data(), sizeof(seed));
        for (usize byte = 0U; byte < 8U; ++byte)
        {
            seed[byte] = static_cast<u8>(seed[byte] ^ static_cast<u8>(m_built >> (8U * byte)));
        }
        config.entropy_seed = cont::ConstSpan<u8>(seed, sizeof(seed)); // copied by the connection
    }
    ++m_built;
    QuicConnection* const connection = ::new (static_cast<void*>(m_spare)) QuicConnection(m_allocator, config);
    if (!connection->ready())
    {
        connection->~QuicConnection();
        return nullptr;
    }
    return connection;
}

QuicHandle QuicHost::start_keyed(QuicConnectionConfig config, const Endpoint& peer, const QuicKeyedStart& start,
                                 u64 now_ns) noexcept
{
    const u32 index = (m_slots != nullptr) ? m_free : kNoConnection;
    u8 local[crypto::kQuicMaxConnectionIdBytes] = {};
    const usize id_bytes = start.local_id_bytes;
    const cont::Span<u8> local_id(local, (id_bytes <= sizeof(local)) ? id_bytes : 0U);
    if (index == kNoConnection || local_id.empty() ||
        crypto::quic_keyed_connection_id(start.secret, config.side, local_id) != crypto::CryptoError::None ||
        m_routes.insert(local_id, index) != RouteError::None)
    {
        crypto::secure_zero(start.secret);
        return QuicHandle{};
    }
    config.tls = nullptr;
    config.tickets = nullptr;
    config.token = {};
    config.early_context = {};
    config.versions = {};
    config.after_version_negotiation = false;
    config.held_packets = 0U;
    QuicConnection* const connection = build(index, config, QuicPath{0U, peer});
    if (connection == nullptr || !connection->open_keyed(start, now_ns))
    {
        crypto::secure_zero(start.secret);
        if (connection != nullptr)
        {
            discard(*connection);
        }
        m_ids[index].retire(local_id);
        return QuicHandle{};
    }
    enlist(index, *connection, now_ns);
    return handle_of(index);
}

void QuicHost::discard(QuicConnection& connection) noexcept
{
    connection.~QuicConnection(); // in the spare, which stays the spare
}

void QuicHost::enlist(u32 index, QuicConnection& connection, u64 now_ns) noexcept
{
    Slot& slot = m_slots[index];
    m_free = slot.next_free;
    slot.next_free = kNoConnection;
    m_spare = slot.cell;
    slot.cell = &connection;
    slot.connection = &connection;
    slot.peer = connection.path().peer;
    slot.socket = connection.path().socket;
    slot.guard = Guard::Untried;
    slot.consent_hint = 0U;
    index_peer(index);
    ++m_live;
    schedule(index, now_ns);
}

void QuicHost::follow_path(u32 index) noexcept
{
    Slot& slot = m_slots[index];
    const QuicPath& path = slot.connection->path();
    const Endpoint peer = path.peer;
    slot.socket = path.socket;
    if (!(peer == slot.peer))
    {
        unindex_peer(index);
        slot.peer = peer;
        index_peer(index);
    }
}

void QuicHost::index_peer(u32 index) noexcept
{
    Slot& slot = m_slots[index];
    if (slot.peer.port == 0U)
    {
        return;
    }
    const PathKey key = path_key(slot.peer);
    const u32 head = m_peer_paths.find(key.view());
    if (head == kNoConnection)
    {
        static_cast<void>(m_peer_paths.insert(key.view(), index)); // room for every slot
        return;
    }
    slot.same_peer = m_slots[head].same_peer;
    m_slots[head].same_peer = index;
}

void QuicHost::unindex_peer(u32 index) noexcept
{
    Slot& slot = m_slots[index];
    if (slot.peer.port == 0U)
    {
        return;
    }
    const PathKey key = path_key(slot.peer);
    const u32 head = m_peer_paths.find(key.view());
    if (head == index)
    {
        static_cast<void>(m_peer_paths.erase(key.view()));
        if (slot.same_peer != kNoConnection)
        {
            static_cast<void>(m_peer_paths.insert(key.view(), slot.same_peer));
        }
    }
    else
    {
        u32 previous = head;
        while (previous != kNoConnection && m_slots[previous].same_peer != index)
        {
            previous = m_slots[previous].same_peer;
        }
        if (previous != kNoConnection)
        {
            m_slots[previous].same_peer = slot.same_peer;
        }
    }
    slot.same_peer = kNoConnection;
    slot.peer = Endpoint{};
}

void QuicHost::succeed(u32 index, QuicConnection& successor, u64 now_ns) noexcept
{
    Slot& slot = m_slots[index];
    slot.connection->~QuicConnection(); // its IDs leave the table; the successor's stay
    m_spare = slot.cell;
    slot.cell = &successor;
    slot.connection = &successor;
    schedule(index, now_ns);
}

// ---- The loop's events ----

void QuicHost::on_route(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns) noexcept
{
    QuicConnection* const connection = live_connection(decision.connection);
    if (connection == nullptr)
    {
        return;
    }
    const Slot& slot = m_slots[decision.connection];
    const QuicPath path{datagram.socket, datagram.peer};
    if (slot.peer.port != 0U && !(path == QuicPath{slot.socket, slot.peer}))
    {
        ++m_counters.foreign_path; // the connection validates the path or drops it (RFC 9000 section 9)
    }
    connection->receive(path, datagram.storage.first(datagram.size), datagram.ecn, now_ns);
    follow_path(decision.connection);
    schedule(decision.connection, now_ns);
}

void QuicHost::on_too_big(const ReceivedDatagram& report, u64 now_ns) noexcept
{
    const cont::ConstSpan<u8> quote = report.storage.first(report.size);
    u32 index = (m_slots != nullptr) ? m_peer_paths.find(path_key(report.peer).view()) : kNoConnection;
    for (; index != kNoConnection; index = m_slots[index].same_peer)
    {
        QuicConnection* const connection = m_slots[index].connection;
        if (connection != nullptr && m_slots[index].peer == report.peer &&
            connection->path_too_big(QuicPath{report.socket, report.peer}, quote, report.too_big, now_ns))
        {
            ++m_counters.too_big;
            schedule(index, now_ns);
            return;
        }
    }
    ++m_counters.too_big_refused;
}

bool QuicHost::on_unrouted(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns) noexcept
{
    if (m_slots == nullptr || decision.header.type != QuicPacketType::OneRtt || datagram.size < kQuicMinResetBytes)
    {
        return false;
    }
    const cont::ConstSpan<u8> whole = datagram.storage.first(datagram.size);
    const u32 index = m_peer_tokens.find(whole.last(kQuicResetTokenBytes));
    QuicConnection* const connection = live_connection(index);
    if (connection == nullptr || !(datagram.peer == m_slots[index].peer) || !connection->stateless_reset(whole, now_ns))
    {
        return false;
    }
    ++m_counters.peer_resets;
    schedule(index, now_ns);
    return true;
}

u64 QuicHost::on_timers(u64 now_ns) noexcept
{
    if (m_slots == nullptr)
    {
        return kNeverNs;
    }
    // The connections due now are taken first, so one served again at once waits for the next turn.
    const u32 due = m_heap.take_due(now_ns, cont::Span<u32>(m_due, m_limits.connections));
    for (u32 next = 0U; next < due; ++next)
    {
        if (m_slots[m_due[next]].connection != nullptr)
        {
            serve(m_due[next], now_ns);
        }
    }
    flush();
    after_turn(now_ns);
    u64 next = m_heap.next_due();
    if (m_queue.queued() != 0U && now_ns + m_limits.send_retry_ns < next)
    {
        next = now_ns + m_limits.send_retry_ns;
    }
    return next;
}

// ---- The application's side ----

QuicConnection* QuicHost::connection(QuicHandle handle) noexcept
{
    QuicConnection* const connection = live_connection(handle.slot);
    return (connection != nullptr && m_slots[handle.slot].generation == handle.generation) ? connection : nullptr;
}

void QuicHost::wake(QuicHandle handle) noexcept
{
    if (connection(handle) != nullptr)
    {
        schedule(handle.slot, 0U);
    }
}

QuicConnection* QuicHost::live_connection(u32 index) noexcept
{
    return (m_slots == nullptr || index >= m_limits.connections) ? nullptr : m_slots[index].connection;
}

QuicHandle QuicHost::handle_of(u32 index) const noexcept
{
    return QuicHandle{index, m_slots[index].generation};
}

const Endpoint& QuicHost::peer_of(u32 index) const noexcept
{
    return m_slots[index].peer;
}

bool QuicHost::socket_open(u32 socket) const noexcept
{
    // A relayed socket also needs QUIC's 1200 bytes behind ChannelData's header (RFC 9000 section 14).
    RelayRoute route;
    return is_relayed_socket(socket) ? m_relay != nullptr && m_relay->relayed_route(socket, route) &&
                                           m_limits.datagram_bytes >= kQuicMinInitialDatagram + kRelayHeaderBytes
                                     : socket < m_sockets.size() && m_sockets[socket].is_open();
}

QuicPathSizes QuicHost::limit(const QuicPath& path, const QuicPathSizes& own) const noexcept
{
    if (!is_relayed_socket(path.socket))
    {
        return own;
    }
    // ChannelData's header rides the server's leg (S92): the largest datagram is the host's less it (socket_open()
    // opens no relayed socket where that is under 1200 bytes), the base what both legs carry (the peer's in `own`; an
    // IPv6 server leg's 1280 bytes less the header, an IPv4 one's what QUIC takes of any IPv4 path: the peer's own
    // over IPv4, 1200 bytes beside an IPv6 peer; with no route standing, the IPv6 leg's). A server may fragment
    // ChannelData on the peer's leg, so the path searches only through a server that took DONT-FRAGMENT, by probes
    // the relay sends as Send indications carrying it, up to the largest such a probe holds (decision S92.2). Such a
    // search confirms its base by a probe too: an IPv6 leg is sure of 1280 bytes, which hold no indication of a probe
    // above QUIC's floor, so there it starts from the floor.
    static_assert(kQuicIpv6BaseDatagram < kQuicPmtuFloor + kStunHeaderBytes + (4U + 8U) + 4U + 4U,
                  "an IPv6 leg's least datagram holds no Send indication of a probe above the floor");
    RelayRoute route;
    const bool routed = m_relay != nullptr && m_relay->relayed_route(path.socket, route);
    const bool v4_leg = routed && route.server.address.unmapped().family == AddressFamily::V4;
    const bool searches = own.path_mtu_discovery && route.probe_bytes != 0U;
    QuicPathSizes sizes = own;
    u32 most = static_cast<u32>(m_limits.datagram_bytes - kRelayHeaderBytes);
    most = (route.probe_bytes != 0U && route.probe_bytes < most) ? route.probe_bytes : most;
    sizes.max_datagram_bytes = (most < own.max_datagram_bytes) ? most : own.max_datagram_bytes;
    const bool v6_peer = path.peer.address.unmapped().family == AddressFamily::V6;
    u32 server_leg = searches ? kQuicPmtuFloor : static_cast<u32>(kQuicIpv6BaseDatagram - kRelayHeaderBytes);
    if (v4_leg)
    {
        server_leg = v6_peer ? kQuicPmtuFloor : own.base_datagram_bytes;
    }
    const u32 base = (server_leg < own.base_datagram_bytes) ? server_leg : own.base_datagram_bytes;
    sizes.base_datagram_bytes = (base < sizes.max_datagram_bytes) ? base : sizes.max_datagram_bytes;
    sizes.path_mtu_discovery = searches;
    return sizes;
}

u32 QuicHost::relay_held(u32 held) const noexcept
{
    u32 out = 0U;
    for (u32 socket = kFirstRelayedSocket; socket < kFirstRelayedSocket + kMaxRelayedSockets; ++socket)
    {
        RelayRoute route;
        if (m_relay->relayed_route(socket, route) && !route.stream && ((held >> route.socket) & 1U) != 0U)
        {
            out |= 1U << socket;
        }
    }
    return out;
}

cont::Span<u8> QuicHost::room(u32 socket) noexcept
{
    RelayRoute route;
    const bool relayed = is_relayed_socket(socket);
    if (relayed && (m_relay == nullptr || !m_relay->relayed_route(socket, route)))
    {
        return {};
    }
    const u32 under = relayed ? route.socket : socket;
    cont::Span<u8> room = m_queue.room(under);
    if (room.empty())
    {
        flush();
        room = m_queue.room(under);
    }
    return (relayed && !room.empty()) ? room.subspan(kRelayHeaderBytes) : room;
}

void QuicHost::push(usize bytes, const Endpoint& peer, u32 socket, u64 now_ns) noexcept
{
    if (bytes == 0U)
    {
        return; // nothing written
    }
    if (!is_relayed_socket(socket))
    {
        static_cast<void>(m_queue.push(bytes, peer, Ecn::NotEct, socket)); // from room(socket)
        return;
    }
    // room(socket) found a route, so a relay stands and the slot it gave follows the header's room.
    RelayRoute route;
    RelayHint hint;
    static_cast<void>(m_relay->relayed_route(socket, route));
    queue_relayed(m_queue.room(route.socket), kRelayHeaderBytes, bytes, QuicPath{socket, peer}, Ecn::NotEct, false,
                  hint, now_ns);
}

// ---- Serving ----

bool QuicHost::replace(u32, QuicConnection&, u64) noexcept
{
    return false;
}

void QuicHost::release(u32, const QuicConnection&) noexcept {}

void QuicHost::after_turn(u64) noexcept {}

void QuicHost::serve(u32 index, u64 now_ns) noexcept
{
    Slot& slot = m_slots[index];
    QuicConnection& connection = *slot.connection;
    if (connection.next_timer_ns() <= now_ns)
    {
        connection.on_timeout(now_ns);
    }
    if (connection.state() != QuicConnectionState::Closed)
    {
        service(index, connection, now_ns);
    }
    follow_path(index); // a failed validation may have reverted the path
    // A slot with no peer yet has no one to send to: what a stranger's datagrams credited waits for the binding packet.
    const bool drained = slot.peer.port == 0U || drain(slot, now_ns);
    if (connection.state() == QuicConnectionState::Closed)
    {
        reclaim(index, now_ns);
        return;
    }
    u64 due = connection.next_timer_ns();
    // Held back, it is served again within the retry; a deadline already past (an ACK owed, a pacer's release) waits
    // for the socket too, not spinning at this instant.
    if (!drained && (due <= now_ns || now_ns + m_limits.send_retry_ns < due))
    {
        due = now_ns + m_limits.send_retry_ns;
    }
    schedule(index, due);
}

bool QuicHost::drain(Slot& slot, u64 now_ns) noexcept
{
    QuicConnection& connection = *slot.connection;
    if (slot.guard == Guard::Untried && m_consent != nullptr)
    {
        // Before its first datagram (RFC 7675 section 5.1), and never again: a lapsed path stays guarded.
        slot.guard = m_consent->carries(slot.socket, slot.peer) ? Guard::Consented : Guard::Free;
        m_counters.guarded += (slot.guard == Guard::Consented) ? 1U : 0U;
    }
    const bool guarded = slot.guard == Guard::Consented;
    // On a host with a relay every datagram is written behind the room ChannelData's header takes, whichever path
    // the connection picks (S92): a direct one is queued from after it.
    const usize headroom = (m_relay != nullptr) ? kRelayRoom : 0U;
    bool flushed = false;
    for (;;)
    {
        // The connection writes only for a socket the queue admits now (S33), so what it writes is always queued; a
        // relayed socket is held with the set's socket under it.
        const u32 held = m_queue.held();
        const u32 every = (1U << m_sockets.size()) - 1U;
        const u32 relayed_held = (held != 0U && headroom != 0U) ? relay_held(held) : 0U;
        const cont::Span<u8> room = (held == every) ? cont::Span<u8>() : m_queue.room(lowest_clear(held));
        const usize written = room.empty() ? 0U : connection.send(room.subspan(headroom), now_ns, held | relayed_held);
        if (written != 0U)
        {
            const QuicPath& path = connection.sent_path();
            if (guarded && !m_consent->granted(path.socket, path.peer, now_ns, slot.consent_hint))
            {
                ++m_counters.consent_refused; // written, never queued: lost on the path as the peer asked
                continue;
            }
            if (is_relayed_socket(path.socket))
            {
                queue_relayed(room, headroom, written, path, connection.marking(), connection.sent_probe(),
                              slot.relay_hint, now_ns);
            }
            else if (!m_queue.push(written, path.peer, connection.marking(), path.socket, headroom))
            {
                ++m_counters.send_dropped; // a path on a socket the set lacks
            }
            continue;
        }
        if (held != every && !connection.held_back())
        {
            return true;
        }
        if (flushed)
        {
            return false; // the host is busy: served again within send_retry_ns
        }
        flush(); // once: the sockets may take what waits, freeing room
        flushed = true;
    }
}

void QuicHost::queue_relayed(cont::Span<u8> room, usize at, usize written, const QuicPath& path, Ecn ecn, bool probe,
                             RelayHint& hint, u64 now_ns) noexcept
{
    // ChannelData's header goes in the room's last 4 bytes, just before the datagram; a probe leaves apart, carrying
    // DONT-FRAGMENT (decision S92.2).
    const usize header = at - kRelayHeaderBytes;
    RelayRoute route;
    RelayWrap wrapped = RelayWrap::Dropped;
    if (m_relay != nullptr)
    {
        wrapped = probe ? m_relay->probe(path.socket, path.peer, room.subspan(at, written), ecn, now_ns)
                        : m_relay->wrap(path.socket, path.peer, room.subspan(header, kRelayHeaderBytes + written), ecn,
                                        now_ns, hint, route);
    }
    if (wrapped == RelayWrap::Wrapped)
    {
        // The room was the queue's next free slot, which is the route's socket's while it admits it.
        ++(m_queue.push(kRelayHeaderBytes + written, route.server, ecn, route.socket, header)
               ? m_counters.relayed
               : m_counters.send_dropped);
        return;
    }
    m_counters.relay_dropped += (wrapped == RelayWrap::Dropped) ? 1U : 0U;
}

void QuicHost::flush() noexcept
{
    const SendFlush flushed = m_queue.flush(m_sockets);
    m_counters.datagrams_sent += flushed.sent;
    m_counters.send_dropped += flushed.dropped;
}

void QuicHost::reclaim(u32 index, u64 now_ns) noexcept
{
    Slot& slot = m_slots[index];
    m_heap.unschedule(index);
    if (replace(index, *slot.connection, now_ns))
    {
        return;
    }
    m_events.on_closed(handle_of(index), *slot.connection);
    release(index, *slot.connection);
    unindex_peer(index);
    slot.connection->~QuicConnection(); // its IDs leave the table
    slot.connection = nullptr;
    ++slot.generation;
    slot.next_free = m_free;
    m_free = index;
    --m_live;
    ++m_counters.closed;
}

void QuicHost::schedule(u32 index, u64 due_ns) noexcept
{
    m_heap.schedule(index, due_ns);
}

} // namespace crd::net
