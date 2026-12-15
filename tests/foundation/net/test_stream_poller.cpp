// crd-net -- the host's TCP behind StreamPoller, on the loopback (4.2a; docs/design/network-foundation.md#stream-host),
// and the deadline heap every host's turn asks.

#include "fine_wait_fixture.hpp"
#include "ingress_fixture.hpp"

#include <crd/containers/array.hpp>
#include <crd/net/deadline_heap.hpp>
#include <crd/net/stream_poller.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <thread>

#if CRD_OS_WINDOWS
#include <crd/core/environment.hpp>
#endif

namespace
{
using namespace crd;
using namespace crd::net;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::testing::CountingAllocator;

constexpr u64 kWaitNs = 20'000'000U;
constexpr u32 kSlots = 4U;
constexpr usize kReports = 16U;
// A wait long enough to tell a sleep from a spin on its thread's CPU time, at Windows' tick too.
constexpr u64 kSleepNs = 200'000'000U;

struct Listening
{
    CountingAllocator allocator;
    TcpListener listener;
    Endpoint address;

    Listening()
    {
        TcpListenOptions options;
        options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
        SocketError error = SocketError::None;
        listener = TcpListener::open(options, error);
        REQUIRE(error == SocketError::None);
        address = listener.local_endpoint();
    }
};

// Waits until `token` is reported with one of `wanted`; the readiness, 0 when it never was.
u8 wait_for(TcpPoller& poller, u32 token, u8 wanted)
{
    for (usize turn = 0U; turn < 400U; ++turn)
    {
        StreamReady reports[kReports];
        const usize count = poller.wait(Span<StreamReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            if (reports[at].token == token && (reports[at].ready & wanted) != 0U)
            {
                return reports[at].ready;
            }
        }
    }
    return 0U;
}

struct Accepted
{
    Listening net;
    TcpPoller poller;
    SocketError error = SocketError::None;
    StreamSocket* client = nullptr;
    StreamSocket* server = nullptr;

    Accepted() : poller(net.allocator, kSlots, &net.listener)
    {
        REQUIRE(poller.ready());
        client = poller.connect(0U, net.address, IpAddress{}, error);
        REQUIRE(client != nullptr);
        REQUIRE(wait_for(poller, 0U, kStreamWritable) != 0U);
        REQUIRE(poller.connected(0U) == SocketError::None);
        poller.interest(0U, kStreamReadable);
        REQUIRE(wait_for(poller, kStreamListener, kStreamReadable) == kStreamReadable);
        server = poller.accept(1U, error);
        REQUIRE(server != nullptr);
        REQUIRE(error == SocketError::None);
    }
};

// Far longer than a prompt wake: a wait that slept through its socket's change ends only at this time.
constexpr u64 kLongWaitNs = 5'000'000'000U;
constexpr auto kPrompt = std::chrono::milliseconds(1000);
// What a thread does before it changes a socket under a wait, so the wait is asleep by then.
constexpr auto kLater = std::chrono::milliseconds(20);

struct Woken
{
    u8 ready = 0U;
    std::chrono::steady_clock::duration spent{};
};

// Waits up to kLongWaitNs in all for `token` with one of `wanted`, taking at most `room` reports a wait.
Woken wait_long(TcpPoller& poller, u32 token, u8 wanted, usize room = kReports)
{
    const auto start = std::chrono::steady_clock::now();
    const auto end = start + std::chrono::nanoseconds(kLongWaitNs);
    Woken woken;
    for (auto now = start; now < end && woken.ready == 0U; now = std::chrono::steady_clock::now())
    {
        StreamReady reports[kReports];
        const u64 left = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - now).count());
        const usize count = poller.wait(Span<StreamReady>(reports, room), left);
        for (usize at = 0U; at < count; ++at)
        {
            if (reports[at].token == token && (reports[at].ready & wanted) != 0U)
            {
                woken.ready = reports[at].ready;
            }
        }
    }
    woken.spent = std::chrono::steady_clock::now() - start;
    return woken;
}

crd::containers::Array<u8> filled_bytes()
{
    crd::containers::Array<u8> filled;
    filled.resize(64U * 1024U, u8{9U});
    return filled;
}

// Writes `bytes` again and again until a write takes less than it was given, where the QMux host stops and waits
// for room; the bytes the host took.
usize fill(StreamSocket& socket, const crd::containers::Array<u8>& bytes)
{
    usize total = 0U;
    for (usize turn = 0U; turn < 4096U; ++turn)
    {
        const StreamResult result = socket.write(ConstSpan<u8>(bytes.data(), bytes.size()));
        total += result.bytes;
        if (result.bytes < bytes.size())
        {
            break;
        }
    }
    return total;
}

// Fills `pair`'s client until a wait with only its room watched reports nothing; the bytes it took. A host may grow a
// send buffer as the peer acknowledges (macOS's send autosizing), opening room while the peer reads nothing, so each
// report before that must be room a write takes.
usize fill_until_full(Accepted& pair)
{
    const crd::containers::Array<u8> bytes = filled_bytes();
    usize total = fill(*pair.client, bytes);
    REQUIRE(total != 0U);
    pair.poller.interest(0U, kStreamWritable);
    pair.poller.interest(1U, 0U);
    bool full = false;
    for (usize turn = 0U; turn < 4096U && !full; ++turn)
    {
        StreamReady reports[kReports];
        const usize count = pair.poller.wait(Span<StreamReady>(reports, kReports), 2'000'000U);
        full = count == 0U;
        if (!full)
        {
            REQUIRE(count == 1U);
            REQUIRE(reports[0].token == 0U);
            REQUIRE(reports[0].ready == kStreamWritable);
            const usize more = fill(*pair.client, bytes);
            REQUIRE(more != 0U);
            total += more;
        }
    }
    REQUIRE(full);
    return total;
}

// A wait shorter than a timer tick, where the Windows poll set sleeps on its event and looks only when a look is owed:
// the readiness reported for `token`.
constexpr u64 kShortWaitNs = 2'000'000U;

u8 short_wait(TcpPoller& poller, u32 token, usize room = kReports)
{
    StreamReady reports[kReports];
    const usize count = poller.wait(Span<StreamReady>(reports, room), kShortWaitNs);
    u8 ready = 0U;
    for (usize at = 0U; at < count; ++at)
    {
        if (reports[at].token == token)
        {
            ready = static_cast<u8>(ready | reports[at].ready);
        }
    }
    return ready;
}

} // namespace

TEST_CASE("TcpPoller: a wait with nothing ready returns nothing, in time", "[net][tcp][poller]")
{
    Listening net;
    TcpPoller poller(net.allocator, kSlots, &net.listener);
    REQUIRE(poller.ready());
    StreamReady reports[kReports];
    CHECK(poller.wait(Span<StreamReady>(reports, kReports), 2'000'000U) == 0U);
}

TEST_CASE("TcpPoller: a wait finer than a millisecond ends within one", "[net][tcp][poller]")
{
    // epoll_wait(), WSAPoll() and macOS's poll() wait whole milliseconds (WSAPoll to the timer tick, ending some waits
    // early): Linux waits for the set's own descriptor in ppoll(), Windows for the set's event on the thread's
    // high-resolution timer, macOS for the set's sockets on a kqueue beside its uncoalesced timer (NOTE_CRITICAL).
    // No wait ends early, and the 16th shortest of 64 ends within the host timer's own 16th shortest of 64 interleaved
    // waits and the wait's work, and within a millisecond unless the host's timer took one (busy host).
    constexpr u64 fine_ns = 300'000U;
    // The wait times itself on TickClock, these checks on steady_clock: the two may differ by a few microseconds.
    constexpr auto clock_floor = std::chrono::microseconds(250);
    Listening net;
    TcpPoller poller(net.allocator, kSlots, &net.listener);
    REQUIRE(poller.ready());
    crd::net::testing::HostTimer timer;
    constexpr usize rounds = 64U;
    constexpr usize quarter = rounds / 4U - 1U; // the 16th shortest's place
    crd::net::testing::FineSpan spans[rounds] = {};
    crd::net::testing::FineSpan host[rounds] = {};
    for (usize round = 0U; round < rounds; ++round)
    {
        // The host's timer waits beside the poller's wait, before it in even rounds and after it in odd ones.
        const bool host_first = (round & 1U) == 0U;
        host[round] = host_first ? timer.wait(fine_ns) : crd::net::testing::FineSpan::zero();
        StreamReady reports[kReports];
        const auto start = std::chrono::steady_clock::now();
        CHECK(poller.wait(Span<StreamReady>(reports, kReports), fine_ns) == 0U);
        spans[round] = std::chrono::steady_clock::now() - start;
        CHECK(spans[round] >= clock_floor);
        host[round] = host_first ? host[round] : timer.wait(fine_ns);
    }
    std::nth_element(spans, spans + quarter, spans + rounds);
    std::nth_element(host, host + quarter, host + rounds);
    INFO("the host timer's 16th shortest " << std::chrono::nanoseconds(host[quarter]).count() << " ns");
    CHECK(spans[quarter] < crd::net::testing::fine_wait_bound(host[quarter], fine_ns));
}

TEST_CASE("TcpPoller: a host that only connects waits with an empty set", "[net][tcp][poller]")
{
    CountingAllocator allocator;
    TcpPoller poller(allocator, kSlots, nullptr);
    REQUIRE(poller.ready());
    StreamReady reports[kReports];
    CHECK(poller.wait(Span<StreamReady>(reports, kReports), 1'000'000U) == 0U);
    SocketError error = SocketError::None;
    CHECK(poller.accept(0U, error) == nullptr);
    CHECK(error == SocketError::Closed);
}

TEST_CASE("TcpPoller: slots and listeners are checked, and an allocator's refusal holds nothing", "[net][tcp][poller]")
{
    CountingAllocator allocator;
    CHECK_FALSE(TcpPoller(allocator, 0U, nullptr).ready());
    CHECK_FALSE(TcpPoller(allocator, kStreamMaxSlots + 1U, nullptr).ready());
    TcpListener closed;
    CHECK_FALSE(TcpPoller(allocator, kSlots, &closed).ready());
    bool made = false;
    for (usize refuse = 0U; refuse < 16U && !made; ++refuse)
    {
        CountingAllocator refusing;
        refusing.refuse_after(refuse);
        const TcpPoller poller(refusing, kSlots, nullptr);
        made = poller.ready();
        CHECK((made || refusing.calls() == refuse));
    }
    CHECK(made);
    Listening net; // every refusal again with a borrowed listener on the set, which leaves it usable
    made = false;
    for (usize refuse = 0U; refuse < 16U && !made; ++refuse)
    {
        CountingAllocator refusing;
        refusing.refuse_after(refuse);
        const TcpPoller poller(refusing, kSlots, &net.listener);
        made = poller.ready();
        CHECK((made || refusing.calls() == refuse));
    }
    CHECK(made);
}

TEST_CASE("TcpPoller: a waiting connection is reported, accepted and carries bytes", "[net][tcp][poller]")
{
    Accepted pair;
    CHECK(pair.server->peer_endpoint().port == pair.client->local_endpoint().port);
    const u8 sent[3] = {1U, 2U, 3U};
    const StreamResult written = pair.client->write(ConstSpan<u8>(sent, 3U));
    REQUIRE(written.bytes == 3U);
    CHECK(wait_for(pair.poller, 1U, kStreamReadable) == kStreamReadable);
    u8 got[8] = {};
    const StreamResult read = pair.server->read(Span<u8>(got));
    REQUIRE(read.bytes == 3U);
    CHECK(std::memcmp(got, sent, 3U) == 0);

    // Nothing more waits on the listener or the socket.
    SocketError error = SocketError::None;
    CHECK(pair.poller.accept(2U, error) == nullptr);
    CHECK(error == SocketError::Busy);
    StreamReady reports[kReports];
    CHECK(pair.poller.wait(Span<StreamReady>(reports, kReports), 1'000'000U) == 0U);
}

TEST_CASE("TcpPoller: bytes left unread are reported again", "[net][tcp][poller]")
{
    Accepted pair;
    const u8 sent[2] = {7U, 8U};
    REQUIRE(pair.client->write(ConstSpan<u8>(sent, 2U)).bytes == 2U);
    REQUIRE(wait_for(pair.poller, 1U, kStreamReadable) != 0U);
    u8 got = 0U;
    REQUIRE(pair.server->read(Span<u8>(&got, 1U)).bytes == 1U);
    CHECK(wait_for(pair.poller, 1U, kStreamReadable) != 0U);
    REQUIRE(pair.server->read(Span<u8>(&got, 1U)).bytes == 1U);
    CHECK(got == 8U);
}

TEST_CASE("TcpPoller: a slot is reported for its interests only", "[net][tcp][poller]")
{
    Accepted pair;
    // Writable is never asked for on slot 1, and a socket with room would report it at once.
    pair.poller.interest(1U, kStreamReadable);
    StreamReady reports[kReports];
    CHECK(pair.poller.wait(Span<StreamReady>(reports, kReports), 2'000'000U) == 0U);
    pair.poller.interest(1U, static_cast<u8>(kStreamReadable | kStreamWritable));
    CHECK(wait_for(pair.poller, 1U, kStreamWritable) == kStreamWritable);
    // The same interests again change nothing, and a report stops when interest does.
    pair.poller.interest(1U, static_cast<u8>(kStreamReadable | kStreamWritable));
    pair.poller.interest(1U, kStreamReadable);
    CHECK(pair.poller.wait(Span<StreamReady>(reports, kReports), 2'000'000U) == 0U);
}

TEST_CASE("TcpPoller: a wait wakes for bytes, a connection and room that come while it waits", "[net][tcp][poller]")
{
    // Windows sets the set's event once per network event, armed again only by the call that takes it: each change
    // here comes after the wait's last look, so only the event can end the wait before kLongWaitNs.
    SECTION("bytes")
    {
        Accepted pair;
        std::thread writer(
            [&]
            {
                std::this_thread::sleep_for(kLater);
                const u8 byte = 3U;
                static_cast<void>(pair.client->write(ConstSpan<u8>(&byte, 1U)));
            });
        const Woken woken = wait_long(pair.poller, 1U, kStreamReadable);
        writer.join();
        CHECK(woken.ready == kStreamReadable);
        CHECK(woken.spent < kPrompt);
    }
    SECTION("a connection")
    {
        Listening net;
        TcpPoller poller(net.allocator, kSlots, &net.listener);
        REQUIRE(poller.ready());
        TcpSocket client;
        std::thread connector(
            [&]
            {
                std::this_thread::sleep_for(kLater);
                SocketError error = SocketError::None;
                client = TcpSocket::connect(net.address, TcpOptions{}, error);
            });
        const Woken woken = wait_long(poller, kStreamListener, kStreamReadable);
        connector.join();
        CHECK(client.is_open());
        CHECK(woken.ready == kStreamReadable);
        CHECK(woken.spent < kPrompt);
    }
    SECTION("room")
    {
        Accepted pair;
        const usize total = fill_until_full(pair);
        std::thread drainer(
            [&]
            {
                std::this_thread::sleep_for(kLater);
                crd::containers::Array<u8> sink;
                sink.resize(256U * 1024U, u8{0U});
                const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                for (usize drained = 0U; drained < total && std::chrono::steady_clock::now() < give_up;)
                {
                    const StreamResult result = pair.server->read(Span<u8>(sink.data(), sink.size()));
                    drained += result.bytes;
                    if (result.bytes == 0U)
                    {
                        std::this_thread::yield();
                    }
                }
            });
        const Woken woken = wait_long(pair.poller, 0U, kStreamWritable);
        drainer.join();
        CHECK(woken.ready == kStreamWritable);
        CHECK(woken.spent < kPrompt);
    }
}

TEST_CASE("TcpPoller: a watched socket's own wait leaves the set's watch as it was", "[net][tcp][poller]")
{
    // A socket's wait (AFD's poll on Windows, which registers nothing) beside the set's watch, in every arm of the set:
    // one that timed out, then one woken by bytes, and the set reports the bytes each time.
    Accepted pair;
    constexpr u64 fine_ns = 300'000U;
    u8 out[4];
    CHECK(pair.server->wait(kStreamReadable, fine_ns) == 0U);
    const u8 byte = 5U;
    REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    Woken woken = wait_long(pair.poller, 1U, kStreamReadable);
    CHECK(woken.ready == kStreamReadable);
    CHECK(woken.spent < kPrompt);
    CHECK(pair.server->wait(kStreamReadable, kLongWaitNs) == kStreamReadable);
    REQUIRE(pair.server->read(Span<u8>(out, sizeof(out))).bytes == 1U);
    std::thread writer(
        [&]
        {
            std::this_thread::sleep_for(kLater);
            static_cast<void>(pair.client->write(ConstSpan<u8>(&byte, 1U)));
        });
    const auto start = std::chrono::steady_clock::now();
    const u8 ready = pair.server->wait(kStreamReadable, kLongWaitNs);
    const auto spent = std::chrono::steady_clock::now() - start;
    writer.join();
    CHECK(ready == kStreamReadable);
    CHECK(spent < kPrompt);
    woken = wait_long(pair.poller, 1U, kStreamReadable);
    CHECK(woken.ready == kStreamReadable);
    CHECK(woken.spent < kPrompt);
    CHECK(pair.server->read(Span<u8>(out, sizeof(out))).bytes == 1U);
}

TEST_CASE("TcpPoller: what a wait left unreported is reported by the next at once", "[net][tcp][poller]")
{
    Accepted pair;
    const u8 byte = 4U;
    REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    REQUIRE(pair.server->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    REQUIRE(wait_for(pair.poller, 1U, kStreamReadable) != 0U);
    REQUIRE(wait_for(pair.poller, 0U, kStreamReadable) != 0U);
    SECTION("bytes left unread")
    {
        const Woken woken = wait_long(pair.poller, 1U, kStreamReadable);
        CHECK(woken.ready == kStreamReadable);
        CHECK(woken.spent < kPrompt);
    }
    SECTION("a report a full list had no room for")
    {
        StreamReady report;
        REQUIRE(pair.poller.wait(Span<StreamReady>(&report, 1U), kWaitNs) == 1U);
        const u32 other = (report.token == 0U) ? 1U : 0U;
        const Woken woken = wait_long(pair.poller, other, kStreamReadable, 1U);
        CHECK(woken.ready == kStreamReadable);
        CHECK(woken.spent < kPrompt);
    }
}

TEST_CASE("TcpPoller: a wait a socket woke leaves the next ones their room and their time", "[net][tcp][poller]")
{
    // A set whose wait sleeps beside a timer of its own (macOS's kqueue) is left that timer when a socket wakes it: it
    // must neither take a later look's only room once it is due nor end a later wait early.
    constexpr auto clock_floor = std::chrono::microseconds(250);
    constexpr u64 woken_ns = 1'000'000'000U; // a writer late by most of it still wakes it
    constexpr u64 idle_ns = 60'000'000U;
    Accepted pair;
    const u8 byte = 3U;
    std::thread writer(
        [&]
        {
            std::this_thread::sleep_for(kLater);
            static_cast<void>(pair.client->write(ConstSpan<u8>(&byte, 1U)));
        });
    StreamReady reports[kReports];
    const usize woke = pair.poller.wait(Span<StreamReady>(reports, kReports), woken_ns);
    writer.join();
    REQUIRE(woke == 1U);
    CHECK(reports[0].token == 1U);
    u8 got = 0U;
    REQUIRE(pair.server->read(Span<u8>(&got, 1U)).bytes == 1U);
    // The first wait's time passes; then a look that does not wait, with room for one report, sees the slot's bytes.
    std::this_thread::sleep_for(std::chrono::nanoseconds(woken_ns));
    REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    std::this_thread::sleep_for(kLater);
    CHECK(pair.poller.wait(Span<StreamReady>(reports, 1U), 0U) == 1U);
    CHECK(reports[0].token == 1U);
    REQUIRE(pair.server->read(Span<u8>(&got, 1U)).bytes == 1U);
    const auto start = std::chrono::steady_clock::now();
    CHECK(pair.poller.wait(Span<StreamReady>(reports, kReports), idle_ns) == 0U);
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::nanoseconds(idle_ns) - clock_floor);
}

TEST_CASE("TcpPoller: a wake that reports nothing waits for the time left, and a resumed slot is seen",
          "[net][tcp][poller]")
{
    // Bytes for a paused slot set the Windows set's event and make no report: the wait goes on to its time. Resumed,
    // the slot is reported at once, though its network event was spent on the paused wait.
    constexpr auto clock_floor = std::chrono::microseconds(250);
    constexpr u64 wait_ns = 60'000'000U;
    Accepted pair;
    pair.poller.interest(1U, 0U);
    std::thread writer(
        [&]
        {
            std::this_thread::sleep_for(kLater);
            const u8 byte = 6U;
            static_cast<void>(pair.client->write(ConstSpan<u8>(&byte, 1U)));
        });
    StreamReady reports[kReports];
    const auto start = std::chrono::steady_clock::now();
    const usize count = pair.poller.wait(Span<StreamReady>(reports, kReports), wait_ns);
    const auto spent = std::chrono::steady_clock::now() - start;
    writer.join();
    CHECK(count == 0U);
    CHECK(spent >= std::chrono::nanoseconds(wait_ns) - clock_floor);
    pair.poller.interest(1U, kStreamReadable);
    const Woken woken = wait_long(pair.poller, 1U, kStreamReadable);
    CHECK(woken.ready == kStreamReadable);
    CHECK(woken.spent < kPrompt);
}

TEST_CASE("TcpPoller: the listener's interest pauses and resumes its reports", "[net][tcp][poller]")
{
    Listening net;
    TcpPoller poller(net.allocator, kSlots, &net.listener);
    REQUIRE(poller.ready());
    poller.interest(kStreamListener, 0U);
    SocketError error = SocketError::None;
    REQUIRE(poller.connect(0U, net.address, IpAddress{}, error) != nullptr);
    poller.interest(0U, kStreamReadable);
    StreamReady reports[kReports];
    CHECK(poller.wait(Span<StreamReady>(reports, kReports), 2'000'000U) == 0U);
    poller.interest(kStreamListener, kStreamReadable);
    CHECK(wait_for(poller, kStreamListener, kStreamReadable) == kStreamReadable);
}

TEST_CASE("TcpPoller: a socket that fills is reported writable once it drains", "[net][tcp][poller]")
{
    Accepted pair;
    const usize total = fill_until_full(pair);
    StreamReady reports[kReports];
    crd::containers::Array<u8> sink;
    sink.resize(256U * 1024U, u8{0U});
    usize drained = 0U;
    u8 ready = 0U;
    for (usize turn = 0U; turn < 4096U && drained < total && ready == 0U; ++turn)
    {
        drained += pair.server->read(Span<u8>(sink.data(), sink.size())).bytes;
        const usize count = pair.poller.wait(Span<StreamReady>(reports, kReports), 1'000'000U);
        for (usize at = 0U; at < count; ++at)
        {
            if (reports[at].token == 0U)
            {
                ready = reports[at].ready;
            }
        }
    }
    CHECK(ready == kStreamWritable);
}

TEST_CASE("TcpPoller: the peer's end is reported, and read as the end", "[net][tcp][poller]")
{
    Accepted pair;
    pair.poller.close(0U, false);
    CHECK(wait_for(pair.poller, 1U, kStreamReadable) != 0U);
    u8 got[4] = {};
    CHECK(pair.server->read(Span<u8>(got)).ended);
}

TEST_CASE("TcpPoller: a reset is reported, and read as a reset", "[net][tcp][poller]")
{
    Accepted pair;
    pair.poller.close(0U, true);
    CHECK(wait_for(pair.poller, 1U, kStreamReadable) != 0U);
    u8 got[4] = {};
    const StreamResult result = pair.server->read(Span<u8>(got));
    CHECK_FALSE(result.ended);
    CHECK(result.error == SocketError::Reset);
}

TEST_CASE("TcpPoller: a paused slot's reset waits for its resume, and the wait goes on to its time",
          "[net][tcp][poller]")
{
    // epoll reports an error or hang-up whatever a registration asks, so a paused slot left registered would end every
    // wait at once with a report of nothing: a host that paused a slot would spin until it resumed.
    constexpr auto clock_floor = std::chrono::microseconds(250);
    constexpr u64 wait_ns = 20'000'000U;
    Accepted pair;
    pair.poller.interest(1U, 0U);
    pair.poller.close(0U, true);
    std::this_thread::sleep_for(kLater);
    for (usize turn = 0U; turn < 3U; ++turn)
    {
        StreamReady reports[kReports];
        const auto start = std::chrono::steady_clock::now();
        const usize count = pair.poller.wait(Span<StreamReady>(reports, kReports), wait_ns);
        const auto spent = std::chrono::steady_clock::now() - start;
        CHECK(count == 0U);
        CHECK(spent >= std::chrono::nanoseconds(wait_ns) - clock_floor);
    }
    pair.poller.interest(1U, kStreamReadable);
    const Woken woken = wait_long(pair.poller, 1U, kStreamReadable);
    CHECK(woken.ready == kStreamReadable);
    CHECK(woken.spent < kPrompt);
    u8 got[4] = {};
    CHECK(pair.server->read(Span<u8>(got)).error == SocketError::Reset);
}

TEST_CASE("TcpPoller: a slot waiting for room is not woken by the peer's end, only by an error", "[net][tcp][poller]")
{
    // A host reads the peer's end only while it asks to read: one reported to a slot that waits for room alone would
    // end every wait at once until the peer read. Windows' hosts report a hang-up whatever a socket asks; Linux's and
    // macOS' an end only to a reader.
    constexpr auto clock_floor = std::chrono::microseconds(250);
    Accepted pair;
    // The peer's end before its reset, or its reset alone. The end comes before the slot is filled: its segment may
    // open the peer's window, which is room.
    const bool ended = GENERATE(true, false);
    if (ended)
    {
        REQUIRE(pair.server->shutdown_send() == SocketError::None);
        std::this_thread::sleep_for(kLater);
    }
    static_cast<void>(fill_until_full(pair));
    // Three waits that report nothing, each to its time, and one long one asleep: a wait that went round its host's
    // look again and again would spend its time on the CPU. A host may open room while the peer reads nothing (macOS
    // grows a send buffer as the peer acknowledges, Linux's window grows: 49501507062), so a wait that reports must
    // be for room a write takes (fill_until_full requires it, and fills again), never the end, which a full slot
    // could not write past.
    const auto quiet = [&pair, clock_floor]
    {
        StreamReady reports[kReports];
        usize quiet_waits = 0U;
        for (usize turn = 0U; turn < 64U && quiet_waits < 3U; ++turn)
        {
            const auto start = std::chrono::steady_clock::now();
            const usize count = pair.poller.wait(Span<StreamReady>(reports, kReports), kWaitNs);
            const auto spent = std::chrono::steady_clock::now() - start;
            if (count != 0U)
            {
                static_cast<void>(fill_until_full(pair));
                continue;
            }
            CHECK(spent >= std::chrono::nanoseconds(kWaitNs) - clock_floor);
            ++quiet_waits;
        }
        CHECK(quiet_waits == 3U);
        bool slept = false;
        for (usize turn = 0U; turn < 16U && !slept; ++turn)
        {
            const u64 cpu = crd::net::testing::thread_cpu_ns();
            if (pair.poller.wait(Span<StreamReady>(reports, kReports), kSleepNs) != 0U)
            {
                static_cast<void>(fill_until_full(pair));
                continue;
            }
            CHECK(crd::net::testing::thread_cpu_ns() - cpu < kSleepNs / 2U);
            slept = true;
        }
        CHECK(slept);
    };
    if (ended)
    {
        quiet();
        // Asked to read, the slot is reported and reads the end; under room alone again, nothing more.
        pair.poller.interest(0U, kStreamReadable | kStreamWritable);
        CHECK((wait_for(pair.poller, 0U, kStreamReadable) & kStreamReadable) != 0U);
        u8 got[4] = {};
        CHECK(pair.client->read(Span<u8>(got)).ended);
        pair.poller.interest(0U, kStreamWritable);
        quiet();
        // Room after the end wakes the slot at once: the peer reads everything.
        static u8 sink[65536];
        const auto drained = std::chrono::steady_clock::now();
        u8 ready = 0U;
        while (ready == 0U && std::chrono::steady_clock::now() - drained < kPrompt)
        {
            while (pair.server->read(Span<u8>(sink, sizeof(sink))).bytes != 0U)
            {
            }
            ready = short_wait(pair.poller, 0U);
        }
        CHECK(ready == kStreamWritable);
        // The room is taken (fill_until_full's first write takes bytes) until there is none again, so only the reset
        // can end the wait below: with room left, a write could beat the reset to the socket (macOS: 49501507062).
        static_cast<void>(fill_until_full(pair));
    }
    // A reset is reported at once for the room the slot waits for, and named by the next write.
    pair.poller.close(1U, true);
    const Woken woken = wait_long(pair.poller, 0U, kStreamWritable);
    CHECK(woken.ready == kStreamWritable);
    CHECK(woken.spent < kPrompt);
    const u8 byte = 1U;
    const StreamResult result = pair.client->write(ConstSpan<u8>(&byte, 1U));
    CHECK(result.error != SocketError::None);
    CHECK(result.error != SocketError::Busy);
}

TEST_CASE("TcpPoller: a connection refused is reported, and named by connected()", "[net][tcp][poller]")
{
    Endpoint address;
    {
        Listening gone;
        address = gone.address;
    }
    CountingAllocator allocator;
    TcpPoller poller(allocator, kSlots, nullptr);
    REQUIRE(poller.ready());
    SocketError error = SocketError::None;
    REQUIRE(poller.connect(2U, address, IpAddress{}, error) != nullptr);
    REQUIRE(wait_for(poller, 2U, kStreamWritable) != 0U);
    SocketError answer = poller.connected(2U);
    for (usize turn = 0U; turn < 200U && answer == SocketError::Busy; ++turn)
    {
        StreamReady reports[kReports];
        static_cast<void>(poller.wait(Span<StreamReady>(reports, kReports), kWaitNs));
        answer = poller.connected(2U);
    }
    CHECK(answer == SocketError::Refused);
    poller.close(2U, true);
}

TEST_CASE("TcpPoller: its wait handle ends a loop's wait once a wait would report, what was left for later included, "
          "and no wait once all was taken",
          "[net][tcp][poller]")
{
    Listening net;
    TcpPoller poller(net.allocator, kSlots, &net.listener);
    REQUIRE(poller.ready());
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    SocketError error = SocketError::None;
    UdpSocket quiet = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    const SocketSet set(quiet);
    // One wait of an I/O loop's: on its sockets and on the poller's handle, asked right before it, then woken().
    const auto loop_wait = [&](u64 timeout_ns)
    {
        const u64 handle = poller.wait_handle();
        REQUIRE(handle != kNoWaitHandle);
        u32 ready = 0U;
        const bool woke = set.wait_readable(timeout_ns, ConstSpan<u64>(&handle, 1U), ready);
        CHECK(woke == (ready == 1U)); // the UDP socket stays quiet
        if (ready != 0U)
        {
            poller.woken();
        }
        return ready != 0U;
    };
    // What a wait that does not sleep reports for `token`.
    const auto take = [&](u32 token)
    {
        StreamReady reports[kReports];
        const usize count = poller.wait(Span<StreamReady>(reports, kReports), 0U);
        u8 ready = 0U;
        for (usize at = 0U; at < count; ++at)
        {
            ready = (reports[at].token == token) ? reports[at].ready : ready;
        }
        return ready;
    };

    CHECK_FALSE(loop_wait(kWaitNs)); // nothing to report: the wait runs to its time
    TcpSocket client = TcpSocket::connect(net.address, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(loop_wait(kLongWaitNs)); // a connection waits at the listener
    CHECK(take(kStreamListener) == kStreamReadable);
    StreamSocket* const server = poller.accept(0U, error);
    REQUIRE(server != nullptr);
    CHECK_FALSE(loop_wait(kWaitNs)); // taken: nothing ends a wait
    REQUIRE(client.wait(kStreamWritable, kLongWaitNs) != 0U);
    REQUIRE(client.connected() == SocketError::None);
    const u8 bytes[8] = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U};
    REQUIRE(client.write(ConstSpan<u8>(bytes, sizeof(bytes))).bytes == sizeof(bytes));
    REQUIRE(loop_wait(kLongWaitNs));
    CHECK(take(0U) == kStreamReadable);
    u8 half[4] = {};
    REQUIRE(server->read(Span<u8>(half, sizeof(half))).bytes == sizeof(half));
    // Half was read: what was left ends the next wait at once, and is reported.
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(loop_wait(kLongWaitNs));
    CHECK(std::chrono::steady_clock::now() - start < kPrompt);
    CHECK(take(0U) == kStreamReadable);
    REQUIRE(server->read(Span<u8>(half, sizeof(half))).bytes == sizeof(half));
    CHECK(half[3] == 8U);
    CHECK_FALSE(loop_wait(kWaitNs)); // all taken
    // Bytes that come while the loop sleeps: its wait may take what readied the handle (the poll set's event), and
    // woken() has the next wait look for them.
    std::thread late(
        [&]
        {
            std::this_thread::sleep_for(kLater);
            static_cast<void>(client.write(ConstSpan<u8>(bytes, 2U)));
        });
    const bool slept = loop_wait(kLongWaitNs);
    late.join();
    REQUIRE(slept);
    CHECK(take(0U) == kStreamReadable);
    REQUIRE(server->read(Span<u8>(half, sizeof(half))).bytes == 2U);
    CHECK_FALSE(loop_wait(kWaitNs));
    // The peer's end, while the slot reads: reported once, then read as the end.
    client.close();
    REQUIRE(loop_wait(kLongWaitNs));
    CHECK(take(0U) == kStreamReadable);
    CHECK(server->read(Span<u8>(half, sizeof(half))).ended);
    poller.interest(0U, 0U); // the end read, the slot asks for nothing more: no wait ends for it
    CHECK_FALSE(loop_wait(kWaitNs));
}

TEST_CASE("TcpPoller: the host keeps the ready set", "[net][tcp][poller]")
{
    Listening net;
    TcpPoller poller(net.allocator, kSlots, &net.listener);
    REQUIRE(poller.ready());
#if CRD_OS_WINDOWS
    // Socket notifications from build 20348, AFD's poll before; CRD_NET_STREAM_QUEUE=0 keeps the poll set (its CTest
    // arm).
    char value[4] = {};
    const bool off = crd::read_environment("CRD_NET_STREAM_QUEUE", value, sizeof(value)) == crd::EnvironmentRead::Set &&
                     std::strcmp(value, "0") == 0;
    CHECK(poller.queued() != off);
#else
    CHECK(poller.queued()); // epoll, kqueue
#endif
}

TEST_CASE("TcpPoller: a listener serves a second poller after the first ends with a connection unreported",
          "[net][tcp][poller]")
{
    Listening net;
    TcpSocket first_client;
    {
        TcpPoller first(net.allocator, kSlots, &net.listener);
        REQUIRE(first.ready());
        SocketError error = SocketError::None;
        first_client = TcpSocket::connect(net.address, TcpOptions{}, error);
        REQUIRE(error == SocketError::None);
        REQUIRE(wait_for(first, kStreamListener, kStreamReadable) == kStreamReadable);
    }
    TcpPoller second(net.allocator, kSlots, &net.listener);
    REQUIRE(second.ready());
    CHECK(wait_for(second, kStreamListener, kStreamReadable) == kStreamReadable);
    // Short waits too: what the first set noted on the listener must not keep the second from noting it.
    for (int turn = 0; turn < 3; ++turn)
    {
        CHECK(short_wait(second, kStreamListener) == kStreamReadable);
    }
    SocketError error = SocketError::None;
    REQUIRE(second.accept(0U, error) != nullptr);
    TcpSocket second_client = TcpSocket::connect(net.address, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    CHECK(wait_for(second, kStreamListener, kStreamReadable) == kStreamReadable);
    CHECK(second.accept(1U, error) != nullptr);
}

TEST_CASE("TcpPoller: what was ready on a closed slot is not reported for the socket that takes it",
          "[net][tcp][poller]")
{
    Accepted pair;
    const u8 byte = 5U;
    REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    SocketError error = SocketError::None;
    TcpSocket client = TcpSocket::connect(pair.net.address, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(wait_for(pair.poller, kStreamListener, kStreamReadable) == kStreamReadable);
    REQUIRE(wait_for(pair.poller, 1U, kStreamReadable) != 0U);
    // Its bytes never read, the slot's report may still wait in the host when the next socket takes it at once.
    pair.poller.close(1U, true);
    REQUIRE(pair.poller.accept(1U, error) != nullptr);
    for (usize turn = 0U; turn < 3U; ++turn)
    {
        StreamReady reports[kReports];
        const usize count = pair.poller.wait(Span<StreamReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            CHECK(reports[at].token != 1U);
        }
    }
}

TEST_CASE("TcpPoller: bytes for a slot reported writable on each wait are reported readable by the next",
          "[net][tcp][poller]")
{
    // A writable socket is reported at every wait; Windows' port may carry one report's events a take behind.
    Accepted pair;
    pair.poller.interest(1U, static_cast<u8>(kStreamReadable | kStreamWritable));
    REQUIRE(wait_for(pair.poller, 1U, kStreamWritable) != 0U);
    const u8 byte = 6U;
    REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    std::this_thread::sleep_for(kLater);
    u8 seen = 0U;
    for (usize turn = 0U; turn < 2U; ++turn)
    {
        StreamReady reports[kReports];
        const usize count = pair.poller.wait(Span<StreamReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            seen = static_cast<u8>(seen | ((reports[at].token == 1U) ? reports[at].ready : 0U));
        }
    }
    CHECK((seen & kStreamReadable) != 0U);
}

TEST_CASE("TcpPoller: a closed slot is reused and only reports its new socket", "[net][tcp][poller]")
{
    Accepted pair;
    const u8 byte = 5U;
    REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    REQUIRE(wait_for(pair.poller, 1U, kStreamReadable) != 0U);
    pair.poller.close(1U, true);
    SocketError error = SocketError::None;
    StreamSocket* const again = pair.poller.connect(1U, pair.net.address, IpAddress{}, error);
    REQUIRE(again != nullptr);
    CHECK(wait_for(pair.poller, 1U, kStreamWritable) != 0U);
    CHECK(pair.poller.connected(1U) == SocketError::None);
}

TEST_CASE("TcpPoller: a slot closed while it waits takes a new socket at once and reports that one's bytes",
          "[net][tcp][poller]")
{
    // On Windows before socket notifications, the closed socket's poll is still pending when the next one comes.
    Accepted pair;
    SocketError error = SocketError::None;
    TcpSocket client = TcpSocket::connect(pair.net.address, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(wait_for(pair.poller, kStreamListener, kStreamReadable) == kStreamReadable);
    pair.poller.close(1U, false);
    StreamSocket* const again = pair.poller.accept(1U, error);
    REQUIRE(again != nullptr);
    const u8 byte = 0x5AU;
    REQUIRE(client.write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    CHECK((wait_long(pair.poller, 1U, kStreamReadable).ready & kStreamReadable) != 0U);
    u8 read = 0U;
    CHECK(again->read(Span<u8>(&read, 1U)).bytes == 1U);
    CHECK(read == byte);
}

TEST_CASE("TcpPoller: a full report list starves nobody", "[net][tcp][poller]")
{
    Listening net;
    TcpPoller poller(net.allocator, 8U, &net.listener);
    REQUIRE(poller.ready());
    SocketError error = SocketError::None;
    StreamSocket* clients[3] = {};
    for (u32 index = 0U; index < 3U; ++index)
    {
        clients[index] = poller.connect(index, net.address, IpAddress{}, error);
        REQUIRE(clients[index] != nullptr);
        REQUIRE(wait_for(poller, index, kStreamWritable) != 0U);
        REQUIRE(poller.connected(index) == SocketError::None);
        poller.interest(index, kStreamReadable);
        REQUIRE(wait_for(poller, kStreamListener, kStreamReadable) != 0U);
        StreamSocket* const server = poller.accept(index + 4U, error);
        REQUIRE(server != nullptr);
        const u8 byte = 1U;
        REQUIRE(server->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    }
    bool seen[3] = {};
    for (usize turn = 0U; turn < 300U && !(seen[0] && seen[1] && seen[2]); ++turn)
    {
        StreamReady report;
        if (poller.wait(Span<StreamReady>(&report, 1U), kWaitNs) == 1U && report.token < 3U)
        {
            seen[report.token] = true;
        }
    }
    CHECK(seen[0]);
    CHECK(seen[1]);
    CHECK(seen[2]);
}

TEST_CASE("TcpPoller: short waits report what is still ready and what a new interest meets", "[net][tcp][poller]")
{
    // On Windows' poll set a socket sets the event once and again only after the call that takes it, so each short
    // wait after the first (whose look the long setup waits leave owed) depends on the look the set owes.
    Accepted pair;
    const u8 byte = 3U;
    u8 sink[4] = {};
    SECTION("bytes left unread")
    {
        REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
        REQUIRE(wait_for(pair.poller, 1U, kStreamReadable) == kStreamReadable);
        for (int turn = 0; turn < 3; ++turn)
        {
            CHECK(short_wait(pair.poller, 1U) == kStreamReadable);
        }
    }
    SECTION("a read that leaves bytes, then one that takes the last")
    {
        const u8 two[2] = {1U, 2U};
        REQUIRE(pair.client->write(ConstSpan<u8>(two, 2U)).bytes == 2U);
        REQUIRE(wait_for(pair.poller, 1U, kStreamReadable) == kStreamReadable);
        CHECK(short_wait(pair.poller, 1U) == kStreamReadable);
        REQUIRE(pair.server->read(Span<u8>(sink, 1U)).bytes == 1U);
        CHECK(short_wait(pair.poller, 1U) == kStreamReadable);
        CHECK(short_wait(pair.poller, 1U) == kStreamReadable);
        REQUIRE(pair.server->read(Span<u8>(sink, 4U)).bytes == 1U);
        CHECK(short_wait(pair.poller, 1U) == 0U);
    }
    SECTION("an interest the socket meets already")
    {
        CHECK(short_wait(pair.poller, 1U) == 0U);
        pair.poller.interest(1U, kStreamReadable | kStreamWritable);
        CHECK(short_wait(pair.poller, 1U) == kStreamWritable);
        CHECK(short_wait(pair.poller, 1U) == kStreamWritable);
        pair.poller.interest(1U, kStreamReadable);
        CHECK(short_wait(pair.poller, 1U) == 0U);
    }
    SECTION("the peer's end, before and after its bytes are read")
    {
        REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
        pair.poller.close(0U, false);
        std::this_thread::sleep_for(kLater);
        for (int turn = 0; turn < 2; ++turn)
        {
            CHECK((short_wait(pair.poller, 1U) & kStreamReadable) != 0U);
        }
        REQUIRE(pair.server->read(Span<u8>(sink, 4U)).bytes == 1U);
        for (int turn = 0; turn < 2; ++turn)
        {
            CHECK((short_wait(pair.poller, 1U) & kStreamReadable) != 0U);
        }
        CHECK(pair.server->read(Span<u8>(sink, 4U)).ended);
        for (int turn = 0; turn < 2; ++turn)
        {
            CHECK((short_wait(pair.poller, 1U) & kStreamReadable) != 0U);
        }
    }
    SECTION("a reset, before and after it is read")
    {
        pair.poller.close(0U, true);
        std::this_thread::sleep_for(kLater);
        for (int turn = 0; turn < 2; ++turn)
        {
            CHECK((short_wait(pair.poller, 1U) & kStreamReadable) != 0U);
        }
        CHECK(pair.server->read(Span<u8>(sink, 4U)).error == SocketError::Reset);
        for (int turn = 0; turn < 2; ++turn)
        {
            CHECK((short_wait(pair.poller, 1U) & kStreamReadable) != 0U);
        }
    }
    SECTION("a socket watched again with an interest it meets, which no look saw")
    {
        pair.poller.interest(1U, 0U);
        CHECK(short_wait(pair.poller, 1U) == 0U);
        pair.poller.interest(1U, kStreamWritable);
        CHECK(short_wait(pair.poller, 1U) == kStreamWritable);
        CHECK(short_wait(pair.poller, 1U) == kStreamWritable);
    }
    SECTION("a connection made under short waits only")
    {
        SocketError error = SocketError::None;
        REQUIRE(pair.poller.connect(2U, pair.net.address, IpAddress{}, error) != nullptr);
        u8 ready = 0U;
        for (int turn = 0; turn < 500 && ready == 0U; ++turn)
        {
            ready = short_wait(pair.poller, 2U);
        }
        CHECK(ready == kStreamWritable);
        CHECK(short_wait(pair.poller, 2U) == kStreamWritable);
    }
    SECTION("a paused slot's bytes, seen once it resumes")
    {
        pair.poller.interest(1U, 0U);
        REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
        const auto start = std::chrono::steady_clock::now();
        CHECK(short_wait(pair.poller, 1U) == 0U);
        CHECK(std::chrono::steady_clock::now() - start >=
              std::chrono::nanoseconds(kShortWaitNs) - std::chrono::microseconds(250));
        CHECK(short_wait(pair.poller, 1U) == 0U);
        pair.poller.interest(1U, kStreamReadable);
        CHECK(short_wait(pair.poller, 1U) == kStreamReadable);
        CHECK(short_wait(pair.poller, 1U) == kStreamReadable);
    }
    SECTION("what a full report left out, after the reported one is read")
    {
        REQUIRE(pair.client->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
        REQUIRE(pair.server->write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
        REQUIRE(wait_for(pair.poller, 0U, kStreamReadable) == kStreamReadable);
        REQUIRE(wait_for(pair.poller, 1U, kStreamReadable) == kStreamReadable);
        CHECK(short_wait(pair.poller, 0U) == kStreamReadable);
        StreamReady report;
        REQUIRE(pair.poller.wait(Span<StreamReady>(&report, 1U), kShortWaitNs) == 1U);
        StreamSocket* const reported = (report.token == 0U) ? pair.client : pair.server;
        REQUIRE(reported->read(Span<u8>(sink, 4U)).bytes == 1U);
        const u32 other = (report.token == 0U) ? 1U : 0U;
        CHECK(short_wait(pair.poller, other, 1U) == kStreamReadable);
        CHECK(short_wait(pair.poller, other, 1U) == kStreamReadable);
    }
}

TEST_CASE("TcpPoller: short waits report a listener's connections until the last is accepted, and a reused slot",
          "[net][tcp][poller]")
{
    Accepted pair;
    SocketError error = SocketError::None;
    TcpSocket first = TcpSocket::connect(pair.net.address, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    TcpSocket second = TcpSocket::connect(pair.net.address, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(wait_for(pair.poller, kStreamListener, kStreamReadable) == kStreamReadable);
    const auto both_waiting = std::chrono::steady_clock::now() + kPrompt;
    while (std::chrono::steady_clock::now() < both_waiting &&
           (first.connected() == SocketError::Busy || second.connected() == SocketError::Busy))
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(short_wait(pair.poller, kStreamListener) == kStreamReadable);
    CHECK(short_wait(pair.poller, kStreamListener) == kStreamReadable);
    REQUIRE(pair.poller.accept(2U, error) != nullptr);
    REQUIRE(wait_for(pair.poller, kStreamListener, kStreamReadable) == kStreamReadable);
    CHECK(short_wait(pair.poller, kStreamListener) == kStreamReadable);
    CHECK(short_wait(pair.poller, kStreamListener) == kStreamReadable);
    REQUIRE(pair.poller.accept(3U, error) != nullptr);
    CHECK(short_wait(pair.poller, kStreamListener) == 0U);

    // The slot a closed socket leaves takes a connection whose bytes wait before it is watched.
    pair.poller.close(2U, false);
    TcpSocket third = TcpSocket::connect(pair.net.address, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(wait_for(pair.poller, kStreamListener, kStreamReadable) == kStreamReadable);
    const u8 byte = 5U;
    const auto sent_by = std::chrono::steady_clock::now() + kPrompt;
    while (std::chrono::steady_clock::now() < sent_by && third.write(ConstSpan<u8>(&byte, 1U)).bytes == 0U)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::this_thread::sleep_for(kLater);
    REQUIRE(pair.poller.accept(2U, error) != nullptr);
    CHECK(short_wait(pair.poller, 2U) == kStreamReadable);
    CHECK(short_wait(pair.poller, 2U) == kStreamReadable);
}

// ---- The heap ----

TEST_CASE("DeadlineHeap: holds to a model under random schedules", "[net][deadline-heap]")
{
    CountingAllocator allocator;
    constexpr u32 capacity = 64U;
    DeadlineHeap heap(allocator);
    REQUIRE(heap.init(capacity));
    CHECK_FALSE(heap.init(capacity));
    u64 model[capacity];
    for (u64& due : model)
    {
        due = kNeverNs;
    }
    std::mt19937 random(77U);
    for (usize step = 0U; step < 20000U; ++step)
    {
        const u32 index = static_cast<u32>(random() % capacity);
        const u32 action = random() % 8U;
        if (action < 5U)
        {
            const u64 due = random() % 1000U;
            heap.schedule(index, due);
            model[index] = due;
        }
        else if (action < 7U)
        {
            heap.unschedule(index);
            model[index] = kNeverNs;
        }
        else
        {
            const u64 now = random() % 1000U;
            u32 out[capacity];
            const u32 taken = heap.take_due(now, Span<u32>(out, capacity));
            for (u32 at = 0U; at < taken; ++at)
            {
                REQUIRE(model[out[at]] <= now);
                model[out[at]] = kNeverNs;
            }
            for (const u64 due : model)
            {
                REQUIRE((due == kNeverNs || due > now));
            }
        }
        u64 earliest = kNeverNs;
        u32 size = 0U;
        for (const u64 due : model)
        {
            earliest = (due < earliest) ? due : earliest;
            size += (due != kNeverNs) ? 1U : 0U;
        }
        REQUIRE(heap.next_due() == earliest);
        REQUIRE(heap.size() == size);
    }
}

TEST_CASE("DeadlineHeap: refusals hold nothing, and a take stops at its room", "[net][deadline-heap]")
{
    {
        CountingAllocator allocator;
        DeadlineHeap heap(allocator);
        CHECK_FALSE(heap.init(0U));
        allocator.refuse_after(1U);
        CHECK_FALSE(heap.init(4U));
    }
    CountingAllocator allocator;
    DeadlineHeap heap(allocator);
    REQUIRE(heap.init(4U));
    CHECK(heap.next_due() == kNeverNs);
    heap.schedule(0U, 5U);
    heap.schedule(1U, 3U);
    heap.schedule(2U, 4U);
    heap.schedule(1U, 9U); // moved later
    heap.unschedule(3U);   // absent
    u32 out[1];
    CHECK(heap.take_due(10U, Span<u32>(out, 1U)) == 1U);
    CHECK(out[0] == 2U);
    CHECK(heap.size() == 2U);
    CHECK(heap.take_due(1U, Span<u32>(out, 1U)) == 0U);
}
