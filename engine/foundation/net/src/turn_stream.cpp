// crd-net -- one TURN client's connection to its server over TCP (turn_stream.hpp; contract:
// docs/design/network-foundation.md#turn-client, S86 decision 8).

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/stream_poller.hpp>
#include <crd/net/turn_stream.hpp>

#include <cstring>

namespace crd::net
{
namespace
{
inline constexpr u32 kMaxSendBytes = 16U * 1024U * 1024U;

// Whether a message the client writes is a request (STUN, the class bits C1 and C0 both 0), which the server answers.
[[nodiscard]] bool request(cont::ConstSpan<u8> message) noexcept
{
    return message.size() >= 2U && message[0] < 0x40U && (message[0] & 0x01U) == 0U && (message[1] & 0x10U) == 0U;
}

[[nodiscard]] u64 request_room(const TurnStreamConfig& config) noexcept
{
    return u64{config.requests} * kTurnRequestBytes;
}

[[nodiscard]] bool valid(const TurnStreamConfig& config) noexcept
{
    return config.receive_bytes >= 1280U && config.receive_bytes <= kStunMaxBytes && config.requests != 0U &&
           config.send_bytes <= kMaxSendBytes && config.send_bytes >= request_room(config) + kTurnStreamDataBytes;
}
} // namespace

TurnStream::TurnStream(memory::IAllocator& allocator, const TurnStreamConfig& config, StreamPoller& poller,
                       u32 slot) noexcept
    : m_allocator(allocator), m_config(config), m_poller(poller), m_slot(slot)
{
    if (!valid(config))
    {
        return;
    }
    m_out = memory::try_allocate_array<u8>(m_allocator, config.send_bytes);
    if (m_out == nullptr)
    {
        return;
    }
    m_in = memory::try_allocate_array<u8>(m_allocator, config.receive_bytes);
    if (m_in == nullptr)
    {
        memory::deallocate_array(m_allocator, m_out);
        m_out = nullptr;
    }
}

TurnStream::~TurnStream()
{
    if (m_state == TurnStreamState::Connecting || m_state == TurnStreamState::Open)
    {
        m_poller.close(m_slot, true);
    }
    memory::deallocate_array(m_allocator, m_in);
    memory::deallocate_array(m_allocator, m_out);
}

bool TurnStream::open(const Endpoint& server, const IpAddress& from, SocketError& error) noexcept
{
    if (!ready() || m_state == TurnStreamState::Connecting || m_state == TurnStreamState::Open)
    {
        error = SocketError::Closed;
        return false;
    }
    m_server = server;
    m_end = TurnStreamEnd::None;
    m_error = SocketError::None;
    m_in_start = 0U;
    m_in_end = 0U;
    m_skip = 0U;
    m_stopped = false;
    m_stop = SocketError::None;
    m_out_start = 0U;
    m_out_end = 0U;
    m_blocked = false;
    m_socket = m_poller.connect(m_slot, server, from, error);
    if (m_socket == nullptr)
    {
        m_state = TurnStreamState::Closed;
        m_end = TurnStreamEnd::Socket;
        m_error = error;
        return false;
    }
    m_state = TurnStreamState::Connecting;
    m_interests = kStreamWritable; // as the poller reports a connection being made
    return true;
}

bool TurnStream::send(cont::ConstSpan<u8> message) noexcept
{
    if (m_state != TurnStreamState::Connecting && m_state != TurnStreamState::Open)
    {
        return false;
    }
    const usize framed = turn_stream_bytes(message.size());
    const usize free = m_config.send_bytes - held();
    const bool asks = request(message);
    if (framed > free || (!asks && framed + static_cast<usize>(request_room(m_config)) > free))
    {
        if (asks)
        {
            finish(TurnStreamEnd::Refused, SocketError::None, true);
        }
        else
        {
            ++m_counters.dropped;
        }
        return false;
    }
    if (m_out_end + framed > m_config.send_bytes)
    {
        std::memmove(m_out, m_out + m_out_start, held());
        m_out_end -= m_out_start;
        m_out_start = 0U;
    }
    u8* const place = m_out + m_out_end;
    std::memcpy(place, message.data(), message.size());
    std::memset(place + message.size(), 0, framed - message.size()); // section 12.5's padding
    m_out_end += static_cast<u32>(framed);
    ++m_counters.queued;
    // Written at once while the socket has room; queued behind a blocked write or a connection being made.
    if (m_state == TurnStreamState::Open && !m_blocked && !write())
    {
        return false; // the connection failed under it
    }
    want();
    return true;
}

void TurnStream::serve(u8 ready) noexcept
{
    if (m_state == TurnStreamState::Connecting)
    {
        if (ready == 0U)
        {
            return;
        }
        const SocketError made = m_poller.connected(m_slot);
        if (made == SocketError::Busy)
        {
            return;
        }
        if (made != SocketError::None)
        {
            finish(TurnStreamEnd::Socket, made, true);
            return;
        }
        m_state = TurnStreamState::Open; // reported writable: what waited is written now
    }
    if (m_state != TurnStreamState::Open)
    {
        return;
    }
    if ((ready & kStreamWritable) != 0U && held() != 0U && !write())
    {
        return;
    }
    if ((ready & kStreamReadable) != 0U && !m_stopped)
    {
        read();
    }
    want();
}

bool TurnStream::write() noexcept
{
    while (m_out_start < m_out_end)
    {
        const StreamResult result = m_socket->write(cont::ConstSpan<u8>(m_out + m_out_start, held()));
        m_out_start += static_cast<u32>(result.bytes);
        if (result.error == SocketError::Busy || (result.error == SocketError::None && result.bytes == 0U))
        {
            break;
        }
        if (result.error != SocketError::None)
        {
            finish(TurnStreamEnd::Socket, result.error, true);
            return false;
        }
    }
    m_blocked = m_out_start != m_out_end;
    if (!m_blocked)
    {
        m_out_start = 0U;
        m_out_end = 0U;
    }
    return true;
}

void TurnStream::read() noexcept
{
    if (m_in_start != 0U)
    {
        std::memmove(m_in, m_in + m_in_start, m_in_end - m_in_start);
        m_in_end -= m_in_start;
        m_in_start = 0U;
    }
    // At most a buffer's worth a call, skipped bytes included: the poller reports the rest again.
    usize budget = m_config.receive_bytes;
    while (budget != 0U && m_in_end < m_config.receive_bytes)
    {
        u8* const place = m_in + m_in_end;
        usize space = m_config.receive_bytes - m_in_end;
        space = (space < budget) ? space : budget;
        const StreamResult result = m_socket->read(cont::Span<u8>(place, space));
        budget -= result.bytes;
        usize got = result.bytes;
        if (m_skip != 0U && got != 0U)
        {
            // What is left of a message longer than the buffer, read past.
            const usize past = (m_skip < got) ? m_skip : got;
            std::memmove(place, place + past, got - past);
            got -= past;
            m_skip -= static_cast<u32>(past);
        }
        m_in_end += static_cast<u32>(got);
        if (result.error != SocketError::None && result.error != SocketError::Busy)
        {
            m_stopped = true;
            m_stop = result.error;
            return;
        }
        if (result.ended)
        {
            m_stopped = true;
            return;
        }
        if (result.bytes < space)
        {
            return; // drained: a level readiness reports what comes next
        }
    }
}

bool TurnStream::next(cont::ConstSpan<u8>& out) noexcept
{
    if (m_state != TurnStreamState::Open)
    {
        return false;
    }
    while (m_in_start < m_in_end)
    {
        const cont::ConstSpan<u8> rest(m_in + m_in_start, m_in_end - m_in_start);
        const TurnFrame frame = turn_frame(rest);
        if (frame.kind == TurnFrameKind::Invalid)
        {
            finish(TurnStreamEnd::Invalid, SocketError::None, true);
            return false;
        }
        if (frame.kind != TurnFrameKind::Partial)
        {
            out = rest.first(frame.bytes);
            m_in_start += static_cast<u32>(frame.bytes);
            ++m_counters.received;
            return true;
        }
        if (frame.bytes <= m_config.receive_bytes)
        {
            break; // its rest is still to come
        }
        // Longer than the buffer holds: its length is known, so the stream is read past it.
        m_skip = static_cast<u32>(frame.bytes - rest.size());
        m_in_start = m_in_end;
        ++m_counters.oversize;
    }
    if (m_stopped)
    {
        m_counters.cut += m_in_end - m_in_start;
        if (m_stop == SocketError::None)
        {
            finish(TurnStreamEnd::Ended, SocketError::None, held() != 0U);
        }
        else
        {
            finish(TurnStreamEnd::Socket, m_stop, true);
        }
        return false;
    }
    if (m_in_start == m_in_end)
    {
        m_in_start = 0U;
        m_in_end = 0U;
    }
    want();
    return false;
}

void TurnStream::close(bool reset) noexcept
{
    if (m_state == TurnStreamState::Connecting || m_state == TurnStreamState::Open)
    {
        finish(TurnStreamEnd::Closed, SocketError::None, reset || held() != 0U);
    }
}

void TurnStream::finish(TurnStreamEnd end, SocketError error, bool reset) noexcept
{
    m_poller.close(m_slot, reset);
    m_socket = nullptr;
    m_state = TurnStreamState::Closed;
    m_end = end;
    m_error = error;
    m_interests = 0U;
    m_out_start = 0U;
    m_out_end = 0U;
    m_blocked = false;
}

void TurnStream::want() noexcept
{
    if (m_state != TurnStreamState::Open)
    {
        return;
    }
    // Room to read: whatever precedes a message is handed on by next() before the buffer is read into again.
    const bool room = !m_stopped && (m_in_start != 0U || m_in_end < m_config.receive_bytes);
    const u8 interests = static_cast<u8>((room ? kStreamReadable : 0U) | (m_blocked ? kStreamWritable : 0U));
    if (interests != m_interests)
    {
        m_interests = interests;
        m_poller.interest(m_slot, interests);
    }
}

} // namespace crd::net
