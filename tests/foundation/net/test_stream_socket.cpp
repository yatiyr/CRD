// crd-net -- byte-stream sockets on the host's loopback (4.2a; docs/design/network-foundation.md#stream-sockets).

#include "fine_wait_fixture.hpp"

#include <crd/containers/array.hpp>
#include <crd/net/stream_socket.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <thread>

#if CRD_OS_WINDOWS
#include <crd/core/environment.hpp>

#include <cstring>
#endif

namespace
{
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::Endpoint;
using crd::net::IpAddress;
using crd::net::kStreamReadable;
using crd::net::kStreamWritable;
using crd::net::SocketError;
using crd::net::StreamResult;
using crd::net::TcpListener;
using crd::net::TcpListenOptions;
using crd::net::TcpOptions;
using crd::net::TcpSocket;

constexpr u64 kPatience = 5000000000U;

struct Connected
{
    TcpListener listener;
    TcpSocket client;
    TcpSocket server;

    explicit Connected(const IpAddress& address = IpAddress::v4_loopback(), bool dual_stack = true,
                       const Endpoint* peer = nullptr)
    {
        SocketError error = SocketError::None;
        TcpListenOptions options;
        options.bind.address = address;
        options.dual_stack = dual_stack;
        listener = TcpListener::open(options, error);
        REQUIRE(error == SocketError::None);
        Endpoint to = listener.local_endpoint();
        if (peer != nullptr)
        {
            to.address = peer->address;
        }
        client = TcpSocket::connect(to, TcpOptions{}, error);
        REQUIRE(error == SocketError::None);
        REQUIRE(listener.wait_readable(kPatience));
        server = listener.accept(error);
        REQUIRE(error == SocketError::None);
        REQUIRE(client.wait(kStreamWritable, kPatience) != 0U);
        REQUIRE(client.connected() == SocketError::None);
    }
};

StreamResult read_some(TcpSocket& socket, Span<u8> out)
{
    REQUIRE(socket.wait(kStreamReadable, kPatience) != 0U);
    return socket.read(out);
}

TEST_CASE("a TCP connection reports both ends and carries bytes each way", "[net][tcp]")
{
    Connected pair;
    CHECK(pair.client.peer_endpoint() == pair.listener.local_endpoint());
    CHECK(pair.server.peer_endpoint() == pair.client.local_endpoint());
    CHECK(pair.server.local_endpoint() == pair.listener.local_endpoint());

    const u8 ping[] = {1U, 2U, 3U};
    const StreamResult sent = pair.client.write(ConstSpan<u8>(ping));
    REQUIRE(sent.error == SocketError::None);
    REQUIRE(sent.bytes == sizeof(ping));
    u8 out[16] = {};
    const StreamResult got = read_some(pair.server, Span<u8>(out));
    REQUIRE(got.bytes == sizeof(ping));
    CHECK(out[2] == 3U);
    CHECK_FALSE(got.ended);

    const StreamResult back = pair.server.write(ConstSpan<u8>(ping, 1U));
    CHECK(back.bytes == 1U);
    CHECK(read_some(pair.client, Span<u8>(out)).bytes == 1U);
}

TEST_CASE("a TCP read with nothing waiting is Busy, and a wait for it times out", "[net][tcp]")
{
    Connected pair;
    u8 out[4];
    const StreamResult got = pair.client.read(Span<u8>(out));
    CHECK(got.bytes == 0U);
    CHECK(got.error == SocketError::Busy);
    CHECK_FALSE(got.ended);
    CHECK(pair.client.wait(kStreamReadable, 1000000U) == 0U);
    CHECK(pair.client.read(Span<u8>{}).error == SocketError::None);
    CHECK(pair.client.wait(kStreamWritable, kPatience) == kStreamWritable);
}

TEST_CASE("a TCP write past the host's buffers is Busy, and every byte arrives in order", "[net][tcp]")
{
    SocketError error = SocketError::None;
    TcpListenOptions options;
    options.bind.address = IpAddress::v4_loopback();
    options.connection.receive_buffer_bytes = 16384U;
    options.connection.send_buffer_bytes = 16384U;
    TcpListener listener = TcpListener::open(options, error);
    REQUIRE(error == SocketError::None);
    TcpOptions tight;
    tight.send_buffer_bytes = 16384U;
    tight.receive_buffer_bytes = 16384U;
    TcpSocket client = TcpSocket::connect(listener.local_endpoint(), tight, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(listener.wait_readable(kPatience));
    TcpSocket server = listener.accept(error);
    REQUIRE(error == SocketError::None);
    REQUIRE(client.wait(kStreamWritable, kPatience) != 0U);
    REQUIRE(client.connected() == SocketError::None);

    crd::containers::Array<u8> pattern;
    pattern.resize(64U * 1024U);
    for (usize at = 0U; at < pattern.size(); ++at)
    {
        pattern[at] = static_cast<u8>(at * 13U);
    }
    usize offered = 0U;
    bool busy = false;
    for (usize turn = 0U; turn < 2000U && !busy; ++turn)
    {
        const usize at = offered % pattern.size(); // a partial write is followed from where it stopped
        const StreamResult sent = client.write(ConstSpan<u8>(pattern.data() + at, pattern.size() - at));
        offered += sent.bytes;
        busy = sent.error == SocketError::Busy;
        REQUIRE((sent.error == SocketError::None || busy));
    }
    REQUIRE(busy);
    REQUIRE(client.shutdown_send() == SocketError::None);

    crd::containers::Array<u8> in;
    in.resize(pattern.size());
    usize received = 0U;
    for (;;)
    {
        const StreamResult got = read_some(server, Span<u8>(in.data(), in.size()));
        REQUIRE((got.error == SocketError::None || got.error == SocketError::Busy));
        for (usize at = 0U; at < got.bytes; ++at)
        {
            REQUIRE(in[at] == pattern[(received + at) % pattern.size()]);
        }
        received += got.bytes;
        if (got.ended)
        {
            break;
        }
    }
    CHECK(received == offered);
}

TEST_CASE("a TCP connection asking for buffers past the host's limit opens with the host's most", "[net][tcp]")
{
    // u32's largest is asked as INT_MAX and capped at the host's limit (or halved until taken on BSD and macOS).
    SocketError error = SocketError::None;
    TcpListenOptions options;
    options.bind.address = IpAddress::v4_loopback();
    options.connection.receive_buffer_bytes = ~u32{0};
    options.connection.send_buffer_bytes = ~u32{0};
    TcpListener listener = TcpListener::open(options, error);
    REQUIRE(error == SocketError::None);
    TcpSocket client = TcpSocket::connect(listener.local_endpoint(), options.connection, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(listener.wait_readable(kPatience));
    TcpSocket server = listener.accept(error);
    REQUIRE(error == SocketError::None);
    REQUIRE(client.wait(kStreamWritable, kPatience) != 0U);
    REQUIRE(client.connected() == SocketError::None);
    const u8 sent[] = {1U, 2U, 3U};
    REQUIRE(client.write(ConstSpan<u8>(sent, sizeof(sent))).bytes == sizeof(sent));
    u8 received[sizeof(sent)] = {};
    CHECK(read_some(server, Span<u8>(received, sizeof(received))).bytes == sizeof(sent));
}

TEST_CASE("a TCP peer's shutdown is a clean end, and the other direction stays open", "[net][tcp]")
{
    Connected pair;
    const u8 byte = 7U;
    REQUIRE(pair.client.write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    REQUIRE(pair.client.shutdown_send() == SocketError::None);
    u8 out[4];
    REQUIRE(read_some(pair.server, Span<u8>(out)).bytes == 1U);
    const StreamResult end = read_some(pair.server, Span<u8>(out));
    CHECK(end.ended);
    CHECK(end.bytes == 0U);
    CHECK(end.error == SocketError::None);
    REQUIRE(pair.server.write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
    CHECK(read_some(pair.client, Span<u8>(out)).bytes == 1U);
}

TEST_CASE("a TCP peer that aborts is a Reset, and no write raises a signal", "[net][tcp]")
{
    Connected pair;
    pair.client.abort();
    CHECK_FALSE(pair.client.is_open());
    u8 out[4];
    const StreamResult read = read_some(pair.server, Span<u8>(out));
    CHECK(read.error == SocketError::Reset);
    CHECK_FALSE(read.ended);
    const u8 byte = 1U;
    const StreamResult write = pair.server.write(ConstSpan<u8>(&byte, 1U));
    CHECK((write.error == SocketError::Reset));
}

TEST_CASE("a TCP connection to a closed port is Refused", "[net][tcp]")
{
    SocketError error = SocketError::None;
    TcpListenOptions options;
    options.bind.address = IpAddress::v4_loopback();
    Endpoint unused;
    {
        TcpListener listener = TcpListener::open(options, error);
        REQUIRE(error == SocketError::None);
        unused = listener.local_endpoint();
    }
    TcpSocket socket = TcpSocket::connect(unused, TcpOptions{}, error);
    if (error == SocketError::None)
    {
        CHECK(socket.is_open());
        CHECK(socket.wait(kStreamWritable, kPatience) != 0U);
        error = socket.connected();
    }
    CHECK(error == SocketError::Refused);
}

TEST_CASE("a TCP connection leaves from the host address it is given, and refuses one of the other family or not the "
          "host's",
          "[net][tcp]")
{
    SocketError error = SocketError::None;
    TcpListenOptions options;
    options.bind.address = IpAddress::v4_any(); // every loopback address reaches it
    TcpListener listener = TcpListener::open(options, error);
    REQUIRE(error == SocketError::None);
    Endpoint to{IpAddress::v4_loopback(), listener.local_endpoint().port};
    // Linux and Windows answer on all of 127.0.0.0/8, so an address the host would not choose itself shows the bind;
    // macOS configures 127.0.0.1 alone.
    const IpAddress from = (CRD_OS_MAC != 0) ? IpAddress::v4_loopback() : IpAddress::v4(127U, 0U, 0U, 2U);
    TcpSocket client = TcpSocket::connect(to, from, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(listener.wait_readable(kPatience));
    TcpSocket server = listener.accept(error);
    REQUIRE(error == SocketError::None);
    REQUIRE(client.wait(kStreamWritable, kPatience) != 0U);
    REQUIRE(client.connected() == SocketError::None);
    CHECK(client.local_endpoint().address == from);
    CHECK(client.local_endpoint().port != 0U);
    CHECK(server.peer_endpoint() == client.local_endpoint());

    // A second connection from the same address to the same peer takes a port of its own.
    TcpSocket second = TcpSocket::connect(to, from, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(second.wait(kStreamWritable, kPatience) != 0U);
    REQUIRE(second.connected() == SocketError::None);
    CHECK(second.local_endpoint().address == from);
    CHECK(second.local_endpoint().port != client.local_endpoint().port);

    // An IPv6 address for an IPv4 peer, and an address that is no host's (TEST-NET-1, RFC 5737).
    TcpSocket mismatched = TcpSocket::connect(to, IpAddress::v6_loopback(), TcpOptions{}, error);
    CHECK(error == SocketError::FamilyMismatch);
    CHECK(!mismatched.is_open());
    TcpSocket foreign = TcpSocket::connect(to, IpAddress::v4(192U, 0U, 2U, 1U), TcpOptions{}, error);
    CHECK(error == SocketError::AddressUnavailable);
    CHECK(!foreign.is_open());

    // An IPv6 base: from ::1 to an IPv6 listener, and an IPv4 address for it.
    TcpListenOptions six;
    six.bind.address = IpAddress::v6_loopback();
    six.dual_stack = false;
    TcpListener listener6 = TcpListener::open(six, error);
    REQUIRE(error == SocketError::None);
    const Endpoint to6 = listener6.local_endpoint();
    TcpSocket client6 = TcpSocket::connect(to6, IpAddress::v6_loopback(), TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    REQUIRE(client6.wait(kStreamWritable, kPatience) != 0U);
    REQUIRE(client6.connected() == SocketError::None);
    CHECK(client6.local_endpoint().address == IpAddress::v6_loopback());
    REQUIRE(listener6.wait_readable(kPatience));
    TcpSocket server6 = listener6.accept(error);
    REQUIRE(error == SocketError::None);
    CHECK(server6.peer_endpoint() == client6.local_endpoint());
    TcpSocket crossed = TcpSocket::connect(to6, IpAddress::v4_loopback(), TcpOptions{}, error);
    CHECK(error == SocketError::FamilyMismatch);
    CHECK(!crossed.is_open());
}

TEST_CASE("a TCP listener holds its port and accepts Busy with none waiting", "[net][tcp]")
{
    SocketError error = SocketError::None;
    TcpListenOptions options;
    options.bind.address = IpAddress::v4_loopback();
    TcpListener listener = TcpListener::open(options, error);
    REQUIRE(error == SocketError::None);
    CHECK(listener.local_endpoint().port != 0U);

    TcpListenOptions same;
    same.bind = listener.local_endpoint();
    TcpListener second = TcpListener::open(same, error);
    CHECK(error == SocketError::AddressInUse);
    CHECK_FALSE(second.is_open());

    TcpSocket none = listener.accept(error);
    CHECK(error == SocketError::Busy);
    CHECK_FALSE(none.is_open());
    CHECK_FALSE(listener.wait_readable(1000000U));
}

TEST_CASE("a TCP listener's port comes back after its connections close", "[net][tcp]")
{
    Endpoint port;
    {
        Connected pair;
        port = pair.listener.local_endpoint();
        pair.server.close(); // the server closes first: its side holds TIME_WAIT
        u8 out[4];
        CHECK(read_some(pair.client, Span<u8>(out)).ended);
        pair.client.close();
    }
    SocketError error = SocketError::None;
    TcpListenOptions options;
    options.bind = port;
    TcpListener again = TcpListener::open(options, error);
    CHECK(error == SocketError::None);
    CHECK(again.is_open());
}

TEST_CASE("a dual-stack TCP listener reports an IPv4 peer as IPv4", "[net][tcp]")
{
    SocketError error = SocketError::None;
    TcpListenOptions probe;
    probe.bind.address = IpAddress::v6_loopback();
    const TcpListener usable = TcpListener::open(probe, error);
    if (error == SocketError::FamilyUnsupported || error == SocketError::AddressUnavailable)
    {
        SKIP("this host has no IPv6");
    }
    REQUIRE(error == SocketError::None);

    const Endpoint v4{IpAddress::v4_loopback(), 0U};
    Connected pair(IpAddress::v6_any(), true, &v4);
    CHECK(pair.server.peer_endpoint().address == IpAddress::v4_loopback());
    CHECK(pair.server.local_endpoint().address == IpAddress::v4_loopback());
    CHECK(pair.client.peer_endpoint().address == IpAddress::v4_loopback());
}

// Far shorter than kPatience: a wait that slept through its socket's change ends only at kPatience.
constexpr auto kPrompt = std::chrono::milliseconds(1000);
// What a thread does before it changes a socket under a wait, so the wait is asleep by then.
constexpr auto kLater = std::chrono::milliseconds(20);

// How long `wait` (a socket's or a listener's, on nothing that holds) took.
template <typename Wait> std::chrono::steady_clock::duration timed(Wait wait)
{
    const auto start = std::chrono::steady_clock::now();
    wait();
    return std::chrono::steady_clock::now() - start;
}

TEST_CASE("a TCP wait finer than a millisecond ends within one", "[net][tcp]")
{
    // WSAPoll() waits whole milliseconds to the timer tick, ending some waits early (a 300 us wait took 1.5 ms), and
    // macOS's poll() whole milliseconds: Linux waits in ppoll(), Windows on AFD's poll beside the thread's
    // high-resolution timer, macOS on a kqueue beside its uncoalesced timer (NOTE_CRITICAL). No wait ends early, and
    // the 16th shortest of 64 ends within the host timer's own 16th shortest of 64 interleaved waits and the wait's
    // work, and within a millisecond unless the host's timer took one (busy host): a socket's wait for bytes and a
    // listener's for a connection.
    constexpr u64 fine_ns = 300'000U;
    // The wait times itself on TickClock, these checks on steady_clock: the two may differ by a few microseconds.
    constexpr auto clock_floor = std::chrono::microseconds(250);
#if CRD_OS_WINDOWS
    // CRD_NET_STREAM_QUEUE=0 keeps the wait in WSAPoll() (the operator's way back): there no wait ends early.
    char value[4] = {};
    const bool polled =
        crd::read_environment("CRD_NET_STREAM_QUEUE", value, sizeof(value)) == crd::EnvironmentRead::Set &&
        std::strcmp(value, "0") == 0;
#else
    constexpr bool polled = false;
#endif
    Connected pair;
    crd::net::testing::HostTimer timer;
    constexpr usize rounds = 64U;
    constexpr usize quarter = rounds / 4U - 1U; // the 16th shortest's place
    crd::net::testing::FineSpan socket_spans[rounds] = {};
    crd::net::testing::FineSpan listener_spans[rounds] = {};
    crd::net::testing::FineSpan host[rounds] = {};
    for (usize round = 0U; round < rounds; ++round)
    {
        // The host's timer waits beside the socket's and the listener's waits, before them in even rounds and after
        // them in odd ones.
        const bool host_first = (round & 1U) == 0U;
        host[round] = host_first ? timer.wait(fine_ns) : crd::net::testing::FineSpan::zero();
        socket_spans[round] = timed([&] { CHECK(pair.client.wait(kStreamReadable, fine_ns) == 0U); });
        listener_spans[round] = timed([&] { CHECK_FALSE(pair.listener.wait_readable(fine_ns)); });
        CHECK(socket_spans[round] >= clock_floor);
        CHECK(listener_spans[round] >= clock_floor);
        host[round] = host_first ? host[round] : timer.wait(fine_ns);
    }
    std::nth_element(socket_spans, socket_spans + quarter, socket_spans + rounds);
    std::nth_element(listener_spans, listener_spans + quarter, listener_spans + rounds);
    std::nth_element(host, host + quarter, host + rounds);
    INFO("the host timer's 16th shortest " << std::chrono::nanoseconds(host[quarter]).count() << " ns, the socket's "
                                           << std::chrono::nanoseconds(socket_spans[quarter]).count()
                                           << " ns, the listener's "
                                           << std::chrono::nanoseconds(listener_spans[quarter]).count() << " ns");
    if (!polled)
    {
        CHECK(socket_spans[quarter] < crd::net::testing::fine_wait_bound(host[quarter], fine_ns));
        CHECK(listener_spans[quarter] < crd::net::testing::fine_wait_bound(host[quarter], fine_ns));
    }
}

TEST_CASE("a TCP wait wakes for bytes, a connection and room that come while it waits", "[net][tcp]")
{
    // Each change comes after the wait has slept (kLater), so only the wake can end it before kPatience.
    SECTION("bytes")
    {
        Connected pair;
        std::thread writer(
            [&]
            {
                std::this_thread::sleep_for(kLater);
                const u8 byte = 3U;
                static_cast<void>(pair.client.write(ConstSpan<u8>(&byte, 1U)));
            });
        u8 ready = 0U;
        const auto spent = timed([&] { ready = pair.server.wait(kStreamReadable, kPatience); });
        writer.join();
        CHECK(ready == kStreamReadable);
        CHECK(spent < kPrompt);
    }
    SECTION("a connection")
    {
        SocketError error = SocketError::None;
        TcpListenOptions options;
        options.bind.address = IpAddress::v4_loopback();
        TcpListener listener = TcpListener::open(options, error);
        REQUIRE(error == SocketError::None);
        TcpSocket client;
        std::thread connector(
            [&]
            {
                std::this_thread::sleep_for(kLater);
                SocketError connected = SocketError::None;
                client = TcpSocket::connect(listener.local_endpoint(), TcpOptions{}, connected);
            });
        bool waiting = false;
        const auto spent = timed([&] { waiting = listener.wait_readable(kPatience); });
        connector.join();
        CHECK(client.is_open());
        CHECK(waiting);
        CHECK(spent < kPrompt);
        static_cast<void>(listener.accept(error));
        CHECK(error == SocketError::None);
    }
    SECTION("room")
    {
        Connected pair;
        crd::containers::Array<u8> bytes;
        bytes.resize(64U * 1024U, u8{9U});
        usize total = 0U;
        for (usize turn = 0U; turn < 4096U; ++turn)
        {
            const StreamResult sent = pair.client.write(ConstSpan<u8>(bytes.data(), bytes.size()));
            total += sent.bytes;
            if (sent.bytes < bytes.size())
            {
                break;
            }
        }
        REQUIRE(total != 0U);
        std::thread drainer(
            [&]
            {
                std::this_thread::sleep_for(kLater);
                crd::containers::Array<u8> sink;
                sink.resize(256U * 1024U, u8{0U});
                const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                for (usize drained = 0U; drained < total && std::chrono::steady_clock::now() < give_up;)
                {
                    const StreamResult got = pair.server.read(Span<u8>(sink.data(), sink.size()));
                    drained += got.bytes;
                    if (got.bytes == 0U)
                    {
                        std::this_thread::yield();
                    }
                }
            });
        u8 ready = 0U;
        const auto spent = timed([&] { ready = pair.client.wait(kStreamWritable, kPatience); });
        drainer.join();
        CHECK(ready == kStreamWritable);
        CHECK(spent < kPrompt);
    }
}

TEST_CASE("a TCP wait reports at once what already holds: room, bytes a read left, the peer's end and a reset",
          "[net][tcp]")
{
    Connected pair;
    u8 ready = 0U;
    CHECK(timed([&] { ready = pair.client.wait(kStreamReadable | kStreamWritable, kPatience); }) < kPrompt);
    CHECK(ready == kStreamWritable);
    const u8 sent[3] = {1U, 2U, 3U};
    REQUIRE(pair.client.write(ConstSpan<u8>(sent, 3U)).bytes == 3U);
    u8 out[1];
    REQUIRE(read_some(pair.server, Span<u8>(out)).bytes == 1U); // two bytes stay
    CHECK(timed([&] { ready = pair.server.wait(kStreamReadable, kPatience); }) < kPrompt);
    CHECK(ready == kStreamReadable);
    REQUIRE(pair.client.shutdown_send() == SocketError::None);
    u8 rest[4];
    REQUIRE(read_some(pair.server, Span<u8>(rest)).bytes == 2U);
    CHECK(timed([&] { ready = pair.server.wait(kStreamReadable, kPatience); }) < kPrompt);
    CHECK(ready == kStreamReadable); // the peer's end: the next read reports it
    CHECK(pair.server.read(Span<u8>(rest)).ended);
    Connected reset;
    reset.client.abort();
    CHECK(timed([&] { ready = reset.server.wait(kStreamReadable, kPatience); }) < kPrompt);
    CHECK(ready == kStreamReadable);
    CHECK(reset.server.read(Span<u8>(rest)).error == SocketError::Reset);
}

TEST_CASE("a TCP wait for room alone outlasts the peer's end and ends at its reset", "[net][tcp]")
{
    // Windows reports the end as a hang-up whatever a wait asks: AFD's poll is asked for it by a reader alone, and the
    // poll set's arm waits for room in select().
    constexpr u64 wait_ns = 20'000'000U;
    constexpr auto clock_floor = std::chrono::microseconds(250);
    Connected pair;
    // The end comes before the socket is filled: its segment may open the peer's window, which is room.
    REQUIRE(pair.server.shutdown_send() == SocketError::None);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    u8 bytes[16384] = {};
    // Written until a write takes less than it was handed and a wait for room alone reports nothing; what it took.
    const auto fill = [&pair, &bytes]
    {
        usize total = 0U;
        bool full = false;
        for (usize turn = 0U; turn < 4096U && !full; ++turn)
        {
            usize took = sizeof(bytes);
            while (took == sizeof(bytes))
            {
                took = pair.client.write(ConstSpan<u8>(bytes, sizeof(bytes))).bytes;
                total += took;
            }
            full = pair.client.wait(kStreamWritable, 2'000'000U) == 0U;
        }
        REQUIRE(full);
        return total;
    };
    REQUIRE(fill() != 0U);
    // Three waits that report nothing, each to its time, and one asleep, never round the host's look again and again.
    // A host may open room while the peer reads nothing (macOS's send autosizing: 49501507062), so a wait that
    // reports must be for room a write takes, filled again, never the end, which a full socket could not write past.
    u8 ready = 0U;
    usize quiet_waits = 0U;
    for (usize turn = 0U; turn < 64U && quiet_waits < 3U; ++turn)
    {
        const auto spent = timed([&] { ready = pair.client.wait(kStreamWritable, wait_ns); });
        if (ready != 0U)
        {
            REQUIRE(fill() != 0U);
            continue;
        }
        CHECK(spent >= std::chrono::nanoseconds(wait_ns) - clock_floor);
        ++quiet_waits;
    }
    CHECK(quiet_waits == 3U);
    constexpr u64 sleep_ns = 200'000'000U;
    bool slept = false;
    for (usize turn = 0U; turn < 16U && !slept; ++turn)
    {
        const u64 cpu = crd::net::testing::thread_cpu_ns();
        if (pair.client.wait(kStreamWritable, sleep_ns) != 0U)
        {
            REQUIRE(fill() != 0U);
            continue;
        }
        CHECK(crd::net::testing::thread_cpu_ns() - cpu < sleep_ns / 2U);
        slept = true;
    }
    CHECK(slept);
    CHECK(timed([&] { ready = pair.client.wait(kStreamReadable | kStreamWritable, kPatience); }) < kPrompt);
    CHECK((ready & kStreamReadable) != 0U);
    // Room after the end ends the wait at once: the peer reads everything.
    static u8 sink[65536];
    const auto drained = std::chrono::steady_clock::now();
    ready = 0U;
    while (ready == 0U && std::chrono::steady_clock::now() - drained < kPrompt)
    {
        while (pair.server.read(Span<u8>(sink, sizeof(sink))).bytes != 0U)
        {
        }
        ready = pair.client.wait(kStreamWritable, wait_ns);
    }
    CHECK(ready == kStreamWritable);
    // The room is taken until there is none again, so only the reset can end the wait below: with room left, a write
    // could beat the reset to the socket (macOS: 49501507062).
    CHECK(fill() != 0U);
    pair.server.abort();
    CHECK(timed([&] { ready = pair.client.wait(kStreamWritable, kPatience); }) < kPrompt);
    CHECK(ready == kStreamWritable);
    const StreamResult result = pair.client.write(ConstSpan<u8>(bytes, 1U));
    CHECK(result.error != SocketError::None);
    CHECK(result.error != SocketError::Busy);
}

TEST_CASE("a TCP wait that timed out leaves nothing behind: the next sees bytes and a connection at once", "[net][tcp]")
{
    // A timed-out wait takes its pending request back before it returns: a hundred timed-out waits, each followed by
    // bytes and a connection the next wait reports at once, on the same thread's request and event.
    Connected pair;
    for (usize round = 0U; round < 100U; ++round)
    {
        INFO("round " << round);
        REQUIRE(pair.server.wait(kStreamReadable, 200'000U) == 0U);
        REQUIRE_FALSE(pair.listener.wait_readable(200'000U));
        const u8 byte = static_cast<u8>(round);
        REQUIRE(pair.client.write(ConstSpan<u8>(&byte, 1U)).bytes == 1U);
        SocketError error = SocketError::None;
        TcpSocket other = TcpSocket::connect(pair.listener.local_endpoint(), TcpOptions{}, error);
        REQUIRE(error == SocketError::None);
        REQUIRE(pair.server.wait(kStreamReadable, kPatience) == kStreamReadable);
        REQUIRE(pair.listener.wait_readable(kPatience));
        u8 out[2];
        const StreamResult got = pair.server.read(Span<u8>(out));
        REQUIRE(got.bytes == 1U);
        REQUIRE(out[0] == byte);
        TcpSocket accepted = pair.listener.accept(error);
        REQUIRE(error == SocketError::None);
        REQUIRE(accepted.is_open());
    }
}

TEST_CASE("a closed or moved-from TCP socket refuses every call", "[net][tcp]")
{
    Connected pair;
    TcpSocket moved(static_cast<TcpSocket&&>(pair.client));
    CHECK(moved.is_open());
    CHECK_FALSE(pair.client.is_open());
    u8 out[4];
    CHECK(pair.client.read(Span<u8>(out)).error == SocketError::Closed);
    CHECK(pair.client.write(ConstSpan<u8>(out)).error == SocketError::Closed);
    CHECK(pair.client.shutdown_send() == SocketError::Closed);
    CHECK(pair.client.connected() == SocketError::Closed);
    CHECK(pair.client.wait(kStreamReadable, 0U) == kStreamReadable);
    TcpListener listener(static_cast<TcpListener&&>(pair.listener));
    CHECK_FALSE(pair.listener.is_open());
    CHECK_FALSE(pair.listener.wait_readable(0U));
    SocketError error = SocketError::None;
    const TcpSocket none = pair.listener.accept(error);
    CHECK(error == SocketError::Closed);
    CHECK_FALSE(none.is_open());
    moved.close();
    moved.close();
    moved.abort();
    CHECK_FALSE(moved.is_open());
}

} // namespace
