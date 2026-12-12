#pragma once

// crd-net -- many datagram sockets on one thread (NET-REACH; contract: docs/design/network-foundation.md#turn-host):
// a relay server's relayed addresses, one socket each (RFC 8656 section 7.2), far more than a SocketSet holds
// (kMaxSetSockets). DatagramPoller is the set's seam: it opens and closes the sockets of numbered slots and says which
// are readable. UdpPoller is the host's UDP; NET-SIM's virtual sockets and a test's own stand in its place.
//
//   level     readiness is level-triggered: a socket with datagrams or reports left is reported again by the next
//             wait(), so a host takes a bounded share per turn and forgets the rest.
//   cost      what is ready, not what is open: the stream host's ready set (epoll on Linux, kqueue on macOS, a
//             completion port on Windows with socket notifications or AFD's poll, the poll set where the host refuses
//             both; CRD_NET_STREAM_QUEUE chooses as for streams).
//   sockets   each slot's socket is a UdpSocket read through recvmmsg on Linux and WSARecvMsg on Windows, never a ring
//             or Registered I/O: a relay carries one allocation's datagrams, and buffers posted ahead for each would
//             hold memory for every relay. It is read through receive(), so a wait knows what was taken, and waited
//             on through wait() alone. Its sends go to the socket itself; a datagram the host cannot take now is the
//             caller's to drop (a full socket buffer loses it as the path would).
//   memory    the slots and the ready set come from the injected allocator at construction; nothing is allocated
//             after but what the host's sockets hold.
//   threads   one thread at a time.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/udp.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
class ReadySet;

// The most slots a UdpPoller holds.
inline constexpr u32 kDatagramMaxSlots = u32{1} << 20U;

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

// The host's UDP.
class UdpPoller final : public DatagramPoller
{
public:
    // `slots` sockets at once, 1 to kDatagramMaxSlots.
    UdpPoller(memory::IAllocator& allocator, u32 slots) noexcept;
    ~UdpPoller() override;
    UdpPoller(const UdpPoller&) = delete;
    UdpPoller& operator=(const UdpPoller&) = delete;
    UdpPoller(UdpPoller&&) = delete;
    UdpPoller& operator=(UdpPoller&&) = delete;

    // False when the slots are out of range or the host or the allocator refused.
    [[nodiscard]] bool ready() const noexcept { return m_set != nullptr; }
    // Whether the host keeps the ready set, so a wait costs what is ready (TcpPoller::queued).
    [[nodiscard]] bool queued() const noexcept;

    // `options`' ring_buffers and registered_io are not taken (above).
    [[nodiscard]] UdpSocket* open(u32 slot, const UdpOptions& options, SocketError& error) noexcept override;
    [[nodiscard]] UdpSocket* socket(u32 slot) noexcept override;
    [[nodiscard]] BatchResult receive(u32 slot, cont::Span<ReceivedDatagram> slots) noexcept override;
    void close(u32 slot) noexcept override;
    [[nodiscard]] usize wait(cont::Span<u32> out, u64 timeout_ns) noexcept override;

private:
    // A slot's note in the ready set's poll set (ready_set.hpp), which a receive clears.
    [[nodiscard]] static u8& note_of(void* owner, u32 token) noexcept;
    void release() noexcept;

    memory::IAllocator& m_allocator;
    u32 m_slots = 0U;
    UdpSocket* m_sockets = nullptr;
    u8* m_notes = nullptr; // per slot
    ReadySet* m_set = nullptr;
};

} // namespace crd::net
