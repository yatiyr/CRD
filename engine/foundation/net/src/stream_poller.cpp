// crd-net -- many byte-stream connections on one thread (4.2a; docs/design/network-foundation.md#stream-host).

#include "native_socket.hpp"

#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/stream_poller.hpp>

#include <utility>

#if CRD_OS_LINUX
#include <sys/epoll.h>
#elif CRD_OS_MAC
#include <fcntl.h>
#elif CRD_OS_WINDOWS
#include "afd_poll.hpp"
#endif

namespace crd::net
{

#if !CRD_OS_LINUX
namespace
{
// Adds `ready` to `token`'s report among the `filled` in `out`, one report a token; the reports then filled.
[[nodiscard]] usize add_report(cont::Span<StreamReady> out, usize filled, u32 token, u8 ready) noexcept
{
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
    return filled;
}
} // namespace
#endif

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
    // A paused slot leaves the set and comes back when it resumes: epoll reports an error or hang-up whatever the
    // events, so a paused slot left in the set would end every wait at once with a report of nothing.
    const int change = (interests == 0U) ? EPOLL_CTL_DEL : ((current == 0U) ? EPOLL_CTL_ADD : EPOLL_CTL_MOD);
    if (::epoll_ctl(m_native->epoll, change, native(handle), &event) == 0)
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

#elif CRD_OS_MAC

namespace
{
// The events wait() takes from the host at once, the rest being reported by the next.
constexpr int kKqueueBatch = 64;
// The set's timer. Timers are named apart from descriptors, so it is no socket's.
constexpr uintptr_t kTimerIdent = 0U;

// A change of `handle`'s `filter`, carrying `token` in the pointer-sized udata it is read back from.
[[nodiscard]] struct kevent socket_change(u64 handle, u32 token, i16 filter, u16 flags) noexcept
{
    struct kevent change = kqueue_change(static_cast<uintptr_t>(native(handle)), filter, flags, 0U, 0);
    // An integer carried as a pointer, and read back as the integer it was.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    change.udata = reinterpret_cast<void*>(static_cast<uintptr_t>(token));
    return change;
}

// Moves `handle`'s filters in `queue` from the interests `from` to `to`: a filter for each interest that changes, added
// and enabled (which re-reads the socket, so a resumed slot is reported for what it already holds) or disabled (which
// takes back what it queued, so a paused slot reports nothing, its error or end included). The interests then in force,
// as each change's receipt says.
[[nodiscard]] u8 change_filters(int queue, u32 token, u64 handle, u8 from, u8 to) noexcept
{
    constexpr u8 kBits[2] = {kStreamReadable, kStreamWritable};
    struct kevent changes[2] = {};
    int filled = 0;
    for (const u8 bit : kBits)
    {
        if (((from ^ to) & bit) == 0U)
        {
            continue;
        }
        const auto filter = static_cast<i16>((bit == kStreamReadable) ? EVFILT_READ : EVFILT_WRITE);
        const auto flags = static_cast<u16>((((to & bit) != 0U) ? (EV_ADD | EV_ENABLE) : EV_DISABLE) | EV_RECEIPT);
        changes[filled++] = socket_change(handle, token, filter, flags);
    }
    struct kevent receipts[2] = {};
    const int taken = (filled != 0) ? ::kevent(queue, changes, filled, receipts, filled, nullptr) : 0;
    u8 now = from;
    for (int at = 0; at < taken; ++at)
    {
        const u8 bit = (receipts[at].filter == EVFILT_READ) ? kStreamReadable : kStreamWritable;
        if (receipts[at].data == 0)
        {
            now = static_cast<u8>(((to & bit) != 0U) ? (now | bit) : (now & ~bit));
        }
    }
    return now;
}
} // namespace

struct TcpPoller::Native
{
    int queue = -1;
    // Whether the timer of a wait that a socket woke is still in the queue: the next wait takes it out with its first
    // look, so it neither ends a later wait early nor takes a report's room.
    bool timed = false;
};

bool TcpPoller::open_set() noexcept
{
    // Closed at exec, as epoll's set is (EPOLL_CLOEXEC); a fork's child holds no kqueue.
    m_native->queue = ::kqueue();
    return m_native->queue >= 0 && ::fcntl(m_native->queue, F_SETFD, FD_CLOEXEC) == 0;
}

void TcpPoller::close_set() noexcept
{
    if (m_native->queue >= 0)
    {
        ::close(m_native->queue);
    }
}

bool TcpPoller::watch(u32 token, u64 handle, u8 interests) noexcept
{
    return change_filters(m_native->queue, token, handle, 0U, interests) == interests;
}

void TcpPoller::forget(u32) noexcept {} // closing a descriptor takes its filters and what they queued out of the kqueue

void TcpPoller::interest(u32 token, u8 interests) noexcept
{
    u8& current = interests_of(token);
    if (current == interests)
    {
        return;
    }
    const u64 handle = (token == kStreamListener) ? m_listener->m_handle : m_sockets[token].m_handle;
    current = change_filters(m_native->queue, token, handle, current, interests);
}

usize TcpPoller::wait(cont::Span<StreamReady> out, u64 timeout_ns) noexcept
{
    // A look takes what is queued without waiting. kevent()'s own timeout is a timer the host coalesces, so a wait
    // with nothing queued sleeps beside a timer of the time left that it does not (NOTE_CRITICAL, to the nanosecond),
    // as sleep_native's does; a host that refuses the timer sleeps on kevent()'s timeout. The kqueue requeues a
    // level-triggered filter at the tail after each take, so a full `out` starves nobody.
    Native& set = *m_native;
    const int room = (out.size() < static_cast<usize>(kKqueueBatch)) ? static_cast<int>(out.size()) : kKqueueBatch;
    if (room == 0)
    {
        return 0U;
    }
    struct kevent events[kKqueueBatch];
    bool coarse = false; // the host refused the timer
    const auto take = [&](int taken) noexcept
    {
        usize filled = 0U;
        for (int at = 0; at < taken; ++at)
        {
            const struct kevent& event = events[at];
            if (event.filter == EVFILT_TIMER)
            {
                set.timed = false;
                coarse = coarse || (event.flags & EV_ERROR) != 0;
                continue;
            }
            // A socket's read filter reports bytes, a connection or the peer's end, its write filter room; an error
            // the socket holds (a reset, a refused connection) reports every interest, for the next call to name.
            const auto token = static_cast<u32>(reinterpret_cast<uintptr_t>(event.udata));
            const bool failed = (event.flags & EV_EOF) != 0 && event.fflags != 0U;
            const u8 ready = failed ? interests_of(token)
                                    : ((event.filter == EVFILT_READ) ? kStreamReadable : kStreamWritable);
            filled = add_report(out, filled, token, ready);
        }
        return filled;
    };
    const struct kevent removal =
        kqueue_change(kTimerIdent, static_cast<i16>(EVFILT_TIMER), static_cast<u16>(EV_DELETE), 0U, 0);
    const timespec now{};
    const i64 began = time::TickClock::now_ns();
    usize filled = take(::kevent(set.queue, &removal, set.timed ? 1 : 0, events, room, &now));
    set.timed = false;
    coarse = false;
    while (filled == 0U)
    {
        const u64 spent = static_cast<u64>(time::TickClock::now_ns() - began);
        if (spent >= timeout_ns)
        {
            return 0U;
        }
        const u64 left = timeout_ns - spent;
        int taken = 0;
        if (coarse)
        {
            const timespec wait = wait_timespec(left);
            taken = ::kevent(set.queue, nullptr, 0, events, room, &wait);
        }
        else
        {
            constexpr auto kMostData = static_cast<u64>(INTPTR_MAX);
            const struct kevent timer =
                kqueue_change(kTimerIdent, static_cast<i16>(EVFILT_TIMER), static_cast<u16>(EV_ADD | EV_ONESHOT),
                              static_cast<u32>(NOTE_NSECONDS | NOTE_CRITICAL),
                              static_cast<intptr_t>((left < kMostData) ? left : kMostData));
            set.timed = true;
            taken = ::kevent(set.queue, &timer, 1, events, room, nullptr);
        }
        if (taken < 0 && !interrupted(last_error()))
        {
            return 0U;
        }
        filled = take(taken);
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
using PollEntry = WSAPOLLFD;

constexpr u32 kNoPlace = ~u32{0};

[[nodiscard]] short poll_events(u8 interests) noexcept
{
    return static_cast<short>((((interests & kStreamReadable) != 0U) ? kPollReadable : 0) |
                              (((interests & kStreamWritable) != 0U) ? kPollWritable : 0));
}

// The network events that set the set's event: every change a poll entry can report.
constexpr long kSetEvents = FD_READ | FD_WRITE | FD_ACCEPT | FD_CONNECT | FD_CLOSE;

// A port's wait sleeps in the port's own wait until this long before its time, and on the port beside the
// high-resolution timer after: the port's own wait takes whole milliseconds and ends on the timer tick (15.625 ms
// unless a process raised the host's timer resolution).
constexpr u64 kTickMarginNs = 16'000'000U;

// What a poll set's look saw of an entry beyond its interests, an error or the peer's end: it sets the event once, so
// every wait looks while a look still sees it.
constexpr u8 kSeenFailed = 1U << 7U;
// A note's mark that its token is on the set's list, so it is listed once until the next look.
constexpr u8 kNoteListed = 1U << 6U;

// What a look saw of an entry, as the readiness owed for it.
[[nodiscard]] u8 seen_readiness(short revents) noexcept
{
    if ((revents & ~(kPollReadable | kPollWritable)) != 0)
    {
        return kSeenFailed;
    }
    return static_cast<u8>((((revents & kPollReadable) != 0) ? kStreamReadable : 0U) |
                           (((revents & kPollWritable) != 0) ? kStreamWritable : 0U));
}

// ---- The ready set on a completion port ----

// The completions one take moves into a wait's reports.
constexpr ULONG kNotifyBatch = 64U;
// The packet a new port is checked with, taken back before any socket registers.
constexpr ULONG_PTR kProbeKey = ~ULONG_PTR{0};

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

// Takes what `port` holds until `done` says, from what each take holds, that nothing more is owed; bounded at a second,
// however busy the port is (a ready socket's notification is queued again at every take).
template <typename Done> void drain(HANDLE port, Done done) noexcept
{
    const i64 began = time::TickClock::now_ns();
    for (bool finished = false; !finished && time::TickClock::now_ns() - began < 1'000'000'000;)
    {
        OVERLAPPED_ENTRY completions[kNotifyBatch];
        ULONG taken = 0U;
        if (::GetQueuedCompletionStatusEx(port, completions, kNotifyBatch, &taken, 1000U, FALSE) == FALSE)
        {
            return; // never posted: nothing more can come
        }
        finished = done(completions, taken);
    }
}

// ---- Socket notifications (Windows build 20348 and later) ----

using NotifyFunction = DWORD(WSAAPI*)(HANDLE, UINT32, SOCK_NOTIFY_REGISTRATION*, UINT32, ULONG, OVERLAPPED_ENTRY*,
                                      UINT32*);

static_assert(sizeof(ULONG_PTR) >= sizeof(u64), "a completion key carries a token and its generation");

// ProcessSocketNotifications, resolved at run time so crd-net loads on hosts before build 20348; null there.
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
    return kResolved;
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

// ---- AFD's poll (hosts before build 20348; afd_poll.hpp) ----
// Each token's poll is pending on the set's own \Device\Afd handle and completes on the port. It is one-shot and is
// made again at the next wait, after the host took what was reported, so readiness stays level-triggered and a wait
// costs what is ready; any refusal keeps the poll set.

// A \Device\Afd handle whose polls complete on `port`; null where the host refused.
[[nodiscard]] HANDLE open_afd(HANDLE port) noexcept
{
    HANDLE afd = open_afd_device();
    if (afd != nullptr && (::CreateIoCompletionPort(afd, port, 0U, 0U) == nullptr ||
                           ::SetFileCompletionNotificationModes(afd, FILE_SKIP_SET_EVENT_ON_HANDLE) == FALSE))
    {
        ::CloseHandle(afd);
        afd = nullptr;
    }
    return afd;
}

// One token's poll: at most one is pending, and its block and reply stay ours until the port hands its completion back
// (the driver writes them before it queues the completion).
struct AfdPoll
{
    OVERLAPPED overlapped{}; // the pending poll's status block and its completion's context: first, so it names this
    AfdPollInfo info{};      // the request, and the reply
    HANDLE base = nullptr;   // the socket the next poll names
    u32 generation = 0U;     // its token's generation when it was made
    u8 armed = 0U;           // the interests it was made for
    bool pending = false;
    bool listed = false; // made at the next wait
};
} // namespace

// The polled sockets are kept dense: a slot that is free or paused costs a wait nothing, and an empty set is a sleep.
struct TcpPoller::Native
{
    PollEntry* entries = nullptr;
    u32* tokens = nullptr; // entry to token
    u32* places = nullptr; // slot, then the listener, to entry
    u32 count = 0U;
    u32 rotation = 0U; // where the next report starts, so a full `out` starves nobody
    // Set by every watched socket's network events (WSAEventSelect) and auto-reset, so a wait sleeps on it beside the
    // thread's high-resolution timer and takes it before each look.
    WSAEVENT event = WSA_INVALID_EVENT;
    // The tokens whose readiness may not set the event, each noted once since the last look
    // (TcpSocket::m_unsignalled): what the look saw ready and each interest a watched socket gains. A failed look saw
    // nothing, and owes the next.
    u32* owing = nullptr;
    u32 owing_count = 0U;
    bool blind = false; // the last look failed
    // Where the host lets it, the set is a completion port instead and the poll set is not made: a wait costs what is
    // ready, not what is watched. With socket notifications each watched socket's registration (level-triggered,
    // persistent) queues it while it is ready, again after each take; before them, each has AFD's poll.
    HANDLE port = nullptr;
    NotifyFunction notify = nullptr;
    // Per token, the generation its completions name: a close moves it on, so what was queued for a closed socket
    // reports nothing for the one that takes its slot.
    u32* generations = nullptr;
    // AFD's poll: the set's \Device\Afd handle, each token's poll, the tokens whose poll is made at the next wait, and
    // how many are pending (each taken back before the polls are freed).
    HANDLE afd = nullptr;
    AfdPoll* polls = nullptr;
    u32* arms = nullptr;
    u32 arm_count = 0U;
    u32 pending = 0U;

    [[nodiscard]] bool open_port() noexcept;
    void close_port(u64 listener, u32 slots) noexcept;
    [[nodiscard]] bool arm(u32 index, u8 interests) noexcept;
    void list(u32 index) noexcept;
    void arm_listed(u8* interests) noexcept;
    [[nodiscard]] usize take(u8* interests, u32 slots, cont::Span<StreamReady> out, u64 timeout_ns) noexcept;
    [[nodiscard]] usize report_notified(OVERLAPPED_ENTRY* completions, ULONG taken, const u8* interests, u32 slots,
                                        cont::Span<StreamReady> out) const noexcept;
    [[nodiscard]] usize report_polled(OVERLAPPED_ENTRY* completions, ULONG taken, const u8* interests, u32 slots,
                                      cont::Span<StreamReady> out) noexcept;
};

// Opens the port, with socket notifications or AFD's poll as CRD_NET_STREAM_QUEUE and the host allow; false keeps the
// poll set.
bool TcpPoller::Native::open_port() noexcept
{
    const StreamQueue choice = stream_queue();
    notify = (choice == StreamQueue::Best) ? notify_function() : nullptr;
    if (choice == StreamQueue::PollSet)
    {
        return false;
    }
    port = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0U, 1U);
    if (port != nullptr && port_waitable(port))
    {
        if (notify != nullptr)
        {
            return true;
        }
        afd = open_afd(port);
        if (afd != nullptr)
        {
            return true;
        }
    }
    if (port != nullptr)
    {
        ::CloseHandle(port);
        port = nullptr;
    }
    notify = nullptr;
    return false;
}

void TcpPoller::Native::close_port(u64 listener, u32 slots) noexcept
{
    if (notify != nullptr && listener != 0U && generations != nullptr)
    {
        // The borrowed listener outlives the port: its registration goes, and the port closes once the removal is
        // taken (a socket registers with one port at a time). Its sockets close with the poller.
        const ULONG_PTR key = key_of(kStreamListener, generations[slots]);
        if (notify_change(notify, port, listener, key, 0U, SOCK_NOTIFY_OP_REMOVE))
        {
            drain(port,
                  [key](OVERLAPPED_ENTRY* completions, ULONG taken) noexcept
                  {
                      bool removed = false;
                      for (ULONG at = 0U; at < taken; ++at)
                      {
                          removed =
                              removed ||
                              (completions[at].lpCompletionKey == key &&
                               (SocketNotificationRetrieveEvents(&completions[at]) & SOCK_NOTIFY_EVENT_REMOVE) != 0U);
                      }
                      return removed;
                  });
        }
    }
    if (afd != nullptr)
    {
        // The driver writes a poll's reply until its completion is queued: every pending poll is cancelled and taken
        // back before the polls are freed. A poll names its socket, never registers it, so the listener keeps nothing.
        if (pending != 0U)
        {
            static_cast<void>(::CancelIoEx(afd, nullptr));
            drain(port,
                  [this](OVERLAPPED_ENTRY* completions, ULONG taken) noexcept
                  {
                      for (ULONG at = 0U; at < taken; ++at)
                      {
                          if (completions[at].lpOverlapped != nullptr)
                          {
                              reinterpret_cast<AfdPoll*>(completions[at].lpOverlapped)->pending = false;
                              --pending;
                          }
                      }
                      return pending == 0U;
                  });
        }
        ::CloseHandle(afd);
    }
    ::CloseHandle(port);
}

// Makes the poll of token `index` for `interests`; false when the host refused it.
bool TcpPoller::Native::arm(u32 index, u8 interests) noexcept
{
    AfdPoll& poll = polls[index];
    poll.info = afd_request(poll.base, interests);
    poll.overlapped = OVERLAPPED{};
    // The overlapped's first two members are the status block the driver completes.
    const LONG status = afd_calls().control(afd, nullptr, nullptr, &poll.overlapped,
                                            reinterpret_cast<IO_STATUS_BLOCK*>(&poll.overlapped), kAfdPoll, &poll.info,
                                            sizeof(poll.info), &poll.info, sizeof(poll.info));
    if (status < 0)
    {
        return false; // refused at once: nothing is queued
    }
    poll.pending = true;
    poll.armed = interests;
    poll.generation = generations[index];
    ++pending;
    return true;
}

void TcpPoller::Native::list(u32 index) noexcept
{
    if (!polls[index].listed)
    {
        polls[index].listed = true;
        arms[arm_count++] = index;
    }
}

// Makes the listed polls. One still pending is listed again once its completion is taken; a paused token makes none;
// a token whose poll the host refuses is left unreported, as its interests then say, and a later interest() tries
// again.
void TcpPoller::Native::arm_listed(u8* interests) noexcept
{
    for (u32 at = 0U; at < arm_count; ++at)
    {
        const u32 index = arms[at];
        polls[index].listed = false;
        if (!polls[index].pending && interests[index] != 0U && !arm(index, interests[index]))
        {
            interests[index] = 0U;
        }
    }
    arm_count = 0U;
}

// Takes what the port holds into `out`, waiting up to `timeout_ns` for it: each live token's events within its
// `interests` (by token, the listener's after the `slots`), one report a token. A take that reports nothing (a
// notification queued before its socket closed or paused, a removal, a cancelled poll) waits again for the time left:
// in the port's own wait until a timer tick before its time, then on the port beside the high-resolution timer.
usize TcpPoller::Native::take(u8* interests, u32 slots, cont::Span<StreamReady> out, u64 timeout_ns) noexcept
{
    const ULONG room = (out.size() < kNotifyBatch) ? static_cast<ULONG>(out.size()) : kNotifyBatch;
    if (room == 0U)
    {
        return 0U;
    }
    const i64 began = time::TickClock::now_ns();
    DWORD wait_ms = 0U; // the first take never waits
    u64 fine_ns = 0U;   // the time left a take waits for on the port and the timer first
    for (;;)
    {
        arm_listed(interests); // before any sleep: what the last take or the host's turn listed
        if (fine_ns != 0U && !wait_events(&port, 1U, fine_ns))
        {
            return 0U;
        }
        OVERLAPPED_ENTRY completions[kNotifyBatch];
        ULONG taken = 0U;
        if (::GetQueuedCompletionStatusEx(port, completions, room, &taken, wait_ms, FALSE) == FALSE)
        {
            taken = 0U; // the time passed, or a failed take, which finds nothing
        }
        const usize filled = (afd != nullptr) ? report_polled(completions, taken, interests, slots, out)
                                              : report_notified(completions, taken, interests, slots, out);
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
        wait_ms = (left > kTickMarginNs) ? static_cast<DWORD>(wait_milliseconds(left - kTickMarginNs)) : 0U;
        fine_ns = (left > kTickMarginNs) ? 0U : left;
    }
}

usize TcpPoller::Native::report_notified(OVERLAPPED_ENTRY* completions, ULONG taken, const u8* interests, u32 slots,
                                         cont::Span<StreamReady> out) const noexcept
{
    usize filled = 0U;
    for (ULONG at = 0U; at < taken; ++at)
    {
        const u64 key = completions[at].lpCompletionKey;
        const u32 token = static_cast<u32>(key);
        if (token != kStreamListener && token >= slots)
        {
            continue;
        }
        const u32 index = (token == kStreamListener) ? slots : token;
        const u32 events = SocketNotificationRetrieveEvents(&completions[at]);
        if (generations[index] != static_cast<u32>(key >> 32U) || (events & SOCK_NOTIFY_EVENT_REMOVE) != 0U)
        {
            continue;
        }
        const u8 wanted = interests[index];
        const bool failed = (events & (SOCK_NOTIFY_EVENT_HANGUP | SOCK_NOTIFY_EVENT_ERR)) != 0U;
        const u8 ready = failed ? wanted
                                : static_cast<u8>(((((events & SOCK_NOTIFY_EVENT_IN) != 0U) ? kStreamReadable : 0U) |
                                                   (((events & SOCK_NOTIFY_EVENT_OUT) != 0U) ? kStreamWritable : 0U)) &
                                                  wanted);
        if (ready != 0U)
        {
            filled = add_report(out, filled, token, ready);
        }
    }
    return filled;
}

usize TcpPoller::Native::report_polled(OVERLAPPED_ENTRY* completions, ULONG taken, const u8* interests, u32 slots,
                                       cont::Span<StreamReady> out) noexcept
{
    usize filled = 0U;
    for (ULONG at = 0U; at < taken; ++at)
    {
        // Only this set's polls complete on the port (the probe was taken back before any was made), each naming its
        // own: the overlapped is an AfdPoll's first member.
        AfdPoll& poll = *reinterpret_cast<AfdPoll*>(completions[at].lpOverlapped);
        const u32 index = static_cast<u32>(&poll - polls);
        poll.pending = false;
        --pending;
        const u8 wanted = interests[index];
        if (wanted != 0U)
        {
            list(index); // again at the next wait, after the host took what this reports
        }
        if (poll.generation != generations[index] || static_cast<LONG>(poll.overlapped.Internal) != 0 ||
            poll.info.count == 0U)
        {
            continue; // a closed socket's, a cancelled one, or one that ended with nothing
        }
        const u8 ready = afd_readiness(poll.info.handles[0].events, wanted);
        if (ready != 0U)
        {
            filled = add_report(out, filled, (index == slots) ? kStreamListener : index, ready);
        }
    }
    return filled;
}

bool TcpPoller::open_set() noexcept
{
    Native& set = *m_native;
    const usize tokens = usize{m_slots} + 1U;
    if (set.open_port())
    {
        set.generations = memory::try_construct_array<u32>(m_allocator, tokens);
        if (set.afd == nullptr)
        {
            return set.generations != nullptr;
        }
        set.polls = memory::try_construct_array<AfdPoll>(m_allocator, tokens);
        set.arms = memory::try_construct_array<u32>(m_allocator, tokens);
        return set.generations != nullptr && set.polls != nullptr && set.arms != nullptr;
    }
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
    if (m_listener != nullptr)
    {
        m_listener->m_unsignalled = 0U; // a borrowed listener's note from an earlier set lists it nowhere here
    }
    set.owing = memory::try_construct_array<u32>(m_allocator, tokens);
    set.event = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return set.owing != nullptr && set.event != WSA_INVALID_EVENT;
}

void TcpPoller::close_set() noexcept
{
    const usize tokens = usize{m_slots} + 1U;
    const bool borrowed = m_listener != nullptr && m_listener->is_open();
    if (m_native->port != nullptr)
    {
        m_native->close_port(borrowed ? m_listener->m_handle : 0U, m_slots);
    }
    memory::destroy_array(m_allocator, m_native->generations, tokens);
    memory::destroy_array(m_allocator, m_native->polls, tokens);
    memory::destroy_array(m_allocator, m_native->arms, tokens);
    if (m_native->event != WSA_INVALID_EVENT)
    {
        // The borrowed listener outlives the set: it leaves the event (its sockets close with the poller).
        if (borrowed)
        {
            static_cast<void>(::WSAEventSelect(native(m_listener->m_handle), nullptr, 0));
        }
        ::WSACloseEvent(m_native->event);
    }
    memory::destroy_array(m_allocator, m_native->owing, tokens);
    memory::destroy_array(m_allocator, m_native->entries, tokens);
    memory::destroy_array(m_allocator, m_native->tokens, tokens);
    memory::destroy_array(m_allocator, m_native->places, tokens);
}

bool TcpPoller::watch(u32 token, u64 handle, u8 interests) noexcept
{
    Native& set = *m_native;
    const u32 index = (token == kStreamListener) ? m_slots : token;
    if (set.afd != nullptr)
    {
        AfdPoll& poll = set.polls[index];
        poll.base = base_socket(handle);
        if (poll.base == nullptr)
        {
            return false;
        }
        if (poll.pending)
        {
            return true; // the closed socket's poll is taken at the next wait, and this one's is made then
        }
        return set.arm(index, interests);
    }
    if (set.port != nullptr)
    {
        return notify_change(set.notify, set.port, handle, key_of(token, set.generations[index]),
                             notify_events(interests), SOCK_NOTIFY_OP_ENABLE);
    }
    // It sets the event for what has already happened (bytes waiting, room to write: documented, and held by the
    // short-wait cases on build 26300), so a socket new to the set owes no look.
    if (::WSAEventSelect(native(handle), set.event, kSetEvents) != 0)
    {
        return false;
    }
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
    if (set.port != nullptr)
    {
        ++set.generations[index]; // its socket closes next, which ends the registration
        if (set.afd != nullptr && set.polls[index].pending)
        {
            static_cast<void>(::CancelIoEx(set.afd, &set.polls[index].overlapped));
        }
        return;
    }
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
    Native& set = *m_native;
    if (set.afd != nullptr)
    {
        // A pending poll that asks for less is cancelled and made again once taken; a paused token's reports are
        // dropped and its poll is not made again.
        current = interests;
        AfdPoll& poll = set.polls[index];
        if (interests != 0U && (!poll.pending || (poll.armed & interests) != interests))
        {
            if (poll.pending)
            {
                static_cast<void>(::CancelIoEx(set.afd, &poll.overlapped));
            }
            set.list(index);
        }
        return;
    }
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
    const u8 gained = static_cast<u8>(interests & ~current);
    current = interests;
    if (interests == 0U)
    {
        forget(token);
        return;
    }
    if (m_native->places[index] != kNoPlace)
    {
        m_native->entries[m_native->places[index]].events = poll_events(interests);
        if (gained != 0U)
        {
            owe(token, gained); // one the socket may meet already: its event came before, or never comes
        }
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
    if (set.port != nullptr)
    {
        return set.take(m_interests, m_slots, out, timeout_ns);
    }
    // Most of a long wait sleeps in WSAPoll() itself, a look whose cost comes before the sleep. Its last tick sleeps
    // on the event beside the thread's high-resolution timer, and looks only when the event was set or a look is owed:
    // a socket a look saw ready sets the event again only after the call that takes it (a recv, a send refused for
    // room, an accept), and a new interest may be met already; any other socket sets it once it becomes ready. The
    // event is taken (auto-reset) before such a look, so a change after the look sets it again; a wake that finds
    // nothing (a paused socket's bytes, an event no interest asks for) waits again for the time left.
    const i64 began = time::TickClock::now_ns();
    for (;;)
    {
        const u64 spent = static_cast<u64>(time::TickClock::now_ns() - began);
        const u64 left = (spent < timeout_ns) ? timeout_ns - spent : 0U;
        if (left > kTickMarginNs && set.count != 0U)
        {
            const int fired = look(wait_milliseconds(left - kTickMarginNs));
            if (fired > 0)
            {
                break;
            }
            if (fired == 0)
            {
                continue;
            }
        }
        if ((::WaitForSingleObject(set.event, 0U) != WAIT_TIMEOUT || owed()) && look(0) > 0)
        {
            break;
        }
        if (left == 0U || !wait_events(&set.event, 1U, left))
        {
            return 0U;
        }
        if (look(0) > 0)
        {
            break;
        }
    }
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
    return m_native != nullptr && m_native->port != nullptr;
}

u8& TcpPoller::unsignalled_of(u32 token) noexcept
{
    return (token == kStreamListener) ? m_listener->m_unsignalled : m_sockets[token].m_unsignalled;
}

// Notes `readiness` of `token` that may not set the event, so the next wait looks before it sleeps.
void TcpPoller::owe(u32 token, u8 readiness) noexcept
{
    Native& set = *m_native;
    u8& unsignalled = unsignalled_of(token);
    if ((unsignalled & kNoteListed) == 0U)
    {
        set.owing[set.owing_count++] = token; // once a token: the list holds every token
    }
    unsignalled = static_cast<u8>(unsignalled | readiness | kNoteListed);
}

// Whether a socket in the set may be ready without having set the event.
bool TcpPoller::owed() noexcept
{
    const Native& set = *m_native;
    if (set.blind)
    {
        return true;
    }
    for (u32 at = 0U; at < set.owing_count; ++at)
    {
        const u32 token = set.owing[at];
        if (set.places[(token == kStreamListener) ? m_slots : token] != kNoPlace &&
            (unsignalled_of(token) & (interests_of(token) | kSeenFailed)) != 0U)
        {
            return true;
        }
    }
    return false;
}

// One look over the set, WSAPoll() waiting up to `timeout_ms`: how many entries are ready, negative when it failed.
// What it saw is owed until taken, and nothing else is: every other socket sets the event when it becomes ready. A
// failed look sees nothing and owes the next.
int TcpPoller::look(int timeout_ms) noexcept
{
    Native& set = *m_native;
    for (u32 at = 0U; at < set.owing_count; ++at)
    {
        unsignalled_of(set.owing[at]) = 0U;
    }
    set.owing_count = 0U;
    const int fired = (set.count != 0U) ? ::WSAPoll(set.entries, set.count, timeout_ms) : 0;
    set.blind = fired < 0;
    for (u32 at = 0U; fired > 0 && at < set.count; ++at)
    {
        if (set.entries[at].revents != 0)
        {
            owe(set.tokens[at], seen_readiness(set.entries[at].revents));
        }
    }
    return fired;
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
