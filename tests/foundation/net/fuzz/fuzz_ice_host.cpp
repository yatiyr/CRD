// crd-fuzz-net-ice-host: ICE on the host's sockets of crd-net (NET-REACH; docs/design/network-foundation.md#ice-host)
// under the bounded fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one control byte (sessions per host, 1 to 3), then operations, one byte each with their arguments: advance
// the clock and turn both I/O loops, the datagrams they sent joining the wire; deliver, duplicate or drop a datagram of
// the wire; inject one into a socket of either host with a first byte, length and bytes of the input's choosing (STUN,
// QUIC, TURN channel data, DTLS, anything); replay a wire datagram with one byte flipped; remove a session of A, or
// restart a session on both hosts (IceHost::restart: new agents, A's on one of its sockets); read A's addresses
// without one of its sockets' or with both (IceHost::on_addresses, S84).
//
// Host A has two sockets and B one, every socket shared by QUIC and the host's IceHost (RFC 9443), each session of A
// controlling a session of B over their host candidates. Oracles. QUIC's handler is handed only datagrams whose first
// byte is QUIC's (64 to 127, 192 to 255); the IceHost only STUN ones, each counted. Every datagram an IceHost sends is
// a STUN Binding message no longer than kIceHostDatagram. A host's new transactions (checks, 5xx resends, consent
// requests) leave at least 5 ms apart (section 14.2's floor across sessions). A turn never asks to run again at the
// time it ran. Each host grants a QUIC path (PathConsent, RFC 7675 section 5.1) exactly when a live session's agent
// consents to it, and only a path a live session's pair carries. A restart is refused exactly when the session is gone
// or A's base for it is lost, and leaves its previous generation live exactly when that had completed. A read loses
// exactly the base its address left and restores the other; while a base is lost no agent consents on it and nothing
// leaves its socket.

#include <crd/containers/fixed_array.hpp>
#include <crd/fuzz/harness.hpp>
#include <crd/memory/allocators/tlsf_allocator.hpp>
#include <crd/net/host_addresses.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_host.hpp>
#include <crd/net/ingress.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>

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
constexpr usize kMaxInput = 4096U;
constexpr usize kMaxSessions = 3U;
constexpr usize kMaxAgents = kMaxSessions + 5U; // per host: the first generations, then up to five restarts

struct Reader
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool done() const { return at >= size; }
    u8 byte() { return (at < size) ? data[at++] : 0U; }
};

constexpr Endpoint at(u8 a, u8 b, u8 c, u8 d, u16 port)
{
    Endpoint endpoint;
    endpoint.address = IpAddress::v4(a, b, c, d);
    endpoint.port = port;
    return endpoint;
}

// A's two sockets, B's, and an address nobody owns (an attacker).
constexpr Endpoint kEndpoints[] = {at(10, 0, 0, 1, 5000), at(10, 0, 0, 2, 5001), at(10, 0, 1, 1, 6000),
                                   at(192, 0, 2, 66, 7000)};

struct Packet
{
    Endpoint from;
    Endpoint to;
    u8 bytes[kIceHostDatagram] = {};
    usize size = 0U;
};

// A socket of fixed queues: what the wire delivers is read, what the host sends is kept for the wire.
class Pipe final : public DatagramSocket
{
public:
    [[nodiscard]] Endpoint local_endpoint() const noexcept override { return local; }

    [[nodiscard]] BatchResult receive(Span<ReceivedDatagram> slots) noexcept override
    {
        BatchResult result;
        for (const Packet& packet : inbound)
        {
            if (result.count == slots.size())
            {
                break;
            }
            ReceivedDatagram& slot = slots[result.count++];
            const usize size = (packet.size < slot.storage.size()) ? packet.size : slot.storage.size();
            std::memcpy(slot.storage.data(), packet.bytes, size);
            slot.size = size;
            slot.truncated = size < packet.size;
            slot.peer = packet.from;
        }
        inbound.clear();
        return result;
    }

    [[nodiscard]] BatchResult send(ConstSpan<OutgoingDatagram> datagrams) noexcept override
    {
        BatchResult result;
        for (const OutgoingDatagram& datagram : datagrams)
        {
            if (outbound.full() || datagram.bytes.size() > kIceHostDatagram)
            {
                result.error = SocketError::Busy;
                return result;
            }
            Packet packet;
            packet.from = local;
            packet.to = datagram.peer;
            std::memcpy(packet.bytes, datagram.bytes.data(), datagram.bytes.size());
            packet.size = datagram.bytes.size();
            outbound.push_back(packet);
            ++result.count;
        }
        return result;
    }

    [[nodiscard]] bool wait_readable(u64) noexcept override { return !inbound.empty(); }

    Endpoint local;
    FixedArray<Packet, 32> inbound;
    FixedArray<Packet, 64> outbound;
};

// QUIC's side of a shared socket: only QUIC's first bytes may reach it.
class QuicSide final : public IngressHandler
{
public:
    void on_route(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override { seen(datagram); }
    void on_admit(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override { seen(datagram); }
    void on_early(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override { seen(datagram); }
    [[nodiscard]] bool on_unrouted(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override
    {
        seen(datagram);
        return true; // answered by nothing
    }
    [[nodiscard]] u64 on_timers(u64) noexcept override { return kNeverNs; }

private:
    static void seen(const ReceivedDatagram& datagram)
    {
        CRD_FUZZ_REQUIRE(datagram.size != 0U);
        CRD_FUZZ_REQUIRE(ice_demultiplex(datagram.storage[0], false) == IceDatagram::Quic);
    }
};

class Signals final : public IceHostEvents
{
public:
    void on_candidate(u32 session, const IceCandidate& candidate) noexcept override
    {
        CRD_FUZZ_REQUIRE(session < kMaxAgents && candidate.type == IceCandidateType::Host);
        static_cast<void>(candidates.try_push_back(candidate));
    }
    void on_gathered(u32) noexcept override { CRD_FUZZ_REQUIRE(false); } // no session gathers
    void on_state(u32 session, IceState) noexcept override { CRD_FUZZ_REQUIRE(session < kMaxAgents); }

    FixedArray<IceCandidate, 8> candidates;
};

struct Host
{
    Host(crd::memory::IAllocator& heap, const TransportClock& clock, usize sockets, const Endpoint* locals)
        : routes(heap, 8U), buckets(heap, HandshakeRules{}), ingress(IngressConfig{}, routes, buckets, nullptr, nullptr),
          count(sockets), ice(heap, set(locals), signals, IceHostConfig{}),
          loop(heap, set(locals), clock, ingress, quic, loop_config(sockets), &ice)
    {
    }

    static IoLoopConfig loop_config(usize sockets)
    {
        IoLoopConfig config;
        config.batch = 8U;
        config.queued_answers = 4U;
        config.multiplexed = (1U << sockets) - 1U;
        return config;
    }

    SocketSet set(const Endpoint* locals)
    {
        DatagramSocket* list[2] = {&pipes[0], &pipes[1]};
        for (usize index = 0U; index < count; ++index)
        {
            pipes[index].local = locals[index];
        }
        return SocketSet(ConstSpan<DatagramSocket*>(list, count));
    }

    ConnectionIdTable routes;
    HandshakeBuckets buckets;
    Ingress ingress;
    QuicSide quic;
    Pipe pipes[2];
    usize count = 1U;
    Signals signals;
    IceHost ice;
    IoLoop loop;
    FixedArray<StunId, 256> started; // new transactions seen
    u64 last_started = kNeverNs;
};

class Clock final : public TransportClock
{
public:
    [[nodiscard]] u64 monotonic_ns() const noexcept override { return now; }
    [[nodiscard]] u64 unix_seconds() const noexcept override { return 1793577600U + now / 1'000'000'000U; }

    u64 now = 1'000'000'000U;
};

struct World
{
    explicit World(crd::memory::IAllocator& heap)
        : a(heap, clock, 2U, &kEndpoints[0]), b(heap, clock, 1U, &kEndpoints[2])
    {
    }

    Clock clock;
    std::unique_ptr<IceAgent> agents[2][kMaxAgents]; // before the hosts: a host outlives none of its sessions
    u8 seeds[2][kMaxAgents][crd::crypto::kPrfKeyBytes] = {};
    Host a;
    Host b;
    FixedArray<Packet, 64> wire;
    usize made = 0U;                    // agents made on each side
    IceAgent* live[2][kMaxAgents] = {}; // each host's sessions by index, null once ended
    u32 current[2][kMaxSessions] = {};  // each session's latest generation's index on each host
    usize sessions = 0U;
};

// RFC 7675 in the host: socket `socket` of `host` (based at `base`) grants each address exactly when a live session's
// agent of `side` consents there, and carries every address it grants.
void check_consent(const World& world, const Host& host, usize side, u32 socket, const Endpoint& base)
{
    for (const Endpoint& peer : kEndpoints)
    {
        bool consented = false;
        for (const IceAgent* agent : world.live[side])
        {
            consented = consented || (agent != nullptr && agent->consent(base, peer, world.clock.now));
        }
        CRD_FUZZ_REQUIRE(!consented || !host.ice.base_lost(socket));
        // Whatever the caller's hint, stale or out of range: one answer, the hint moved only to a grantor.
        u32 hint = ~0U; // out of every range
        const bool granted = host.ice.granted(socket, peer, world.clock.now, hint);
        CRD_FUZZ_REQUIRE(granted == consented);
        const auto live = [&](u32 index)
        {
            return index < kMaxAgents && world.live[side][index] != nullptr;
        };
        CRD_FUZZ_REQUIRE(granted == live(hint));
        for (u32 start = 0U; start <= kMaxAgents; ++start)
        {
            u32 other = start;
            CRD_FUZZ_REQUIRE(host.ice.granted(socket, peer, world.clock.now, other) == granted);
            CRD_FUZZ_REQUIRE(granted ? live(other) : other == start);
        }
        CRD_FUZZ_REQUIRE(!granted || host.ice.carries(socket, peer));
    }
}

// What a host sent: STUN Binding messages, and section 14.2's floor on its new transactions.
void collect(World& world, Host& host, u32 lost)
{
    for (usize socket = 0U; socket < host.count; ++socket)
    {
        CRD_FUZZ_REQUIRE(((lost >> socket) & 1U) == 0U || host.pipes[socket].outbound.empty());
        for (const Packet& packet : host.pipes[socket].outbound)
        {
            StunMessage message;
            CRD_FUZZ_REQUIRE(message.parse(ConstSpan<u8>(packet.bytes, packet.size)) == StunRefusal::None);
            CRD_FUZZ_REQUIRE(message.method() == kStunMethodBinding);
            bool known = false;
            for (const StunId& id : host.started)
            {
                known = known || id == message.id();
            }
            if (message.klass() == StunClass::Request && !known)
            {
                if (host.last_started != kNeverNs)
                {
                    CRD_FUZZ_REQUIRE(world.clock.now - host.last_started >= 5U * kMs);
                }
                host.last_started = world.clock.now;
                static_cast<void>(host.started.try_push_back(message.id()));
            }
            static_cast<void>(world.wire.try_push_back(packet));
        }
        host.pipes[socket].outbound.clear();
    }
}

Pipe* pipe_at(World& world, const Endpoint& to)
{
    for (Pipe& pipe : world.a.pipes)
    {
        if (pipe.local == to)
        {
            return &pipe;
        }
    }
    return (world.b.pipes[0].local == to) ? &world.b.pipes[0] : nullptr;
}

void deliver(World& world, const Packet& packet)
{
    Pipe* const pipe = pipe_at(world, packet.to);
    if (pipe != nullptr)
    {
        static_cast<void>(pipe->inbound.try_push_back(packet));
    }
}

// Agent `slot` of `side` (0 is A), from its own seed.
IceAgent& make_agent(World& world, usize side, usize slot, IceRole role)
{
    world.seeds[side][slot][0] = static_cast<u8>(slot);
    world.seeds[side][slot][1] = static_cast<u8>(side);
    IceConfig config;
    config.role = role;
    config.entropy_seed = ConstSpan<u8>(world.seeds[side][slot]);
    world.agents[side][slot] = std::make_unique<IceAgent>(config);
    return *world.agents[side][slot];
}

// The application's signalling for a generation both hosts took: the host candidates they reported, then every
// candidate list ended.
void exchange(World& world, IceAgent& a, IceAgent& b)
{
    for (const IceCandidate& candidate : world.a.signals.candidates)
    {
        static_cast<void>(b.add_remote(candidate));
    }
    for (const IceCandidate& candidate : world.b.signals.candidates)
    {
        static_cast<void>(a.add_remote(candidate));
    }
    world.a.signals.candidates.clear();
    world.b.signals.candidates.clear();
    a.end_of_local_candidates();
    a.end_of_remote_candidates();
    b.end_of_local_candidates();
    b.end_of_remote_candidates();
}

// Session `session` restarted on both hosts (RFC 8445 section 9): new agents with their predecessors' roles, A's on
// `a_host` alone. Each host refuses exactly when the session's latest generation is gone; one that had completed
// stays live beside its successor, any other ends.
void restart(World& world, usize session, const IceGathered& a_host, const IceGathered& b_host)
{
    if (world.made == kMaxAgents)
    {
        return;
    }
    const usize slot = world.made++;
    Host* const hosts[2] = {&world.a, &world.b};
    const IceGathered* const candidates[2] = {&a_host, &b_host};
    IceAgent* next[2] = {};
    for (usize side = 0U; side < 2U; ++side)
    {
        const IceAgent* const before = world.live[side][world.current[side][session]];
        const IceRole role = (side == 0U) ? IceRole::Controlling : IceRole::Controlled;
        next[side] = &make_agent(world, side, slot, (before != nullptr) ? before->role() : role);
    }
    CRD_FUZZ_REQUIRE(next[0]->set_remote_credentials(next[1]->local_ufrag(), next[1]->local_password()));
    CRD_FUZZ_REQUIRE(next[1]->set_remote_credentials(next[0]->local_ufrag(), next[0]->local_password()));
    for (usize side = 0U; side < 2U; ++side)
    {
        const u32 old = world.current[side][session];
        IceAgent* const before = world.live[side][old];
        const bool keeps = before != nullptr && before->state() == IceState::Completed;
        const isize socket = hosts[side]->ice.socket_of(candidates[side]->base);
        const isize index = hosts[side]->ice.restart(old, IceSession{next[side], nullptr},
                                                     ConstSpan<IceGathered>(candidates[side], 1U));
        CRD_FUZZ_REQUIRE((index >= 0) == (before != nullptr && socket >= 0));
        if (index < 0)
        {
            continue;
        }
        CRD_FUZZ_REQUIRE(static_cast<usize>(index) < kMaxAgents && world.live[side][index] == nullptr);
        world.live[side][index] = next[side];
        world.live[side][old] = keeps ? before : nullptr;
        world.current[side][session] = static_cast<u32>(index);
    }
    exchange(world, *next[0], *next[1]);
}

// The sockets of `host` whose bases are lost, bit i for socket i.
u32 lost_of(const Host& host)
{
    u32 lost = 0U;
    for (u32 socket = 0U; socket < host.count; ++socket)
    {
        lost |= host.ice.base_lost(socket) ? (1U << socket) : 0U;
    }
    return lost;
}

void turn(World& world)
{
    const u32 lost = lost_of(world.a);
    for (Host* host : {&world.a, &world.b})
    {
        const u64 next = host->loop.poll();
        CRD_FUZZ_REQUIRE(next > world.clock.now);
        const IoLoopCounters& counters = host->loop.counters();
        CRD_FUZZ_REQUIRE(counters.multiplexed == host->ice.counters().received);
        CRD_FUZZ_REQUIRE(host->ice.counters().unmatched <= host->ice.counters().received);
    }
    collect(world, world.a, lost);
    collect(world, world.b, 0U);
    check_consent(world, world.a, 0U, 0U, kEndpoints[0]);
    check_consent(world, world.a, 0U, 1U, kEndpoints[1]);
    check_consent(world, world.b, 1U, 0U, kEndpoints[2]);
}

// A's addresses read (IceHost::on_addresses) without socket `socket`'s when `lose`, otherwise with both: exactly that
// base is lost and the other restored.
void change_addresses(World& world, bool lose, u32 socket)
{
    HostAddress addresses[2];
    usize count = 0U;
    for (u32 index = 0U; index < 2U; ++index)
    {
        if (!lose || index != socket)
        {
            addresses[count++].address = kEndpoints[index].address;
        }
    }
    world.a.ice.on_addresses(ConstSpan<HostAddress>(addresses, count), true, world.clock.now);
    for (u32 index = 0U; index < 2U; ++index)
    {
        const bool lost = lose && index == socket;
        CRD_FUZZ_REQUIRE(world.a.ice.base_lost(index) == lost);
        CRD_FUZZ_REQUIRE((world.a.ice.socket_of(kEndpoints[index]) < 0) == lost);
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0U || size > kMaxInput)
    {
        return 0;
    }
    // One arena for every input: what an input takes, its objects give back when it ends.
    static crd::memory::TlsfAllocator heap(2U * 1024U * 1024U, nullptr, "fuzz-ice-host");
    Reader input{data, size};
    const usize sessions = 1U + input.byte() % kMaxSessions;
    World world(heap);
    world.sessions = sessions;
    CRD_FUZZ_REQUIRE(world.a.ice.ready() && world.a.loop.ready() && world.b.ice.ready() && world.b.loop.ready());
    IceGathered a_hosts[2];
    for (usize index = 0U; index < 2U; ++index)
    {
        a_hosts[index].address = kEndpoints[index];
        a_hosts[index].base = kEndpoints[index];
        a_hosts[index].local_preference = static_cast<u16>(65535U - 256U * index);
    }
    IceGathered b_host;
    b_host.address = kEndpoints[2];
    b_host.base = kEndpoints[2];
    for (usize index = 0U; index < sessions; ++index)
    {
        IceAgent& a = make_agent(world, 0U, index, IceRole::Controlling);
        IceAgent& b = make_agent(world, 1U, index, IceRole::Controlled);
        CRD_FUZZ_REQUIRE(a.set_remote_credentials(b.local_ufrag(), b.local_password()));
        CRD_FUZZ_REQUIRE(b.set_remote_credentials(a.local_ufrag(), a.local_password()));
        CRD_FUZZ_REQUIRE(world.a.ice.add(IceSession{&a, nullptr}, ConstSpan<IceGathered>(a_hosts, 2U)) ==
                         static_cast<isize>(index));
        CRD_FUZZ_REQUIRE(world.b.ice.add(IceSession{&b, nullptr}, ConstSpan<IceGathered>(&b_host, 1U)) ==
                         static_cast<isize>(index));
        world.live[0][index] = &a;
        world.live[1][index] = &b;
        world.current[0][index] = static_cast<u32>(index);
        world.current[1][index] = static_cast<u32>(index);
        exchange(world, a, b);
    }
    world.made = sessions;

    while (!input.done())
    {
        const u8 operation = input.byte();
        switch (operation & 0x07U)
        {
            case 0U: // advance and turn
                world.clock.now += (1U + input.byte()) * kMs;
                turn(world);
                break;
            case 1U: // deliver one datagram of the wire
            case 2U: // deliver it and keep a copy (a duplicate)
            case 3U: // drop it
            {
                const u8 pick = input.byte(); // read whatever the wire holds, so later operations keep their place
                if (!world.wire.empty())
                {
                    const usize index = pick % world.wire.size();
                    const Packet packet = world.wire[index];
                    if ((operation & 0x07U) != 3U)
                    {
                        deliver(world, packet);
                    }
                    if ((operation & 0x07U) != 2U)
                    {
                        world.wire[index] = world.wire[world.wire.size() - 1U];
                        world.wire.pop_back();
                    }
                }
                break;
            }
            case 4U: // a datagram of the input's own, from anywhere, to any socket
            {
                Packet packet;
                packet.from = kEndpoints[input.byte() % 4U];
                packet.to = kEndpoints[input.byte() % 3U];
                packet.size = input.byte();
                for (usize index = 0U; index < packet.size; ++index)
                {
                    packet.bytes[index] = input.byte();
                }
                deliver(world, packet);
                break;
            }
            case 5U: // a wire datagram replayed with one byte flipped, from the attacker or its sender
            {
                const u8 pick = input.byte();
                const u8 place = input.byte();
                const u8 flip = input.byte();
                if (!world.wire.empty())
                {
                    Packet packet = world.wire[pick % world.wire.size()];
                    const usize at = place % packet.size;
                    packet.bytes[at] = static_cast<u8>(packet.bytes[at] ^ (1U + flip));
                    packet.from = ((operation & 0x08U) != 0U) ? kEndpoints[3] : packet.from;
                    deliver(world, packet);
                }
                break;
            }
            case 6U: // a session of A ends, or (bit 3) a session restarts on both hosts
            {
                const usize session = input.byte() % sessions;
                if ((operation & 0x08U) != 0U)
                {
                    restart(world, session, a_hosts[input.byte() & 1U], b_host);
                    break;
                }
                world.a.ice.remove(world.current[0][session]);
                world.live[0][world.current[0][session]] = nullptr;
                break;
            }
            default:
                if ((operation & 0x10U) == 0U)
                {
                    world.clock.now += 1U;
                    turn(world);
                    break;
                }
                change_addresses(world, (operation & 0x08U) != 0U, input.byte() & 1U);
                break;
        }
    }
    for (u32 index = 0U; index < kMaxAgents; ++index)
    {
        world.a.ice.remove(index);
        world.b.ice.remove(index);
    }
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    // Two sessions over a clean wire, turned and delivered until both complete; three sessions with forged
    // datagrams of every protocol class among them; a replay with a flipped byte; a session removed mid-run; a session
    // restarted once complete.
    u8 clean[256] = {1U};
    usize at = 1U;
    for (usize step = 0U; step < 60U && at + 4U <= sizeof(clean); ++step)
    {
        clean[at++] = 0x00U; // advance 5 ms and turn
        clean[at++] = 4U;
        clean[at++] = 0x01U; // deliver the first datagram of the wire
        clean[at++] = 0x00U;
    }
    const u8 forged[] = {0x02U, 0x00U, 0x09U, 0x04U, 0x03U, 0x00U, 0x08U, 0x00U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U,
                         0xA4U, 0x42U, 0x04U, 0x00U, 0x01U, 0x04U, 0x41U, 0x01U, 0x02U, 0x03U, 0x04U, 0x00U, 0x01U,
                         0x04U, 0x02U, 0x14U, 0xFEU, 0xFDU, 0x04U, 0x03U, 0x02U, 0x45U, 0x00U, 0x00U, 0x30U, 0x00U};
    const u8 replayed[] = {0x00U, 0x00U, 0x04U, 0x01U, 0x00U, 0x00U, 0x04U, 0x05U, 0x00U, 0x10U, 0x07U,
                           0x0DU, 0x00U, 0x03U, 0x00U, 0x02U, 0x00U, 0x00U, 0x30U, 0x01U, 0x00U, 0x00U, 0x30U};
    const u8 removed[] = {0x01U, 0x00U, 0x04U, 0x01U, 0x00U, 0x06U, 0x01U, 0x00U, 0x09U, 0x01U, 0x00U, 0x00U, 0x40U};
    sink.add("clean", clean, at);
    sink.add("forged", forged, sizeof(forged));
    sink.add("replayed", replayed, sizeof(replayed));
    sink.add("removed", removed, sizeof(removed));
    // One session turned every 10 ms with four datagrams delivered a turn, for a second (it completes), restarted onto
    // A's second socket, then run as long again.
    u8 restarted[2048] = {0U};
    usize length = 1U;
    for (usize step = 0U; step < 200U; ++step)
    {
        if (step == 100U)
        {
            restarted[length++] = 0x0EU; // restart session 0 with A on socket 1
            restarted[length++] = 0x00U;
            restarted[length++] = 0x01U;
        }
        restarted[length++] = 0x00U; // advance 10 ms and turn
        restarted[length++] = 9U;
        for (usize datagram = 0U; datagram < 4U; ++datagram)
        {
            restarted[length++] = 0x01U; // deliver the first datagram of the wire
            restarted[length++] = 0x00U;
        }
    }
    sink.add("restarted", restarted, length);
    // The same session completed, then A's better base lost (its session fails), restored, and the session restarted
    // onto it.
    u8 moved[2304] = {0U};
    length = 1U;
    for (usize step = 0U; step < 220U; ++step)
    {
        if (step == 100U)
        {
            moved[length++] = 0x1FU; // A's addresses without socket 0's
            moved[length++] = 0x00U;
        }
        if (step == 110U)
        {
            moved[length++] = 0x17U; // both again
            moved[length++] = 0x00U;
            moved[length++] = 0x0EU; // restart session 0 with A on socket 0
            moved[length++] = 0x00U;
            moved[length++] = 0x00U;
        }
        moved[length++] = 0x00U; // advance 10 ms and turn
        moved[length++] = 9U;
        for (usize datagram = 0U; datagram < 4U; ++datagram)
        {
            moved[length++] = 0x01U; // deliver the first datagram of the wire
            moved[length++] = 0x00U;
        }
    }
    sink.add("moved", moved, length);
}
