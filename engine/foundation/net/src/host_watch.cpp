// crd-net -- watching the host's IP addresses change (NET-REACH; docs/design/network-foundation.md#host-watch). Linux
// and Android listen on route netlink's link and address groups, Windows on the IP helper's change notifications,
// Apple on a routing socket; each notice has the addresses read again (host_addresses) and compared with the last read.

#include "native_socket.hpp"

#include <crd/net/host_watch.hpp>
#include <crd/net/quota.hpp>

#if CRD_OS_WINDOWS
#include <iphlpapi.h>
#elif CRD_OS_LINUX
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#elif CRD_OS_MAC
#include <cstddef>
#include <fcntl.h>
#include <net/route.h>
#endif

namespace crd::net
{

static_assert(kNoWaitHandle == ~u64{0}, "HostAddressWatch's kNoHandle is kNoWaitHandle");

namespace
{

// route(4)'s header and the types that report interfaces, as Apple's <net/route.h> defines them.
constexpr usize kRouteHeader = 4U; // u16 length, u8 version, u8 type
constexpr u8 kRouteVersion = 5U;
constexpr u8 kRouteNewAddress = 0x0CU;
constexpr u8 kRouteDeleteAddress = 0x0DU;
constexpr u8 kRouteInterfaceInfo = 0x0EU;
#if CRD_OS_MAC
static_assert(RTM_VERSION == kRouteVersion && RTM_NEWADDR == kRouteNewAddress && RTM_DELADDR == kRouteDeleteAddress &&
                  RTM_IFINFO == kRouteInterfaceInfo,
              "route(4)'s version and interface types");
static_assert(offsetof(rt_msghdr, rtm_msglen) == 0U && offsetof(rt_msghdr, rtm_version) == 2U &&
                  offsetof(rt_msghdr, rtm_type) == 3U && sizeof(rt_msghdr::rtm_msglen) == 2U,
              "route(4)'s header");
#endif

#if CRD_OS_LINUX || CRD_OS_MAC
// The host's notices read per poll at most; more wait for the next one (and keep the wait handle readable).
constexpr u32 kNoticesPerPoll = 64U;
#endif

[[nodiscard]] bool same_address(const HostAddress& a, const HostAddress& b) noexcept
{
    return a.interface_index == b.interface_index && a.address == b.address;
}

[[nodiscard]] bool same_state(const HostAddress& a, const HostAddress& b) noexcept
{
    return a.prefix_length == b.prefix_length && a.link == b.link && a.temporary == b.temporary &&
           a.stable_privacy == b.stable_privacy && a.deprecated == b.deprecated && a.unusable == b.unusable;
}

void put(cont::Span<HostAddressEvent> out, usize& count, HostAddressChange change, const HostAddress& address) noexcept
{
    if (count < out.size())
    {
        out[count].change = change;
        out[count].address = address;
    }
    ++count;
}

#if CRD_OS_WINDOWS
// The IP helper's callbacks, on a thread of its own: they set the watch's event (their context) and nothing else.
void NETIOAPI_API_ on_address_change(PVOID event, PMIB_UNICASTIPADDRESS_ROW /*row*/,
                                     MIB_NOTIFICATION_TYPE /*type*/) noexcept
{
    (void)::SetEvent(static_cast<HANDLE>(event));
}

void NETIOAPI_API_ on_interface_change(PVOID event, PMIB_IPINTERFACE_ROW /*row*/,
                                       MIB_NOTIFICATION_TYPE /*type*/) noexcept
{
    (void)::SetEvent(static_cast<HANDLE>(event));
}
#endif

} // namespace

usize host_address_changes(cont::ConstSpan<HostAddress> before, cont::ConstSpan<HostAddress> after,
                           cont::Span<HostAddressEvent> out) noexcept
{
    constexpr u8 unmatched = 0xFFU;
    static_assert(kHostWatchAddresses <= 64U && kHostWatchAddresses < unmatched, "one bit and one index each");
    const usize olds = (before.size() < kHostWatchAddresses) ? before.size() : kHostWatchAddresses;
    const usize news = (after.size() < kHostWatchAddresses) ? after.size() : kHostWatchAddresses;
    u8 from[kHostWatchAddresses]; // each new address's match among the old ones
    u64 matched = 0U;
    usize count = 0U;
    for (usize index = 0U; index < news; ++index)
    {
        from[index] = unmatched;
    }
    for (usize old = 0U; old < olds; ++old)
    {
        usize match = news;
        for (usize index = 0U; index < news; ++index)
        {
            if (((matched >> index) & 1U) == 0U && same_address(before[old], after[index]))
            {
                match = index;
                break;
            }
        }
        if (match == news)
        {
            put(out, count, HostAddressChange::Removed, before[old]);
        }
        else
        {
            matched |= u64{1} << match;
            from[match] = static_cast<u8>(old);
        }
    }
    for (usize index = 0U; index < news; ++index)
    {
        if (from[index] == unmatched)
        {
            put(out, count, HostAddressChange::Added, after[index]);
        }
        else if (!same_state(before[from[index]], after[index]))
        {
            put(out, count, HostAddressChange::Changed, after[index]);
        }
    }
    return count;
}

RouteNotice route_notice(cont::ConstSpan<u8> bytes) noexcept
{
    RouteNotice notice = RouteNotice::None;
    for (usize at = 0U; at < bytes.size();)
    {
        if (bytes.size() - at < kRouteHeader)
        {
            return RouteNotice::Malformed;
        }
        u16 length = 0U;
        std::memcpy(&length, bytes.data() + at, sizeof(length));
        const u8 version = bytes[at + 2U];
        const u8 type = bytes[at + 3U];
        if (length < kRouteHeader || length > bytes.size() - at || version != kRouteVersion)
        {
            return RouteNotice::Malformed;
        }
        if (type == kRouteNewAddress || type == kRouteDeleteAddress || type == kRouteInterfaceInfo)
        {
            notice = RouteNotice::Interfaces;
        }
        at += length;
    }
    return notice;
}

HostAddressWatch::HostAddressWatch(const HostWatchConfig& config) noexcept : m_config(config)
{
    if (ready() && config.notices)
    {
        open_notices();
    }
}

HostAddressWatch::~HostAddressWatch()
{
    close_notices();
}

void HostAddressWatch::open_notices() noexcept
{
#if CRD_OS_WINDOWS
    const HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (event == nullptr)
    {
        return;
    }
    m_handle = static_cast<u64>(reinterpret_cast<uintptr_t>(event));
    HANDLE address_notify = nullptr;
    HANDLE interface_notify = nullptr;
    // The address notification's first callback comes at once (InitialNotification): the event is set before the
    // first read, which it then costs nothing, and a host whose callbacks never run is seen by the first wait.
    if (::NotifyUnicastIpAddressChange(AF_UNSPEC, on_address_change, event, TRUE, &address_notify) != NO_ERROR)
    {
        close_notices();
        return;
    }
    m_address_notify = address_notify;
    if (::NotifyIpInterfaceChange(AF_UNSPEC, on_interface_change, event, FALSE, &interface_notify) != NO_ERROR)
    {
        close_notices();
        return;
    }
    m_interface_notify = interface_notify;
#elif CRD_OS_LINUX
    const int handle = ::socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (handle < 0)
    {
        return;
    }
    sockaddr_nl local{};
    local.nl_family = AF_NETLINK;
    // The link group too: an interface that loses its link (IFF_RUNNING) takes its addresses out of host_addresses.
    local.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR;
    if (::bind(handle, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0)
    {
        ::close(handle); // an Android app's bind is refused: degraded
        return;
    }
    m_handle = static_cast<u64>(handle);
#elif CRD_OS_MAC
    const int handle = ::socket(PF_ROUTE, SOCK_RAW, AF_UNSPEC);
    if (handle < 0)
    {
        return;
    }
    const int flags = ::fcntl(handle, F_GETFL, 0);
    if (flags < 0 || ::fcntl(handle, F_SETFL, flags | O_NONBLOCK) != 0 || ::fcntl(handle, F_SETFD, FD_CLOEXEC) != 0)
    {
        ::close(handle);
        return;
    }
    m_handle = static_cast<u64>(handle);
#endif
}

void HostAddressWatch::close_notices() noexcept
{
#if CRD_OS_WINDOWS
    // CancelMibChangeNotify2 returns once no callback runs, so the event outlives every one that may set it.
    if (m_interface_notify != nullptr)
    {
        (void)::CancelMibChangeNotify2(static_cast<HANDLE>(m_interface_notify));
        m_interface_notify = nullptr;
    }
    if (m_address_notify != nullptr)
    {
        (void)::CancelMibChangeNotify2(static_cast<HANDLE>(m_address_notify));
        m_address_notify = nullptr;
    }
    if (m_handle != kNoHandle)
    {
        (void)::CloseHandle(event_of(m_handle));
    }
#else
    if (m_handle != kNoHandle)
    {
        ::close(native(m_handle));
    }
#endif
    m_handle = kNoHandle;
}

bool HostAddressWatch::wait(u64 timeout_ns) const noexcept
{
    if (!watching())
    {
        return false;
    }
#if CRD_OS_WINDOWS
    const HANDLE event = event_of(m_handle);
    return wait_events(&event, 1U, timeout_ns) == 0U;
#else
    return wait_native(native(m_handle), kPollReadable, timeout_ns) != 0;
#endif
}

u64 HostAddressWatch::deadline_ns() const noexcept
{
    return m_noticed.load(std::memory_order_acquire) ? 0U : m_next_read_ns;
}

bool HostAddressWatch::take_notices() noexcept
{
    if (!watching())
    {
        return false;
    }
#if CRD_OS_WINDOWS
    const HANDLE event = event_of(m_handle);
    if (::WaitForSingleObject(event, 0U) != WAIT_OBJECT_0)
    {
        return false;
    }
    // Reset before the read: a change after it sets the event again, so none is lost.
    (void)::ResetEvent(event);
    ++m_counters.notices;
    return true;
#elif CRD_OS_LINUX
    bool any = false;
    u8 buffer[512]; // nothing of a notice is read: a longer datagram is taken whole and cut
    for (u32 taken = 0U; taken < kNoticesPerPoll;)
    {
        sockaddr_nl from{};
        socklen_t length = sizeof(from);
        const ssize_t received = ::recvfrom(native(m_handle), buffer, sizeof(buffer), MSG_DONTWAIT,
                                            reinterpret_cast<sockaddr*>(&from), &length);
        if (received < 0)
        {
            const int code = errno;
            if (code == EINTR)
            {
                continue;
            }
            if (would_block(code))
            {
                break;
            }
            // ENOBUFS: the kernel dropped notices for a full socket. Any other error is read as one too.
            m_counters.overflows += (code == ENOBUFS) ? 1U : 0U;
            ++m_counters.notices;
            any = true;
            if (code != ENOBUFS)
            {
                break;
            }
            ++taken;
            continue;
        }
        ++taken;
        if (length != sizeof(from) || from.nl_family != AF_NETLINK || from.nl_pid != 0U)
        {
            ++m_counters.foreign; // only the kernel's notices count
            continue;
        }
        ++m_counters.notices;
        any = true;
    }
    return any;
#elif CRD_OS_MAC
    bool any = false;
    u8 buffer[2048]; // a longer message arrives cut, which route_notice reads as malformed: read again
    for (u32 taken = 0U; taken < kNoticesPerPoll; ++taken)
    {
        const ssize_t received = ::read(native(m_handle), buffer, sizeof(buffer));
        if (received < 0)
        {
            const int code = errno;
            if (code == EINTR)
            {
                continue;
            }
            if (!would_block(code))
            {
                ++m_counters.notices; // ENOBUFS and the rest: read again
                any = true;
            }
            break;
        }
        if (received == 0)
        {
            break;
        }
        if (route_notice(cont::ConstSpan<u8>(buffer, static_cast<usize>(received))) != RouteNotice::None)
        {
            ++m_counters.notices;
            any = true;
        }
    }
    return any;
#else
    return false;
#endif
}

usize HostAddressWatch::poll(u64 now_ns, cont::Span<HostAddressEvent> out) noexcept
{
    if (!ready())
    {
        return 0U;
    }
    bool due = take_notices();
    if (m_noticed.exchange(false, std::memory_order_acq_rel))
    {
        ++m_counters.notices;
        due = true;
    }
    if (!due && now_ns < m_next_read_ns)
    {
        return 0U;
    }
    ++m_counters.reads;
    const u64 later = (now_ns > kNeverNs - m_config.reread_ns) ? kNeverNs : now_ns + m_config.reread_ns;
    const isize total = host_addresses(cont::Span<HostAddress>(m_read, kHostWatchAddresses));
    if (total < 0)
    {
        ++m_counters.read_failures;
        m_next_read_ns = later;
        return 0U;
    }
    const usize count =
        (static_cast<usize>(total) < kHostWatchAddresses) ? static_cast<usize>(total) : kHostWatchAddresses;
    const usize changes = host_address_changes(addresses(), cont::ConstSpan<HostAddress>(m_read, count), out);
    for (usize index = 0U; index < count; ++index)
    {
        m_addresses[index] = m_read[index];
    }
    m_count = count;
    m_complete = static_cast<usize>(total) <= kHostWatchAddresses;
    m_next_read_ns = watching() ? kNeverNs : later;
    return changes;
}

} // namespace crd::net
