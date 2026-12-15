// crd-net -- the transport's I/O loop (4.2a; docs/design/network-foundation.md#ingress).

#include "train_split.hpp"

#include <crd/core/platform.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/time/clocks.hpp>

#include <algorithm>
#include <cstdint>

namespace crd::net
{
namespace
{
constexpr u32 kMaxBatch = 1024U;
constexpr u32 kMaxQueueSlots = 65536U;
constexpr u64 kAnswerRetryNs = 1000000U; // an answer the host was too busy to take is offered again within 1 ms
} // namespace

void IngressHandler::on_too_big(const ReceivedDatagram& /*report*/, u64 /*now_ns*/) noexcept {}

u64 HostClock::monotonic_ns() const noexcept
{
    const i64 now = time::TickClock::now_ns();
    return (now > 0) ? static_cast<u64>(now) : 0U;
}

u64 HostClock::unix_seconds() const noexcept
{
    const i64 now = time::WallClock::now().ns_since_epoch();
    return (now > 0) ? static_cast<u64>(now) / kNanosPerSecond : 0U;
}

// ---- SendQueue ----

SendQueue::SendQueue(memory::IAllocator& allocator, u32 slots, usize slot_bytes, u32 sockets) noexcept
    : m_allocator(allocator), m_slots(slots), m_slot_bytes(slot_bytes)
{
    if (slots == 0U || slots > kMaxQueueSlots || slot_bytes == 0U || slot_bytes > kMaxUdpPayloadV6 || sockets == 0U ||
        sockets > kMaxSetSockets)
    {
        return; // not ready, with no sockets: every room() is empty and nothing is held or counted
    }
    m_sockets = sockets;
    if (sockets > 1U && slots >= sockets)
    {
        // The shares together take at most half the slots, and one each where only the slots for one each exist.
        const u32 half = slots / (2U * sockets);
        m_share = (half > 1U) ? half : 1U;
    }
    Entry* const entries = memory::try_construct_array<Entry>(allocator, slots);
    u32* const order = memory::try_construct_array<u32>(allocator, slots);
    u8* const bytes = memory::try_construct_array<u8>(allocator, usize{slots} * slot_bytes);
    if (entries == nullptr || order == nullptr || bytes == nullptr)
    {
        memory::destroy_array(allocator, entries, slots);
        memory::destroy_array(allocator, order, slots);
        memory::destroy_array(allocator, bytes, usize{slots} * slot_bytes);
        return;
    }
    for (u32 index = 0U; index < slots; ++index)
    {
        order[index] = index;
    }
    m_entries = entries;
    m_order = order;
    m_bytes = bytes;
}

SendQueue::~SendQueue()
{
    for (u32 socket = 0U; socket < kMaxSetSockets; ++socket)
    {
        if (m_lent_per_socket[socket] != 0U)
        {
            static_cast<void>(m_lenders[socket]->sends_released(true)); // then the host reads none of its slots
        }
    }
    if (m_entries != nullptr)
    {
        memory::destroy_array(m_allocator, m_entries, m_slots);
        memory::destroy_array(m_allocator, m_order, m_slots);
        memory::destroy_array(m_allocator, m_bytes, usize{m_slots} * m_slot_bytes);
    }
}

u32 SendQueue::shortfall(u32 socket) const noexcept
{
    const u32 holds = m_per_socket[socket] + m_lent_per_socket[socket];
    return (((m_idle >> socket) & 1U) == 0U && holds < m_share) ? m_share - holds : 0U;
}

u32 SendQueue::owed() const noexcept
{
    u32 total = 0U;
    for (u32 socket = 0U; socket < m_sockets; ++socket)
    {
        total += shortfall(socket);
    }
    return total;
}

bool SendQueue::admits(u32 socket, u32 lacking) const noexcept
{
    // The slots the other sockets' shares still lack stay free (S33, #sockets), lent ones counted as queued.
    return m_entries != nullptr && m_queued + m_lent != m_slots && socket < m_sockets &&
           m_slots - m_queued - m_lent > lacking - shortfall(socket);
}

cont::Span<u8> SendQueue::room(u32 socket) noexcept
{
    if (!admits(socket, owed()))
    {
        return {};
    }
    return cont::Span<u8>(m_bytes + (usize{m_order[m_queued + m_lent]} * m_slot_bytes), m_slot_bytes);
}

u32 SendQueue::held() const noexcept
{
    const u32 all = owed();
    u32 held = 0U;
    for (u32 socket = 0U; socket < m_sockets; ++socket)
    {
        held |= admits(socket, all) ? 0U : (1U << socket);
    }
    return held;
}

bool SendQueue::push(usize bytes, const Endpoint& peer, Ecn ecn, u32 socket, usize offset) noexcept
{
    const cont::Span<u8> slot = room(socket);
    if (slot.empty() || bytes == 0U || offset > slot.size() || bytes > slot.size() - offset)
    {
        return false;
    }
    // The first free slot joins the queued ones, the first lent one moving behind the rest.
    const u32 free = m_order[m_queued + m_lent];
    m_order[m_queued + m_lent] = m_order[m_queued];
    m_order[m_queued] = free;
    m_entries[free] = Entry{OutgoingDatagram{slot.subspan(offset, bytes), peer, ecn}, socket};
    ++m_queued;
    ++m_per_socket[socket];
    return true;
}

SendFlush SendQueue::flush(const SocketSet& sockets) noexcept
{
    SendFlush flushed;
    if (m_queued + m_lent == 0U)
    {
        return flushed;
    }
    if (m_share != 0U)
    {
        // A closed socket (a free slot) is owed no share until a flush with work sees it open.
        m_idle = 0U;
        for (u32 socket = 0U; socket < m_sockets && socket < sockets.size(); ++socket)
        {
            m_idle |= sockets[socket].is_open() ? 0U : (1U << socket);
        }
    }
    for (u32 index = 0U; index < sockets.size() && m_queued != 0U; ++index)
    {
        send_through(sockets[index], index, flushed);
    }
    u64 released[kMaxSetSockets];
    for (u32 socket = 0U; socket < kMaxSetSockets; ++socket)
    {
        released[socket] = (m_lenders[socket] != nullptr) ? m_lenders[socket]->sends_released(false) : 0U;
        m_per_socket[socket] = 0U;
        m_lent_per_socket[socket] = 0U;
    }
    // What is left in order, then what the host still reads, recounted per socket; the rest becomes free.
    const u32 used = m_queued + m_lent;
    u32 kept = 0U;
    for (u32 position = 0U; position < used; ++position)
    {
        Entry& entry = m_entries[m_order[position]];
        if (!entry.done && entry.socket >= sockets.size())
        {
            entry.done = true; // no such socket: it can never leave
            ++flushed.dropped;
        }
        if (!entry.done)
        {
            const u32 slot = m_order[position];
            m_order[position] = m_order[kept];
            m_order[kept++] = slot;
            if (entry.socket < m_sockets)
            {
                ++m_per_socket[entry.socket];
            }
        }
    }
    m_queued = kept;
    for (u32 position = m_queued; position < used; ++position)
    {
        Entry& entry = m_entries[m_order[position]];
        entry.lent = entry.lent && entry.socket < m_sockets && entry.number >= released[entry.socket];
        if (entry.lent)
        {
            const u32 slot = m_order[position];
            m_order[position] = m_order[kept];
            m_order[kept++] = slot;
            ++m_lent_per_socket[entry.socket];
        }
    }
    m_lent = kept - m_queued;
    return flushed;
}

u32 SendQueue::discard(u32 socket) noexcept
{
    if (socket >= m_sockets || socket >= kMaxSetSockets || m_per_socket[socket] == 0U)
    {
        return 0U;
    }
    // The other sockets' queued slots first, in order; the dropped ones then move past the lent ones to the free.
    u32 kept = 0U;
    for (u32 position = 0U; position < m_queued; ++position)
    {
        const u32 slot = m_order[position];
        if (m_entries[slot].socket != socket)
        {
            m_order[position] = m_order[kept];
            m_order[kept++] = slot;
        }
    }
    std::rotate(m_order + kept, m_order + m_queued, m_order + m_queued + m_lent);
    const u32 dropped = m_queued - kept;
    m_queued = kept;
    m_per_socket[socket] = 0U;
    return dropped;
}

void SendQueue::send_through(DatagramSocket& socket, u32 index, SendFlush& flushed) noexcept
{
    // One datagram past the batch tells whether its last train goes on: a segmenting socket makes trains of each call
    // (segment_train), so a batch ends before a train it would cut, and that train leaves whole in the next call.
    OutgoingDatagram batch[kSendQueueBatch + 1U];
    u32 slots[kSendQueueBatch + 1U];
    u32 places[kSendQueueBatch + 1U]; // each one's position in the order
    u32 position = 0U;
    for (;;)
    {
        usize count = 0U;
        for (; position < m_queued && count <= kSendQueueBatch; ++position)
        {
            const Entry& entry = m_entries[m_order[position]];
            if (!entry.done && entry.socket == index)
            {
                batch[count] = entry.datagram;
                places[count] = position;
                slots[count++] = m_order[position];
            }
        }
        const SocketFeatures features = socket.features();
        m_lenders[index] = features.lent_send ? &socket : m_lenders[index];
        const bool more = count > kSendQueueBatch;
        if (more)
        {
            usize last = 0U; // where the train holding the datagram past the batch begins
            for (usize at = 0U; features.segmented_send && at <= kSendQueueBatch;)
            {
                last = at;
                at += segment_train(cont::ConstSpan<OutgoingDatagram>(batch + at, count - at));
            }
            count = (last != 0U) ? last : kSendQueueBatch;
            position = places[count];
        }
        for (usize at = 0U; at < count;)
        {
            const u64 first = features.lent_send ? socket.sends_taken() : 0U;
            const BatchResult result = socket.send_stable(cont::ConstSpan<OutgoingDatagram>(batch + at, count - at));
            for (usize sent = 0U; sent < result.count; ++sent)
            {
                Entry& entry = m_entries[slots[at + sent]];
                entry.done = true;
                entry.lent = features.lent_send;
                entry.number = first + sent;
            }
            at += result.count;
            flushed.sent += result.count;
            if (result.error == SocketError::Busy || (result.error == SocketError::None && result.count == 0U))
            {
                return; // the rest of this socket's wait for the next flush
            }
            if (result.error != SocketError::None && at < count)
            {
                // That datagram alone cannot leave (an unreachable peer, a refused address): it is given up.
                m_entries[slots[at++]].done = true;
                ++flushed.dropped;
            }
        }
        if (!more)
        {
            return;
        }
    }
}

// ---- IoLoop ----

IoLoop::IoLoop(memory::IAllocator& allocator, const SocketSet& sockets, const TransportClock& clock, Ingress& ingress,
               IngressHandler& handler, const IoLoopConfig& config, MultiplexHandler* multiplex) noexcept
    : m_allocator(allocator), m_sockets(sockets), m_clock(clock), m_ingress(ingress), m_handler(handler),
      m_multiplex(multiplex), m_config(config),
      m_answers(allocator, config.queued_answers, kRelayHeaderBytes + kQuicMaxStatelessAnswerBytes, sockets.size())
{
    if (!sockets.ready() || !ingress.ready() || !m_answers.ready() || config.batch == 0U || config.batch > kMaxBatch ||
        config.slot_bytes < kQuicMinInitialDatagram || config.slot_bytes > kMaxUdpPayloadV6 ||
        config.batches_per_poll == 0U || config.max_wait_ns == 0U)
    {
        return;
    }
    // RFC 9443 section 3: a socket shared with STUN carries no greased QUIC bit, and its STUN needs a handler.
    if (config.multiplexed != 0U &&
        ((config.multiplexed >> sockets.size()) != 0U || multiplex == nullptr || handler.greases_quic_bit()))
    {
        return;
    }
    u32 coalescing = 0U;
    u32 lending = 0U;
    u32 closed = 0U;
    for (u32 socket = 0U; socket < sockets.size(); ++socket)
    {
        if (!sockets[socket].is_open())
        {
            closed |= 1U << socket; // a free slot, read once it opens
            continue;
        }
        const SocketFeatures features = sockets[socket].features();
        coalescing |= features.coalesced_receive ? (1U << socket) : 0U;
        lending |= features.lent_receive ? (1U << socket) : 0U;
        if (features.receive_bytes != 0U && features.receive_bytes < config.slot_bytes)
        {
            return; // a datagram the loop reads whole would arrive cut
        }
    }
    if (coalescing != 0U && (config.train_slots == 0U || config.train_slots > kMaxBatch))
    {
        return;
    }
    // Storage only for the sockets that read into it: a socket that lends fills empty slots with its own buffers. A
    // free slot may open as any kind, so it is provisioned for each (trains where train_slots is in range).
    const u32 every = (1U << sockets.size()) - 1U;
    const bool plain = ((coalescing | lending) & every) != every;
    const bool any_trains = config.train_slots != 0U && config.train_slots <= kMaxBatch;
    const u32 trains = ((coalescing & ~lending) != 0U || (closed != 0U && any_trains)) ? config.train_slots : 0U;
    u32 lent = (lending != 0U || closed != 0U) ? config.batch : 0U;
    if (((coalescing & lending) != 0U || (closed != 0U && any_trains)) && config.train_slots > lent)
    {
        lent = config.train_slots;
    }
    const usize buffer_bytes = plain ? usize{config.batch} * config.slot_bytes : 0U;
    const usize train_bytes = usize{trains} * kMaxTrainBytes;
    ReceivedDatagram* const slots = memory::try_construct_array<ReceivedDatagram>(allocator, config.batch);
    u8* const buffers = plain ? memory::try_construct_array<u8>(allocator, buffer_bytes) : nullptr;
    ReceivedDatagram* const train_slots =
        (trains != 0U) ? memory::try_construct_array<ReceivedDatagram>(allocator, trains) : nullptr;
    u8* const train_buffers = (trains != 0U) ? memory::try_construct_array<u8>(allocator, train_bytes) : nullptr;
    ReceivedDatagram* const lent_slots =
        (lent != 0U) ? memory::try_construct_array<ReceivedDatagram>(allocator, lent) : nullptr;
    const bool trains_held = trains == 0U || (train_slots != nullptr && train_buffers != nullptr);
    if (slots == nullptr || (plain && buffers == nullptr) || !trains_held || (lent != 0U && lent_slots == nullptr))
    {
        memory::destroy_array(allocator, slots, config.batch);
        memory::destroy_array(allocator, buffers, buffer_bytes);
        memory::destroy_array(allocator, train_slots, trains);
        memory::destroy_array(allocator, train_buffers, train_bytes);
        memory::destroy_array(allocator, lent_slots, lent);
        return;
    }
    for (u32 index = 0U; plain && index < config.batch; ++index)
    {
        slots[index].storage = cont::Span<u8>(buffers + (usize{index} * config.slot_bytes), config.slot_bytes);
    }
    for (u32 index = 0U; index < trains; ++index)
    {
        train_slots[index].storage = cont::Span<u8>(train_buffers + (usize{index} * kMaxTrainBytes), kMaxTrainBytes);
    }
    m_slots = slots;
    m_buffers = buffers;
    m_buffer_bytes = buffer_bytes;
    m_coalescing = coalescing;
    m_trains = train_slots;
    m_train_buffers = train_buffers;
    m_train_count = trains;
    m_lending = lending;
    m_lent = lent_slots;
    m_lent_count = lent;
    m_closed = closed;
}

IoLoop::~IoLoop()
{
    memory::destroy_array(m_allocator, m_slots, m_config.batch);
    memory::destroy_array(m_allocator, m_buffers, m_buffer_bytes);
    memory::destroy_array(m_allocator, m_trains, m_train_count);
    memory::destroy_array(m_allocator, m_train_buffers, usize{m_train_count} * kMaxTrainBytes);
    memory::destroy_array(m_allocator, m_lent, m_lent_count);
}

u64 IoLoop::poll() noexcept
{
    if (m_slots == nullptr)
    {
        return kNeverNs;
    }
    ++m_counters.polls;
    const u64 now = m_clock.monotonic_ns();
    const u64 unix_seconds = m_clock.unix_seconds();
    flush_answers();
    // Each socket is read until it has handed on batches_per_poll plain batches of datagrams this turn, however they
    // arrive (the receive that reaches the bound may end inside a train): a train slot holds one datagram from a peer
    // that does not segment, so counting receives would cut a coalescing socket's turn to train_slots datagrams each.
    const u64 budget = u64{m_config.batch} * m_config.batches_per_poll;
    for (u32 socket = 0U; socket < m_sockets.size(); ++socket)
    {
        if ((m_closed & (1U << socket)) != 0U && !take_up(socket, now))
        {
            continue;
        }
        const u64 start = m_counters.received;
        while (m_counters.received - start < budget)
        {
            BatchResult result;
            const bool full = receive_batch(socket, unix_seconds, result);
            if (result.error == SocketError::Closed && !m_sockets[socket].is_open())
            {
                m_closed |= 1U << socket; // closed in place: a free slot again
                tell_slot(socket, SlotTurn::Closed, now);
                break;
            }
            if (result.error != SocketError::None)
            {
                ++m_counters.receive_errors;
                break;
            }
            if (!full)
            {
                break;
            }
        }
    }
    flush_answers();
    if (m_config.multiplexed != 0U)
    {
        admit_streamed(now, unix_seconds);
    }
    const u64 next = m_handler.on_timers(m_clock.monotonic_ns());
    if (m_config.multiplexed == 0U)
    {
        return next;
    }
    const u64 shared = m_multiplex->on_timers(m_clock.monotonic_ns());
    read_channels();
    return (shared < next) ? shared : next;
}

void IoLoop::wait(u64 until_ns) noexcept
{
    const u64 now = m_clock.monotonic_ns();
    if (until_ns <= now)
    {
        return;
    }
    u64 span = until_ns - now;
    span = (span < m_config.max_wait_ns) ? span : m_config.max_wait_ns;
    if (m_answers.queued() != 0U && span > kAnswerRetryNs)
    {
        span = kAnswerRetryNs;
    }
    u64 also[kMaxWaitAlso] = {};
    u32 others = 0U;
    if (m_config.multiplexed != 0U)
    {
        others = m_multiplex->wait_handles(cont::Span<u64>(also, kMaxWaitAlso));
    }
    u32 woken = 0U;
    (void)m_sockets.wait_readable(span, cont::ConstSpan<u64>(also, others), woken);
    if (woken != 0U)
    {
        m_multiplex->on_wake(woken);
    }
}

void IoLoop::run(const std::atomic<bool>& stop) noexcept
{
    while (!stop.load(std::memory_order_acquire))
    {
        const u64 next = poll();
        if (stop.load(std::memory_order_acquire))
        {
            return;
        }
        wait(next);
    }
}

void IoLoop::tell_slot(u32 socket, SlotTurn turn, u64 now_ns) noexcept
{
    if (((m_config.multiplexed >> socket) & 1U) != 0U)
    {
        m_multiplex->on_slot(socket, turn, now_ns);
        read_channels();
    }
}

void IoLoop::read_channels() noexcept
{
    m_channels = m_multiplex->channel_sockets() & m_config.multiplexed;
}

bool IoLoop::take_up(u32 socket, u64 now_ns) noexcept
{
    const u32 bit = 1U << socket;
    if (!m_sockets[socket].is_open())
    {
        m_refused &= ~bit;
        return false;
    }
    if ((m_refused & bit) != 0U)
    {
        return false;
    }
    // Served only from the storage the loop holds: a free slot's (plain, lent, and trains where in range) or, for a
    // socket that closed and opened again in place, what the sockets open at construction needed.
    const SocketFeatures features = m_sockets[socket].features();
    const bool coalescing = features.coalesced_receive;
    bool held = coalescing ? m_trains != nullptr : m_buffers != nullptr;
    if (features.lent_receive)
    {
        held =
            m_lent != nullptr && (!coalescing || (m_config.train_slots != 0U && m_lent_count >= m_config.train_slots));
    }
    if ((features.receive_bytes != 0U && features.receive_bytes < m_config.slot_bytes) || !held)
    {
        m_refused |= bit;
        ++m_counters.sockets_refused;
        tell_slot(socket, SlotTurn::Refused, now_ns);
        return false;
    }
    m_coalescing = features.coalesced_receive ? (m_coalescing | bit) : (m_coalescing & ~bit);
    m_lending = features.lent_receive ? (m_lending | bit) : (m_lending & ~bit);
    m_closed &= ~bit;
    ++m_counters.sockets_opened;
    tell_slot(socket, SlotTurn::Taken, now_ns);
    return true;
}

bool IoLoop::receive_batch(u32 socket, u64 unix_seconds, BatchResult& result) noexcept
{
    const bool trains = (m_coalescing & (1U << socket)) != 0U;
    const bool lent = (m_lending & (1U << socket)) != 0U;
    ReceivedDatagram* slots = trains ? m_trains : m_slots;
    if (lent)
    {
        slots = m_lent;
    }
    const u32 count = trains ? m_config.train_slots : m_config.batch;
    for (u32 index = 0U; lent && index < count; ++index)
    {
        slots[index].storage = cont::Span<u8>(); // each slot asks for the socket's own buffer
    }
    result = m_sockets[socket].receive(cont::Span<ReceivedDatagram>(slots, count));
    // Read after the receive, so no datagram of the batch arrived later: a connection's receive time and its reading
    // of the peer's (draft-ietf-quic-receive-ts-04 section 7.3, S73) are never older than the datagram.
    const u64 now_ns = (result.count != 0U) ? m_clock.monotonic_ns() : 0U;
    for (usize index = 0U; index < result.count; ++index)
    {
        ReceivedDatagram& slot = slots[index];
        slot.socket = socket;
        // A lent datagram is cut to slot_bytes below as a slot of that size would have cut it.
        if ((!trains && !lent) || slot.too_big != 0U)
        {
            ++m_counters.received;
            deliver(slot, now_ns, unix_seconds);
            continue;
        }
        // A train slot holds a train or one datagram, each handed on as its own.
        m_counters.trains += (slot.segment != 0U) ? 1U : 0U;
        detail::split_train(slot, m_config.slot_bytes,
                            [&](ReceivedDatagram& one)
                            {
                                ++m_counters.received;
                                deliver(one, now_ns, unix_seconds);
                            });
    }
    return result.count == count;
}

void IoLoop::deliver(ReceivedDatagram& datagram, u64 now_ns, u64 unix_seconds) noexcept
{
    if (datagram.too_big != 0U)
    {
        ++m_counters.too_big;
        report_too_big(datagram, now_ns);
        return;
    }
    if ((m_config.multiplexed & (1U << datagram.socket)) != 0U && demultiplex(datagram, now_ns, unix_seconds))
    {
        return;
    }
    admit(datagram, now_ns, unix_seconds);
}

void IoLoop::admit(ReceivedDatagram& datagram, u64 now_ns, u64 unix_seconds) noexcept
{
    const IngressDecision decision = m_ingress.classify(datagram.storage.first(datagram.size), datagram.truncated,
                                                        datagram.peer, now_ns, unix_seconds);
    switch (decision.action)
    {
    case IngressAction::Route:
        m_handler.on_route(decision, datagram, now_ns);
        break;
    case IngressAction::Admit:
        m_handler.on_admit(decision, datagram, now_ns);
        break;
    case IngressAction::Early:
        m_handler.on_early(decision, datagram, now_ns);
        break;
    case IngressAction::StatelessReset:
        if (m_handler.on_unrouted(decision, datagram, now_ns))
        {
            break;
        }
        if (datagram.socket < kMaxSetSockets && ((m_config.multiplexed >> datagram.socket) & 1U) != 0U &&
            m_multiplex->turn_server(datagram.peer))
        {
            ++m_counters.turn_unanswered;
            break;
        }
        queue_answer(decision, datagram, now_ns, unix_seconds);
        break;
    case IngressAction::Retry:
    case IngressAction::NegotiateVersion:
    case IngressAction::InvalidToken:
        queue_answer(decision, datagram, now_ns, unix_seconds);
        break;
    case IngressAction::Drop:
        // A stateless reset can be shorter than any packet this side would open (RFC 9000 section 10.3.1).
        if (decision.reason == DropReason::UnknownConnection ||
            (decision.reason == DropReason::TooShortToProtect && decision.header.type == QuicPacketType::OneRtt))
        {
            static_cast<void>(m_handler.on_unrouted(decision, datagram, now_ns));
        }
        break;
    }
}

bool IoLoop::demultiplex(ReceivedDatagram& datagram, u64 now_ns, u64 unix_seconds) noexcept
{
    // An empty datagram is not STUN: the ingress drops it as it drops any too short to be a packet.
    if (datagram.size == 0U)
    {
        return false;
    }
    const u8 first = datagram.storage[0];
    const IceDatagram kind = ice_demultiplex(first, false);
    RelayedDatagram relayed;
    if (kind == IceDatagram::Quic)
    {
        // RFC 9443 section 3: 64 to 79 from a TURN server the socket allocated on is channel data, which only the
        // handler can tell by its source, and only on a socket it names; anyone else's is QUIC's.
        if (((m_channels >> datagram.socket) & 1U) == 0U || first > 79U || datagram.truncated ||
            !m_multiplex->on_channel(datagram, now_ns, relayed))
        {
            return false;
        }
        ++m_counters.channel_data;
        read_channels();
        admit_relayed(datagram, relayed, now_ns, unix_seconds);
        return true;
    }
    if (kind == IceDatagram::Stun && datagram.truncated)
    {
        ++m_counters.stun_cut; // never handed on: a TURN server's Data indication of a large datagram, say (S92.5)
        return true;
    }
    if (kind == IceDatagram::Stun)
    {
        ++m_counters.multiplexed;
        m_multiplex->on_stun(datagram, now_ns, relayed);
        read_channels();
        admit_relayed(datagram, relayed, now_ns, unix_seconds);
        return true;
    }
    // ZRTP, DTLS and RTP never ride a Cerid shared socket.
    ++m_counters.foreign;
    return true;
}

void IoLoop::admit_relayed(const ReceivedDatagram& datagram, const RelayedDatagram& relayed, u64 now_ns,
                           u64 unix_seconds) noexcept
{
    if (relayed.bytes.empty())
    {
        return;
    }
    ReceivedDatagram unwrapped;
    if (unwrap(datagram, relayed, unwrapped))
    {
        unwrapped.ecn = relayed.ecn;
        ++m_counters.relayed;
        admit(unwrapped, now_ns, unix_seconds);
    }
}

void IoLoop::admit_streamed(u64 now_ns, u64 unix_seconds) noexcept
{
    // A stream's datagrams count against the turn's budget as one socket's would.
    const u64 budget = u64{m_config.batch} * m_config.batches_per_poll;
    ReceivedDatagram datagram;
    for (u64 taken = 0U; taken < budget && m_multiplex->next_streamed(now_ns, datagram); ++taken)
    {
        if (!is_relayed_socket(datagram.socket) || datagram.socket >= kFirstRelayedSocket + kMaxRelayedSockets ||
            datagram.size > datagram.storage.size())
        {
            ++m_counters.foreign;
            continue;
        }
        ++m_counters.relayed;
        ++m_counters.streamed;
        admit(datagram, now_ns, unix_seconds);
    }
}

bool IoLoop::unwrap(const ReceivedDatagram& datagram, const RelayedDatagram& relayed, ReceivedDatagram& out) noexcept
{
    // Only bytes of the datagram itself (the loop's, which a connection may decrypt in place) on a relayed socket: what
    // else a handler named is dropped as foreign.
    const auto start = reinterpret_cast<std::uintptr_t>(datagram.storage.data());
    const auto inner = reinterpret_cast<std::uintptr_t>(relayed.bytes.data());
    if (!is_relayed_socket(relayed.socket) || relayed.socket >= kFirstRelayedSocket + kMaxRelayedSockets ||
        inner < start || relayed.bytes.size() > datagram.size || inner - start > datagram.size - relayed.bytes.size())
    {
        ++m_counters.foreign;
        return false;
    }
    out = ReceivedDatagram{};
    out.storage = datagram.storage.subspan(static_cast<usize>(inner - start), relayed.bytes.size());
    out.size = relayed.bytes.size();
    out.peer = relayed.peer;
    out.socket = relayed.socket;
    return true;
}

// Never inlined: reports are rare, and inlined they made deliver() too large for GCC to inline into the receive
// loop, a call per datagram (2026-12-14).
CRD_NOINLINE void IoLoop::report_too_big(const ReceivedDatagram& report, u64 now_ns) noexcept
{
    // Only a socket holding an allocation hears from a TURN server (S92).
    RelayedDatagram relayed;
    const u32 limit = (((m_channels >> report.socket) & 1U) != 0U) ? m_multiplex->relayed_too_big(report, relayed) : 0U;
    if (limit == 0U)
    {
        m_handler.on_too_big(report, now_ns);
        return;
    }
    ReceivedDatagram unwrapped;
    if (unwrap(report, relayed, unwrapped))
    {
        unwrapped.too_big = limit;
        ++m_counters.relayed_too_big;
        m_handler.on_too_big(unwrapped, now_ns);
    }
}

void IoLoop::queue_answer(const IngressDecision& decision, const ReceivedDatagram& datagram, u64 now_ns,
                          u64 unix_seconds) noexcept
{
    if (!is_relayed_socket(datagram.socket))
    {
        const cont::Span<u8> out = m_answers.room(datagram.socket);
        if (out.empty())
        {
            ++m_counters.answers_dropped;
            return;
        }
        const usize bytes = m_ingress.answer(decision, datagram.peer, unix_seconds, out);
        // Admitted just now, so it queues; an answer not built (0 bytes) queues nothing and is the ingress's to count.
        static_cast<void>(m_answers.push(bytes, datagram.peer, Ecn::NotEct, datagram.socket));
        return;
    }
    // A relayed datagram's answer goes back through the relay it came by, never from the set's socket around it.
    PathRelay* const relay = m_multiplex->path_relay();
    RelayRoute route;
    const cont::Span<u8> out = (relay != nullptr && relay->relayed_route(datagram.socket, route))
                                   ? m_answers.room(route.socket)
                                   : cont::Span<u8>();
    if (out.empty())
    {
        ++m_counters.answers_dropped;
        return;
    }
    const usize bytes = m_ingress.answer(decision, datagram.peer, unix_seconds, out.subspan(kRelayHeaderBytes));
    if (bytes == 0U)
    {
        return;
    }
    RelayHint hint;
    const RelayWrap wrapped = relay->wrap(datagram.socket, datagram.peer, out.first(kRelayHeaderBytes + bytes),
                                          Ecn::NotEct, now_ns, hint, route);
    if (wrapped == RelayWrap::Wrapped)
    {
        static_cast<void>(m_answers.push(kRelayHeaderBytes + bytes, route.server, Ecn::NotEct, route.socket));
    }
    m_counters.answers_dropped += (wrapped == RelayWrap::Dropped) ? 1U : 0U;
}

void IoLoop::flush_answers() noexcept
{
    const SendFlush flushed = m_answers.flush(m_sockets);
    m_counters.answers_sent += flushed.sent;
    m_counters.answers_dropped += flushed.dropped;
}

} // namespace crd::net
