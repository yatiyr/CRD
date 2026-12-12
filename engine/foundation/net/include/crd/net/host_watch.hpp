#pragma once

// crd-net -- watching the host's IP addresses change (NET-REACH; contract:
// docs/design/network-foundation.md#host-watch). What keeps ICE's host candidates, a QUIC client's paths and every
// other user of the host's addresses current when an interface comes, goes, loses its link or its addresses change
// state: the host's own change notices, each a hint that the addresses are read again (host_addresses, the one reader
// of them) and compared with the last read.
//
//   notices   Linux and Android: a route netlink socket in the link and the IPv4 and IPv6 address groups, each
//             datagram the kernel sends (sender port 0) a notice and an overflow (ENOBUFS: notices lost) one too, any
//             other sender's dropped and counted; Windows: the IP helper's unicast address and interface
//             notifications, whose callbacks (a system thread's) only set an event; Apple: a routing socket's address
//             and interface messages (route_notice), its route messages skipped. A notice says only that something
//             may have changed: what did is what the next read differs by, so a burst of notices costs one read.
//   degraded  where the host refuses the notices (an Android app's netlink bind, a host without the interface), the
//             addresses are read again every reread_ns; notice() is the embedder's own hint, from any thread (an
//             Android ConnectivityManager callback), taken at the next poll.
//   changes   host_address_changes: an address is the same one while its address (scope included) and interface are;
//             removed first in the last read's order, then added and changed in the new read's.
//   memory    two reads of kHostWatchAddresses inside the object; nothing allocated.
//   threads   one thread polls; notice() from any.

#include <crd/containers/span.hpp>
#include <crd/core/platform.hpp>
#include <crd/core/types.hpp>
#include <crd/net/host_addresses.hpp>

#include <atomic>

namespace crd::net
{

inline constexpr usize kHostWatchAddresses = 64U;

enum class HostAddressChange : u8
{
    Added,
    Removed,
    Changed, // its prefix, link kind or flags (temporary, stable_privacy, deprecated, unusable)
};

struct HostAddressEvent
{
    HostAddressChange change = HostAddressChange::Added;
    HostAddress address; // Removed: as last read; otherwise as read now
};

// The changes from `before` to `after` (each cut to kHostWatchAddresses): their count, of which the first out.size()
// are written. An address of `before` is matched with the first unmatched one of `after` with its address and
// interface, so a repeated address is matched in order.
[[nodiscard]] usize host_address_changes(cont::ConstSpan<HostAddress> before, cont::ConstSpan<HostAddress> after,
                                         cont::Span<HostAddressEvent> out) noexcept;

enum class RouteNotice : u8
{
    None,       // route messages alone (routes, neighbour entries, multicast memberships)
    Interfaces, // an address added or deleted, or an interface's state changed (RTM_NEWADDR, RTM_DELADDR, RTM_IFINFO)
    Malformed,  // a message whose length leaves the read or its header, or of another version: read again
};

// Walks one read of an Apple routing socket (route(4); the header every message starts with, in host byte order:
// its length, version and type). Bytes in, a verdict out, on every platform, so crafted messages are tested
// everywhere; the host's own are read only on Apple.
[[nodiscard]] RouteNotice route_notice(cont::ConstSpan<u8> bytes) noexcept;

struct HostWatchConfig
{
    u64 reread_ns = 2'000'000'000U; // degraded, or after a failed read: the addresses read again this often
    bool notices = true;            // false: never asks the host for notices (degraded by choice: tests, NET-SIM)
};

struct HostWatchCounters
{
    u64 notices = 0U;       // notices taken (each of the host's datagrams, events or messages; notice() calls)
    u64 overflows = 0U;     // of those, the host's reports that notices were lost
    u64 foreign = 0U;       // datagrams on the netlink socket from another sender than the kernel: dropped
    u64 reads = 0U;         // the addresses read
    u64 read_failures = 0U; // of those, failed: the last read kept, the next one after reread_ns
};

class HostAddressWatch
{
public:
    // Opens the host's notices (unless config.notices is false), before the first read so that no change between
    // them is lost. ready() is false when reread_ns is 0.
    explicit HostAddressWatch(const HostWatchConfig& config = {}) noexcept;
    ~HostAddressWatch();
    HostAddressWatch(const HostAddressWatch&) = delete;
    HostAddressWatch& operator=(const HostAddressWatch&) = delete;
    HostAddressWatch(HostAddressWatch&&) = delete;
    HostAddressWatch& operator=(HostAddressWatch&&) = delete;

    [[nodiscard]] bool ready() const noexcept { return m_config.reread_ns != 0U; }
    // The host's notices arrive; false: degraded, read every reread_ns.
    [[nodiscard]] bool watching() const noexcept { return m_handle != kNoHandle; }
    // What a wait on several sources waits on (DatagramSocket::wait_handle's kinds): the netlink or routing socket's
    // descriptor, or on Windows an event; kNoWaitHandle when degraded.
    [[nodiscard]] u64 wait_handle() const noexcept { return m_handle; }
    // True once a notice waits, false when `timeout_ns` passes first; false at once when degraded (the caller waits
    // until deadline_ns()).
    [[nodiscard]] bool wait(u64 timeout_ns) const noexcept;
    // When poll() next reads without a notice: at once before the first read and after notice(), every reread_ns
    // when degraded or after a failed read, otherwise never (kNeverNs).
    [[nodiscard]] u64 deadline_ns() const noexcept;
    // The embedder's hint that the addresses may have changed; any thread.
    void notice() noexcept { m_noticed.store(true, std::memory_order_release); }

    // Takes every notice waiting and, when there was one or deadline_ns() has come, reads the addresses again: the
    // changes since the last read (the first poll's read adds every address), of which the first out.size() are
    // written. A failed read changes nothing and is tried again after reread_ns.
    [[nodiscard]] usize poll(u64 now_ns, cont::Span<HostAddressEvent> out) noexcept;

    // The last read's addresses, host_addresses' order; complete() is false when the host had more than these.
    [[nodiscard]] cont::ConstSpan<HostAddress> addresses() const noexcept
    {
        return cont::ConstSpan<HostAddress>(m_addresses, m_count);
    }
    [[nodiscard]] bool complete() const noexcept { return m_complete; }
    [[nodiscard]] const HostWatchCounters& counters() const noexcept { return m_counters; }

private:
    static constexpr u64 kNoHandle = ~u64{0}; // kNoWaitHandle

    // Takes the host's waiting notices: true when there was one.
    [[nodiscard]] bool take_notices() noexcept;
    void open_notices() noexcept;
    void close_notices() noexcept;

    HostWatchConfig m_config;
    u64 m_handle = kNoHandle; // the netlink or routing socket, or the Windows event
#if CRD_OS_WINDOWS
    void* m_address_notify = nullptr;   // NotifyUnicastIpAddressChange's handle
    void* m_interface_notify = nullptr; // NotifyIpInterfaceChange's
#endif
    std::atomic<bool> m_noticed{false};
    u64 m_next_read_ns = 0U; // 0: at once
    HostAddress m_addresses[kHostWatchAddresses];
    HostAddress m_read[kHostWatchAddresses]; // the read in progress
    usize m_count = 0U;
    bool m_complete = true;
    HostWatchCounters m_counters;
};

} // namespace crd::net
