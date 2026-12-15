// crd-net -- many datagram and stream sockets on one thread behind one wait (DatagramPoller and SocketPoller), on the
// loopback (NET-REACH; docs/design/network-foundation.md#turn-host).

#include "fine_wait_fixture.hpp"
#include "ingress_fixture.hpp"

#include <crd/net/socket_poller.hpp>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <initializer_list>
#include <thread>

namespace
{
using namespace crd;
using namespace crd::net;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::testing::CountingAllocator;

constexpr u64 kWaitNs = 20'000'000U;
constexpr usize kReports = 16U;
// A wait long enough to tell a sleep from a spin on its thread's CPU time, at Windows' tick too.
constexpr u64 kSleepNs = 200'000'000U;
constexpr usize kDatagramBytes = 1500U;

UdpOptions loopback_options()
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    return options;
}

DatagramSocket& open_slot(HostPoller& poller, u32 slot)
{
    SocketError error = SocketError::None;
    DatagramSocket* socket = poller.open(slot, loopback_options(), error);
    REQUIRE(error == SocketError::None);
    REQUIRE(socket != nullptr);
    return *socket;
}

UdpSocket open_sender()
{
    SocketError error = SocketError::None;
    UdpSocket socket = UdpSocket::open(loopback_options(), error);
    REQUIRE(error == SocketError::None);
    return socket;
}

void send_to(UdpSocket& sender, const Endpoint& peer, u8 mark)
{
    const u8 bytes[4] = {mark, 1U, 2U, 3U};
    const OutgoingDatagram datagram{ConstSpan<u8>(bytes, sizeof(bytes)), peer, Ecn::NotEct};
    REQUIRE(sender.send(ConstSpan<OutgoingDatagram>(&datagram, 1U)).count == 1U);
}

constexpr u32 kMostSlots = 256U;

// Whether waits report each of `wanted` within two seconds, and no other slot meanwhile.
bool reports_exactly(HostPoller& poller, std::initializer_list<u32> wanted)
{
    bool seen[kMostSlots] = {};
    usize found = 0U;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (found < wanted.size() && std::chrono::steady_clock::now() < deadline)
    {
        u32 reports[kReports] = {};
        const usize count = poller.wait(Span<u32>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            const u32 slot = reports[at];
            if (slot >= kMostSlots || std::find(wanted.begin(), wanted.end(), slot) == wanted.end())
            {
                return false;
            }
            found += seen[slot] ? 0U : 1U;
            seen[slot] = true;
        }
    }
    return found == wanted.size();
}

// Reads one datagram of `slot`; its first byte, or -1 when none was there.
int read_one(HostPoller& poller, u32 slot)
{
    u8 storage[kDatagramBytes] = {};
    ReceivedDatagram received;
    received.storage = Span<u8>(storage, sizeof(storage));
    const BatchResult result = poller.receive(slot, Span<ReceivedDatagram>(&received, 1U));
    return (result.count == 1U && received.too_big == 0U) ? int{storage[0]} : -1;
}

// What a wait that should find nothing reports.
usize quiet_wait(HostPoller& poller)
{
    u32 reports[kReports] = {};
    return poller.wait(Span<u32>(reports, kReports), kWaitNs);
}

// What the joint waits report for socket `index` of `kind` within two seconds (OR-ed), stopping once `wanted` is seen.
u8 joint_wait_for(HostPoller& poller, SocketKind kind, u32 index, u8 wanted)
{
    u8 seen = 0U;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((seen & wanted) != wanted && std::chrono::steady_clock::now() < deadline)
    {
        SocketReady reports[kReports];
        const usize count = poller.wait(Span<SocketReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            if (reports[at].kind == kind && reports[at].index == index)
            {
                seen = static_cast<u8>(seen | reports[at].ready);
            }
        }
    }
    return seen;
}

// Every report of `waits` joint waits.
usize joint_reports(HostPoller& poller, usize waits, SocketKind kind, u32 index)
{
    usize found = 0U;
    for (usize turn = 0U; turn < waits; ++turn)
    {
        SocketReady reports[kReports];
        const usize count = poller.wait(Span<SocketReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            found += (reports[at].kind == kind && reports[at].index == index) ? 1U : 0U;
        }
    }
    return found;
}

Endpoint listen_loopback(HostPoller& poller, u32 index)
{
    TcpListenOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    Endpoint bound;
    SocketError error = SocketError::None;
    REQUIRE(poller.listen(index, options, bound, error));
    REQUIRE(error == SocketError::None);
    REQUIRE(bound.port != 0U);
    return bound;
}

TcpSocket connect_to(const Endpoint& listener)
{
    SocketError error = SocketError::None;
    TcpSocket socket = TcpSocket::connect(listener, TcpOptions{}, error);
    REQUIRE(error == SocketError::None);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (socket.connected() == SocketError::Busy && std::chrono::steady_clock::now() < deadline)
    {
        static_cast<void>(socket.wait(kStreamWritable, kWaitNs));
    }
    REQUIRE(socket.connected() == SocketError::None);
    return socket;
}
} // namespace

TEST_CASE("a datagram poller reports exactly the readable sockets of many, level-triggered", "[net][udp-poller]")
{
    CountingAllocator allocator;
    constexpr u32 slot_count = kMostSlots;
    HostPoller poller(allocator, slot_count);
    REQUIRE(poller.ready());
    Endpoint addresses[slot_count];
    for (u32 slot = 0U; slot < slot_count; ++slot)
    {
        addresses[slot] = open_slot(poller, slot).local_endpoint();
    }
    CHECK(quiet_wait(poller) == 0U);

    UdpSocket sender = open_sender();
    const u32 targets[] = {3U, 77U, 128U, 255U};
    for (const u32 slot : targets)
    {
        send_to(sender, addresses[slot], static_cast<u8>(slot));
    }
    send_to(sender, addresses[77U], 177U); // two waiting on one socket
    CHECK(reports_exactly(poller, {3U, 77U, 128U, 255U}));

    // A socket stays reported while it holds a datagram: one read leaves 77's second.
    for (const u32 slot : targets)
    {
        CHECK(read_one(poller, slot) == static_cast<int>(slot));
    }
    CHECK(reports_exactly(poller, {77U}));
    CHECK(read_one(poller, 77U) == 177);
    CHECK(read_one(poller, 77U) == -1);
    CHECK(quiet_wait(poller) == 0U);
}

TEST_CASE("a datagram poller's full report starves nobody", "[net][udp-poller]")
{
    CountingAllocator allocator;
    constexpr u32 slot_count = 40U;
    HostPoller poller(allocator, slot_count);
    REQUIRE(poller.ready());
    UdpSocket sender = open_sender();
    for (u32 slot = 0U; slot < slot_count; ++slot)
    {
        send_to(sender, open_slot(poller, slot).local_endpoint(), static_cast<u8>(slot));
    }
    // Four reports a wait, each slot read once reported: every slot is reached, each once.
    bool read[slot_count] = {};
    u32 reached = 0U;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (reached < slot_count && std::chrono::steady_clock::now() < deadline)
    {
        u32 reports[4] = {};
        const usize count = poller.wait(Span<u32>(reports, 4U), kWaitNs);
        CHECK(count <= 4U);
        for (usize at = 0U; at < count; ++at)
        {
            REQUIRE(reports[at] < slot_count);
            const int mark = read_one(poller, reports[at]);
            CHECK(mark == static_cast<int>(reports[at]));
            CHECK_FALSE(read[reports[at]]);
            reached += read[reports[at]] ? 0U : 1U;
            read[reports[at]] = true;
        }
    }
    CHECK(reached == slot_count);
}

TEST_CASE("a datagram poller's closed slot reports nothing, and opens again for a new socket", "[net][udp-poller]")
{
    CountingAllocator allocator;
    HostPoller poller(allocator, 4U);
    REQUIRE(poller.ready());
    UdpSocket sender = open_sender();
    const Endpoint first = open_slot(poller, 2U).local_endpoint();
    send_to(sender, first, 1U);
    CHECK(reports_exactly(poller, {2U}));
    poller.close(2U); // a datagram still waiting goes with it
    CHECK(poller.socket(2U) == nullptr);
    CHECK(quiet_wait(poller) == 0U);

    const Endpoint second = open_slot(poller, 2U).local_endpoint();
    CHECK(quiet_wait(poller) == 0U);
    send_to(sender, second, 9U);
    CHECK(reports_exactly(poller, {2U}));
    CHECK(read_one(poller, 2U) == 9);
    CHECK(quiet_wait(poller) == 0U);
}

TEST_CASE("a datagram poller waits its time when nothing is readable", "[net][udp-poller]")
{
    CountingAllocator allocator;
    HostPoller poller(allocator, 2U);
    REQUIRE(poller.ready());
    static_cast<void>(open_slot(poller, 0U));
    const auto began = std::chrono::steady_clock::now();
    u32 reports[kReports] = {};
    CHECK(poller.wait(Span<u32>(reports, kReports), 50'000'000U) == 0U);
    const auto spent = std::chrono::steady_clock::now() - began;
    CHECK(spent >= std::chrono::milliseconds(45));
    CHECK(spent < std::chrono::milliseconds(1000));
    CHECK(poller.wait(Span<u32>(reports, kReports), 0U) == 0U);
}

TEST_CASE("a datagram poller does not spin on an ICMP report about one of its sockets' datagrams", "[net][udp-poller]")
{
    // Linux queues the port unreachable a loopback send to a closed port meets (IP_RECVERR): the socket reads as in
    // error until the report is taken, which the poller's next receive does. Windows keeps such reports to itself.
    CountingAllocator allocator;
    HostPoller poller(allocator, 2U);
    REQUIRE(poller.ready());
    DatagramSocket& socket = open_slot(poller, 1U);
    Endpoint closed;
    {
        UdpSocket gone = open_sender();
        closed = gone.local_endpoint();
    }
    const u8 bytes[8] = {};
    const OutgoingDatagram datagram{ConstSpan<u8>(bytes, sizeof(bytes)), closed, Ecn::NotEct};
    static_cast<void>(socket.send(ConstSpan<OutgoingDatagram>(&datagram, 1U)));
    for (int turn = 0; turn < 10; ++turn)
    {
        u32 reports[kReports] = {};
        const usize count = poller.wait(Span<u32>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            CHECK(reports[at] == 1U);
            CHECK(read_one(poller, 1U) == -1); // the report is no datagram
        }
    }
    CHECK(quiet_wait(poller) == 0U);
}

TEST_CASE("a datagram poller refuses slots out of range", "[net][udp-poller]")
{
    CountingAllocator allocator;
    CHECK_FALSE(HostPoller(allocator, 0U).ready());
    CHECK_FALSE(HostPoller(allocator, kDatagramMaxSlots + 1U).ready());
    HostPoller poller(allocator, 1U);
    CHECK(poller.ready());
    CHECK(poller.socket(0U) == nullptr);
}

TEST_CASE("a host poller reports datagram slots, stream slots and listeners in one wait", "[net][socket-poller]")
{
    CountingAllocator allocator;
    HostPoller poller(allocator, 2U, 2U, 2U);
    REQUIRE(poller.ready());
    const Endpoint datagram = open_slot(poller, 1U).local_endpoint();
    static_cast<void>(listen_loopback(poller, 0U));
    const Endpoint listener = listen_loopback(poller, 1U);
    SocketReady quiet[kReports];
    CHECK(poller.wait(Span<SocketReady>(quiet, kReports), kWaitNs) == 0U);

    // A waiting connection is its listener's, reported until it is taken.
    TcpSocket client = connect_to(listener);
    CHECK(joint_wait_for(poller, SocketKind::Listener, 1U, kStreamReadable) == kStreamReadable);
    CHECK(joint_reports(poller, 2U, SocketKind::Listener, 1U) == 2U);
    SocketError error = SocketError::None;
    StreamSocket* const accepted = poller.accept(1U, 1U, error);
    REQUIRE(accepted != nullptr);
    CHECK(accepted->peer_endpoint() == client.local_endpoint());
    CHECK(poller.accept(1U, 0U, error) == nullptr);
    CHECK(error == SocketError::Busy);
    CHECK(poller.accept(0U, 0U, error) == nullptr);
    CHECK(error == SocketError::Busy);

    // A stream's bytes and a datagram come out of one wait, each under its own kind and index.
    const u8 bytes[3] = {7U, 8U, 9U};
    REQUIRE(client.write(ConstSpan<u8>(bytes, sizeof(bytes))).bytes == sizeof(bytes));
    UdpSocket sender = open_sender();
    send_to(sender, datagram, 42U);
    bool stream = false;
    bool slot = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!(stream && slot) && std::chrono::steady_clock::now() < deadline)
    {
        SocketReady reports[kReports];
        const usize count = poller.wait(Span<SocketReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            const SocketReady& report = reports[at];
            const bool is_stream = report.kind == SocketKind::Stream && report.index == 1U &&
                                   report.ready == kStreamReadable;
            const bool is_slot = report.kind == SocketKind::Datagram && report.index == 1U;
            CHECK((is_stream || is_slot));
            stream = stream || is_stream;
            slot = slot || is_slot;
        }
    }
    CHECK(stream);
    CHECK(slot);
    // DatagramPoller's wait names the datagram slot alone.
    CHECK(reports_exactly(poller, {1U}));
    CHECK(read_one(poller, 1U) == 42);
    u8 read[8] = {};
    CHECK(accepted->read(Span<u8>(read, sizeof(read))).bytes == sizeof(bytes));
    CHECK(read[2] == 9U);
    CHECK(joint_reports(poller, 2U, SocketKind::Stream, 1U) == 0U);

    // Interests: writable while asked, nothing while paused, and readable again with what came meanwhile.
    poller.interest(SocketKind::Stream, 1U, kStreamWritable);
    CHECK(joint_wait_for(poller, SocketKind::Stream, 1U, kStreamWritable) == kStreamWritable);
    poller.interest(SocketKind::Stream, 1U, 0U);
    REQUIRE(client.write(ConstSpan<u8>(bytes, 1U)).bytes == 1U);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(joint_reports(poller, 2U, SocketKind::Stream, 1U) == 0U);
    poller.interest(SocketKind::Stream, 1U, kStreamReadable);
    CHECK(joint_wait_for(poller, SocketKind::Stream, 1U, kStreamReadable) == kStreamReadable);

    // A paused listener reports nothing until it resumes.
    TcpSocket second = connect_to(listener);
    poller.interest(SocketKind::Listener, 1U, 0U);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(joint_reports(poller, 2U, SocketKind::Listener, 1U) == 0U);
    poller.interest(SocketKind::Listener, 1U, kStreamReadable);
    CHECK(joint_wait_for(poller, SocketKind::Listener, 1U, kStreamReadable) == kStreamReadable);
    REQUIRE(poller.accept(1U, 0U, error) != nullptr);

    // A closed stream's FIN reaches its client after what was written, and the slot reports nothing more (with every
    // byte read: a close with bytes unread resets).
    CHECK(accepted->read(Span<u8>(read, sizeof(read))).bytes == 1U);
    REQUIRE(accepted->write(ConstSpan<u8>(bytes, 2U)).bytes == 2U);
    poller.close_stream(1U, false);
    usize got = 0U;
    bool ended = false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!ended && std::chrono::steady_clock::now() < until)
    {
        static_cast<void>(client.wait(kStreamReadable, kWaitNs));
        const StreamResult result = client.read(Span<u8>(read, sizeof(read)));
        got += result.bytes;
        ended = result.ended;
    }
    CHECK(got == 2U);
    CHECK(ended);
    CHECK(joint_reports(poller, 2U, SocketKind::Stream, 1U) == 0U);

    // A closed listener refuses the next connection.
    poller.unlisten(1U);
    TcpSocket refused = TcpSocket::connect(listener, TcpOptions{}, error);
    bool failed = error != SocketError::None;
    bool done = failed;
    const auto refusal = std::chrono::steady_clock::now() + std::chrono::seconds(10); // Windows tries a refusal again
    while (!done && std::chrono::steady_clock::now() < refusal)
    {
        static_cast<void>(refused.wait(kStreamWritable, kWaitNs));
        const SocketError state = refused.connected(); // a failure is named once
        done = state != SocketError::Busy;
        failed = done && state != SocketError::None;
    }
    CHECK(failed);
}

TEST_CASE("a host poller's listener stays reported while connections wait, one taken a time", "[net][socket-poller]")
{
    CountingAllocator allocator;
    HostPoller poller(allocator, 1U, 3U, 1U);
    REQUIRE(poller.ready());
    const Endpoint listener = listen_loopback(poller, 0U);
    TcpSocket first = connect_to(listener);
    TcpSocket second = connect_to(listener);
    SocketError error = SocketError::None;
    for (u32 slot = 0U; slot < 2U; ++slot)
    {
        CHECK(joint_wait_for(poller, SocketKind::Listener, 0U, kStreamReadable) == kStreamReadable);
        CHECK(poller.accept(0U, slot, error) != nullptr);
    }
    CHECK(poller.accept(0U, 2U, error) == nullptr);
    CHECK(error == SocketError::Busy);
    CHECK(joint_reports(poller, 2U, SocketKind::Listener, 0U) == 0U);
    // A reset reaches the client as an end with an error, never a clean one.
    poller.close_stream(0U, true);
    u8 byte = 0U;
    StreamResult result;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do
    {
        static_cast<void>(first.wait(kStreamReadable, kWaitNs));
        result = first.read(Span<u8>(&byte, 1U));
    } while (result.error == SocketError::Busy && std::chrono::steady_clock::now() < deadline);
    CHECK_FALSE(result.ended);
    CHECK(result.error != SocketError::None);
}

TEST_CASE("a host poller's stream waiting for room is not woken by the peer's end, only by an error",
          "[net][socket-poller]")
{
    // SocketPoller's interest rule on every ready-set host: an end is reported to a stream that asks to read, an error
    // whatever it asks. A turn host that waits for room has nothing to do with an end it does not read.
    constexpr auto clock_floor = std::chrono::microseconds(250);
    CountingAllocator allocator;
    HostPoller poller(allocator, 1U, 1U, 1U);
    REQUIRE(poller.ready());
    const Endpoint listener = listen_loopback(poller, 0U);
    TcpSocket client = connect_to(listener);
    REQUIRE(joint_wait_for(poller, SocketKind::Listener, 0U, kStreamReadable) == kStreamReadable);
    SocketError error = SocketError::None;
    StreamSocket* const accepted = poller.accept(0U, 0U, error);
    REQUIRE(accepted != nullptr);
    poller.unlisten(0U);
    // The peer's end before its reset, or its reset alone. The end comes before the stream is filled: its segment may
    // open the peer's window, which is room.
    const bool ended = GENERATE(true, false);
    if (ended)
    {
        REQUIRE(client.shutdown_send() == SocketError::None);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // Full: written until a write takes less than it was handed and a wait for room alone reports nothing.
    u8 bytes[16384] = {};
    poller.interest(SocketKind::Stream, 0U, kStreamWritable);
    // What it took.
    const auto fill = [&poller, &bytes, accepted]
    {
        usize total = 0U;
        bool full = false;
        for (usize turn = 0U; turn < 4096U && !full; ++turn)
        {
            usize took = sizeof(bytes);
            while (took == sizeof(bytes))
            {
                took = accepted->write(ConstSpan<u8>(bytes, sizeof(bytes))).bytes;
                total += took;
            }
            SocketReady reports[kReports];
            full = poller.wait(Span<SocketReady>(reports, kReports), 2'000'000U) == 0U;
        }
        REQUIRE(full);
        return total;
    };
    REQUIRE(fill() != 0U);
    // Three waits that report nothing, each to its time, and one long one asleep, never round the host's look again
    // and again. A host may open room while the peer reads nothing (macOS's send autosizing: 49501507062), so a wait
    // that reports must be for room a write takes, filled again, never the end, which a full stream could not write
    // past.
    const auto quiet = [&poller, &fill, clock_floor]
    {
        SocketReady reports[kReports];
        usize quiet_waits = 0U;
        for (usize turn = 0U; turn < 64U && quiet_waits < 3U; ++turn)
        {
            const auto start = std::chrono::steady_clock::now();
            const usize count = poller.wait(Span<SocketReady>(reports, kReports), kWaitNs);
            const auto spent = std::chrono::steady_clock::now() - start;
            if (count != 0U)
            {
                REQUIRE(fill() != 0U);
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
            if (poller.wait(Span<SocketReady>(reports, kReports), kSleepNs) != 0U)
            {
                REQUIRE(fill() != 0U);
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
        poller.interest(SocketKind::Stream, 0U, kStreamReadable | kStreamWritable);
        CHECK((joint_wait_for(poller, SocketKind::Stream, 0U, kStreamReadable) & kStreamReadable) != 0U);
        u8 got[4] = {};
        CHECK(accepted->read(Span<u8>(got, sizeof(got))).ended);
        poller.interest(SocketKind::Stream, 0U, kStreamWritable);
        quiet();
        // Room after the end wakes the stream at once: the peer reads everything.
        static u8 sink[65536];
        const auto drained = std::chrono::steady_clock::now();
        u8 ready = 0U;
        while (ready == 0U && std::chrono::steady_clock::now() - drained < std::chrono::seconds(1))
        {
            while (client.read(Span<u8>(sink, sizeof(sink))).bytes != 0U)
            {
            }
            SocketReady reports[kReports];
            const usize count = poller.wait(Span<SocketReady>(reports, kReports), kWaitNs);
            ready = (count == 1U && reports[0].kind == SocketKind::Stream) ? reports[0].ready : u8{0U};
        }
        CHECK(ready == kStreamWritable);
        // The room is taken until there is none again, so only the reset can end the wait below: with room left, a
        // write could beat the reset to the socket (macOS: 49501507062).
        CHECK(fill() != 0U);
    }
    client.abort();
    const auto start = std::chrono::steady_clock::now();
    CHECK(joint_wait_for(poller, SocketKind::Stream, 0U, kStreamWritable) == kStreamWritable);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    const StreamResult result = accepted->write(ConstSpan<u8>(bytes, 1U));
    CHECK(result.error != SocketError::None);
    CHECK(result.error != SocketError::Busy);
    poller.close_stream(0U, true);
}

TEST_CASE("a host poller refuses stream slots and listeners out of range", "[net][socket-poller]")
{
    CountingAllocator allocator;
    CHECK_FALSE(HostPoller(allocator, 1U, kStreamMaxSlots + 1U).ready());
    CHECK_FALSE(HostPoller(allocator, 1U, 0U, kHostMaxListeners + 1U).ready());
    CHECK(HostPoller(allocator, 1U, 0U, kHostMaxListeners).ready());
    // A listener the host cannot bind leaves its index free.
    HostPoller poller(allocator, 1U, 1U, 2U);
    REQUIRE(poller.ready());
    const Endpoint taken = listen_loopback(poller, 0U);
    TcpListenOptions options;
    options.bind = taken;
    Endpoint bound;
    SocketError error = SocketError::None;
    CHECK_FALSE(poller.listen(1U, options, bound, error));
    CHECK(error == SocketError::AddressInUse);
    static_cast<void>(listen_loopback(poller, 1U));
}
