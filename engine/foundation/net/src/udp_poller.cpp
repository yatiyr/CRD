// crd-net -- many datagram sockets on one thread (NET-REACH; docs/design/network-foundation.md#turn-host).

#include "ready_set.hpp"

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/udp_poller.hpp>

#include <utility>

namespace crd::net
{
namespace
{
// The reports one wait takes from the ready set at most; the rest are reported by the next.
constexpr usize kWaitBatch = 64U;
} // namespace

u8& UdpPoller::note_of(void* owner, u32 token) noexcept
{
    return static_cast<UdpPoller*>(owner)->m_notes[token];
}

UdpPoller::UdpPoller(memory::IAllocator& allocator, u32 slots) noexcept : m_allocator(allocator), m_slots(slots)
{
    if (slots == 0U || slots > kDatagramMaxSlots)
    {
        return;
    }
    m_sockets = memory::try_construct_array<UdpSocket>(allocator, slots);
    m_notes = memory::try_construct_array<u8>(allocator, slots);
    m_set = memory::construct<ReadySet>(allocator, allocator, slots, &UdpPoller::note_of, this);
    if (m_sockets == nullptr || m_notes == nullptr || m_set == nullptr || !m_set->ready())
    {
        release();
    }
}

UdpPoller::~UdpPoller()
{
    release();
}

void UdpPoller::release() noexcept
{
    memory::destroy(m_allocator, m_set); // before its sockets close, as a stream host's
    memory::destroy_array(m_allocator, m_sockets, m_slots);
    memory::destroy_array(m_allocator, m_notes, m_slots);
    m_set = nullptr;
    m_sockets = nullptr;
    m_notes = nullptr;
}

bool UdpPoller::queued() const noexcept
{
    return m_set != nullptr && m_set->queued();
}

UdpSocket* UdpPoller::open(u32 slot, const UdpOptions& options, SocketError& error) noexcept
{
    UdpOptions plain = options;
    plain.ring_buffers = 0U;
    plain.registered_io = false;
    UdpSocket socket = UdpSocket::open(plain, error);
    if (error != SocketError::None)
    {
        return nullptr;
    }
    if (!m_set->watch(slot, socket.m_handle, kStreamReadable))
    {
        error = SocketError::Resources;
        return nullptr;
    }
    m_notes[slot] = 0U;
    m_sockets[slot] = std::move(socket);
    return &m_sockets[slot];
}

UdpSocket* UdpPoller::socket(u32 slot) noexcept
{
    return m_sockets[slot].is_open() ? &m_sockets[slot] : nullptr;
}

BatchResult UdpPoller::receive(u32 slot, cont::Span<ReceivedDatagram> slots) noexcept
{
    // A read sets the slot's event again while datagrams wait (WSAEventSelect), so the poll set owes it no look.
    m_notes[slot] = static_cast<u8>(m_notes[slot] & ~kStreamReadable);
    return m_sockets[slot].receive(slots);
}

void UdpPoller::close(u32 slot) noexcept
{
    m_set->forget(slot);
    m_sockets[slot].close();
}

usize UdpPoller::wait(cont::Span<u32> out, u64 timeout_ns) noexcept
{
    StreamReady reports[kWaitBatch];
    const usize room = (out.size() < kWaitBatch) ? out.size() : kWaitBatch;
    const usize filled = m_set->wait(cont::Span<StreamReady>(reports, room), timeout_ns);
    // An error is read as readable: Linux's ICMP report about a sent datagram is taken by the next receive (the
    // error a receive meets has it read the queue, as UdpSocket reads it), so a report never holds a slot ready.
    for (usize at = 0U; at < filled; ++at)
    {
        out[at] = reports[at].token;
    }
    return filled;
}

} // namespace crd::net
