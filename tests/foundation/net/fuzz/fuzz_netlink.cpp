// crd-fuzz-net-netlink: the route netlink address reader of crd-net (NET-REACH;
// docs/design/network-foundation.md#ice-gathering) under the bounded fuzz harness (REPO.DEV.9;
// docs/design/test-instruments.md).
//
// Input: one byte of control (the sequence walked: 0, 1 or the datagram's first message's own), then a datagram.
//
// Oracles. The walk never reads past the datagram, and it reads the same one byte off its alignment and again to the
// same verdict and records. A smaller table changes no verdict and holds the first records. Every record names an
// address only of its family's length. The records, written again as the kernel writes them and ended, walk back to
// the same records and Done.
#include <crd/fuzz/harness.hpp>
#include <crd/net/netlink.hpp>

#include <cstring>

namespace
{
using crd::u16;
using crd::u32;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::net;

constexpr usize kMaxDatagram = 4096U;
constexpr usize kTable = 16U;

[[nodiscard]] bool same(const NetlinkAddress& a, const NetlinkAddress& b)
{
    return a.added == b.added && a.family == b.family && a.prefix_length == b.prefix_length && a.scope == b.scope &&
           a.index == b.index && a.flags == b.flags && a.address_length == b.address_length &&
           std::memcmp(a.address, b.address, a.address_length) == 0;
}

struct Writer
{
    u8 bytes[kTable * 64U + 32U] = {};
    usize size = 0U;

    void put(const void* data, usize length)
    {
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
    void header(u32 length, u16 type, u32 sequence)
    {
        put32(length);
        put16(type);
        put16(2U); // NLM_F_MULTI
        put32(sequence);
        put32(1U);
    }
    // The record as RTM_NEWADDR or RTM_DELADDR: its ifaddrmsg (the low 8 flag bits), IFA_LOCAL and IFA_FLAGS.
    void record(const NetlinkAddress& address, u32 sequence)
    {
        const usize start = size;
        header(0U, address.added ? 20U : 21U, sequence);
        const u8 head[4] = {address.family, address.prefix_length, static_cast<u8>(address.flags), address.scope};
        put(head, 4U);
        put32(address.index);
        if (address.address_length != 0U)
        {
            put16(static_cast<u16>(4U + address.address_length));
            put16(2U);
            put(address.address, address.address_length);
            pad();
        }
        put16(8U);
        put16(8U);
        put32(address.flags);
        const u32 length = static_cast<u32>(size - start);
        std::memcpy(bytes + start, &length, 4U);
    }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0U || size > kMaxDatagram + 1U)
    {
        return 0;
    }
    const u8 control = data[0];
    const ConstSpan<u8> datagram(data + 1U, size - 1U);
    u32 sequence = control % 2U;
    if (control % 3U == 2U && datagram.size() >= 12U)
    {
        std::memcpy(&sequence, datagram.data() + 8U, 4U);
    }
    NetlinkAddress records[kTable];
    usize count = 0U;
    const NetlinkWalk walk = netlink_addresses(datagram, sequence, records, count);
    CRD_FUZZ_REQUIRE(count <= kTable);

    static u8 shifted[kMaxDatagram + 1U];
    std::memcpy(shifted + 1U, datagram.data(), datagram.size());
    NetlinkAddress again[kTable];
    usize again_count = 0U;
    CRD_FUZZ_REQUIRE(netlink_addresses(ConstSpan<u8>(shifted + 1U, datagram.size()), sequence, again, again_count) ==
                     walk);
    CRD_FUZZ_REQUIRE(again_count == count);
    NetlinkAddress few[3];
    usize few_count = 0U;
    CRD_FUZZ_REQUIRE(netlink_addresses(datagram, sequence, few, few_count) == walk);
    CRD_FUZZ_REQUIRE(few_count == ((count < 3U) ? count : 3U));
    for (usize index = 0U; index < count; ++index)
    {
        const NetlinkAddress& record = records[index];
        CRD_FUZZ_REQUIRE(same(record, again[index]));
        CRD_FUZZ_REQUIRE(index >= few_count || same(record, few[index]));
        CRD_FUZZ_REQUIRE(record.address_length == 0U || (record.address_length == 4U && record.family == 2U) ||
                         (record.address_length == 16U && record.family == 10U));
    }

    Writer writer;
    for (usize index = 0U; index < count; ++index)
    {
        writer.record(records[index], sequence);
    }
    writer.header(20U, 3U, sequence);
    writer.put32(0U);
    NetlinkAddress back[kTable];
    usize back_count = 0U;
    CRD_FUZZ_REQUIRE(netlink_addresses(ConstSpan<u8>(writer.bytes, writer.size), sequence, back, back_count) ==
                     NetlinkWalk::Done);
    CRD_FUZZ_REQUIRE(back_count == count);
    for (usize index = 0U; index < count; ++index)
    {
        CRD_FUZZ_REQUIRE(same(records[index], back[index]));
    }
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    Writer dump;
    NetlinkAddress v6;
    v6.family = 10U;
    v6.prefix_length = 64U;
    v6.index = 3U;
    v6.flags = 0x801U;
    v6.address_length = 16U;
    v6.address[0] = 0x20U;
    v6.address[1] = 0x01U;
    v6.address[15] = 1U;
    dump.record(v6, 1U);
    NetlinkAddress v4;
    v4.added = false;
    v4.family = 2U;
    v4.prefix_length = 24U;
    v4.index = 2U;
    v4.address_length = 4U;
    v4.address[0] = 192U;
    v4.address[3] = 1U;
    dump.record(v4, 1U);
    dump.header(20U, 3U, 1U);
    dump.put32(0U);
    u8 input[sizeof(dump.bytes) + 1U] = {1U};
    std::memcpy(input + 1U, dump.bytes, dump.size);
    sink.add("dump-v6-v4-done", input, dump.size + 1U);

    Writer interrupted;
    v6.flags = 0x20U;
    interrupted.record(v6, 0U);
    interrupted.bytes[6] = 16U; // NLM_F_DUMP_INTR
    input[0] = 0U;
    std::memcpy(input + 1U, interrupted.bytes, interrupted.size);
    sink.add("notice-interrupted", input, interrupted.size + 1U);

    Writer error;
    error.header(20U, 2U, 1U);
    error.put32(0xFFFFFFFFU);
    input[0] = 2U;
    std::memcpy(input + 1U, error.bytes, error.size);
    sink.add("error-eperm", input, error.size + 1U);
}
