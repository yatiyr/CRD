#pragma once

// crd-net -- one TURN client's connection to its server over TCP (NET-REACH; contract:
// docs/design/network-foundation.md#turn-client, S86 decision 8; RFC 8489 section 6.2.2, RFC 8656 sections 3.1, 12.5
// and 15). A TurnClient with TurnClientConfig::stream writes whole messages and takes whole ones; a TurnStream carries
// them over one slot of a StreamPoller (the host's TcpPoller, NET-SIM's virtual streams, a test's pipes).
//
//   connect   open() starts the connection, and what the client sends meanwhile waits for it: the client's Ti counts
//             from each request, so the connection's making counts toward it, and a connection the host never makes
//             ends with the client's TimedOut, after which the owner closes it with a reset.
//   reading   what arrives is cut by turn_frame into whole messages, which next() hands on in order, each up to
//             receive_bytes with its padding; a longer one is read past by its known length (counted), never a reason
//             to close, and bytes no message begins with end the connection with a reset (Invalid).
//   writing   send() queues a message whole and padded to four (section 12.5), or not at all, so the socket never
//             sees part of one; what a write left goes first when room comes. A write the socket fails ends the
//             connection at once (Socket): nothing it queued can be carried. Requests have requests x
//             kTurnRequestBytes kept for them past indications and ChannelData: over a stream no request goes twice,
//             so one dropped would end the allocation at Ti. Indications and ChannelData are dropped whole once only
//             that room is left, as a full path drops datagrams. A request that finds no room ends the connection with
//             a reset (Refused) rather than leave the client waiting Ti for an answer that cannot come.
//   interest  readable while the receive buffer has room and the server has not ended; writable while connecting or
//             while a write left bytes, so an ordinary turn changes nothing.
//   end       the server's end once next() has handed on every whole message before it (a message it cut is
//             dropped), a reset or other socket error the same way, Invalid, Refused, or the owner's close(): state()
//             is Closed and the slot free. The owner then tells the client (TurnClient::on_closed), never from inside
//             the client's own call into send().
//   memory    both buffers from the injected allocator at construction; nothing after.
//   threads   the owner's thread.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/stream_socket.hpp>
#include <crd/net/turn.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
class StreamPoller;

struct TurnStreamConfig
{
    u32 receive_bytes = 4096U; // the longest message taken whole, its padding included: 1280 to kStunMaxBytes
    // Requests in flight at once (TurnClientConfig::transactions): requests x kTurnRequestBytes are kept for them.
    u32 requests = 8U;
    // What the connection holds for its socket: at least the requests' room and kTurnStreamDataBytes past it, at most
    // 16 MiB.
    u32 send_bytes = 65536U;
};

// What a send buffer holds past the requests' room at least: a ChannelData of the largest IPv6 datagram's payload, or
// its Send indication.
inline constexpr u32 kTurnStreamDataBytes = 2048U;

enum class TurnStreamState : u8
{
    Idle,       // no connection: open() makes one
    Connecting, // being made; what send() queues waits for it
    Open,
    Closed, // end() says why; open() makes another
};

enum class TurnStreamEnd : u8
{
    None,
    Ended,   // the server ended its side, cleanly
    Socket,  // the connection failed or was reset: error() says how
    Invalid, // the server sent bytes no message begins with
    Refused, // a request found no room
    Closed,  // the owner's close()
};

struct TurnStreamCounters
{
    u64 received = 0U; // whole messages handed on by next()
    u64 oversize = 0U; // messages longer than receive_bytes, read past
    u64 queued = 0U;   // messages send() took
    u64 dropped = 0U;  // indications and ChannelData send() refused for room
    u64 cut = 0U;      // bytes of a message the server's end or an error cut, dropped
};

class TurnStream
{
public:
    // ready() is false for a configuration out of its bounds or buffers the allocator refuses. Slot `slot` of `poller`
    // is the connection's while it stands.
    TurnStream(memory::IAllocator& allocator, const TurnStreamConfig& config, StreamPoller& poller, u32 slot) noexcept;
    // A connection still standing is reset.
    ~TurnStream();
    TurnStream(const TurnStream&) = delete;
    TurnStream& operator=(const TurnStream&) = delete;
    TurnStream(TurnStream&&) = delete;
    TurnStream& operator=(TurnStream&&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_in != nullptr; }

    // Starts a connection to `server` from the host address `from` (StreamPoller::connect: an ICE base, or unspecified)
    // with empty buffers; false, Closed with end() Socket, when it could not start (`error` says why), or when not
    // ready, Idle or Closed (`error` Closed).
    [[nodiscard]] bool open(const Endpoint& server, const IpAddress& from, SocketError& error) noexcept;
    // Queues `message` (a STUN message or ChannelData the client wrote, unpadded) whole, padded to four; false when it
    // was not: not Connecting or Open, dropped for room (an indication or ChannelData), or Refused.
    [[nodiscard]] bool send(cont::ConstSpan<u8> message) noexcept;
    // The poller's report for the slot (kStreamReadable, kStreamWritable): finishes the connection, writes what waits
    // and reads what came, at most receive_bytes of it a call (the poller reports the rest again). Then next().
    void serve(u8 ready) noexcept;
    // The next whole message read, with its padding, in the receive buffer: valid until the next call, and the owner's
    // to change in place till then (a relayed QUIC datagram is decrypted where it lies); false when none is whole. Once
    // the server's end or an error stopped the reading, the last false leaves the stream Closed.
    [[nodiscard]] bool next(cont::Span<u8>& out) noexcept;
    // Ends the connection: a FIN when the socket took all that was queued, else a reset (`reset` asks for one anyway,
    // for a server the client gave up on). Closed, end() Closed; nothing for a stream not Connecting or Open.
    void close(bool reset) noexcept;

    [[nodiscard]] TurnStreamState state() const noexcept { return m_state; }
    [[nodiscard]] TurnStreamEnd end() const noexcept { return m_end; }
    // The socket's error for end() Socket; None otherwise.
    [[nodiscard]] SocketError error() const noexcept { return m_error; }
    [[nodiscard]] const Endpoint& server() const noexcept { return m_server; }
    // Bytes queued and not yet taken by the socket.
    [[nodiscard]] usize held() const noexcept { return m_out_end - m_out_start; }
    // What the slot asks of the poller now.
    [[nodiscard]] u8 interests() const noexcept { return m_interests; }
    [[nodiscard]] const TurnStreamCounters& counters() const noexcept { return m_counters; }

private:
    // Writes what is queued; false when the socket failed, which ends the connection (Socket).
    [[nodiscard]] bool write() noexcept;
    // Reads into the receive buffer until the socket has no more, the buffer is full or a buffer's worth was read; the
    // server's end or the socket's error stops the reading.
    void read() noexcept;
    // Ends the connection with `end` (error `error`), the socket closed by a reset or a FIN.
    void finish(TurnStreamEnd end, SocketError error, bool reset) noexcept;
    // Tells the poller the slot's interests when they changed.
    void want() noexcept;

    memory::IAllocator& m_allocator;
    TurnStreamConfig m_config;
    StreamPoller& m_poller;
    u32 m_slot = 0U;
    TurnStreamState m_state = TurnStreamState::Idle;
    TurnStreamEnd m_end = TurnStreamEnd::None;
    SocketError m_error = SocketError::None;
    Endpoint m_server;
    StreamSocket* m_socket = nullptr;
    u8* m_in = nullptr;
    u32 m_in_start = 0U; // the next message's first byte
    u32 m_in_end = 0U;
    u32 m_skip = 0U;                        // bytes of a message longer than the buffer still to read past
    bool m_stopped = false;                 // the server's end or an error ended the reading
    SocketError m_stop = SocketError::None; // which: None for the end
    u8* m_out = nullptr;
    u32 m_out_start = 0U;
    u32 m_out_end = 0U;
    bool m_blocked = false; // a write left bytes
    u8 m_interests = 0U;
    TurnStreamCounters m_counters;
};

} // namespace crd::net
