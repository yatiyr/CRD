// crd-net -- TURN's server on the host's sockets (NET-REACH; docs/design/network-foundation.md#turn-host).

#include "train_split.hpp"

#include <crd/crypto/provider.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/connection_table.hpp>
#include <crd/net/quota.hpp>
#include <crd/net/turn_host.hpp>

#include <cstring>

namespace crd::net
{
namespace
{
// The slots one wait() reports at most; the rest are reported by the next.
constexpr u32 kReadableSlots = 64U;
// What a Data indication or ChannelData message adds to a peer's datagram at most, beside room for the server's
// answers: a staged datagram holds at most slot_bytes and this.
constexpr usize kStageHeadroom = 128U;
// The stage holds two of the host's longest trains, each datagram with its headroom (IoLoop's send queue holds as
// many): a train read whole and relayed to one peer leaves in one segmented send, never cut where a smaller stage
// fills. Its datagrams lie end to end in kStageBytes.
constexpr usize kStageDatagrams = 2U * kMaxTrainDatagrams;
constexpr usize kStageBytes = 2U * (kMaxTrainBytes + kMaxTrainDatagrams * kStageHeadroom);
// How long a TCP listener whose accept the host refused for a reason of its own (no descriptor left) rests: a level
// readiness would report it again at once.
constexpr u64 kListenerRestNs = 100000000U;
// The IP and UDP headers beside a UDP payload: a Packet Too Big report's payload bytes as the next hop's MTU.
constexpr u32 kV4Headers = 28U;
constexpr u32 kV6Headers = 48U;

[[nodiscard]] const IpAddress& relay_address(const TurnHostConfig& config, AddressFamily family) noexcept
{
    return (family == AddressFamily::V4) ? config.relay_v4 : config.relay_v6;
}

[[nodiscard]] IpAddress advertised_address(const TurnHostConfig& config, AddressFamily family) noexcept
{
    const IpAddress& advertised = (family == AddressFamily::V4) ? config.advertised_v4 : config.advertised_v6;
    return advertised.is_unspecified() ? relay_address(config, family) : advertised;
}

[[nodiscard]] bool relayed(const TurnHostConfig& config, AddressFamily family) noexcept
{
    const IpAddress& address = relay_address(config, family);
    return address.family == family && !address.is_unspecified();
}

[[nodiscard]] bool valid(const TurnHostConfig& config) noexcept
{
    return !config.listeners.empty() && config.listeners.size() <= kTurnMaxListeners && config.first_port >= 1024U &&
           config.first_port <= config.last_port && config.port_draws >= 1U && config.port_draws <= 65536U &&
           config.batch >= 1U && config.batch <= 1024U && config.batches_per_poll >= 1U && config.slot_bytes >= 1280U &&
           config.slot_bytes <= kMaxUdpPayloadV6 && config.max_wait_ns != 0U &&
           (!config.coalesce_receive || (config.train_slots >= 1U && config.train_slots <= kMaxTrainDatagrams)) &&
           (relayed(config, AddressFamily::V4) || relayed(config, AddressFamily::V6));
}

[[nodiscard]] bool valid_streams(const TurnHostConfig& config, bool sockets) noexcept
{
    if (config.tcp_listeners.empty())
    {
        return true;
    }
    return sockets && config.tcp_listeners.size() <= kTurnMaxListeners && config.connections >= 1U &&
           config.connections <= kTurnMaxConnections && config.stream_message_bytes >= 1280U &&
           config.stream_message_bytes <= kStunMaxBytes && config.stream_send_bytes >= 2U * kTurnStreamAnswerBytes &&
           config.stream_send_bytes <= (u32{1} << 24U) && config.stream_setup_ns != 0U &&
           config.stream_frame_ns != 0U && config.stream_drain_ns != 0U && config.source_setups >= 1U &&
           config.source_setups <= kTurnMaxConnections && config.source_ipv4_bits >= 1U &&
           config.source_ipv4_bits <= 32U && config.source_ipv6_bits >= 1U && config.source_ipv6_bits <= 128U;
}

// The prefix a stream connection's source is counted under, an IPv4-mapped address's as the IPv4 address it carries:
// four bytes against sixteen, so the families never share a count.
[[nodiscard]] IpAddress source_of(const TurnHostConfig& config, const IpAddress& client) noexcept
{
    const IpAddress address = client.unmapped();
    return address.prefix((address.family == AddressFamily::V4) ? config.source_ipv4_bits : config.source_ipv6_bits);
}

// Whether a message the server writes is an answer (a response or error response), not relayed data.
[[nodiscard]] bool answer(cont::ConstSpan<u8> bytes) noexcept
{
    return bytes.size() >= 2U && bytes[0] < 0x40U && (bytes[0] & 0x01U) != 0U; // the class's C1 bit
}
} // namespace

TurnServerHost::TurnServerHost(memory::IAllocator& allocator, const TransportClock& clock,
                               const TurnHostConfig& config) noexcept
    : m_allocator(allocator), m_clock(clock), m_config(config)
{
    start(true);
}

TurnServerHost::TurnServerHost(memory::IAllocator& allocator, const TransportClock& clock, const TurnHostConfig& config,
                               DatagramPoller& poller) noexcept
    : m_allocator(allocator), m_clock(clock), m_config(config), m_poller(&poller)
{
    start(false);
}

TurnServerHost::TurnServerHost(memory::IAllocator& allocator, const TransportClock& clock, const TurnHostConfig& config,
                               SocketPoller& poller) noexcept
    : m_allocator(allocator), m_clock(clock), m_config(config), m_poller(&poller), m_sockets(&poller)
{
    start(false);
}

void TurnServerHost::start(bool own) noexcept
{
    if (!valid(m_config) || !valid_streams(m_config, own || m_sockets != nullptr))
    {
        m_poller = nullptr;
        m_sockets = nullptr;
        return;
    }
    const TurnHostConfig& config = m_config;
    const cont::ConstSpan<Endpoint> listeners = config.listeners; // the caller's: not kept
    const cont::ConstSpan<Endpoint> tcp_listeners = config.tcp_listeners;
    m_config.listeners = {};
    m_config.tcp_listeners = {};
    m_listeners = static_cast<u32>(listeners.size());
    m_tcp_listeners = static_cast<u32>(tcp_listeners.size());
    if (m_tcp_listeners == 0U)
    {
        m_sockets = nullptr; // a datagram set's wait
    }
    m_config.server.ipv4 = relayed(config, AddressFamily::V4);
    m_config.server.ipv6 = relayed(config, AddressFamily::V6);
    m_relays = (config.relays != 0U) ? config.relays : 2U * config.server.allocations + config.server.reservations;
    m_free = memory::try_construct_array<u32>(m_allocator, m_relays);
    m_forbids = memory::try_construct_array<u8>(m_allocator, m_relays);
    m_received = memory::try_construct_array<ReceivedDatagram>(m_allocator, config.batch);
    m_receive_bytes = memory::try_construct_array<u8>(m_allocator, usize{config.batch} * config.slot_bytes);
    m_staged = memory::try_construct_array<OutgoingDatagram>(m_allocator, kStageDatagrams);
    m_stage_bytes = memory::try_construct_array<u8>(m_allocator, kStageBytes);
    m_ready = memory::try_construct_array<SocketReady>(m_allocator, kReadableSlots);
    const usize trains = config.coalesce_receive ? config.train_slots : 0U;
    if (trains != 0U)
    {
        m_trains = memory::try_construct_array<ReceivedDatagram>(m_allocator, trains);
        m_train_bytes = memory::try_construct_array<u8>(m_allocator, trains * kMaxTrainBytes);
    }
    if (own)
    {
        const u32 streams = (m_tcp_listeners != 0U) ? config.connections + 1U : 0U;
        m_own_poller = memory::construct<HostPoller>(m_allocator, m_allocator, m_listeners + m_relays, streams,
                                                     m_tcp_listeners);
        m_poller = (m_own_poller != nullptr && m_own_poller->ready()) ? m_own_poller : nullptr;
        m_sockets = (m_tcp_listeners != 0U && m_poller != nullptr) ? m_own_poller : nullptr;
    }
    if (m_relays == 0U || m_poller == nullptr || m_free == nullptr || m_forbids == nullptr || m_received == nullptr ||
        m_receive_bytes == nullptr || m_staged == nullptr || m_stage_bytes == nullptr || m_ready == nullptr ||
        (trains != 0U && (m_trains == nullptr || m_train_bytes == nullptr)))
    {
        release();
        return;
    }
    for (u32 index = 0U; index < m_relays; ++index)
    {
        m_free[index] = m_listeners + m_relays - 1U - index; // the lowest slot on top
    }
    m_free_count = m_relays;
    m_switches_df = probe_df();
    m_config.server.dont_fragment = m_switches_df;
    for (u32 index = 0U; index < m_listeners; ++index)
    {
        UdpOptions options;
        options.bind = listeners[index];
        options.dual_stack = config.dual_stack;
        options.coalesce_receive = config.coalesce_receive;
        SocketError error = SocketError::None;
        DatagramSocket* socket = m_poller->open(index, options, error);
        if (socket == nullptr)
        {
            release();
            return;
        }
        ++m_listeners_open;
        // Data indications and ChannelData carry peers' data: section 14 takes their DF as 0.
        static_cast<void>(socket->forbid_fragments(false));
        m_bound[index] = socket->local_endpoint();
    }
    if (m_tcp_listeners != 0U && !start_streams(tcp_listeners))
    {
        release();
        return;
    }
    TurnRelays& relays = *this; // the bases are private: converted here, where they are reachable
    TurnServerOutput& output = *this;
    m_server = memory::construct<TurnServer>(m_allocator, m_allocator, m_config.server, relays, output);
    if (m_server == nullptr || !m_server->ready())
    {
        release();
    }
}

bool TurnServerHost::probe_df() noexcept
{
    const u32 slot = m_free[m_free_count - 1U];
    UdpOptions options;
    options.bind = Endpoint{relay_address(m_config, m_config.server.ipv4 ? AddressFamily::V4 : AddressFamily::V6), 0U};
    options.dual_stack = false;
    SocketError error = SocketError::None;
    DatagramSocket* probe = m_poller->open(slot, options, error);
    if (probe == nullptr)
    {
        return false;
    }
    const bool switches = probe->forbid_fragments(false) && probe->forbid_fragments(true);
    m_poller->close(slot);
    return switches;
}

TurnServerHost::~TurnServerHost()
{
    release();
}

bool TurnServerHost::start_streams(cont::ConstSpan<Endpoint> listeners) noexcept
{
    const u32 count = m_config.connections;
    m_connections = memory::try_construct_array<Connection>(m_allocator, count);
    m_in_bytes = memory::try_construct_array<u8>(m_allocator, usize{count} * m_config.stream_message_bytes);
    m_out_bytes = memory::try_construct_array<u8>(m_allocator, usize{count} * m_config.stream_send_bytes);
    m_free_connections = memory::try_construct_array<u32>(m_allocator, count);
    m_listed = memory::try_construct_array<u32>(m_allocator, count);
    m_due = memory::try_construct_array<u32>(m_allocator, count);
    m_stream_deadlines = memory::construct<DeadlineHeap>(m_allocator, m_allocator);
    // At most one key a counted connection: a table of `count` never fills.
    m_sources = memory::construct<ConnectionIdTable>(m_allocator, m_allocator, count);
    if (m_connections == nullptr || m_in_bytes == nullptr || m_out_bytes == nullptr || m_free_connections == nullptr ||
        m_listed == nullptr || m_due == nullptr || m_stream_deadlines == nullptr || !m_stream_deadlines->init(count) ||
        m_sources == nullptr || !m_sources->ready())
    {
        return false;
    }
    for (u32 index = 0U; index < count; ++index)
    {
        m_connections[index].in = m_in_bytes + usize{index} * m_config.stream_message_bytes;
        m_connections[index].out = m_out_bytes + usize{index} * m_config.stream_send_bytes;
        m_free_connections[index] = count - 1U - index; // the lowest slot on top
    }
    m_free_connection_count = count;
    for (u32 index = 0U; index < m_tcp_listeners; ++index)
    {
        TcpListenOptions options;
        options.bind = listeners[index];
        options.dual_stack = m_config.dual_stack;
        options.connection = m_config.tcp_socket;
        SocketError error = SocketError::None;
        if (!m_sockets->listen(index, options, m_tcp_bound[index], error))
        {
            return false;
        }
        ++m_tcp_listening;
    }
    return true;
}

void TurnServerHost::release() noexcept
{
    // The server ends its allocations through close(), to_client() and on_ended(), so it goes while the poller and the
    // connections stand; their ends then change nothing.
    m_ending = true;
    memory::destroy(m_allocator, m_server);
    m_server = nullptr;
    flush();
    for (u32 index = 0U; m_connections != nullptr && index < m_config.connections; ++index)
    {
        if (m_connections[index].socket != nullptr)
        {
            m_sockets->close_stream(index, !written(index));
        }
    }
    for (u32 index = 0U; index < m_tcp_listening; ++index)
    {
        m_sockets->unlisten(index);
    }
    m_tcp_listening = 0U;
    const u32 connections = (m_tcp_listeners != 0U) ? m_config.connections : 0U;
    memory::destroy_array(m_allocator, m_connections, connections);
    memory::destroy_array(m_allocator, m_in_bytes, usize{connections} * m_config.stream_message_bytes);
    memory::destroy_array(m_allocator, m_out_bytes, usize{connections} * m_config.stream_send_bytes);
    memory::destroy_array(m_allocator, m_free_connections, connections);
    memory::destroy_array(m_allocator, m_listed, connections);
    memory::destroy_array(m_allocator, m_due, connections);
    memory::destroy(m_allocator, m_stream_deadlines);
    memory::destroy(m_allocator, m_sources);
    m_connections = nullptr;
    m_in_bytes = nullptr;
    m_out_bytes = nullptr;
    m_free_connections = nullptr;
    m_free_connection_count = 0U;
    m_listed = nullptr;
    m_listed_count = 0U;
    m_due = nullptr;
    m_stream_deadlines = nullptr;
    m_sources = nullptr;
    for (u32 index = 0U; index < m_listeners_open; ++index)
    {
        m_poller->close(index);
    }
    m_listeners_open = 0U;
    memory::destroy(m_allocator, m_own_poller);
    memory::destroy_array(m_allocator, m_free, m_relays);
    memory::destroy_array(m_allocator, m_forbids, m_relays);
    memory::destroy_array(m_allocator, m_received, m_config.batch);
    memory::destroy_array(m_allocator, m_receive_bytes, usize{m_config.batch} * m_config.slot_bytes);
    memory::destroy_array(m_allocator, m_staged, kStageDatagrams);
    memory::destroy_array(m_allocator, m_stage_bytes, kStageBytes);
    memory::destroy_array(m_allocator, m_ready, kReadableSlots);
    const usize trains = m_config.coalesce_receive ? m_config.train_slots : 0U;
    memory::destroy_array(m_allocator, m_trains, trains);
    memory::destroy_array(m_allocator, m_train_bytes, trains * kMaxTrainBytes);
    m_poller = nullptr;
    m_sockets = nullptr;
    m_own_poller = nullptr;
    m_free = nullptr;
    m_forbids = nullptr;
    m_received = nullptr;
    m_receive_bytes = nullptr;
    m_staged = nullptr;
    m_stage_bytes = nullptr;
    m_ready = nullptr;
    m_trains = nullptr;
    m_train_bytes = nullptr;
}

Endpoint TurnServerHost::listener(u32 index) const noexcept
{
    return (index < m_listeners) ? m_bound[index] : Endpoint{};
}

Endpoint TurnServerHost::tcp_listener(u32 index) const noexcept
{
    return (index < m_tcp_listening) ? m_tcp_bound[index] : Endpoint{};
}

// ---- Relayed addresses ----

bool TurnServerHost::port_range(TurnPorts ports, u32& base, u32& step, u32& count) const noexcept
{
    const u32 first = m_config.first_port;
    const u32 last = m_config.last_port;
    if (ports == TurnPorts::Any)
    {
        base = first;
        step = 1U;
        count = last - first + 1U;
        return true;
    }
    // Even ports only, and under EvenPair an even N with N + 1 in range.
    base = first + (first & 1U);
    step = 2U;
    const u32 top = (ports == TurnPorts::EvenPair) ? last - 1U : last;
    count = (base <= top) ? (top - base) / 2U + 1U : 0U;
    return count != 0U;
}

u32 TurnServerHost::bind_relay(AddressFamily family, u16 port, bool& taken) noexcept
{
    taken = false;
    if (m_free_count == 0U)
    {
        return kTurnNoRelay;
    }
    const u32 slot = m_free[m_free_count - 1U];
    UdpOptions options;
    options.bind = Endpoint{relay_address(m_config, family), port};
    options.dual_stack = false;
    options.coalesce_receive = m_config.coalesce_receive;
    options.icmp_reports = true;
    SocketError error = SocketError::None;
    DatagramSocket* socket = m_poller->open(slot, options, error);
    if (socket == nullptr)
    {
        // A port in use, or one the host keeps from applications (Windows' excluded port ranges), is passed over.
        taken = error == SocketError::AddressInUse || error == SocketError::Permission;
        return kTurnNoRelay;
    }
    --m_free_count;
    ++m_relays_open;
    ++m_counters.relays_opened;
    // What a relayed socket sends may fragment unless a Send asks DF (section 14), on a host that switches DF or not;
    // one that refuses keeps the DF it opened with, which the next Send asking DF then needs no switch for.
    m_forbids[slot - m_listeners] = socket->forbid_fragments(false) ? 0U : 1U;
    return slot;
}

bool TurnServerHost::open(AddressFamily family, TurnPorts ports, TurnRelay& out, TurnRelay& pair) noexcept
{
    if (!relayed(m_config, family))
    {
        ++m_counters.relays_refused;
        return false;
    }
    const IpAddress advertised = advertised_address(m_config, family);
    // RFC 6056's Algorithm 2: each port drawn from the CSPRNG until one binds, here at most port_draws of them.
    // Independent draws, not Algorithm 1's walk on from one: Windows keeps ports from applications in blocks of a
    // hundred (excluded port ranges), which a walk from a draw inside one meets port after port.
    u32 base = 0U;
    u32 step = 0U;
    u32 count = 0U;
    if (!port_range(ports, base, step, count))
    {
        ++m_counters.relays_refused;
        return false;
    }
    for (u32 draw = 0U; draw < m_config.port_draws; ++draw)
    {
        u8 drawn[4] = {};
        if (crypto::random_bytes(cont::Span<u8>(drawn, sizeof(drawn))) != crypto::CryptoError::None)
        {
            break;
        }
        u32 random = 0U;
        std::memcpy(&random, drawn, sizeof(random));
        const auto port = static_cast<u16>(base + step * (random % count));
        bool taken = false;
        const u32 slot = bind_relay(family, port, taken);
        if (slot == kTurnNoRelay)
        {
            if (!taken)
            {
                break;
            }
            ++m_counters.port_taken;
            continue;
        }
        if (ports == TurnPorts::EvenPair)
        {
            const u32 next = bind_relay(family, static_cast<u16>(port + 1U), taken);
            if (next == kTurnNoRelay)
            {
                close(slot); // both or neither
                if (!taken)
                {
                    break;
                }
                ++m_counters.port_taken;
                continue;
            }
            pair = TurnRelay{next, Endpoint{advertised, static_cast<u16>(port + 1U)}};
        }
        out = TurnRelay{slot, Endpoint{advertised, port}};
        return true;
    }
    ++m_counters.relays_refused;
    return false;
}

void TurnServerHost::close(u32 relay) noexcept
{
    if (m_staged_count != 0U && m_staged_slot == relay)
    {
        flush(); // what it was asked to send leaves before it closes
    }
    m_poller->close(relay);
    m_free[m_free_count++] = relay;
    --m_relays_open;
}

// ---- Sending ----

void TurnServerHost::to_client(u16 listener, const Endpoint& client, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    if (listener < kTurnMaxListeners)
    {
        stage(listener, client, bytes, ecn);
        return;
    }
    queue(listener - kTurnMaxListeners, bytes);
}

void TurnServerHost::to_peer(u32 relay, const Endpoint& peer, cont::ConstSpan<u8> bytes, Ecn ecn,
                             bool dont_fragment) noexcept
{
    u8& forbids = m_forbids[relay - m_listeners];
    if (m_switches_df && (forbids != 0U) != dont_fragment)
    {
        if (m_staged_count != 0U && m_staged_slot == relay)
        {
            flush(); // what was staged leaves as it was asked to
        }
        DatagramSocket* socket = m_poller->socket(relay);
        if (socket != nullptr && socket->forbid_fragments(dont_fragment))
        {
            forbids = dont_fragment ? 1U : 0U;
            ++m_counters.df_switches;
        }
        else if (dont_fragment)
        {
            ++m_counters.send_dropped; // never sent fragmentable (section 14); a refused allow leaves DF set
            return;
        }
    }
    stage(relay, peer, bytes, ecn);
}

void TurnServerHost::stage(u32 slot, const Endpoint& peer, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    if (bytes.size() > m_config.slot_bytes + kStageHeadroom)
    {
        ++m_counters.send_dropped;
        return;
    }
    if (m_staged_count != 0U &&
        (m_staged_slot != slot || m_staged_count == kStageDatagrams || bytes.size() > kStageBytes - m_staged_bytes))
    {
        flush();
    }
    u8* place = m_stage_bytes + m_staged_bytes;
    if (!bytes.empty())
    {
        std::memcpy(place, bytes.data(), bytes.size());
    }
    m_staged[m_staged_count++] = OutgoingDatagram{cont::ConstSpan<u8>(place, bytes.size()), peer, ecn};
    m_staged_bytes += bytes.size();
    m_staged_slot = slot;
}

void TurnServerHost::flush() noexcept
{
    if (m_staged_count == 0U)
    {
        return;
    }
    DatagramSocket* socket = (m_poller != nullptr) ? m_poller->socket(m_staged_slot) : nullptr;
    usize sent = 0U;
    if (socket != nullptr)
    {
        // Datagrams a send refuses for good are dropped one by one and the rest go on; one the host cannot take now
        // ends the flush, its rest dropped as a full buffer on the path drops them.
        while (sent < m_staged_count)
        {
            const BatchResult result =
                socket->send(cont::ConstSpan<OutgoingDatagram>(m_staged + sent, m_staged_count - sent));
            sent += result.count;
            m_counters.sent += result.count;
            if (result.error == SocketError::None || result.error == SocketError::Busy || sent == m_staged_count)
            {
                break;
            }
            ++sent; // the one the host refused
            ++m_counters.send_dropped;
        }
    }
    m_counters.send_dropped += m_staged_count - sent;
    m_staged_count = 0U;
    m_staged_bytes = 0U;
}

// ---- The turn ----

void TurnServerHost::serve(DatagramSocket& socket, u32 slot, u64 now_ns) noexcept
{
    // A coalescing socket reads into the train slots, each train split in place; any other into the batch. Either is
    // read until it has handed on batches_per_poll batches of datagrams this turn (the receive that reaches the bound
    // may end inside a train): a train slot holds one datagram of a peer that does not segment, so counting receives
    // would cut a coalescing socket's turn to train_slots datagrams each (IoLoop's rule).
    const bool trains = m_trains != nullptr && socket.features().coalesced_receive;
    ReceivedDatagram* const slots = trains ? m_trains : m_received;
    const u32 count = trains ? m_config.train_slots : m_config.batch;
    const usize slot_bytes = trains ? kMaxTrainBytes : m_config.slot_bytes;
    u8* const bytes = trains ? m_train_bytes : m_receive_bytes;
    const u64 budget = u64{m_config.batch} * m_config.batches_per_poll;
    const u64 start = m_counters.received;
    while (m_counters.received - start < budget)
    {
        for (u32 index = 0U; index < count; ++index)
        {
            slots[index] = ReceivedDatagram{};
            slots[index].storage = cont::Span<u8>(bytes + usize{index} * slot_bytes, slot_bytes);
        }
        const BatchResult result = m_poller->receive(slot, cont::Span<ReceivedDatagram>(slots, count));
        if (result.error != SocketError::None && result.error != SocketError::Busy)
        {
            ++m_counters.receive_errors;
        }
        for (usize index = 0U; index < result.count; ++index)
        {
            const ReceivedDatagram& read = slots[index];
            if (!trains || read.icmp_type != 0U)
            {
                hand(slot, read, now_ns);
                continue;
            }
            m_counters.trains += (read.segment != 0U) ? 1U : 0U;
            detail::split_train(read, m_config.slot_bytes,
                                [&](const ReceivedDatagram& one) { hand(slot, one, now_ns); });
        }
        if (result.count < count)
        {
            return;
        }
    }
}

void TurnServerHost::hand(u32 slot, const ReceivedDatagram& datagram, u64 now_ns) noexcept
{
    ++m_counters.received;
    const bool listener = slot < m_listeners;
    if (datagram.icmp_type != 0U)
    {
        // A relayed socket reads every ICMP error (UdpOptions::icmp_reports), which the server judges (section
        // 11.5); a listener's are about what the server sent its clients, and go nowhere.
        if (!listener)
        {
            const u32 headers = (datagram.peer.address.family == AddressFamily::V4) ? kV4Headers : kV6Headers;
            const TurnIcmp icmp{datagram.icmp_type, datagram.icmp_code,
                                datagram.too_big != 0U ? datagram.too_big + headers : 0U};
            m_server->on_icmp(slot, datagram.peer, icmp, now_ns);
        }
        return;
    }
    if (datagram.truncated)
    {
        ++m_counters.truncated;
        return;
    }
    const cont::ConstSpan<u8> bytes(datagram.storage.data(), datagram.size);
    if (listener)
    {
        m_server->on_client(static_cast<u16>(slot), datagram.peer, bytes, datagram.ecn, now_ns);
    }
    else
    {
        m_server->on_peer(slot, datagram.peer, bytes, datagram.ecn, now_ns);
    }
}

void TurnServerHost::fill(u64 timeout_ns) noexcept
{
    if (m_sockets != nullptr)
    {
        m_ready_count = static_cast<u32>(m_sockets->wait(cont::Span<SocketReady>(m_ready, kReadableSlots), timeout_ns));
        return;
    }
    u32 slots[kReadableSlots];
    m_ready_count = static_cast<u32>(m_poller->wait(cont::Span<u32>(slots, kReadableSlots), timeout_ns));
    for (u32 index = 0U; index < m_ready_count; ++index)
    {
        m_ready[index] = SocketReady{slots[index], kStreamReadable, SocketKind::Datagram};
    }
}

u64 TurnServerHost::poll() noexcept
{
    ++m_counters.polls;
    const u64 now_ns = m_clock.monotonic_ns();
    m_now_ns = now_ns;
    // Connections whose whole messages waited for an answer's room or the next turn.
    const u32 listed = m_listed_count;
    for (u32 index = 0U; index < listed; ++index)
    {
        serve_stream(m_listed[index], 0U, now_ns);
    }
    if (m_ready_count == 0U)
    {
        fill(0U);
    }
    for (u32 index = 0U; index < m_ready_count; ++index)
    {
        const SocketReady& report = m_ready[index];
        if (report.kind == SocketKind::Listener)
        {
            accept(report.index, now_ns);
            continue;
        }
        if (report.kind == SocketKind::Stream)
        {
            serve_stream(report.index, report.ready, now_ns);
            continue;
        }
        // A slot closed earlier this turn (an allocation that ended) is read no more.
        DatagramSocket* socket = m_poller->socket(report.index);
        if (socket != nullptr)
        {
            serve(*socket, report.index, now_ns);
        }
    }
    m_ready_count = 0U;
    m_next_timer_ns = m_server->on_timers(now_ns);
    if (m_tcp_listeners != 0U)
    {
        const u32 due = m_stream_deadlines->take_due(now_ns, cont::Span<u32>(m_due, m_config.connections));
        for (u32 index = 0U; index < due; ++index)
        {
            expire(m_due[index], now_ns);
        }
        for (u32 index = 0U; index < m_tcp_listening; ++index)
        {
            u64& until = m_paused_until_ns[index];
            if (until != 0U && until <= now_ns)
            {
                until = 0U;
                m_sockets->interest(SocketKind::Listener, index, kStreamReadable);
            }
            if (until != 0U && until < m_next_timer_ns)
            {
                m_next_timer_ns = until;
            }
        }
        settle(now_ns);
        const u64 next = (m_listed_count != 0U) ? now_ns : m_stream_deadlines->next_due();
        m_next_timer_ns = (next < m_next_timer_ns) ? next : m_next_timer_ns;
    }
    flush();
    return m_next_timer_ns;
}

void TurnServerHost::wait(u64 until_ns) noexcept
{
    const u64 now_ns = m_clock.monotonic_ns();
    u64 timeout_ns = (until_ns > now_ns) ? until_ns - now_ns : 0U;
    timeout_ns = (timeout_ns < m_config.max_wait_ns) ? timeout_ns : m_config.max_wait_ns;
    if (m_ready_count == 0U && timeout_ns != 0U)
    {
        fill(timeout_ns);
    }
}

// ---- Streams ----

void TurnServerHost::accept(u32 index, u64 now_ns) noexcept
{
    for (u32 taken = 0U; taken < m_config.batch; ++taken)
    {
        // With every slot held, the spare slot takes a connection only to reset it, so its client learns at once.
        const bool spare = m_free_connection_count == 0U;
        const u32 slot = spare ? m_config.connections : m_free_connections[m_free_connection_count - 1U];
        SocketError error = SocketError::None;
        StreamSocket* socket = m_sockets->accept(index, slot, error);
        if (socket == nullptr)
        {
            if (error != SocketError::Busy)
            {
                // No descriptor left, or a socket the set refused: the listener rests, or its level readiness would
                // end every wait at once.
                ++m_counters.accept_errors;
                m_paused_until_ns[index] = now_ns + kListenerRestNs;
                m_sockets->interest(SocketKind::Listener, index, 0U);
            }
            return;
        }
        if (spare)
        {
            m_sockets->close_stream(slot, true);
            ++m_counters.stream_refused;
            continue;
        }
        const Endpoint client = socket->peer_endpoint();
        if (!count_source(client))
        {
            ++m_counters.source_refused;
            m_sockets->close_stream(slot, true);
            continue;
        }
        --m_free_connection_count;
        Connection& connection = m_connections[slot];
        connection.socket = socket;
        connection.client = client;
        connection.counted = true;
        connection.unallocated_ns = now_ns;
        connection.interests = kStreamReadable;
        schedule(slot);
        ++m_counters.accepted;
    }
}

void TurnServerHost::serve_stream(u32 slot, u8 ready, u64 now_ns) noexcept
{
    Connection& connection = m_connections[slot];
    if (connection.socket == nullptr)
    {
        return; // closed earlier this turn
    }
    if ((ready & kStreamWritable) != 0U && !write(slot))
    {
        end(slot, true, now_ns);
        return;
    }
    // Messages read before, then what came; batch * batches_per_poll of them a turn, however often it is served.
    if (connection.served != m_counters.polls)
    {
        connection.served = m_counters.polls;
        connection.budget = u64{m_config.batch} * m_config.batches_per_poll;
    }
    if (!parse(slot, now_ns))
    {
        ++m_counters.stream_invalid;
        end(slot, true, now_ns);
        return;
    }
    const u32 capacity = m_config.stream_message_bytes;
    while ((ready & kStreamReadable) != 0U && connection.budget != 0U && room(connection))
    {
        u8* const place = connection.in + connection.in_bytes;
        const usize space = capacity - connection.in_bytes;
        const StreamResult result = connection.socket->read(cont::Span<u8>(place, space));
        usize got = result.bytes;
        if (connection.skip != 0U && got != 0U)
        {
            // What is left of a message longer than `in`, read past.
            const usize past = (connection.skip < got) ? connection.skip : got;
            std::memmove(place, place + past, got - past);
            got -= past;
            connection.skip -= static_cast<u32>(past);
        }
        connection.in_bytes += static_cast<u32>(got);
        if (!parse(slot, now_ns))
        {
            ++m_counters.stream_invalid;
            end(slot, true, now_ns);
            return;
        }
        if (result.error != SocketError::None && result.error != SocketError::Busy)
        {
            end(slot, true, now_ns);
            return;
        }
        if (result.ended && !connection.finished)
        {
            connection.finished = true;
            connection.finished_ns = now_ns;
        }
        if (result.ended || result.bytes < space)
        {
            break; // drained: a level readiness reports what comes next
        }
    }
    // The client's end: what it sent whole is handed on first, within the turns' budgets, then what was written for
    // it leaves before the FIN.
    if (connection.finished && !waiting(connection))
    {
        drain(slot, now_ns);
        return;
    }
    want(slot);
    schedule(slot);
}

void TurnServerHost::drain(u32 slot, u64 now_ns) noexcept
{
    Connection& connection = m_connections[slot];
    if (!connection.ending)
    {
        // The client sends nothing more: its allocation goes now, so no peer's data holds the FIN back.
        connection.ending = true;
        connection.in_bytes = 0U;
        connection.skip = 0U;
        connection.partial_ns = 0U;
        m_server->on_closed(server_listener(slot), connection.client, now_ns);
    }
    // A blocked write waits for its room's report; one not tried since bytes were queued is tried now.
    if (!connection.blocked && !write(slot))
    {
        end(slot, true, now_ns);
        return;
    }
    if (connection.out_end == 0U)
    {
        end(slot, false, now_ns);
        return;
    }
    // It holds its slot until its socket takes the rest, without an allocation: counted against its source, and past
    // its cap it goes now, as one more connection from there would (threat T13).
    if (!connection.counted)
    {
        connection.counted = count_source(connection.client);
        if (!connection.counted)
        {
            ++m_counters.source_closed;
            end(slot, false, now_ns);
            return;
        }
    }
    want(slot);
    schedule(slot);
}

bool TurnServerHost::waiting(const Connection& connection) noexcept
{
    return connection.in_bytes != 0U && connection.skip == 0U &&
           turn_frame(cont::ConstSpan<u8>(connection.in, connection.in_bytes)).kind != TurnFrameKind::Partial;
}

bool TurnServerHost::room(const Connection& connection) const noexcept
{
    return m_config.stream_send_bytes - (connection.out_end - connection.out_start) >= kTurnStreamAnswerBytes;
}

bool TurnServerHost::parse(u32 slot, u64 now_ns) noexcept
{
    Connection& connection = m_connections[slot];
    usize at = 0U;
    bool valid = true;
    while (at < connection.in_bytes)
    {
        const TurnFrame frame = turn_frame(cont::ConstSpan<u8>(connection.in + at, connection.in_bytes - at));
        if (frame.kind == TurnFrameKind::Invalid)
        {
            valid = false;
            break;
        }
        if (frame.kind == TurnFrameKind::Partial)
        {
            if (frame.bytes > m_config.stream_message_bytes)
            {
                // Longer than `in` holds: its length is known, so the stream is read past it.
                connection.skip = static_cast<u32>(frame.bytes - (connection.in_bytes - at));
                at = connection.in_bytes;
                ++m_counters.stream_received;
                ++m_counters.stream_oversize;
            }
            break;
        }
        if (connection.budget == 0U || !room(connection))
        {
            list(slot); // whole messages wait for the next turn or an answer's room
            break;
        }
        m_server->on_client(server_listener(slot), connection.client,
                            cont::ConstSpan<u8>(connection.in + at, frame.bytes), Ecn::NotEct, now_ns);
        at += frame.bytes;
        --connection.budget;
        ++m_counters.stream_received;
        if (!connection.allocated && m_server->allocated(server_listener(slot), connection.client))
        {
            connection.allocated = true;
            uncount_source(slot);
        }
    }
    if (!valid)
    {
        return false;
    }
    if (at != 0U)
    {
        std::memmove(connection.in, connection.in + at, connection.in_bytes - at);
        connection.in_bytes -= static_cast<u32>(at);
    }
    // A message begun and not whole (or being read past) bounds the connection's time.
    const bool partial = connection.skip != 0U ||
                         (connection.in_bytes != 0U &&
                          turn_frame(cont::ConstSpan<u8>(connection.in, connection.in_bytes)).kind ==
                              TurnFrameKind::Partial);
    if (!partial)
    {
        connection.partial_ns = 0U;
    }
    else if (at != 0U || connection.partial_ns == 0U)
    {
        connection.partial_ns = now_ns;
    }
    return true;
}

void TurnServerHost::queue(u32 slot, cont::ConstSpan<u8> bytes) noexcept
{
    Connection& connection = m_connections[slot];
    const usize framed = turn_stream_bytes(bytes.size());
    const usize held = connection.out_end - connection.out_start;
    const usize reserve = answer(bytes) ? 0U : kTurnStreamAnswerBytes;
    if (connection.socket == nullptr || connection.ending || framed + reserve > m_config.stream_send_bytes - held)
    {
        ++m_counters.stream_dropped; // whole: the socket never sees part of it
        return;
    }
    if (connection.out_end + framed > m_config.stream_send_bytes)
    {
        std::memmove(connection.out, connection.out + connection.out_start, held);
        connection.out_start = 0U;
        connection.out_end = static_cast<u32>(held);
    }
    u8* const place = connection.out + connection.out_end;
    std::memcpy(place, bytes.data(), bytes.size());
    std::memset(place + bytes.size(), 0, framed - bytes.size()); // section 12.5's padding
    connection.out_end += static_cast<u32>(framed);
    ++m_counters.stream_queued;
    list(slot);
}

bool TurnServerHost::write(u32 slot) noexcept
{
    Connection& connection = m_connections[slot];
    while (connection.out_start < connection.out_end)
    {
        const StreamResult result = connection.socket->write(
            cont::ConstSpan<u8>(connection.out + connection.out_start, connection.out_end - connection.out_start));
        connection.out_start += static_cast<u32>(result.bytes);
        if (result.error == SocketError::Busy || (result.error == SocketError::None && result.bytes == 0U))
        {
            break;
        }
        if (result.error != SocketError::None)
        {
            return false;
        }
    }
    connection.blocked = connection.out_start != connection.out_end;
    if (!connection.blocked)
    {
        connection.out_start = 0U;
        connection.out_end = 0U;
    }
    return true;
}

bool TurnServerHost::written(u32 slot) noexcept
{
    return write(slot) && m_connections[slot].out_end == 0U;
}

void TurnServerHost::want(u32 slot) noexcept
{
    Connection& connection = m_connections[slot];
    const u8 interests =
        static_cast<u8>(((room(connection) && !connection.finished) ? kStreamReadable : 0U) |
                        (connection.blocked ? kStreamWritable : 0U));
    if (interests != connection.interests)
    {
        connection.interests = interests;
        m_sockets->interest(SocketKind::Stream, slot, interests);
    }
}

void TurnServerHost::schedule(u32 slot) noexcept
{
    const Connection& connection = m_connections[slot];
    u64 due = kNeverNs;
    if (!connection.allocated)
    {
        due = connection.unallocated_ns + m_config.stream_setup_ns;
    }
    if (connection.partial_ns != 0U)
    {
        const u64 frame = connection.partial_ns + m_config.stream_frame_ns;
        due = (frame < due) ? frame : due;
    }
    if (connection.finished)
    {
        const u64 drained = connection.finished_ns + m_config.stream_drain_ns;
        due = (drained < due) ? drained : due;
    }
    if (due == kNeverNs)
    {
        m_stream_deadlines->unschedule(slot);
    }
    else
    {
        m_stream_deadlines->schedule(slot, due);
    }
}

void TurnServerHost::expire(u32 slot, u64 now_ns) noexcept
{
    const Connection& connection = m_connections[slot];
    if (connection.socket == nullptr)
    {
        return;
    }
    const bool frame = connection.partial_ns != 0U && now_ns - connection.partial_ns >= m_config.stream_frame_ns;
    const bool setup = !connection.allocated && now_ns - connection.unallocated_ns >= m_config.stream_setup_ns;
    const bool drain = connection.finished && now_ns - connection.finished_ns >= m_config.stream_drain_ns;
    if (frame || setup || drain)
    {
        ++m_counters.stream_timeouts;
        end(slot, true, now_ns);
        return;
    }
    schedule(slot);
}

void TurnServerHost::on_ended(u32 user, const TurnUsage& usage) noexcept
{
    static_cast<void>(user);
    if (m_ending || usage.listener < kTurnMaxListeners)
    {
        return;
    }
    const u32 slot = usage.listener - kTurnMaxListeners;
    Connection& connection = m_connections[slot];
    if (connection.socket == nullptr || connection.ending || !(connection.client == usage.client))
    {
        return;
    }
    connection.allocated = false; // its setup bound runs again from now
    connection.unallocated_ns = m_now_ns;
    // Counted again at the turn's end, once what the server answered is queued: a server's callback never closes it.
    connection.recount = true;
    list(slot);
    schedule(slot);
}

bool TurnServerHost::recount(u32 slot) noexcept
{
    Connection& connection = m_connections[slot];
    connection.recount = false;
    if (connection.allocated || connection.counted)
    {
        return true; // allocated again this turn, or counted as its drain began
    }
    connection.counted = count_source(connection.client);
    return connection.counted;
}

bool TurnServerHost::count_source(const Endpoint& client) noexcept
{
    const IpAddress source = source_of(m_config, client.address);
    const cont::ConstSpan<u8> bytes = source.view();
    const u32 held = m_sources->find(bytes);
    if (held == kNoConnection)
    {
        return m_sources->insert(bytes, 1U) == RouteError::None;
    }
    if (held >= m_config.source_setups)
    {
        return false;
    }
    m_sources->erase(bytes);
    return m_sources->insert(bytes, held + 1U) == RouteError::None;
}

void TurnServerHost::uncount_source(u32 slot) noexcept
{
    Connection& connection = m_connections[slot];
    if (!connection.counted)
    {
        return;
    }
    connection.counted = false;
    const IpAddress source = source_of(m_config, connection.client.address);
    const cont::ConstSpan<u8> bytes = source.view();
    const u32 held = m_sources->find(bytes);
    m_sources->erase(bytes);
    if (held != kNoConnection && held > 1U)
    {
        static_cast<void>(m_sources->insert(bytes, held - 1U));
    }
}

void TurnServerHost::end(u32 slot, bool reset, u64 now_ns) noexcept
{
    Connection& connection = m_connections[slot];
    if (connection.socket == nullptr)
    {
        return;
    }
    const bool drained = connection.ending; // drain() ended its allocation
    connection.ending = true;
    const bool fin = !reset && written(slot);
    if (!drained)
    {
        m_server->on_closed(server_listener(slot), connection.client, now_ns);
    }
    m_stream_deadlines->unschedule(slot);
    m_sockets->close_stream(slot, !fin);
    uncount_source(slot);
    u8* const in = connection.in;
    u8* const out = connection.out;
    const bool listed = connection.listed;
    connection = Connection{};
    connection.in = in;
    connection.out = out;
    connection.listed = listed;
    m_free_connections[m_free_connection_count++] = slot;
    ++m_counters.stream_closed;
}

void TurnServerHost::list(u32 slot) noexcept
{
    Connection& connection = m_connections[slot];
    if (!connection.listed)
    {
        connection.listed = true;
        m_listed[m_listed_count++] = slot;
    }
}

void TurnServerHost::settle(u64 now_ns) noexcept
{
    // Each listed connection's bytes go to its socket; one keeps its place when whole messages wait that it now has
    // room to answer, served at the next turn's start.
    u32 kept = 0U;
    for (u32 index = 0U; index < m_listed_count; ++index)
    {
        const u32 slot = m_listed[index];
        Connection& connection = m_connections[slot];
        if (connection.socket != nullptr && connection.recount && !recount(slot))
        {
            // Its source holds source_setups not yet allocated: it goes as one past them would come (threat T13).
            connection.listed = false;
            ++m_counters.source_closed;
            end(slot, false, now_ns);
            continue;
        }
        if (connection.socket != nullptr && !write(slot))
        {
            connection.listed = false;
            end(slot, true, now_ns);
            continue;
        }
        if (connection.socket != nullptr && connection.ending && connection.out_end == 0U)
        {
            connection.listed = false; // drained at the turn's end
            end(slot, false, now_ns);
            continue;
        }
        if (connection.socket != nullptr)
        {
            want(slot);
            if (connection.in_bytes != 0U && connection.partial_ns == 0U && room(connection))
            {
                m_listed[kept++] = slot;
                continue;
            }
        }
        connection.listed = false;
    }
    m_listed_count = kept;
}

void TurnServerHost::run(const std::atomic<bool>& stop) noexcept
{
    while (!stop.load(std::memory_order_acquire))
    {
        wait(poll());
    }
}

} // namespace crd::net
