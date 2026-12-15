#pragma once

// crd-net -- what the host's socket calls need on every platform, shared by datagram (udp.cpp) and stream
// (stream_socket.cpp) sockets (4.2a; docs/design/network-foundation.md#sockets). Private to crd-net's sources.

#include <crd/core/platform.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/udp.hpp>
#include <crd/time/clocks.hpp>

#include <climits>
#include <cstring>

#if CRD_OS_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <ctime>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#if CRD_OS_MAC
#include <cstdint>
#include <sys/event.h>
#endif
#endif

namespace crd::net
{

#if CRD_OS_WINDOWS
using NativeSocket = SOCKET;
using NativeLength = int;
inline const NativeSocket kInvalidSocket = INVALID_SOCKET;
#else
using NativeSocket = int;
using NativeLength = socklen_t;
constexpr NativeSocket kInvalidSocket = -1;
#endif

[[nodiscard]] inline NativeSocket native(u64 handle) noexcept
{
    return static_cast<NativeSocket>(handle);
}

[[nodiscard]] inline int last_error() noexcept
{
#if CRD_OS_WINDOWS
    return WSAGetLastError();
#else
    return errno;
#endif
}

[[nodiscard]] inline bool interrupted(int code) noexcept
{
#if CRD_OS_WINDOWS
    return code == WSAEINTR;
#else
    return code == EINTR;
#endif
}

[[nodiscard]] inline bool would_block(int code) noexcept
{
#if CRD_OS_WINDOWS
    return code == WSAEWOULDBLOCK;
#else
    return code == EAGAIN || code == EWOULDBLOCK;
#endif
}

// `sending`: a full device queue (ENOBUFS) is the same back-pressure as a full socket buffer.
[[nodiscard]] inline SocketError map_error(int code, bool sending) noexcept
{
    if (would_block(code))
    {
        return SocketError::Busy;
    }
#if CRD_OS_WINDOWS
    switch (code)
    {
    case WSAEAFNOSUPPORT:
    case WSAEPFNOSUPPORT:
    case WSAEPROTONOSUPPORT:
        return SocketError::FamilyUnsupported;
    case WSAEADDRINUSE:
        return SocketError::AddressInUse;
    case WSAEADDRNOTAVAIL:
        return SocketError::AddressUnavailable;
    case WSAEACCES:
        return SocketError::Permission;
    case WSAENOBUFS:
        return sending ? SocketError::Busy : SocketError::Resources;
    case WSAEMFILE:
        return SocketError::Resources;
    case WSAEMSGSIZE:
        return SocketError::MessageTooLarge;
    case WSAENETUNREACH:
    case WSAEHOSTUNREACH:
    case WSAENETDOWN:
        return SocketError::Unreachable;
    case WSAENOTSOCK:
        return SocketError::Closed;
    case WSAECONNREFUSED:
        return SocketError::Refused;
    case WSAECONNRESET:
    case WSAECONNABORTED:
    case WSAESHUTDOWN:
    case WSAENOTCONN:
    case WSAENETRESET:
        return SocketError::Reset;
    case WSAETIMEDOUT:
        return SocketError::TimedOut;
    default:
        return SocketError::Failed;
    }
#else
    switch (code)
    {
    case EAFNOSUPPORT:
    case EPROTONOSUPPORT:
        return SocketError::FamilyUnsupported;
    case EADDRINUSE:
        return SocketError::AddressInUse;
    case EADDRNOTAVAIL:
        return SocketError::AddressUnavailable;
    case EACCES:
    case EPERM:
        return SocketError::Permission;
    case ENOBUFS:
        return sending ? SocketError::Busy : SocketError::Resources;
    case EMFILE:
    case ENFILE:
    case ENOMEM:
        return SocketError::Resources;
    case EMSGSIZE:
        return SocketError::MessageTooLarge;
    case ENETUNREACH:
    case EHOSTUNREACH:
    case ENETDOWN:
    case EHOSTDOWN:
        return SocketError::Unreachable;
    case EBADF:
    case ENOTSOCK:
        return SocketError::Closed;
    case ECONNREFUSED:
        return SocketError::Refused;
    case ECONNRESET:
    case ECONNABORTED:
    case EPIPE:
    case ENOTCONN:
    case ENETRESET:
        return SocketError::Reset;
    case ETIMEDOUT:
        return SocketError::TimedOut;
    default:
        return SocketError::Failed;
    }
#endif
}

struct NativeAddress
{
    sockaddr_storage storage{};
    NativeLength length = 0;
};

// The host's form of `peer` for a socket of the given family: a dual-stack socket reaches an IPv4 peer as its mapped
// address, and every other crossing of families is refused before the host sees it.
[[nodiscard]] inline SocketError to_native(const Endpoint& peer, bool v6_socket, bool dual_stack,
                                           NativeAddress& out) noexcept
{
    IpAddress address = peer.address.unmapped();
    out = NativeAddress{};
    if (!v6_socket)
    {
        if (address.family != AddressFamily::V4)
        {
            return SocketError::FamilyMismatch;
        }
        sockaddr_in in{};
        in.sin_family = AF_INET;
        in.sin_port = htons(peer.port);
        std::memcpy(&in.sin_addr, address.bytes, 4U);
        std::memcpy(&out.storage, &in, sizeof(in));
        out.length = static_cast<NativeLength>(sizeof(in));
        return SocketError::None;
    }
    if (address.family == AddressFamily::V4)
    {
        if (!dual_stack)
        {
            return SocketError::FamilyMismatch;
        }
        address = address.mapped();
    }
    sockaddr_in6 in6{};
    in6.sin6_family = AF_INET6;
    in6.sin6_port = htons(peer.port);
    std::memcpy(&in6.sin6_addr, address.bytes, 16U);
    in6.sin6_scope_id = address.scope;
    std::memcpy(&out.storage, &in6, sizeof(in6));
    out.length = static_cast<NativeLength>(sizeof(in6));
    return SocketError::None;
}

// A peer as an endpoint, a mapped address as the IPv4 address it carries.
[[nodiscard]] inline Endpoint from_native(const sockaddr_storage& storage) noexcept
{
    Endpoint endpoint;
    if (storage.ss_family == AF_INET)
    {
        sockaddr_in in{};
        std::memcpy(&in, &storage, sizeof(in));
        std::memcpy(endpoint.address.bytes, &in.sin_addr, 4U);
        endpoint.port = ntohs(in.sin_port);
    }
    else if (storage.ss_family == AF_INET6)
    {
        sockaddr_in6 in6{};
        std::memcpy(&in6, &storage, sizeof(in6));
        u8 bytes[16];
        std::memcpy(bytes, &in6.sin6_addr, 16U);
        endpoint.address = IpAddress::v6(bytes, static_cast<u32>(in6.sin6_scope_id)).unmapped();
        endpoint.port = ntohs(in6.sin6_port);
    }
    return endpoint;
}

[[nodiscard]] inline bool set_option(NativeSocket handle, int level, int name, int value) noexcept
{
    return ::setsockopt(handle, level, name, reinterpret_cast<const char*>(&value), sizeof(value)) == 0;
}

// An int option's value as the host reports it, or 0 where it reports none.
[[nodiscard]] inline u32 option_value(NativeSocket handle, int level, int name) noexcept
{
    int value = 0;
#if CRD_OS_WINDOWS
    int size = sizeof(value);
#else
    socklen_t size = sizeof(value);
#endif
    const bool read = ::getsockopt(handle, level, name, reinterpret_cast<char*>(&value), &size) == 0;
    return (read && value > 0) ? static_cast<u32>(value) : 0U;
}

// Asks for a socket buffer (SO_RCVBUF, SO_SNDBUF) of `bytes`, at most INT_MAX; 0 keeps the host's default. Linux and
// Windows take any request and cap it at their limit (Linux's net.core.rmem_max and wmem_max, which a host's operator
// sets), where BSD and macOS refuse one past kern.ipc.maxsockbuf: a refused request is halved until one is taken, so
// asking for the most a host grants opens everywhere. False where the host refuses every size, its error left.
[[nodiscard]] inline bool size_buffer(NativeSocket handle, int option, u32 bytes) noexcept
{
    for (u32 asked = bytes < static_cast<u32>(INT_MAX) ? bytes : static_cast<u32>(INT_MAX); asked != 0U; asked /= 2U)
    {
        if (set_option(handle, SOL_SOCKET, option, static_cast<int>(asked)))
        {
            return true;
        }
    }
    return bytes == 0U;
}

// The poll events a socket waits for: data (or a connection to accept) and room to write.
#if CRD_OS_WINDOWS
inline constexpr short kPollReadable = POLLRDNORM;
inline constexpr short kPollWritable = POLLWRNORM;
#else
inline constexpr short kPollReadable = POLLIN;
inline constexpr short kPollWritable = POLLOUT;
#endif

// What one host wait waits on at most: a SocketSet's sockets and the other sources SocketSet::wait_readable's `also`
// names.
inline constexpr u32 kMaxWaitSources = kMaxSetSockets + kMaxWaitAlso;

// `timeout_ns` rounded up to the milliseconds a host wait takes.
[[nodiscard]] inline int wait_milliseconds(u64 timeout_ns) noexcept
{
    const u64 whole_ms = timeout_ns / 1'000'000U + ((timeout_ns % 1'000'000U) != 0U ? 1U : 0U);
    return static_cast<int>(whole_ms < static_cast<u64>(INT_MAX) ? whole_ms : INT_MAX);
}

#if !CRD_OS_WINDOWS
// `timeout_ns` as the timespec ppoll() and kevent() take, to the nanosecond.
[[nodiscard]] inline timespec wait_timespec(u64 timeout_ns) noexcept
{
    timespec wait{};
    wait.tv_sec = static_cast<time_t>(timeout_ns / 1'000'000'000U);
    wait.tv_nsec = static_cast<long>(timeout_ns % 1'000'000'000U);
    return wait;
}
#endif

#if CRD_OS_WINDOWS
using NativePoll = WSAPOLLFD;
#else
using NativePoll = pollfd;
#endif

#if CRD_OS_MAC
// The filters a timed wait registers in one kevent() call.
constexpr usize kKqueueChanges = 16U;

[[nodiscard]] inline struct kevent kqueue_change(uintptr_t ident, i16 filter, u16 flags, u32 fflags,
                                                 intptr_t data) noexcept
{
    struct kevent change{};
    change.ident = ident;
    change.filter = filter;
    change.flags = flags;
    change.fflags = fflags;
    change.data = data;
    return change;
}

// Sleeps until one of the `count` entries may have its `events` or `timeout_ns` passes. macOS has no ppoll(), its
// poll() counts whole milliseconds, and the timeouts of poll(), select() and kevent() are timers the host coalesces:
// the sleep is on a kqueue of the wait's own holding the entries' filters, beside a timer of `timeout_ns` that the host
// does not coalesce (NOTE_CRITICAL, to the nanosecond). The caller then reads the entries with poll() without waiting,
// so their `revents` stay poll()'s; a filter the kqueue refuses (a closed descriptor) ends the sleep at once for poll()
// to report. An entry with no `events` registers no filter, as macOS's poll() registers none for it either (it reports
// such an entry's hang-up or error never, unlike Linux's). False where the kqueue or its timer could not be made: the
// caller then waits in poll().
[[nodiscard]] inline bool sleep_native(const NativePoll* entries, usize count, u64 timeout_ns) noexcept
{
    const int queue = ::kqueue();
    if (queue < 0)
    {
        return false;
    }
    struct kevent changes[kKqueueChanges] = {};
    struct kevent receipts[kKqueueChanges] = {};
    constexpr auto kAdd = static_cast<u16>(EV_ADD | EV_RECEIPT); // a receipt each: no pending event is taken
    bool refused = false;
    for (usize index = 0U; index < count && !refused;)
    {
        int filled = 0;
        for (; index < count && filled + 2 <= static_cast<int>(kKqueueChanges); ++index)
        {
            const NativePoll& entry = entries[index];
            if (entry.fd < 0)
            {
                continue; // poll() skips it too
            }
            const auto ident = static_cast<uintptr_t>(entry.fd);
            if ((entry.events & POLLIN) != 0)
            {
                changes[filled++] = kqueue_change(ident, static_cast<i16>(EVFILT_READ), kAdd, 0U, 0);
            }
            if ((entry.events & POLLOUT) != 0)
            {
                changes[filled++] = kqueue_change(ident, static_cast<i16>(EVFILT_WRITE), kAdd, 0U, 0);
            }
        }
        if (filled == 0)
        {
            continue;
        }
        const int taken = ::kevent(queue, changes, filled, receipts, filled, nullptr);
        refused = taken < 0;
        for (int at = 0; at < taken; ++at)
        {
            refused = refused || receipts[at].data != 0;
        }
    }
    bool slept = true;
    if (!refused)
    {
        constexpr auto kMostData = static_cast<u64>(INTPTR_MAX);
        const struct kevent timer =
            kqueue_change(0U, static_cast<i16>(EVFILT_TIMER), static_cast<u16>(EV_ADD | EV_ONESHOT),
                          static_cast<u32>(NOTE_NSECONDS | NOTE_CRITICAL),
                          static_cast<intptr_t>((timeout_ns < kMostData) ? timeout_ns : kMostData));
        struct kevent fired{};
        const int woken = ::kevent(queue, &timer, 1, &fired, 1, nullptr);
        const bool timer_refused = woken == 1 && fired.filter == EVFILT_TIMER && (fired.flags & EV_ERROR) != 0;
        slept = !timer_refused && (woken >= 0 || interrupted(last_error()));
    }
    ::close(queue);
    return slept;
}
#endif

// Waits until one of the `count` entries has its `events` (or an error the next call reports) or `timeout_ns` passes;
// how many are ready, their `revents` set, 0 when the time passed. A failed wait reports every entry ready with its
// events, so the next calls report what went wrong. A signal that interrupts the wait, or a host timer that fires
// early (Windows ends a timed wait up to one timer tick before its time), waits again for what is left. Linux waits
// to the nanosecond (ppoll, within the thread's timer slack, 50 us by default); macOS looks, then sleeps on kqueue's
// uncoalesced timer (sleep_native) and looks again; WSAPoll waits whole milliseconds, rounded up.
[[nodiscard]] inline usize wait_native(NativePoll* entries, usize count, u64 timeout_ns) noexcept
{
    const i64 start = time::TickClock::now_ns();
    for (u64 left = timeout_ns;;)
    {
#if CRD_OS_WINDOWS
        const int ready = ::WSAPoll(entries, static_cast<ULONG>(count), wait_milliseconds(left));
#elif CRD_OS_LINUX
        const timespec wait = wait_timespec(left);
        const int ready = ::ppoll(entries, static_cast<nfds_t>(count), &wait, nullptr);
#else
        int ready = ::poll(entries, static_cast<nfds_t>(count), 0);
        if (ready == 0 && left != 0U)
        {
            ready = ::poll(entries, static_cast<nfds_t>(count),
                           sleep_native(entries, count, left) ? 0 : wait_milliseconds(left));
        }
#endif
        if (ready > 0)
        {
            return static_cast<usize>(ready);
        }
        if (ready < 0 && !interrupted(last_error()))
        {
            for (usize index = 0U; index < count; ++index)
            {
                entries[index].revents = entries[index].events;
            }
            return count;
        }
        const u64 spent = static_cast<u64>(time::TickClock::now_ns() - start);
        if (spent >= timeout_ns)
        {
            return 0U;
        }
        left = timeout_ns - spent;
    }
}

#if CRD_OS_WINDOWS
// A wait handle that is an event object (DatagramSocket::wait_handle on Windows).
[[nodiscard]] inline HANDLE event_of(u64 handle) noexcept
{
    // The integer a HANDLE was carried as: the round trip back is defined.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle));
}

// CreateWaitableTimerExW's CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (Windows 10 version 1803 and later), which SDKs
// before 10.0.17134 do not name.
constexpr DWORD kHighResolutionTimer = 0x00000002U;

// The calling thread's high-resolution waitable timer, which ends a wait at its time rather than on the timer tick
// after it (15.6 ms unless a process raised the host's timer resolution); null where the host has none, and a wait
// then ends on a tick.
[[nodiscard]] inline HANDLE wait_timer() noexcept
{
    struct Timer
    {
        Timer() noexcept
            : handle(::CreateWaitableTimerExW(nullptr, nullptr, kHighResolutionTimer, TIMER_MODIFY_STATE | SYNCHRONIZE))
        {
        }
        ~Timer()
        {
            if (handle != nullptr)
            {
                ::CloseHandle(handle);
            }
        }
        HANDLE handle;
    };
    thread_local const Timer timer;
    return timer.handle;
}

// Waits until one of the `count` events (kMaxWaitSources at most) is set or `timeout_ns` passes: the index of the one
// that ended it (an auto-reset event's wait took it), `count` when the time passed. The thread's high-resolution timer
// joins the wait, so it ends within the timer's precision of its time; a failed wait reports the first set, so the next
// calls report what went wrong; a wait that ends early waits again for what is left, as wait_native() does.
[[nodiscard]] inline usize wait_events(const HANDLE* events, usize count, u64 timeout_ns) noexcept
{
    static_assert(kMaxWaitSources < MAXIMUM_WAIT_OBJECTS, "the timer joins a full wait");
    HANDLE handles[kMaxWaitSources + 1U] = {};
    std::memcpy(handles, events, count * sizeof(HANDLE));
    const HANDLE timer = wait_timer();
    const i64 start = time::TickClock::now_ns();
    for (u64 left = timeout_ns;;)
    {
        LARGE_INTEGER due{}; // relative, in 100 ns units
        due.QuadPart = -static_cast<LONGLONG>(left / 100U + (((left % 100U) != 0U) ? 1U : 0U));
        const bool timed =
            left != 0U && timer != nullptr && ::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
        handles[count] = timer;
        const usize waited = count + (timed ? 1U : 0U);
        DWORD ready = WAIT_TIMEOUT;
        if (waited == 0U)
        {
            ::Sleep(static_cast<DWORD>(wait_milliseconds(left))); // nothing to wait on: the time alone
        }
        else
        {
            ready = ::WaitForMultipleObjects(static_cast<DWORD>(waited), handles, FALSE,
                                             static_cast<DWORD>(wait_milliseconds(left)));
        }
        if (ready < static_cast<DWORD>(WAIT_OBJECT_0 + count))
        {
            return static_cast<usize>(ready - WAIT_OBJECT_0);
        }
        if (ready != WAIT_TIMEOUT && ready != static_cast<DWORD>(WAIT_OBJECT_0 + count))
        {
            return 0U; // failed: the first, whose calls report it
        }
        const u64 spent = static_cast<u64>(time::TickClock::now_ns() - start);
        if (spent >= timeout_ns)
        {
            return count;
        }
        left = timeout_ns - spent;
    }
}
#endif

// One socket's wait: the events that arrived, 0 when the time passed.
[[nodiscard]] inline short wait_native(NativeSocket handle, short events, u64 timeout_ns) noexcept
{
    NativePoll wanted{};
    wanted.fd = handle;
    wanted.events = events;
    return (wait_native(&wanted, 1U, timeout_ns) != 0U) ? wanted.revents : short{0};
}

} // namespace crd::net
