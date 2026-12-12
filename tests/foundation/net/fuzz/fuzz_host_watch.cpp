// crd-fuzz-net-host-watch: the host watch's two readers of crd-net (NET-REACH;
// docs/design/network-foundation.md#host-watch) under the bounded fuzz harness (REPO.DEV.9;
// docs/design/test-instruments.md).
//
// Input: one byte of control, its low bit choosing the reader. Routing messages (bit 0 clear): the rest is one read
// of an Apple routing socket. Two reads of addresses (bit 0 set): the rest is two bytes an address (one of eight
// addresses, two of them link-local in two scopes, on one of four interfaces, with its state), the first
// control / 2 of them the last read and the others the new one, up to 70 each so that the cut to kHostWatchAddresses
// is reached.
//
// Oracles. route_notice never reads past its bytes and reads the same one byte off its alignment; a routing message
// before any read, or after a well-formed one, keeps a malformed or interface verdict and turns none into the
// message's own; a well-formed read cut by its last byte is malformed. host_address_changes matches
// a model that pairs the k-th occurrence of an address in the last read with its k-th in the new one (removed: an
// occurrence past the new read's count; added: past the last read's; changed: a pair whose state differs), in the
// contract's order, and a smaller table changes no count and holds the first changes.
#include <crd/fuzz/harness.hpp>
#include <crd/net/host_watch.hpp>

#include <cstring>

namespace
{
using crd::u16;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::net;

constexpr usize kMaxRead = 2048U;
constexpr usize kMaxList = 70U;
constexpr usize kMessage = 16U;

void route_message(u8* out, u8 type)
{
    const u16 length = kMessage;
    std::memcpy(out, &length, sizeof(length));
    out[2] = 5U;
    out[3] = type;
    std::memset(out + 4, 0, kMessage - 4U);
}

void fuzz_route(ConstSpan<u8> bytes)
{
    const RouteNotice notice = route_notice(bytes);
    static u8 shifted[kMaxRead + 2U * kMessage + 1U];
    std::memcpy(shifted + 1U, bytes.data(), bytes.size());
    CRD_FUZZ_REQUIRE(route_notice(ConstSpan<u8>(shifted + 1U, bytes.size())) == notice);
    for (const u8 type : {u8{0x01U}, u8{0x0CU}})
    {
        const RouteNotice with_type = (type == 0x0CU) ? RouteNotice::Interfaces : RouteNotice::None;
        // A message before the read: the walk reaches the read's first byte at a boundary.
        route_message(shifted + 1U, type);
        std::memcpy(shifted + 1U + kMessage, bytes.data(), bytes.size());
        const RouteNotice before = route_notice(ConstSpan<u8>(shifted + 1U, kMessage + bytes.size()));
        CRD_FUZZ_REQUIRE(before == ((notice == RouteNotice::None) ? with_type : notice));
        // A message after a well-formed read (a malformed one's cut message could take it in).
        if (notice != RouteNotice::Malformed)
        {
            route_message(shifted + 1U + kMessage + bytes.size(), type);
            const RouteNotice after = route_notice(ConstSpan<u8>(shifted + 1U + kMessage, bytes.size() + kMessage));
            CRD_FUZZ_REQUIRE(after == ((notice == RouteNotice::None) ? with_type : notice));
        }
    }
    if (notice != RouteNotice::Malformed && !bytes.empty())
    {
        CRD_FUZZ_REQUIRE(route_notice(ConstSpan<u8>(bytes.data(), bytes.size() - 1U)) == RouteNotice::Malformed);
    }
}

HostAddress address_of(const u8* entry)
{
    static constexpr const char* kTexts[8] = {"192.0.2.1",   "192.0.2.2", "198.51.100.1", "2001:db8::1",
                                              "2001:db8::2", "fd00::1",   "fe80::1%1",    "fe80::1%2"};
    HostAddress address;
    (void)parse_address(kTexts[entry[0] & 7U], address.address);
    address.interface_index = (entry[0] >> 3U) & 3U;
    address.prefix_length = ((entry[1] & 1U) != 0U) ? 64U : 24U;
    address.link = ((entry[1] & 2U) != 0U) ? HostLink::Wireless : HostLink::Wired;
    address.temporary = (entry[1] & 4U) != 0U;
    address.stable_privacy = (entry[1] & 8U) != 0U;
    address.deprecated = (entry[1] & 16U) != 0U;
    address.unusable = (entry[1] & 32U) != 0U;
    return address;
}

[[nodiscard]] bool same_address(const HostAddress& a, const HostAddress& b)
{
    return a.address == b.address && a.interface_index == b.interface_index;
}

[[nodiscard]] bool same(const HostAddress& a, const HostAddress& b)
{
    return same_address(a, b) && a.prefix_length == b.prefix_length && a.link == b.link && a.temporary == b.temporary &&
           a.stable_privacy == b.stable_privacy && a.deprecated == b.deprecated && a.unusable == b.unusable;
}

// The occurrence of list[index]'s address among list[0, index), and the index of its `rank`-th occurrence in `list`
// (list.size() for none).
[[nodiscard]] usize rank_of(ConstSpan<HostAddress> list, usize index)
{
    usize rank = 0U;
    for (usize other = 0U; other < index; ++other)
    {
        rank += same_address(list[other], list[index]) ? 1U : 0U;
    }
    return rank;
}

[[nodiscard]] usize occurrence(ConstSpan<HostAddress> list, const HostAddress& address, usize rank)
{
    for (usize index = 0U; index < list.size(); ++index)
    {
        if (same_address(list[index], address) && rank-- == 0U)
        {
            return index;
        }
    }
    return list.size();
}

void fuzz_changes(const u8 control, ConstSpan<u8> bytes)
{
    const usize entries = bytes.size() / 2U;
    const usize olds = (usize{control} / 2U < entries) ? usize{control} / 2U : entries;
    if (olds > kMaxList || entries - olds > kMaxList)
    {
        return;
    }
    HostAddress before[kMaxList];
    HostAddress after[kMaxList];
    for (usize index = 0U; index < entries; ++index)
    {
        (index < olds ? before[index] : after[index - olds]) = address_of(bytes.data() + 2U * index);
    }
    const ConstSpan<HostAddress> old_list(before, olds);
    const ConstSpan<HostAddress> new_list(after, entries - olds);
    HostAddressEvent events[2U * kMaxList];
    const usize count = host_address_changes(old_list, new_list, Span<HostAddressEvent>(events, 2U * kMaxList));

    const ConstSpan<HostAddress> cut_old(before, (olds < kHostWatchAddresses) ? olds : kHostWatchAddresses);
    const usize news = entries - olds;
    const ConstSpan<HostAddress> cut_new(after, (news < kHostWatchAddresses) ? news : kHostWatchAddresses);
    HostAddressEvent model[2U * kMaxList];
    usize expected = 0U;
    for (usize index = 0U; index < cut_old.size(); ++index)
    {
        if (occurrence(cut_new, cut_old[index], rank_of(cut_old, index)) == cut_new.size())
        {
            model[expected++] = HostAddressEvent{HostAddressChange::Removed, cut_old[index]};
        }
    }
    for (usize index = 0U; index < cut_new.size(); ++index)
    {
        const usize pair = occurrence(cut_old, cut_new[index], rank_of(cut_new, index));
        if (pair == cut_old.size())
        {
            model[expected++] = HostAddressEvent{HostAddressChange::Added, cut_new[index]};
        }
        else if (!same(cut_old[pair], cut_new[index]))
        {
            model[expected++] = HostAddressEvent{HostAddressChange::Changed, cut_new[index]};
        }
    }
    CRD_FUZZ_REQUIRE(count == expected);
    for (usize index = 0U; index < count; ++index)
    {
        CRD_FUZZ_REQUIRE(events[index].change == model[index].change &&
                         same(events[index].address, model[index].address));
    }
    HostAddressEvent few[3];
    CRD_FUZZ_REQUIRE(host_address_changes(old_list, new_list, Span<HostAddressEvent>(few, 3U)) == count);
    for (usize index = 0U; index < count && index < 3U; ++index)
    {
        CRD_FUZZ_REQUIRE(few[index].change == events[index].change && same(few[index].address, events[index].address));
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0U || size > kMaxRead + 1U)
    {
        return 0;
    }
    const ConstSpan<u8> bytes(data + 1U, size - 1U);
    if ((data[0] & 1U) == 0U)
    {
        fuzz_route(bytes);
    }
    else
    {
        fuzz_changes(data[0], bytes);
    }
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    u8 input[1U + 4U * kMessage] = {0U};
    route_message(input + 1U, 0x01U); // a route, then an address added
    route_message(input + 1U + kMessage, 0x0CU);
    sink.add("route-then-address", input, 1U + 2U * kMessage);
    route_message(input + 1U, 0x0EU); // an interface's state, then a route deleted, then a version 4 message
    route_message(input + 1U + kMessage, 0x02U);
    route_message(input + 1U + 2U * kMessage, 0x0DU);
    input[1U + 2U * kMessage + 2U] = 4U;
    sink.add("interface-route-old-version", input, 1U + 3U * kMessage);

    // Three addresses before, three after: one kept, one deprecated, one moved to another interface, one repeated.
    const u8 changes[] = {1U + 2U * 3U, 0U, 0U, 3U, 1U, 6U | 8U, 17U, 0U, 0U, 3U, 33U, 7U | 16U, 2U};
    sink.add("three-then-three", changes, sizeof(changes));
}
