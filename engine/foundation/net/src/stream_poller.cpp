// crd-net -- many byte-stream connections on one thread (4.2a; docs/design/network-foundation.md#stream-host).

#include "ready_set.hpp"

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/stream_poller.hpp>

#include <utility>

namespace crd::net
{

// The listener's token in the ready set: after the slots.
u32 TcpPoller::token_of(u32 token) const noexcept
{
    return (token == kStreamListener) ? m_slots : token;
}

#if CRD_OS_WINDOWS
u8& TcpPoller::note_of(void* owner, u32 token) noexcept
{
    auto& poller = *static_cast<TcpPoller*>(owner);
    return (token == poller.m_slots) ? poller.m_listener->m_unsignalled : poller.m_sockets[token].m_unsignalled;
}
#endif

TcpPoller::TcpPoller(memory::IAllocator& allocator, u32 slots, TcpListener* listener,
                     const TcpOptions& connect_options) noexcept
    : m_allocator(allocator), m_listener(listener), m_options(connect_options), m_slots(slots)
{
    if (slots == 0U || slots > kStreamMaxSlots || (listener != nullptr && !listener->is_open()))
    {
        return;
    }
    m_sockets = memory::try_construct_array<TcpSocket>(allocator, slots);
#if CRD_OS_WINDOWS
    if (listener != nullptr)
    {
        listener->m_unsignalled = 0U; // a borrowed listener's note from an earlier set lists it nowhere here
    }
    m_set = memory::construct<ReadySet>(allocator, allocator, slots + 1U, &TcpPoller::note_of, this);
#else
    m_set = memory::construct<ReadySet>(allocator, allocator, slots + 1U, nullptr, nullptr);
#endif
    if (m_sockets == nullptr || m_set == nullptr || !m_set->ready() ||
        (listener != nullptr && !m_set->watch(m_slots, listener->m_handle, kStreamReadable)))
    {
        release();
    }
}

TcpPoller::~TcpPoller()
{
    release();
}

void TcpPoller::release() noexcept
{
    // The set goes before its sockets close, and lets the borrowed listener go: it outlives the poller.
    if (m_set != nullptr && m_set->ready() && m_listener != nullptr && m_listener->is_open())
    {
        m_set->release(m_slots, m_listener->m_handle);
    }
    memory::destroy(m_allocator, m_set);
    memory::destroy_array(m_allocator, m_sockets, m_slots);
    m_set = nullptr;
    m_sockets = nullptr;
}

bool TcpPoller::queued() const noexcept
{
    return m_set != nullptr && m_set->queued();
}

StreamSocket* TcpPoller::accept(u32 slot, SocketError& error) noexcept
{
    error = SocketError::Closed;
    if (m_listener == nullptr)
    {
        return nullptr;
    }
    TcpSocket socket = m_listener->accept(error);
    if (error != SocketError::None)
    {
        return nullptr;
    }
    if (!m_set->watch(slot, socket.m_handle, kStreamReadable))
    {
        error = SocketError::Resources;
        socket.abort();
        return nullptr;
    }
    m_sockets[slot] = std::move(socket);
    return &m_sockets[slot];
}

StreamSocket* TcpPoller::connect(u32 slot, const Endpoint& peer, const IpAddress& from, SocketError& error) noexcept
{
    TcpSocket socket = TcpSocket::connect(peer, from, m_options, error);
    if (error != SocketError::None)
    {
        return nullptr;
    }
    if (!m_set->watch(slot, socket.m_handle, kStreamWritable))
    {
        error = SocketError::Resources;
        return nullptr;
    }
    m_sockets[slot] = std::move(socket);
    return &m_sockets[slot];
}

SocketError TcpPoller::connected(u32 slot) noexcept
{
    return m_sockets[slot].connected();
}

void TcpPoller::interest(u32 token, u8 interests) noexcept
{
    const u64 handle = (token == kStreamListener) ? m_listener->m_handle : m_sockets[token].m_handle;
    m_set->interest(token_of(token), handle, interests);
}

void TcpPoller::close(u32 slot, bool reset) noexcept
{
    m_set->forget(slot);
    if (reset)
    {
        m_sockets[slot].abort();
    }
    else
    {
        m_sockets[slot].close();
    }
}

usize TcpPoller::wait(cont::Span<StreamReady> out, u64 timeout_ns) noexcept
{
    const usize filled = m_set->wait(out, timeout_ns);
    for (usize at = 0U; at < filled; ++at)
    {
        out[at].token = (out[at].token == m_slots) ? kStreamListener : out[at].token;
    }
    return filled;
}

u64 TcpPoller::wait_handle() noexcept
{
    return m_set->wait_handle();
}

void TcpPoller::woken() noexcept
{
    m_set->woken();
}

} // namespace crd::net
