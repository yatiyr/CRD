// crd-net -- ICE gathering (NET-REACH; contract: docs/design/network-foundation.md#ice-gathering). The host
// candidates' exclusions and order on written address lists, the host's own addresses on real sockets, and the
// gatherer against simulated STUN servers (answering, silent, classic, redirecting, failing) behind a NAT whose
// mappings expire and rebind; the route netlink address messages host_addresses reads on Linux, crafted.

#include <crd/containers/fixed_array.hpp>
#include <crd/net/host_addresses.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/netlink.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>
#include <crd/net/udp.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <memory>

namespace
{
using crd::isize;
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::FixedArray;
using crd::containers::Span;
using namespace crd::net;
using namespace crd::net::iana;

constexpr u64 kMs = 1'000'000U;
constexpr u64 kSecond = 1000U * kMs;

IpAddress ip(const char* text)
{
    IpAddress out;
    REQUIRE(parse_address(text, out));
    return out;
}

Endpoint endpoint(const char* text)
{
    Endpoint out;
    REQUIRE(parse_endpoint(text, out));
    return out;
}

HostAddress host(const char* address, u32 index = 1U, HostLink link = HostLink::Wired, u8 prefix = 64U)
{
    HostAddress out;
    out.address = ip(address);
    out.interface_index = index;
    out.prefix_length = (out.address.family == AddressFamily::V4 && prefix == 64U) ? 24U : prefix;
    out.link = link;
    return out;
}

struct Chosen
{
    IceGathered candidates[kIceMaxLocal];
    usize count = 0U;

    Chosen(ConstSpan<HostAddress> addresses, bool ipv6_only = false)
    {
        count = ice_host_candidates(addresses, ipv6_only, candidates);
        for (usize index = 0U; index < count; ++index)
        {
            CHECK(candidates[index].type == IceCandidateType::Host);
            CHECK(candidates[index].address == candidates[index].base);
            CHECK(candidates[index].address.port == 0U);
            CHECK(candidates[index].local_preference == 65535U - index * kIceHostPreferenceStride);
        }
    }

    [[nodiscard]] bool has(const char* address) const
    {
        const IpAddress wanted = ip(address);
        for (usize index = 0U; index < count; ++index)
        {
            if (candidates[index].address.address == wanted)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool v4(usize index) const { return candidates[index].address.address.family == AddressFamily::V4; }
};

} // namespace

TEST_CASE("ICE gathering: section 5.1.1.1's exclusions", "[net][ice][ice-gather][net-reach]")
{
    HostAddress deprecated = host("2001:db8:1::10");
    deprecated.deprecated = true;
    HostAddress tentative = host("2001:db8:1::11");
    tentative.unusable = true;
    HostAddress mapped = host("2001:db8:1::12");
    mapped.address = IpAddress::v4(192, 0, 2, 9).mapped();
    const HostAddress addresses[] = {
        host("127.0.0.1", 1U, HostLink::Loopback),
        host("::1", 1U, HostLink::Loopback),
        host("192.0.2.7", 9U, HostLink::Loopback), // a loopback interface's other address
        host("0.0.0.0"),
        host("224.0.0.5"),
        host("240.0.0.1"),
        host("ff02::1"),
        host("fec0::1"),    // site-local (RFC 3879)
        host("::c000:201"), // IPv4-compatible (RFC 4291)
        mapped,             // IPv4-mapped
        deprecated,
        tentative,
        host("192.0.2.1"),
        host("2001:db8:1::12"),
        host("169.254.10.1"),
    };
    const Chosen chosen(addresses);
    CHECK(chosen.count == 3U);
    CHECK(chosen.has("192.0.2.1"));
    CHECK(chosen.has("2001:db8:1::12"));
    CHECK(chosen.has("169.254.10.1"));

    // An IPv6-only application keeps the IPv4-mapped address (and nothing else changes).
    const Chosen only(addresses, true);
    CHECK(only.count == 4U);
    bool kept = false;
    for (usize index = 0U; index < only.count; ++index)
    {
        kept = kept || only.candidates[index].address.address == mapped.address;
    }
    CHECK(kept);
}

TEST_CASE("ICE gathering: RFC 7721's privacy rule", "[net][ice][ice-gather][net-reach]")
{
    HostAddress temporary = host("2001:db8:1::1234:5678:9abc:def0", 2U);
    temporary.temporary = true;
    const HostAddress eui = host("2001:db8:1:0:211:22ff:fe33:4455", 2U);          // modified EUI-64, same prefix
    const HostAddress other_prefix = host("2001:db8:2:0:211:22ff:fe33:4455", 2U); // EUI-64, another prefix
    const HostAddress other_interface = host("2001:db8:1:0:211:22ff:fe33:9999", 3U);
    HostAddress link_local = host("fe80::211:22ff:fe33:4455", 2U);
    link_local.address.scope = 2U;

    SECTION("an untrackable address removes the EUI-64 ones of its interface and prefix, and every link-local one")
    {
        const HostAddress addresses[] = {eui, temporary, other_prefix, other_interface, link_local};
        const Chosen chosen(addresses);
        CHECK(chosen.count == 3U);
        CHECK(chosen.has("2001:db8:1::1234:5678:9abc:def0"));
        CHECK(!chosen.has("2001:db8:1:0:211:22ff:fe33:4455"));
        CHECK(chosen.has("2001:db8:2:0:211:22ff:fe33:4455"));
        CHECK(chosen.has("2001:db8:1:0:211:22ff:fe33:9999"));
        CHECK(!chosen.has("fe80::211:22ff:fe33:4455"));
    }
    SECTION("a reported stable privacy address (RFC 7217, secured, DHCPv6) is untrackable too")
    {
        HostAddress stable = host("2001:db8:1::77", 2U);
        stable.stable_privacy = true;
        const HostAddress addresses[] = {eui, stable, link_local};
        const Chosen chosen(addresses);
        CHECK(chosen.count == 1U);
        CHECK(chosen.has("2001:db8:1::77"));
    }
    SECTION("an unreported opaque address (constant or static, RFC 7721 table 1) allows tracking")
    {
        const HostAddress constant = host("2001:db8:1::77", 2U);
        const HostAddress alone[] = {constant, eui, link_local};
        CHECK(Chosen(alone).count == 3U);
        const HostAddress beside[] = {constant, temporary};
        const Chosen chosen(beside);
        CHECK(chosen.count == 1U);
        CHECK(chosen.has("2001:db8:1::1234:5678:9abc:def0"));
    }
    SECTION("the prefix compared is the untrackable address's own")
    {
        HostAddress wide = temporary;
        wide.prefix_length = 32U;
        const HostAddress addresses[] = {wide, other_prefix};
        CHECK(Chosen(addresses).count == 1U);
    }
    SECTION("without an untrackable address, EUI-64 and link-local addresses are gathered")
    {
        const HostAddress addresses[] = {eui, link_local, host("192.0.2.1")};
        const Chosen chosen(addresses);
        CHECK(chosen.count == 3U);
        // Link-local last in its family, and its scope kept.
        CHECK(chosen.candidates[0].address.address == eui.address);
        CHECK(chosen.candidates[1].address.address.scope == 2U);
        CHECK(chosen.v4(2U));
    }
}

TEST_CASE("ICE gathering: RFC 8421's dual-stack order and unique local preferences",
          "[net][ice][ice-gather][net-reach]")
{
    SECTION("two IPv4 and six IPv6 addresses: an IPv4 one after four IPv6 ones")
    {
        const HostAddress addresses[] = {host("192.0.2.1"),   host("192.0.2.2"),   host("2001:db8::1"),
                                         host("2001:db8::2"), host("2001:db8::3"), host("2001:db8::4"),
                                         host("2001:db8::5"), host("2001:db8::6")};
        const Chosen chosen(addresses);
        REQUIRE(chosen.count == 8U);
        const bool expected[] = {false, false, false, false, true, false, false, true};
        for (usize index = 0U; index < 8U; ++index)
        {
            CHECK(chosen.v4(index) == expected[index]);
        }
        CHECK(chosen.candidates[0].address.address == ip("2001:db8::1")); // input order within a family
        CHECK(chosen.candidates[4].address.address == ip("192.0.2.1"));
    }
    SECTION("one of each: IPv6 first; three IPv4 and one IPv6: one IPv6 then the IPv4 ones")
    {
        const HostAddress pair[] = {host("192.0.2.1"), host("2001:db8::1")};
        const Chosen one(pair);
        REQUIRE(one.count == 2U);
        CHECK(!one.v4(0U));
        const HostAddress mostly4[] = {host("192.0.2.1"), host("192.0.2.2"), host("192.0.2.3"), host("2001:db8::1")};
        const Chosen chosen(mostly4);
        REQUIRE(chosen.count == 4U);
        CHECK(!chosen.v4(0U));
        CHECK((chosen.v4(1U) && chosen.v4(2U) && chosen.v4(3U)));
    }
    SECTION("one family alone")
    {
        const HostAddress only4[] = {host("192.0.2.1"), host("192.0.2.2")};
        CHECK(Chosen(only4).count == 2U);
        const HostAddress only6[] = {host("2001:db8::1"), host("2001:db8::2")};
        CHECK(Chosen(only6).count == 2U);
        CHECK(Chosen(ConstSpan<HostAddress>()).count == 0U);
    }
    SECTION("interface kinds: wired, wireless, unknown, virtual, tunnel, then cellular, each intermingled")
    {
        HostAddress temporary = host("2001:db8:5::9", 5U, HostLink::Wireless);
        temporary.temporary = true;
        HostAddress stable = host("2001:db8:5::8", 5U, HostLink::Wireless);
        stable.stable_privacy = true; // kept beside the temporary one, after it
        const HostAddress addresses[] = {
            host("100.64.0.1", 7U, HostLink::Cellular),
            host("10.8.0.2", 6U, HostLink::Tunnel),
            host("172.17.0.1", 4U, HostLink::Virtual),
            host("192.0.2.9", 3U, HostLink::Unknown),
            stable,
            host("192.168.1.5", 5U, HostLink::Wireless),
            temporary,
            host("192.168.0.5", 2U, HostLink::Wired),
        };
        const Chosen chosen(addresses);
        REQUIRE(chosen.count == 8U);
        const char* expected[] = {"192.168.0.5", "2001:db8:5::9", "2001:db8:5::8", "192.168.1.5",
                                  "192.0.2.9",   "172.17.0.1",    "10.8.0.2",      "100.64.0.1"};
        for (usize index = 0U; index < 8U; ++index)
        {
            CHECK(chosen.candidates[index].address.address == ip(expected[index]));
        }
    }
    SECTION("more addresses than the local table: the best kIceMaxLocal")
    {
        HostAddress addresses[40];
        for (usize index = 0U; index < 40U; ++index)
        {
            addresses[index] = host("192.0.2.1", 1U, (index < 20U) ? HostLink::Cellular : HostLink::Wired);
            addresses[index].address.bytes[3] = static_cast<u8>(index + 1U);
        }
        const Chosen chosen(addresses);
        REQUIRE(chosen.count == kIceMaxLocal);
        CHECK(chosen.candidates[0].address.address.bytes[3] == 21U); // the wired ones first
        IceGathered small[3];
        CHECK(ice_host_candidates(addresses, false, small) == 3U);
    }
}

// Route netlink datagrams written as the kernel writes them (host byte order, 4-byte alignment), at any offset.
struct Netlink
{
    u8 bytes[8192] = {};
    usize size = 0U;
    usize open = 0U; // where the message being written starts

    void put(const void* data, usize length)
    {
        REQUIRE(size + length <= sizeof(bytes));
        std::memcpy(bytes + size, data, length);
        size += length;
    }
    void put16(u16 value) { put(&value, 2U); }
    void put32(u32 value) { put(&value, 4U); }
    void pad()
    {
        while (size % 4U != 0U)
        {
            bytes[size++] = 0U;
        }
    }
    // A message header; end() writes its length.
    void begin(u16 type, u32 sequence, u16 flags = 2U) // NLM_F_MULTI
    {
        open = size;
        put32(0U);
        put16(type);
        put16(flags);
        put32(sequence);
        put32(4242U);
    }
    void end(usize length = 0U)
    {
        const u32 value = static_cast<u32>((length != 0U) ? length : size - open);
        std::memcpy(bytes + open, &value, 4U);
        pad();
    }
    void address_head(u8 family, u8 prefix, u8 flags, u8 scope, u32 index)
    {
        const u8 head[4] = {family, prefix, flags, scope};
        put(head, 4U);
        put32(index);
    }
    void attribute(u16 type, const void* data, usize length)
    {
        put16(static_cast<u16>(4U + length));
        put16(type);
        put(data, length);
        pad();
    }
    void done(u32 sequence, u16 flags = 2U)
    {
        begin(3U, sequence, flags);
        put32(0U);
        end();
    }
    [[nodiscard]] ConstSpan<u8> span() const { return ConstSpan<u8>(bytes, size); }
};

constexpr u16 kNewAddr = 20U;
constexpr u16 kDelAddr = 21U;
constexpr u16 kIfaAddress = 1U;
constexpr u16 kIfaLocal = 2U;
constexpr u16 kIfaFlags = 8U;
constexpr u8 kInet = 2U;
constexpr u8 kInet6 = 10U;
constexpr u8 kV6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
constexpr u8 kV4Local[4] = {192, 0, 2, 1};
constexpr u8 kV4Peer[4] = {192, 0, 2, 2};

NetlinkWalk walk(const Netlink& message, u32 sequence, Span<NetlinkAddress> out, usize& count)
{
    // The same bytes one byte off their alignment read the same.
    static u8 shifted[8192 + 1];
    std::memcpy(shifted + 1, message.bytes, message.size);
    usize again = count;
    NetlinkAddress copies[8];
    const NetlinkWalk unaligned =
        netlink_addresses(ConstSpan<u8>(shifted + 1, message.size), sequence,
                          Span<NetlinkAddress>(copies, (out.size() < 8U) ? out.size() : 8U), again);
    const NetlinkWalk result = netlink_addresses(message.span(), sequence, out, count);
    CHECK(unaligned == result);
    CHECK(again == ((count < 8U) ? count : again));
    return result;
}

TEST_CASE("Netlink: an address dump's messages of its sequence, in two datagrams, read to their records",
          "[net][ice][ice-gather][netlink][net-reach]")
{
    Netlink first;
    // An IPv6 address whose IFA_FLAGS (32 bits) replaces ifaddrmsg's 8: temporary (0x01) and stable privacy (0x800).
    first.begin(kNewAddr, 7U);
    first.address_head(kInet6, 64U, 0x01U, 0U, 3U);
    first.attribute(kIfaAddress, kV6, 16U);
    const u32 wide = 0x801U;
    first.attribute(kIfaFlags, &wide, 4U);
    first.end();
    // A point-to-point IPv4 address: IFA_LOCAL is the host's end, whichever comes first.
    first.begin(kNewAddr, 7U);
    first.address_head(kInet, 30U, 0x80U, 0U, 4U);
    first.attribute(kIfaLocal, kV4Local, 4U);
    first.attribute(kIfaAddress, kV4Peer, 4U);
    first.end();
    // Another sequence's message, a link message (RTM_NEWLINK) and a no-op: skipped.
    first.begin(kNewAddr, 8U);
    first.address_head(kInet6, 64U, 0U, 0U, 9U);
    first.attribute(kIfaAddress, kV6, 16U);
    first.end();
    first.begin(16U, 7U);
    first.put32(0U);
    first.end();
    first.begin(1U, 7U);
    first.end();
    // An attribute type carrying NLA_F_NESTED still names IFA_FLAGS; an address removed (RTM_DELADDR).
    first.begin(kDelAddr, 7U);
    first.address_head(kInet6, 128U, 0x20U, 253U, 5U);
    first.attribute(kIfaAddress, kV6, 16U);
    const u32 nested = 0x40U;
    first.attribute(static_cast<u16>(kIfaFlags | 0x8000U), &nested, 4U);
    first.end();

    NetlinkAddress records[8];
    usize count = 0U;
    REQUIRE(walk(first, 7U, records, count) == NetlinkWalk::More);
    REQUIRE(count == 3U);
    CHECK(records[0].added);
    CHECK(records[0].family == kInet6);
    CHECK(records[0].prefix_length == 64U);
    CHECK(records[0].index == 3U);
    CHECK(records[0].flags == 0x801U);
    CHECK(records[0].address_length == 16U);
    CHECK(std::memcmp(records[0].address, kV6, 16U) == 0);
    CHECK(records[1].family == kInet);
    CHECK(records[1].flags == 0x80U);
    CHECK(records[1].address_length == 4U);
    CHECK(std::memcmp(records[1].address, kV4Local, 4U) == 0);
    CHECK_FALSE(records[2].added);
    CHECK(records[2].scope == 253U);
    CHECK(records[2].flags == 0x40U);

    Netlink second;
    second.done(8U); // another sequence's end: not this dump's
    second.begin(kNewAddr, 7U);
    second.address_head(kInet6, 64U, 0U, 0U, 6U);
    second.attribute(kIfaAddress, kV6, 16U);
    second.end();
    second.done(7U);
    REQUIRE(walk(second, 7U, records, count) == NetlinkWalk::Done);
    CHECK(count == 4U);
    CHECK(records[3].index == 6U);

    // The kernel's notifications carry sequence 0.
    Netlink notice;
    notice.begin(kDelAddr, 0U, 0U);
    notice.address_head(kInet, 24U, 0U, 0U, 2U);
    notice.attribute(kIfaAddress, kV4Peer, 4U);
    notice.end();
    count = 0U;
    CHECK(walk(notice, 0U, records, count) == NetlinkWalk::More);
    CHECK(count == 1U);
    CHECK_FALSE(records[0].added);
    count = 0U;
    CHECK(walk(notice, 7U, records, count) == NetlinkWalk::More);
    CHECK(count == 0U);
}

TEST_CASE("Netlink: attributes of the wrong size or family are left out, and records past the table are read and "
          "dropped",
          "[net][ice][ice-gather][netlink][net-reach]")
{
    Netlink message;
    message.begin(kNewAddr, 1U);
    message.address_head(kInet6, 64U, 0x02U, 0U, 3U);
    message.attribute(kIfaAddress, kV6, 15U);     // not 16 bytes
    message.attribute(kIfaAddress, kV4Local, 4U); // IPv4's length in an IPv6 message
    const u16 narrow = 0x0FFFU;
    message.attribute(kIfaFlags, &narrow, 2U); // not 32 bits: ifaddrmsg's flags stand
    message.end();
    message.begin(kNewAddr, 1U);
    message.address_head(7U, 0U, 0U, 0U, 3U); // a family with no address length
    message.attribute(kIfaAddress, kV4Local, 4U);
    message.end();
    message.begin(kNewAddr, 1U); // no attributes at all, its length not a multiple of 4 past the head
    message.address_head(kInet, 8U, 0U, 0U, 1U);
    message.put16(0U);
    message.end(message.size - message.open);
    NetlinkAddress records[8];
    usize count = 0U;
    REQUIRE(walk(message, 1U, records, count) == NetlinkWalk::More);
    REQUIRE(count == 3U);
    CHECK(records[0].address_length == 0U);
    CHECK(records[0].flags == 0x02U);
    CHECK(records[1].address_length == 0U);
    CHECK(records[2].address_length == 0U);

    Netlink many;
    for (u32 index = 0U; index < 10U; ++index)
    {
        many.begin(kNewAddr, 1U);
        many.address_head(kInet, 24U, 0U, 0U, index);
        many.attribute(kIfaAddress, kV4Local, 4U);
        many.end();
    }
    many.done(1U);
    NetlinkAddress four[4];
    count = 0U;
    CHECK(walk(many, 1U, four, count) == NetlinkWalk::Done);
    CHECK(count == 4U);
    CHECK(four[3].index == 3U);
}

TEST_CASE("Netlink: malformed messages, errors, overruns and interrupted dumps fail or restart the walk",
          "[net][ice][ice-gather][netlink][net-reach]")
{
    NetlinkAddress records[4];
    const auto result = [&](const Netlink& message)
    {
        usize count = 0U;
        return walk(message, 1U, records, count);
    };
    Netlink good;
    good.begin(kNewAddr, 1U);
    good.address_head(kInet6, 64U, 0U, 0U, 3U);
    good.attribute(kIfaAddress, kV6, 16U);
    good.end();
    REQUIRE(result(good) == NetlinkWalk::More);

    Netlink shorter = good; // a length under the header
    shorter.end(15U);
    CHECK(result(shorter) == NetlinkWalk::Failed);
    Netlink longer = good; // a length past the datagram
    longer.end(good.size + 4U);
    CHECK(result(longer) == NetlinkWalk::Failed);
    Netlink trailing = good; // bytes after the last message, fewer than a header
    trailing.put32(0U);
    trailing.put32(0U);
    CHECK(result(trailing) == NetlinkWalk::Failed);
    Netlink cut; // an address message shorter than its ifaddrmsg, last in the datagram
    cut.begin(kNewAddr, 1U);
    cut.put32(0x0AU);
    cut.end();
    CHECK(result(cut) == NetlinkWalk::Failed);
    Netlink tiny = good; // an attribute shorter than its own head
    tiny.size = good.size - 20U;
    tiny.put16(3U);
    tiny.put16(kIfaAddress);
    tiny.end();
    CHECK(result(tiny) == NetlinkWalk::Failed);
    Netlink past = good; // an attribute whose length leaves its message
    past.size = good.size - 20U;
    past.put16(24U);
    past.put16(kIfaAddress);
    past.put(kV6, 16U);
    past.end();
    CHECK(result(past) == NetlinkWalk::Failed);

    Netlink refused; // NLMSG_ERROR with -EPERM fails; with 0 it acknowledges; cut short it fails
    refused.begin(2U, 1U);
    refused.put32(static_cast<u32>(-1));
    refused.end();
    CHECK(result(refused) == NetlinkWalk::Failed);
    Netlink acknowledged;
    acknowledged.begin(2U, 1U);
    acknowledged.put32(0U);
    acknowledged.end();
    CHECK(result(acknowledged) == NetlinkWalk::Done);
    Netlink bare;
    bare.begin(2U, 1U);
    bare.end();
    CHECK(result(bare) == NetlinkWalk::Failed);
    Netlink overrun;
    overrun.begin(4U, 1U);
    overrun.end();
    CHECK(result(overrun) == NetlinkWalk::Failed);
    // Another sequence's malformed message is still malformed: the datagram cannot be walked past it.
    Netlink foreign = good;
    foreign.begin(kNewAddr, 9U);
    foreign.end(9U);
    CHECK(result(foreign) == NetlinkWalk::Failed);

    // NLM_F_DUMP_INTR on any message of the dump, its end included: the dump restarts.
    Netlink interrupted;
    interrupted.begin(kNewAddr, 1U, 2U | 16U);
    interrupted.address_head(kInet6, 64U, 0U, 0U, 3U);
    interrupted.attribute(kIfaAddress, kV6, 16U);
    interrupted.end();
    CHECK(result(interrupted) == NetlinkWalk::Interrupted);
    Netlink ended = good;
    ended.done(1U, 2U | 16U);
    CHECK(result(ended) == NetlinkWalk::Interrupted);
    Netlink empty;
    CHECK(result(empty) == NetlinkWalk::More);
}

TEST_CASE("ICE gathering: the host's own addresses", "[net][ice][ice-gather][net-reach]")
{
    HostAddress addresses[128];
    const isize total = host_addresses(addresses);
    REQUIRE(total >= 1);
    const usize count = (static_cast<usize>(total) < 128U) ? static_cast<usize>(total) : 128U;
    bool loopback = false;
    for (usize index = 0U; index < count; ++index)
    {
        loopback = loopback || (addresses[index].address == IpAddress::v4_loopback() &&
                                addresses[index].link == HostLink::Loopback);
    }
    CHECK(loopback);
    // A shorter list gets the count still.
    HostAddress one[1];
    CHECK(host_addresses(one) == total);

    IceGathered candidates[kIceMaxLocal];
    const usize chosen = ice_host_candidates(ConstSpan<HostAddress>(addresses, count), false, candidates);
    for (usize index = 0U; index < chosen; ++index)
    {
        CHECK(!candidates[index].address.address.is_loopback());
        UdpOptions options;
        options.bind = candidates[index].address;
        options.dual_stack = false;
        SocketError error = SocketError::Failed;
        UdpSocket socket = UdpSocket::open(options, error);
        char text[64] = {};
        static_cast<void>(format_endpoint(options.bind, Span<char>(text, sizeof(text) - 1U)));
        INFO("binding " << text);
        CHECK(error == SocketError::None);
        CHECK(socket.local_endpoint().port != 0U);
    }
}

namespace
{

// RFC 4787: endpoint-independent or address-and-port-dependent mapping, endpoint-independent filtering, mappings that
// expire after `timeout` without outbound traffic.
struct Nat
{
    bool symmetric = false;
    u64 timeout = 0U; // 0: never
    IpAddress external = IpAddress::v4(203, 0, 113, 1);
    u16 next_port = 40000U;
    struct Flow
    {
        Endpoint internal;
        Endpoint remote;
        Endpoint external;
        u64 used = 0U;
    };
    FixedArray<Flow, 64> flows;

    [[nodiscard]] bool live(const Flow& flow, u64 now) const { return timeout == 0U || now - flow.used < timeout; }

    Endpoint map(const Endpoint& internal, const Endpoint& remote, u64 now)
    {
        for (Flow& flow : flows)
        {
            if (flow.internal == internal && (!symmetric || flow.remote == remote) && live(flow, now))
            {
                flow.used = now;
                return flow.external;
            }
        }
        REQUIRE(!flows.full());
        flows.push_back(Flow{internal, remote, Endpoint{external, next_port++}, now});
        return flows.back().external;
    }

    bool inbound(const Endpoint& to, u64 now, Endpoint& internal) const
    {
        for (const Flow& flow : flows)
        {
            if (flow.external == to && live(flow, now))
            {
                internal = flow.internal;
                return true;
            }
        }
        return false;
    }
};

enum class Mode : u8
{
    Answer,  // RFC 8489: XOR-MAPPED-ADDRESS
    Classic, // RFC 3489: MAPPED-ADDRESS and CHANGED-ADDRESS, comprehension-required
    Silent,
    Redirect,    // 300 with ALTERNATE-SERVER
    ServerError, // 500 to the first `errors` requests
};

struct Server
{
    Endpoint at;
    Mode mode = Mode::Answer;
    u32 drop = 0U;   // requests dropped before any is answered
    u32 errors = 0U; // ServerError: 500s before an answer
    u32 received = 0U;
    FixedArray<u64, 64> arrivals;
};

struct Packet
{
    u64 at = 0U;
    u64 order = 0U;
    Endpoint from;
    Endpoint to;
    u8 bytes[256] = {};
    usize size = 0U;
};

struct Lab
{
    IceGatherConfig config;
    Endpoint servers[2];
    Server stun[2];
    usize server_count = 1U;
    FixedArray<Endpoint, 4> bases;
    bool natted = true;
    Nat nat;
    u64 now = 0U;
    u64 latency = 10U * kMs;
    u8 seed[crd::crypto::kPrfKeyBytes] = {7U};
    FixedArray<Packet, 256> wire;
    FixedArray<IceGathered, 32> found;
    bool ignores = false; // datagrams the gatherer ignores are expected (a lost base's late answers): counted
    usize ignored = 0U;
    u64 order = 0U;
    u8 out[512] = {};

    explicit Lab(usize count = 1U, Mode mode = Mode::Answer) : server_count(count)
    {
        servers[0] = endpoint("192.0.2.10:3478");
        servers[1] = endpoint("198.51.100.10:3478");
        for (usize index = 0U; index < 2U; ++index)
        {
            stun[index].at = servers[index];
            stun[index].mode = mode;
        }
        config.servers = ConstSpan<Endpoint>(servers, count);
        config.entropy_seed = seed;
        bases.push_back(endpoint("10.0.0.1:5000"));
    }

    std::unique_ptr<IceGatherer> make()
    {
        auto gatherer = std::make_unique<IceGatherer>(config);
        REQUIRE(gatherer->ready());
        for (usize index = 0U; index < bases.size(); ++index)
        {
            IceGathered base;
            base.address = bases[index];
            base.base = bases[index];
            base.local_preference = static_cast<u16>(65535U - index * kIceHostPreferenceStride);
            REQUIRE(gatherer->add_base(base));
        }
        return gatherer;
    }

    void push(const Endpoint& from, const Endpoint& to, ConstSpan<u8> bytes)
    {
        REQUIRE(!wire.full());
        Packet packet;
        packet.at = now + latency;
        packet.order = order++;
        packet.from = from;
        packet.to = to;
        REQUIRE(bytes.size() <= sizeof(packet.bytes));
        std::memcpy(packet.bytes, bytes.data(), bytes.size());
        packet.size = bytes.size();
        wire.push_back(packet);
    }

    void answer(Server& server, const Packet& packet)
    {
        ++server.received;
        if (!server.arrivals.full())
        {
            server.arrivals.push_back(now);
        }
        if (server.drop != 0U)
        {
            --server.drop;
            return;
        }
        StunMessage request;
        REQUIRE(request.parse(ConstSpan<u8>(packet.bytes, packet.size)) == StunRefusal::None);
        CHECK(request.klass() == StunClass::Request);
        usize at = 0U;
        StunAttribute attribute;
        CHECK(!request.next(at, attribute)); // section 5.1.1.2 and RFC 5389 section 12.1: no attributes
        u8 bytes[256];
        const Mode mode = (server.mode == Mode::ServerError && server.errors == 0U) ? Mode::Answer : server.mode;
        switch (mode)
        {
            case Mode::Answer:
            {
                const ConstSpan<u8> reply = stun_answer_binding(ConstSpan<u8>(packet.bytes, packet.size), packet.from,
                                                                StunServerConfig{}, bytes);
                REQUIRE(!reply.empty());
                push(server.at, packet.from, reply);
                return;
            }
            case Mode::Classic:
            {
                StunWriter writer(bytes, kStunMethodBinding, StunClass::Success, request.id());
                REQUIRE(writer.add_address(kStunAttributeMappedAddress, packet.from, false));
                REQUIRE(writer.add_address(0x0005U, server.at, false)); // CHANGED-ADDRESS
                REQUIRE(writer.add_address(0x0004U, server.at, false)); // SOURCE-ADDRESS
                push(server.at, packet.from, writer.bytes());
                return;
            }
            case Mode::Redirect:
            {
                StunWriter writer(bytes, kStunMethodBinding, StunClass::Error, request.id());
                REQUIRE(writer.add_error_code(kStunErrorTryAlternate, ConstSpan<u8>()));
                REQUIRE(writer.add_address(kStunAttributeAlternateServer, servers[1], false));
                push(server.at, packet.from, writer.bytes());
                return;
            }
            case Mode::ServerError:
            {
                --server.errors;
                StunWriter writer(bytes, kStunMethodBinding, StunClass::Error, request.id());
                REQUIRE(writer.add_error_code(kStunErrorServerError, ConstSpan<u8>()));
                push(server.at, packet.from, writer.bytes());
                return;
            }
            case Mode::Silent:
                return;
        }
    }

    void send(const IceTransmit& transmit)
    {
        const Endpoint from = natted ? nat.map(transmit.from, transmit.to, now) : transmit.from;
        push(from, transmit.to, transmit.bytes);
    }

    void deliver(IceGatherer& gatherer)
    {
        while (true)
        {
            isize best = -1;
            for (usize index = 0U; index < wire.size(); ++index)
            {
                const Packet& packet = wire[index];
                if (packet.at <= now && (best < 0 || packet.at < wire[static_cast<usize>(best)].at ||
                                         (packet.at == wire[static_cast<usize>(best)].at &&
                                          packet.order < wire[static_cast<usize>(best)].order)))
                {
                    best = static_cast<isize>(index);
                }
            }
            if (best < 0)
            {
                return;
            }
            const Packet packet = wire[static_cast<usize>(best)];
            wire.swap_remove(static_cast<usize>(best));
            bool handled = false;
            for (usize index = 0U; index < server_count; ++index)
            {
                if (packet.to == stun[index].at)
                {
                    answer(stun[index], packet);
                    handled = true;
                }
            }
            Endpoint base = packet.to;
            if (handled || (natted && !nat.inbound(packet.to, now, base)))
            {
                continue;
            }
            IceGathered candidate;
            const IceGatherResult result =
                gatherer.on_datagram(base, packet.from, ConstSpan<u8>(packet.bytes, packet.size), now, candidate);
            CHECK((ignores || result != IceGatherResult::Ignored));
            ignored += (result == IceGatherResult::Ignored) ? 1U : 0U;
            if (result == IceGatherResult::Candidate)
            {
                REQUIRE(!found.full());
                found.push_back(candidate);
            }
        }
    }

    void run(IceGatherer& gatherer, u64 until)
    {
        for (usize guard = 0U;; ++guard)
        {
            REQUIRE(guard < 100000U);
            for (usize polls = 0U;; ++polls)
            {
                REQUIRE(polls < 100U);
                const IceTransmit transmit = gatherer.poll(now, out);
                if (transmit.bytes.empty())
                {
                    break;
                }
                send(transmit);
            }
            u64 next = gatherer.deadline_ns();
            for (const Packet& packet : wire)
            {
                next = (packet.at < next) ? packet.at : next;
            }
            if (next > until)
            {
                now = until;
                return;
            }
            REQUIRE(next >= now);
            now = next;
            deliver(gatherer);
        }
    }
};

} // namespace

TEST_CASE("ICE gathering: a server-reflexive candidate per base and server, paced by Ta",
          "[net][ice][ice-gather][net-reach]")
{
    Lab lab(2U);
    lab.bases.push_back(endpoint("10.0.0.2:5001"));
    lab.bases.push_back(endpoint("[2001:db8::1]:5002")); // no IPv6 server: no binding
    auto gatherer = lab.make();
    CHECK(gatherer->binding_count() == 4U);
    CHECK(!gatherer->done());
    lab.run(*gatherer, 2U * kSecond);
    CHECK(gatherer->done());
    REQUIRE(lab.found.size() == 4U);
    for (const IceGathered& candidate : lab.found)
    {
        CHECK(candidate.type == IceCandidateType::ServerReflexive);
        CHECK(candidate.address.address == lab.nat.external);
        const usize base = (candidate.base == lab.bases[0]) ? 0U : 1U;
        const usize server = (candidate.server == lab.servers[0]) ? 0U : 1U;
        CHECK(candidate.base == lab.bases[base]);
        CHECK(candidate.server == lab.servers[server]);
        CHECK(candidate.local_preference == 65535U - base * kIceHostPreferenceStride - 1U - server);
    }
    // Four first requests, one per Ta: 0, 50, 100 and 150 ms.
    CHECK(lab.stun[0].arrivals[0] == 10U * kMs);
    CHECK(lab.stun[1].arrivals[0] == 60U * kMs);
    CHECK(lab.stun[0].arrivals[1] == 110U * kMs);
    CHECK(lab.stun[1].arrivals[1] == 160U * kMs);
}

TEST_CASE("ICE gathering: no NAT, no candidate and no keepalive", "[net][ice][ice-gather][net-reach]")
{
    Lab lab;
    lab.natted = false;
    lab.bases[0] = endpoint("203.0.113.50:5000");
    auto gatherer = lab.make();
    lab.run(*gatherer, 60U * kSecond);
    CHECK(gatherer->done());
    CHECK(lab.found.empty());
    CHECK(lab.stun[0].received == 1U);
    CHECK(gatherer->deadline_ns() == kNeverNs);
}

TEST_CASE("ICE gathering: lost requests are retransmitted on the gathering RTO", "[net][ice][ice-gather][net-reach]")
{
    Lab lab;
    lab.stun[0].drop = 2U;
    auto gatherer = lab.make();
    lab.run(*gatherer, 5U * kSecond);
    REQUIRE(lab.found.size() == 1U);
    // Section 14.3: RTO = MAX(500 ms, Ta x 1); the second send 500 ms after the first, the third 1 s after that.
    REQUIRE(lab.stun[0].arrivals.size() >= 3U);
    CHECK(lab.stun[0].arrivals[1] - lab.stun[0].arrivals[0] == 500U * kMs);
    CHECK(lab.stun[0].arrivals[2] - lab.stun[0].arrivals[1] == 1000U * kMs);
}

TEST_CASE("ICE gathering: the RTO grows with the bindings gathered", "[net][ice][ice-gather][net-reach]")
{
    Lab lab(2U, Mode::Silent);
    lab.bases.push_back(endpoint("10.0.0.9:6001"));
    lab.bases.push_back(endpoint("10.0.0.9:6002"));
    lab.bases.push_back(endpoint("10.0.0.9:6003"));
    lab.config.ta_ns = 100U * kMs;
    auto gatherer = lab.make();
    lab.run(*gatherer, 3U * kSecond);
    // Eight bindings at Ta = 100 ms: RTO = MAX(500 ms, 800 ms).
    CHECK(lab.stun[0].arrivals[1] == lab.stun[0].arrivals[0] + 200U * kMs); // the next binding's first request
    CHECK(lab.stun[0].arrivals.size() >= 5U);
    CHECK(lab.stun[0].arrivals[4] == lab.stun[0].arrivals[0] + 800U * kMs); // the first one's retransmission
}

TEST_CASE("ICE gathering: a silent server ends its binding and is never refreshed", "[net][ice][ice-gather][net-reach]")
{
    Lab lab(1U, Mode::Silent);
    auto gatherer = lab.make();
    lab.run(*gatherer, 120U * kSecond);
    CHECK(gatherer->done());
    CHECK(lab.found.empty());
    CHECK(lab.stun[0].received == lab.config.stun.requests); // Rc sends, then nothing
    CHECK(gatherer->deadline_ns() == kNeverNs);
}

TEST_CASE("ICE gathering: a classic RFC 3489 server's MAPPED-ADDRESS", "[net][ice][ice-gather][net-reach]")
{
    Lab lab(1U, Mode::Classic);
    auto gatherer = lab.make();
    lab.run(*gatherer, 2U * kSecond);
    REQUIRE(lab.found.size() == 1U);
    CHECK(lab.found[0].address.address == lab.nat.external);
}

TEST_CASE("ICE gathering: ALTERNATE-SERVER is ignored and 5xx retried in a new transaction",
          "[net][ice][ice-gather][net-reach]")
{
    SECTION("a 300 fails the binding; the alternate is never asked")
    {
        Lab lab(1U, Mode::Redirect);
        lab.server_count = 2U; // the alternate listens, but is not configured
        auto gatherer = lab.make();
        lab.run(*gatherer, 60U * kSecond);
        CHECK(gatherer->done());
        CHECK(lab.found.empty());
        CHECK(lab.stun[0].received == 1U);
        CHECK(lab.stun[1].received == 0U);
    }
    SECTION("500s are resent at most four times, each a Ta-paced new transaction")
    {
        Lab lab(1U, Mode::ServerError);
        lab.stun[0].errors = 4U;
        auto gatherer = lab.make();
        lab.run(*gatherer, 2U * kSecond);
        REQUIRE(lab.found.size() == 1U);
        CHECK(lab.stun[0].received == 5U);
        Lab worse(1U, Mode::ServerError);
        worse.stun[0].errors = 5U;
        auto failing = worse.make();
        worse.run(*failing, 60U * kSecond);
        CHECK(failing->done());
        CHECK(worse.found.empty());
        CHECK(worse.stun[0].received == 5U);
    }
}

TEST_CASE("ICE gathering: a response from elsewhere or to another base is not taken",
          "[net][ice][ice-gather][net-reach]")
{
    Lab lab;
    lab.stun[0].mode = Mode::Silent;
    auto gatherer = lab.make();
    const IceTransmit request = gatherer->poll(0U, lab.out);
    REQUIRE(!request.bytes.empty());
    StunMessage message;
    REQUIRE(message.parse(request.bytes) == StunRefusal::None);
    u8 reply[128];
    StunWriter writer(reply, kStunMethodBinding, StunClass::Success, message.id());
    REQUIRE(writer.add_address(kStunAttributeXorMappedAddress, endpoint("198.18.0.1:7"), true));
    IceGathered candidate;
    CHECK(gatherer->on_datagram(lab.bases[0], endpoint("192.0.2.66:3478"), writer.bytes(), kMs, candidate) ==
          IceGatherResult::Taken);
    CHECK(gatherer->on_datagram(endpoint("10.0.0.3:5000"), lab.servers[0], writer.bytes(), kMs, candidate) ==
          IceGatherResult::Taken);
    // Not this gatherer's transaction: the agent's.
    StunId other;
    other.bytes[0] = 1U;
    StunWriter stranger(reply, kStunMethodBinding, StunClass::Success, other);
    CHECK(gatherer->on_datagram(lab.bases[0], lab.servers[0], stranger.bytes(), kMs, candidate) ==
          IceGatherResult::Ignored);
    CHECK(gatherer->on_datagram(lab.bases[0], lab.servers[0], request.bytes, kMs, candidate) ==
          IceGatherResult::Ignored); // a request
    CHECK(!gatherer->done());
    // The real answer is still taken.
    StunWriter real(reply, kStunMethodBinding, StunClass::Success, message.id());
    REQUIRE(real.add_address(kStunAttributeXorMappedAddress, endpoint("198.18.0.1:7"), true));
    CHECK(gatherer->on_datagram(lab.bases[0], lab.servers[0], real.bytes(), kMs, candidate) ==
          IceGatherResult::Candidate);
    CHECK(candidate.address == endpoint("198.18.0.1:7"));
    CHECK(gatherer->done());
}

TEST_CASE("ICE gathering: keepalives hold the NAT mapping and report a rebinding", "[net][ice][ice-gather][net-reach]")
{
    Lab lab;
    lab.nat.timeout = 30U * kSecond;
    auto gatherer = lab.make();
    lab.run(*gatherer, 120U * kSecond);
    REQUIRE(lab.found.size() == 1U); // refreshed every 15 s: the mapping never lapsed
    CHECK(lab.stun[0].received == 8U);
    CHECK(lab.nat.flows.size() == 1U);

    // The NAT forgets the mapping (a reboot): the next refresh reports a new address, one step below.
    lab.nat.flows.clear();
    lab.run(*gatherer, 140U * kSecond);
    REQUIRE(lab.found.size() == 2U);
    CHECK(!(lab.found[1].address == lab.found[0].address));
    CHECK(lab.found[1].local_preference == lab.found[0].local_preference - kIceMaxServers);

    // ICE completed: no more keepalives.
    const u32 received = lab.stun[0].received;
    gatherer->stop();
    lab.run(*gatherer, 300U * kSecond);
    CHECK(lab.stun[0].received == received);
    CHECK(gatherer->deadline_ns() == kNeverNs);
}

TEST_CASE("ICE gathering: a base and server report at most kIceMaxMappings mappings, each its own preference",
          "[net][ice][ice-gather][net-reach]")
{
    Lab lab;
    auto gatherer = lab.make();
    lab.run(*gatherer, kSecond);
    REQUIRE(lab.found.size() == 1U);
    for (u32 round = 1U; round <= 300U; ++round) // past the count a byte would wrap at
    {
        lab.nat.flows.clear(); // the NAT forgets: the next refresh maps anew
        lab.run(*gatherer, kSecond + round * (lab.config.refresh_ns + 100U * kMs));
    }
    CHECK(lab.found.size() == kIceMaxMappings);
    for (usize index = 0U; index < lab.found.size(); ++index)
    {
        CHECK(lab.found[index].local_preference == 65535U - 1U - index * kIceMaxServers);
    }
}

TEST_CASE("ICE gathering: without keepalives the mapping lapses", "[net][ice][ice-gather][net-reach]")
{
    Lab lab;
    lab.nat.timeout = 30U * kSecond;
    lab.config.refresh_ns = 60U * kSecond;
    auto gatherer = lab.make();
    lab.run(*gatherer, 70U * kSecond);
    // The refresh came after the mapping lapsed: the NAT gave a new one, reported as a second candidate.
    CHECK(lab.found.size() == 2U);
}

TEST_CASE("ICE gathering: a symmetric NAT's mapping per server", "[net][ice][ice-gather][net-reach]")
{
    Lab lab(2U);
    lab.nat.symmetric = true;
    auto gatherer = lab.make();
    lab.run(*gatherer, 2U * kSecond);
    REQUIRE(lab.found.size() == 2U);
    CHECK(!(lab.found[0].address == lab.found[1].address));
    CHECK(lab.found[0].local_preference != lab.found[1].local_preference);
}

TEST_CASE("ICE gathering: QUIC address discovery's reports", "[net][ice][ice-gather][net-reach]")
{
    Lab lab(1U);
    auto gatherer = lab.make();
    const Endpoint peer = endpoint("198.51.100.77:443");
    IceGathered candidate;
    REQUIRE(gatherer->on_observed_address(lab.bases[0], peer, endpoint("203.0.113.9:6000"), candidate));
    CHECK(candidate.type == IceCandidateType::ServerReflexive);
    CHECK(candidate.base == lab.bases[0]);
    CHECK(candidate.server == peer);
    CHECK(candidate.local_preference == 65535U - 1U - 1U); // the server slot after the one STUN server
    CHECK(!gatherer->on_observed_address(lab.bases[0], peer, endpoint("203.0.113.9:6000"), candidate)); // repeated
    CHECK(!gatherer->on_observed_address(lab.bases[0], peer, lab.bases[0], candidate));                 // no NAT
    CHECK(!gatherer->on_observed_address(endpoint("10.9.9.9:1"), peer, endpoint("203.0.113.9:6000"), candidate));
    REQUIRE(gatherer->on_observed_address(lab.bases[0], peer, endpoint("203.0.113.9:6001"), candidate)); // rebound
    CHECK(candidate.local_preference == 65535U - 1U - 1U - kIceMaxServers);
    // Peers take server slots until the table is full.
    for (u16 index = 0U; index < kIceMaxServers - 2U; ++index)
    {
        Endpoint other = peer;
        other.port = static_cast<u16>(1000U + index);
        CHECK(gatherer->on_observed_address(lab.bases[0], other, endpoint("203.0.113.9:6000"), candidate));
    }
    Endpoint last = peer;
    last.port = 9U;
    CHECK(!gatherer->on_observed_address(lab.bases[0], last, endpoint("203.0.113.9:6000"), candidate));
    CHECK(!gatherer->done()); // reports gather nothing a STUN binding owes: its request is still due
}

TEST_CASE("ICE gathering: a lost base ends its bindings at once, gathers nothing more and is never refreshed",
          "[net][ice][ice-gather][net-reach]")
{
    Lab lab(2U);
    lab.bases.push_back(endpoint("10.0.0.2:5001"));
    lab.nat.timeout = 30U * kSecond;
    auto gatherer = lab.make();
    REQUIRE(gatherer->binding_count() == 4U);
    lab.ignores = true;
    // The first base's first request leaves (0 ms); then the base leaves the host before it is answered (20 ms), its
    // second binding not yet started.
    lab.run(*gatherer, 5U * kMs);
    const u64 revision = gatherer->revision();
    REQUIRE(gatherer->lose_base(lab.bases[0]));
    CHECK(gatherer->revision() != revision);
    CHECK(!gatherer->lose_base(lab.bases[0]));           // already lost
    CHECK(!gatherer->lose_base(endpoint("10.9.9.9:1"))); // unknown
    lab.run(*gatherer, 2U * kSecond);
    // Its first transactions ended with it: end-of-candidates waits for none of them.
    CHECK(gatherer->done());
    CHECK(lab.ignored == 1U);          // the answer to its request in flight
    CHECK(lab.stun[1].received == 1U); // its second binding never started: server 1 heard the other base alone
    REQUIRE(lab.found.size() == 2U);
    for (const IceGathered& candidate : lab.found)
    {
        CHECK(candidate.base == lab.bases[1]); // the lost base's late answers are no candidates
    }
    // Two minutes: the second base's bindings are refreshed every 15 s, the lost one's never.
    const u32 first = lab.stun[0].received + lab.stun[1].received;
    lab.run(*gatherer, 122U * kSecond);
    CHECK(lab.stun[0].received + lab.stun[1].received - first == 2U * 8U);
    CHECK(lab.found.size() == 2U);
    // A QUIC peer's report for it is no candidate, and it is not added again when its address returns.
    IceGathered candidate;
    CHECK(!gatherer->on_observed_address(lab.bases[0], endpoint("198.51.100.77:443"), endpoint("203.0.113.9:6000"),
                                         candidate));
    CHECK(gatherer->on_observed_address(lab.bases[1], endpoint("198.51.100.77:443"), endpoint("203.0.113.9:6000"),
                                        candidate));
    IceGathered host;
    host.address = lab.bases[0];
    host.base = lab.bases[0];
    CHECK(!gatherer->add_base(host));
}

TEST_CASE("ICE gathering: add_base refuses what is not a bound host candidate", "[net][ice][ice-gather][net-reach]")
{
    Lab lab;
    lab.bases.clear();
    auto gatherer = lab.make();
    CHECK(gatherer->done()); // nothing to gather
    IceGathered base;
    base.address = endpoint("10.0.0.1:0");
    base.base = base.address;
    CHECK(!gatherer->add_base(base)); // no port
    base.address.port = 5000U;
    base.base = endpoint("10.0.0.2:5000");
    CHECK(!gatherer->add_base(base)); // its base is another address
    base.base = base.address;
    base.type = IceCandidateType::ServerReflexive;
    CHECK(!gatherer->add_base(base));
    base.type = IceCandidateType::Host;
    CHECK(gatherer->add_base(base));
    CHECK(!gatherer->add_base(base)); // known
    gatherer->stop();
    base.address.port = 5001U;
    base.base = base.address;
    CHECK(!gatherer->add_base(base));
}

TEST_CASE("ICE gathering: a Binding over real loopback sockets", "[net][ice][ice-gather][net-reach]")
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    SocketError error = SocketError::Failed;
    UdpSocket server = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);

    const Endpoint servers[] = {server.local_endpoint()};
    IceGatherConfig config;
    config.servers = servers;
    IceGatherer gatherer(config);
    REQUIRE(gatherer.ready());
    IceGathered base;
    base.address = client.local_endpoint();
    base.base = base.address;
    REQUIRE(gatherer.add_base(base));
    u8 out[256];
    const IceTransmit request = gatherer.poll(0U, out);
    REQUIRE(!request.bytes.empty());
    CHECK(request.to == server.local_endpoint());
    const OutgoingDatagram sent[] = {{request.bytes, request.to}};
    REQUIRE(client.send(sent).count == 1U);

    u8 storage[2048];
    ReceivedDatagram slot;
    slot.storage = Span<u8>(storage);
    REQUIRE(server.wait_readable(2'000'000'000U));
    REQUIRE(server.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U);
    u8 reply[256];
    const ConstSpan<u8> answer =
        stun_answer_binding(ConstSpan<u8>(storage, slot.size), slot.peer, StunServerConfig{}, reply);
    REQUIRE(!answer.empty());
    const OutgoingDatagram back[] = {{answer, slot.peer}};
    REQUIRE(server.send(back).count == 1U);

    REQUIRE(client.wait_readable(2'000'000'000U));
    ReceivedDatagram received;
    received.storage = Span<u8>(storage);
    REQUIRE(client.receive(Span<ReceivedDatagram>(&received, 1U)).count == 1U);
    IceGathered candidate;
    // Loopback has no NAT: the mapped address is the base, which ends the binding with no candidate.
    CHECK(gatherer.on_datagram(base.address, received.peer, ConstSpan<u8>(storage, received.size), kMs, candidate) ==
          IceGatherResult::Taken);
    CHECK(gatherer.done());
    CHECK(gatherer.deadline_ns() == kNeverNs);
}
