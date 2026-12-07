// crd-net -- ICE on the host's sockets (NET-REACH; contract: docs/design/network-foundation.md#ice-host). Two hosts,
// each an I/O loop over virtual sockets shared by QUIC and its IceHost, one behind a full-cone NAT, joined by a wire
// of one millisecond with per-session STUN servers: many sessions routed by fragment and transaction, the 5 ms floor
// across them shared in turn, gathering stopped at completion and consent carried on; a stalled socket; refusals; and
// one socket bound per host candidate on the host's loopback.

#include "ingress_fixture.hpp"
#include "loop_fixture.hpp"

#include <crd/containers/fixed_array.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/ice_host.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <memory>
#include <thread>

namespace
{
using crd::isize;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::FixedArray;
using crd::containers::Span;
using namespace crd::net;
using namespace crd::net::testing;

constexpr u64 kMs = 1'000'000U;
constexpr u64 kSecond = 1000U * kMs;
constexpr usize kSessions = 12U;

Endpoint at(u8 a, u8 b, u8 c, u8 d, crd::u16 port)
{
    return Endpoint{IpAddress::v4(a, b, c, d), port};
}

// IceHost::granted asked with every hint, stale and out of range among them: one answer whatever the hint; a hint
// that grants keeps its place, and one that does not is moved only on a grant.
bool granted_by_any_hint(const IceHost& ice, u32 socket, const Endpoint& peer, u64 now_ns)
{
    u32 first = kIceMaxSessions;
    const bool answer = ice.granted(socket, peer, now_ns, first);
    bool same = true;
    for (u32 start = 0U; start <= kIceMaxSessions; ++start)
    {
        u32 hint = start;
        same = same && ice.granted(socket, peer, now_ns, hint) == answer;
        u32 kept = hint;
        same = same && (answer ? ice.granted(socket, peer, now_ns, kept) && kept == hint : hint == start);
    }
    CHECK(same);
    return answer;
}

// Session i's own STUN server, so the wire can tell whose gathering request it carries.
Endpoint server_of(usize session)
{
    return at(192, 0, 2, static_cast<u8>(10U + session), 3478U);
}

// What reaches QUIC on a shared socket: nothing in these runs, as no QUIC is sent.
class QuicCount final : public IngressHandler
{
public:
    void on_route(const IngressDecision&, const ReceivedDatagram&, u64) noexcept override { ++seen; }
    void on_admit(const IngressDecision&, const ReceivedDatagram&, u64) noexcept override { ++seen; }
    void on_early(const IngressDecision&, const ReceivedDatagram&, u64) noexcept override { ++seen; }
    [[nodiscard]] bool on_unrouted(const IngressDecision&, const ReceivedDatagram&, u64) noexcept override
    {
        ++seen;
        return true;
    }
    [[nodiscard]] u64 on_timers(u64) noexcept override { return kNeverNs; }

    usize seen = 0U;
};

class Events final : public IceHostEvents
{
public:
    struct Signal
    {
        u32 session = 0U;
        IceCandidate candidate;
        bool end = false; // end-of-candidates
    };

    void on_candidate(u32 session, const IceCandidate& candidate) noexcept override
    {
        REQUIRE(signals.try_push_back(Signal{session, candidate, false}));
        ++candidates[session];
    }

    void on_gathered(u32 session) noexcept override
    {
        if (ends_on_gathered != nullptr)
        {
            ends_on_gathered->end_of_local_candidates(); // the application's own end, inside the host's turn
        }
        ++gathered[session];
        REQUIRE(signals.try_push_back(Signal{session, IceCandidate{}, true}));
    }

    // The application restarting a session from its failure, inside the host's turn (IceHost::restart).
    struct Restarter
    {
        IceHost* host = nullptr;
        u32 session = 0U;
        IceSession next;
        IceGathered candidate;
        isize index = -1;
    };

    void on_state(u32 session, IceState state) noexcept override
    {
        completed[session] += (state == IceState::Completed) ? 1U : 0U;
        failed[session] += (state == IceState::Failed) ? 1U : 0U;
        if (state == IceState::Failed && restarter != nullptr && restarter->session == session && restarter->index < 0)
        {
            restarter->index =
                restarter->host->restart(session, restarter->next, ConstSpan<IceGathered>(&restarter->candidate, 1U));
        }
    }

    FixedArray<Signal, 256> signals; // to the peer, delivered on the wire's next tick
    IceAgent* ends_on_gathered = nullptr; // an agent whose local candidates the handler ends at once
    Restarter* restarter = nullptr;
    usize candidates[kIceMaxSessions] = {};
    usize gathered[kIceMaxSessions] = {};
    usize completed[kIceMaxSessions] = {};
    usize failed[kIceMaxSessions] = {};
};

struct Host
{
    Host(TestClock& clock, usize socket_count, const Endpoint* locals, u32 queued, IceFloor* floor)
        : routes(allocator, 4U), buckets(allocator, HandshakeRules{}),
          ingress(IngressConfig{}, routes, buckets, nullptr, nullptr), count(socket_count),
          ice(allocator, set(locals), events, host_config(queued, floor)),
          loop(allocator, set(locals), clock, ingress, quic, loop_config(socket_count), &ice)
    {
        REQUIRE(ice.ready());
        REQUIRE(loop.ready());
    }

    static IceHostConfig host_config(u32 queued, IceFloor* floor)
    {
        IceHostConfig config;
        config.queued = queued;
        config.floor = floor;
        return config;
    }

    static IoLoopConfig loop_config(usize sockets)
    {
        IoLoopConfig config;
        config.multiplexed = (1U << sockets) - 1U;
        return config;
    }

    SocketSet set(const Endpoint* locals)
    {
        DatagramSocket* list[2] = {&sockets[0], &sockets[1]};
        for (usize index = 0U; index < count; ++index)
        {
            sockets[index].local = locals[index];
        }
        return SocketSet(ConstSpan<DatagramSocket*>(list, count));
    }

    CountingAllocator allocator;
    ConnectionIdTable routes;
    HandshakeBuckets buckets;
    Ingress ingress;
    QuicCount quic;
    VirtualSocket sockets[2];
    usize count = 1U;
    Events events;
    IceHost ice;
    IoLoop loop;
};

// A session's agent and gatherer, its pacer shared by both.
struct Session
{
    std::unique_ptr<IceAgent> agent;
    std::unique_ptr<IceGatherer> gatherer;
    IcePacer pacer;
    u8 seed[crd::crypto::kPrfKeyBytes] = {};
    u8 gather_seed[crd::crypto::kPrfKeyBytes] = {};
    Endpoint server;
    isize index = -1;
};

// Host A (two sockets, behind a full-cone NAT at 203.0.113.1, ports 7000 and 7001) and host B (one public socket),
// kSessions sessions each, A's session i controlling with B's session i and gathering from server_of(i).
struct Wire
{
    // `floor`: one floor both hosts share, as two I/O loops of one process would (decision S83.5); null, each its own.
    explicit Wire(u32 queued = 64U, IceFloor* floor = nullptr)
        : a(clock, 2U, a_locals, queued, floor), b(clock, 1U, b_locals, queued, floor)
    {
        for (usize index = 0U; index < kSessions; ++index)
        {
            make(as[index], IceRole::Controlling, index, true);
            make(bs[index], IceRole::Controlled, index + 100U, false);
        }
        for (usize index = 0U; index < kSessions; ++index)
        {
            REQUIRE(as[index].agent->set_remote_credentials(bs[index].agent->local_ufrag(),
                                                            bs[index].agent->local_password()));
            REQUIRE(bs[index].agent->set_remote_credentials(as[index].agent->local_ufrag(),
                                                            as[index].agent->local_password()));
        }
    }

    void make(Session& session, IceRole role, usize index, bool gathers)
    {
        session.seed[0] = static_cast<u8>(index);
        session.seed[1] = 0x51U;
        session.gather_seed[0] = static_cast<u8>(index);
        session.gather_seed[1] = 0x52U;
        session.server = server_of(index % kSessions);
        IceConfig config;
        config.role = role;
        config.entropy_seed = ConstSpan<u8>(session.seed);
        config.pacer = &session.pacer;
        session.agent = std::make_unique<IceAgent>(config);
        REQUIRE(session.agent->ready());
        if (gathers)
        {
            IceGatherConfig gather;
            gather.servers = ConstSpan<Endpoint>(&session.server, 1U);
            gather.entropy_seed = ConstSpan<u8>(session.gather_seed);
            gather.pacer = &session.pacer;
            session.gatherer = std::make_unique<IceGatherer>(gather);
            REQUIRE(session.gatherer->ready());
        }
    }

    void add_all()
    {
        for (usize index = 0U; index < kSessions; ++index)
        {
            add(index);
        }
    }

    // Session `index` on both hosts: A's over both sockets, B's ending its candidates at once (its host's alone).
    void add(usize index)
    {
        IceGathered hosts[2];
        for (usize base = 0U; base < 2U; ++base)
        {
            hosts[base].address = a_locals[base];
            hosts[base].base = a_locals[base];
            hosts[base].local_preference = static_cast<crd::u16>(65535U - 256U * base);
        }
        as[index].index =
            a.ice.add(IceSession{as[index].agent.get(), as[index].gatherer.get()}, ConstSpan<IceGathered>(hosts, 2U));
        REQUIRE(as[index].index == static_cast<isize>(index));
        const IceGathered host = b_host();
        bs[index].index = b.ice.add(IceSession{bs[index].agent.get(), nullptr}, ConstSpan<IceGathered>(&host, 1U));
        REQUIRE(bs[index].index == static_cast<isize>(index));
        REQUIRE(b.events.signals.try_push_back(Events::Signal{static_cast<u32>(index), IceCandidate{}, true}));
    }

    [[nodiscard]] IceGathered a_host(usize socket) const
    {
        IceGathered host;
        host.address = a_locals[socket];
        host.base = a_locals[socket];
        return host;
    }

    [[nodiscard]] IceGathered b_host() const
    {
        IceGathered host;
        host.address = b_locals[0];
        host.base = b_locals[0];
        return host;
    }

    // One millisecond: signalling, the wire (dropping everything while cut), both loops' turns.
    void tick()
    {
        signal(a.events, as, bs);
        signal(b.events, bs, as);
        if (cut)
        {
            a.sockets[0].sent_count = 0U;
            a.sockets[1].sent_count = 0U;
            b.sockets[0].sent_count = 0U;
        }
        for (usize index = 0U; index < 2U; ++index)
        {
            carry_from_a(index);
        }
        carry_from_b();
        static_cast<void>(a.loop.poll());
        static_cast<void>(b.loop.poll());
        clock.now += kMs;
    }

    template <class Done> bool run(u64 span_ns, Done done)
    {
        const u64 end = clock.now + span_ns;
        while (!done())
        {
            if (clock.now >= end)
            {
                return false;
            }
            tick();
        }
        return true;
    }

    [[nodiscard]] bool all_completed() const
    {
        for (usize index = 0U; index < kSessions; ++index)
        {
            if (as[index].agent->state() != IceState::Completed || bs[index].agent->state() != IceState::Completed)
            {
                return false;
            }
        }
        return true;
    }

    // The application's signalling: a candidate to the peer; the end of a session's candidates ends its own and the
    // peer's (A's gathering ended, or B had only its host candidate).
    static void signal(Events& from, Session (&own)[kSessions], Session (&to)[kSessions])
    {
        for (const Events::Signal& signal : from.signals)
        {
            if (signal.end)
            {
                own[signal.session].agent->end_of_local_candidates();
                to[signal.session].agent->end_of_remote_candidates();
                continue;
            }
            static_cast<void>(to[signal.session].agent->add_remote(signal.candidate));
        }
        from.signals.clear();
    }

    Endpoint nat_of(usize socket) const { return at(203, 0, 113, 1, static_cast<crd::u16>(7000U + socket)); }

    // Which session a request from A belongs to: its STUN server, or the USERNAME's second fragment (A's own).
    [[nodiscard]] isize session_of_request(const Endpoint& to, ConstSpan<u8> bytes) const
    {
        for (usize index = 0U; index < kSessions; ++index)
        {
            if (to == as[index].server)
            {
                return static_cast<isize>(index);
            }
        }
        StunMessage message;
        StunAttribute username;
        if (message.parse(bytes) != StunRefusal::None || !message.find(iana::kStunAttributeUsername, username))
        {
            return -1;
        }
        for (usize index = 0U; index < kSessions; ++index)
        {
            const ConstSpan<u8> fragment = as[index].agent->local_ufrag();
            if (username.value.size() > fragment.size() &&
                std::memcmp(username.value.data() + username.value.size() - fragment.size(), fragment.data(),
                            fragment.size()) == 0)
            {
                return static_cast<isize>(index);
            }
        }
        return -1;
    }

    // Section 14.2 at the wire: each request's first send (a new transaction ID) from one host.
    void record(FixedArray<StunId, 4096>& seen, FixedArray<u64, 4096>& times, FixedArray<isize, 4096>& owners,
                ConstSpan<u8> bytes, isize owner)
    {
        StunMessage message;
        if (message.parse(bytes) != StunRefusal::None || message.klass() != StunClass::Request)
        {
            return;
        }
        for (const StunId& id : seen)
        {
            if (std::memcmp(id.bytes, message.id().bytes, sizeof(id.bytes)) == 0)
            {
                return; // a retransmission
            }
        }
        REQUIRE(seen.try_push_back(message.id()));
        REQUIRE(times.try_push_back(clock.now));
        REQUIRE(owners.try_push_back(owner));
    }

    void carry_from_a(usize socket)
    {
        VirtualSocket& from = a.sockets[socket];
        for (usize index = 0U; index < from.sent_count; ++index)
        {
            const VirtualSocket::Outbound& out = from.sent[index];
            const isize owner = session_of_request(out.peer, out.datagram.view());
            record(a_seen, a_times, a_owners, out.datagram.view(), owner);
            if (owner >= 0 && out.peer == server_of(static_cast<usize>(owner)))
            {
                gather_after[static_cast<usize>(owner)] +=
                    (as[static_cast<usize>(owner)].agent->state() != IceState::Running) ? 1U : 0U;
                answer(out.datagram.view(), nat_of(socket), out.peer, from);
                continue;
            }
            if (out.peer == b_locals[0])
            {
                b.sockets[0].deliver(out.datagram, nat_of(socket)); // through the NAT
                continue;
            }
            ++stray;
        }
        from.sent_count = 0U;
    }

    void carry_from_b()
    {
        VirtualSocket& from = b.sockets[0];
        for (usize index = 0U; index < from.sent_count; ++index)
        {
            const VirtualSocket::Outbound& out = from.sent[index];
            record(b_seen, b_times, b_owners, out.datagram.view(), -1);
            bool carried = false;
            for (usize socket = 0U; socket < 2U; ++socket)
            {
                if (out.peer == nat_of(socket))
                {
                    a.sockets[socket].deliver(out.datagram, b_locals[0]); // full cone: anyone reaches the mapping
                    carried = true;
                }
            }
            stray += carried ? 0U : 1U; // A's private addresses are reached from nowhere
        }
        from.sent_count = 0U;
    }

    // A STUN server's answer to `request` from `source`, back to `to` (through the NAT).
    void answer(ConstSpan<u8> request, const Endpoint& source, const Endpoint& server, VirtualSocket& to)
    {
        Datagram reply;
        const ConstSpan<u8> bytes =
            stun_answer_binding(request, source, StunServerConfig{}, Span<u8>(reply.bytes, sizeof(reply.bytes)));
        REQUIRE(!bytes.empty());
        reply.size = bytes.size();
        to.deliver(reply, server);
    }

    TestClock clock;
    Endpoint a_locals[2] = {at(10, 0, 0, 1, 5000U), at(10, 0, 1, 1, 5001U)};
    Endpoint b_locals[1] = {at(198, 51, 100, 2, 6000U)};
    Session as[kSessions]; // before the hosts: a host outlives none of its sessions
    Session bs[kSessions];
    Host a;
    Host b;
    FixedArray<StunId, 4096> a_seen;
    FixedArray<u64, 4096> a_times;
    FixedArray<isize, 4096> a_owners;
    FixedArray<StunId, 4096> b_seen;
    FixedArray<u64, 4096> b_times;
    FixedArray<isize, 4096> b_owners;
    usize gather_after[kSessions] = {}; // gathering requests sent after the session ended
    usize stray = 0U;
    bool cut = false;
};

// The new transactions of one host, Ta and the floor: each at least 5 ms after the one before; true when some
// pair is exactly 5 ms apart (the floor, not Ta, held them).
bool floor_held(const FixedArray<u64, 4096>& times, usize count)
{
    bool binding = false;
    for (usize index = 1U; index < count; ++index)
    {
        CHECK(times[index] - times[index - 1U] >= 5U * kMs);
        binding = binding || times[index] - times[index - 1U] == 5U * kMs;
    }
    return binding;
}

TEST_CASE("ICE host: many sessions share the host's sockets, routed by fragment and transaction, the 5 ms floor "
          "across them taken in turn",
          "[net][ice][ice-host][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    wire->add_all();
    // Each A session signalled its two host candidates at once.
    for (usize index = 0U; index < kSessions; ++index)
    {
        CHECK(wire->a.events.candidates[index] == 2U);
    }
    REQUIRE(wire->run(20U * kSecond, [&] { return wire->all_completed(); }));
    const u64 completed_at = wire->clock.now;
    const usize a_new = wire->a_times.size();
    const usize b_new = wire->b_times.size();

    for (usize index = 0U; index < kSessions; ++index)
    {
        // Two server-reflexive candidates gathered through the NAT, gathering's end told once, completion once.
        CHECK(wire->a.events.candidates[index] == 4U);
        CHECK(wire->a.events.gathered[index] == 1U);
        CHECK(wire->a.events.completed[index] == 1U);
        CHECK(wire->b.events.completed[index] == 1U);
        CHECK(wire->a.events.failed[index] == 0U);
        Endpoint base;
        Endpoint remote;
        REQUIRE(wire->as[index].agent->selected(base, remote));
        CHECK(wire->a.ice.socket_of(base) >= 0);
        CHECK(remote == wire->b_locals[0]);
    }
    // Section 14.2 per host: every session's new transactions together once per 5 ms at most, the floor binding.
    CHECK(floor_held(wire->a_times, a_new));
    CHECK(floor_held(wire->b_times, b_new));
    // In turn: the first kSessions new transactions of A are one of each session's, before any has a second.
    bool first_of[kSessions] = {};
    REQUIRE(a_new >= kSessions);
    for (usize index = 0U; index < kSessions; ++index)
    {
        const isize owner = wire->a_owners[index];
        REQUIRE(owner >= 0);
        CHECK_FALSE(first_of[static_cast<usize>(owner)]);
        first_of[static_cast<usize>(owner)] = true;
    }
    // Nothing reached QUIC, every STUN datagram found its session, and none was dropped on the way out.
    CHECK(wire->a.quic.seen == 0U);
    CHECK(wire->b.quic.seen == 0U);
    CHECK(wire->a.loop.counters().multiplexed != 0U);
    CHECK(wire->a.loop.counters().foreign == 0U);
    CHECK(wire->a.ice.counters().unmatched == 0U);
    CHECK(wire->b.ice.counters().unmatched == 0U);
    CHECK(wire->a.ice.counters().send_dropped == 0U);
    CHECK(wire->a.ice.counters().sent != 0U);

    // Twenty seconds on: consent's requests keep every session Completed through the host's routing, and no
    // gathering request leaves once a session ended (section 5.1.1.4: completion stops the keepalives).
    REQUIRE_FALSE(wire->run(20U * kSecond, [] { return false; }));
    CHECK(wire->all_completed());
    for (usize index = 0U; index < kSessions; ++index)
    {
        CHECK(wire->gather_after[index] == 0U);
        CHECK(wire->a.events.completed[index] == 1U);
    }
    CHECK(wire->a_times.size() > a_new + 2U * kSessions); // consent requests, each a new transaction
    CHECK(completed_at < 2U * kSecond);
    // Consent's requests are new transactions too: the floor held them with every other.
    CHECK(floor_held(wire->a_times, wire->a_times.size()));
    CHECK(floor_held(wire->b_times, wire->b_times.size()));

    // Another session's transaction holds the floor for ten seconds: no consent request leaves meanwhile, each agent
    // waits for the floor, and they resume after it.
    IceFloor& floor = *wire->as[0].pacer.floor;
    REQUIRE(floor.claim(wire->clock.now + 10U * kSecond - floor.interval_ns()));
    const usize held = wire->a_times.size();
    REQUIRE_FALSE(wire->run(9U * kSecond, [] { return false; }));
    CHECK(wire->a_times.size() == held);
    for (usize index = 0U; index < kSessions; ++index)
    {
        CHECK(wire->as[index].agent->deadline_ns() >= floor.next_ns());
    }
    REQUIRE_FALSE(wire->run(3U * kSecond, [] { return false; }));
    CHECK(wire->a_times.size() > held);
    CHECK(wire->all_completed()); // 30 s of consent expiry not reached
}

TEST_CASE("ICE host: two hosts sharing one floor, as two I/O loops of a process, start their new transactions 5 ms "
          "apart together",
          "[net][ice][ice-host][net-reach]")
{
    IceFloor shared;
    auto wire = std::make_unique<Wire>(64U, &shared);
    CHECK(&wire->a.ice.floor() == &shared);
    CHECK(&wire->b.ice.floor() == &shared);
    wire->add_all();
    CHECK(wire->as[0].pacer.floor == &shared);
    CHECK(wire->bs[0].pacer.floor == &shared);
    REQUIRE(wire->run(20U * kSecond, [&] { return wire->all_completed(); }));
    REQUIRE_FALSE(wire->run(10U * kSecond, [] { return false; })); // consent's requests too
    CHECK(wire->all_completed());
    // Both hosts' new transactions merged in time: never two within 5 ms, the floor binding at some.
    FixedArray<u64, 4096> merged;
    usize a = 0U;
    usize b = 0U;
    while (a < wire->a_times.size() || b < wire->b_times.size())
    {
        const bool from_a =
            b == wire->b_times.size() || (a < wire->a_times.size() && wire->a_times[a] <= wire->b_times[b]);
        const u64 next = from_a ? wire->a_times[a] : wire->b_times[b];
        a += from_a ? 1U : 0U;
        b += from_a ? 0U : 1U;
        REQUIRE(merged.try_push_back(next));
    }
    REQUIRE(wire->a_times.size() > kSessions);
    REQUIRE(wire->b_times.size() > kSessions);
    CHECK(floor_held(merged, merged.size()));
    CHECK(wire->a.ice.counters().unmatched == 0U);
    CHECK(wire->b.ice.counters().unmatched == 0U);
}

TEST_CASE("ICE floor: one claim per interval from any number of threads, the winners' times at least the interval "
          "apart",
          "[net][ice][ice-host][net-reach]")
{
    static constexpr usize kThreads = 8U;
    static constexpr usize kRounds = 500U;
    static constexpr u64 kInterval = 5U * kMs;
    // Every thread claims at the same instant, round after round: exactly one wins each.
    {
        IceFloor floor(kInterval);
        std::atomic<usize> wins{0U};
        std::atomic<usize> arrived{0U};
        std::thread threads[kThreads];
        for (std::thread& thread : threads)
        {
            thread = std::thread(
                [&]
                {
                    for (usize round = 0U; round < kRounds; ++round)
                    {
                        arrived.fetch_add(1U);
                        while (arrived.load() < (round + 1U) * kThreads)
                        {
                            std::this_thread::yield();
                        }
                        if (floor.claim(round * kInterval))
                        {
                            wins.fetch_add(1U);
                        }
                    }
                });
        }
        for (std::thread& thread : threads)
        {
            thread.join();
        }
        CHECK(wins.load() == kRounds);
        CHECK(floor.next_ns() == kRounds * kInterval);
    }
    // Every thread claims at times it draws from one advancing clock (a step a tenth of the interval): the winners'
    // times, gathered across threads, are at least an interval apart, and the floor binds.
    {
        IceFloor floor(kInterval);
        std::atomic<u64> clock{0U};
        static u64 won[kThreads][kRounds];
        usize counts[kThreads] = {};
        std::thread threads[kThreads];
        for (usize index = 0U; index < kThreads; ++index)
        {
            threads[index] = std::thread(
                [&, index]
                {
                    for (usize round = 0U; round < kRounds; ++round)
                    {
                        const u64 now = clock.fetch_add(kInterval / 10U);
                        if (floor.claim(now))
                        {
                            won[index][counts[index]++] = now;
                        }
                    }
                });
        }
        for (std::thread& thread : threads)
        {
            thread.join();
        }
        // Merge by selection (the lists are each in order): every gap at least the interval.
        usize heads[kThreads] = {};
        u64 last = 0U;
        usize total = 0U;
        bool binding = false;
        for (;;)
        {
            usize best = kThreads;
            for (usize index = 0U; index < kThreads; ++index)
            {
                if (heads[index] < counts[index] &&
                    (best == kThreads || won[index][heads[index]] < won[best][heads[best]]))
                {
                    best = index;
                }
            }
            if (best == kThreads)
            {
                break;
            }
            const u64 now = won[best][heads[best]++];
            if (total != 0U)
            {
                CHECK(now - last >= kInterval);
                binding = binding || now - last < 2U * kInterval;
            }
            last = now;
            ++total;
        }
        CHECK(total > 1U);
        CHECK(binding);
    }
}

TEST_CASE("ICE host: a path its pairs carry is granted while a session's peer consents to it, and never once "
          "consent lapses or every session carrying it is gone",
          "[net][ice][ice-host][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    wire->add_all();
    REQUIRE(wire->run(20U * kSecond, [&] { return wire->all_completed(); }));
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(base, remote));
    const isize found = wire->a.ice.socket_of(base);
    REQUIRE(found >= 0);
    const u32 socket = static_cast<u32>(found);
    // Consent is the 5-tuple's: granted while some session's agent holds it there.
    const auto consented = [&](u32 on, const Endpoint& peer)
    {
        bool any = false;
        for (const Session& session : wire->as)
        {
            any = any || session.agent->consent(wire->a_locals[on], peer, wire->clock.now);
        }
        return any;
    };
    CHECK(wire->a.ice.carries(socket, remote));
    CHECK(granted_by_any_hint(wire->a.ice, socket, remote, wire->clock.now));
    // A stranger's path and a socket outside the set are carried by nothing and granted nothing.
    const Endpoint stranger = at(198, 51, 100, 9, 6000U);
    CHECK_FALSE(wire->a.ice.carries(socket, stranger));
    CHECK_FALSE(granted_by_any_hint(wire->a.ice, socket, stranger, wire->clock.now));
    CHECK_FALSE(wire->a.ice.carries(2U, remote));
    CHECK_FALSE(granted_by_any_hint(wire->a.ice, 2U, remote, wire->clock.now));
    // Both of A's bases pair with B: the other base's path is carried, and granted exactly when a session selected it.
    CHECK(wire->a.ice.carries(1U - socket, remote));
    CHECK(granted_by_any_hint(wire->a.ice, 1U - socket, remote, wire->clock.now) == consented(1U - socket, remote));
    // B's side carries and grants its selected pair (A's NAT mapping) the same way.
    Endpoint b_base;
    Endpoint b_remote;
    REQUIRE(wire->bs[0].agent->selected(b_base, b_remote));
    CHECK(wire->b.ice.carries(0U, b_remote));
    CHECK(granted_by_any_hint(wire->b.ice, 0U, b_remote, wire->clock.now));
    // A connection's hint names the session that granted its last datagram; that session removed, the path is granted
    // exactly while another session consents there, and the hint moves to it.
    u32 hint = kIceMaxSessions;
    REQUIRE(wire->a.ice.granted(socket, remote, wire->clock.now, hint));
    const u32 first = hint;
    bool others = false;
    for (usize index = 0U; index < kSessions; ++index)
    {
        others = others ||
                 (index != first && wire->as[index].agent->consent(wire->a_locals[socket], remote, wire->clock.now));
    }
    wire->a.ice.remove(first);
    CHECK(wire->a.ice.granted(socket, remote, wire->clock.now, hint) == others);
    CHECK((hint != first) == others);
    CHECK(granted_by_any_hint(wire->a.ice, socket, remote, wire->clock.now) == others);
    REQUIRE(wire->a.ice.add(IceSession{wire->as[first].agent.get(), nullptr}, ConstSpan<IceGathered>{}) ==
            static_cast<isize>(first));
    CHECK(granted_by_any_hint(wire->a.ice, socket, remote, wire->clock.now));

    // B ends every session: its paths are carried and granted by nothing at once (fail closed), and A's consent
    // requests go unanswered, so A's grant on each base ends exactly when its last agent's consent there expires,
    // at most 30 s after B's last answer, and never returns.
    for (u32 index = 0U; index < kSessions; ++index)
    {
        wire->b.ice.remove(index);
    }
    CHECK_FALSE(wire->b.ice.carries(0U, b_remote));
    CHECK_FALSE(granted_by_any_hint(wire->b.ice, 0U, b_remote, wire->clock.now));
    const u64 removed = wire->clock.now;
    u64 lapsed = 0U;
    const auto lapse = [&]
    {
        bool any = false;
        for (u32 on = 0U; on < 2U; ++on)
        {
            const bool granted = granted_by_any_hint(wire->a.ice, on, remote, wire->clock.now);
            CHECK(granted == consented(on, remote));
            any = any || granted;
        }
        lapsed = any ? 0U : wire->clock.now;
        return !any;
    };
    REQUIRE(wire->run(40U * kSecond, lapse));
    CHECK(lapsed > removed + 23U * kSecond); // each last answer came at most one period (6 s) before the removal
    CHECK(lapsed <= removed + 30U * kSecond);
    REQUIRE_FALSE(
        wire->run(2U * kSecond, [&] { return granted_by_any_hint(wire->a.ice, socket, remote, wire->clock.now); }));
    CHECK(wire->as[0].agent->failure() == IceFailure::ConsentExpired);
    CHECK(wire->a.ice.carries(socket, remote)); // still carried: a new connection there is guarded and refused too

    // A ends every session: nothing is carried; taking one lapsed agent back carries its path again, still refused.
    for (u32 index = 0U; index < kSessions; ++index)
    {
        wire->a.ice.remove(index);
    }
    CHECK_FALSE(wire->a.ice.carries(socket, remote));
    REQUIRE(wire->a.ice.add(IceSession{wire->as[0].agent.get(), nullptr}, ConstSpan<IceGathered>{}) == 0);
    CHECK(wire->a.ice.carries(socket, remote));
    CHECK_FALSE(granted_by_any_hint(wire->a.ice, socket, remote, wire->clock.now));
}

TEST_CASE("ICE host: a session removed takes its grant with it while its peer still consents",
          "[net][ice][ice-host][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    wire->add_all();
    REQUIRE(wire->run(20U * kSecond, [&] { return wire->all_completed(); }));
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(base, remote));
    const u32 socket = static_cast<u32>(wire->a.ice.socket_of(base));
    REQUIRE(granted_by_any_hint(wire->a.ice, socket, remote, wire->clock.now));
    for (u32 index = 0U; index < kSessions; ++index)
    {
        REQUIRE(wire->as[index].agent->state() == IceState::Completed);
        wire->a.ice.remove(index);
    }
    // Every agent still holds consent, but none is the host's any more: the path is refused at once.
    CHECK(wire->as[0].agent->consent(base, remote, wire->clock.now));
    CHECK_FALSE(wire->a.ice.carries(socket, remote));
    CHECK_FALSE(granted_by_any_hint(wire->a.ice, socket, remote, wire->clock.now));
}

TEST_CASE("ICE host: a request naming no session and a response none awaits are dropped unanswered",
          "[net][ice][ice-host][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    wire->add_all();
    // A check for a fragment no session holds, signed for nobody.
    u8 storage[256];
    StunId id{};
    id.bytes[0] = 9U;
    StunWriter writer(Span<u8>(storage), iana::kStunMethodBinding, StunClass::Request, id);
    const char* name = "nobody:here";
    REQUIRE(writer.add_text(iana::kStunAttributeUsername,
                            ConstSpan<u8>(reinterpret_cast<const u8*>(name), std::strlen(name))));
    REQUIRE(writer.add_fingerprint());
    Datagram stray;
    std::memcpy(stray.bytes, writer.bytes().data(), writer.bytes().size());
    stray.size = writer.bytes().size();
    wire->a.sockets[0].deliver(stray, at(198, 51, 100, 99, 1234U));
    // A first fragment a session's only begins: the whole fragment names the session, never a prefix.
    constexpr u8 rest[] = {'Z', ':', 'p', 'e', 'e', 'r'};
    u8 longer[64] = {};
    const ConstSpan<u8> ufrag = wire->as[3].agent->local_ufrag();
    std::memcpy(longer, ufrag.data(), ufrag.size());
    std::memcpy(longer + ufrag.size(), rest, sizeof(rest));
    StunWriter prefixed(Span<u8>(storage), iana::kStunMethodBinding, StunClass::Request, id);
    REQUIRE(prefixed.add_text(iana::kStunAttributeUsername, ConstSpan<u8>(longer, ufrag.size() + sizeof(rest))));
    REQUIRE(prefixed.add_fingerprint());
    Datagram near;
    std::memcpy(near.bytes, prefixed.bytes().data(), prefixed.bytes().size());
    near.size = prefixed.bytes().size();
    wire->a.sockets[0].deliver(near, at(198, 51, 100, 99, 1234U));
    // A success response to a transaction no session sent.
    stray.bytes[0] = 0x01U;
    stray.bytes[1] = 0x01U;
    wire->a.sockets[1].deliver(stray, at(198, 51, 100, 99, 1234U));
    static_cast<void>(wire->a.loop.poll());
    CHECK(wire->a.ice.counters().received == 3U);
    CHECK(wire->a.ice.counters().unmatched == 3U);
    for (usize socket = 0U; socket < 2U; ++socket)
    {
        for (usize index = 0U; index < wire->a.sockets[socket].sent_count; ++index)
        {
            CHECK_FALSE(wire->a.sockets[socket].sent[index].peer == at(198, 51, 100, 99, 1234U));
        }
    }
    CHECK(wire->a.quic.seen == 0U);
}

TEST_CASE("ICE host: a socket the host stalls holds back no other base, and its datagrams count as lost",
          "[net][ice][ice-host][net-reach]")
{
    // Eight slots over two sockets: the stalled one may hold six, each a datagram that waits, then drops its next.
    auto wire = std::make_unique<Wire>(8U);
    wire->a.sockets[1].busy_after = 0U; // the host takes nothing from A's second socket
    wire->add_all();
    REQUIRE(wire->run(20U * kSecond, [&] { return wire->all_completed(); }));
    CHECK(wire->a.ice.counters().send_dropped != 0U);
    CHECK(wire->a.ice.counters().sent != 0U);
    for (usize index = 0U; index < kSessions; ++index)
    {
        Endpoint base;
        Endpoint remote;
        REQUIRE(wire->as[index].agent->selected(base, remote));
        CHECK(base == wire->a_locals[0]);
        CHECK(wire->a.events.candidates[index] == 3U); // the stalled base's mapping was never learnt
    }
}

TEST_CASE("ICE host: a session with nothing due is not polled until the application changes its agent, and then at "
          "the next turn",
          "[net][ice][ice-host][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    IceGathered host;
    host.address = wire->a_locals[0];
    host.base = wire->a_locals[0];
    IceAgent& agent = *wire->as[0].agent;
    REQUIRE(wire->a.ice.add(IceSession{&agent, nullptr}, ConstSpan<IceGathered>(&host, 1U)) == 0);
    // No remote candidate: nothing is due, and a second later still nothing is sent.
    CHECK(wire->a.ice.on_timers(wire->clock.now) == kNeverNs);
    const u64 sent = wire->a.ice.counters().sent;
    wire->clock.now += kSecond;
    CHECK(wire->a.ice.on_timers(wire->clock.now) == kNeverNs);
    CHECK(wire->a.ice.counters().sent == sent);
    // The peer's candidate trickles in through the agent alone: the next turn checks it, at once.
    IceGathered peer_host;
    peer_host.address = wire->b_locals[0];
    peer_host.base = wire->b_locals[0];
    IceCandidate candidate;
    REQUIRE(wire->bs[0].agent->add_local(peer_host, candidate));
    REQUIRE(agent.add_remote(candidate));
    static_cast<void>(wire->a.ice.on_timers(wire->clock.now));
    CHECK(wire->a.ice.counters().sent == sent + 1U);
}

TEST_CASE("ICE host: an agent the application changes from the host's own event is polled at the next turn",
          "[net][ice][ice-host][net-reach]")
{
    // A's session gathers from a server that never answers, has no remote candidate and the peer's are ended; its
    // application ends the local candidates from on_gathered, as ice_host.hpp suggests. Only A's loop runs.
    auto wire = std::make_unique<Wire>();
    Session& session = wire->as[0];
    session.agent->end_of_remote_candidates();
    wire->a.events.ends_on_gathered = session.agent.get();
    IceGathered host;
    host.address = wire->a_locals[0];
    host.base = wire->a_locals[0];
    REQUIRE(wire->a.ice.add(IceSession{session.agent.get(), session.gatherer.get()},
                            ConstSpan<IceGathered>(&host, 1U)) == 0);
    const u64 end = wire->clock.now + 60U * kSecond;
    u64 polled_at = 0U;
    u64 next = kNeverNs;
    while (wire->a.events.gathered[0] == 0U && wire->clock.now < end)
    {
        polled_at = wire->clock.now;
        next = wire->a.loop.poll();
        wire->clock.now += kMs;
    }
    REQUIRE(wire->a.events.gathered[0] == 1U);
    CHECK(session.agent->state() == IceState::Running);
    // That turn asked for the next at once, and the next fails the agent (nothing paired, both sides ended), though
    // no deadline of the agent's asked for a poll.
    CHECK(next <= polled_at);
    static_cast<void>(wire->a.loop.poll());
    CHECK(session.agent->state() == IceState::Failed);
    CHECK(wire->a.events.failed[0] == 1U);
}

TEST_CASE("ICE host: sessions are refused when they cannot be served, and leave the floor when removed",
          "[net][ice][ice-host][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    IceGathered host;
    host.address = wire->a_locals[0];
    host.base = wire->a_locals[0];
    const ConstSpan<IceGathered> hosts(&host, 1U);
    Session& first = wire->as[0];
    CHECK(wire->a.ice.add(IceSession{nullptr, nullptr}, hosts) == -1);
    // A gatherer that spends its own pacer, not its agent's.
    Session& loner = wire->as[1];
    IceGatherConfig own;
    own.servers = ConstSpan<Endpoint>(&loner.server, 1U);
    IceGatherer apart(own);
    CHECK(wire->a.ice.add(IceSession{loner.agent.get(), &apart}, hosts) == -1);
    // A base on no socket of the set, a base that is not its address, a server-reflexive candidate.
    IceGathered elsewhere = host;
    elsewhere.address = at(10, 9, 9, 9, 1U);
    elsewhere.base = elsewhere.address;
    CHECK(wire->a.ice.add(IceSession{first.agent.get(), nullptr}, ConstSpan<IceGathered>(&elsewhere, 1U)) == -1);
    IceGathered reflexive = host;
    reflexive.type = IceCandidateType::ServerReflexive;
    CHECK(wire->a.ice.add(IceSession{first.agent.get(), nullptr}, ConstSpan<IceGathered>(&reflexive, 1U)) == -1);
    CHECK(wire->a.events.candidates[0] == 0U);

    REQUIRE(wire->a.ice.add(IceSession{first.agent.get(), first.gatherer.get()}, hosts) == 0);
    CHECK(first.pacer.floor == &wire->a.ice.floor());
    CHECK(wire->a.ice.floor().interval_ns() == 5U * kMs);
    // One agent, one session: its fragment is taken.
    CHECK(wire->a.ice.add(IceSession{first.agent.get(), nullptr}, hosts) == -1);
    CHECK(wire->a.ice.socket_of(wire->a_locals[1]) == 1);
    CHECK(wire->a.ice.socket_of(wire->b_locals[0]) == -1);
    wire->a.ice.remove(0U);
    CHECK(first.pacer.floor == nullptr);
    wire->a.ice.remove(0U); // twice, and out of range: nothing
    wire->a.ice.remove(kIceMaxSessions);
    REQUIRE(wire->a.ice.add(IceSession{first.agent.get(), nullptr}, hosts) == 0); // the entry is free again

    // Every entry taken: the next is refused.
    std::unique_ptr<IceAgent> agents[kIceMaxSessions];
    u8 seeds[kIceMaxSessions][crd::crypto::kPrfKeyBytes] = {};
    usize added = 1U;
    for (usize index = 0U; index < kIceMaxSessions; ++index)
    {
        seeds[index][0] = static_cast<u8>(index);
        seeds[index][1] = 0xEEU;
        IceConfig config;
        config.entropy_seed = ConstSpan<u8>(seeds[index]);
        agents[index] = std::make_unique<IceAgent>(config);
        added += (wire->a.ice.add(IceSession{agents[index].get(), nullptr}, hosts) >= 0) ? 1U : 0U;
    }
    CHECK(added == kIceMaxSessions);
    for (usize index = 0U; index < kIceMaxSessions; ++index)
    {
        wire->a.ice.remove(static_cast<u32>(index));
    }

    // A floor under section 14.2's 5 ms, or an empty socket set, is no host.
    IceHostConfig fast;
    fast.floor_ns = 5U * kMs - 1U;
    CountingAllocator allocator;
    Events events;
    CHECK_FALSE(IceHost(allocator, wire->a.sockets[0], events, fast).ready());
    fast.floor_ns = 5U * kMs;
    CHECK(IceHost(allocator, wire->a.sockets[0], events, fast).ready());
    // A shared floor under 5 ms is refused as the host's own would be, whatever floor_ns says.
    IceFloor shared_fast(5U * kMs - 1U);
    fast.floor = &shared_fast;
    CHECK_FALSE(IceHost(allocator, wire->a.sockets[0], events, fast).ready());
    IceFloor shared(5U * kMs);
    fast.floor = &shared;
    fast.floor_ns = 1U;
    CHECK(IceHost(allocator, wire->a.sockets[0], events, fast).ready());
    IceHostConfig empty;
    empty.queued = 0U;
    CHECK_FALSE(IceHost(allocator, wire->a.sockets[0], events, empty).ready());
}

TEST_CASE("ICE host: one socket is bound per host candidate, best first, up to the set's sockets",
          "[net][ice][ice-host][net-reach]")
{
    IceGathered candidates[7];
    for (IceGathered& candidate : candidates)
    {
        candidate.address = Endpoint{IpAddress::v4(127, 0, 0, 1), 0U};
        candidate.base = candidate.address;
    }
    candidates[1].type = IceCandidateType::ServerReflexive; // never bound
    candidates[2].address = at(192, 0, 2, 77, 0U);          // TEST-NET-1: no interface of this host holds it
    candidates[2].base = candidates[2].address;
    for (usize index = 0U; index < 7U; ++index)
    {
        candidates[index].local_preference = static_cast<crd::u16>(65535U - index);
    }
    UdpSocket sockets[kMaxSetSockets + 1U];
    const usize bound =
        ice_open_sockets(Span<IceGathered>(candidates), UdpOptions{}, Span<UdpSocket>(sockets, kMaxSetSockets + 1U));
    REQUIRE(bound == kMaxSetSockets);
    const crd::u16 preferences[kMaxSetSockets] = {65535U, 65532U, 65531U, 65530U}; // in order, the refused left out
    for (usize index = 0U; index < bound; ++index)
    {
        CHECK(sockets[index].is_open());
        CHECK(candidates[index].address == sockets[index].local_endpoint());
        CHECK(candidates[index].base == candidates[index].address);
        CHECK(candidates[index].address.port != 0U);
        CHECK(candidates[index].local_preference == preferences[index]);
    }
    CHECK_FALSE(sockets[kMaxSetSockets].is_open());
    // No candidate, no socket.
    CHECK(ice_open_sockets(Span<IceGathered>(candidates, 0U), UdpOptions{}, Span<UdpSocket>(sockets, 1U)) == 0U);
}

// Session 0 restarted on both hosts into session 1's agents (RFC 8445 section 9: new credentials, roles kept), A's
// next generation over its second socket alone; B ends its candidates as add() does. Both indices are 1.
void restart_both(Wire& wire)
{
    const IceGathered a_host = wire.a_host(1U);
    CHECK(wire.a.ice.restart(0U, IceSession{wire.as[1].agent.get(), wire.as[1].gatherer.get()},
                             ConstSpan<IceGathered>(&a_host, 1U)) == 1);
    const IceGathered b_host = wire.b_host();
    CHECK(wire.b.ice.restart(0U, IceSession{wire.bs[1].agent.get(), nullptr}, ConstSpan<IceGathered>(&b_host, 1U)) ==
          1);
    REQUIRE(wire.b.events.signals.try_push_back(Events::Signal{1U, IceCandidate{}, true}));
}

bool both_completed(const Wire& wire, usize session)
{
    return wire.as[session].agent->state() == IceState::Completed &&
           wire.bs[session].agent->state() == IceState::Completed;
}

TEST_CASE("ICE host: a restart runs the next generation beside a completed session, which keeps its pair and consent "
          "until the application removes it",
          "[net][ice][ice-host][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    wire->add(0U);
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 0U); }));
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(base, remote));
    REQUIRE(base == wire->a_locals[0]);
    const Endpoint b = wire->b_locals[0];
    REQUIRE(remote == b);

    // Refusals change nothing: the other role (section 9 keeps roles), the session's own credentials (an agent from
    // its seed draws them again), no agent, a session not live.
    Session copy;
    wire->make(copy, IceRole::Controlling, 0U, false);
    REQUIRE(std::memcmp(copy.agent->local_password().data(), wire->as[0].agent->local_password().data(), 24U) == 0);
    const IceGathered host = wire->a_host(1U);
    const ConstSpan<IceGathered> on_1(&host, 1U);
    CHECK(wire->a.ice.restart(0U, IceSession{wire->bs[2].agent.get(), nullptr}, on_1) == -1);
    CHECK(wire->a.ice.restart(0U, IceSession{copy.agent.get(), nullptr}, on_1) == -1);
    CHECK(wire->a.ice.restart(0U, IceSession{}, on_1) == -1);
    CHECK(wire->a.ice.restart(2U, IceSession{wire->as[2].agent.get(), nullptr}, on_1) == -1);
    CHECK(wire->a.ice.restart(kIceMaxSessions + 1U, IceSession{wire->as[2].agent.get(), nullptr}, on_1) == -1);
    CHECK(wire->a.events.candidates[1] == 0U);
    CHECK(wire->a.events.candidates[2] == 0U);

    // Until the next generation completes, the data stays on the previous pair (section 12.1), granted at each step.
    restart_both(*wire);
    bool kept = true;
    REQUIRE(wire->run(20U * kSecond,
                      [&]
                      {
                          kept = kept && granted_by_any_hint(wire->a.ice, 0U, b, wire->clock.now) &&
                                 granted_by_any_hint(wire->b.ice, 0U, wire->nat_of(0U), wire->clock.now);
                          return both_completed(*wire, 1U);
                      }));
    CHECK(kept);
    Endpoint next_base;
    REQUIRE(wire->as[1].agent->selected(next_base, remote));
    CHECK(next_base == wire->a_locals[1]);
    CHECK(remote == b);
    REQUIRE(wire->bs[1].agent->selected(next_base, remote));
    CHECK(remote == wire->nat_of(1U));
    CHECK(granted_by_any_hint(wire->a.ice, 1U, b, wire->clock.now));
    CHECK(granted_by_any_hint(wire->b.ice, 0U, wire->nat_of(1U), wire->clock.now));

    // The host retires nothing itself: both generations keep consent for twenty seconds, routed by fragment.
    REQUIRE_FALSE(wire->run(20U * kSecond, [] { return false; }));
    CHECK(both_completed(*wire, 0U));
    CHECK(both_completed(*wire, 1U));
    CHECK(granted_by_any_hint(wire->a.ice, 0U, b, wire->clock.now));
    CHECK(granted_by_any_hint(wire->b.ice, 0U, wire->nat_of(0U), wire->clock.now));
    CHECK(wire->a.events.failed[0] + wire->a.events.failed[1] + wire->b.events.failed[0] + wire->b.events.failed[1] ==
          0U);
    CHECK(wire->a.ice.counters().unmatched == 0U);

    // A, its data moved, removes the previous generation: its path is refused at once, the next one's stays. B's
    // previous generation is answered no more and lapses within the expiry; the next keeps on.
    wire->a.ice.remove(0U);
    CHECK_FALSE(granted_by_any_hint(wire->a.ice, 0U, b, wire->clock.now));
    CHECK(granted_by_any_hint(wire->a.ice, 1U, b, wire->clock.now));
    REQUIRE(wire->run(31U * kSecond, [&] { return wire->bs[0].agent->state() == IceState::Failed; }));
    CHECK(wire->bs[0].agent->failure() == IceFailure::ConsentExpired);
    CHECK(wire->b.events.failed[0] == 1U);
    CHECK(wire->a.ice.counters().unmatched != 0U); // B's consent requests of the previous generation
    CHECK(both_completed(*wire, 1U));
    CHECK_FALSE(granted_by_any_hint(wire->b.ice, 0U, wire->nat_of(0U), wire->clock.now));
    CHECK(granted_by_any_hint(wire->b.ice, 0U, wire->nat_of(1U), wire->clock.now));
}

TEST_CASE("ICE host: a restart replaces a running or failed session, also from the host's own event, and a next "
          "generation that fails leaves the completed one carrying the data",
          "[net][ice][ice-host][net-reach]")
{
    SECTION("running: nothing is carried on, so it ends at once; a refused restart ends nothing")
    {
        auto wire = std::make_unique<Wire>();
        wire->add(0U);
        Session copy;
        wire->make(copy, IceRole::Controlling, 0U, false);
        const IceGathered host = wire->a_host(1U);
        CHECK(wire->a.ice.restart(0U, IceSession{copy.agent.get(), nullptr}, ConstSpan<IceGathered>(&host, 1U)) == -1);
        restart_both(*wire);
        CHECK(wire->a.ice.restart(0U, IceSession{wire->as[2].agent.get(), nullptr},
                                  ConstSpan<IceGathered>(&host, 1U)) == -1);
        REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 1U); }));
        CHECK(wire->as[0].agent->state() == IceState::Running); // never polled again
        CHECK(wire->a.events.completed[0] + wire->b.events.completed[0] == 0U);
    }
    SECTION("failed, restarted from its own on_state: the next generation is served at the next turn")
    {
        auto wire = std::make_unique<Wire>();
        wire->add(0U);
        REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 0U); }));
        Events::Restarter restarter;
        restarter.host = &wire->a.ice;
        restarter.next = IceSession{wire->as[1].agent.get(), wire->as[1].gatherer.get()};
        restarter.candidate = wire->a_host(1U);
        wire->a.events.restarter = &restarter;
        wire->cut = true;
        REQUIRE(wire->run(31U * kSecond, [&] { return restarter.index >= 0; }));
        CHECK(restarter.index == 1);
        CHECK(wire->as[0].agent->failure() == IceFailure::ConsentExpired);
        // Its first request leaves within a turn of its floor, though the wire drops it.
        const u64 sent = wire->a.ice.counters().sent;
        REQUIRE_FALSE(wire->run(6U * kMs, [] { return false; }));
        CHECK(wire->a.ice.counters().sent > sent);
        CHECK(wire->a.ice.restart(0U, IceSession{wire->as[2].agent.get(), nullptr},
                                  ConstSpan<IceGathered>(&restarter.candidate, 1U)) == -1);
        REQUIRE(wire->run(31U * kSecond, [&] { return wire->bs[0].agent->state() == IceState::Failed; }));
        const IceGathered b_host = wire->b_host();
        CHECK(wire->b.ice.restart(0U, IceSession{wire->bs[1].agent.get(), nullptr},
                                  ConstSpan<IceGathered>(&b_host, 1U)) == 1);
        REQUIRE(wire->b.events.signals.try_push_back(Events::Signal{1U, IceCandidate{}, true}));
        wire->cut = false;
        REQUIRE(wire->run(60U * kSecond, [&] { return both_completed(*wire, 1U); }));
        Endpoint base;
        Endpoint remote;
        REQUIRE(wire->as[1].agent->selected(base, remote));
        CHECK(base == wire->a_locals[1]);
    }
    SECTION("a next generation the peer never runs fails, and the completed one keeps its consent throughout")
    {
        auto wire = std::make_unique<Wire>();
        wire->add(0U);
        REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 0U); }));
        const IceGathered host = wire->a_host(1U);
        REQUIRE(wire->a.ice.restart(0U, IceSession{wire->as[1].agent.get(), nullptr},
                                    ConstSpan<IceGathered>(&host, 1U)) == 1);
        REQUIRE(wire->as[1].agent->add_remote(wire->bs[0].agent->local(0U)));
        wire->as[1].agent->end_of_local_candidates();
        wire->as[1].agent->end_of_remote_candidates();
        bool kept = true;
        u32 hint = 0U;
        REQUIRE(wire->run(60U * kSecond,
                          [&]
                          {
                              kept = kept && wire->a.ice.granted(0U, wire->b_locals[0], wire->clock.now, hint);
                              return wire->as[1].agent->state() == IceState::Failed;
                          }));
        CHECK(kept);
        CHECK(wire->as[1].agent->failure() == IceFailure::NoPath);
        CHECK(wire->a.events.failed[1] == 1U);
        CHECK(both_completed(*wire, 0U));
        CHECK(wire->b.ice.counters().unmatched != 0U); // the next generation's checks name no session of B's
        wire->a.ice.remove(1U);
        REQUIRE_FALSE(wire->run(10U * kSecond, [] { return false; }));
        CHECK(both_completed(*wire, 0U));
        CHECK(wire->a.ice.granted(0U, wire->b_locals[0], wire->clock.now, hint));
    }
}

} // namespace
