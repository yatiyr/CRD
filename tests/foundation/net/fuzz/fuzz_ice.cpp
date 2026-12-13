// crd-fuzz-net-ice: ICE agents of crd-net (NET-REACH; docs/design/network-foundation.md#ice) under the bounded fuzz
// harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one control byte (both agents' roles, whether B is told A's candidates, whether A is a lite agent facing a
// full B, the pair limit), then operations, one byte each with their arguments: advance the clock and poll both
// agents; deliver, drop or duplicate the oldest datagram between them; hand agent A any datagram from a chosen source;
// hand A a check signed with its own password whose priority, role, tiebreaker and nomination the input chooses; answer
// A's latest request with a class, error code, mapped address, source and integrity the input chooses; trickle a
// remote candidate, credentials or end-of-candidates to A.
//
// Oracles. Every table stays within its bound. A's state only moves Running to Completed to Failed (or Running to
// Failed), and it has a selected pair exactly while Completed and consent to nothing once Failed. Every request A
// sends goes from one of its bases to a known remote candidate and is a Binding request with PRIORITY, exactly one
// role attribute, a USERNAME of the peer's fragment and its own, MESSAGE-INTEGRITY under the peer's password and
// FINGERPRINT. Every answer A gives goes from the base the request arrived on back to its source, carries the
// request's ID, and, when it succeeds, the source as XOR-MAPPED-ADDRESS under A's own password. After A's requests
// are drained at a time, its next deadline is later than that time: the agent never asks to be polled in a loop. A lite
// A sends nothing, claims no Ta and keeps no pair until it completes, which only an authenticated request with
// USE-CANDIDATE and ICE-CONTROLLING that it answered with success does, selecting the pair that request came over for
// good (decision S90.2).
#include <crd/containers/fixed_array.hpp>
#include <crd/fuzz/harness.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>

#include <cstring>
#include <memory>

namespace
{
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
constexpr usize kMaxInput = 4096U;

struct Reader
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool done() const { return at >= size; }
    u8 byte() { return (at < size) ? data[at++] : 0U; }
    u32 word()
    {
        u32 value = 0U;
        for (usize index = 0U; index < 4U; ++index)
        {
            value = (value << 8U) | byte();
        }
        return value;
    }
    u64 wide() { return (static_cast<u64>(word()) << 32U) | word(); }
};

constexpr Endpoint at(u8 a, u8 b, u8 c, u8 d, u16 port)
{
    Endpoint endpoint;
    endpoint.address = IpAddress::v4(a, b, c, d);
    endpoint.port = port;
    return endpoint;
}

// A's two bases, B's base, and two addresses nobody owns (an attacker, a NAT's other port).
constexpr Endpoint kEndpoints[] = {at(10, 0, 0, 1, 5000), at(10, 0, 0, 2, 5000), at(10, 0, 1, 1, 6000),
                                   at(192, 0, 2, 66, 7000), at(10, 0, 1, 1, 6001)};
const Endpoint& endpoint_of(u8 choice)
{
    return kEndpoints[choice % 5U];
}

struct Datagram
{
    Endpoint from;
    Endpoint to;
    u8 bytes[512] = {};
    usize size = 0U;
};

struct World
{
    std::unique_ptr<IceAgent> a;
    std::unique_ptr<IceAgent> b;
    FixedArray<Datagram, 64> wire;
    u64 now = 0U;
    IceState state = IceState::Running;
    bool lite = false;
    Endpoint chosen_base; // a lite A's selected pair, from the nomination that completed it
    Endpoint chosen_remote;
    u8 last_request[512] = {};
    usize last_request_size = 0U;
    Endpoint last_from;
    Endpoint last_to;
    u8 out[2048] = {};
};

bool is_base(const Endpoint& endpoint)
{
    return endpoint == kEndpoints[0] || endpoint == kEndpoints[1];
}

bool known_remote(const IceAgent& agent, const Endpoint& endpoint)
{
    for (usize index = 0U; index < agent.remote_count(); ++index)
    {
        if (agent.remote(index).address == endpoint)
        {
            return true;
        }
    }
    return false;
}

// A request A sent: its form and its integrity under the peer's password.
void check_request(World& world, const IceTransmit& sent)
{
    CRD_FUZZ_REQUIRE(!world.lite);
    CRD_FUZZ_REQUIRE(is_base(sent.from));
    CRD_FUZZ_REQUIRE(known_remote(*world.a, sent.to));
    StunMessage message;
    CRD_FUZZ_REQUIRE(message.parse(sent.bytes) == StunRefusal::None);
    CRD_FUZZ_REQUIRE(message.method() == kStunMethodBinding && message.klass() == StunClass::Request);
    StunAttribute attribute;
    CRD_FUZZ_REQUIRE(message.find(kStunAttributePriority, attribute) && attribute.value.size() == 4U);
    const bool controlling = message.find(kStunAttributeIceControlling, attribute);
    const bool controlled = message.find(kStunAttributeIceControlled, attribute);
    CRD_FUZZ_REQUIRE(controlling != controlled);
    CRD_FUZZ_REQUIRE(!(controlled && message.find(kStunAttributeUseCandidate, attribute)));
    CRD_FUZZ_REQUIRE(message.find(kStunAttributeUsername, attribute));
    const ConstSpan<u8> mine = world.a->local_ufrag();
    const ConstSpan<u8> peer = world.b->local_ufrag();
    CRD_FUZZ_REQUIRE(attribute.value.size() == peer.size() + 1U + mine.size());
    CRD_FUZZ_REQUIRE(std::memcmp(attribute.value.data(), peer.data(), peer.size()) == 0);
    CRD_FUZZ_REQUIRE(std::memcmp(attribute.value.data() + peer.size() + 1U, mine.data(), mine.size()) == 0);
    CRD_FUZZ_REQUIRE(message.integrity() == StunIntegrity::Sha1);
    CRD_FUZZ_REQUIRE(message.verify(StunIntegrity::Sha1, world.b->local_password()) == StunVerdict::Valid);
    CRD_FUZZ_REQUIRE(message.fingerprinted());
    CRD_FUZZ_REQUIRE(sent.bytes.size() <= sizeof(world.last_request));
    std::memcpy(world.last_request, sent.bytes.data(), sent.bytes.size());
    world.last_request_size = sent.bytes.size();
    world.last_from = sent.from;
    world.last_to = sent.to;
}

// An answer A gave to `request` arriving on `base` from `source`.
void check_answer(World& world, const IceTransmit& reply, ConstSpan<u8> request, const Endpoint& base,
                  const Endpoint& source)
{
    if (reply.bytes.empty())
    {
        return;
    }
    CRD_FUZZ_REQUIRE(reply.from == base && reply.to == source);
    StunMessage asked;
    StunMessage answer;
    CRD_FUZZ_REQUIRE(asked.parse(request) == StunRefusal::None && asked.klass() == StunClass::Request);
    CRD_FUZZ_REQUIRE(answer.parse(reply.bytes) == StunRefusal::None);
    CRD_FUZZ_REQUIRE(answer.id() == asked.id() && answer.method() == kStunMethodBinding);
    CRD_FUZZ_REQUIRE(answer.fingerprinted());
    if (answer.klass() == StunClass::Success)
    {
        Endpoint mapped;
        CRD_FUZZ_REQUIRE(stun_binding_address(answer, {}, mapped) && mapped == source);
        CRD_FUZZ_REQUIRE(answer.verify(StunIntegrity::Sha1, world.a->local_password()) == StunVerdict::Valid ||
                         answer.verify(StunIntegrity::Sha256, world.a->local_password()) == StunVerdict::Valid);
    }
    else
    {
        CRD_FUZZ_REQUIRE(answer.klass() == StunClass::Error);
    }
    // A lite A completes on an answered nomination of a controlling peer alone, its pair the request's.
    if (world.lite && world.state == IceState::Running && world.a->state() == IceState::Completed)
    {
        StunAttribute attribute;
        CRD_FUZZ_REQUIRE(answer.klass() == StunClass::Success);
        CRD_FUZZ_REQUIRE(asked.find(kStunAttributeUseCandidate, attribute));
        CRD_FUZZ_REQUIRE(asked.find(kStunAttributeIceControlling, attribute));
        CRD_FUZZ_REQUIRE(world.a->selected(world.chosen_base, world.chosen_remote));
        CRD_FUZZ_REQUIRE(world.chosen_base == base && world.chosen_remote == source);
        world.state = IceState::Completed;
    }
}

void queue(World& world, const IceTransmit& transmit)
{
    if (transmit.bytes.empty() || world.wire.full() || transmit.bytes.size() > sizeof(Datagram::bytes))
    {
        return;
    }
    Datagram datagram;
    datagram.from = transmit.from;
    datagram.to = transmit.to;
    std::memcpy(datagram.bytes, transmit.bytes.data(), transmit.bytes.size());
    datagram.size = transmit.bytes.size();
    world.wire.push_back(datagram);
}

void check_state(World& world)
{
    IceAgent& a = *world.a;
    CRD_FUZZ_REQUIRE(a.pair_count() <= kIceMaxPairs && a.local_count() <= kIceMaxLocal &&
                     a.remote_count() <= kIceMaxRemote && a.valid_count() <= kIceMaxPairs);
    const IceState state = a.state();
    CRD_FUZZ_REQUIRE(state == world.state || world.state == IceState::Running ||
                     (world.state == IceState::Completed && state == IceState::Failed));
    world.state = state;
    Endpoint base;
    Endpoint remote;
    CRD_FUZZ_REQUIRE(a.selected(base, remote) == (state == IceState::Completed));
    if (state == IceState::Completed)
    {
        CRD_FUZZ_REQUIRE(is_base(base));
    }
    if (world.lite)
    {
        CRD_FUZZ_REQUIRE(a.pacer().claims == 0U);
        CRD_FUZZ_REQUIRE(state != IceState::Running || (a.pair_count() == 0U && a.valid_count() == 0U));
        CRD_FUZZ_REQUIRE(state != IceState::Completed ||
                         (base == world.chosen_base && remote == world.chosen_remote && a.pair_count() == 1U));
    }
    if (state == IceState::Failed)
    {
        CRD_FUZZ_REQUIRE(a.failure() != IceFailure::None);
        CRD_FUZZ_REQUIRE(!a.consent(kEndpoints[0], kEndpoints[2], world.now));
    }
}

void poll(World& world)
{
    for (usize guard = 0U;; ++guard)
    {
        CRD_FUZZ_REQUIRE(guard < 512U);
        const IceTransmit sent = world.a->poll(world.now, world.out);
        if (sent.bytes.empty())
        {
            break;
        }
        check_request(world, sent);
        queue(world, sent);
    }
    CRD_FUZZ_REQUIRE(world.a->deadline_ns() > world.now);
    for (usize guard = 0U;; ++guard)
    {
        CRD_FUZZ_REQUIRE(guard < 512U);
        const IceTransmit sent = world.b->poll(world.now, world.out);
        if (sent.bytes.empty())
        {
            break;
        }
        queue(world, sent);
    }
    CRD_FUZZ_REQUIRE(world.b->deadline_ns() > world.now);
}

void deliver(World& world, const Datagram& datagram)
{
    const ConstSpan<u8> bytes(datagram.bytes, datagram.size);
    if (datagram.to == kEndpoints[2])
    {
        queue(world, world.b->on_datagram(datagram.to, datagram.from, bytes, world.now, world.out));
    }
    else if (is_base(datagram.to))
    {
        const IceTransmit reply = world.a->on_datagram(datagram.to, datagram.from, bytes, world.now, world.out);
        StunMessage message;
        if (message.parse(bytes) == StunRefusal::None && message.klass() == StunClass::Request)
        {
            check_answer(world, reply, bytes, datagram.to, datagram.from);
        }
        queue(world, reply);
    }
}

// A check toward A signed with A's password: the input picks its fields.
void inject_check(World& world, Reader& input)
{
    const u8 flags = input.byte();
    const u32 priority = input.word();
    const u64 tiebreaker = input.wide();
    const Endpoint& source = endpoint_of(input.byte());
    const Endpoint& base = kEndpoints[input.byte() & 1U];
    StunId id;
    for (u8& byte : id.bytes)
    {
        byte = input.byte();
    }
    u8 request[512];
    StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
    u8 value[8];
    crd::containers::wire_store<u32>(value, 0U, priority);
    if ((flags & 1U) != 0U)
    {
        static_cast<void>(writer.add(kStunAttributePriority, ConstSpan<u8>(value, 4U)));
    }
    if ((flags & 2U) != 0U)
    {
        static_cast<void>(writer.add(kStunAttributeUseCandidate, {}));
    }
    crd::containers::wire_store<u64>(value, 0U, tiebreaker);
    if ((flags & 4U) != 0U)
    {
        static_cast<void>(writer.add(kStunAttributeIceControlling, value));
    }
    if ((flags & 8U) != 0U)
    {
        static_cast<void>(writer.add(kStunAttributeIceControlled, value));
    }
    u8 username[64];
    const ConstSpan<u8> mine = world.a->local_ufrag();
    const ConstSpan<u8> peer = world.b->local_ufrag();
    std::memcpy(username, mine.data(), mine.size());
    username[mine.size()] = ':';
    std::memcpy(username + mine.size() + 1U, peer.data(), peer.size());
    const usize named = ((flags & 16U) != 0U) ? mine.size() + 1U : mine.size() + 1U + peer.size();
    static_cast<void>(writer.add_text(kStunAttributeUsername, ConstSpan<u8>(username, named)));
    if ((flags & 32U) == 0U)
    {
        static_cast<void>(writer.add_integrity_sha1(world.a->local_password()));
    }
    static_cast<void>(writer.add_fingerprint());
    if (!writer.ok())
    {
        return;
    }
    const IceTransmit reply = world.a->on_datagram(base, source, writer.bytes(), world.now, world.out);
    check_answer(world, reply, writer.bytes(), base, source);
}

// An answer to A's latest request: the input picks class, error, mapped address, source and integrity.
void inject_answer(World& world, Reader& input)
{
    const u8 flags = input.byte();
    const u8 low = input.byte();
    const u8 high = input.byte();
    const u16 error = static_cast<u16>(300U + ((static_cast<u32>(high) << 8U) | low) % 400U);
    const Endpoint& mapped = endpoint_of(input.byte());
    if (world.last_request_size == 0U)
    {
        return;
    }
    StunMessage request;
    CRD_FUZZ_REQUIRE(request.parse(ConstSpan<u8>(world.last_request, world.last_request_size)) == StunRefusal::None);
    u8 bytes[512];
    StunWriter writer(bytes, kStunMethodBinding, ((flags & 1U) != 0U) ? StunClass::Error : StunClass::Success,
                      request.id());
    if ((flags & 1U) != 0U)
    {
        static_cast<void>(writer.add_error_code(((flags & 2U) != 0U) ? kStunErrorRoleConflict : error, {}));
    }
    else
    {
        static_cast<void>(writer.add_address(kStunAttributeXorMappedAddress, mapped, true));
    }
    if ((flags & 4U) == 0U)
    {
        static_cast<void>(writer.add_integrity_sha1(world.b->local_password()));
    }
    static_cast<void>(writer.add_fingerprint());
    const Endpoint source = ((flags & 8U) != 0U) ? endpoint_of(input.byte()) : world.last_to;
    const Endpoint base = ((flags & 16U) != 0U) ? kEndpoints[1] : world.last_from;
    if (writer.ok())
    {
        queue(world, world.a->on_datagram(base, source, writer.bytes(), world.now, world.out));
    }
}

void trickle(World& world, Reader& input)
{
    const u8 kind = input.byte();
    if ((kind & 3U) == 0U)
    {
        static_cast<void>(world.a->set_remote_credentials(world.b->local_ufrag(), world.b->local_password()));
    }
    else if ((kind & 3U) == 1U)
    {
        world.a->end_of_remote_candidates();
    }
    else if ((kind & 3U) == 2U)
    {
        world.a->end_of_local_candidates();
    }
    else
    {
        IceCandidate candidate;
        candidate.type = static_cast<IceCandidateType>((kind >> 2U) & 3U);
        candidate.address = endpoint_of(input.byte());
        candidate.priority = input.word();
        u8 foundation[2] = {static_cast<u8>('a' + (input.byte() & 15U)), static_cast<u8>('0' + (kind >> 4U) % 10U)};
        static_cast<void>(candidate.foundation.assign(foundation));
        static_cast<void>(world.a->add_remote(candidate, 1U + ((kind >> 6U) & 1U)));
    }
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
    u8 seed_a[crd::crypto::kPrfKeyBytes] = {1U};
    u8 seed_b[crd::crypto::kPrfKeyBytes] = {2U};
    IceConfig config;
    config.role = ((control & 1U) != 0U) ? IceRole::Controlled : IceRole::Controlling;
    config.max_pairs = 1U + (control >> 5U);
    config.entropy_seed = seed_a;
    World world;
    world.lite = (control & 16U) != 0U;
    config.lite = world.lite;
    world.a = std::make_unique<IceAgent>(config);
    config.lite = false;
    config.peer_lite = world.lite;
    config.role = ((control & 2U) != 0U) ? IceRole::Controlled : IceRole::Controlling;
    config.max_pairs = kIceMaxPairs;
    config.entropy_seed = seed_b;
    world.b = std::make_unique<IceAgent>(config);
    CRD_FUZZ_REQUIRE(world.a->ready() && world.b->ready());

    // A gathers two hosts, B one; B learns A's credentials (and, unless the control says not, its candidates).
    IceCandidate signalled[2];
    for (usize index = 0U; index < 2U; ++index)
    {
        IceGathered gathered;
        gathered.address = kEndpoints[index];
        gathered.base = kEndpoints[index];
        gathered.local_preference = static_cast<u16>(65535U - index);
        CRD_FUZZ_REQUIRE(world.a->add_local(gathered, signalled[index]));
    }
    IceGathered gathered;
    gathered.address = kEndpoints[2];
    gathered.base = kEndpoints[2];
    IceCandidate b_host;
    CRD_FUZZ_REQUIRE(world.b->add_local(gathered, b_host));
    world.b->end_of_local_candidates();
    CRD_FUZZ_REQUIRE(world.b->set_remote_credentials(world.a->local_ufrag(), world.a->local_password()));
    if ((control & 4U) == 0U)
    {
        CRD_FUZZ_REQUIRE(world.b->add_remote(signalled[0]) && world.b->add_remote(signalled[1]));
    }
    if ((control & 8U) == 0U)
    {
        CRD_FUZZ_REQUIRE(world.a->set_remote_credentials(world.b->local_ufrag(), world.b->local_password()));
        CRD_FUZZ_REQUIRE(world.a->add_remote(b_host));
    }

    while (!input.done())
    {
        const u8 op = input.byte();
        switch (op & 7U)
        {
            case 0U:
                world.now += static_cast<u64>(input.byte()) * 7U * kMs + ((op >> 3U) * 1000U * kMs);
                poll(world);
                break;
            case 1U:
            case 2U:
            case 3U:
                if (!world.wire.empty())
                {
                    const Datagram datagram = world.wire[0];
                    if ((op & 7U) != 3U)
                    {
                        for (usize index = 1U; index < world.wire.size(); ++index)
                        {
                            world.wire[index - 1U] = world.wire[index];
                        }
                        world.wire.pop_back();
                    }
                    if ((op & 7U) != 2U)
                    {
                        deliver(world, datagram);
                    }
                }
                break;
            case 4U:
            {
                Datagram datagram;
                datagram.from = endpoint_of(input.byte());
                datagram.to = kEndpoints[input.byte() & 1U];
                datagram.size = input.byte();
                for (usize index = 0U; index < datagram.size; ++index)
                {
                    datagram.bytes[index] = input.byte();
                }
                deliver(world, datagram);
                break;
            }
            case 5U:
                inject_check(world, input);
                break;
            case 6U:
                inject_answer(world, input);
                break;
            default:
                trickle(world, input);
                break;
        }
        check_state(world);
    }
    poll(world);
    check_state(world);
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    // A clean run (poll, deliver everything, a second apart), the same with loss and duplication, a run where A
    // learns everything late from trickling, and one of forged checks and answers.
    const u8 clean[] = {0x00U, 0x00U, 0x00U, 0x01U, 0x01U, 0x01U, 0x01U, 0x00U, 0x08U, 0x01U, 0x01U,
                        0x01U, 0x01U, 0x00U, 0x10U, 0x01U, 0x01U, 0x01U, 0x01U, 0x00U, 0x20U, 0x01U,
                        0x01U, 0x01U, 0x48U, 0x00U, 0x01U, 0x01U, 0xF8U, 0x00U, 0x01U, 0x01U};
    const u8 lossy[] = {0x01U, 0x00U, 0x00U, 0x02U, 0x03U, 0x01U, 0x01U, 0x00U, 0x50U, 0x01U, 0x02U, 0x01U,
                        0x03U, 0x00U, 0x50U, 0x01U, 0x01U, 0x01U, 0x01U, 0x00U, 0x50U, 0x01U, 0x01U, 0x01U};
    const u8 late[] = {0x0CU, 0x00U, 0x00U, 0x07U, 0x00U, 0x07U, 0x03U, 0x02U, 0x00U, 0x00U, 0x10U, 0x00U,
                       0x01U, 0x07U, 0x01U, 0x07U, 0x02U, 0x00U, 0x40U, 0x01U, 0x01U, 0x01U, 0x01U};
    const u8 forged[] = {0x00U, 0x00U, 0x00U, 0x05U, 0x0DU, 0x00U, 0x00U, 0x03U, 0xE8U, 0x01U, 0x02U, 0x03U,
                         0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x03U, 0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U,
                         0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x06U, 0x03U, 0x00U, 0x00U, 0x02U,
                         0x06U, 0x04U, 0x10U, 0x00U, 0x03U, 0x06U, 0x08U, 0x00U, 0x00U, 0x00U, 0x04U, 0x04U,
                         0x00U, 0x10U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x10U, 0x00U, 0x01U, 0x01U};
    sink.add("clean", clean, sizeof(clean));
    sink.add("lossy", lossy, sizeof(lossy));
    sink.add("late", late, sizeof(late));
    sink.add("forged", forged, sizeof(forged));
    // The clean run with A a lite agent: B's checks reach it, and B's nomination completes it.
    u8 lite[sizeof(clean)];
    std::memcpy(lite, clean, sizeof(clean));
    lite[0] = 0x10U;
    sink.add("lite", lite, sizeof(lite));
    // A lite A nominated by two controlling checks from one peer over its two bases: the first selects, the second
    // changes nothing.
    const u8 renominated[] = {0x10U, 0x05U, 0x07U, 0x6EU, 0x00U, 0x00U, 0xFFU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
                              0x00U, 0x01U, 0x03U, 0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U,
                              0x0AU, 0x0BU, 0x0CU, 0x05U, 0x07U, 0x6EU, 0x00U, 0x00U, 0xFEU, 0x00U, 0x00U, 0x00U, 0x00U,
                              0x00U, 0x00U, 0x00U, 0x02U, 0x03U, 0x01U, 0x0DU, 0x0EU, 0x0FU, 0x10U, 0x11U, 0x12U, 0x13U,
                              0x14U, 0x15U, 0x16U, 0x17U, 0x18U};
    sink.add("lite-renominated", renominated, sizeof(renominated));
}
