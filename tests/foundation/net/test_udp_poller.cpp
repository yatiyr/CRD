// crd-net -- many datagram sockets on one thread behind DatagramPoller, on the loopback (NET-REACH;
// docs/design/network-foundation.md#turn-host).

#include "ingress_fixture.hpp"

#include <crd/net/udp_poller.hpp>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <initializer_list>

namespace
{
using namespace crd;
using namespace crd::net;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::testing::CountingAllocator;

constexpr u64 kWaitNs = 20'000'000U;
constexpr usize kReports = 16U;
constexpr usize kDatagramBytes = 1500U;

UdpOptions loopback_options()
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    return options;
}

DatagramSocket& open_slot(UdpPoller& poller, u32 slot)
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
bool reports_exactly(UdpPoller& poller, std::initializer_list<u32> wanted)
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
int read_one(UdpPoller& poller, u32 slot)
{
    u8 storage[kDatagramBytes] = {};
    ReceivedDatagram received;
    received.storage = Span<u8>(storage, sizeof(storage));
    const BatchResult result = poller.receive(slot, Span<ReceivedDatagram>(&received, 1U));
    return (result.count == 1U && received.too_big == 0U) ? int{storage[0]} : -1;
}

// What a wait that should find nothing reports.
usize quiet_wait(UdpPoller& poller)
{
    u32 reports[kReports] = {};
    return poller.wait(Span<u32>(reports, kReports), kWaitNs);
}
} // namespace

TEST_CASE("a datagram poller reports exactly the readable sockets of many, level-triggered", "[net][udp-poller]")
{
    CountingAllocator allocator;
    constexpr u32 slot_count = kMostSlots;
    UdpPoller poller(allocator, slot_count);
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
    UdpPoller poller(allocator, slot_count);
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
    UdpPoller poller(allocator, 4U);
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
    UdpPoller poller(allocator, 2U);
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
    UdpPoller poller(allocator, 2U);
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
    CHECK_FALSE(UdpPoller(allocator, 0U).ready());
    CHECK_FALSE(UdpPoller(allocator, kDatagramMaxSlots + 1U).ready());
    UdpPoller poller(allocator, 1U);
    CHECK(poller.ready());
    CHECK(poller.socket(0U) == nullptr);
}
