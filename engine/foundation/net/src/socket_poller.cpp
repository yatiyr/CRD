// crd-net -- many datagram and stream sockets on one thread, one wait (NET-REACH;
// docs/design/network-foundation.md#turn-host).

#include "ready_set.hpp"

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/socket_poller.hpp>

#include <utility>

namespace crd::net
{
namespace
{
// The reports one wait takes from the ready set at most; the rest are reported by the next.
constexpr usize kWaitBatch = 64U;
} // namespace

u32 HostPoller::token_of(SocketKind kind, u32 index) const noexcept
{
    switch (kind)
    {
    case SocketKind::Datagram:
        return index;
    case SocketKind::Stream:
        return m_slots + index;
    case SocketKind::Listener:
        break;
    }
    return m_slots + m_stream_slots + index;
}

u8& HostPoller::note_of(void* owner, u32 token) noexcept
{
    auto& poller = *static_cast<HostPoller*>(owner);
#if CRD_OS_WINDOWS
    if (token >= poller.m_slots + poller.m_stream_slots)
    {
        return poller.m_listeners[token - poller.m_slots - poller.m_stream_slots].m_unsignalled;
    }
    if (token >= poller.m_slots)
    {
        return poller.m_streams[token - poller.m_slots].m_unsignalled;
    }
#endif
    return poller.m_notes[token]; // a datagram slot's: the poll set, which alone asks, is Windows'
}

HostPoller::HostPoller(memory::IAllocator& allocator, u32 slots, u32 streams, u32 listeners) noexcept
    : m_allocator(allocator), m_slots(slots), m_stream_slots(streams), m_listener_slots(listeners)
{
    if (slots == 0U || slots > kDatagramMaxSlots || streams > kStreamMaxSlots || listeners > kHostMaxListeners)
    {
        return;
    }
    m_sockets = memory::try_construct_array<UdpSocket>(allocator, slots);
    m_notes = memory::try_construct_array<u8>(allocator, slots);
    if (streams != 0U)
    {
        m_streams = memory::try_construct_array<TcpSocket>(allocator, streams);
    }
    if (listeners != 0U)
    {
        m_listeners = memory::try_construct_array<TcpListener>(allocator, listeners);
    }
    m_set = memory::construct<ReadySet>(allocator, allocator, slots + streams + listeners, &HostPoller::note_of, this);
    if (m_sockets == nullptr || m_notes == nullptr || (streams != 0U && m_streams == nullptr) ||
        (listeners != 0U && m_listeners == nullptr) || m_set == nullptr || !m_set->ready())
    {
        release();
    }
}

HostPoller::~HostPoller()
{
    release();
}

void HostPoller::release() noexcept
{
    memory::destroy(m_allocator, m_set); // before its sockets close, as a stream host's
    memory::destroy_array(m_allocator, m_sockets, m_slots);
    memory::destroy_array(m_allocator, m_notes, m_slots);
    memory::destroy_array(m_allocator, m_streams, m_stream_slots);
    memory::destroy_array(m_allocator, m_listeners, m_listener_slots);
    m_set = nullptr;
    m_sockets = nullptr;
    m_notes = nullptr;
    m_streams = nullptr;
    m_listeners = nullptr;
}

bool HostPoller::queued() const noexcept
{
    return m_set != nullptr && m_set->queued();
}

// ---- Datagram slots ----

UdpSocket* HostPoller::open(u32 slot, const UdpOptions& options, SocketError& error) noexcept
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

UdpSocket* HostPoller::socket(u32 slot) noexcept
{
    return m_sockets[slot].is_open() ? &m_sockets[slot] : nullptr;
}

BatchResult HostPoller::receive(u32 slot, cont::Span<ReceivedDatagram> slots) noexcept
{
    // A read sets the slot's event again while datagrams wait (WSAEventSelect), so the poll set owes it no look.
    m_notes[slot] = static_cast<u8>(m_notes[slot] & ~kStreamReadable);
    return m_sockets[slot].receive(slots);
}

void HostPoller::close(u32 slot) noexcept
{
    m_set->forget(slot);
    m_sockets[slot].close();
}

usize HostPoller::wait(cont::Span<u32> out, u64 timeout_ns) noexcept
{
    StreamReady reports[kWaitBatch];
    const usize room = (out.size() < kWaitBatch) ? out.size() : kWaitBatch;
    const usize filled = m_set->wait(cont::Span<StreamReady>(reports, room), timeout_ns);
    // An error is read as readable: Linux's ICMP report about a sent datagram is taken by the next receive (the
    // error a receive meets has it read the queue, as UdpSocket reads it), so a report never holds a slot ready.
    usize count = 0U;
    for (usize at = 0U; at < filled; ++at)
    {
        if (reports[at].token < m_slots)
        {
            out[count++] = reports[at].token;
        }
    }
    return count;
}

// ---- Streams ----

bool HostPoller::listen(u32 index, const TcpListenOptions& options, Endpoint& bound, SocketError& error) noexcept
{
    TcpListener listener = TcpListener::open(options, error);
    if (error != SocketError::None)
    {
        return false;
    }
    if (!m_set->watch(token_of(SocketKind::Listener, index), listener.m_handle, kStreamReadable))
    {
        error = SocketError::Resources;
        return false;
    }
    bound = listener.local_endpoint();
    m_listeners[index] = std::move(listener);
    return true;
}

void HostPoller::unlisten(u32 index) noexcept
{
    m_set->forget(token_of(SocketKind::Listener, index));
    m_listeners[index].close();
}

StreamSocket* HostPoller::accept(u32 listener, u32 slot, SocketError& error) noexcept
{
    TcpSocket socket = m_listeners[listener].accept(error);
    if (error != SocketError::None)
    {
        return nullptr;
    }
    if (!m_set->watch(token_of(SocketKind::Stream, slot), socket.m_handle, kStreamReadable))
    {
        error = SocketError::Resources;
        socket.abort();
        return nullptr;
    }
    m_streams[slot] = std::move(socket);
    return &m_streams[slot];
}

void HostPoller::interest(SocketKind kind, u32 index, u8 interests) noexcept
{
    const u64 handle = (kind == SocketKind::Listener) ? m_listeners[index].m_handle : m_streams[index].m_handle;
    m_set->interest(token_of(kind, index), handle, interests);
}

void HostPoller::close_stream(u32 slot, bool reset) noexcept
{
    m_set->forget(token_of(SocketKind::Stream, slot));
    if (reset)
    {
        m_streams[slot].abort();
    }
    else
    {
        m_streams[slot].close();
    }
}

usize HostPoller::wait(cont::Span<SocketReady> out, u64 timeout_ns) noexcept
{
    StreamReady reports[kWaitBatch];
    const usize room = (out.size() < kWaitBatch) ? out.size() : kWaitBatch;
    const usize filled = m_set->wait(cont::Span<StreamReady>(reports, room), timeout_ns);
    const u32 listeners = m_slots + m_stream_slots;
    for (usize at = 0U; at < filled; ++at)
    {
        const u32 token = reports[at].token;
        SocketReady& report = out[at];
        report.ready = reports[at].ready;
        if (token < m_slots)
        {
            report = SocketReady{token, kStreamReadable, SocketKind::Datagram}; // an error is read as readable
        }
        else if (token < listeners)
        {
            report.index = token - m_slots;
            report.kind = SocketKind::Stream;
        }
        else
        {
            report.index = token - listeners;
            report.kind = SocketKind::Listener;
        }
    }
    return filled;
}

} // namespace crd::net
