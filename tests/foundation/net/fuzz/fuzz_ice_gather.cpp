// crd-fuzz-net-ice-gather: ICE gathering of crd-net (NET-REACH; docs/design/network-foundation.md#ice-gathering)
// under the bounded fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one control byte (one or two STUN servers, a short or long refresh), a list of host addresses with their
// flags, kinds, interfaces and prefixes, then operations, one byte each with their arguments: advance the clock and
// poll the gatherer; answer its latest request with a class, error code, mapped address (XOR-MAPPED-ADDRESS or a
// classic MAPPED-ADDRESS, with RFC 3489's attributes or not), source and base the input chooses; hand it any datagram;
// report a QUIC peer's observed address; stop it.
//
// Oracles. ice_host_candidates writes at most kIceMaxLocal host candidates, each an input address that section
// 5.1.1.1 keeps (no loopback, deprecated, unusable, multicast, site-local or IPv4-compatible one, no IPv4-mapped one
// unless IPv6-only), with port 0, its base itself and a local preference unique and descending. Every request the
// gatherer sends goes from a base to a configured server of its family and is a Binding request with no attributes.
// Every candidate it reports is server reflexive, on a known base, from a configured server or a reported peer, never
// the base itself, with a local preference below its base's and unique among all reported. Once done, it stays done;
// once stopped, it sends nothing. After its requests are drained at a time, its next deadline is later than that time.

#include <crd/containers/fixed_array.hpp>
#include <crd/fuzz/harness.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>

#include <cstring>

namespace
{
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::FixedArray;
using namespace crd::net;
using namespace crd::net::iana;

constexpr u64 kMs = 1'000'000U;
constexpr usize kMaxInput = 4096U;

struct Reader
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool done() const { return at >= size; }
    u8 byte() { return (at < size) ? data[at++] : 0U; }
    u16 half() { return static_cast<u16>((byte() << 8U) | byte()); }

    // The bytes `count` calls of byte() give, zeros past the end, copied at once (GCC's link-time ranges misread a
    // byte() loop into a fixed array as a 16-byte store past it).
    void take(u8* out, usize count)
    {
        const usize have = (count < size - at) ? count : size - at;
        if (have != 0U)
        {
            std::memcpy(out, data + at, have);
        }
        std::memset(out + have, 0, count - have);
        at += have;
    }
};

constexpr Endpoint at(u8 a, u8 b, u8 c, u8 d, u16 port)
{
    Endpoint endpoint;
    endpoint.address = IpAddress::v4(a, b, c, d);
    endpoint.port = port;
    return endpoint;
}

Endpoint at6(u8 last, u16 port)
{
    u8 bytes[16] = {0x20U, 0x01U, 0x0DU, 0xB8U};
    bytes[15] = last;
    return Endpoint{IpAddress::v6(bytes), port};
}

constexpr Endpoint kServers[] = {at(192, 0, 2, 10, 3478), at(198, 51, 100, 10, 3478)};

// An address of the input's choosing for the host list: families, scopes and the special ranges.
IpAddress address_of(Reader& input)
{
    const u8 kind = input.byte();
    const u8 value = input.byte();
    u8 bytes[16] = {};
    switch (kind % 8U)
    {
        case 0U:
            return IpAddress::v4(static_cast<u8>(value & 0xF0U), value, 0U, static_cast<u8>(kind));
        case 1U:
            return IpAddress::v4(127U, 0U, 0U, value);
        case 2U:
            return IpAddress::v4(169U, 254U, value, 1U);
        case 3U:
            return IpAddress::v4(value, 0U, 2U, 1U).mapped();
        case 4U: // global, EUI-64 or not
            bytes[0] = 0x20U;
            bytes[1] = 0x01U;
            bytes[7] = static_cast<u8>(value & 3U);
            bytes[11] = ((value & 4U) != 0U) ? 0xFFU : value;
            bytes[12] = ((value & 4U) != 0U) ? 0xFEU : kind;
            bytes[15] = value;
            return IpAddress::v6(bytes);
        case 5U: // link-local
            bytes[0] = 0xFEU;
            bytes[1] = 0x80U;
            bytes[11] = 0xFFU;
            bytes[12] = 0xFEU;
            bytes[15] = value;
            return IpAddress::v6(bytes, 1U + (value & 3U));
        case 6U: // site-local, multicast, IPv4-compatible, loopback
            bytes[0] = (value & 1U) != 0U ? 0xFEU : 0xFFU;
            bytes[1] = 0xC0U;
            if ((value & 2U) != 0U)
            {
                bytes[0] = 0U;
                bytes[1] = 0U;
                bytes[15] = static_cast<u8>(value | 1U);
            }
            return IpAddress::v6(bytes);
        default:
            return IpAddress::v4(10U, 0U, value, 1U);
    }
}

[[nodiscard]] bool special(const IpAddress& address, bool ipv6_only)
{
    if (address.is_loopback() || address.is_unspecified())
    {
        return true;
    }
    if (address.family == AddressFamily::V4)
    {
        return address.bytes[0] >= 224U;
    }
    if (address.bytes[0] == 0xFFU || (address.bytes[0] == 0xFEU && (address.bytes[1] & 0xC0U) == 0xC0U))
    {
        return true;
    }
    if (address.is_v4_mapped())
    {
        return !ipv6_only;
    }
    for (usize index = 0U; index < 12U; ++index)
    {
        if (address.bytes[index] != 0U)
        {
            return false;
        }
    }
    return true;
}

void check_hosts(Reader& input)
{
    HostAddress hosts[24];
    const usize count = input.byte() % 25U;
    const bool ipv6_only = (input.byte() & 1U) != 0U;
    for (usize index = 0U; index < count; ++index)
    {
        HostAddress& host = hosts[index];
        host.address = address_of(input);
        const u8 flags = input.byte();
        host.temporary = (flags & 1U) != 0U;
        host.deprecated = (flags & 2U) != 0U;
        host.unusable = (flags & 4U) != 0U;
        host.link = static_cast<HostLink>((flags >> 3U) % 7U);
        host.interface_index = (flags >> 6U);
        const u8 prefix = input.byte();
        host.prefix_length = static_cast<u8>(prefix & 0x7FU);
        host.stable_privacy = (prefix & 0x80U) != 0U;
    }
    IceGathered out[kIceMaxLocal];
    const usize limit = input.byte() % (kIceMaxLocal + 1U);
    const usize written = ice_host_candidates(ConstSpan<HostAddress>(hosts, count), ipv6_only,
                                              crd::containers::Span<IceGathered>(out, limit));
    CRD_FUZZ_REQUIRE(written <= limit && written <= count);
    for (usize index = 0U; index < written; ++index)
    {
        const IceGathered& candidate = out[index];
        CRD_FUZZ_REQUIRE(candidate.type == IceCandidateType::Host && candidate.address == candidate.base);
        CRD_FUZZ_REQUIRE(candidate.address.port == 0U);
        CRD_FUZZ_REQUIRE(candidate.local_preference == 65535U - index * kIceHostPreferenceStride);
        bool listed = false;
        for (usize host = 0U; host < count; ++host)
        {
            const HostAddress& from = hosts[host];
            listed = listed || (from.address == candidate.address.address && !from.deprecated && !from.unusable &&
                                from.link != HostLink::Loopback);
        }
        CRD_FUZZ_REQUIRE(listed);
        CRD_FUZZ_REQUIRE(!special(candidate.address.address, ipv6_only));
    }
}

struct World
{
    IceGatherer* gatherer = nullptr;
    FixedArray<Endpoint, 4> bases;
    usize servers = 1U;
    FixedArray<Endpoint, kIceMaxServers> peers;
    FixedArray<IceGathered, 128> reported;
    u8 latest[64] = {};
    usize latest_size = 0U;
    Endpoint latest_from;
    Endpoint latest_to;
    u64 now = 0U;
    bool stopped = false;
    bool done = false;
};

void check_candidate(World& world, const IceGathered& candidate)
{
    CRD_FUZZ_REQUIRE(candidate.type == IceCandidateType::ServerReflexive);
    CRD_FUZZ_REQUIRE(!(candidate.address == candidate.base));
    u16 base_preference = 0U;
    bool base = false;
    for (usize index = 0U; index < world.bases.size(); ++index)
    {
        if (world.bases[index] == candidate.base)
        {
            base = true;
            base_preference = static_cast<u16>(65535U - index * kIceHostPreferenceStride);
        }
    }
    CRD_FUZZ_REQUIRE(base && candidate.local_preference < base_preference);
    bool server = false;
    for (usize index = 0U; index < world.servers; ++index)
    {
        server = server || kServers[index] == candidate.server;
    }
    for (const Endpoint& peer : world.peers)
    {
        server = server || peer == candidate.server;
    }
    CRD_FUZZ_REQUIRE(server);
    for (const IceGathered& earlier : world.reported)
    {
        CRD_FUZZ_REQUIRE(earlier.local_preference != candidate.local_preference);
    }
    if (!world.reported.full())
    {
        world.reported.push_back(candidate);
    }
}

void drain(World& world)
{
    u8 out[256];
    for (usize polls = 0U;; ++polls)
    {
        CRD_FUZZ_REQUIRE(polls < 256U);
        const IceTransmit sent = world.gatherer->poll(world.now, out);
        if (sent.bytes.empty())
        {
            break;
        }
        CRD_FUZZ_REQUIRE(!world.stopped);
        bool base = false;
        for (const Endpoint& known : world.bases)
        {
            base = base || known == sent.from;
        }
        bool server = false;
        for (usize index = 0U; index < world.servers; ++index)
        {
            server = server || kServers[index] == sent.to;
        }
        CRD_FUZZ_REQUIRE(base && server && sent.from.address.family == sent.to.address.family);
        StunMessage message;
        CRD_FUZZ_REQUIRE(message.parse(sent.bytes) == StunRefusal::None);
        CRD_FUZZ_REQUIRE(message.method() == kStunMethodBinding && message.klass() == StunClass::Request);
        usize next = 0U;
        StunAttribute attribute;
        CRD_FUZZ_REQUIRE(!message.next(next, attribute));
        CRD_FUZZ_REQUIRE(sent.bytes.size() <= sizeof(world.latest));
        std::memcpy(world.latest, sent.bytes.data(), sent.bytes.size());
        world.latest_size = sent.bytes.size();
        world.latest_from = sent.from;
        world.latest_to = sent.to;
    }
    CRD_FUZZ_REQUIRE(world.gatherer->deadline_ns() > world.now);
}

void deliver(World& world, const Endpoint& base, const Endpoint& source, ConstSpan<u8> bytes)
{
    IceGathered candidate;
    if (world.gatherer->on_datagram(base, source, bytes, world.now, candidate) == IceGatherResult::Candidate)
    {
        CRD_FUZZ_REQUIRE(!world.stopped);
        check_candidate(world, candidate);
    }
}

void answer(World& world, Reader& input)
{
    if (world.latest_size == 0U)
    {
        return;
    }
    StunMessage request;
    CRD_FUZZ_REQUIRE(request.parse(ConstSpan<u8>(world.latest, world.latest_size)) == StunRefusal::None);
    const u8 shape = input.byte();
    const StunClass klass = ((shape & 1U) != 0U) ? StunClass::Error : StunClass::Success;
    u8 bytes[256];
    StunWriter writer(bytes, kStunMethodBinding, klass, request.id());
    if (klass == StunClass::Error)
    {
        const u16 codes[] = {kStunErrorTryAlternate, kStunErrorBadRequest, kStunErrorServerError, 503U, 420U};
        static_cast<void>(writer.add_error_code(codes[(shape >> 1U) % 5U], ConstSpan<u8>()));
    }
    Endpoint mapped = ((shape & 2U) != 0U) ? world.latest_from : at(203, 0, 113, input.byte(), input.half());
    if ((shape & 4U) != 0U)
    {
        mapped = at6(input.byte(), input.half());
    }
    if ((shape & 8U) != 0U)
    {
        static_cast<void>(writer.add_address(kStunAttributeXorMappedAddress, mapped, true));
    }
    if ((shape & 16U) != 0U)
    {
        static_cast<void>(writer.add_address(kStunAttributeMappedAddress, mapped, false));
    }
    if ((shape & 32U) != 0U)
    {
        static_cast<void>(writer.add_address(0x0005U, world.latest_to, false)); // CHANGED-ADDRESS
    }
    if ((shape & 64U) != 0U)
    {
        static_cast<void>(writer.add(0x7F01U, ConstSpan<u8>(bytes, 4U))); // an unknown comprehension-required one
    }
    const Endpoint source = ((shape & 128U) != 0U) ? at(192, 0, 2, 66, 3478) : world.latest_to;
    const Endpoint base = ((input.byte() & 1U) != 0U) ? world.bases[0] : world.latest_from;
    deliver(world, base, source, writer.bytes());
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0U || size > kMaxInput)
    {
        return 0;
    }
    Reader input{data, size};
    const u8 control = input.byte();
    check_hosts(input);

    u8 seed[crd::crypto::kPrfKeyBytes] = {3U};
    World world;
    world.servers = 1U + (control & 1U);
    IceGatherConfig config;
    config.servers = ConstSpan<Endpoint>(kServers, world.servers);
    config.refresh_ns = ((control & 2U) != 0U) ? 2'000U * kMs : 15'000U * kMs;
    config.entropy_seed = seed;
    IceGatherer gatherer(config);
    CRD_FUZZ_REQUIRE(gatherer.ready());
    world.gatherer = &gatherer;
    const Endpoint bases[] = {at(10, 0, 0, 1, 5000), at(10, 0, 0, 2, 5001), at6(1U, 5002)};
    for (usize index = 0U; index < 3U; ++index)
    {
        IceGathered base;
        base.address = bases[index];
        base.base = bases[index];
        base.local_preference = static_cast<u16>(65535U - index * kIceHostPreferenceStride);
        CRD_FUZZ_REQUIRE(gatherer.add_base(base));
        world.bases.push_back(bases[index]);
    }
    CRD_FUZZ_REQUIRE(gatherer.binding_count() == 2U * world.servers);

    while (!input.done())
    {
        const u8 operation = input.byte();
        switch (operation % 6U)
        {
            case 0U:
            case 1U:
            {
                const u64 deadline = gatherer.deadline_ns();
                const u64 step = static_cast<u64>(input.half()) * kMs / 8U;
                world.now = (deadline != kNeverNs && (operation & 0x80U) != 0U && deadline > world.now)
                                ? deadline
                                : world.now + step;
                drain(world);
                break;
            }
            case 2U:
                answer(world, input);
                break;
            case 3U:
            {
                u8 bytes[64];
                const usize length = input.byte() % sizeof(bytes);
                input.take(bytes, length);
                deliver(world, world.bases[input.byte() % 3U], kServers[input.byte() & 1U],
                        ConstSpan<u8>(bytes, length));
                break;
            }
            case 4U:
            {
                const Endpoint peer = at(198, 18, 0, input.byte(), 443U);
                const Endpoint observed = at(203, 0, 113, input.byte() & 3U, input.half());
                IceGathered candidate;
                if (gatherer.on_observed_address(world.bases[input.byte() % 3U], peer, observed, candidate))
                {
                    CRD_FUZZ_REQUIRE(!world.stopped);
                    bool known = false;
                    for (const Endpoint& seen : world.peers)
                    {
                        known = known || seen == peer;
                    }
                    if (!known && !world.peers.full())
                    {
                        world.peers.push_back(peer);
                    }
                    check_candidate(world, candidate);
                }
                break;
            }
            default:
                if ((operation & 0xF0U) == 0xF0U)
                {
                    gatherer.stop();
                    world.stopped = true;
                }
                break;
        }
        if (world.done)
        {
            CRD_FUZZ_REQUIRE(gatherer.done());
        }
        world.done = gatherer.done();
    }
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    // A NATed gathering with classic and XOR answers and a refresh; an IPv6-only host list with an error and a
    // rebinding; QUIC reports and a stop; a forged datagram among the answers.
    const u8 natted[] = {0x01U, 0x04U, 0x00U, 0x00U, 0x40U, 0x00U, 0x18U, 0x04U, 0x01U, 0x01U, 0x40U, 0x05U,
                         0x02U, 0x00U, 0x40U, 0x01U, 0x01U, 0x00U, 0x08U, 0x20U, 0x80U, 0x00U, 0x00U, 0x02U,
                         0x0AU, 0x00U, 0x02U, 0x08U, 0x01U, 0x10U, 0x00U, 0x00U, 0x80U, 0x00U, 0x00U, 0x80U,
                         0x00U, 0x00U, 0x02U, 0x32U, 0x00U, 0x00U, 0x80U, 0x00U, 0x00U};
    const u8 ipv6_only[] = {0x02U, 0x02U, 0x01U, 0x03U, 0x05U, 0x00U, 0x60U, 0x06U, 0x01U, 0x00U, 0x0AU, 0x04U,
                            0x80U, 0x00U, 0x00U, 0x02U, 0x18U, 0x07U, 0x12U, 0x34U, 0x00U, 0x00U, 0x40U, 0x00U,
                            0x80U, 0x00U, 0x00U, 0x02U, 0x18U, 0x08U, 0x12U, 0x35U, 0x00U, 0x80U, 0x00U, 0x00U};
    const u8 reports[] = {0x03U, 0x00U, 0x00U, 0x00U, 0x80U, 0x00U, 0x00U, 0x02U, 0x05U, 0x00U,
                          0x02U, 0x89U, 0x00U, 0x04U, 0x01U, 0x02U, 0x30U, 0x39U, 0x00U, 0x04U,
                          0x01U, 0x02U, 0x30U, 0x39U, 0x00U, 0xF5U, 0x80U, 0x00U, 0x00U};
    const u8 forged[] = {0x00U, 0x01U, 0x00U, 0x07U, 0x09U, 0x08U, 0x18U, 0x01U, 0x03U, 0x14U, 0x00U,
                         0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U, 0x01U, 0x02U, 0x03U, 0x04U,
                         0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x00U, 0x01U, 0x80U,
                         0x00U, 0x00U, 0x02U, 0x31U, 0x00U, 0x80U, 0x10U, 0x00U};
    sink.add("natted", natted, sizeof(natted));
    sink.add("ipv6-only", ipv6_only, sizeof(ipv6_only));
    sink.add("reports", reports, sizeof(reports));
    sink.add("forged", forged, sizeof(forged));
}
