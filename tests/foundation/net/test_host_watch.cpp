// crd-net -- watching the host's addresses change (NET-REACH; contract: docs/design/network-foundation.md#host-watch).
// The changes between two reads and Apple's routing messages, crafted; the watch degraded by choice on every host; on
// Windows its first notice; and on Linux, in a private network namespace ([.netns], under `unshare -Urn`), the kernel's
// notices of a veth pair whose addresses and link change, a sender other than the kernel, and an overflow.

#include <crd/net/host_watch.hpp>
#include <crd/net/quota.hpp>
#include <crd/net/udp.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <initializer_list>

#if CRD_OS_LINUX && !CRD_OS_ANDROID
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <linux/netlink.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::net;

constexpr u64 kSecond = 1'000'000'000U;

HostAddress host(const char* text, u32 interface_index, u8 prefix_length = 24U)
{
    HostAddress address;
    REQUIRE(parse_address(text, address.address));
    address.interface_index = interface_index;
    address.prefix_length = prefix_length;
    address.link = HostLink::Wired;
    return address;
}

// Every change, in order, as `expected` names them: the change and the address's text and interface.
struct Expected
{
    HostAddressChange change;
    const char* text;
    u32 interface_index;
};

void check_changes(ConstSpan<HostAddress> before, ConstSpan<HostAddress> after,
                   std::initializer_list<Expected> expected)
{
    HostAddressEvent events[16];
    const usize count = host_address_changes(before, after, Span<HostAddressEvent>(events, 16U));
    REQUIRE(count == expected.size());
    usize index = 0U;
    for (const Expected& one : expected)
    {
        IpAddress address;
        REQUIRE(parse_address(one.text, address));
        INFO("change " << index);
        CHECK(events[index].change == one.change);
        CHECK(events[index].address.address == address);
        CHECK(events[index].address.interface_index == one.interface_index);
        ++index;
    }
}

// A routing message's header (route(4)) and `body` bytes after it.
usize route_message(u8* out, u8 type, usize body, u8 version = 5U)
{
    const u16 length = static_cast<u16>(4U + body);
    std::memcpy(out, &length, sizeof(length));
    out[2] = version;
    out[3] = type;
    std::memset(out + 4, 0x5A, body);
    return length;
}

} // namespace

TEST_CASE("Host watch: the changes between two reads", "[net][host-watch][net-reach]")
{
    const HostAddress a = host("192.0.2.10", 2U);
    const HostAddress b = host("2001:db8::10", 2U, 64U);
    const HostAddress c = host("198.51.100.7", 3U);

    SECTION("the first read adds every address, in its order")
    {
        const HostAddress after[] = {a, b, c};
        check_changes({}, after,
                      {{HostAddressChange::Added, "192.0.2.10", 2U},
                       {HostAddressChange::Added, "2001:db8::10", 2U},
                       {HostAddressChange::Added, "198.51.100.7", 3U}});
    }
    SECTION("the same read in another order changes nothing")
    {
        const HostAddress before[] = {a, b, c};
        const HostAddress after[] = {c, a, b};
        check_changes(before, after, {});
    }
    SECTION("removed first in the last read's order, then added and changed in the new read's")
    {
        HostAddress deprecated = b;
        deprecated.deprecated = true;
        const HostAddress d = host("203.0.113.1", 4U);
        const HostAddress before[] = {c, a, b};
        const HostAddress after[] = {d, deprecated};
        check_changes(before, after,
                      {{HostAddressChange::Removed, "198.51.100.7", 3U},
                       {HostAddressChange::Removed, "192.0.2.10", 2U},
                       {HostAddressChange::Added, "203.0.113.1", 4U},
                       {HostAddressChange::Changed, "2001:db8::10", 2U}});
    }
    SECTION("each field of an address's state is a change; its address on another interface is another address")
    {
        const auto changed = [&](void (*edit)(HostAddress&))
        {
            HostAddress edited = a;
            edit(edited);
            const HostAddress before[] = {a};
            const HostAddress after[] = {edited};
            HostAddressEvent events[2];
            REQUIRE(host_address_changes(before, after, Span<HostAddressEvent>(events, 2U)) == 1U);
            CHECK(events[0].change == HostAddressChange::Changed);
            CHECK(events[0].address.prefix_length == edited.prefix_length);
            CHECK(events[0].address.deprecated == edited.deprecated);
        };
        changed([](HostAddress& x) { x.prefix_length = 25U; });
        changed([](HostAddress& x) { x.link = HostLink::Wireless; });
        changed([](HostAddress& x) { x.temporary = true; });
        changed([](HostAddress& x) { x.stable_privacy = true; });
        changed([](HostAddress& x) { x.deprecated = true; });
        changed([](HostAddress& x) { x.unusable = true; });

        HostAddress moved = a;
        moved.interface_index = 9U;
        const HostAddress before[] = {a};
        const HostAddress after[] = {moved};
        check_changes(before, after,
                      {{HostAddressChange::Removed, "192.0.2.10", 2U}, {HostAddressChange::Added, "192.0.2.10", 9U}});
    }
    SECTION("a link-local address's scope is part of it")
    {
        const HostAddress before[] = {host("fe80::1%2", 2U, 64U)};
        const HostAddress after[] = {host("fe80::1%5", 2U, 64U)};
        check_changes(before, after,
                      {{HostAddressChange::Removed, "fe80::1%2", 2U}, {HostAddressChange::Added, "fe80::1%5", 2U}});
    }
    SECTION("a repeated address is matched in order")
    {
        HostAddress second = a;
        second.unusable = true;
        const HostAddress before[] = {a, second};
        const HostAddress after[] = {a};
        check_changes(before, after, {{HostAddressChange::Removed, "192.0.2.10", 2U}});
        HostAddressEvent events[1];
        REQUIRE(host_address_changes(before, after, Span<HostAddressEvent>(events, 1U)) == 1U);
        CHECK(events[0].address.unusable); // the second, unmatched, is the one removed
        const HostAddress grown[] = {a, a, second};
        check_changes(before, grown,
                      {{HostAddressChange::Changed, "192.0.2.10", 2U}, {HostAddressChange::Added, "192.0.2.10", 2U}});
    }
    SECTION("changes past the table are counted, the first ones written")
    {
        const HostAddress after[] = {a, b, c};
        HostAddressEvent events[1];
        CHECK(host_address_changes({}, after, Span<HostAddressEvent>(events, 1U)) == 3U);
        CHECK(events[0].address.address == a.address);
        CHECK(host_address_changes(after, {}, Span<HostAddressEvent>()) == 3U);
    }
    SECTION("reads past kHostWatchAddresses are cut to it")
    {
        HostAddress many[kHostWatchAddresses + 2U];
        for (usize index = 0U; index < kHostWatchAddresses + 2U; ++index)
        {
            many[index] = a;
            many[index].interface_index = static_cast<u32>(index);
        }
        CHECK(host_address_changes({}, many, Span<HostAddressEvent>()) == kHostWatchAddresses);
        CHECK(host_address_changes(many, {}, Span<HostAddressEvent>()) == kHostWatchAddresses);
    }
}

TEST_CASE("Host watch: Apple's routing messages, read for their interface notices", "[net][host-watch][net-reach]")
{
    u8 bytes[512] = {};
    CHECK(route_notice(ConstSpan<u8>()) == RouteNotice::None);

    SECTION("route messages alone are none; an address or interface message among them is a notice")
    {
        usize size = route_message(bytes, 0x01U, 88U);   // RTM_ADD
        size += route_message(bytes + size, 0x02U, 88U); // RTM_DELETE
        size += route_message(bytes + size, 0x07U, 88U); // RTM_MISS
        size += route_message(bytes + size, 0x0FU, 16U); // RTM_NEWMADDR: a multicast membership
        CHECK(route_notice(ConstSpan<u8>(bytes, size)) == RouteNotice::None);
        for (const u8 type : {u8{0x0CU}, u8{0x0DU}, u8{0x0EU}}) // RTM_NEWADDR, RTM_DELADDR, RTM_IFINFO
        {
            const usize with = size + route_message(bytes + size, type, 16U);
            CHECK(route_notice(ConstSpan<u8>(bytes, with)) == RouteNotice::Interfaces);
            u8 single[8] = {};
            const usize first = route_message(single, type, 0U);
            CHECK(route_notice(ConstSpan<u8>(single, first)) == RouteNotice::Interfaces);
        }
    }
    SECTION("read the same off its alignment")
    {
        alignas(8) u8 shifted[64] = {};
        const usize size = route_message(shifted + 1, 0x0CU, 20U);
        CHECK(route_notice(ConstSpan<u8>(shifted + 1, size)) == RouteNotice::Interfaces);
    }
    SECTION("a length that leaves the read or its header, a cut header or another version is malformed")
    {
        const usize size = route_message(bytes, 0x01U, 12U);
        CHECK(route_notice(ConstSpan<u8>(bytes, size - 1U)) == RouteNotice::Malformed);
        CHECK(route_notice(ConstSpan<u8>(bytes, 3U)) == RouteNotice::Malformed);
        const usize trailing = size + route_message(bytes + size, 0x0CU, 0U);
        CHECK(route_notice(ConstSpan<u8>(bytes, trailing - 2U)) == RouteNotice::Malformed);
        for (const u16 length : {u16{0U}, u16{3U}})
        {
            std::memcpy(bytes, &length, sizeof(length));
            CHECK(route_notice(ConstSpan<u8>(bytes, size)) == RouteNotice::Malformed);
        }
        const usize old = route_message(bytes, 0x0CU, 12U, 4U);
        CHECK(route_notice(ConstSpan<u8>(bytes, old)) == RouteNotice::Malformed);
    }
}

TEST_CASE("Host watch: degraded, the addresses read at once and every reread_ns, and at each notice()",
          "[net][host-watch][net-reach]")
{
    HostWatchConfig config;
    config.notices = false;
    config.reread_ns = 3U * kSecond;
    HostAddressWatch watch(config);
    REQUIRE(watch.ready());
    CHECK_FALSE(watch.watching());
    CHECK(watch.wait_handle() == kNoWaitHandle);
    CHECK_FALSE(watch.wait(1'000'000U));
    CHECK(watch.deadline_ns() == 0U);

    const u64 start = 10U * kSecond;
    HostAddressEvent events[kHostWatchAddresses];
    const usize first = watch.poll(start, events);
    CHECK(watch.counters().reads == 1U);
    CHECK(watch.counters().read_failures == 0U);
    REQUIRE(first == watch.addresses().size());
    for (usize index = 0U; index < first; ++index)
    {
        CHECK(events[index].change == HostAddressChange::Added);
        CHECK(events[index].address.address == watch.addresses()[index].address);
    }
    CHECK(watch.deadline_ns() == start + config.reread_ns);

    CHECK(watch.poll(start + config.reread_ns - 1U, events) == 0U);
    CHECK(watch.counters().reads == 1U);
    watch.notice();
    CHECK(watch.deadline_ns() == 0U);
    (void)watch.poll(start + 1U, events);
    CHECK(watch.counters().reads == 2U);
    CHECK(watch.counters().notices == 1U);
    CHECK(watch.deadline_ns() == start + 1U + config.reread_ns);
    (void)watch.poll(start + 1U + config.reread_ns, events);
    CHECK(watch.counters().reads == 3U);
    CHECK(watch.counters().notices == 1U);
    (void)watch.poll(kNeverNs - 1U, events); // the next read saturates
    CHECK(watch.deadline_ns() == kNeverNs);

    config.reread_ns = 0U;
    HostAddressWatch never(config);
    CHECK_FALSE(never.ready());
    never.notice();
    CHECK(never.poll(start, events) == 0U);
    CHECK(never.counters().reads == 0U);
}

TEST_CASE("Host watch: the host's notices", "[net][host-watch][net-reach]")
{
    HostAddressWatch watch;
    REQUIRE(watch.ready());
#if CRD_OS_WINDOWS || (CRD_OS_LINUX && !CRD_OS_ANDROID) || CRD_OS_MAC
    REQUIRE(watch.watching()); // an Android app's netlink bind may be refused: degraded there
#endif
    if (!watch.watching())
    {
        return;
    }
    CHECK(watch.wait_handle() != kNoWaitHandle);
#if CRD_OS_WINDOWS
    // The address notification's first callback, at once: the event the host's own thread sets is waited on.
    REQUIRE(watch.wait(5U * kSecond));
#endif
    HostAddressEvent events[kHostWatchAddresses];
    const usize first = watch.poll(1U, events);
    CHECK(first == watch.addresses().size());
    CHECK(watch.counters().reads == 1U);
#if CRD_OS_WINDOWS
    CHECK(watch.counters().notices >= 1U);
    CHECK_FALSE(watch.wait(0U)); // reset before the read
#endif
    CHECK(watch.deadline_ns() == kNeverNs); // watched: read only at a notice
    watch.notice();
    (void)watch.poll(2U, events);
    CHECK(watch.counters().reads == 2U);
}

#if CRD_OS_LINUX && !CRD_OS_ANDROID

namespace
{

void sh(const char* command)
{
    INFO(command);
    REQUIRE(std::system(command) == 0);
}

// Runs `command`, whose failure is no error: it removes what an earlier run may have left.
void sh_cleanup(const char* command)
{
    const int status = std::system(command); // glibc's system() warns when its result is discarded, cast or not
    static_cast<void>(status);
}

u64 monotonic_ns()
{
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// Polls `watch`, waiting on its notices, until it reports `change` of `text`; false after five seconds. Only notices
// read: a watched host never reads on time alone.
bool await(HostAddressWatch& watch, const char* text, HostAddressChange change, HostAddressEvent* seen = nullptr)
{
    IpAddress address;
    REQUIRE(parse_address(text, address));
    const u64 start = monotonic_ns();
    for (;;)
    {
        HostAddressEvent events[kHostWatchAddresses];
        const u64 reads = watch.counters().reads;
        const u64 notices = watch.counters().notices;
        const usize count = watch.poll(monotonic_ns(), events);
        CHECK((watch.counters().reads == reads || watch.counters().notices > notices));
        for (usize index = 0U; index < count && index < kHostWatchAddresses; ++index)
        {
            if (events[index].change == change && events[index].address.address == address)
            {
                if (seen != nullptr)
                {
                    *seen = events[index];
                }
                return true;
            }
        }
        if (monotonic_ns() - start > 5U * kSecond)
        {
            return false;
        }
        (void)watch.wait(100'000'000U);
    }
}

} // namespace

TEST_CASE("Host watch: the kernel's notices of a veth pair's addresses and link",
          "[.netns][net][host-watch][net-reach]")
{
    sh_cleanup("ip link del w0 2>/dev/null");
    sh("ip link add w0 type veth peer name w1");
    // No IPv6 on the pair until its own steps: its link-local addresses' notices would also report the link's changes.
    sh("echo 1 > /proc/sys/net/ipv6/conf/w0/disable_ipv6");
    sh("echo 1 > /proc/sys/net/ipv6/conf/w1/disable_ipv6");
    HostAddressWatch watch;
    REQUIRE(watch.watching());
    HostAddressEvent events[kHostWatchAddresses];
    (void)watch.poll(monotonic_ns(), events);

    // An address on a link that is down is no address of the host's until the link comes up with its carrier.
    sh("ip addr add 10.72.0.2/24 dev w0");
    sh("ip link set w0 up");
    sh("ip link set w1 up");
    HostAddressEvent seen;
    REQUIRE(await(watch, "10.72.0.2", HostAddressChange::Added, &seen));
    CHECK(seen.address.prefix_length == 24U);
    // A veth is Virtual; Unknown where sysfs shows another namespace (unshare -Urn mounts none of its own).
    CHECK((seen.address.link == HostLink::Virtual || seen.address.link == HostLink::Unknown));

    // The peer down takes w0's carrier (IFF_RUNNING), which only the link group tells.
    sh("ip link set w1 down");
    REQUIRE(await(watch, "10.72.0.2", HostAddressChange::Removed));
    sh("ip link set w1 up");
    REQUIRE(await(watch, "10.72.0.2", HostAddressChange::Added));

    sh("echo 0 > /proc/sys/net/ipv6/conf/w0/disable_ipv6");
    sh("ip -6 addr add fd72::2/64 dev w0 nodad");
    REQUIRE(await(watch, "fd72::2", HostAddressChange::Added, &seen));
    CHECK_FALSE(seen.address.deprecated);
    CHECK_FALSE(seen.address.unusable);
    sh("ip -6 addr change fd72::2/64 dev w0 valid_lft forever preferred_lft 0");
    REQUIRE(await(watch, "fd72::2", HostAddressChange::Changed, &seen));
    CHECK(seen.address.deprecated);

    sh("ip addr del 10.72.0.2/24 dev w0");
    REQUIRE(await(watch, "10.72.0.2", HostAddressChange::Removed));
    sh("ip link del w0");
    REQUIRE(await(watch, "fd72::2", HostAddressChange::Removed));
    CHECK(watch.counters().foreign == 0U);
    CHECK(watch.counters().read_failures == 0U);
}

TEST_CASE("Host watch: a datagram from another sender than the kernel is no notice",
          "[.netns][net][host-watch][net-reach]")
{
    HostAddressWatch watch;
    REQUIRE(watch.watching());
    HostAddressEvent events[kHostWatchAddresses];
    (void)watch.poll(monotonic_ns(), events);
    sockaddr_nl target{};
    socklen_t length = sizeof(target);
    REQUIRE(::getsockname(static_cast<int>(watch.wait_handle()), reinterpret_cast<sockaddr*>(&target), &length) == 0);
    REQUIRE(target.nl_pid != 0U);

    // This namespace's root may send to another netlink socket (CAP_NET_ADMIN): a forged RTM_NEWADDR.
    const int sender = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    REQUIRE(sender >= 0);
    u8 forged[32] = {};
    const u32 size = sizeof(forged);
    const u16 type = 20U; // RTM_NEWADDR
    std::memcpy(forged, &size, sizeof(size));
    std::memcpy(forged + 4, &type, sizeof(type));
    for (u32 sent = 0U; sent < 3U; ++sent)
    {
        REQUIRE(::sendto(sender, forged, sizeof(forged), 0, reinterpret_cast<const sockaddr*>(&target),
                         sizeof(target)) == static_cast<ssize_t>(sizeof(forged)));
    }
    ::close(sender);
    REQUIRE(watch.wait(kSecond));
    const u64 reads = watch.counters().reads;
    CHECK(watch.poll(monotonic_ns(), events) == 0U);
    CHECK(watch.counters().foreign == 3U);
    CHECK(watch.counters().reads == reads);
}

TEST_CASE("Host watch: notices lost to a full socket read every address again", "[.netns][net][host-watch][net-reach]")
{
    sh_cleanup("ip link del w2 2>/dev/null");
    sh("ip link add w2 type veth peer name w3");
    sh("ip link set w2 up");
    sh("ip link set w3 up");
    HostAddressWatch watch;
    REQUIRE(watch.watching());
    HostAddressEvent events[kHostWatchAddresses];
    (void)watch.poll(monotonic_ns(), events);
    const int handle = static_cast<int>(watch.wait_handle());
    const int smallest = 1; // the kernel raises it to its floor
    REQUIRE(::setsockopt(handle, SOL_SOCKET, SO_RCVBUF, &smallest, sizeof(smallest)) == 0);

    char command[64];
    for (u32 host = 1U; host <= 40U; ++host)
    {
        std::snprintf(command, sizeof(command), "ip addr add 10.73.0.%u/24 dev w2", host);
        sh(command);
    }
    const usize count = watch.poll(monotonic_ns(), events);
    CHECK(watch.counters().overflows >= 1U);
    usize added = 0U;
    for (usize index = 0U; index < count && index < kHostWatchAddresses; ++index)
    {
        const IpAddress& address = events[index].address.address;
        const bool ours = address.family == AddressFamily::V4 && address.bytes[0] == 10U && address.bytes[1] == 73U;
        added += (ours && events[index].change == HostAddressChange::Added) ? 1U : 0U;
    }
    CHECK(added == 40U);
    sh("ip link del w2");
}

TEST_CASE("Host addresses: an interface named as another namespace's is not classed by that one's sysfs",
          "[.netns][net][host-watch][net-reach]")
{
    // A name sysfs shows (the namespace it was mounted in) that this namespace lacks, with hardware under it.
    char name[IF_NAMESIZE] = {};
    DIR* const directory = ::opendir("/sys/class/net");
    REQUIRE(directory != nullptr);
    for (const dirent* entry = ::readdir(directory); entry != nullptr && name[0] == '\0'; entry = ::readdir(directory))
    {
        char device[300]; // d_name is at most 255 bytes
        std::snprintf(device, sizeof(device), "/sys/class/net/%s/device", entry->d_name);
        struct stat status{};
        if (entry->d_name[0] != '.' && std::strlen(entry->d_name) < IF_NAMESIZE &&
            ::if_nametoindex(entry->d_name) == 0U && ::stat(device, &status) == 0)
        {
            std::memcpy(name, entry->d_name, std::strlen(entry->d_name));
        }
    }
    ::closedir(directory);
    if (name[0] == '\0')
    {
        SKIP("sysfs shows no hardware interface of another namespace");
    }
    char command[128];
    std::snprintf(command, sizeof(command), "ip link add %s index 4000 type veth peer name w9", name);
    sh(command);
    std::snprintf(command, sizeof(command), "ip addr add 10.74.0.2/24 dev %s", name);
    sh(command);
    std::snprintf(command, sizeof(command), "ip link set %s up", name);
    sh(command);
    sh("ip link set w9 up");

    IpAddress ours;
    REQUIRE(parse_address("10.74.0.2", ours));
    HostAddress addresses[kHostWatchAddresses];
    const crd::isize total = host_addresses(addresses);
    REQUIRE(total > 0);
    bool found = false;
    for (crd::isize index = 0; index < total && index < static_cast<crd::isize>(kHostWatchAddresses); ++index)
    {
        if (addresses[index].address == ours)
        {
            found = true;
            INFO(name);
            CHECK(addresses[index].interface_index == 4000U);
            CHECK(addresses[index].link == HostLink::Unknown); // not the other namespace's hardware (Wired)
        }
    }
    CHECK(found);
    std::snprintf(command, sizeof(command), "ip link del %s", name);
    sh(command);
}

#endif
