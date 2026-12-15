#pragma once

// crd-net -- the host's ready set: which of many numbered sockets are ready, at the cost of what is ready, shared by
// the stream host (stream_poller.cpp) and the host poller (socket_poller.cpp) (4.2a and NET-REACH;
// docs/design/network-foundation.md#stream-host and #turn-host). Private to crd-net's sources.
//
//   level     readiness is level-triggered: a token whose socket stays ready is reported again by the next wait(), so
//             a host takes a bounded share per turn and forgets the rest.
//   interest  a token is reported for its interests only: the peer's end as readable while it asks to read (epoll's
//             EPOLLRDHUP, kqueue's read filter; Windows reports a hang-up whatever a socket asks, so its hosts ask for
//             it with a read alone, and the poll set sleeps on its event while a look sees one no entry reads), an
//             error as every interest it holds; a paused token (none) reports nothing, its error included, until it
//             resumes.
//   host      epoll on Linux, kqueue on macOS; on Windows a completion port, with socket notifications from build 20348
//             and AFD's poll before (CRD_NET_STREAM_QUEUE chooses, afd_poll.hpp), and where the host refuses both a
//             dense poll set, O(watched sockets) per look, whose wait under a timer tick looks only once its event is
//             set or a look is owed. A token's note (NoteOf) is what the poll set owes it: a look notes what it saw, a
//             gained interest notes itself, and the owner's call that makes its socket's event fire again (a recv, an
//             accept, a send refused for room) clears that readiness from the note.
//   time      a wait ends within the host timer's precision of its time: ppoll() on Linux, kqueue beside a timer the
//             host does not coalesce on macOS, the port or the poll set's event beside the thread's high-resolution
//             timer on Windows.
//   memory    from the injected allocator at construction; nothing is allocated after.
//   threads   one thread at a time.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/stream_poller.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{

class ReadySet
{
public:
    // The note of `token` (the poll set's, above), kept by the owner beside the socket whose calls clear it.
    using NoteOf = u8& (*)(void* owner, u32 token) noexcept;

    // Tokens 0 to `tokens` - 1; `note_of` and `owner` serve the poll set alone.
    ReadySet(memory::IAllocator& allocator, u32 tokens, NoteOf note_of, void* owner) noexcept;
    ~ReadySet();
    ReadySet(const ReadySet&) = delete;
    ReadySet& operator=(const ReadySet&) = delete;
    ReadySet(ReadySet&&) = delete;
    ReadySet& operator=(ReadySet&&) = delete;

    // False when the host or the allocator refused.
    [[nodiscard]] bool ready() const noexcept { return m_native != nullptr; }
    // Whether the host keeps the ready set (epoll, kqueue, a completion port), so a wait costs what is ready.
    [[nodiscard]] bool queued() const noexcept;
    [[nodiscard]] u8 interests(u32 token) const noexcept { return m_interests[token]; }

    // Watches `handle` under the unwatched `token` for `interests` (not none); false, the token unwatched, when the
    // host refused.
    [[nodiscard]] bool watch(u32 token, u64 handle, u8 interests) noexcept;
    // Changes the interests of the watched `token`, whose socket is `handle`; one the host refuses leaves the token
    // unreported (interests() then says none), and a later call tries again.
    void interest(u32 token, u64 handle, u8 interests) noexcept;
    // Stops watching `token`, whose socket closes next.
    void forget(u32 token) noexcept;
    // Stops watching `token`, whose socket `handle` outlives the set (a borrowed listener): its registration ends.
    void release(u32 token, u64 handle) noexcept;
    // Waits until a token is ready or `timeout_ns` passes and fills `out`, one report a token (an error reports its
    // interests); the count, 0 when the time passed or a signal interrupted the wait.
    [[nodiscard]] usize wait(cont::Span<StreamReady> out, u64 timeout_ns) noexcept;
    // A handle another wait may wait on beside its own sources (StreamPoller::wait_handle) until a wait() would report
    // something: the epoll or kqueue descriptor, on Windows the completion port or the poll set's event, readied for
    // it (AFD's polls made, the event set when a look is owed). Asked right before each such wait.
    [[nodiscard]] u64 wait_handle() noexcept;
    // That wait found the handle ready: the next wait() looks (the poll set's auto-reset event it took).
    void woken() noexcept;

private:
    struct Native; // the host's set

    [[nodiscard]] bool open() noexcept;
    void close() noexcept;
#if CRD_OS_WINDOWS
    // The poll set's notes.
    void owe(u32 token, u8 readiness) noexcept;
    [[nodiscard]] bool owed() noexcept;
    [[nodiscard]] int look(int timeout_ms) noexcept;
#endif

    memory::IAllocator& m_allocator;
    u32 m_tokens = 0U;
    u8* m_interests = nullptr; // per token
    [[maybe_unused]] NoteOf m_note_of = nullptr; // read by the Windows poll set alone
    [[maybe_unused]] void* m_owner = nullptr;
    Native* m_native = nullptr;
};

} // namespace crd::net
