#pragma once

// crd-net -- many datagram and stream sockets on one thread, one wait (NET-REACH; contract:
// docs/design/network-foundation.md#turn-host): a relay server's relayed addresses, one socket each (RFC 8656 section
// 7.2), far more than a SocketSet holds (kMaxSetSockets), beside its stream listeners and their connections (TCP,
// section 3.1). DatagramPoller is the datagram set's seam: it opens and closes the sockets of numbered slots and says
// which are readable. SocketPoller adds stream listeners and stream slots to it, and one wait that reports all three.
// HostPoller is the host's UDP and TCP; NET-SIM's virtual sockets and a test's own stand in its place.
//
//   level     readiness is level-triggered: a socket with datagrams, bytes, reports or connections left is reported
//             again by the next wait, so a host takes a bounded share per turn and forgets the rest.
//   interest  a datagram slot is reported readable; a stream slot or a listener for its interests only, the peer's end
//             as readable while it asks to read and an error as every interest it holds (StreamPoller's rule): a host
//             asks for kStreamWritable only while a write is blocked, and pauses a listener (none) while it has no
//             slot to accept into.
//   cost      what is ready, not what is open: the stream host's ready set (epoll on Linux, kqueue on macOS, a
//             completion port on Windows with socket notifications or AFD's poll, the poll set where the host refuses
//             both; CRD_NET_STREAM_QUEUE chooses as for streams), one set for every kind of socket.
//   sockets   each datagram slot's socket is a UdpSocket read through recvmmsg on Linux and WSARecvMsg on Windows,
//             never a ring or Registered I/O: a relay carries one allocation's datagrams, and buffers posted ahead for
//             each would hold memory for every relay. It is read through receive(), so a wait knows what was taken,
//             and waited on through the poller alone. Its sends go to the socket itself; a datagram the host cannot
//             take now is the caller's to drop (a full socket buffer loses it as the path would). Stream slots hold
//             TcpSockets, listeners TcpListeners, each read and written through its own calls.
//   memory    the slots and the ready set come from the injected allocator at construction; nothing is allocated
//             after but what the host's sockets hold.
//   threads   one thread at a time.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/stream_poller.hpp>
#include <crd/net/udp.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
class ReadySet;

// The most datagram slots a HostPoller holds.
inline constexpr u32 kDatagramMaxSlots = u32{1} << 20U;
// The most stream listeners a HostPoller holds.
inline constexpr u32 kHostMaxListeners = 64U;

class DatagramPoller
{
public:
    virtual ~DatagramPoller() = default;

    // Opens a socket in the free `slot` as `options` asks; null, the slot free, with `error` naming why.
    [[nodiscard]] virtual DatagramSocket* open(u32 slot, const UdpOptions& options, SocketError& error) noexcept = 0;
    // The open socket of `slot`; null for a free one.
    [[nodiscard]] virtual DatagramSocket* socket(u32 slot) noexcept = 0;
    // Reads what `slot`'s open socket holds into `slots`, as DatagramSocket::receive does.
    [[nodiscard]] virtual BatchResult receive(u32 slot, cont::Span<ReceivedDatagram> slots) noexcept = 0;
    // Closes the socket of `slot`, which is free again.
    virtual void close(u32 slot) noexcept = 0;
    // Waits until a socket is readable or `timeout_ns` passes and fills `out` with their slots, each once; the count,
    // 0 when the time passed or a signal interrupted the wait.
    [[nodiscard]] virtual usize wait(cont::Span<u32> out, u64 timeout_ns) noexcept = 0;

protected:
    DatagramPoller() = default;
    DatagramPoller(const DatagramPoller&) = default;
    DatagramPoller(DatagramPoller&&) noexcept = default;
    DatagramPoller& operator=(const DatagramPoller&) = default;
    DatagramPoller& operator=(DatagramPoller&&) noexcept = default;
};

enum class SocketKind : u8
{
    Datagram, // a datagram slot
    Stream,   // a stream slot
    Listener, // a stream listener
};

struct SocketReady
{
    u32 index = 0U; // the slot or listener of `kind`
    u8 ready = 0U;  // kStreamReadable and kStreamWritable (a datagram slot: readable)
    SocketKind kind = SocketKind::Datagram;
};

class SocketPoller : public DatagramPoller
{
public:
    using DatagramPoller::wait;

    // Listens in the free listener `index` as `options` asks, reported when a connection waits; false, the listener
    // free, with `error` naming why. `bound` is its address (its port when 0 was asked for).
    [[nodiscard]] virtual bool listen(u32 index, const TcpListenOptions& options, Endpoint& bound,
                                      SocketError& error) noexcept = 0;
    // Closes listener `index`, which is free again.
    virtual void unlisten(u32 index) noexcept = 0;
    // Moves listener `listener`'s next waiting connection into the free stream `slot`, reported when readable. Null
    // when none was accepted, with `error` Busy for none waiting or the host's reason.
    [[nodiscard]] virtual StreamSocket* accept(u32 listener, u32 slot, SocketError& error) noexcept = 0;
    // What the next wait reports for stream slot or listener `index` (`kind` Stream or Listener).
    virtual void interest(SocketKind kind, u32 index, u8 interests) noexcept = 0;
    // Ends the connection of stream `slot` and frees the slot: a FIN after what was written, or with `reset` no FIN
    // and no TIME_WAIT, for a peer the host gives up on.
    virtual void close_stream(u32 slot, bool reset) noexcept = 0;
    // Waits until a socket of any kind is ready or `timeout_ns` passes and fills `out`, one report a socket; the
    // count, 0 when the time passed or a signal interrupted the wait.
    [[nodiscard]] virtual usize wait(cont::Span<SocketReady> out, u64 timeout_ns) noexcept = 0;

protected:
    SocketPoller() = default;
    SocketPoller(const SocketPoller&) = default;
    SocketPoller(SocketPoller&&) noexcept = default;
    SocketPoller& operator=(const SocketPoller&) = default;
    SocketPoller& operator=(SocketPoller&&) noexcept = default;
};

// The host's UDP and TCP.
class HostPoller final : public SocketPoller
{
public:
    // `slots` datagram sockets (1 to kDatagramMaxSlots), `streams` stream connections (0 to kStreamMaxSlots) and
    // `listeners` stream listeners (0 to kHostMaxListeners) at once.
    HostPoller(memory::IAllocator& allocator, u32 slots, u32 streams = 0U, u32 listeners = 0U) noexcept;
    ~HostPoller() override;
    HostPoller(const HostPoller&) = delete;
    HostPoller& operator=(const HostPoller&) = delete;
    HostPoller(HostPoller&&) = delete;
    HostPoller& operator=(HostPoller&&) = delete;

    // False when the counts are out of range or the host or the allocator refused.
    [[nodiscard]] bool ready() const noexcept { return m_set != nullptr; }
    // Whether the host keeps the ready set, so a wait costs what is ready (TcpPoller::queued).
    [[nodiscard]] bool queued() const noexcept;

    // `options`' ring_buffers and registered_io are not taken (above).
    [[nodiscard]] UdpSocket* open(u32 slot, const UdpOptions& options, SocketError& error) noexcept override;
    [[nodiscard]] UdpSocket* socket(u32 slot) noexcept override;
    [[nodiscard]] BatchResult receive(u32 slot, cont::Span<ReceivedDatagram> slots) noexcept override;
    void close(u32 slot) noexcept override;
    // The datagram slots that are readable alone: a poller holding stream sockets is waited on through the other
    // wait, since their readiness ends this one without a report.
    [[nodiscard]] usize wait(cont::Span<u32> out, u64 timeout_ns) noexcept override;

    [[nodiscard]] bool listen(u32 index, const TcpListenOptions& options, Endpoint& bound,
                              SocketError& error) noexcept override;
    void unlisten(u32 index) noexcept override;
    [[nodiscard]] StreamSocket* accept(u32 listener, u32 slot, SocketError& error) noexcept override;
    void interest(SocketKind kind, u32 index, u8 interests) noexcept override;
    void close_stream(u32 slot, bool reset) noexcept override;
    [[nodiscard]] usize wait(cont::Span<SocketReady> out, u64 timeout_ns) noexcept override;

private:
    // A token's note in the ready set's poll set (ready_set.hpp), which the owner's calls clear: a datagram slot's
    // here, a stream socket's and a listener's in the socket.
    [[nodiscard]] static u8& note_of(void* owner, u32 token) noexcept;
    // The ready set's token of a socket: the datagram slots, then the stream slots, then the listeners.
    [[nodiscard]] u32 token_of(SocketKind kind, u32 index) const noexcept;
    void release() noexcept;

    memory::IAllocator& m_allocator;
    u32 m_slots = 0U;
    u32 m_stream_slots = 0U;
    u32 m_listener_slots = 0U;
    UdpSocket* m_sockets = nullptr;
    u8* m_notes = nullptr; // per datagram slot
    TcpSocket* m_streams = nullptr;
    TcpListener* m_listeners = nullptr;
    ReadySet* m_set = nullptr;
};

} // namespace crd::net
