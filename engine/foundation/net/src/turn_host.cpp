// crd-net -- TURN's server on the host's sockets (NET-REACH; docs/design/network-foundation.md#turn-host).

#include "train_split.hpp"

#include <crd/crypto/provider.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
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

void TurnServerHost::start(bool own) noexcept
{
    if (!valid(m_config))
    {
        m_poller = nullptr;
        return;
    }
    const TurnHostConfig& config = m_config;
    const cont::ConstSpan<Endpoint> listeners = config.listeners; // the caller's: not kept
    m_config.listeners = {};
    m_listeners = static_cast<u32>(listeners.size());
    m_config.server.ipv4 = relayed(config, AddressFamily::V4);
    m_config.server.ipv6 = relayed(config, AddressFamily::V6);
    m_relays = (config.relays != 0U) ? config.relays : 2U * config.server.allocations + config.server.reservations;
    m_free = memory::try_construct_array<u32>(m_allocator, m_relays);
    m_forbids = memory::try_construct_array<u8>(m_allocator, m_relays);
    m_received = memory::try_construct_array<ReceivedDatagram>(m_allocator, config.batch);
    m_receive_bytes = memory::try_construct_array<u8>(m_allocator, usize{config.batch} * config.slot_bytes);
    m_staged = memory::try_construct_array<OutgoingDatagram>(m_allocator, kStageDatagrams);
    m_stage_bytes = memory::try_construct_array<u8>(m_allocator, kStageBytes);
    m_readable = memory::try_construct_array<u32>(m_allocator, kReadableSlots);
    const usize trains = config.coalesce_receive ? config.train_slots : 0U;
    if (trains != 0U)
    {
        m_trains = memory::try_construct_array<ReceivedDatagram>(m_allocator, trains);
        m_train_bytes = memory::try_construct_array<u8>(m_allocator, trains * kMaxTrainBytes);
    }
    if (own)
    {
        m_own_poller = memory::construct<UdpPoller>(m_allocator, m_allocator, m_listeners + m_relays);
        m_poller = (m_own_poller != nullptr && m_own_poller->ready()) ? m_own_poller : nullptr;
    }
    if (m_relays == 0U || m_poller == nullptr || m_free == nullptr || m_forbids == nullptr || m_received == nullptr ||
        m_receive_bytes == nullptr || m_staged == nullptr || m_stage_bytes == nullptr || m_readable == nullptr ||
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

void TurnServerHost::release() noexcept
{
    // The server ends its allocations through close() and to_client(), so it goes while the poller stands.
    memory::destroy(m_allocator, m_server);
    m_server = nullptr;
    flush();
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
    memory::destroy_array(m_allocator, m_readable, kReadableSlots);
    const usize trains = m_config.coalesce_receive ? m_config.train_slots : 0U;
    memory::destroy_array(m_allocator, m_trains, trains);
    memory::destroy_array(m_allocator, m_train_bytes, trains * kMaxTrainBytes);
    m_poller = nullptr;
    m_own_poller = nullptr;
    m_free = nullptr;
    m_forbids = nullptr;
    m_received = nullptr;
    m_receive_bytes = nullptr;
    m_staged = nullptr;
    m_stage_bytes = nullptr;
    m_readable = nullptr;
    m_trains = nullptr;
    m_train_bytes = nullptr;
}

Endpoint TurnServerHost::listener(u32 index) const noexcept
{
    return (index < m_listeners) ? m_bound[index] : Endpoint{};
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
    stage(listener, client, bytes, ecn);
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

u64 TurnServerHost::poll() noexcept
{
    ++m_counters.polls;
    const u64 now_ns = m_clock.monotonic_ns();
    if (m_readable_count == 0U)
    {
        m_readable_count = static_cast<u32>(m_poller->wait(cont::Span<u32>(m_readable, kReadableSlots), 0U));
    }
    for (u32 index = 0U; index < m_readable_count; ++index)
    {
        // A slot closed earlier this turn (an allocation that ended) is read no more.
        DatagramSocket* socket = m_poller->socket(m_readable[index]);
        if (socket != nullptr)
        {
            serve(*socket, m_readable[index], now_ns);
        }
    }
    m_readable_count = 0U;
    m_next_timer_ns = m_server->on_timers(now_ns);
    flush();
    return m_next_timer_ns;
}

void TurnServerHost::wait(u64 until_ns) noexcept
{
    const u64 now_ns = m_clock.monotonic_ns();
    u64 timeout_ns = (until_ns > now_ns) ? until_ns - now_ns : 0U;
    timeout_ns = (timeout_ns < m_config.max_wait_ns) ? timeout_ns : m_config.max_wait_ns;
    if (m_readable_count == 0U && timeout_ns != 0U)
    {
        m_readable_count = static_cast<u32>(m_poller->wait(cont::Span<u32>(m_readable, kReadableSlots), timeout_ns));
    }
}

void TurnServerHost::run(const std::atomic<bool>& stop) noexcept
{
    while (!stop.load(std::memory_order_acquire))
    {
        wait(poll());
    }
}

} // namespace crd::net
