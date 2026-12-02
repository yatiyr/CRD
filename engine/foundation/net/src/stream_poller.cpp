// crd-net -- many byte-stream connections on one thread (4.2a; docs/design/network-foundation.md#stream-host).

#include "native_socket.hpp"

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/stream_poller.hpp>

#include <utility>

#if CRD_OS_LINUX
#include <sys/epoll.h>
#elif CRD_OS_WINDOWS
#include <crd/core/environment.hpp>

#include <cstring>
#endif

namespace crd::net
{

// ---- The host's set ----

#if CRD_OS_LINUX

namespace
{
[[nodiscard]] u32 epoll_events(u8 interests) noexcept
{
    return (((interests & kStreamReadable) != 0U) ? static_cast<u32>(EPOLLIN | EPOLLRDHUP) : 0U) |
           (((interests & kStreamWritable) != 0U) ? static_cast<u32>(EPOLLOUT) : 0U);
}

// The events wait() takes from the host at once, the rest being reported by the next.
constexpr int kEpollBatch = 64;
} // namespace

struct TcpPoller::Native
{
    int epoll = -1;
};

bool TcpPoller::open_set() noexcept
{
    m_native->epoll = ::epoll_create1(EPOLL_CLOEXEC);
    return m_native->epoll >= 0;
}

void TcpPoller::close_set() noexcept
{
    if (m_native->epoll >= 0)
    {
        ::close(m_native->epoll);
    }
}

bool TcpPoller::watch(u32 token, u64 handle, u8 interests) noexcept
{
    epoll_event event{};
    event.events = epoll_events(interests);
    event.data.u32 = token;
    return ::epoll_ctl(m_native->epoll, EPOLL_CTL_ADD, native(handle), &event) == 0;
}

void TcpPoller::forget(u32) noexcept {} // closing a descriptor leaves the epoll set

void TcpPoller::interest(u32 token, u8 interests) noexcept
{
    u8& current = interests_of(token);
    if (current == interests)
    {
        return;
    }
    const u64 handle = (token == kStreamListener) ? m_listener->m_handle : m_sockets[token].m_handle;
    epoll_event event{};
    event.events = epoll_events(interests);
    event.data.u32 = token;
    if (::epoll_ctl(m_native->epoll, EPOLL_CTL_MOD, native(handle), &event) == 0)
    {
        current = interests;
    }
}

usize TcpPoller::wait(cont::Span<StreamReady> out, u64 timeout_ns) noexcept
{
    // epoll_wait() waits whole milliseconds: the wait is ppoll()'s on the set's own descriptor, which is readable while
    // an event waits (wait_native), and the events are then taken without waiting.
    if (timeout_ns != 0U && wait_native(m_native->epoll, kPollReadable, timeout_ns) == 0)
    {
        return 0U;
    }
    epoll_event events[kEpollBatch];
    const int room = (out.size() < static_cast<usize>(kEpollBatch)) ? static_cast<int>(out.size()) : kEpollBatch;
    const int count = ::epoll_wait(m_native->epoll, events, room, 0);
    usize filled = 0U;
    for (int at = 0; at < count; ++at)
    {
        const u32 token = events[at].data.u32;
        const u32 fired = events[at].events;
        const bool failed = (fired & static_cast<u32>(EPOLLERR | EPOLLHUP)) != 0U;
        const u8 ready = failed ? interests_of(token)
                                : static_cast<u8>((((fired & (EPOLLIN | EPOLLRDHUP)) != 0U) ? kStreamReadable : 0U) |
                                                  (((fired & EPOLLOUT) != 0U) ? kStreamWritable : 0U));
        out[filled++] = StreamReady{token, ready};
    }
    return filled;
}

bool TcpPoller::queued() const noexcept
{
    return true;
}

#else

namespace
{
#if CRD_OS_WINDOWS
using PollEntry = WSAPOLLFD;
#else
using PollEntry = pollfd;
#endif

constexpr u32 kNoPlace = ~u32{0};

[[nodiscard]] short poll_events(u8 interests) noexcept
{
    return static_cast<short>((((interests & kStreamReadable) != 0U) ? kPollReadable : 0) |
                              (((interests & kStreamWritable) != 0U) ? kPollWritable : 0));
}

#if CRD_OS_WINDOWS
// The network events that set the set's event: every change a poll entry can report.
constexpr long kSetEvents = FD_READ | FD_WRITE | FD_ACCEPT | FD_CONNECT | FD_CLOSE;

// Whether an entry is ready now: WSAPoll() without a wait, which refuses an empty set. A failed look finds nothing,
// and the wait then ends at its time.
[[nodiscard]] bool any_ready(PollEntry* entries, u32 count) noexcept
{
    return count != 0U && ::WSAPoll(entries, count, 0) > 0;
}

// ---- Socket notifications on a completion port (Windows build 20348 and later) ----

using NotifyFunction = DWORD(WSAAPI*)(HANDLE, UINT32, SOCK_NOTIFY_REGISTRATION*, UINT32, ULONG, OVERLAPPED_ENTRY*,
                                      UINT32*);

static_assert(sizeof(ULONG_PTR) >= sizeof(u64), "a completion key carries a token and its generation");

// The notifications one take moves into a wait's reports.
constexpr ULONG kNotifyBatch = 64U;
// A port's own wait takes whole milliseconds and ends on the timer tick (15.625 ms unless a process raised the host's
// timer resolution): a wait sleeps there until this long before its time, and on the high-resolution timer after.
constexpr u64 kTickMarginNs = 16'000'000U;
// The packet a new port is checked with, taken back before any socket registers.
constexpr ULONG_PTR kProbeKey = ~ULONG_PTR{0};

// ProcessSocketNotifications, resolved at run time so crd-net loads on hosts before build 20348; null there, and
// where CRD_NET_STREAM_QUEUE=0 keeps the poll set (its CTest arm and an operator's way back to it).
[[nodiscard]] NotifyFunction notify_function() noexcept
{
    static const NotifyFunction kResolved = []() noexcept -> NotifyFunction
    {
        const HMODULE winsock = ::GetModuleHandleW(L"ws2_32.dll");
        if (winsock == nullptr)
        {
            return nullptr;
        }
        // NOLINTNEXTLINE(clang-diagnostic-cast-function-type-strict) GetProcAddress returns a generic FARPROC
        return reinterpret_cast<NotifyFunction>(::GetProcAddress(winsock, "ProcessSocketNotifications"));
    }();
    char value[4] = {};
    const bool off = read_environment("CRD_NET_STREAM_QUEUE", value, sizeof(value)) == EnvironmentRead::Set &&
                     std::strcmp(value, "0") == 0;
    return off ? nullptr : kResolved;
}

// Whether a wait on `port` ends once a completion is queued, and takes none. Windows documents neither, and the
// high-resolution timer joins a port's wait only so: a port that fails is closed and the poll set used.
[[nodiscard]] bool port_waitable(HANDLE port) noexcept
{
    if (::WaitForSingleObject(port, 0U) != WAIT_TIMEOUT ||
        ::PostQueuedCompletionStatus(port, 0U, kProbeKey, nullptr) == FALSE)
    {
        return false;
    }
    const bool signalled = ::WaitForSingleObject(port, 0U) == WAIT_OBJECT_0;
    OVERLAPPED_ENTRY entry{};
    ULONG taken = 0U;
    const bool back = ::GetQueuedCompletionStatusEx(port, &entry, 1U, &taken, 0U, FALSE) != FALSE && taken == 1U &&
                      entry.lpCompletionKey == kProbeKey;
    return signalled && back;
}

[[nodiscard]] UINT16 notify_events(u8 interests) noexcept
{
    // The peer's end always: an error or a hang-up is reported whatever the interests, as poll() reports them.
    return static_cast<UINT16>((((interests & kStreamReadable) != 0U) ? SOCK_NOTIFY_REGISTER_EVENT_IN : 0U) |
                               (((interests & kStreamWritable) != 0U) ? SOCK_NOTIFY_REGISTER_EVENT_OUT : 0U) |
                               SOCK_NOTIFY_REGISTER_EVENT_HANGUP);
}

[[nodiscard]] ULONG_PTR key_of(u32 token, u32 generation) noexcept
{
    return static_cast<ULONG_PTR>((u64{generation} << 32U) | token);
}

// Enables, changes, pauses or removes (`operation`) the registration of `handle` on `port`; true once the host did.
[[nodiscard]] bool notify_change(NotifyFunction notify, HANDLE port, u64 handle, ULONG_PTR key, UINT16 events,
                                 UINT8 operation) noexcept
{
    SOCK_NOTIFY_REGISTRATION change{};
    change.socket = native(handle);
    // The key is a token and its generation, never dereferenced.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    change.completionKey = reinterpret_cast<PVOID>(key);
    change.eventFilter = events;
    change.operation = operation;
    change.triggerFlags = SOCK_NOTIFY_TRIGGER_LEVEL | SOCK_NOTIFY_TRIGGER_PERSISTENT;
    return notify(port, 1U, &change, 0U, 0U, nullptr, nullptr) == ERROR_SUCCESS &&
           change.registrationResult == ERROR_SUCCESS;
}

// Takes what `port` holds into `out`, waiting up to `timeout_ns` for it: each live registration's events within its
// token's `interests` (by token, the listener's after the `slots`), one report a token. A take that reports nothing (a
// notification queued before its socket closed or paused, or a removal) waits again for the time left.
[[nodiscard]] usize take_notified(HANDLE port, const u32* generations, const u8* interests, u32 slots,
                                  cont::Span<StreamReady> out, u64 timeout_ns) noexcept
{
    const ULONG room = (out.size() < kNotifyBatch) ? static_cast<ULONG>(out.size()) : kNotifyBatch;
    if (room == 0U)
    {
        return 0U;
    }
    const i64 began = time::TickClock::now_ns();
    DWORD wait_ms = 0U; // the first take never waits
    for (;;)
    {
        OVERLAPPED_ENTRY entries[kNotifyBatch];
        ULONG taken = 0U;
        if (::GetQueuedCompletionStatusEx(port, entries, room, &taken, wait_ms, FALSE) == FALSE)
        {
            taken = 0U; // the time passed, or a failed take, which finds nothing
        }
        usize filled = 0U;
        for (ULONG at = 0U; at < taken; ++at)
        {
            const u64 key = entries[at].lpCompletionKey;
            const u32 token = static_cast<u32>(key);
            if (token != kStreamListener && token >= slots)
            {
                continue;
            }
            const u32 index = (token == kStreamListener) ? slots : token;
            const u32 events = SocketNotificationRetrieveEvents(&entries[at]);
            const u8 wanted = interests[index];
            if (generations[index] != static_cast<u32>(key >> 32U) || (events & SOCK_NOTIFY_EVENT_REMOVE) != 0U)
            {
                continue;
            }
            const bool failed = (events & (SOCK_NOTIFY_EVENT_HANGUP | SOCK_NOTIFY_EVENT_ERR)) != 0U;
            const u8 ready = failed
                                 ? wanted
                                 : static_cast<u8>(((((events & SOCK_NOTIFY_EVENT_IN) != 0U) ? kStreamReadable : 0U) |
                                                    (((events & SOCK_NOTIFY_EVENT_OUT) != 0U) ? kStreamWritable : 0U)) &
                                                   wanted);
            if (ready == 0U)
            {
                continue;
            }
            usize place = 0U;
            while (place < filled && out[place].token != token)
            {
                ++place;
            }
            if (place == filled)
            {
                out[filled++] = StreamReady{token, 0U};
            }
            out[place].ready = static_cast<u8>(out[place].ready | ready);
        }
        if (filled != 0U)
        {
            return filled;
        }
        const u64 spent = static_cast<u64>(time::TickClock::now_ns() - began);
        if (spent >= timeout_ns)
        {
            return 0U;
        }
        const u64 left = timeout_ns - spent;
        if (left > kTickMarginNs)
        {
            wait_ms = static_cast<DWORD>(wait_milliseconds(left - kTickMarginNs));
            continue;
        }
        wait_ms = 0U;
        if (!wait_events(&port, 1U, left))
        {
            return 0U;
        }
    }
}
#endif
} // namespace

// The polled sockets are kept dense: a slot that is free or paused costs a wait nothing, and an empty set is a sleep.
struct TcpPoller::Native
{
    PollEntry* entries = nullptr;
    u32* tokens = nullptr; // entry to token
    u32* places = nullptr; // slot, then the listener, to entry
    u32 count = 0U;
    u32 rotation = 0U; // where the next report starts, so a full `out` starves nobody
#if CRD_OS_WINDOWS
    // Set by every watched socket's network events (WSAEventSelect), so a wait sleeps on it beside the thread's
    // high-resolution timer instead of in WSAPoll(), which waits whole milliseconds and ends on the timer tick.
    WSAEVENT event = WSA_INVALID_EVENT;
    // Where the host has socket notifications, the set is a completion port instead and the poll set is not made:
    // each watched socket's registration (level-triggered, persistent) queues it while it is ready, again after each
    // take, so a wait costs what is ready, not what is watched.
    HANDLE port = nullptr;
    NotifyFunction notify = nullptr;
    // Per token, the generation its completion key names: a close moves it on, so what was queued for a closed
    // socket reports nothing for the one that takes its slot.
    u32* generations = nullptr;
#endif
};

bool TcpPoller::open_set() noexcept
{
    Native& set = *m_native;
    const usize tokens = usize{m_slots} + 1U;
#if CRD_OS_WINDOWS
    set.notify = notify_function();
    if (set.notify != nullptr)
    {
        set.port = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0U, 1U);
        if (set.port != nullptr && port_waitable(set.port))
        {
            set.generations = memory::try_construct_array<u32>(m_allocator, tokens);
            if (set.generations != nullptr)
            {
                return true;
            }
            ::CloseHandle(set.port);
            set.port = nullptr;
            return false;
        }
        if (set.port != nullptr)
        {
            ::CloseHandle(set.port);
            set.port = nullptr;
        }
    }
#endif
    set.entries = memory::try_construct_array<PollEntry>(m_allocator, tokens);
    set.tokens = memory::try_construct_array<u32>(m_allocator, tokens);
    set.places = memory::try_construct_array<u32>(m_allocator, tokens);
    if (set.entries == nullptr || set.tokens == nullptr || set.places == nullptr)
    {
        return false;
    }
    for (usize index = 0U; index < tokens; ++index)
    {
        set.places[index] = kNoPlace;
    }
#if CRD_OS_WINDOWS
    set.event = ::WSACreateEvent();
    return set.event != WSA_INVALID_EVENT;
#else
    return true;
#endif
}

void TcpPoller::close_set() noexcept
{
#if CRD_OS_WINDOWS
    if (m_native->port != nullptr)
    {
        // The borrowed listener outlives the port: its registration goes, and the port closes once the removal is
        // taken (a socket registers with one port at a time). Its sockets close with the poller.
        if (m_listener != nullptr && m_listener->is_open())
        {
            const ULONG_PTR key = key_of(kStreamListener, m_native->generations[m_slots]);
            if (notify_change(m_native->notify, m_native->port, m_listener->m_handle, key, 0U, SOCK_NOTIFY_OP_REMOVE))
            {
                // Bounded: a ready socket's notification is queued again at every take, so the drain ends on the
                // removal or after a second however busy the port is.
                const i64 began = time::TickClock::now_ns();
                for (bool removed = false; !removed && time::TickClock::now_ns() - began < 1'000'000'000;)
                {
                    OVERLAPPED_ENTRY entries[kNotifyBatch];
                    ULONG taken = 0U;
                    if (::GetQueuedCompletionStatusEx(m_native->port, entries, kNotifyBatch, &taken, 1000U, FALSE) ==
                        FALSE)
                    {
                        break; // never posted: nothing more can come
                    }
                    for (ULONG at = 0U; at < taken; ++at)
                    {
                        removed = removed ||
                                  (entries[at].lpCompletionKey == key &&
                                   (SocketNotificationRetrieveEvents(&entries[at]) & SOCK_NOTIFY_EVENT_REMOVE) != 0U);
                    }
                }
            }
        }
        ::CloseHandle(m_native->port);
    }
    memory::destroy_array(m_allocator, m_native->generations, usize{m_slots} + 1U);
    if (m_native->event != WSA_INVALID_EVENT)
    {
        // The borrowed listener outlives the set: it leaves the event (its sockets close with the poller).
        if (m_listener != nullptr && m_listener->is_open())
        {
            static_cast<void>(::WSAEventSelect(native(m_listener->m_handle), nullptr, 0));
        }
        ::WSACloseEvent(m_native->event);
    }
#endif
    const usize tokens = usize{m_slots} + 1U;
    memory::destroy_array(m_allocator, m_native->entries, tokens);
    memory::destroy_array(m_allocator, m_native->tokens, tokens);
    memory::destroy_array(m_allocator, m_native->places, tokens);
}

bool TcpPoller::watch(u32 token, u64 handle, u8 interests) noexcept
{
    Native& set = *m_native;
#if CRD_OS_WINDOWS
    const u32 index = (token == kStreamListener) ? m_slots : token;
    if (set.port != nullptr)
    {
        return notify_change(set.notify, set.port, handle, key_of(token, set.generations[index]),
                             notify_events(interests), SOCK_NOTIFY_OP_ENABLE);
    }
    if (::WSAEventSelect(native(handle), set.event, kSetEvents) != 0)
    {
        return false;
    }
#endif
    set.entries[set.count] = PollEntry{};
    set.entries[set.count].fd = native(handle);
    set.entries[set.count].events = poll_events(interests);
    set.tokens[set.count] = token;
    set.places[(token == kStreamListener) ? m_slots : token] = set.count;
    ++set.count;
    return true;
}

void TcpPoller::forget(u32 token) noexcept
{
    Native& set = *m_native;
    const u32 index = (token == kStreamListener) ? m_slots : token;
#if CRD_OS_WINDOWS
    if (set.port != nullptr)
    {
        ++set.generations[index]; // its socket closes next, which ends the registration
        return;
    }
#endif
    const u32 place = set.places[index];
    if (place == kNoPlace)
    {
        return;
    }
    set.places[index] = kNoPlace;
    --set.count;
    if (place != set.count)
    {
        set.entries[place] = set.entries[set.count];
        set.tokens[place] = set.tokens[set.count];
        const u32 moved = set.tokens[place];
        set.places[(moved == kStreamListener) ? m_slots : moved] = place;
    }
}

void TcpPoller::interest(u32 token, u8 interests) noexcept
{
    u8& current = interests_of(token);
    if (current == interests)
    {
        return;
    }
    const u32 index = (token == kStreamListener) ? m_slots : token;
    const u64 handle = (token == kStreamListener) ? m_listener->m_handle : m_sockets[token].m_handle;
#if CRD_OS_WINDOWS
    Native& set = *m_native;
    if (set.port != nullptr)
    {
        // The registration stays and pauses: its key stays the one it was made with. A failed change leaves the slot
        // unreported (wait() reads these interests), as the record then says, and a later interest() tries again.
        const bool changed =
            notify_change(set.notify, set.port, handle, key_of(token, set.generations[index]), notify_events(interests),
                          (interests == 0U) ? SOCK_NOTIFY_OP_DISABLE : SOCK_NOTIFY_OP_ENABLE);
        current = changed ? interests : u8{0U};
        return;
    }
#endif
    current = interests;
    if (interests == 0U)
    {
        forget(token);
        return;
    }
    if (m_native->places[index] != kNoPlace)
    {
        m_native->entries[m_native->places[index]].events = poll_events(interests);
        return;
    }
    if (!watch(token, handle, interests))
    {
        current = 0U; // out of the set, as the record now says: a later interest() tries again
    }
}

usize TcpPoller::wait(cont::Span<StreamReady> out, u64 timeout_ns) noexcept
{
    Native& set = *m_native;
#if CRD_OS_WINDOWS
    if (set.port != nullptr)
    {
        return take_notified(set.port, set.generations, m_interests, m_slots, out, timeout_ns);
    }
    // A socket's network event sets the event once, and again only after the call that takes it (recv, send refused
    // for room, accept), so the event says only that something may have changed: readiness is WSAPoll()'s look. The
    // event is reset before a second look, so a change after that look sets it again; a wake that finds nothing (a
    // paused socket's bytes, an event no interest asks for) waits again for the time left.
    const i64 began = time::TickClock::now_ns();
    for (;;)
    {
        if (any_ready(set.entries, set.count))
        {
            break;
        }
        const u64 spent = static_cast<u64>(time::TickClock::now_ns() - began);
        if (spent >= timeout_ns)
        {
            return 0U;
        }
        static_cast<void>(::WSAResetEvent(set.event));
        if (any_ready(set.entries, set.count))
        {
            break;
        }
        if (!wait_events(&set.event, 1U, timeout_ns - spent))
        {
            return 0U;
        }
    }
#else
    const int fired = ::poll(set.entries, set.count, wait_milliseconds(timeout_ns));
    if (fired <= 0 || set.count == 0U)
    {
        return 0U;
    }
#endif
    usize filled = 0U;
    const u32 start = set.rotation % set.count;
    for (u32 step = 0U; step < set.count && filled < out.size(); ++step)
    {
        const PollEntry& entry = set.entries[(start + step) % set.count];
        if (entry.revents == 0)
        {
            continue;
        }
        const u32 token = set.tokens[(start + step) % set.count];
        const bool failed = (entry.revents & ~(kPollReadable | kPollWritable)) != 0;
        const u8 ready = failed ? interests_of(token)
                                : static_cast<u8>((((entry.revents & kPollReadable) != 0) ? kStreamReadable : 0U) |
                                                  (((entry.revents & kPollWritable) != 0) ? kStreamWritable : 0U));
        out[filled++] = StreamReady{token, ready};
        set.rotation = start + step + 1U;
    }
    return filled;
}

bool TcpPoller::queued() const noexcept
{
#if CRD_OS_WINDOWS
    return m_native != nullptr && m_native->port != nullptr;
#else
    return false;
#endif
}

#endif

// ---- The poller ----

TcpPoller::TcpPoller(memory::IAllocator& allocator, u32 slots, TcpListener* listener,
                     const TcpOptions& connect_options) noexcept
    : m_allocator(allocator), m_listener(listener), m_options(connect_options), m_slots(slots)
{
    if (slots == 0U || slots > kStreamMaxSlots || (listener != nullptr && !listener->is_open()))
    {
        return;
    }
    m_sockets = memory::try_construct_array<TcpSocket>(allocator, slots);
    m_interests = memory::try_construct_array<u8>(allocator, usize{slots} + 1U);
    m_native = memory::construct<Native>(allocator);
    if (m_sockets == nullptr || m_interests == nullptr || m_native == nullptr || !open_set() ||
        (listener != nullptr && !watch(kStreamListener, listener->m_handle, kStreamReadable)))
    {
        release();
        return;
    }
    if (listener != nullptr)
    {
        interests_of(kStreamListener) = kStreamReadable;
    }
}

TcpPoller::~TcpPoller()
{
    release();
}

void TcpPoller::release() noexcept
{
    if (m_native != nullptr)
    {
        close_set();
    }
    memory::destroy_array(m_allocator, m_sockets, m_slots);
    memory::destroy_array(m_allocator, m_interests, usize{m_slots} + 1U);
    memory::destroy(m_allocator, m_native);
    m_sockets = nullptr;
    m_interests = nullptr;
    m_native = nullptr;
}

u8& TcpPoller::interests_of(u32 token) noexcept
{
    return m_interests[(token == kStreamListener) ? m_slots : token];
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
    if (!watch(slot, socket.m_handle, kStreamReadable))
    {
        error = SocketError::Resources;
        socket.abort();
        return nullptr;
    }
    m_sockets[slot] = std::move(socket);
    interests_of(slot) = kStreamReadable;
    return &m_sockets[slot];
}

StreamSocket* TcpPoller::connect(u32 slot, const Endpoint& peer, SocketError& error) noexcept
{
    TcpSocket socket = TcpSocket::connect(peer, m_options, error);
    if (error != SocketError::None)
    {
        return nullptr;
    }
    if (!watch(slot, socket.m_handle, kStreamWritable))
    {
        error = SocketError::Resources;
        return nullptr;
    }
    m_sockets[slot] = std::move(socket);
    interests_of(slot) = kStreamWritable;
    return &m_sockets[slot];
}

SocketError TcpPoller::connected(u32 slot) noexcept
{
    return m_sockets[slot].connected();
}

void TcpPoller::close(u32 slot, bool reset) noexcept
{
    forget(slot);
    interests_of(slot) = 0U;
    if (reset)
    {
        m_sockets[slot].abort();
    }
    else
    {
        m_sockets[slot].close();
    }
}

} // namespace crd::net
