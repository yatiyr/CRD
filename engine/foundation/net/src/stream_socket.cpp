// crd-net -- byte-stream sockets (4.2a; docs/design/network-foundation.md#stream-sockets).

#include "afd_poll.hpp"
#include "native_socket.hpp"

#include <crd/net/stream_socket.hpp>

#include <climits>

#if !CRD_OS_WINDOWS
#include <fcntl.h>
#include <netinet/tcp.h>
#endif

namespace crd::net
{
namespace
{

#if CRD_OS_LINUX
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0; // SO_NOSIGPIPE on Apple's hosts; Windows raises no signal
#endif

#if CRD_OS_WINDOWS
constexpr int kShutdownSend = SD_SEND;
#else
constexpr int kShutdownSend = SHUT_WR;
#endif

[[nodiscard]] NativeSocket open_stream(int family) noexcept
{
#if CRD_OS_WINDOWS
    return ::WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0U,
                        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
#elif CRD_OS_LINUX
    return ::socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
#else
    return ::socket(family, SOCK_STREAM, IPPROTO_TCP);
#endif
}

void close_native(u64 handle) noexcept
{
#if CRD_OS_WINDOWS
    ::closesocket(native(handle));
    ::WSACleanup();
#else
    ::close(native(handle));
#endif
}

// Each open socket holds one reference of Winsock, which close_native gives back.
[[nodiscard]] bool start_host() noexcept
{
#if CRD_OS_WINDOWS
    WSADATA data{};
    return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
#else
    return true;
#endif
}

void stop_host() noexcept
{
#if CRD_OS_WINDOWS
    ::WSACleanup();
#endif
}

#if CRD_OS_WINDOWS
// The thread's own \Device\Afd handle and the manual-reset event its polls set (cleared as each poll starts); null
// where the host refused either or CRD_NET_STREAM_QUEUE chose the poll set, and a wait then sleeps in WSAPoll().
struct AfdWaiter
{
    AfdWaiter() noexcept
        : afd((stream_queue() != StreamQueue::PollSet) ? open_afd_device() : nullptr),
          event(::CreateEventW(nullptr, TRUE, FALSE, nullptr))
    {
    }
    ~AfdWaiter()
    {
        if (afd != nullptr)
        {
            ::CloseHandle(afd);
        }
        if (event != nullptr)
        {
            ::CloseHandle(event);
        }
    }
    AfdWaiter(const AfdWaiter&) = delete;
    AfdWaiter& operator=(const AfdWaiter&) = delete;
    HANDLE afd;
    HANDLE event;
};
#endif

#if CRD_OS_WINDOWS
// One socket's wait for room alone in select(), which reports room and a reset and never the peer's end, where
// WSAPoll() reports that end (POLLHUP alone) whatever a socket asks (build 26300): kStreamWritable, 0 when `timeout_ns`
// passed. select() ends on the timer tick, early too, so the time left is waited again.
[[nodiscard]] u8 wait_room(NativeSocket handle, u64 timeout_ns) noexcept
{
    const i64 start = time::TickClock::now_ns();
    for (u64 left = timeout_ns;;)
    {
        fd_set room;
        fd_set failed;
        FD_ZERO(&room);
        FD_ZERO(&failed);
        FD_SET(handle, &room);
        FD_SET(handle, &failed); // a connection that failed
        const u64 micros = left / 1'000U + (((left % 1'000U) != 0U) ? 1U : 0U);
        const u64 seconds = micros / 1'000'000U;
        timeval wait{};
        wait.tv_sec = static_cast<long>((seconds < static_cast<u64>(LONG_MAX)) ? seconds : static_cast<u64>(LONG_MAX));
        wait.tv_usec = static_cast<long>(micros % 1'000'000U);
        const int ready = ::select(0, nullptr, &room, &failed, &wait);
        if (ready != 0)
        {
            return kStreamWritable; // room, or an error (the next call names it)
        }
        const u64 spent = static_cast<u64>(time::TickClock::now_ns() - start);
        if (spent >= timeout_ns)
        {
            return 0U;
        }
        left = timeout_ns - spent;
    }
}
#endif

// One socket's wait for `interests`: the readiness within them (all of them for an error, readable for the peer's
// end), 0 when `timeout_ns` passed. On Windows a wait with time sleeps on AFD's poll beside the thread's
// high-resolution timer, so it ends within the timer's precision of its time where WSAPoll() waits whole milliseconds
// to the timer tick (a 300 us wait took 1.5 ms, and some ended early); the poll is the one WSAPoll() makes,
// level-triggered and registering nothing, so what is ready already ends the wait at once and a TcpPoller watching
// the socket keeps its own. A look, and a host that refuses the poll, wait in the host's poll() (in select() for room
// alone). As for every call on one socket, closing it from
// another thread while it waits is outside the contract (AFD would end the wait early, reporting nothing).
[[nodiscard]] u8 wait_socket(u64 handle, u8 interests, u64 timeout_ns) noexcept
{
#if CRD_OS_WINDOWS
    thread_local const AfdWaiter kWaiter;
    const HANDLE base =
        (timeout_ns != 0U && kWaiter.afd != nullptr && kWaiter.event != nullptr) ? base_socket(handle) : nullptr;
    AfdPollInfo info = afd_request(base, interests);
    IO_STATUS_BLOCK block{};
    const LONG status = (base != nullptr) ? afd_calls().control(kWaiter.afd, kWaiter.event, nullptr, nullptr, &block,
                                                                kAfdPoll, &info, sizeof(info), &info, sizeof(info))
                                          : -1;
    if (status >= 0)
    {
        if (status == static_cast<LONG>(STATUS_PENDING) &&
            (wait_events(&kWaiter.event, 1U, timeout_ns) != 0U || ::WaitForSingleObject(kWaiter.event, 0U) != WAIT_OBJECT_0))
        {
            // The time passed (or the wait failed): the poll is cancelled and taken back, as the driver writes its
            // block and reply until it sets the event. One that completed meanwhile reports what it saw.
            static_cast<void>(::CancelIoEx(kWaiter.afd, reinterpret_cast<OVERLAPPED*>(&block)));
            static_cast<void>(::WaitForSingleObject(kWaiter.event, INFINITE));
        }
        return (block.Status == 0 && info.count != 0U) ? afd_readiness(info.handles[0].events, interests) : 0U;
    }
    if (interests == kStreamWritable)
    {
        return wait_room(native(handle), timeout_ns);
    }
    // WSAPoll()'s POLLHUP alone is the peer's end, read by a reader.
    constexpr short hang_up = POLLHUP;
#else
    // poll()'s POLLHUP is both ways shut: the next call reports it as an error does.
    constexpr short hang_up = 0;
#endif
    const short events = static_cast<short>((((interests & kStreamReadable) != 0U) ? kPollReadable : 0) |
                                            (((interests & kStreamWritable) != 0U) ? kPollWritable : 0));
    const short ready = wait_native(native(handle), events, timeout_ns);
    if ((ready & ~(kPollReadable | kPollWritable | hang_up)) != 0)
    {
        return interests; // POLLERR or POLLHUP: the next call reports them
    }
    return static_cast<u8>(((((ready & (kPollReadable | hang_up)) != 0) ? kStreamReadable : 0U) |
                            (((ready & kPollWritable) != 0) ? kStreamWritable : 0U)) &
                           interests);
}

[[nodiscard]] SocketError make_nonblocking(NativeSocket handle) noexcept
{
#if CRD_OS_WINDOWS
    u_long non_blocking = 1U;
    if (::ioctlsocket(handle, FIONBIO, &non_blocking) != 0)
    {
        return map_error(last_error(), false);
    }
#elif !CRD_OS_LINUX
    const int flags = ::fcntl(handle, F_GETFL, 0);
    if (flags < 0 || ::fcntl(handle, F_SETFL, flags | O_NONBLOCK) != 0 || ::fcntl(handle, F_SETFD, FD_CLOEXEC) != 0 ||
        !set_option(handle, SOL_SOCKET, SO_NOSIGPIPE, 1))
    {
        return map_error(last_error(), false);
    }
#else
    static_cast<void>(handle);
#endif
    return SocketError::None;
}

[[nodiscard]] SocketError apply_options(NativeSocket handle, const TcpOptions& options) noexcept
{
    if (!size_buffer(handle, SO_RCVBUF, options.receive_buffer_bytes) ||
        !size_buffer(handle, SO_SNDBUF, options.send_buffer_bytes))
    {
        return map_error(last_error(), false);
    }
    return SocketError::None;
}

// The transport assembles its own records and never waits for Nagle.
[[nodiscard]] SocketError disable_nagle(NativeSocket handle) noexcept
{
    return set_option(handle, IPPROTO_TCP, TCP_NODELAY, 1) ? SocketError::None : map_error(last_error(), false);
}

[[nodiscard]] Endpoint name_of(NativeSocket handle, bool peer) noexcept
{
    sockaddr_storage name{};
    NativeLength length = static_cast<NativeLength>(sizeof(name));
    const int result = peer ? ::getpeername(handle, reinterpret_cast<sockaddr*>(&name), &length)
                            : ::getsockname(handle, reinterpret_cast<sockaddr*>(&name), &length);
    return (result == 0) ? from_native(name) : Endpoint{};
}

// Binds a socket about to connect to the host address `from`, its port left to the connect: Linux's
// IP_BIND_ADDRESS_NO_PORT and Windows' SO_REUSE_UNICASTPORT defer the port's choice to it, so a bound address keeps the
// whole 4-tuple space a plain connect has (a host without either chooses the port at the bind).
[[nodiscard]] SocketError bind_from(NativeSocket handle, const IpAddress& from, bool v6) noexcept
{
#if defined(IP_BIND_ADDRESS_NO_PORT)
    static_cast<void>(set_option(handle, IPPROTO_IP, IP_BIND_ADDRESS_NO_PORT, 1)); // a kernel before 4.2 binds a port
#elif CRD_OS_WINDOWS && defined(SO_REUSE_UNICASTPORT)
    static_cast<void>(set_option(handle, SOL_SOCKET, SO_REUSE_UNICASTPORT, 1)); // Windows 10 and later
#endif
    NativeAddress address;
    const SocketError error = to_native(Endpoint{from, 0U}, v6, false, address);
    if (error != SocketError::None)
    {
        return error;
    }
    return (::bind(handle, reinterpret_cast<const sockaddr*>(&address.storage), address.length) == 0)
               ? SocketError::None
               : map_error(last_error(), false);
}

#if CRD_OS_WINDOWS
// A host call takes an int on Windows.
[[nodiscard]] int call_size(usize bytes) noexcept
{
    return static_cast<int>(bytes < static_cast<usize>(INT_MAX) ? bytes : static_cast<usize>(INT_MAX));
}
#endif

} // namespace

// ---- TcpSocket ----

TcpSocket::~TcpSocket()
{
    close();
}

TcpSocket::TcpSocket(TcpSocket&& other) noexcept
    : StreamSocket(), m_handle(other.m_handle), m_local(other.m_local), m_peer(other.m_peer),
      m_connecting(other.m_connecting)
{
    other.m_handle = kNoHandle;
}

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept
{
    if (this != &other)
    {
        close();
        m_handle = other.m_handle;
        m_local = other.m_local;
        m_peer = other.m_peer;
        m_connecting = other.m_connecting;
        other.m_handle = kNoHandle;
    }
    return *this;
}

TcpSocket TcpSocket::connect(const Endpoint& peer, const IpAddress& from, const TcpOptions& options,
                             SocketError& error) noexcept
{
    TcpSocket socket;
    if (!start_host())
    {
        error = SocketError::Failed;
        return socket;
    }
    const bool v6 = peer.address.unmapped().family == AddressFamily::V6;
    const NativeSocket handle = open_stream(v6 ? AF_INET6 : AF_INET);
    if (handle == kInvalidSocket)
    {
        error = map_error(last_error(), false);
        stop_host();
        return socket;
    }
    socket.m_handle = static_cast<u64>(handle);
    socket.m_peer = Endpoint{peer.address.unmapped(), peer.port};
    error = make_nonblocking(handle);
    if (error == SocketError::None)
    {
        error = apply_options(handle, options);
    }
    if (error == SocketError::None && !from.is_unspecified())
    {
        error = bind_from(handle, from, v6);
    }
    if (error == SocketError::None)
    {
        NativeAddress address;
        error = to_native(peer, v6, false, address);
        if (error == SocketError::None &&
            ::connect(handle, reinterpret_cast<const sockaddr*>(&address.storage), address.length) != 0)
        {
            const int code = last_error();
#if CRD_OS_WINDOWS
            socket.m_connecting = would_block(code);
#else
            socket.m_connecting = code == EINPROGRESS || code == EINTR;
#endif
            error = socket.m_connecting ? SocketError::None : map_error(code, false);
        }
    }
    if (error == SocketError::None && !socket.m_connecting)
    {
        error = disable_nagle(handle); // the host connected at once (a loopback peer can)
        socket.m_local = name_of(handle, false);
    }
    if (error != SocketError::None)
    {
        socket.close();
    }
    return socket;
}

SocketError TcpSocket::connected() noexcept
{
    if (!is_open())
    {
        return SocketError::Closed;
    }
    if (!m_connecting)
    {
        return SocketError::None;
    }
    if (wait_native(native(m_handle), kPollWritable, 0U) == 0)
    {
        return SocketError::Busy;
    }
    int code = 0;
    NativeLength length = static_cast<NativeLength>(sizeof(code));
    if (::getsockopt(native(m_handle), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&code), &length) != 0)
    {
        return map_error(last_error(), false);
    }
    if (code != 0)
    {
        return map_error(code, false);
    }
    m_connecting = false;
    m_local = name_of(native(m_handle), false);
    return disable_nagle(native(m_handle));
}

void TcpSocket::close() noexcept
{
    if (is_open())
    {
        close_native(m_handle);
        m_handle = kNoHandle;
        m_local = Endpoint{};
        m_peer = Endpoint{};
        m_connecting = false;
    }
}

void TcpSocket::abort() noexcept
{
    if (is_open())
    {
        linger reset{};
        reset.l_onoff = 1;
        reset.l_linger = 0;
        // A socket that cannot set it closes gracefully, which still ends the connection.
        static_cast<void>(::setsockopt(native(m_handle), SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&reset),
                                       sizeof(reset)));
        close();
    }
}

StreamResult TcpSocket::read(cont::Span<u8> out) noexcept
{
    StreamResult result;
    if (!is_open())
    {
        result.error = SocketError::Closed;
        return result;
    }
    if (out.empty())
    {
        return result;
    }
#if CRD_OS_WINDOWS
    m_unsignalled = static_cast<u8>(m_unsignalled & ~kStreamReadable); // a recv, even a refused one, signals again
#endif
    for (;;)
    {
#if CRD_OS_WINDOWS
        const int got = ::recv(native(m_handle), reinterpret_cast<char*>(out.data()), call_size(out.size()), 0);
#else
        const ssize_t got = ::recv(native(m_handle), out.data(), out.size(), 0);
#endif
        if (got > 0)
        {
            result.bytes = static_cast<usize>(got);
            return result;
        }
        if (got == 0)
        {
            result.ended = true;
            return result;
        }
        const int code = last_error();
        if (!interrupted(code))
        {
            result.error = map_error(code, false);
            return result;
        }
    }
}

StreamResult TcpSocket::write(cont::ConstSpan<u8> bytes) noexcept
{
    StreamResult result;
    if (!is_open())
    {
        result.error = SocketError::Closed;
        return result;
    }
    // A short send is tried again for the rest, so a write that hands over less than it was given ended on the host's
    // refusal: that refusal is what lets Windows signal FD_WRITE once room returns (TcpPoller's wait). A refusal or a
    // failure after some bytes went is the next write's to report.
    while (result.bytes < bytes.size())
    {
        const cont::ConstSpan<u8> rest = bytes.subspan(result.bytes);
#if CRD_OS_WINDOWS
        const int sent =
            ::send(native(m_handle), reinterpret_cast<const char*>(rest.data()), call_size(rest.size()), kSendFlags);
#else
        const ssize_t sent = ::send(native(m_handle), rest.data(), rest.size(), kSendFlags);
#endif
        if (sent > 0)
        {
            result.bytes += static_cast<usize>(sent);
            continue;
        }
        if (sent == 0)
        {
            return result; // a host that takes nothing without refusing: the caller waits for room
        }
        const int code = last_error();
        if (interrupted(code))
        {
            continue;
        }
#if CRD_OS_WINDOWS
        if (would_block(code))
        {
            m_unsignalled = static_cast<u8>(m_unsignalled & ~kStreamWritable); // FD_WRITE comes once room returns
        }
#endif
        if (result.bytes == 0U)
        {
            result.error = map_error(code, true);
        }
        return result;
    }
    return result;
}

SocketError TcpSocket::shutdown_send() noexcept
{
    if (!is_open())
    {
        return SocketError::Closed;
    }
    return (::shutdown(native(m_handle), kShutdownSend) == 0) ? SocketError::None : map_error(last_error(), false);
}

u8 TcpSocket::wait(u8 interests, u64 timeout_ns) noexcept
{
    if (!is_open())
    {
        return interests;
    }
    return wait_socket(m_handle, interests, timeout_ns);
}

// ---- TcpListener ----

TcpListener::~TcpListener()
{
    close();
}

TcpListener::TcpListener(TcpListener&& other) noexcept
    : m_handle(other.m_handle), m_local(other.m_local), m_connection(other.m_connection)
{
    other.m_handle = kNoHandle;
}

TcpListener& TcpListener::operator=(TcpListener&& other) noexcept
{
    if (this != &other)
    {
        close();
        m_handle = other.m_handle;
        m_local = other.m_local;
        m_connection = other.m_connection;
        other.m_handle = kNoHandle;
    }
    return *this;
}

TcpListener TcpListener::open(const TcpListenOptions& options, SocketError& error) noexcept
{
    TcpListener listener;
    if (!start_host())
    {
        error = SocketError::Failed;
        return listener;
    }
    const bool v6 = options.bind.address.unmapped().family == AddressFamily::V6;
    const NativeSocket handle = open_stream(v6 ? AF_INET6 : AF_INET);
    if (handle == kInvalidSocket)
    {
        error = map_error(last_error(), false);
        stop_host();
        return listener;
    }
    listener.m_handle = static_cast<u64>(handle);
    listener.m_connection = options.connection;
    error = make_nonblocking(handle);
#if CRD_OS_WINDOWS
    const bool port_held = set_option(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
    const bool port_held = set_option(handle, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    if (error == SocketError::None && !port_held)
    {
        error = map_error(last_error(), false);
    }
    if (error == SocketError::None && v6 && !set_option(handle, IPPROTO_IPV6, IPV6_V6ONLY, options.dual_stack ? 0 : 1))
    {
        error = map_error(last_error(), false);
    }
    if (error == SocketError::None)
    {
        error = apply_options(handle, options.connection); // accepted connections take the listener's buffer sizes
    }
    if (error == SocketError::None)
    {
        NativeAddress address;
        error = to_native(options.bind, v6, v6 && options.dual_stack, address);
        const int backlog = static_cast<int>(options.backlog < static_cast<u32>(INT_MAX) ? options.backlog : INT_MAX);
        if (error == SocketError::None &&
            (::bind(handle, reinterpret_cast<const sockaddr*>(&address.storage), address.length) != 0 ||
             ::listen(handle, backlog) != 0))
        {
            error = map_error(last_error(), false);
        }
    }
    if (error == SocketError::None)
    {
        listener.m_local = name_of(handle, false);
    }
    else
    {
        listener.close();
    }
    return listener;
}

void TcpListener::close() noexcept
{
    if (is_open())
    {
        close_native(m_handle);
        m_handle = kNoHandle;
        m_local = Endpoint{};
    }
}

TcpSocket TcpListener::accept(SocketError& error) noexcept
{
    TcpSocket socket;
    if (!is_open())
    {
        error = SocketError::Closed;
        return socket;
    }
#if CRD_OS_WINDOWS
    m_unsignalled = static_cast<u8>(m_unsignalled & ~kStreamReadable); // an accept, even a refused one, signals again
#endif
    for (;;)
    {
#if CRD_OS_LINUX
        const NativeSocket handle = ::accept4(native(m_handle), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
#else
        const NativeSocket handle = ::accept(native(m_handle), nullptr, nullptr);
#endif
        if (handle != kInvalidSocket)
        {
#if CRD_OS_WINDOWS
            // Winsock counts each socket's reference; the accepted socket inherits the rest from the listener.
            if (!start_host())
            {
                ::closesocket(handle);
                error = SocketError::Failed;
                return socket;
            }
#endif
            socket.m_handle = static_cast<u64>(handle);
            error = make_nonblocking(handle);
            if (error == SocketError::None)
            {
                error = disable_nagle(handle);
            }
            if (error != SocketError::None)
            {
                socket.close();
                return socket;
            }
            socket.m_local = name_of(handle, false);
            socket.m_peer = name_of(handle, true);
            return socket;
        }
        const int code = last_error();
#if CRD_OS_WINDOWS
        const bool skipped = code == WSAECONNRESET;
#else
        const bool skipped = code == ECONNABORTED;
#endif
        if (!interrupted(code) && !skipped)
        {
            error = map_error(code, false);
            return socket;
        }
    }
}

bool TcpListener::wait_readable(u64 timeout_ns) noexcept
{
    return is_open() && wait_socket(m_handle, kStreamReadable, timeout_ns) != 0U;
}

} // namespace crd::net
