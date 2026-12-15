// crd-net -- ICE on the host's sockets (NET-REACH; contract: docs/design/network-foundation.md#ice-host). Two hosts,
// each an I/O loop over virtual sockets shared by QUIC and its IceHost, one behind a full-cone NAT, joined by a wire
// of one millisecond with per-session STUN servers: many sessions routed by fragment and transaction, the 5 ms floor
// across them shared in turn, gathering stopped at completion and consent carried on; a stalled socket; refusals;
// one socket bound per host candidate on the host's loopback; bases lost and restored as the host's addresses change
// (S84), and on Linux, in a private network namespace ([.netns]), by the kernel's own notices. With TURN (S91), a host
// behind a firewall reaching its peer through the host's relay and S85's server: shared allocations, channel data told
// from QUIC per socket, gained and lost bases, refusals.

#include "ingress_fixture.hpp"
#include "loop_fixture.hpp"
#include "stream_pipe_fixture.hpp"
#include "turn_fixture.hpp"

#include <crd/containers/fixed_array.hpp>
#include <crd/core/platform.hpp>
#include <crd/net/host_addresses.hpp>
#include <crd/net/host_watch.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/ice_host.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>
#include <crd/net/turn.hpp>

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstring>
#include <memory>
#include <thread>

#if CRD_OS_LINUX && !CRD_OS_ANDROID
#include "shell_fixture.hpp"

#include <fcntl.h>
#include <sched.h>
#include <unistd.h>
#endif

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

// What reaches QUIC on a shared socket (no QUIC is sent in these runs but what a case injects), and from where.
class QuicCount final : public IngressHandler
{
public:
    void on_route(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override { see(datagram); }
    void on_admit(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override { see(datagram); }
    void on_early(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override { see(datagram); }
    [[nodiscard]] bool on_unrouted(const IngressDecision&, const ReceivedDatagram& datagram, u64) noexcept override
    {
        see(datagram);
        return true;
    }
    [[nodiscard]] u64 on_timers(u64 now_ns) noexcept override
    {
        if (at_timers != nullptr)
        {
            at_timers(context, now_ns);
        }
        return kNeverNs;
    }
    void on_too_big(const ReceivedDatagram& report, u64) noexcept override
    {
        ++too_big;
        last_limit = report.too_big;
        last_quote = report.size;
        last_socket = report.socket;
        last_peer = report.peer;
    }

    void see(const ReceivedDatagram& datagram) noexcept
    {
        ++seen;
        last_socket = datagram.socket;
        last_peer = datagram.peer;
        last_size = datagram.size;
    }

    usize seen = 0U;
    u32 last_socket = ~0U;
    Endpoint last_peer;
    usize last_size = 0U;
    usize too_big = 0U; // Packet Too Big reports, and the last one's limit and quote
    u32 last_limit = 0U;
    usize last_quote = 0U;
    // A case's work at each of the loop's turns, where a QUIC host sends: after the datagrams, before the shared
    // handler's timers.
    void (*at_timers)(void* context, crd::u64 now_ns) = nullptr;
    void* context = nullptr;
};

class Events final : public IceHostEvents
{
public:
    struct Signal
    {
        u32 session = 0U;
        IceCandidate candidate;
        bool end = false; // end-of-candidates
        bool has_related = false;
        Endpoint related; // raddr and rport
    };

    // A session's end-of-candidates.
    static Signal end_of(u32 session)
    {
        Signal out;
        out.session = session;
        out.end = true;
        return out;
    }

    void on_candidate(u32 session, const IceCandidate& candidate, const Endpoint* related) noexcept override
    {
        REQUIRE(signals.try_push_back(
            Signal{session, candidate, false, related != nullptr, (related != nullptr) ? *related : Endpoint{}}));
        // Section 5.1 of RFC 8839: a reflexive or relayed candidate names its related address, a host one none.
        CHECK((related != nullptr) == (candidate.type != IceCandidateType::Host));
        ++candidates[session];
    }

    void on_gathered(u32 session) noexcept override
    {
        if (ends_on_gathered != nullptr)
        {
            ends_on_gathered->end_of_local_candidates(); // the application's own end, inside the host's turn
        }
        ++gathered[session];
        REQUIRE(signals.try_push_back(end_of(session)));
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

// Opens a host's virtual sockets in place, as UdpSlotOpener its real ones: socket i at port 5100 + i, with `offers`;
// `fail` refuses every open.
class VirtualSlots final : public IceSlotOpener
{
public:
    bool open(u32 socket, const IpAddress& address) noexcept override
    {
        ++opens;
        if (fail || sockets[socket].open)
        {
            return false;
        }
        sockets[socket].local = Endpoint{address, static_cast<crd::u16>(5100U + socket)};
        sockets[socket].offers = offers;
        sockets[socket].open = true;
        return true;
    }

    void close(u32 socket) noexcept override
    {
        ++closes;
        sockets[socket].open = false;
    }

    VirtualSocket* sockets = nullptr;
    SocketFeatures offers;
    bool fail = false;
    usize opens = 0U;
    usize closes = 0U;
};

struct Host
{
    // `slots` closed sockets after the `socket_count` open ones, which `opener` (when given) opens for the addresses
    // the host gains.
    Host(TestClock& clock, usize socket_count, const Endpoint* locals, u32 queued, IceFloor* floor,
         VirtualSlots* opener = nullptr, usize slots = 0U)
        : routes(allocator, 4U), buckets(allocator, HandshakeRules{}),
          ingress(IngressConfig{}, routes, buckets, nullptr, nullptr), count(socket_count + slots),
          ice(allocator, set(locals, socket_count), events, host_config(queued, floor, opener, sockets)),
          loop(allocator, set(locals, socket_count), clock, ingress, quic, loop_config(socket_count + slots), &ice)
    {
        REQUIRE(ice.ready());
        REQUIRE(loop.ready());
    }

    static IceHostConfig host_config(u32 queued, IceFloor* floor, VirtualSlots* opener, VirtualSocket* sockets)
    {
        IceHostConfig config;
        config.queued = queued;
        config.floor = floor;
        if (opener != nullptr)
        {
            opener->sockets = sockets;
            config.slots = opener;
        }
        return config;
    }

    static IoLoopConfig loop_config(usize sockets)
    {
        IoLoopConfig config;
        config.multiplexed = (1U << sockets) - 1U;
        return config;
    }

    SocketSet set(const Endpoint* locals, usize open)
    {
        DatagramSocket* list[3] = {&sockets[0], &sockets[1], &sockets[2]};
        // Every socket, not `count`: GCC's LTO reads a bound it cannot see as a write past the array.
        for (usize index = 0U; index < 3U; ++index)
        {
            sockets[index].local = (index < open) ? locals[index] : Endpoint{};
            sockets[index].open = index < open;
        }
        return SocketSet(ConstSpan<DatagramSocket*>(list, count));
    }

    CountingAllocator allocator;
    ConnectionIdTable routes;
    HandshakeBuckets buckets;
    Ingress ingress;
    QuicCount quic;
    VirtualSocket sockets[3];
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
    // `opens`: A's host opens free slots through `a_slots` for the addresses it gains; `slots` of them (0 or 1) are
    // free beside its two sockets at the start.
    explicit Wire(u32 queued = 64U, IceFloor* floor = nullptr, bool opens = false, usize slots = 0U)
        : a(clock, 2U, a_locals, queued, floor, opens ? &a_slots : nullptr, slots),
          b(clock, 1U, b_locals, queued, floor)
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

    void make(Session& session, IceRole role, usize index, bool gathers, bool lite = false, bool peer_lite = false)
    {
        session.seed[0] = static_cast<u8>(index);
        session.seed[1] = 0x51U;
        session.gather_seed[0] = static_cast<u8>(index);
        session.gather_seed[1] = 0x52U;
        session.server = server_of(index % kSessions);
        IceConfig config;
        config.role = role;
        config.lite = lite;
        config.peer_lite = peer_lite;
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
        REQUIRE(b.events.signals.try_push_back(Events::end_of(static_cast<u32>(index))));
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
            for (VirtualSocket& socket : a.sockets)
            {
                socket.sent_count = 0U;
            }
            b.sockets[0].sent_count = 0U;
        }
        for (usize index = 0U; index < a.count; ++index)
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
        sent_from_a[socket] += from.sent_count;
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
            for (usize socket = 0U; socket < a.count; ++socket)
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
    VirtualSlots a_slots;
    Host a;
    Host b;
    FixedArray<StunId, 4096> a_seen;
    FixedArray<u64, 4096> a_times;
    FixedArray<isize, 4096> a_owners;
    FixedArray<StunId, 4096> b_seen;
    FixedArray<u64, 4096> b_times;
    FixedArray<isize, 4096> b_owners;
    usize gather_after[kSessions] = {}; // gathering requests sent after the session ended
    usize sent_from_a[3] = {};          // datagrams each of A's sockets sent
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

TEST_CASE("ICE host: a closed socket of the set is a free slot, no base: never named, routed, sent from or granted, "
          "and never lost",
          "[net][ice][ice-host][net-reach][free-slot]")
{
    auto wire = std::make_unique<Wire>();
    VirtualSocket slot;
    slot.local = at(10, 0, 2, 1, 5002U);
    slot.open = false;
    DatagramSocket* const with_slot[] = {&wire->a.sockets[0], &slot};
    CountingAllocator allocator;
    Events events;
    IceHost host(allocator, SocketSet(ConstSpan<DatagramSocket*>(with_slot)), events, IceHostConfig{});
    REQUIRE(host.ready());
    CHECK(host.slot_free(1U));
    CHECK_FALSE(host.slot_free(0U));
    CHECK(host.socket_of(slot.local) == -1);
    CHECK(host.socket_of(Endpoint{}) == -1); // a free slot holds no base, not even the unspecified one
    CHECK(host.socket_of(wire->a_locals[0]) == 0);
    Session& session = wire->as[0];
    for (const Endpoint& base : {slot.local, Endpoint{}})
    {
        IceGathered on_slot;
        on_slot.address = base;
        on_slot.base = base;
        CHECK(host.add(IceSession{session.agent.get(), nullptr}, ConstSpan<IceGathered>(&on_slot, 1U)) == -1);
    }
    CHECK(events.candidates[0] == 0U);
    u32 hint = 0U;
    CHECK_FALSE(host.carries(1U, wire->b_locals[0]));
    CHECK_FALSE(host.granted(1U, wire->b_locals[0], wire->clock.now, hint));
    // A datagram can name it (a slot that opened under the loop): it is no base's, so nothing takes it.
    ReceivedDatagram stray;
    u8 bytes[20] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
    stray.storage = Span<u8>(bytes);
    stray.size = sizeof(bytes);
    stray.socket = 1U;
    stray.peer = wire->b_locals[0];
    RelayedDatagram relayed;
    host.on_stun(stray, wire->clock.now, relayed);
    CHECK(relayed.bytes.empty());
    CHECK(host.counters().unmatched == 1U);
    // A complete read of no address loses the open socket's base alone.
    host.on_addresses(ConstSpan<HostAddress>(), true, wire->clock.now);
    CHECK(host.counters().bases_lost == 1U);
    CHECK(host.base_lost(0U));
    CHECK_FALSE(host.base_lost(1U));
}

TEST_CASE("ICE host: the UDP slot opener binds a closed socket of the set in place to an address, refuses an open one "
          "or a slot out of range, and closes it in place",
          "[net][ice][ice-host][net-reach][free-slot]")
{
    UdpSocket sockets[2];
    UdpSlotOpener opener(Span<UdpSocket>(sockets), UdpOptions{});
    const UdpSocket* const first = &sockets[0];
    REQUIRE(opener.open(0U, IpAddress::v4(127, 0, 0, 1)));
    CHECK(&sockets[0] == first); // in place: every holder still names it
    REQUIRE(sockets[0].is_open());
    CHECK(sockets[0].local_endpoint().address == IpAddress::v4(127, 0, 0, 1));
    CHECK(sockets[0].local_endpoint().port != 0U);
    CHECK_FALSE(opener.open(0U, IpAddress::v4(127, 0, 0, 1))); // open already
    CHECK_FALSE(opener.open(2U, IpAddress::v4(127, 0, 0, 1)));
    CHECK_FALSE(opener.open(1U, IpAddress::v4(192, 0, 2, 1))); // no interface holds it: it stays closed
    CHECK_FALSE(sockets[1].is_open());
    opener.close(0U);
    CHECK_FALSE(sockets[0].is_open());
    opener.close(2U); // out of range: nothing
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
    REQUIRE(wire.b.events.signals.try_push_back(Events::end_of(1U)));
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

// Sessions `index` of A and B made again and given each other's credentials: A full facing `b_lite`, B lite or not.
void remake(Wire& wire, usize index, IceRole a_role, IceRole b_role, bool b_lite)
{
    wire.make(wire.as[index], a_role, index, true, false, b_lite);
    wire.make(wire.bs[index], b_role, index + 100U, false, b_lite, false);
    REQUIRE(wire.as[index].agent->set_remote_credentials(wire.bs[index].agent->local_ufrag(),
                                                         wire.bs[index].agent->local_password()));
    REQUIRE(wire.bs[index].agent->set_remote_credentials(wire.as[index].agent->local_ufrag(),
                                                         wire.as[index].agent->local_password()));
}

TEST_CASE("ICE host: a public lite host completes with a full host behind a NAT, sending no request, keeps its grant "
          "on the full host's consent checks, and a restart between lite and full takes section 6.1.1's roles",
          "[net][ice][ice-host][ice-lite][net-reach]")
{
    auto wire = std::make_unique<Wire>();
    remake(*wire, 0U, IceRole::Controlled, IceRole::Controlling, true); // the roles given are overridden
    REQUIRE(wire->as[0].agent->role() == IceRole::Controlling);
    REQUIRE(wire->bs[0].agent->role() == IceRole::Controlled);
    wire->add(0U);
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 0U); }));
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->bs[0].agent->selected(base, remote));
    CHECK(base == wire->b_locals[0]);
    CHECK(wire->bs[0].agent->pacer().claims == 0U);
    CHECK(granted_by_any_hint(wire->b.ice, 0U, remote, wire->clock.now));
    // Forty seconds on, past the 30 s expiry: A's consent checks, answered, keep both sides' grants.
    REQUIRE_FALSE(wire->run(40U * kSecond, [] { return false; }));
    CHECK(both_completed(*wire, 0U));
    CHECK(wire->bs[0].agent->pacer().claims == 0U);
    CHECK(granted_by_any_hint(wire->b.ice, 0U, remote, wire->clock.now));
    CHECK(granted_by_any_hint(wire->a.ice, 0U, wire->b_locals[0], wire->clock.now));

    // B turns full and A's next generation faces a full peer: section 6.1.1 gives B, now the initiating side, the
    // controlling role, which a restart that changes neither side's kind refuses.
    remake(*wire, 1U, IceRole::Controlled, IceRole::Controlling, false);
    restart_both(*wire);
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 1U); }));
    CHECK(wire->as[1].agent->role() == IceRole::Controlled);
    CHECK(wire->bs[1].agent->role() == IceRole::Controlling);
    CHECK(wire->bs[1].agent->pacer().claims != 0U);
    Session refused;
    wire->make(refused, IceRole::Controlling, 4U, false);
    const IceGathered a_host = wire->a_host(1U);
    CHECK(wire->a.ice.restart(1U, IceSession{refused.agent.get(), nullptr}, ConstSpan<IceGathered>(&a_host, 1U)) ==
          -1);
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
        REQUIRE(wire->b.events.signals.try_push_back(Events::end_of(1U)));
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

// An address of the host's as a watch reads it.
HostAddress host_address(const Endpoint& base, u32 interface_index)
{
    HostAddress address;
    address.address = base.address;
    address.interface_index = interface_index;
    address.prefix_length = 24U;
    return address;
}

TEST_CASE("ICE host: a base whose address leaves the host is lost in every session, the session on it fails and is "
          "told while the others carry on, and the base serves the next generation once its address returns",
          "[net][ice][ice-host][net-reach][host-watch]")
{
    auto wire = std::make_unique<Wire>();
    // Session 0 over both of A's bases (it selects base 0, the better), session 1 over base 1 alone.
    wire->add(0U);
    const IceGathered on_1 = wire->a_host(1U);
    REQUIRE(wire->a.ice.add(IceSession{wire->as[1].agent.get(), wire->as[1].gatherer.get()},
                            ConstSpan<IceGathered>(&on_1, 1U)) == 1);
    const IceGathered b_host = wire->b_host();
    REQUIRE(wire->b.ice.add(IceSession{wire->bs[1].agent.get(), nullptr}, ConstSpan<IceGathered>(&b_host, 1U)) == 1);
    REQUIRE(wire->b.events.signals.try_push_back(Events::end_of(1U)));
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 0U) && both_completed(*wire, 1U); }));
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(base, remote));
    REQUIRE(base == wire->a_locals[0]);
    const Endpoint b = wire->b_locals[0];
    IceHost& ice = wire->a.ice;

    // Socket 0 stalls, consent's requests and answers queuing for it: none of them may leave once its base is lost.
    wire->a.sockets[0].busy_after = 0U;
    REQUIRE_FALSE(wire->run(7U * kSecond, [] { return false; }));
    const usize from_0 = wire->sent_from_a[0];

    // What keeps a base: a deprecated address (communication under way goes on), and a read cut short that left it
    // out.
    HostAddress addresses[2] = {host_address(wire->a_locals[0], 1U), host_address(wire->a_locals[1], 2U)};
    addresses[0].deprecated = true;
    ice.on_addresses(ConstSpan<HostAddress>(addresses, 2U), true, wire->clock.now);
    ice.on_addresses(ConstSpan<HostAddress>(&addresses[1], 1U), false, wire->clock.now);
    CHECK_FALSE(ice.base_lost(0U));
    CHECK(ice.counters().bases_lost == 0U);
    CHECK(both_completed(*wire, 0U));

    // Its address gone: session 0 fails at that instant and is told; session 1, on the other base, carries on.
    ice.on_addresses(ConstSpan<HostAddress>(&addresses[1], 1U), true, wire->clock.now);
    CHECK(ice.base_lost(0U));
    CHECK_FALSE(ice.base_lost(1U));
    CHECK(ice.counters().bases_lost == 1U);
    CHECK(ice.socket_of(wire->a_locals[0]) == -1);
    CHECK(ice.socket_of(wire->a_locals[1]) == 1);
    CHECK(wire->as[0].agent->state() == IceState::Failed);
    CHECK(wire->as[0].agent->failure() == IceFailure::BaseLost);
    CHECK(wire->a.events.failed[0] == 1U);
    CHECK_FALSE(granted_by_any_hint(ice, 0U, b, wire->clock.now));
    CHECK(granted_by_any_hint(ice, 1U, b, wire->clock.now));
    ice.on_addresses(ConstSpan<HostAddress>(&addresses[1], 1U), true, wire->clock.now); // nothing new
    CHECK(ice.counters().bases_lost == 1U);
    CHECK(wire->a.events.failed[0] == 1U);
    // No session is added over it.
    const IceGathered on_0 = wire->a_host(0U);
    CHECK(ice.add(IceSession{wire->as[3].agent.get(), nullptr}, ConstSpan<IceGathered>(&on_0, 1U)) == -1);

    // Twenty seconds, its socket no longer stalled: nothing leaves it, what was queued included, and B's consent
    // requests there are dropped unanswered, while session 1's consent goes on over the other socket.
    wire->a.sockets[0].busy_after = ~usize{0};
    const usize from_1 = wire->sent_from_a[1];
    const u64 unmatched = ice.counters().unmatched;
    REQUIRE_FALSE(wire->run(20U * kSecond, [] { return false; }));
    CHECK(wire->sent_from_a[0] == from_0);
    CHECK(wire->sent_from_a[1] > from_1);
    CHECK(ice.counters().unmatched > unmatched);
    CHECK(both_completed(*wire, 1U));

    // An unusable address (duplicate address detection failed) is lost as well.
    addresses[1].unusable = true;
    ice.on_addresses(ConstSpan<HostAddress>(&addresses[1], 1U), true, wire->clock.now);
    CHECK(ice.base_lost(1U));
    CHECK(wire->as[1].agent->failure() == IceFailure::BaseLost);
    CHECK(wire->a.events.failed[1] == 1U);

    // Both addresses return: the bases are restored, and session 0's next generation (both sides restarted) selects
    // the better base again over its socket, which stayed bound to it.
    addresses[0].deprecated = false;
    addresses[1].unusable = false;
    ice.on_addresses(ConstSpan<HostAddress>(addresses, 2U), true, wire->clock.now);
    CHECK_FALSE(ice.base_lost(0U));
    CHECK_FALSE(ice.base_lost(1U));
    CHECK(ice.counters().bases_restored == 2U);
    CHECK(ice.socket_of(wire->a_locals[0]) == 0);
    const IceGathered hosts[2] = {on_0, on_1};
    REQUIRE(ice.restart(0U, IceSession{wire->as[2].agent.get(), wire->as[2].gatherer.get()},
                        ConstSpan<IceGathered>(hosts, 2U)) == 2);
    REQUIRE(wire->b.ice.restart(0U, IceSession{wire->bs[2].agent.get(), nullptr},
                                ConstSpan<IceGathered>(&b_host, 1U)) == 2);
    REQUIRE(wire->b.events.signals.try_push_back(Events::end_of(2U)));
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 2U); }));
    REQUIRE(wire->as[2].agent->selected(base, remote));
    CHECK(base == wire->a_locals[0]);
    CHECK(granted_by_any_hint(ice, 0U, b, wire->clock.now));

    // A socket bound to the unspecified address follows every address of the host: no read loses it.
    TestClock clock;
    const Endpoint any = at(0, 0, 0, 0, 5000U);
    auto wildcard = std::make_unique<Host>(clock, 1U, &any, 8U, nullptr);
    wildcard->ice.on_addresses(ConstSpan<HostAddress>(), true, 0U);
    CHECK_FALSE(wildcard->ice.base_lost(0U));
}

TEST_CASE("ICE host: a base lost while its session still gathers ends its gathering there at once, and the session "
          "completes over the other base",
          "[net][ice][ice-host][net-reach][host-watch]")
{
    auto wire = std::make_unique<Wire>();
    wire->add(0U);
    HostAddress kept = host_address(wire->a_locals[1], 2U);
    wire->a.ice.on_addresses(ConstSpan<HostAddress>(&kept, 1U), true, wire->clock.now);
    REQUIRE(wire->a.ice.base_lost(0U));
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 0U); }));
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(base, remote));
    CHECK(base == wire->a_locals[1]);
    CHECK(wire->sent_from_a[0] == 0U);
    CHECK(wire->a.ice.counters().send_dropped == 0U); // its gathering never tried the lost base
    CHECK(wire->a.events.gathered[0] == 1U);
}

// Addresses as a watch reads them.
struct Reading
{
    HostAddress& add(const IpAddress& address, u32 interface_index)
    {
        HostAddress& added = addresses[count++];
        added = host_address(Endpoint{address, 0U}, interface_index);
        return added;
    }

    [[nodiscard]] ConstSpan<HostAddress> read() const { return ConstSpan<HostAddress>(addresses, count); }

    HostAddress addresses[8];
    usize count = 0U;
};

// A's two addresses, to which a case adds more.
Reading reading_of(const Wire& wire)
{
    Reading reading;
    reading.add(wire.a_locals[0].address, 1U);
    reading.add(wire.a_locals[1].address, 2U);
    return reading;
}

TEST_CASE("ICE host: an address the host gains opens a free slot, a base once the loop takes it up, offered under a "
          "preference free in each session still gathering, gathered from, and its gathering's end told again",
          "[net][ice][ice-host][net-reach][host-watch][free-slot]")
{
    auto wire = std::make_unique<Wire>(64U, nullptr, true, 1U);
    IceHost& ice = wire->a.ice;
    REQUIRE(ice.slot_free(2U));
    wire->add(0U); // over both bases, at 65535 and 65279
    const IceGathered on_0 = wire->a_host(0U);
    REQUIRE(ice.add(IceSession{wire->as[1].agent.get(), wire->as[1].gatherer.get()},
                    ConstSpan<IceGathered>(&on_0, 1U)) == 1);
    wire->as[1].agent->end_of_local_candidates(); // its candidates ended: offered nothing, nor gathered from
    const usize ended_candidates = wire->a.events.candidates[1];
    // Session 0's gathering ended and was told; the application has not yet ended its candidates.
    REQUIRE(wire->run(5U * kSecond, [&] { return wire->a.events.gathered[0] == 1U; }));
    FixedArray<Events::Signal, 256> kept;
    for (const Events::Signal& signal : wire->a.events.signals)
    {
        if (!signal.end)
        {
            REQUIRE(kept.try_push_back(signal));
        }
    }
    wire->a.events.signals.clear();
    for (const Events::Signal& signal : kept)
    {
        REQUIRE(wire->a.events.signals.try_push_back(signal));
    }

    // A wired address joins the wireless two: it ranks first (65535), which session 0's first base holds.
    Reading reading = reading_of(*wire);
    reading.addresses[0].link = HostLink::Wireless;
    reading.addresses[1].link = HostLink::Wireless;
    reading.add(IpAddress::v4(10, 0, 2, 1), 3U).link = HostLink::Wired;
    const Endpoint gained = at(10, 0, 2, 1, 5102U);
    const usize before = wire->a.events.candidates[0];
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(wire->a_slots.opens == 1U);
    CHECK_FALSE(ice.slot_free(2U));
    CHECK(ice.socket_of(gained) == -1); // no base until the loop takes it up
    CHECK(wire->a.events.candidates[0] == before);
    u32 hint = 0U;
    CHECK_FALSE(ice.granted(2U, wire->b_locals[0], wire->clock.now, hint));
    wire->tick();
    CHECK(ice.counters().slots_opened == 1U);
    CHECK(ice.socket_of(gained) == 2);
    REQUIRE(wire->a.events.candidates[0] == before + 1U);
    const Events::Signal& offered = wire->a.events.signals[wire->a.events.signals.size() - 1U];
    CHECK(offered.session == 0U);
    CHECK(offered.candidate.address == gained);
    CHECK(offered.candidate.priority == ice_priority(IceCandidateType::Host, 65535U - (2U * 256U), 1U));
    CHECK(wire->a.events.candidates[1] == ended_candidates);
    CHECK(wire->as[0].gatherer->binding_count() == 3U);
    CHECK(wire->as[1].gatherer->binding_count() == 1U);
    IceGathered hosts[4];
    REQUIRE(ice.host_candidates(Span<IceGathered>(hosts)) == 3U);
    CHECK(hosts[0].address == gained);
    CHECK(hosts[0].local_preference == 65535U);
    CHECK(hosts[1].address == wire->a_locals[0]);
    CHECK(hosts[2].address == wire->a_locals[1]);
    CHECK(hosts[2].local_preference == 65535U - 512U);
    // A second read with nothing new opens nothing more.
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(wire->a_slots.opens == 1U);

    // Gathered from the new base, its server-reflexive candidate signalled, and gathering's end told again.
    REQUIRE(wire->run(20U * kSecond, [&] { return wire->a.events.gathered[0] == 2U && both_completed(*wire, 0U); }));
    CHECK(wire->a.events.candidates[0] == before + 2U);
    CHECK(wire->sent_from_a[2] != 0U);
}

TEST_CASE("ICE host: a gained address's slot weaker than the set's sockets, refused by the loop or failing to open "
          "is closed and tried again 1 s on, doubling, and offered to no session until a slot is taken up",
          "[net][ice][ice-host][net-reach][host-watch][free-slot]")
{
    auto wire = std::make_unique<Wire>(64U, nullptr, true, 1U);
    IceHost& ice = wire->a.ice;
    VirtualSlots& slots = wire->a_slots;
    const IceGathered on_0 = wire->a_host(0U);
    REQUIRE(ice.add(IceSession{wire->as[0].agent.get(), nullptr}, ConstSpan<IceGathered>(&on_0, 1U)) == 0);
    const usize offered = wire->a.events.candidates[0];
    Reading reading = reading_of(*wire);
    reading.add(IpAddress::v4(10, 0, 2, 1), 3U);
    const Endpoint gained = at(10, 0, 2, 1, 5102U);
    const u64 start = wire->clock.now;
    // Turns up to and including `start` + `ms` milliseconds.
    const auto through = [&](u64 ms)
    {
        while (wire->clock.now <= start + (ms * kMs))
        {
            wire->tick();
        }
    };

    slots.fail = true;
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(slots.opens == 1U);
    CHECK(ice.counters().slots_failed == 1U);
    through(999U);
    CHECK(slots.opens == 1U);
    through(1000U); // 1 s on
    CHECK(slots.opens == 2U);
    CHECK(ice.counters().slots_failed == 2U);

    // Opened without the ECN marking the set's sockets carry: closed again at once, the loop never reading it.
    slots.fail = false;
    wire->a.sockets[0].offers.ecn_marking = true;
    wire->a.sockets[1].offers.ecn_marking = true;
    through(2999U);
    CHECK(slots.opens == 2U);
    through(3000U); // 2 s on
    CHECK(slots.opens == 3U);
    CHECK(slots.closes == 1U);
    CHECK(ice.counters().slots_refused == 1U);
    CHECK(ice.slot_free(2U));
    CHECK(wire->a.sockets[2].receives == 0U);

    // Holding less than the loop's slots: the loop refuses it at its next turn, and the host closes it.
    slots.offers.ecn_marking = true;
    slots.offers.receive_bytes = 100U;
    through(7000U); // 4 s on
    CHECK(slots.opens == 4U);
    through(7001U);
    CHECK(wire->a.loop.counters().sockets_refused == 1U);
    CHECK(ice.counters().slots_refused == 2U);
    CHECK(slots.closes == 2U);
    CHECK(ice.slot_free(2U));
    CHECK(ice.socket_of(gained) == -1);
    CHECK(wire->a.events.candidates[0] == offered); // nothing offered from any refused slot

    // Taken up at last, 8 s after the loop's refusal: a base, offered to the session at the next free preference.
    slots.offers.receive_bytes = 0U;
    through(15000U);
    CHECK(slots.opens == 4U);
    through(15001U);
    CHECK(slots.opens == 5U);
    through(15002U);
    CHECK(ice.counters().slots_opened == 1U);
    CHECK(ice.socket_of(gained) == 2);
    REQUIRE(wire->a.events.candidates[0] == offered + 1U);
    CHECK(wire->a.events.signals[wire->a.events.signals.size() - 1U].candidate.priority ==
          ice_priority(IceCandidateType::Host, 65535U - 512U, 1U));
}

TEST_CASE("ICE host: with no free slot, a socket whose address is gone is closed for a gained one and opened once the "
          "loop has seen it close, and a restart over host_candidates() completes over it; a base closed in place is "
          "lost and free; tentative, deprecated and departed addresses take no slot",
          "[net][ice][ice-host][net-reach][host-watch][free-slot]")
{
    auto wire = std::make_unique<Wire>(64U, nullptr, true, 0U);
    IceHost& ice = wire->a.ice;
    VirtualSlots& slots = wire->a_slots;
    wire->add(0U);
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 0U); }));
    Reading reading = reading_of(*wire);
    reading.add(IpAddress::v4(10, 0, 2, 1), 3U);
    const Endpoint gained = at(10, 0, 2, 1, 5100U);

    // Base 0's address unusable but present: lost, not gone, so nothing is reclaimed and the gained address waits.
    reading.addresses[0].unusable = true;
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(ice.base_lost(0U));
    CHECK(slots.closes == 0U);
    CHECK(slots.opens == 0U);
    // Gone: its socket is closed for the gained address, and opened only once the loop has seen it close.
    reading.addresses[0] = reading.addresses[1];
    reading.addresses[1] = reading.addresses[2];
    reading.count = 2U;
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(slots.closes == 1U);
    CHECK(ice.counters().slots_reclaimed == 1U);
    CHECK(slots.opens == 0U);
    CHECK_FALSE(ice.slot_free(0U));
    ice.on_addresses(reading.read(), true, wire->clock.now); // one reclaim at a time
    CHECK(slots.closes == 1U);
    wire->tick();
    CHECK(slots.opens == 1U);
    CHECK(ice.socket_of(gained) == -1);
    wire->tick();
    CHECK(ice.counters().slots_opened == 1U);
    CHECK(ice.socket_of(gained) == 0);
    CHECK_FALSE(ice.base_lost(0U));

    // The failed session's next generation over what the host serves now completes, the gained base carrying it.
    IceGathered hosts[4];
    const usize served = ice.host_candidates(Span<IceGathered>(hosts));
    REQUIRE(served == 2U);
    CHECK(hosts[0].address == wire->a_locals[1]);
    CHECK(hosts[1].address == gained);
    REQUIRE(wire->as[0].agent->state() == IceState::Failed);
    // Session index 1 on both hosts (the wire signals by index): the failed one is replaced, B's completed one kept.
    REQUIRE(ice.restart(0U, IceSession{wire->as[1].agent.get(), wire->as[1].gatherer.get()},
                        ConstSpan<IceGathered>(hosts, served)) == 1);
    const IceGathered b_host = wire->b_host();
    REQUIRE(wire->b.ice.restart(0U, IceSession{wire->bs[1].agent.get(), nullptr},
                                ConstSpan<IceGathered>(&b_host, 1U)) == 1);
    REQUIRE(wire->b.events.signals.try_push_back(Events::end_of(1U)));
    const usize from_gained = wire->sent_from_a[0];
    REQUIRE(wire->run(20U * kSecond, [&] { return both_completed(*wire, 1U); }));
    CHECK(wire->sent_from_a[0] > from_gained);

    // The application closes the other base's socket in place: lost in every session, and a free slot.
    const u64 lost = ice.counters().bases_lost;
    wire->a.sockets[1].open = false;
    wire->tick();
    CHECK(ice.counters().bases_lost == lost + 1U);
    CHECK(ice.slot_free(1U));
    CHECK(ice.socket_of(wire->a_locals[1]) == -1);

    // An address that leaves before the loop takes its slot up: closed again, never a base, never offered. (The
    // closed base's address leaves too: while the host holds it, the next read would want it again.)
    const usize offers = wire->a.events.candidates[1];
    reading.addresses[0] = reading.addresses[1];
    reading.count = 1U;
    reading.add(IpAddress::v4(10, 0, 3, 1), 4U);
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(slots.opens == 2U);
    reading.count = 1U;
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(ice.slot_free(1U));
    wire->tick();
    CHECK(ice.counters().slots_opened == 1U);
    CHECK(wire->a.events.candidates[1] == offers);

    // Tentative (duplicate address detection under way) and deprecated addresses take no slot; once the tentative one
    // passes, the next read opens it.
    reading.add(IpAddress::v4(10, 0, 4, 1), 5U).unusable = true;
    reading.add(IpAddress::v4(10, 0, 5, 1), 6U).deprecated = true;
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(slots.opens == 2U);
    reading.addresses[1].unusable = false;
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(slots.opens == 3U);
    CHECK(wire->a.sockets[1].local.address == IpAddress::v4(10, 0, 4, 1));

    // Closed by another hand before the loop took it up: free again, and opened anew at the next read.
    wire->a.sockets[1].open = false;
    wire->tick();
    CHECK(ice.counters().slots_opened == 1U);
    ice.on_addresses(reading.read(), true, wire->clock.now);
    CHECK(slots.opens == 4U);
    wire->tick();
    CHECK(ice.counters().slots_opened == 2U);
    CHECK(ice.socket_of(at(10, 0, 4, 1, 5101U)) == 1);
}

TEST_CASE("ICE host: a degraded watch is read at the loop's turns, every reread_ns and at a wake, on every platform",
          "[net][ice][ice-host][net-reach][host-watch]")
{
    // No host has 192.0.2.77 (TEST-NET-1): the first read loses a base bound to it; one on the unspecified address
    // follows every address and stays.
    HostWatchConfig degraded;
    degraded.notices = false;
    degraded.reread_ns = 10U * kMs;
    HostAddressWatch watch(degraded);
    REQUIRE(watch.ready());
    REQUIRE_FALSE(watch.watching());
    VirtualSocket sockets[2];
    sockets[0].local = at(192, 0, 2, 77, 5000U);
    sockets[1].local = at(0, 0, 0, 0, 5001U);
    DatagramSocket* const list[2] = {&sockets[0], &sockets[1]};
    CountingAllocator allocator;
    Events events;
    IceHostConfig config;
    config.watch = &watch;
    IceHost ice(allocator, SocketSet(ConstSpan<DatagramSocket*>(list, 2U)), events, config);
    REQUIRE(ice.ready());
    u64 handles[kMaxWaitAlso] = {};
    REQUIRE(ice.wait_handles(Span<u64>(handles, kMaxWaitAlso)) == 1U);
    CHECK(handles[0] == kNoWaitHandle);
    u64 next = ice.on_timers(1U * kSecond);
    if (!watch.complete() || watch.counters().read_failures != 0U)
    {
        SKIP("the host's addresses cannot be read whole here");
    }
    CHECK(watch.counters().reads == 1U);
    CHECK(ice.base_lost(0U));
    CHECK_FALSE(ice.base_lost(1U));
    CHECK(next == 1U * kSecond + 10U * kMs);
    next = ice.on_timers(1U * kSecond + 5U * kMs);
    CHECK(watch.counters().reads == 1U);
    CHECK(next == 1U * kSecond + 10U * kMs);
    static_cast<void>(ice.on_timers(1U * kSecond + 10U * kMs));
    CHECK(watch.counters().reads == 2U);
    ice.on_wake(1U); // the embedder's hint: read at the next turn, before the re-read is due
    static_cast<void>(ice.on_timers(1U * kSecond + 11U * kMs));
    CHECK(watch.counters().reads == 3U);
    CHECK(ice.counters().bases_lost == 1U);
}

// ---- TURN on the host's sockets (S91) ----

// The TURN server of the relayed cases (S85), on the public side, and its relayed addresses.
Endpoint turn_at()
{
    return at(192, 0, 2, 20, 3478U);
}

Endpoint relay_at(u32 relay)
{
    return at(192, 0, 2, 21, static_cast<crd::u16>(49152U + relay));
}

Datagram datagram_of(ConstSpan<u8> bytes)
{
    Datagram out;
    REQUIRE(bytes.size() <= sizeof(out.bytes));
    if (!bytes.empty())
    {
        std::memcpy(out.bytes, bytes.data(), bytes.size());
    }
    out.size = bytes.size();
    return out;
}

// The server's relayed sockets: IPv4 alone, from relay_at(0) on.
class TestRelays final : public TurnRelays
{
public:
    bool open(AddressFamily family, TurnPorts, TurnRelay& out, TurnRelay&) noexcept override
    {
        if (family != AddressFamily::V4)
        {
            return false;
        }
        out.id = next++;
        out.endpoint = relay_at(out.id);
        return true;
    }

    void close(u32) noexcept override {}

    u32 next = 0U;
};

// Host A (one socket at 10.0.0.1:5000 and a free slot, its IceHost holding the relay as user "alice") and host B
// (one public socket), with a firewall between them dropping every datagram from one to the other: only S85's TURN
// server joins them, also A's STUN server (RFC 8656 section 7.2's servers answer Binding too). A's session i is
// controlling and gathers, with B's session i, which ends its candidates at once.
struct RelayWire
{
    class ServerLink final : public TurnServerOutput
    {
    public:
        void to_client(crd::u16 listener, const Endpoint& client, ConstSpan<u8> bytes, Ecn) noexcept override
        {
            if (listener >= kStreamListener)
            {
                wire->to_stream_end(listener - kStreamListener, bytes);
                return;
            }
            StunMessage message;
            const bool parsed = message.parse(bytes) == StunRefusal::None;
            if (wire->allocated_ns == 0U && parsed && message.method() == iana::kStunMethodAllocate &&
                message.klass() == StunClass::Success)
            {
                wire->allocated_ns = wire->clock.now;
            }
            StunAttribute code;
            StunErrorCode error;
            wire->mismatches += (parsed && message.klass() == StunClass::Error &&
                                 message.find(iana::kStunAttributeErrorCode, code) &&
                                 stun_read_error_code(code, error) && error.code == 437U)
                                    ? 1U
                                    : 0U;
            if (wire->drop_refresh_answers && parsed && message.method() == iana::kStunMethodRefresh)
            {
                ++wire->refresh_answers_dropped;
                return;
            }
            for (VirtualSocket& socket : wire->a_sockets)
            {
                if (socket.open && socket.local == client)
                {
                    const ConstSpan<u8> answer =
                        wire->forge_in_place ? wire->forge.rewrite(bytes, wire->forge_faults) : bytes;
                    socket.deliver(datagram_of(answer), turn_at());
                    return;
                }
            }
            CHECK(false); // a client none of A's sockets is
        }

        // To B's socket; to another port of B's addresses (no socket there: a case's stray), counted alone.
        void to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn, bool dont_fragment) noexcept override
        {
            CHECK((peer.address == wire->b_locals[0].address || peer.address == wire->b_locals[1].address));
            ++wire->to_peer[(peer.address == wire->b_locals[1].address) ? 1U : 0U];
            wire->to_peer_df += dont_fragment ? 1U : 0U;
            wire->to_peer_bytes = bytes.size();
            for (usize index = 0U; index < 2U; ++index)
            {
                if (peer == wire->b_locals[index])
                {
                    wire->b.sockets[index].deliver(datagram_of(bytes), relay_at(relay));
                    return;
                }
            }
            ++wire->to_other_port;
        }

        RelayWire* wire = nullptr;
    };

    // S85's server's listener numbers for A's stream connections: kStreamListener + the connection's slot.
    static constexpr crd::u16 kStreamListener = 100U;

    // The server's end of one of A's stream connections (TURN over TCP through the pipes).
    struct StreamEnd
    {
        PipeSocket* socket = nullptr;
        u8 in[4096] = {};
        usize held = 0U;
    };

    // `dont_fragment`: A's Allocates carry DONT-FRAGMENT, which the server takes. `stream`: A's server is over a stream
    // (TurnClientConfig::stream), its connections in the pipes unless `carried` is false (no IceHostConfig::streams).
    explicit RelayWire(usize servers = 1U, bool dont_fragment = false, bool stream = false, bool carried = true)
        : server(make_server(relays, link)), routes(allocator, 4U), buckets(allocator, HandshakeRules{}),
          ingress(IngressConfig{}, routes, buckets, nullptr, nullptr), b(clock, 2U, b_locals, 64U, nullptr)
    {
        link.wire = this;
        REQUIRE(server->ready());
        turn = first_user_entry(turn_at(), AddressFamily::V4, dont_fragment);
        turn.stream = stream;
        for (TurnClientConfig& each : turns)
        {
            each = turn;
        }
        IceHostConfig config;
        config.relay.servers = ConstSpan<TurnClientConfig>(turns, servers);
        config.clock = &clock;
        pipes.listener = &turn_streams;
        config.streams = (stream && carried) ? &a_streams : nullptr;
        a_slots.sockets = a_sockets;
        config.slots = &a_slots;
        a_sockets[0].local = a_local;
        a_sockets[1].open = false;
        DatagramSocket* list[2] = {&a_sockets[0], &a_sockets[1]};
        const SocketSet set(ConstSpan<DatagramSocket*>(list, 2U));
        a_ice = std::make_unique<IceHost>(allocator, set, a_events, config);
        if (!a_ice->ready())
        {
            return; // the refusal's case
        }
        IoLoopConfig loop;
        loop.multiplexed = 3U;
        a_loop = std::make_unique<IoLoop>(allocator, set, clock, ingress, quic, loop, a_ice.get());
        REQUIRE(a_loop->ready());
        for (usize index = 0U; index < 2U; ++index)
        {
            make(as[index], IceRole::Controlling, index, a_ice->permits(), false, true);
            make(bs[index], IceRole::Controlled, index + 100U, nullptr);
            REQUIRE(as[index].agent->set_remote_credentials(bs[index].agent->local_ufrag(),
                                                            bs[index].agent->local_password()));
            REQUIRE(bs[index].agent->set_remote_credentials(as[index].agent->local_ufrag(),
                                                            as[index].agent->local_password()));
        }
    }

    static TurnServerConfig server_config()
    {
        TurnServerConfig config;
        config.auth = auth_config();
        return config;
    }

    static std::unique_ptr<TurnServer> make_server(TestRelays& relays, ServerLink& link)
    {
        return std::make_unique<TurnServer>(*crd::memory::default_allocator(), server_config(), relays, link);
    }

    // The server restarted: it holds no allocation, and its nonces are new (RFC 8656 section 8.3's 437 next).
    void restart_server()
    {
        server = make_server(relays, link);
        REQUIRE(server->ready());
    }

    // Whether `bytes` is a STUN request of `method`.
    static bool is_request(ConstSpan<u8> bytes, crd::u16 method)
    {
        StunMessage message;
        return message.parse(bytes) == StunRefusal::None && message.method() == method &&
               message.klass() == StunClass::Request;
    }

    // Whether `bytes` is a STUN request of `method` carrying credentials (a NONCE: RFC 8489 section 9.2.3).
    static bool sealed(ConstSpan<u8> bytes, crd::u16 method)
    {
        StunMessage message;
        StunAttribute nonce;
        return is_request(bytes, method) && message.parse(bytes) == StunRefusal::None &&
               message.find(iana::kStunAttributeNonce, nonce);
    }

    // Session `index` made anew on both hosts (its first removed from each), unadded.
    void renew(usize index)
    {
        make(as[index], IceRole::Controlling, index + 20U, a_ice->permits(), false, true);
        make(bs[index], IceRole::Controlled, index + 120U, nullptr);
        REQUIRE(
            as[index].agent->set_remote_credentials(bs[index].agent->local_ufrag(), bs[index].agent->local_password()));
        REQUIRE(
            bs[index].agent->set_remote_credentials(as[index].agent->local_ufrag(), as[index].agent->local_password()));
    }

    // `gathers`: from turn_at() as its STUN server.
    static void make(Session& session, IceRole role, usize index, IcePermits* permits, bool lite = false,
                     bool gathers = false)
    {
        session.seed[0] = static_cast<u8>(index);
        session.seed[1] = 0x61U;
        session.gather_seed[0] = static_cast<u8>(index);
        session.gather_seed[1] = 0x62U;
        session.server = turn_at();
        IceConfig config;
        config.role = role;
        config.lite = lite;
        config.entropy_seed = ConstSpan<u8>(session.seed);
        config.pacer = &session.pacer;
        config.permits = permits;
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

    [[nodiscard]] IceGathered a_host() const
    {
        IceGathered host;
        host.address = a_local;
        host.base = a_local;
        return host;
    }

    // Session `index` on both hosts: A's over its one socket, gathering (with `hosted`; else with its relayed
    // candidates alone, no candidate on A's base), B's on B's address `b_at`, ending its candidates at once.
    void add(usize index, bool hosted = true, usize b_at = 0U)
    {
        IceGathered host;
        host.address = a_local;
        host.base = a_local;
        added_ns[index] = clock.now;
        as[index].index = a_ice->add(IceSession{as[index].agent.get(), hosted ? as[index].gatherer.get() : nullptr},
                                     ConstSpan<IceGathered>(&host, hosted ? 1U : 0U));
        REQUIRE(as[index].index == static_cast<isize>(index));
        IceGathered b_host;
        b_host.address = b_locals[b_at];
        b_host.base = b_locals[b_at];
        bs[index].index = b.ice.add(IceSession{bs[index].agent.get(), nullptr}, ConstSpan<IceGathered>(&b_host, 1U));
        REQUIRE(bs[index].index == static_cast<isize>(index));
        REQUIRE(b.events.signals.try_push_back(Events::end_of(static_cast<u32>(index))));
    }

    // The application's signalling, A's relayed candidates and gathering's end recorded in order.
    void signal(Events& from, Session (&own)[2], Session (&to)[2])
    {
        for (const Events::Signal& signal : from.signals)
        {
            ++sequence;
            const bool from_a = &from == &a_events;
            if (from_a && signal.session == late)
            {
                // A's late session, which has no peer: its relayed candidates and gathering's ends counted alone.
                const bool relayed_candidate = !signal.end && signal.candidate.type == IceCandidateType::Relayed;
                relayed_signals[2] += relayed_candidate ? 1U : 0U;
                late_relayed_at = relayed_candidate ? sequence : late_relayed_at;
                late_ends += signal.end ? 1U : 0U;
                late_end_at = signal.end ? sequence : late_end_at;
                continue;
            }
            if (signal.end)
            {
                own[signal.session].agent->end_of_local_candidates();
                to[signal.session].agent->end_of_remote_candidates();
                ended_at[signal.session] = from_a ? sequence : ended_at[signal.session];
                ended_ns[signal.session] = from_a ? clock.now : ended_ns[signal.session];
                continue;
            }
            if (from_a && signal.candidate.type == IceCandidateType::Relayed)
            {
                ++relayed_signals[signal.session];
                relayed_signal_at[signal.session] = sequence;
                u64& first = relayed_ns[signal.session];
                first = (first == 0U) ? clock.now : first;
                related[signal.session] = signal.related;
            }
            static_cast<void>(to[signal.session].agent->add_remote(signal.candidate));
        }
        from.signals.clear();
    }

    // What the server writes on connection `slot`, padded to four (section 12.5), counted.
    void to_stream_end(u32 slot, ConstSpan<u8> bytes)
    {
        StreamEnd& end = ends[slot];
        REQUIRE(end.socket != nullptr);
        u8 framed[4096] = {};
        REQUIRE(turn_stream_bytes(bytes.size()) <= sizeof(framed));
        std::memcpy(framed, bytes.data(), bytes.size());
        const usize size = turn_stream_bytes(bytes.size());
        CHECK(end.socket->write(ConstSpan<u8>(framed, size)).bytes == size);
        const u8 first = bytes.empty() ? 0U : bytes[0];
        stream_channel_to_a += (first >= 64U && first <= 79U) ? 1U : 0U;
        ++stream_to_a;
    }

    // The server's ends: accepts A's new connections, hands each whole message to the server as its connection's
    // listener's, and ends the allocation of a connection A ended or reset.
    void serve_stream_ends()
    {
        for (u32 slot = 0U; slot < PipePoller::kSlots; ++slot)
        {
            if (ends[slot].socket != nullptr)
            {
                continue;
            }
            SocketError error = SocketError::None;
            StreamSocket* const accepted = turn_streams.accept(slot, error);
            if (accepted == nullptr)
            {
                break;
            }
            ends[slot] = StreamEnd{};
            ends[slot].socket = static_cast<PipeSocket*>(accepted);
            ++stream_accepts;
        }
        for (u32 slot = 0U; slot < PipePoller::kSlots; ++slot)
        {
            StreamEnd& end = ends[slot];
            if (end.socket == nullptr)
            {
                continue;
            }
            const auto listener = static_cast<crd::u16>(kStreamListener + slot);
            const Endpoint client = end.socket->peer_endpoint();
            const StreamResult got = end.socket->read(Span<u8>(end.in + end.held, sizeof(end.in) - end.held));
            end.held += got.bytes;
            usize at = 0U;
            for (;;)
            {
                const TurnFrame frame = turn_frame(ConstSpan<u8>(end.in + at, end.held - at));
                if (frame.kind == TurnFrameKind::Partial || frame.kind == TurnFrameKind::Invalid)
                {
                    CHECK(frame.kind != TurnFrameKind::Invalid);
                    break;
                }
                const ConstSpan<u8> message(end.in + at, frame.bytes);
                const u8 first = message[0];
                stream_channel_from_a += (first >= 64U && first <= 79U) ? 1U : 0U;
                ++stream_from_a;
                server->on_client(listener, client, message, Ecn::NotEct, clock.now);
                at += frame.bytes;
            }
            std::memmove(end.in, end.in + at, end.held - at);
            end.held -= at;
            if (got.ended || (got.error != SocketError::None && got.error != SocketError::Busy))
            {
                stream_resets_from_a += (got.error == SocketError::Reset) ? 1U : 0U;
                stream_fins_from_a += got.ended ? 1U : 0U;
                server->on_closed(listener, client, clock.now);
                turn_streams.close(slot, false);
                end = StreamEnd{};
            }
        }
    }

    // The server ends connection `slot` (a FIN, or a reset), its allocation with it.
    void end_stream_end(u32 slot, bool reset)
    {
        StreamEnd& end = ends[slot];
        REQUIRE(end.socket != nullptr);
        server->on_closed(static_cast<crd::u16>(kStreamListener + slot), end.socket->peer_endpoint(), clock.now);
        turn_streams.close(slot, reset);
        end = StreamEnd{};
    }

    // One millisecond (or `step_ns`): signalling, the wire through the server and the firewall, both loops' turns.
    void tick(u64 step_ns = kMs)
    {
        signal(a_events, as, bs);
        signal(b.events, bs, as);
        serve_stream_ends();
        for (VirtualSocket& socket : a_sockets)
        {
            for (usize index = 0U; index < socket.sent_count; ++index)
            {
                const VirtualSocket::Outbound& out = socket.sent[index];
                if (out.peer == turn_at())
                {
                    const u8 first = (out.datagram.size != 0U) ? out.datagram.bytes[0] : 0U;
                    channel_from_a += (first >= 64U && first <= 79U) ? 1U : 0U;
                    note_delete(out.datagram.view());
                    refresh_requests += is_request(out.datagram.view(), iana::kStunMethodRefresh) ? 1U : 0U;
                    channel_binds += is_request(out.datagram.view(), iana::kStunMethodChannelbind) ? 1U : 0U;
                    if (sealed(out.datagram.view(), iana::kStunMethodAllocate))
                    {
                        allocate_request = out.datagram;
                    }
                    if (drop_refresh && is_request(out.datagram.view(), iana::kStunMethodRefresh))
                    {
                        ++refreshes_dropped;
                        continue;
                    }
                    if (drop_permissions && is_request(out.datagram.view(), iana::kStunMethodCreatepermission))
                    {
                        ++permissions_dropped;
                        continue;
                    }
                    const ConstSpan<u8> refused =
                        forge_in_place ? ConstSpan<u8>() : forge.refuse(out.datagram.view(), forge_faults);
                    if (!refused.empty())
                    {
                        socket.deliver(datagram_of(refused), turn_at()); // the server never sees it
                        continue;
                    }
                    server->on_client(0U, socket.local, out.datagram.view(), out.ecn, clock.now);
                    continue;
                }
                blocked += (out.peer == b_locals[0]) ? 1U : 0U;
                stray += (out.peer == b_locals[0]) ? 0U : 1U;
            }
            socket.sent_count = 0U;
        }
        for (usize socket = 0U; socket < 2U; ++socket)
        {
            VirtualSocket& from = b.sockets[socket];
            for (usize index = 0U; index < from.sent_count; ++index)
            {
                const VirtualSocket::Outbound& out = from.sent[index];
                if (out.peer.address == relay_at(0U).address)
                {
                    server->on_peer(static_cast<u32>(out.peer.port - relay_at(0U).port), b_locals[socket],
                                    out.datagram.view(), out.ecn, clock.now);
                    continue;
                }
                const bool to_a = out.peer.address.family == AddressFamily::V4 && out.peer.address.bytes[0] == 10U;
                blocked += to_a ? 1U : 0U; // A's private addresses
                stray += to_a ? 0U : 1U;
            }
            from.sent_count = 0U;
        }
        static_cast<void>(server->on_timers(clock.now));
        if (a_loop != nullptr)
        {
            static_cast<void>(a_loop->poll());
        }
        static_cast<void>(b.loop.poll());
        clock.now += step_ns;
    }

    template <class Done> bool run(u64 span_ns, Done done, u64 step_ns = kMs)
    {
        const u64 end = clock.now + span_ns;
        while (!done())
        {
            if (clock.now >= end)
            {
                return false;
            }
            tick(step_ns);
        }
        return true;
    }

    // When A first sent each delete (a Refresh of LIFETIME 0, section 7.2), retransmissions left out.
    void note_delete(ConstSpan<u8> bytes)
    {
        StunMessage message;
        StunAttribute lifetime;
        if (message.parse(bytes) != StunRefusal::None || message.method() != iana::kStunMethodRefresh ||
            message.klass() != StunClass::Request || !message.find(iana::kStunAttributeLifetime, lifetime) ||
            lifetime.value.size() != 4U || lifetime.value[3] != 0U || lifetime.value[2] != 0U)
        {
            return;
        }
        for (const StunId& id : delete_ids)
        {
            if (id == message.id())
            {
                return;
            }
        }
        REQUIRE(delete_ids.try_push_back(message.id()));
        REQUIRE(delete_ns.try_push_back(clock.now));
    }

    // Session `index` completed on both hosts, A's selected pair from the relayed base (the server's relay `relay`)
    // to B's host.
    void complete(usize index, u32 relay = 0U)
    {
        REQUIRE(run(10U * kSecond,
                    [&]
                    {
                        return as[index].agent->state() != IceState::Running &&
                               bs[index].agent->state() != IceState::Running;
                    }));
        REQUIRE(as[index].agent->state() == IceState::Completed);
        REQUIRE(bs[index].agent->state() == IceState::Completed);
        Endpoint base;
        Endpoint remote;
        REQUIRE(as[index].agent->selected(base, remote));
        CHECK(base == relay_at(relay));
        CHECK((remote == b_locals[0] || remote == b_locals[1]));
    }

    // 64 bytes to A's socket from `source`, starting `first` and `second` (a ChannelData header's channel number,
    // its length 4), and A's loop's turn.
    void inject(u8 first, u8 second, const Endpoint& source)
    {
        Datagram datagram;
        datagram.bytes[0] = first;
        datagram.bytes[1] = second;
        datagram.bytes[3] = 4U;
        datagram.size = 64U;
        a_sockets[0].deliver(datagram, source);
        static_cast<void>(a_loop->poll());
    }

    TestClock clock;
    Endpoint a_local = at(10, 0, 0, 1, 5000U);
    Endpoint b_locals[2] = {at(198, 51, 100, 2, 6000U), at(198, 51, 100, 3, 6000U)}; // B's second: a case's own
    TurnClientConfig turn;
    TurnClientConfig turns[kIceMaxServers + 1U];
    TestRelays relays;
    ServerLink link;
    std::unique_ptr<TurnServer> server;
    CountingAllocator allocator;
    ConnectionIdTable routes;
    HandshakeBuckets buckets;
    Ingress ingress;
    QuicCount quic;
    VirtualSocket a_sockets[2]; // a socket and a free slot
    VirtualSlots a_slots;
    PipeNetwork pipes;                         // A's stream connections to the server (stream servers)
    PipePoller a_streams{pipes, a_local};      // A's ends, the host's stream set
    PipePoller turn_streams{pipes, turn_at()}; // the server's
    StreamEnd ends[PipePoller::kSlots];
    usize stream_accepts = 0U;        // connections the server accepted
    usize stream_from_a = 0U;         // whole messages A sent over them
    usize stream_channel_from_a = 0U; // of them, ChannelData
    usize stream_to_a = 0U;           // messages the server wrote to A over them
    usize stream_channel_to_a = 0U;   // of them, ChannelData
    usize stream_fins_from_a = 0U;
    usize stream_resets_from_a = 0U;
    Events a_events;
    Session as[2]; // before the hosts: a host outlives none of its sessions
    Session bs[2];
    std::unique_ptr<IceHost> a_ice;
    std::unique_ptr<IoLoop> a_loop; // after the host it multiplexes for
    Host b;
    u64 sequence = 0U;
    u64 relayed_signal_at[2] = {};
    usize relayed_signals[3] = {}; // [2]: the late session's
    u64 late_relayed_at = 0U;      // when the late session's last relayed candidate was signalled, in sequence
    usize late_ends = 0U;          // the late session's ends of gathering signalled
    u64 late_end_at = 0U;
    u32 late = ~0U;                // A's session added with no peer, its signals counted alone
    FixedArray<StunId, 8> delete_ids;
    FixedArray<u64, 8> delete_ns;
    u64 allocated_ns = 0U;  // when the server first answered an Allocate with success
    usize mismatches = 0U;  // 437 answers to A (RFC 8656 section 7.2's one allocation per 5-tuple)
    u64 relayed_ns[2] = {}; // when A first signalled a relayed candidate
    u64 ended_at[2] = {};
    u64 added_ns[2] = {};
    u64 ended_ns[2] = {}; // when A's gathering end was signalled
    Endpoint related[2];
    usize channel_from_a = 0U; // ChannelData A sent its server
    usize to_other_port = 0U;  // datagrams the server relayed to B's address on a port B has no socket on
    usize to_peer[2] = {};     // datagrams the server relayed to each of B's addresses
    usize to_peer_df = 0U;     // of them, those sent with DF set
    usize to_peer_bytes = 0U;  // the last one's size
    usize blocked = 0U;        // datagrams the firewall dropped
    usize stray = 0U;
    bool drop_refresh = false;         // A's Refresh requests are lost on the way to the server
    bool drop_refresh_answers = false; // the server's answers to them are lost on the way to A
    usize refresh_answers_dropped = 0U;
    Datagram allocate_request;   // A's last Allocate carrying credentials, for a case's replay
    usize refresh_requests = 0U; // A's Refresh requests, deletes and retransmissions included
    usize channel_binds = 0U;    // A's ChannelBind requests, retransmissions included
    usize refreshes_dropped = 0U;
    bool drop_permissions = false; // A's CreatePermission requests are lost on the way to the server
    usize permissions_dropped = 0U;
    AnswerForge forge;           // the server's answers forged: in place of its success, or before it sees a request
    bool forge_in_place = false; // rewrite (the server acted) rather than refuse (it saw nothing)
    u32 forge_faults = 0U;
};

TEST_CASE("ICE host: behind a firewall a session completes through the host's relay, its relayed candidate signalled "
          "with its mapped address and gathering's end after it, and channel data carries consent both ways past 40 s",
          "[net][ice-host][net-reach][ice-relay]")
{
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U);
    wire->complete(0U);
    REQUIRE(wire->run(40U * kSecond, [] { return false; }) == false);
    CHECK(wire->as[0].agent->state() == IceState::Completed);
    CHECK(wire->bs[0].agent->state() == IceState::Completed);
    CHECK(wire->a_events.completed[0] == 1U);
    CHECK(wire->a_events.failed[0] == 0U);
    CHECK(wire->b.events.failed[0] == 0U);
    // The relayed candidate names the Allocate's mapped address (here A's own: no NAT), and gathering ended after it.
    CHECK(wire->related[0] == wire->a_local);
    CHECK(wire->relayed_signal_at[0] != 0U);
    CHECK(wire->ended_at[0] > wire->relayed_signal_at[0]);
    CHECK(wire->a_events.gathered[0] == 1U);
    // The relay is polled at the turn its Allocate's success arrives, and the candidate signalled from that turn.
    CHECK(wire->allocated_ns != 0U);
    CHECK(wire->relayed_ns[0] - wire->allocated_ns <= kMs);
    // The server's Binding answers reached the gatherer, not the relay: gathering ended within a second, not after
    // the Binding transaction's 39.5 s of retransmissions.
    CHECK(wire->server->counters().bindings != 0U);
    CHECK(wire->ended_ns[0] - wire->added_ns[0] < 1U * kSecond);
    // Only the relay joins them, and after completion its channel carries the checks both ways.
    CHECK(wire->blocked != 0U);
    CHECK(wire->stray == 0U);
    CHECK(wire->server->allocations() == 1U);
    // RFC 7675: each side's consent request at most 6 s apart, each answered, so in 40 s A takes at least six
    // requests and six answers as channel data, and sends as many.
    CHECK(wire->a_loop->counters().channel_data >= 12U);
    CHECK(wire->channel_from_a >= 12U);
    CHECK(wire->a_ice->channel_sockets() == 1U);
    const IceHostCounters& counters = wire->a_ice->counters();
    CHECK(counters.turn_received != 0U);
    CHECK(counters.relayed_received >= 12U);
    CHECK(counters.relayed_sent >= 12U);
    CHECK(counters.relayed_unrouted == 0U);
    CHECK(counters.relay_bases_refused == 0U);
    CHECK(wire->quic.seen == 0U);
    CHECK(wire->a_loop->counters().foreign == 0U);
}

TEST_CASE("ICE host: channel data is told from QUIC only on a socket whose base holds an allocation, and only from "
          "its TURN server",
          "[net][ice-host][net-reach][ice-relay]")
{
    auto wire = std::make_unique<RelayWire>();
    const Endpoint server = turn_at();
    // No allocation yet: 64 to 79 is QUIC's, whoever sends it.
    wire->inject(0x40U, 0x00U, server);
    CHECK(wire->quic.seen == 1U);
    CHECK(wire->a_ice->channel_sockets() == 0U);
    wire->add(0U);
    wire->complete(0U);
    REQUIRE(wire->a_ice->channel_sockets() == 1U);
    const u64 taken = wire->a_loop->counters().channel_data;
    const u64 turn = wire->a_ice->counters().turn_received;
    // From anyone else it stays QUIC's; from the server, a channel not bound is the relay's and dropped there.
    wire->inject(0x45U, 0x10U, wire->b_locals[0]);
    CHECK(wire->quic.seen == 2U);
    wire->inject(0x4FU, 0xFFU, server);
    CHECK(wire->quic.seen == 2U);
    CHECK(wire->a_loop->counters().channel_data == taken + 1U);
    CHECK(wire->a_ice->counters().turn_received == turn + 1U);
    CHECK(wire->a_ice->counters().relayed_unrouted == 0U);
    // 80 is past the channel range: QUIC's even from the server.
    wire->inject(0x50U, 0x00U, server);
    CHECK(wire->quic.seen == 3U);
    // Both sessions removed: the allocation is deleted on the wire, and the socket carries no channel data again.
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    REQUIRE(wire->run(5U * kSecond,
                      [&] { return wire->server->allocations() == 0U && wire->a_ice->channel_sockets() == 0U; }));
    wire->inject(0x40U, 0x00U, server);
    CHECK(wire->quic.seen == 4U);
    CHECK(wire->a_loop->counters().channel_data == taken + 1U);
}

TEST_CASE("ICE host: two sessions share the host's one allocation, which outlives the first removed and is deleted "
          "on the wire once both are",
          "[net][ice-host][net-reach][ice-relay]")
{
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U);
    wire->add(1U);
    wire->complete(0U);
    wire->complete(1U);
    CHECK(wire->server->counters().allocated == 1U); // one 5-tuple, one allocation (RFC 8656 section 7.2)
    CHECK(wire->server->allocations() == 1U);
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    // A session added at once takes the freed index, a user of the relay again: it joins the allocation at once, its
    // relayed candidate told with no Allocate (it has no peer: the signal is counted alone).
    Session late;
    RelayWire::make(late, IceRole::Controlling, 9U, wire->a_ice->permits());
    const IceGathered host = wire->a_host();
    REQUIRE(wire->a_ice->add(IceSession{late.agent.get(), nullptr}, ConstSpan<IceGathered>(&host, 1U)) == 0);
    wire->late = 0U;
    REQUIRE(wire->run(10U * kSecond, [] { return false; }) == false); // past section 8.3.1's release
    CHECK(wire->relayed_signals[2] == 1U);
    CHECK(wire->server->counters().allocated == 1U);
    wire->a_ice->remove(0U);
    CHECK(wire->as[1].agent->state() == IceState::Completed);
    CHECK(wire->bs[1].agent->state() == IceState::Completed);
    CHECK(wire->server->allocations() == 1U);
    CHECK(wire->a_ice->channel_sockets() == 1U);
    wire->a_ice->remove(1U);
    wire->b.ice.remove(1U);
    REQUIRE(wire->run(5U * kSecond, [&] { return wire->server->allocations() == 0U; }));
    CHECK(wire->server->counters().ended == 1U);
}

TEST_CASE("ICE host: an address the host gains while a session gathers is a base of the relay too, its own allocation "
          "made for that session",
          "[net][ice-host][net-reach][ice-relay]")
{
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U);
    // Before A's gathering ends: a second address, opened in the free slot and taken up at the next turn.
    Reading reading;
    reading.add(wire->a_local.address, 1U);
    reading.add(IpAddress::v4(10, 0, 1, 1), 2U);
    wire->a_ice->on_addresses(reading.read(), true, wire->clock.now);
    REQUIRE(wire->a_slots.opens == 1U);
    wire->tick();
    REQUIRE(wire->a_ice->counters().slots_opened == 1U);
    wire->complete(0U);
    REQUIRE(
        wire->run(1U * kSecond, [&] { return wire->a_events.gathered[0] == 1U && wire->a_events.signals.empty(); }));
    // One allocation from each base (RFC 8656 section 7.2: one a 5-tuple), each a relayed candidate of the session.
    CHECK(wire->server->counters().allocated == 2U);
    CHECK(wire->a_ice->counters().relay_bases_refused == 0U);
    CHECK(wire->a_ice->relay()->client(relay_at(1U)) != nullptr);
    CHECK(wire->relayed_signals[0] == 2U);
    // Both allocations deleted once the session is removed, each delete a new transaction on the floor (section
    // 14.2): settled (the selected allocation's channel bound) with the floor free, the first leaves at the removal,
    // between turns, and the second only 5 ms later, though the next turn comes 10 ms on (sent at that turn, the first
    // would have gone beside it).
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(base, remote));
    const TurnClient* selected = wire->a_ice->relay()->client(base);
    REQUIRE(selected != nullptr);
    REQUIRE(wire->run(1U * kSecond, [&] { return selected->channel(remote, wire->clock.now) != 0U; }));
    REQUIRE(wire->run(1U * kSecond, [&] { return wire->a_ice->floor().next_ns() <= wire->clock.now; }));
    const u64 removed = wire->clock.now;
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    wire->tick(); // what the removal sent reaches the wire at once
    wire->clock.now += 10U * kMs;
    REQUIRE(wire->run(5U * kSecond, [&] { return wire->server->allocations() == 0U; }));
    REQUIRE(wire->delete_ns.size() == 2U);
    CHECK(wire->delete_ns[0] == removed);
    CHECK(wire->delete_ns[1] - wire->delete_ns[0] >= 5U * kMs);
}

TEST_CASE("ICE host: a base whose socket closes frees the relay's entry for the next base, past kIceMaxRelays "
          "addresses gained in turn, and its address and port back draw a 437, deleted under the relay's credentials, "
          "then served",
          "[net][ice-host][net-reach][ice-relay]")
{
    // `late`, a session with no peer, gathers throughout: each base's allocation is made for it and told to it.
    Session late; // outlives the hosts
    auto wire = std::make_unique<RelayWire>();
    RelayWire::make(late, IceRole::Controlling, 13U, wire->a_ice->permits());
    REQUIRE(wire->a_ice->add(IceSession{late.agent.get(), nullptr}, ConstSpan<IceGathered>()) == 0);
    wire->late = 0U;
    REQUIRE(wire->run(1U * kSecond, [&] { return wire->relayed_signals[2] == 1U; })); // socket 0's own
    // A's addresses read as its own and 10.0.`net`.1 alone: the address before it gone, its socket is closed for the
    // new one (S84 decision 9), which is opened in that slot, taken up and relayed, its candidate told.
    const auto gain = [&](crd::u8 net)
    {
        const usize told = wire->relayed_signals[2];
        Reading reading;
        reading.add(wire->a_local.address, 1U);
        reading.add(IpAddress::v4(10, 0, net, 1), 2U);
        wire->a_ice->on_addresses(reading.read(), true, wire->clock.now);
        static_cast<void>(wire->run(3U * kSecond, [&] { return wire->relayed_signals[2] > told; }));
        return wire->relayed_signals[2] - told; // its relayed candidate, told once
    };
    for (crd::u8 net = 1U; net <= kIceMaxRelays + 1U; ++net)
    {
        CHECK(gain(net) == 1U);
        CHECK(wire->a_ice->relay()->relay_count() == 2U); // socket 0's entry, and slot 1's taken again each time
    }
    CHECK(wire->a_ice->counters().slots_reclaimed == kIceMaxRelays);
    CHECK(wire->server->counters().allocated == kIceMaxRelays + 2U);
    CHECK(wire->mismatches == 0U);
    // 10.0.1.1:5101 again: the server still holds the allocation that 5-tuple made, which the new client meets with
    // 437 and deletes under the same user's credentials before it is served (RFC 8656 section 7.2's note).
    CHECK(gain(1U) == 1U);
    CHECK(wire->mismatches == 1U);
    CHECK(wire->delete_ids.size() == 1U);
    CHECK(wire->server->counters().allocated == kIceMaxRelays + 3U);
    CHECK(wire->a_ice->counters().relay_bases_refused == 0U);
}

TEST_CASE("ICE host: a session joining while its allocation's delete is unanswered waits for the answer, then makes "
          "it again, never meeting 437",
          "[net][ice-host][net-reach][ice-relay]")
{
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U);
    wire->complete(0U);
    Endpoint base;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(base, remote));
    const TurnClient* selected = wire->a_ice->relay()->client(base);
    REQUIRE(selected != nullptr);
    REQUIRE(wire->run(1U * kSecond, [&] { return selected->channel(remote, wire->clock.now) != 0U; }));
    REQUIRE(wire->run(1U * kSecond, [&] { return wire->a_ice->floor().next_ns() <= wire->clock.now; }));
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    // The delete went at once, and the wire loses it; a session joins before its retransmission is answered.
    REQUIRE(wire->a_sockets[0].sent_count == 1U);
    wire->a_sockets[0].sent_count = 0U;
    Session late;
    RelayWire::make(late, IceRole::Controlling, 11U, wire->a_ice->permits());
    const IceGathered host = wire->a_host();
    REQUIRE(wire->a_ice->add(IceSession{late.agent.get(), nullptr}, ConstSpan<IceGathered>(&host, 1U)) == 0);
    wire->late = 0U;
    REQUIRE(wire->run(10U * kSecond, [&] { return wire->relayed_signals[2] == 1U; }));
    CHECK(wire->server->counters().allocated == 2U);
    CHECK(wire->server->allocations() == 1U);
    CHECK(wire->mismatches == 0U);
    wire->a_ice->remove(0U);
}

TEST_CASE("ICE host: a base lost under its allocation fails at the next turn the session selected on its relayed "
          "candidate, which leaves the relay, and the socket carries no channel data",
          "[net][ice-host][net-reach][ice-relay]")
{
    // The session holds its relayed candidate alone, so the base's loss reaches it through the relay only.
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    REQUIRE(wire->run(1U * kSecond, [] { return false; }) == false); // nothing of the session due for seconds
    REQUIRE(wire->a_ice->channel_sockets() == 1U);
    wire->a_ice->on_addresses(ConstSpan<HostAddress>(), true, wire->clock.now); // A's address left the host
    CHECK(wire->a_ice->channel_sockets() == 0U);
    REQUIRE(wire->run(1U * kMs, [&] { return wire->as[0].agent->state() == IceState::Failed; }));
    CHECK(wire->as[0].agent->failure() == IceFailure::BaseLost);
    CHECK(wire->a_events.failed[0] == 1U);
    CHECK(wire->a_ice->counters().bases_lost == 1U);
    wire->tick();
    CHECK_FALSE(wire->a_ice->relay()->done(0U)); // no longer a user from the next turn
}

TEST_CASE("ICE host: an allocation whose base leaves and returns within its lifetime is resumed by a refresh for a "
          "session gathering then, its relayed address told again; a 437 makes it anew, and one no session wants or "
          "past its lifetime is deleted first",
          "[net][ice-host][net-reach][ice-relay]")
{
    // Session 0 completed through the relay on its relayed candidate alone, its channel bound; then A's address
    // leaves the host, session 0 fails on its lost relayed base and is removed on both hosts. `late`, a session added
    // while the address is away with no host candidate (its relayed candidates are the relay's), outlives the hosts.
    Session late;
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    Endpoint relayed;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(relayed, remote));
    const TurnClient* const client = wire->a_ice->relay()->client(relayed);
    REQUIRE(client != nullptr);
    REQUIRE(wire->run(1U * kSecond, [&] { return client->channel(remote, wire->clock.now) != 0U; }));
    wire->a_ice->on_addresses(ConstSpan<HostAddress>(), true, wire->clock.now);
    REQUIRE(wire->run(1U * kMs, [&] { return wire->as[0].agent->state() == IceState::Failed; }));
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    const u64 allocated = wire->server->counters().allocated;
    Reading reading;
    reading.add(wire->a_local.address, 1U);
    RelayWire::make(late, IceRole::Controlling, 11U, wire->a_ice->permits());
    const auto join = [&]
    {
        REQUIRE(wire->a_ice->add(IceSession{late.agent.get(), nullptr}, ConstSpan<IceGathered>()) == 0);
        wire->late = 0U;
    };
    const auto back = [&]
    {
        wire->a_ice->on_addresses(reading.read(), true, wire->clock.now);
    };
    SECTION("a session gathering when it returns: one refresh, the same relayed address, no Allocate and no 437")
    {
        join();
        REQUIRE_FALSE(wire->run(30U * kSecond, [&] { return wire->relayed_signals[2] != 0U; }, 10U * kMs));
        REQUIRE(wire->late_ends == 1U); // its gathering ended with nothing from the relay
        const usize refreshes = wire->refresh_requests;
        const usize binds = wire->channel_binds;
        back();
        CHECK(wire->a_ice->counters().bases_restored == 1U);
        CHECK(wire->a_ice->relay()->relayed_socket(relayed) == -1); // nothing of it before the server answers
        REQUIRE(wire->run(1U * kSecond, [&] { return wire->relayed_signals[2] == 1U && wire->late_ends == 2U; }));
        CHECK(wire->late_end_at > wire->late_relayed_at); // gathering ran again, its end told after the candidate
        CHECK(wire->refresh_requests == refreshes + 1U);
        CHECK(wire->a_ice->relay()->relayed_socket(relayed) >= 0);
        CHECK(wire->server->counters().allocated == allocated);
        CHECK(wire->mismatches == 0U);
        CHECK(wire->delete_ids.empty());
        // The removed session's channel is no one's: the resumed allocation is kept refreshed, its channel never.
        REQUIRE_FALSE(wire->run(600U * kSecond, [] { return false; }, 100U * kMs));
        CHECK(wire->channel_binds == binds);
        CHECK(wire->server->allocations() == 1U);
        CHECK(wire->refresh_requests > refreshes + 1U);
    }
    SECTION("its refresh unanswered: the session's gathering ends after that transaction, nothing made, no 437")
    {
        join();
        REQUIRE_FALSE(wire->run(30U * kSecond, [&] { return wire->relayed_signals[2] != 0U; }, 10U * kMs));
        REQUIRE(wire->late_ends == 1U);
        wire->drop_refresh = true;
        const u64 restored = wire->clock.now;
        back();
        REQUIRE(wire->run(45U * kSecond, [&] { return wire->late_ends == 2U; }, 10U * kMs));
        CHECK(wire->clock.now - restored > 39U * kSecond); // the refresh's whole transaction
        REQUIRE_FALSE(wire->run(10U * kSecond, [] { return false; }, 10U * kMs));
        CHECK(wire->relayed_signals[2] == 0U);
        CHECK(wire->server->counters().allocated == allocated);
        CHECK(wire->mismatches == 0U);
        // Its 5-tuple waits until the allocation would have expired: a session joining before then is told nothing,
        // no Allocate sent; one joining after it is served, with no 437.
        wire->drop_refresh = false;
        const auto rejoin = [&](u64 at_ns)
        {
            REQUIRE_FALSE(wire->run(at_ns - wire->clock.now, [] { return false; }, 100U * kMs));
            wire->a_ice->remove(0U);
            RelayWire::make(late, IceRole::Controlling, 12U, wire->a_ice->permits());
            join();
        };
        rejoin(wire->allocated_ns + 590U * kSecond);
        REQUIRE(wire->run(1U * kSecond, [&] { return wire->late_ends == 3U; }));
        CHECK(wire->relayed_signals[2] == 0U);
        CHECK(wire->server->counters().allocated == allocated);
        rejoin(wire->allocated_ns + 601U * kSecond);
        REQUIRE(wire->run(2U * kSecond, [&] { return wire->relayed_signals[2] == 1U; }));
        CHECK(wire->mismatches == 0U);
        CHECK(wire->server->counters().allocated == allocated + 1U);
    }
    SECTION("the server restarted meanwhile: its 437 to the refresh, and the allocation made anew for the session")
    {
        join();
        wire->restart_server();
        back();
        REQUIRE(wire->run(2U * kSecond, [&] { return wire->relayed_signals[2] == 1U; }));
        CHECK(wire->mismatches == 1U);
        CHECK(wire->server->counters().allocated == 1U);
        CHECK(wire->server->allocations() == 1U);
        CHECK(wire->delete_ids.empty());
    }
    SECTION("no session when it returns: deleted with no refresh, then made anew for a session joining")
    {
        const usize refreshes = wire->refresh_requests;
        back();
        REQUIRE(wire->run(1U * kSecond, [&] { return wire->server->allocations() == 0U; }));
        CHECK(wire->delete_ids.size() == 1U);
        CHECK(wire->refresh_requests == refreshes + 1U);
        join();
        REQUIRE(wire->run(2U * kSecond, [&] { return wire->relayed_signals[2] == 1U; }));
        CHECK(wire->server->counters().allocated == allocated + 1U);
        CHECK(wire->mismatches == 0U);
    }
    SECTION("back after its lifetime: deleted first (the server's 437 as good), then made anew for the session")
    {
        join();
        REQUIRE_FALSE(wire->run(620U * kSecond, [] { return false; }, 100U * kMs));
        CHECK(wire->server->allocations() == 0U);
        back();
        REQUIRE(wire->run(2U * kSecond, [&] { return wire->relayed_signals[2] == 1U; }));
        CHECK(wire->delete_ids.size() == 2U); // its nonce went stale meanwhile: 438, then again under a new one
        CHECK(wire->mismatches == 1U);
        CHECK(wire->server->counters().allocated == allocated + 1U);
    }
}

TEST_CASE("ICE host: an allocation the relay does not know of on its base's 5-tuple draws a 437, is deleted under the "
          "relay's credentials and made anew for the session waiting, which completes through it",
          "[net][ice-host][net-reach][ice-relay]")
{
    // Session 0 completed through the relay on its relayed candidate alone. The server then holds an allocation on
    // A's 5-tuple that A's relay believes gone, and session 0 is made anew, with no host candidate, behind the
    // firewall.
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    const auto again = [&]
    {
        wire->a_ice->remove(0U);
        wire->b.ice.remove(0U);
        return wire->server->counters().allocated;
    };
    u64 allocated = 0U;
    SECTION("made by A's last Allocate, which the wire delivered again after the relay's delete")
    {
        REQUIRE(wire->allocate_request.size != 0U);
        allocated = again();
        REQUIRE(wire->run(1U * kSecond, [&] { return wire->server->allocations() == 0U; }));
        wire->server->on_client(0U, wire->a_local, wire->allocate_request.view(), Ecn::NotEct, wire->clock.now);
        REQUIRE(wire->server->allocations() == 1U); // its nonce still valid (RFC 8656 section 7.2)
        ++allocated;
        CHECK(wire->delete_ids.size() == 1U);
    }
    SECTION("kept by the refreshes whose answers were all lost, the relay's allocation expiring first")
    {
        wire->drop_refresh_answers = true;
        REQUIRE(wire->run(700U * kSecond, [&] { return wire->as[0].agent->state() == IceState::Failed; }, 100U * kMs));
        CHECK(wire->refresh_answers_dropped != 0U);
        CHECK(wire->server->allocations() == 1U); // the server took them
        wire->drop_refresh_answers = false;
        allocated = again();
        CHECK(wire->delete_ids.empty()); // the relay believes it expired
    }
    const usize deletes = wire->delete_ids.size();
    wire->renew(0U);
    wire->add(0U, false);
    wire->complete(0U, wire->relays.next); // the server's next relay
    CHECK(wire->mismatches == 1U);
    CHECK(wire->delete_ids.size() == deletes + 1U);
    CHECK(wire->server->allocations() == 1U);
    CHECK(wire->server->counters().allocated == allocated + 1U);
}

TEST_CASE("ICE host: an allocation resumed after its base was away past its permissions' 300 s reads them asked, not "
          "granted, until its client has them again, and a session then completes through it with no check refused",
          "[net][ice-host][net-reach][ice-relay]")
{
    // Session 0 completed through the relay on its relayed candidate alone; then A's address leaves the host for 320 s
    // (inside the allocation's 600 s, past the permission toward B's address), session 0 fails on its lost relayed base
    // and is removed on A, and `late`, a session with no peer, is still gathering at the return, so the allocation is
    // resumed by a refresh. The server sees none of A's CreatePermissions for 2 s after that: a check from session 1's
    // relayed candidate to B's same address would go into a permission the server no longer holds.
    Session late; // outlives the hosts
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    Endpoint relayed;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(relayed, remote));
    const IceRelay* const relay = wire->a_ice->relay();
    const TurnClient* const client = relay->client(relayed);
    REQUIRE(client != nullptr);
    REQUIRE(wire->run(1U * kSecond, [&] { return client->channel(remote, wire->clock.now) != 0U; }));
    wire->a_ice->on_addresses(ConstSpan<HostAddress>(), true, wire->clock.now);
    REQUIRE(wire->run(1U * kMs, [&] { return wire->as[0].agent->state() == IceState::Failed; }));
    wire->a_ice->remove(0U);
    RelayWire::make(late, IceRole::Controlling, 11U, wire->a_ice->permits());
    REQUIRE(wire->a_ice->add(IceSession{late.agent.get(), nullptr}, ConstSpan<IceGathered>()) == 0);
    wire->late = 0U;
    // At every turn: the relay reads Granted toward B's address only while the allocation's client holds it.
    usize granted_unheld = 0U;
    const auto held = [&]
    {
        const bool granted = relay->permission(relayed, remote.address) == IcePermission::Granted;
        granted_unheld += (granted && !client->permitted(remote.address, wire->clock.now)) ? 1U : 0U;
        return false;
    };
    REQUIRE_FALSE(wire->run(320U * kSecond, held, 100U * kMs));
    CHECK_FALSE(client->permitted(remote.address, wire->clock.now));
    CHECK(client->state() == TurnClientState::Allocated);
    const u64 allocated = wire->server->counters().allocated;
    wire->drop_permissions = true;
    Reading reading;
    reading.add(wire->a_local.address, 1U);
    wire->a_ice->on_addresses(reading.read(), true, wire->clock.now);
    REQUIRE(wire->run(1U * kSecond,
                      [&]
                      {
                          static_cast<void>(held());
                          return wire->relayed_signals[2] == 1U;
                      }));
    CHECK(relay->relayed_socket(relayed) >= 0); // the same relayed address, resumed
    CHECK(relay->permission(relayed, remote.address) == IcePermission::Asked);
    const u64 dropped = wire->a_ice->counters().send_dropped;
    wire->add(1U, false, 0U);
    REQUIRE_FALSE(wire->run(2U * kSecond, held));
    CHECK(wire->permissions_dropped != 0U);
    CHECK(relay->permission(relayed, remote.address) == IcePermission::Asked);
    wire->drop_permissions = false;
    REQUIRE(wire->run(10U * kSecond,
                      [&]
                      {
                          static_cast<void>(held());
                          return wire->as[1].agent->state() != IceState::Running &&
                                 wire->bs[1].agent->state() != IceState::Running;
                      }));
    CHECK(wire->as[1].agent->state() == IceState::Completed);
    CHECK(wire->bs[1].agent->state() == IceState::Completed);
    Endpoint base;
    REQUIRE(wire->as[1].agent->selected(base, remote));
    CHECK(base == relayed);
    CHECK(relay->permission(relayed, remote.address) == IcePermission::Granted);
    CHECK(granted_unheld == 0U);
    CHECK(wire->a_ice->counters().send_dropped == dropped); // no check went into a permission the client lacked
    CHECK(wire->server->counters().allocated == allocated);  // no Allocate: the server's allocation resumed
    CHECK(wire->mismatches == 0U);
}

TEST_CASE("ICE host: a base lost with no allocation standing has one made at its return for the session that joined "
          "meanwhile, still gathering",
          "[net][ice-host][net-reach][ice-relay]")
{
    Session late; // outlives the hosts
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    // Both sessions removed: section 8.3.1's delete answered, nothing stands; then A's address leaves the host, and a
    // session with no host candidate joins.
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    REQUIRE(wire->run(5U * kSecond, [&] { return wire->server->allocations() == 0U; }));
    wire->a_ice->on_addresses(ConstSpan<HostAddress>(), true, wire->clock.now);
    RelayWire::make(late, IceRole::Controlling, 11U, wire->a_ice->permits());
    REQUIRE(wire->a_ice->add(IceSession{late.agent.get(), nullptr}, ConstSpan<IceGathered>()) == 0);
    wire->late = 0U;
    REQUIRE_FALSE(wire->run(2U * kSecond, [&] { return wire->relayed_signals[2] != 0U; }));
    const u64 allocated = wire->server->counters().allocated;
    Reading reading;
    reading.add(wire->a_local.address, 1U);
    wire->a_ice->on_addresses(reading.read(), true, wire->clock.now);
    REQUIRE(wire->run(2U * kSecond, [&] { return wire->relayed_signals[2] == 1U; }));
    CHECK(wire->server->counters().allocated == allocated + 1U);
    CHECK(wire->mismatches == 0U);
}

TEST_CASE("ICE host: an allocation made anew asks again for every permission its sessions need, the ended one's being "
          "none of its own",
          "[net][ice-host][net-reach][ice-relay]")
{
    // Session 0 completes through the relay with B's first address, its permission granted; both sessions removed,
    // section 8.3.1's delete is answered. A new pair of sessions to the same address has the allocation made anew,
    // whose server holds no permission: it is asked for before any check goes through it.
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    const IcePermits& permits = *wire->a_ice->permits();
    CHECK(permits.permission(relay_at(0U), wire->b_locals[0].address) == IcePermission::Granted);
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    REQUIRE(wire->run(5U * kSecond, [&] { return wire->server->allocations() == 0U; }));
    const u64 allocated = wire->server->counters().allocated;
    RelayWire::make(wire->as[0], IceRole::Controlling, 20U, wire->a_ice->permits(), false, true);
    RelayWire::make(wire->bs[0], IceRole::Controlled, 120U, nullptr);
    REQUIRE(wire->as[0].agent->set_remote_credentials(wire->bs[0].agent->local_ufrag(),
                                                      wire->bs[0].agent->local_password()));
    REQUIRE(wire->bs[0].agent->set_remote_credentials(wire->as[0].agent->local_ufrag(),
                                                      wire->as[0].agent->local_password()));
    wire->add(0U, false);
    REQUIRE(wire->run(10U * kSecond,
                      [&]
                      {
                          return wire->as[0].agent->state() != IceState::Running &&
                                 wire->bs[0].agent->state() != IceState::Running;
                      }));
    REQUIRE(wire->as[0].agent->state() == IceState::Completed);
    CHECK(wire->server->counters().allocated == allocated + 1U);
    Endpoint relayed;
    Endpoint remote;
    REQUIRE(wire->as[0].agent->selected(relayed, remote));
    CHECK(wire->a_ice->relay()->client(relayed) != nullptr); // through the new allocation, the only path A offers
    CHECK(remote == wire->b_locals[0]);
    CHECK(permits.permission(relayed, remote.address) == IcePermission::Granted);
}

TEST_CASE("ICE host: a selected relayed base is a relayed socket of its own, whose route, consent and wrap follow its "
          "allocation and channel, and whose peer's QUIC goes to the loop from it",
          "[net][ice-host][net-reach][ice-relay][relayed-quic]")
{
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    IceHost& ice = *wire->a_ice;
    const Endpoint peer = wire->b_locals[0];
    // The relayed base names a relayed socket over socket 0, never socket 0 itself (S92), and its pair's consent is
    // asked of that socket alone.
    const crd::isize socket = ice.socket_of(relay_at(0U));
    REQUIRE(socket == static_cast<crd::isize>(kFirstRelayedSocket));
    const u32 relayed = static_cast<u32>(socket);
    RelayRoute route;
    REQUIRE(ice.relayed_route(relayed, route));
    CHECK(route.socket == 0U);
    CHECK(route.server == turn_at());
    CHECK_FALSE(ice.relayed_route(relayed + 1U, route)); // no IPv6 relayed address
    CHECK_FALSE(ice.relayed_route(0U, route));
    u32 hint = 0U;
    CHECK(ice.carries(relayed, peer));
    CHECK(ice.granted(relayed, peer, wire->clock.now, hint));
    CHECK_FALSE(ice.carries(0U, peer)); // the set's socket under it carries no pair to B
    CHECK_FALSE(ice.granted(0U, peer, wire->clock.now, hint));

    // Once the channel is bound (which the routes revision tells, so no hint found before it stands), a datagram is
    // ChannelData written in place on its route, and a hint found once serves the next.
    u64 unbound_until = 0U;
    REQUIRE(ice.relay()->channel(0U, peer, wire->clock.now, unbound_until) == 0U); // ChannelBind not yet answered
    const u64 routes_unbound = ice.relay()->routes();
    // Before it is: a Send indication of the relay's, which the server relays to B.
    u8 early[kRelayHeaderBytes + 64U] = {};
    early[kRelayHeaderBytes] = 0x41U;
    RelayHint early_hint;
    RelayRoute early_out;
    const usize to_b = wire->to_peer[0];
    CHECK(ice.wrap(relayed, peer, Span<u8>(early), Ecn::NotEct, wire->clock.now, early_hint, early_out) ==
          RelayWrap::Sent);
    CHECK(early_hint.routes == 0U); // nothing to keep: the route is the relay's own
    CHECK(ice.counters().relayed_indicated == 1U);
    wire->tick(); // queued on socket 0 at this turn, the server reads it at the next
    wire->tick();
    CHECK(wire->to_peer[0] == to_b + 1U);
    REQUIRE(wire->run(1U * kSecond,
                      [&]
                      {
                          u64 until = 0U;
                          return ice.relay()->channel(0U, peer, wire->clock.now, until) != 0U;
                      }));
    u8 bytes[kRelayHeaderBytes + 64U] = {};
    bytes[kRelayHeaderBytes] = 0x41U;
    RelayHint relay_hint;
    RelayRoute out;
    REQUIRE(ice.wrap(relayed, peer, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, relay_hint, out) ==
            RelayWrap::Wrapped);
    CHECK(out.socket == 0U);
    CHECK(out.server == turn_at());
    TurnChannelData channel;
    REQUIRE(turn_read_channel_data(ConstSpan<u8>(bytes), channel));
    CHECK(channel.data.size() == 64U);
    CHECK(channel.data[0] == 0x41U);
    CHECK(relay_hint.routes == ice.relay()->routes());
    CHECK(relay_hint.routes != routes_unbound);
    CHECK(relay_hint.channel == channel.channel);
    CHECK(ice.wrap(relayed, peer, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, relay_hint, out) ==
          RelayWrap::Wrapped);
    CHECK(ice.counters().relayed_wrapped == 2U);
    // To another port of B's address, which the server would relay under that address's permission: no pair of a
    // session carries it, so nothing is sent.
    const Endpoint other{peer.address, static_cast<crd::u16>(peer.port + 1U)};
    RelayHint other_hint;
    CHECK(ice.wrap(relayed, other, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, other_hint, out) ==
          RelayWrap::Dropped);
    CHECK(ice.counters().relayed_indicated == 1U);
    wire->tick();
    wire->tick();
    CHECK(wire->to_other_port == 0U);

    // B's QUIC relayed to A goes to the loop as received on the relayed socket from B, whole and in place.
    u8 quic[64] = {0x41U};
    const usize seen = wire->quic.seen;
    wire->server->on_peer(0U, peer, ConstSpan<u8>(quic), Ecn::NotEct, wire->clock.now);
    wire->tick();
    CHECK(wire->quic.seen == seen + 1U);
    CHECK(wire->quic.last_socket == relayed);
    CHECK(wire->quic.last_peer == peer);
    CHECK(wire->quic.last_size == sizeof(quic));
    CHECK(ice.counters().relayed_quic == 1U);
    CHECK(wire->a_loop->counters().relayed == 1U);
    // Neither STUN nor QUIC (RFC 9443 section 3's other ranges) is dropped as unrouted.
    quic[0] = 0x80U;
    wire->server->on_peer(0U, peer, ConstSpan<u8>(quic), Ecn::NotEct, wire->clock.now);
    wire->tick();
    CHECK(wire->quic.seen == seen + 1U);
    CHECK(ice.counters().relayed_unrouted == 1U);

    // The allocation ends with its base: the hint found before no longer wraps, and the socket names nothing.
    ice.on_addresses(ConstSpan<HostAddress>(), true, wire->clock.now);
    CHECK(relay_hint.routes != ice.relay()->routes());
    CHECK(ice.wrap(relayed, peer, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, relay_hint, out) ==
          RelayWrap::Dropped);
    CHECK(ice.counters().relayed_dropped == 2U);
    CHECK_FALSE(ice.relayed_route(relayed, route));
    CHECK(ice.socket_of(relay_at(0U)) == -1);
    CHECK_FALSE(ice.carries(relayed, peer));
    CHECK_FALSE(ice.granted(relayed, peer, wire->clock.now, hint));
}

TEST_CASE("ICE host: an allocation that ends under its standing session, expired, lost or deleted out of sync, takes "
          "its relayed socket's route, consent and wrap at once, a sender's kept hint included, and the session fails "
          "on its lost base",
          "[net][ice-host][net-reach][ice-relay][relayed-quic]")
{
    // 0: A's refreshes are lost until the allocation expires (section 7.1's lifetime); 1: another session's permission
    // meets 437 from the restarted server (section 8.3); 2: the same 437 forged before a server that still holds the
    // allocation; 3: another session's ChannelBind meets 400, the server having bound it (section 12.3's delete).
    const u32 cause = GENERATE(0U, 1U, 2U, 3U);
    INFO("cause " << cause);
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    IceHost& ice = *wire->a_ice;
    const Endpoint peer = wire->b_locals[0];
    const u32 relayed = kFirstRelayedSocket;
    REQUIRE(ice.socket_of(relay_at(0U)) == static_cast<crd::isize>(relayed));
    const TurnClient* const client = ice.relay()->client(relay_at(0U));
    REQUIRE(client != nullptr);
    u8 bytes[kRelayHeaderBytes + 64U] = {};
    bytes[kRelayHeaderBytes] = 0x41U;
    RelayHint hint;
    RelayRoute out;
    // What a sender holds while the pair's channel is bound: ChannelData written with no search.
    const auto keep_hint = [&]
    {
        REQUIRE(wire->run(kSecond,
                          [&]
                          {
                              u64 until = 0U;
                              return ice.relay()->channel(0U, peer, wire->clock.now, until) != 0U;
                          }));
        REQUIRE(ice.wrap(relayed, peer, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, hint, out) ==
                RelayWrap::Wrapped);
    };
    keep_hint();
    const auto standing = [&]
    {
        u32 granted = 0U;
        return wire->as[0].agent->state() == IceState::Completed &&
               ice.granted(relayed, peer, wire->clock.now, granted) && client->state() == TurnClientState::Allocated;
    };
    TurnEnd expected = TurnEnd::Lost;
    switch (cause)
    {
        case 0U:
            // Consent, the permission and the channel hold past the refresh due at 540 s; nothing else ends it.
            wire->drop_refresh = true;
            REQUIRE_FALSE(wire->run(595U * kSecond, [&] { return !standing(); }, 100U * kMs));
            CHECK(wire->refreshes_dropped != 0U);
            keep_hint();
            expected = TurnEnd::Expired;
            break;
        case 1U:
            wire->restart_server();
            wire->add(1U, false, 1U);
            break;
        case 2U:
            REQUIRE(wire->forge.arm(iana::kStunMethodCreatepermission, 437U, 1U));
            wire->add(1U, false, 1U);
            break;
        default:
            wire->forge_in_place = true;
            REQUIRE(wire->forge.arm(iana::kStunMethodChannelbind, 400U, 1U));
            wire->add(1U, false, 1U);
            expected = TurnEnd::OutOfSync;
            break;
    }
    // A sender at the loop's turns, as a QUIC host sends before the host's timers tell the sessions: its first
    // datagram once the allocation ended (at its expiry's turn, before the client's timers see it), on the hint it
    // kept.
    struct Sender
    {
        IceHost* ice = nullptr;
        const TurnClient* client = nullptr;
        RelayHint hint;
        Endpoint peer;
        u64 from_ns = kNeverNs; // an expiry's turn, where the host's timers have not yet ended it
        u8 bytes[kRelayHeaderBytes + 64U] = {};
        bool wrote = false;
        RelayWrap first = RelayWrap::Wrapped;
    };
    Sender sender{&ice, client, hint, peer, (cause == 0U) ? client->expiry_ns() : kNeverNs};
    wire->quic.context = &sender;
    wire->quic.at_timers = [](void* context, u64 now_ns)
    {
        Sender& each = *static_cast<Sender*>(context);
        if (!each.wrote && (now_ns >= each.from_ns || each.client->state() != TurnClientState::Allocated))
        {
            each.wrote = true;
            RelayRoute route;
            each.first = each.ice->wrap(kFirstRelayedSocket, each.peer, Span<u8>(each.bytes), Ecn::NotEct, now_ns,
                                        each.hint, route);
        }
    };
    // The session stands until the turn the allocation ends.
    bool stood = true;
    REQUIRE(wire->run(60U * kSecond,
                      [&]
                      {
                          const bool ended = client->state() != TurnClientState::Allocated;
                          stood = stood && (ended || standing());
                          return ended;
                      }));
    CHECK(stood);
    CHECK(client->end() == expected);
    CHECK(client->state() == ((cause == 3U) ? TurnClientState::Deleting : TurnClientState::Idle));
    wire->quic.at_timers = nullptr;
    CHECK(sender.wrote);
    CHECK(sender.first == RelayWrap::Dropped);

    // At once: the kept hint wraps nothing, nor does a search, and the socket names no base, route or consent.
    const u64 dropped = ice.counters().relayed_dropped;
    const usize channel_data = wire->channel_from_a;
    CHECK(ice.wrap(relayed, peer, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, hint, out) == RelayWrap::Dropped);
    RelayHint fresh;
    CHECK(ice.wrap(relayed, peer, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, fresh, out) == RelayWrap::Dropped);
    CHECK(ice.counters().relayed_dropped == dropped + 2U);
    RelayRoute route;
    CHECK_FALSE(ice.relayed_route(relayed, route));
    CHECK(ice.socket_of(relay_at(0U)) == -1);
    CHECK(ice.channel_sockets() == ((cause == 3U) ? 1U : 0U)); // the server's channel data taken until its delete
    u32 granted = 0U;
    CHECK_FALSE(ice.carries(relayed, peer));
    CHECK_FALSE(ice.granted(relayed, peer, wire->clock.now, granted));
    // B's QUIC to the relayed address, which a server still holding the allocation relays (its own expiry counts from
    // its receipt of the Allocate; a 437 forged; a delete not yet arrived): the relay takes it while its delete is
    // unanswered; after an expiry or a 437 the client holds none, so it reaches QUIC as the server's datagram of no
    // connection on the base's socket, never as B's on the relayed socket.
    const u64 relayed_quic = ice.counters().relayed_quic;
    const usize seen = wire->quic.seen;
    const u64 to_a = wire->server->counters().to_client;
    const u8 quic[64] = {0x41U};
    wire->server->on_peer(0U, peer, ConstSpan<u8>(quic), Ecn::NotEct, wire->clock.now);
    CHECK(wire->server->counters().to_client == to_a + ((cause != 1U) ? 1U : 0U));

    // The session fails at its next turn on the lost base, and nothing more of the connection crosses the relay.
    REQUIRE(wire->run(kSecond, [&] { return wire->as[0].agent->state() == IceState::Failed; }));
    CHECK(wire->as[0].agent->failure() == IceFailure::BaseLost);
    CHECK(wire->a_events.failed[0] == 1U);
    const usize to_b = wire->to_peer[0];
    REQUIRE_FALSE(wire->run(5U * kSecond, [] { return false; }));
    CHECK(ice.counters().relayed_quic == relayed_quic);
    CHECK(wire->quic.seen == seen + ((cause == 0U || cause == 2U) ? 1U : 0U));
    if (wire->quic.seen != seen)
    {
        CHECK(wire->quic.last_peer == turn_at());
        CHECK(wire->quic.last_socket == 0U);
    }
    CHECK(wire->channel_from_a == channel_data);
    CHECK(wire->to_peer[0] == to_b);
    // The delete of section 12.3 is answered (the client's, the relay passing its answer on), and no session wants
    // another allocation; a 437 leaves the server's allocation to expire there (cause 2).
    CHECK(client->state() == TurnClientState::Idle);
    CHECK(ice.channel_sockets() == 0U);
    CHECK(wire->server->allocations() == ((cause == 2U) ? 1U : 0U));
    CHECK(wire->server->counters().allocated == ((cause == 1U) ? 0U : 1U));
    CHECK(wire->forge.count == 0U);
    CHECK(wire->forge_faults == 0U);
    CHECK(wire->stray == 0U);
}

TEST_CASE("ICE host: channel data the relay takes as no peer's datagram runs its allocation's timers, and an "
          "allocation that expired there names no channel socket at once and fails its session at the next turn",
          "[net][ice-host][net-reach][ice-relay][relayed-quic]")
{
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    IceHost& ice = *wire->a_ice;
    const TurnClient* const client = ice.relay()->client(relay_at(0U));
    REQUIRE(client != nullptr);
    REQUIRE(ice.channel_sockets() == 1U);
    // A's refreshes are lost: the allocation runs to its expiry, the session standing on consent until then. The
    // last turn before it.
    wire->drop_refresh = true;
    REQUIRE(wire->run(700U * kSecond, [&] { return wire->clock.now >= client->expiry_ns(); }));
    REQUIRE(client->state() == TurnClientState::Allocated);
    REQUIRE(wire->as[0].agent->state() == IceState::Completed);

    // At the expiry's turn, read before the host's timers: the server's channel data on a channel A holds no more
    // (never bound here), which the relay takes as no peer's datagram, so the client's timers run and end it.
    u8 bytes[kRelayHeaderBytes + 32U] = {};
    const u8 data[32] = {0x41U};
    REQUIRE(turn_write_channel_data(0x4FFFU, ConstSpan<u8>(data), Span<u8>(bytes)) == sizeof(bytes));
    const u64 channel_data = wire->a_loop->counters().channel_data;
    const u64 relayed_quic = ice.counters().relayed_quic;
    wire->a_sockets[0].deliver(datagram_of(ConstSpan<u8>(bytes)), turn_at());
    wire->tick();
    CHECK(wire->a_loop->counters().channel_data == channel_data + 1U); // the relay's, never QUIC's
    CHECK(ice.counters().relayed_quic == relayed_quic);
    CHECK(client->end() == TurnEnd::Expired);
    // At once: the socket takes no more channel data, and its route is gone.
    CHECK(ice.channel_sockets() == 0U);
    RelayRoute route;
    CHECK_FALSE(ice.relayed_route(kFirstRelayedSocket, route));
    // The session hears of it at that turn's timers and fails on its lost base at the next.
    REQUIRE(wire->run(2U * kMs, [&] { return wire->as[0].agent->state() == IceState::Failed; }));
    CHECK(wire->as[0].agent->failure() == IceFailure::BaseLost);
}

TEST_CASE("ICE host: a relayed socket's path MTU probe is a Send indication carrying DONT-FRAGMENT through a server "
          "that took it, at most what the host's queue slot holds beside its STUN, none through one that did not",
          "[net][ice-host][net-reach][ice-relay][relayed-quic]")
{
    const bool took = GENERATE(false, true);
    INFO("server took DONT-FRAGMENT: " << took);
    auto wire = std::make_unique<RelayWire>(1U, took);
    wire->add(0U, false);
    wire->complete(0U);
    IceHost& ice = *wire->a_ice;
    const Endpoint peer = wire->b_locals[0];
    REQUIRE(ice.socket_of(relay_at(0U)) == static_cast<crd::isize>(kFirstRelayedSocket));
    RelayRoute route;
    REQUIRE(ice.relayed_route(kFirstRelayedSocket, route));
    CHECK(ice.relay()->client(relay_at(0U))->dont_fragment() == took);
    CHECK(route.probe_bytes == (took ? kIceHostSlotBytes - kTurnSendIndicationBytes : 0U));
    // 1400 bytes: the wire's datagrams hold 1500 bytes, the indication around it 40 and its padding.
    u8 probe[kIceHostSlotBytes] = {};
    probe[0] = 0x41U;
    const auto send = [&](u32 socket, const Endpoint& to, usize size)
    {
        return ice.probe(socket, to, ConstSpan<u8>(probe, size), Ecn::NotEct, wire->clock.now);
    };
    const usize to_b = wire->to_peer[0];
    CHECK(send(kFirstRelayedSocket, peer, 1400U) == (took ? RelayWrap::Sent : RelayWrap::Dropped));
    CHECK(ice.counters().relayed_probes == (took ? 1U : 0U));
    CHECK(ice.counters().relayed_indicated == 0U);
    wire->tick(); // queued on socket 0 at this turn, the server reads it at the next
    wire->tick();
    CHECK(wire->to_peer[0] == to_b + (took ? 1U : 0U));
    CHECK(wire->to_peer_df == (took ? 1U : 0U));
    if (!took)
    {
        return;
    }
    CHECK(wire->to_peer_bytes == 1400U);
    // One byte past what the slot holds, a port of B's no session's pair carries, the set's socket and the absent
    // IPv6 relayed socket: nothing leaves.
    CHECK(send(kFirstRelayedSocket, peer, route.probe_bytes + 1U) == RelayWrap::Dropped);
    const Endpoint other{peer.address, static_cast<crd::u16>(peer.port + 1U)};
    CHECK(send(kFirstRelayedSocket, other, 1400U) == RelayWrap::Dropped);
    CHECK(send(0U, peer, 1400U) == RelayWrap::Dropped);
    CHECK(send(kFirstRelayedSocket + 1U, peer, 1400U) == RelayWrap::Dropped);
    CHECK(ice.counters().relayed_probes == 1U);
    // Once the channel is bound a probe is still a Send indication carrying DONT-FRAGMENT, never ChannelData.
    REQUIRE(wire->run(1U * kSecond,
                      [&]
                      {
                          u64 until = 0U;
                          return ice.relay()->channel(0U, peer, wire->clock.now, until) != 0U;
                      }));
    CHECK(send(kFirstRelayedSocket, peer, 1300U) == RelayWrap::Sent);
    wire->tick();
    wire->tick();
    CHECK(wire->to_peer_df == 2U);
    CHECK(wire->to_peer_bytes == 1300U);
    // The session ends: its pair is no route, so no probe leaves.
    ice.remove(0U);
    CHECK(send(kFirstRelayedSocket, peer, 1300U) == RelayWrap::Dropped);
    CHECK(ice.counters().relayed_probes == 2U);
}

TEST_CASE("ICE host: a Packet Too Big report from an allocation's server quoting its channel's ChannelData or a Send "
          "indication is the relayed socket's, toward the peer the quote names",
          "[net][ice-host][net-reach][ice-relay][relayed-quic]")
{
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    IceHost& ice = *wire->a_ice;
    const Endpoint peer = wire->b_locals[0];
    crd::u16 channel = 0U;
    REQUIRE(wire->run(1U * kSecond,
                      [&]
                      {
                          u64 until = 0U;
                          channel = ice.relay()->channel(0U, peer, wire->clock.now, until);
                          return channel != 0U;
                      }));
    // The limit QUIC hears is the largest probe whose Send indication carrying DONT-FRAGMENT toward an IPv4 peer fits
    // the report's (20 + 12 + 4 + 4 bytes around DATA, padded to 4 bytes; no FINGERPRINT here), not the IPv6 worst
    // case's.
    const auto room = [](u32 limit)
    {
        return (limit - 40U) & ~3U;
    };
    // ChannelData of the bound channel, quoted cut after 40 of its 1300 bytes.
    Datagram quote;
    quote.size = kRelayHeaderBytes + 40U;
    quote.bytes[0] = static_cast<u8>(channel >> 8U);
    quote.bytes[1] = static_cast<u8>(channel & 0xFFU);
    quote.bytes[2] = static_cast<u8>(1300U >> 8U);
    quote.bytes[3] = static_cast<u8>(1300U & 0xFFU);
    quote.bytes[kRelayHeaderBytes] = 0x41U;
    const auto report = [&](const Datagram& quoted, const Endpoint& from, u32 limit)
    {
        wire->a_sockets[0].deliver(quoted, from, Ecn::NotEct, limit);
        wire->tick();
    };
    report(quote, turn_at(), 1280U);
    CHECK(wire->quic.too_big == 1U);
    CHECK(wire->quic.last_socket == kFirstRelayedSocket);
    CHECK(wire->quic.last_peer == peer);
    CHECK(wire->quic.last_quote == 40U);
    CHECK(wire->quic.last_limit == room(1280U));
    CHECK(wire->a_loop->counters().relayed_too_big == 1U);

    // A Send indication to B, cut inside its DATA.
    u8 bytes[256] = {};
    StunWriter writer(Span<u8>(bytes), iana::kStunMethodSend, StunClass::Indication, StunId{});
    u8 data[64] = {0x41U};
    static_cast<void>(writer.add_address(iana::kStunAttributeXorPeerAddress, peer, true));
    static_cast<void>(writer.add(iana::kStunAttributeData, ConstSpan<u8>(data)));
    REQUIRE(writer.ok());
    Datagram indication;
    indication.size = 20U + 12U + 4U + 10U;
    std::memcpy(indication.bytes, writer.bytes().data(), indication.size);
    report(indication, turn_at(), 1300U);
    CHECK(wire->quic.too_big == 2U);
    CHECK(wire->quic.last_socket == kFirstRelayedSocket);
    CHECK(wire->quic.last_peer == peer);
    CHECK(wire->quic.last_quote == 10U);
    CHECK(wire->quic.last_limit == room(1300U));

    // As they came: a channel the allocation does not hold, a quote cut inside XOR-PEER-ADDRESS, a Send indication to
    // an IPv6 peer (the allocation holds no IPv6 relayed address), another sender than the server, and a limit at or
    // under what a Send indication puts around a datagram.
    Datagram unbound = quote;
    unbound.bytes[1] = static_cast<u8>(unbound.bytes[1] + 1U);
    Datagram cut = indication;
    cut.size = 20U + 8U;
    RelayRoute v6_route;
    REQUIRE_FALSE(ice.relayed_route(kFirstRelayedSocket + 1U, v6_route));
    StunWriter v6_writer(Span<u8>(bytes), iana::kStunMethodSend, StunClass::Indication, StunId{});
    Endpoint v6_peer;
    v6_peer.address = IpAddress::v6_loopback();
    v6_peer.port = peer.port;
    static_cast<void>(v6_writer.add_address(iana::kStunAttributeXorPeerAddress, v6_peer, true));
    static_cast<void>(v6_writer.add(iana::kStunAttributeData, ConstSpan<u8>(data)));
    REQUIRE(v6_writer.ok());
    Datagram v6;
    v6.size = 20U + 24U + 4U + 10U;
    std::memcpy(v6.bytes, v6_writer.bytes().data(), v6.size);
    const auto as_came = [&](const Datagram& quoted, const Endpoint& from, u32 limit)
    {
        report(quoted, from, limit);
        CHECK(wire->quic.last_socket == 0U);
        CHECK(wire->quic.last_peer == from);
        CHECK(wire->quic.last_limit == limit);
    };
    as_came(unbound, turn_at(), 1280U);
    as_came(cut, turn_at(), 1280U);
    as_came(v6, turn_at(), 1280U);
    as_came(quote, peer, 1280U);
    as_came(quote, turn_at(), 43U); // under 4 bytes of room
    as_came(quote, turn_at(), 40U);
    CHECK(wire->quic.too_big == 8U);
    CHECK(wire->a_loop->counters().relayed_too_big == 2U);
    CHECK(wire->a_loop->counters().foreign == 0U);
}

TEST_CASE("ICE host: a session removed from a shared allocation is no route to its peer, from a hint found before or "
          "afresh, while the other session checks and once it settled, though the server still holds the channel",
          "[net][ice-host][net-reach][ice-relay][relayed-quic]")
{
    // Two sessions on A's one allocation, toward B's two addresses; nothing guards A's connections by consent, so
    // wrap() is all that stands between a connection's datagram and the relay (QuicHost::queue_relayed).
    auto wire = std::make_unique<RelayWire>();
    wire->add(0U, false);
    wire->complete(0U);
    wire->add(1U, false, 1U);
    wire->complete(1U);
    IceHost& ice = *wire->a_ice;
    const Endpoint gone = wire->b_locals[0];
    const Endpoint kept = wire->b_locals[1];
    const u32 relayed = static_cast<u32>(ice.socket_of(relay_at(0U)));
    REQUIRE(relayed == kFirstRelayedSocket);
    REQUIRE(wire->run(1U * kSecond,
                      [&]
                      {
                          u64 until = 0U;
                          return ice.relay()->channel(0U, gone, wire->clock.now, until) != 0U &&
                                 ice.relay()->channel(0U, kept, wire->clock.now, until) != 0U;
                      }));
    u8 bytes[kRelayHeaderBytes + 64U] = {};
    RelayRoute out;
    RelayHint gone_hint;
    RelayHint kept_hint;
    REQUIRE(ice.wrap(relayed, gone, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, gone_hint, out) ==
            RelayWrap::Wrapped);
    REQUIRE(ice.wrap(relayed, kept, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, kept_hint, out) ==
            RelayWrap::Wrapped);

    // Session 0 is removed while session 1 has not settled (the relay keeps every permission for its checks): its
    // channel stays bound at the server for ten minutes and its address permitted, yet nothing goes to its peer.
    ice.remove(0U);
    u64 until = 0U;
    CHECK(ice.relay()->client(relay_at(0U))->channel(gone, wire->clock.now, until) != 0U);
    CHECK(ice.relay()->permission(relay_at(0U), gone.address) == IcePermission::Granted);
    CHECK(ice.relay()->channel(0U, gone, wire->clock.now, until) == 0U);
    CHECK(ice.wrap(relayed, gone, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, gone_hint, out) == RelayWrap::Dropped);
    RelayHint fresh;
    CHECK(ice.wrap(relayed, gone, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, fresh, out) == RelayWrap::Dropped);
    CHECK(ice.wrap(relayed, kept, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, kept_hint, out) == RelayWrap::Wrapped);
    CHECK(ice.counters().relayed_indicated == 0U);
    wire->tick();
    wire->tick();
    const usize to_gone = wire->to_peer[0];
    const usize to_kept = wire->to_peer[1];

    // Once session 1 settled the relay forgets the leaver's permission too; its peer is still no route.
    REQUIRE(wire->run(4U * kSecond, [] { return false; }) == false);
    CHECK(ice.relay()->permission(relay_at(0U), gone.address) == IcePermission::Absent);
    RelayHint settled;
    CHECK(ice.wrap(relayed, gone, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, settled, out) == RelayWrap::Dropped);
    CHECK(ice.wrap(relayed, kept, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, kept_hint, out) == RelayWrap::Wrapped);
    CHECK(ice.counters().relayed_dropped == 3U);
    // Session 1's consent goes on (a request each 4 to 6 s), and nothing to B's first address.
    CHECK(wire->run(7U * kSecond, [&] { return wire->to_peer[1] > to_kept; }));
    CHECK(wire->to_peer[0] == to_gone);
    CHECK(wire->as[1].agent->state() == IceState::Completed);
}

TEST_CASE("ICE host: a TURN server over a stream carries the allocation on a connection of its own from the base, "
          "through which a session behind a firewall completes and channel data keeps consent both ways past 40 s, "
          "never over UDP",
          "[net][ice-host][net-reach][ice-relay][turn-stream]")
{
    auto wire = std::make_unique<RelayWire>(1U, false, true);
    REQUIRE(wire->a_ice->ready());
    wire->add(0U);
    wire->complete(0U);
    REQUIRE(wire->run(40U * kSecond, [] { return false; }) == false);
    CHECK(wire->as[0].agent->state() == IceState::Completed);
    CHECK(wire->bs[0].agent->state() == IceState::Completed);
    CHECK(wire->a_events.failed[0] == 0U);
    CHECK(wire->b.events.failed[0] == 0U);
    // One connection, from the base's address (RFC 8445 section 5.1.1.1), whose mapping is the relayed candidate's
    // related address.
    CHECK(wire->stream_accepts == 1U);
    CHECK(wire->a_streams.last_from == wire->a_local.address);
    CHECK(wire->related[0] == wire->a_local);
    CHECK(wire->server->allocations() == 1U);
    // Consent both ways as ChannelData through the connection (at most 6 s apart, each answered), none over UDP, and
    // the datagram socket names no channel data at all.
    CHECK(wire->stream_channel_from_a >= 12U);
    CHECK(wire->stream_channel_to_a >= 12U);
    CHECK(wire->channel_from_a == 0U);
    CHECK(wire->a_loop->counters().channel_data == 0U);
    CHECK(wire->a_ice->channel_sockets() == 0U);
    const IceHostCounters& counters = wire->a_ice->counters();
    CHECK(counters.streams_opened == 1U);
    CHECK(counters.streams_ended == 0U);
    CHECK(counters.stream_dropped == 0U);
    CHECK(counters.relayed_received >= 12U);
    CHECK(counters.relayed_sent >= 12U);
    CHECK(counters.relayed_unrouted == 0U);
    CHECK(counters.turn_received >= wire->stream_to_a);
    CHECK(wire->quic.seen == 0U);
    CHECK(wire->a_loop->counters().foreign == 0U);
    // While it stands the loop's wait takes the stream set's handle after the watch's place (none here).
    crd::u64 standing[kMaxWaitAlso] = {};
    CHECK(wire->a_ice->wait_handles(Span<crd::u64>(standing)) == 2U);
    CHECK(standing[0] == kNoWaitHandle);
    CHECK(standing[1] == wire->a_streams.wait_handle());

    // Both sessions removed: the delete goes through the connection, which the relay then ends with a FIN; nothing
    // is told back, and the host's turns stop looking at the stream set.
    wire->a_ice->remove(0U);
    wire->b.ice.remove(0U);
    REQUIRE(wire->run(5U * kSecond, [&] { return wire->stream_fins_from_a == 1U; }));
    CHECK(wire->server->allocations() == 0U);
    CHECK(wire->server->counters().ended == 1U);
    CHECK(wire->stream_resets_from_a == 0U);
    CHECK(wire->a_ice->counters().streams_ended == 0U);
    crd::u64 handles[kMaxWaitAlso] = {};
    CHECK(wire->a_ice->wait_handles(Span<crd::u64>(handles)) == 0U);
}

TEST_CASE("ICE host: a relayed socket's datagram on a stream allocation is ChannelData through its connection, padded, "
          "never the datagram socket; a full connection drops it whole; a write that fails ends the connection at "
          "the turn's end with no new one between; no datagram socket's Packet Too Big report names its route",
          "[net][ice-host][net-reach][ice-relay][turn-stream][relayed-quic]")
{
    auto wire = std::make_unique<RelayWire>(1U, false, true);
    wire->add(0U, false);
    wire->complete(0U);
    IceHost& ice = *wire->a_ice;
    const Endpoint peer = wire->b_locals[0];
    const crd::isize found = ice.socket_of(relay_at(0U));
    REQUIRE(found == static_cast<crd::isize>(kFirstRelayedSocket));
    const auto relayed = static_cast<u32>(found);
    crd::u16 channel = 0U;
    REQUIRE(wire->run(1U * kSecond,
                      [&]
                      {
                          u64 until = 0U;
                          channel = ice.relay()->channel(0U, peer, wire->clock.now, until);
                          return channel != 0U;
                      }));
    // The route names the stream: the datagram socket under it neither carries nor holds back what is sent there.
    RelayRoute route;
    REQUIRE(ice.relayed_route(relayed, route));
    CHECK(route.stream);
    CHECK(route.socket == 0U);

    // A 61-byte datagram: Sent through the connection, padded to 68 bytes with its header, whether the route is
    // found or the hint holds it; nothing leaves the datagram socket.
    u8 bytes[kRelayHeaderBytes + 1200U] = {};
    RelayHint hint;
    RelayRoute out;
    const usize to_peer = wire->to_peer[0];
    const usize from_a = wire->stream_channel_from_a;
    const usize sent = wire->a_sockets[0].sent_count;
    for (u32 round = 0U; round < 2U; ++round)
    {
        std::memset(bytes + kRelayHeaderBytes, 0x41 + static_cast<int>(round), 61U);
        CHECK(ice.wrap(relayed, peer, Span<u8>(bytes, kRelayHeaderBytes + 61U), Ecn::NotEct, wire->clock.now, hint,
                       out) == RelayWrap::Sent);
        CHECK(hint.route.stream);
        CHECK(hint.channel == channel);
    }
    CHECK(wire->a_sockets[0].sent_count == sent);
    CHECK(ice.counters().relayed_streamed == 2U);
    CHECK(ice.counters().relayed_wrapped == 0U);
    wire->tick();
    CHECK(wire->stream_channel_from_a == from_a + 2U);
    CHECK(wire->to_peer[0] == to_peer + 2U);
    CHECK(wire->to_peer_bytes == 61U);

    // Its server's leg is the connection: a report on the base's datagram socket from the server quoting ChannelData of
    // that channel names no relayed socket.
    u8 quote[kRelayHeaderBytes + 40U] = {};
    quote[0] = static_cast<u8>(channel >> 8U);
    quote[1] = static_cast<u8>(channel & 0xFFU);
    quote[2] = static_cast<u8>(1300U >> 8U);
    quote[3] = static_cast<u8>(1300U & 0xFFU);
    quote[kRelayHeaderBytes] = 0x41U;
    ReceivedDatagram report;
    report.storage = Span<u8>(quote);
    report.size = sizeof(quote);
    report.peer = turn_at();
    report.socket = 0U;
    report.too_big = 1280U;
    RelayedDatagram named;
    CHECK(ice.relayed_too_big(report, named) == 0U);
    CHECK(named.bytes.empty());

    // The connection takes nothing more (the server reads none of it): 1200-byte datagrams fill its buffer past the
    // requests' room, then each is dropped whole.
    PipeLink* const link = wire->a_streams.link_of(0U);
    REQUIRE(link != nullptr);
    link->to_server.limit = link->to_server.size;
    u32 taken = 0U;
    u64 dropped = ice.counters().relayed_dropped;
    while (ice.wrap(relayed, peer, Span<u8>(bytes), Ecn::NotEct, wire->clock.now, hint, out) == RelayWrap::Sent)
    {
        ++taken;
        REQUIRE(taken < 64U);
    }
    const TurnStreamConfig buffers;
    const u32 room = buffers.send_bytes - (buffers.requests * static_cast<u32>(kTurnRequestBytes));
    CHECK(taken == room / static_cast<u32>(kRelayHeaderBytes + 1200U));
    CHECK(ice.counters().relayed_dropped == dropped + 1U);
    CHECK(ice.counters().streams_ended == 0U);

    // Once the server reads again, what the connection held is written as room comes and relayed whole.
    const usize relayed_before = wire->to_peer[0];
    link->to_server.limit = kPipeBytes;
    REQUIRE(wire->run(1U * kSecond, [&] { return wire->to_peer[0] >= relayed_before + taken; }));
    CHECK(wire->to_peer_bytes == 1200U);

    // A write the socket fails ends the connection inside the send: dropped, and so is the next, with no new
    // connection made, not even for what the relay sends before it hears of the end (the delete of a session removed
    // then); the end reaches the relay at the next turn, at once, and the selected relayed pair fails.
    const bool removed = GENERATE(false, true);
    INFO("removed between " << removed);
    link->client.write_error = SocketError::Reset;
    std::memset(bytes, 0, sizeof(bytes));
    RelayHint fresh;
    dropped = ice.counters().relayed_dropped;
    CHECK(ice.wrap(relayed, peer, Span<u8>(bytes, kRelayHeaderBytes + 61U), Ecn::NotEct, wire->clock.now, fresh, out) ==
          RelayWrap::Dropped);
    CHECK(ice.wrap(relayed, peer, Span<u8>(bytes, kRelayHeaderBytes + 61U), Ecn::NotEct, wire->clock.now, fresh, out) ==
          RelayWrap::Dropped);
    CHECK(ice.counters().relayed_dropped == dropped + 2U);
    CHECK(ice.counters().streams_ended == 0U);
    // The end found inside the send asks for the next turn at once, whose look tells it.
    CHECK(ice.on_timers(wire->clock.now) == wire->clock.now);
    CHECK(ice.counters().streams_ended == 0U);
    if (removed)
    {
        const u64 before = ice.counters().stream_dropped;
        ice.remove(0U);
        CHECK(ice.counters().stream_dropped > before);
        wire->tick();
        CHECK(ice.counters().streams_ended == 1U);
        REQUIRE(wire->run(1U * kSecond, [] { return false; }) == false);
    }
    else
    {
        wire->tick();
        CHECK(ice.counters().streams_ended == 1U);
        REQUIRE(wire->run(1U * kSecond, [&] { return wire->as[0].agent->state() != IceState::Completed; }));
        CHECK(wire->as[0].agent->state() == IceState::Failed);
    }
    CHECK(wire->stream_accepts == 1U);
    CHECK(ice.counters().streams_opened == 1U);
    CHECK(ice.counters().streams_ended == 1U);
}

TEST_CASE("ICE host: a stream connection the server ends under a selected relayed pair ends its allocation, told to "
          "the relay at that turn, and the session fails; a FIN and a reset alike",
          "[net][ice-host][net-reach][ice-relay][turn-stream]")
{
    const bool reset = GENERATE(false, true);
    INFO("reset " << reset);
    auto wire = std::make_unique<RelayWire>(1U, false, true);
    wire->add(0U);
    wire->complete(0U);
    REQUIRE(wire->stream_accepts == 1U);
    wire->end_stream_end(0U, reset);
    REQUIRE(wire->run(1U * kSecond, [&] { return wire->as[0].agent->state() != IceState::Completed; }));
    CHECK(wire->as[0].agent->state() == IceState::Failed);
    CHECK(wire->a_ice->counters().streams_ended == 1U);
    CHECK(wire->a_ice->counters().stream_dropped == 0U);
    // The relayed candidate was lost: its relayed socket names nothing any more, and no new connection was made.
    CHECK(wire->a_ice->socket_of(relay_at(0U)) < 0);
    CHECK(wire->stream_accepts == 1U);
}

TEST_CASE("ICE host: a stream connection that cannot be made ends its allocation at the turn's end, the session "
          "gathering on, and a new connection is made for the next Allocate",
          "[net][ice-host][net-reach][ice-relay][turn-stream]")
{
    auto wire = std::make_unique<RelayWire>(1U, false, true);
    wire->pipes.connect_error = SocketError::Refused;
    wire->add(0U);
    REQUIRE(wire->run(2U * kSecond, [&] { return wire->a_events.gathered[0] != 0U; }));
    const IceHostCounters& counters = wire->a_ice->counters();
    CHECK(counters.streams_opened == 0U);
    CHECK(counters.streams_ended >= 1U);
    CHECK(wire->stream_accepts == 0U);
    CHECK(wire->relayed_signals[0] == 0U);
    // The failed connect was told once, and nothing retries it while no user waits for the allocation.
    REQUIRE(wire->run(1U * kSecond, [] { return false; }) == false);
    CHECK(counters.streams_ended == 1U);
    // Connections are made again: a session joining has the allocation made anew on a new connection.
    wire->pipes.connect_error = SocketError::None;
    wire->add(1U);
    REQUIRE(wire->run(2U * kSecond, [&] { return wire->relayed_signals[1] != 0U; }));
    CHECK(counters.streams_opened == 1U);
    CHECK(counters.streams_ended == 1U);
    CHECK(wire->stream_accepts == 1U);
    CHECK(wire->server->allocations() == 1U);
}

TEST_CASE("ICE host: with TURN servers a full agent keeping its permits elsewhere is refused, a lite or failed one is "
          "served without the relay, and a relay that cannot be made or holds a stream server without a stream set "
          "leaves the host not ready",
          "[net][ice-host][net-reach][ice-relay]")
{
    auto wire = std::make_unique<RelayWire>();
    Session elsewhere;
    RelayWire::make(elsewhere, IceRole::Controlling, 7U, nullptr);
    IceGathered host;
    host.address = wire->a_local;
    host.base = wire->a_local;
    CHECK(wire->a_ice->add(IceSession{elsewhere.agent.get(), nullptr}, ConstSpan<IceGathered>(&host, 1U)) == -1);
    Session lite;
    RelayWire::make(lite, IceRole::Controlled, 8U, nullptr, true);
    const isize index = wire->a_ice->add(IceSession{lite.agent.get(), nullptr}, ConstSpan<IceGathered>(&host, 1U));
    REQUIRE(index == 0);
    REQUIRE(wire->run(2U * kSecond, [] { return false; }) == false);
    CHECK_FALSE(wire->a_ice->relay()->done(0U)); // never a user: no Allocate made for it
    CHECK(wire->server->counters().allocated == 0U);
    CHECK(wire->a_events.gathered[0] == 0U);
    wire->a_ice->remove(0U);
    // An agent that already failed (no pair: section 6.1.3's end of both candidate lists) is served without the relay.
    Session failed;
    RelayWire::make(failed, IceRole::Controlling, 10U, wire->a_ice->permits());
    REQUIRE(failed.agent->set_remote_credentials(text("abcd"), text("0123456789012345678901")));
    failed.agent->end_of_local_candidates();
    failed.agent->end_of_remote_candidates();
    u8 out[512] = {};
    static_cast<void>(failed.agent->poll(wire->clock.now, Span<u8>(out)));
    REQUIRE(failed.agent->state() == IceState::Failed);
    REQUIRE(wire->a_ice->add(IceSession{failed.agent.get(), nullptr}, ConstSpan<IceGathered>()) == 0);
    REQUIRE(wire->run(2U * kSecond, [] { return false; }) == false);
    CHECK_FALSE(wire->a_ice->relay()->done(0U));
    CHECK(wire->server->counters().allocated == 0U);
    wire->a_ice->remove(0U);
    // More servers than a relay takes.
    auto refused = std::make_unique<RelayWire>(kIceMaxServers + 1U);
    CHECK_FALSE(refused->a_ice->ready());
    // A server over a stream with no stream set to carry its connections (S89 decision 8); with one, it is served.
    auto streamed = std::make_unique<RelayWire>(1U, false, true, false);
    CHECK_FALSE(streamed->a_ice->ready());
    auto carried = std::make_unique<RelayWire>(1U, false, true);
    CHECK(carried->a_ice->ready());
}

#if CRD_OS_LINUX && !CRD_OS_ANDROID

// A host on one real UDP socket: its I/O loop, the ICE host sharing the socket on the loop's clock, and that clock.
struct RealIce
{
    RealIce(const SocketSet& sockets, const IceHostConfig& config)
        : routes(allocator, 4U), buckets(allocator, HandshakeRules{}),
          ingress(IngressConfig{}, routes, buckets, nullptr, nullptr),
          ice(allocator, sockets, events, on_clock(config, clock)),
          loop(allocator, sockets, clock, ingress, quic, Host::loop_config(sockets.size()), &ice)
    {
        REQUIRE(ice.ready());
        REQUIRE(loop.ready());
    }

    // `config` on `clock`, which a host with TURN servers requires.
    static IceHostConfig on_clock(IceHostConfig config, const HostClock& clock)
    {
        config.clock = &clock;
        return config;
    }

    CountingAllocator allocator;
    ConnectionIdTable routes;
    HandshakeBuckets buckets;
    Ingress ingress;
    QuicCount quic;
    HostClock clock;
    Events events;
    IceHost ice;
    IoLoop loop;
};

// One host candidate on `address`, its socket bound to it.
IceGathered bound_host(const char* address, UdpSocket& socket)
{
    IceGathered host;
    REQUIRE(parse_address(address, host.address.address));
    host.base = host.address;
    REQUIRE(ice_open_sockets(Span<IceGathered>(&host, 1U), UdpOptions{}, Span<UdpSocket>(&socket, 1U)) == 1U);
    return host;
}

// Each host's candidates of `session` to the other's agent, then both sides' ends.
void exchange(RealIce& a, IceAgent& a_agent, RealIce& b, IceAgent& b_agent)
{
    for (const Events::Signal& signal : a.events.signals)
    {
        REQUIRE(b_agent.add_remote(signal.candidate));
    }
    for (const Events::Signal& signal : b.events.signals)
    {
        REQUIRE(a_agent.add_remote(signal.candidate));
    }
    a.events.signals.clear();
    b.events.signals.clear();
    for (IceAgent* agent : {&a_agent, &b_agent})
    {
        agent->end_of_local_candidates();
        agent->end_of_remote_candidates();
    }
}

TEST_CASE("ICE host: the kernel's notice that a base's address left, or its link, fails the session on it, and once "
          "the address returns a restart completes over the same socket",
          "[.netns][net][ice][ice-host][net-reach][host-watch]")
{
    sh_cleanup("ip link del ice0 2>/dev/null");
    sh_cleanup("ip link del ice1 2>/dev/null");
    sh("ip link set lo up"); // the two hosts' addresses are local: their datagrams cross the loopback
    // veth pairs, as every lane's kernel has them: a peer taken down takes its end's carrier.
    sh("ip link add ice0 type veth peer name ice0p");
    sh("ip link add ice1 type veth peer name ice1p");
    sh("ip addr add 10.74.0.2/24 dev ice0");
    sh("ip addr add 10.74.1.2/24 dev ice1");
    for (const char* up :
         {"ip link set ice0 up", "ip link set ice0p up", "ip link set ice1 up", "ip link set ice1p up"})
    {
        sh(up);
    }

    // The agents, both generations, before the hosts: a host outlives none of its sessions.
    IceConfig controlling;
    IceConfig controlled;
    controlled.role = IceRole::Controlled;
    IceAgent a_agent(controlling);
    IceAgent b_agent(controlled);
    IceAgent a_next(controlling);
    IceAgent b_next(controlled);
    REQUIRE(a_agent.set_remote_credentials(b_agent.local_ufrag(), b_agent.local_password()));
    REQUIRE(b_agent.set_remote_credentials(a_agent.local_ufrag(), a_agent.local_password()));
    REQUIRE(a_next.set_remote_credentials(b_next.local_ufrag(), b_next.local_password()));
    REQUIRE(b_next.set_remote_credentials(a_next.local_ufrag(), a_next.local_password()));
    UdpSocket a_socket;
    UdpSocket b_socket;
    const IceGathered a_host = bound_host("10.74.0.2", a_socket);
    const IceGathered b_host = bound_host("10.74.1.2", b_socket);
    HostAddressWatch watch;
    REQUIRE(watch.watching());
    IceHostConfig watched;
    watched.watch = &watch;
    auto a = std::make_unique<RealIce>(SocketSet(a_socket), watched);
    auto b = std::make_unique<RealIce>(SocketSet(b_socket), IceHostConfig{});
    // Both loops turn and wait a millisecond at most, A's wait ending at the watch's notice too (IoLoop::wait).
    const auto serve = [&](auto done, u64 seconds)
    {
        const u64 end = a->clock.monotonic_ns() + seconds * kSecond;
        while (!done())
        {
            if (a->clock.monotonic_ns() >= end)
            {
                return false;
            }
            const u64 a_next_ns = a->loop.poll();
            const u64 b_next_ns = b->loop.poll();
            const u64 soon = a->clock.monotonic_ns() + kMs;
            a->loop.wait((a_next_ns < soon) ? a_next_ns : soon);
            b->loop.wait((b_next_ns < soon) ? b_next_ns : soon);
        }
        return true;
    };

    REQUIRE(a->ice.add(IceSession{&a_agent, nullptr}, ConstSpan<IceGathered>(&a_host, 1U)) == 0);
    REQUIRE(b->ice.add(IceSession{&b_agent, nullptr}, ConstSpan<IceGathered>(&b_host, 1U)) == 0);
    exchange(*a, a_agent, *b, b_agent);
    REQUIRE(
        serve([&] { return a_agent.state() == IceState::Completed && b_agent.state() == IceState::Completed; }, 10U));
    CHECK(watch.counters().reads >= 1U);
    CHECK(a->ice.counters().bases_lost == 0U);

    // The address leaves: the kernel's notice wakes A's wait, the read loses the base, and the session fails.
    const u64 notices = watch.counters().notices;
    sh("ip addr del 10.74.0.2/24 dev ice0");
    REQUIRE(serve([&] { return a_agent.state() == IceState::Failed; }, 5U));
    CHECK(a_agent.failure() == IceFailure::BaseLost);
    CHECK(a->events.failed[0] == 1U);
    CHECK(a->ice.base_lost(0U));
    CHECK(watch.counters().notices > notices);
    CHECK(watch.deadline_ns() == kNeverNs); // watched: no read on time alone

    // It returns: the base is restored, its socket still bound to it, and the next generation completes over it.
    sh("ip addr add 10.74.0.2/24 dev ice0");
    REQUIRE(serve([&] { return !a->ice.base_lost(0U); }, 5U));
    CHECK(a->ice.counters().bases_restored == 1U);
    CHECK(a_socket.local_endpoint() == a_host.address);
    REQUIRE(a->ice.restart(0U, IceSession{&a_next, nullptr}, ConstSpan<IceGathered>(&a_host, 1U)) == 1);
    REQUIRE(b->ice.restart(0U, IceSession{&b_next, nullptr}, ConstSpan<IceGathered>(&b_host, 1U)) == 1);
    exchange(*a, a_next, *b, b_next);
    REQUIRE(serve([&] { return a_next.state() == IceState::Completed && b_next.state() == IceState::Completed; }, 10U));
    Endpoint base;
    Endpoint remote;
    REQUIRE(a_next.selected(base, remote));
    CHECK(base == a_host.address);
    CHECK(remote == b_host.address);

    // The link's carrier lost (its peer down), the address still configured: the host cannot send from it, so the
    // base is lost at once and the session fails for a restart over another interface (S84 decision 4); the carrier
    // back, the base is restored.
    sh("ip link set ice0p down");
    REQUIRE(serve([&] { return a_next.state() == IceState::Failed; }, 5U));
    CHECK(a_next.failure() == IceFailure::BaseLost);
    CHECK(a->ice.counters().bases_lost == 2U);
    sh("ip link set ice0p up");
    REQUIRE(serve([&] { return !a->ice.base_lost(0U); }, 5U));
    CHECK(a->ice.counters().bases_restored == 2U);
    b->ice.remove(0U);
    sh("ip link del ice0");
    sh("ip link del ice1");
}

// A network namespace of the case's own, entered by the calling thread (whose commands' processes inherit it) for the
// guard's life, then left for the one it came from.
class OwnNamespace
{
public:
    OwnNamespace() : m_home(::open("/proc/thread-self/ns/net", O_RDONLY | O_CLOEXEC))
    {
        REQUIRE(m_home >= 0);
        REQUIRE(::unshare(CLONE_NEWNET) == 0);
    }
    ~OwnNamespace()
    {
        CHECK(::setns(m_home, CLONE_NEWNET) == 0);
        ::close(m_home);
    }
    OwnNamespace(const OwnNamespace&) = delete;
    OwnNamespace& operator=(const OwnNamespace&) = delete;

private:
    int m_home;
};

TEST_CASE("ICE host: the kernel's notice of an address added opens a free slot for it, its host candidate trickled to "
          "the session still gathering, which completes over it once the first base's address leaves",
          "[.netns][net][ice][ice-host][net-reach][host-watch][free-slot]")
{
    // A namespace of its own: the host gains every address its namespace holds, and the router fixture's (RouterPath,
    // in the process's namespace) would take the slots.
    const OwnNamespace own;
    sh("ip link set lo up");
    sh("ip link add ice2 type veth peer name ice2p");
    sh("ip link add ice3 type veth peer name ice3p");
    // IPv4 alone: link-local IPv6 addresses would be gained too and take the slots first (RFC 8421 ranks IPv6 first).
    for (const char* step :
         {"ip link set ice2 addrgenmode none", "ip link set ice2p addrgenmode none",
          "ip link set ice3 addrgenmode none", "ip link set ice3p addrgenmode none",
          "ip addr add 10.74.2.2/24 dev ice2", "ip addr add 10.74.3.2/24 dev ice3", "ip link set ice2 up",
          "ip link set ice2p up", "ip link set ice3 up", "ip link set ice3p up"})
    {
        sh(step);
    }

    IceConfig controlling;
    IceConfig controlled;
    controlled.role = IceRole::Controlled;
    IceAgent a_agent(controlling);
    IceAgent b_agent(controlled);
    REQUIRE(a_agent.set_remote_credentials(b_agent.local_ufrag(), b_agent.local_password()));
    REQUIRE(b_agent.set_remote_credentials(a_agent.local_ufrag(), a_agent.local_password()));
    // A: one socket and two free slots, which its UdpSlotOpener opens for the addresses it gains.
    UdpSocket a_sockets[3];
    UdpSocket b_socket;
    const IceGathered a_host = bound_host("10.74.2.2", a_sockets[0]);
    const IceGathered b_host = bound_host("10.74.3.2", b_socket);
    DatagramSocket* const a_set[] = {&a_sockets[0], &a_sockets[1], &a_sockets[2]};
    UdpSlotOpener opener(Span<UdpSocket>(a_sockets), UdpOptions{});
    HostAddressWatch watch;
    REQUIRE(watch.watching());
    IceHostConfig watched;
    watched.watch = &watch;
    watched.slots = &opener;
    auto a = std::make_unique<RealIce>(SocketSet(ConstSpan<DatagramSocket*>(a_set)), watched);
    auto b = std::make_unique<RealIce>(SocketSet(b_socket), IceHostConfig{});
    // Both loops turn, A's wait ending at the watch's notice too, and once `trickle` is set what each host trickled
    // reaches the other (held until then, so that no check runs before the gained base joins).
    bool trickle = false;
    const auto serve = [&](auto done, u64 seconds)
    {
        const u64 end = a->clock.monotonic_ns() + seconds * kSecond;
        while (!done())
        {
            if (a->clock.monotonic_ns() >= end)
            {
                return false;
            }
            const u64 a_next_ns = a->loop.poll();
            const u64 b_next_ns = b->loop.poll();
            for (const Events::Signal& signal : a->events.signals)
            {
                CHECK((!trickle || b_agent.add_remote(signal.candidate)));
            }
            for (const Events::Signal& signal : b->events.signals)
            {
                CHECK((!trickle || a_agent.add_remote(signal.candidate)));
            }
            if (trickle)
            {
                a->events.signals.clear();
                b->events.signals.clear();
            }
            const u64 soon = a->clock.monotonic_ns() + kMs;
            a->loop.wait((a_next_ns < soon) ? a_next_ns : soon);
            b->loop.wait((b_next_ns < soon) ? b_next_ns : soon);
        }
        return true;
    };
    // A's first read gains B's address (the hosts share the namespace) into slot 1, before any session.
    const bool first = serve([&] { return a->ice.counters().slots_opened == 1U; }, 5U);
    INFO("reads " << watch.counters().reads << ", slots failed " << a->ice.counters().slots_failed << ", refused "
                  << a->ice.counters().slots_refused << ", by the loop " << a->loop.counters().sockets_refused);
    REQUIRE(first);
    CHECK(a_sockets[1].local_endpoint().address == b_host.address.address);

    // The session over A's first base alone, its candidates still open, when an address is added to A's interface.
    REQUIRE(a->ice.add(IceSession{&a_agent, nullptr}, ConstSpan<IceGathered>(&a_host, 1U)) == 0);
    REQUIRE(b->ice.add(IceSession{&b_agent, nullptr}, ConstSpan<IceGathered>(&b_host, 1U)) == 0);
    const u64 notices = watch.counters().notices;
    // Another prefix: deleting a prefix's primary address deletes its secondaries too (promote_secondaries is off).
    sh("ip addr add 10.74.4.2/24 dev ice2");
    REQUIRE(serve([&] { return a->ice.counters().slots_opened == 2U; }, 5U));
    CHECK(watch.counters().notices > notices);
    Endpoint gained = a_sockets[2].local_endpoint();
    CHECK(gained.address == IpAddress::v4(10, 74, 4, 2));
    CHECK(a->ice.socket_of(gained) == 2);
    CHECK(a->events.candidates[0] == 2U); // the first base's at add(), then the gained one's
    IceGathered hosts[4];
    CHECK(a->ice.host_candidates(Span<IceGathered>(hosts)) == 3U);

    // The first base's address leaves; then the candidates are exchanged and the session completes over the gained
    // base, the lost one's pairs failing.
    sh("ip addr del 10.74.2.2/24 dev ice2");
    REQUIRE(serve([&] { return a->ice.base_lost(0U); }, 5U));
    trickle = true;
    REQUIRE(serve([&] { return a->events.signals.empty() && b->events.signals.empty(); }, 5U));
    a_agent.end_of_local_candidates();
    a_agent.end_of_remote_candidates();
    b_agent.end_of_local_candidates();
    b_agent.end_of_remote_candidates();
    const bool ended =
        serve([&] { return a_agent.state() != IceState::Running && b_agent.state() != IceState::Running; }, 10U);
    INFO("A sent " << a->ice.counters().sent << ", dropped " << a->ice.counters().send_dropped << ", received "
                   << a->ice.counters().received << ", unmatched " << a->ice.counters().unmatched << "; B sent "
                   << b->ice.counters().sent << ", received " << b->ice.counters().received << ", unmatched "
                   << b->ice.counters().unmatched << "; B's pairs " << b_agent.pair_count());
    REQUIRE(ended);
    REQUIRE(a_agent.state() == IceState::Completed);
    Endpoint base;
    Endpoint remote;
    REQUIRE(a_agent.selected(base, remote));
    CHECK(base == gained);
    CHECK(remote == b_host.address);
    b->ice.remove(0U);
    sh("ip link del ice2");
    sh("ip link del ice3");
}

TEST_CASE("ICE host: a TURN allocation whose base the kernel's notices take away and give back within its lifetime is "
          "resumed by its refresh for a session gathering then, which completes through the same relayed address; "
          "one no session wants then is deleted and made anew",
          "[.netns][net][ice][ice-host][net-reach][host-watch][ice-relay][netns-turn]")
{
    // S91 decision 5 over real sockets: a namespace of the case's own, A's one base on ice6, the TURN server and B on
    // ice7, whose addresses stay.
    const OwnNamespace own;
    for (const char* step :
         {"ip link set lo up", "ip link add ice6 type veth peer name ice6p",
          "ip link add ice7 type veth peer name ice7p", "ip addr add 10.74.6.2/24 dev ice6",
          "ip addr add 10.74.7.2/24 dev ice7", "ip addr add 10.74.7.3/24 dev ice7", "ip link set ice6 up",
          "ip link set ice6p up", "ip link set ice7 up", "ip link set ice7p up"})
    {
        sh(step);
    }
    CountingAllocator turn_allocator;
    HostClock turn_clock;
    const Endpoint listener{IpAddress::v4(10, 74, 7, 2), 0U};
    const IpPrefix peers{IpAddress::v4(10, 74, 0, 0), 16U};
    TurnServerHost turn(turn_allocator, turn_clock, relaying_server(listener, listener.address, peers));
    REQUIRE(turn.ready());
    const TurnServerCounters& served = turn.server().counters();
    const TurnClientConfig entry = first_user_entry(turn.listener(0U));

    // The agents before the hosts (a host outlives its sessions), A's made once its host names its permits.
    std::unique_ptr<IceAgent> a_agents[2];
    std::unique_ptr<IceAgent> b_agents[2];
    UdpSocket a_socket;
    UdpSocket b_socket;
    const IceGathered a_host = bound_host("10.74.6.2", a_socket);
    const IceGathered b_host = bound_host("10.74.7.3", b_socket);
    HostAddressWatch watch;
    REQUIRE(watch.watching());
    IceHostConfig relaying;
    relaying.watch = &watch;
    relaying.relay.servers = ConstSpan<TurnClientConfig>(&entry, 1U);
    auto a = std::make_unique<RealIce>(SocketSet(a_socket), relaying);
    auto b = std::make_unique<RealIce>(SocketSet(b_socket), IceHostConfig{});

    // The application's signalling between the pair of sessions now on: A's relayed candidates alone (it offers no
    // host candidate), its ends once one was told; B's host candidate and its end.
    IceAgent* a_on = nullptr;
    IceAgent* b_on = nullptr;
    usize relayed_told = 0U;
    usize a_ends = 0U;
    Endpoint relayed_last;
    const auto signal = [&]
    {
        for (const Events::Signal& each : a->events.signals)
        {
            a_ends += each.end ? 1U : 0U;
            if (each.end && relayed_told != 0U)
            {
                a_on->end_of_local_candidates();
                b_on->end_of_remote_candidates();
            }
            else if (!each.end)
            {
                CHECK(each.candidate.type == IceCandidateType::Relayed);
                ++relayed_told;
                relayed_last = each.candidate.address;
                CHECK(b_on->add_remote(each.candidate));
            }
        }
        for (const Events::Signal& each : b->events.signals)
        {
            if (each.end)
            {
                b_on->end_of_local_candidates();
                a_on->end_of_remote_candidates();
            }
            else
            {
                CHECK(a_on->add_remote(each.candidate));
            }
        }
        a->events.signals.clear();
        b->events.signals.clear();
    };
    // The server and both loops turn, each loop waiting a millisecond at most, A's wait ending at the watch's notice.
    const auto serve = [&](auto done, u64 seconds)
    {
        const u64 end = a->clock.monotonic_ns() + seconds * kSecond;
        while (!done())
        {
            if (a->clock.monotonic_ns() >= end)
            {
                return false;
            }
            static_cast<void>(turn.poll());
            const u64 a_next_ns = a->loop.poll();
            const u64 b_next_ns = b->loop.poll();
            signal();
            const u64 soon = a->clock.monotonic_ns() + kMs;
            a->loop.wait((a_next_ns < soon) ? a_next_ns : soon);
            b->loop.wait((b_next_ns < soon) ? b_next_ns : soon);
        }
        return true;
    };
    const auto pair = [&](usize index)
    {
        IceConfig controlling;
        controlling.permits = a->ice.permits();
        IceConfig controlled;
        controlled.role = IceRole::Controlled;
        a_agents[index] = std::make_unique<IceAgent>(controlling);
        b_agents[index] = std::make_unique<IceAgent>(controlled);
        a_on = a_agents[index].get();
        b_on = b_agents[index].get();
        REQUIRE(a_on->set_remote_credentials(b_on->local_ufrag(), b_on->local_password()));
        REQUIRE(b_on->set_remote_credentials(a_on->local_ufrag(), a_on->local_password()));
        relayed_told = 0U;
        a_ends = 0U;
        REQUIRE(a->ice.add(IceSession{a_on, nullptr}, ConstSpan<IceGathered>()) == 0);
        REQUIRE(b->ice.add(IceSession{b_on, nullptr}, ConstSpan<IceGathered>(&b_host, 1U)) == 0);
        REQUIRE(b->events.signals.try_push_back(Events::end_of(0U)));
    };
    const auto completes = [&]
    {
        const bool ended =
            serve([&] { return a_on->state() != IceState::Running && b_on->state() != IceState::Running; }, 10U);
        INFO("relayed told " << relayed_told << ", ends " << a_ends << "; server: allocated " << served.allocated
                             << ", answered " << served.answered << ", refused " << served.refused << ", to peer "
                             << served.to_peer << ", to client " << served.to_client << ", no permission "
                             << served.no_permission << ", no allocation " << served.no_allocation << "; A sent "
                             << a->ice.counters().sent << ", dropped " << a->ice.counters().send_dropped
                             << ", received " << a->ice.counters().received << "; B sent " << b->ice.counters().sent
                             << ", received " << b->ice.counters().received << "; B's pairs " << b_on->pair_count()
                             << ", A's pairs " << a_on->pair_count());
        REQUIRE(ended);
        REQUIRE(a_on->state() == IceState::Completed);
        REQUIRE(b_on->state() == IceState::Completed);
        Endpoint base;
        Endpoint remote;
        REQUIRE(a_on->selected(base, remote));
        CHECK(base == relayed_last); // through the relay: A offers nothing else
        CHECK(remote == b_host.address);
    };

    // Session 0 completes through the relay, its channel bound; A's address leaves and the session fails on its lost
    // relayed base, removed on both hosts.
    pair(0U);
    completes();
    const Endpoint relayed = relayed_last;
    const TurnClient* const client = a->ice.relay()->client(relayed);
    REQUIRE(client != nullptr);
    REQUIRE(serve([&] { return client->channel(b_host.address, a->clock.monotonic_ns()) != 0U; }, 5U));
    REQUIRE(served.allocated == 1U);
    const u64 notices = watch.counters().notices;
    sh("ip addr del 10.74.6.2/24 dev ice6");
    REQUIRE(serve([&] { return a_on->state() == IceState::Failed; }, 5U));
    CHECK(a->ice.base_lost(0U));
    CHECK(watch.counters().notices > notices);
    CHECK(a_socket.local_endpoint() == a_host.address); // still bound there, for the address's return
    a->ice.remove(0U);
    b->ice.remove(0U);

    SECTION("a session gathering when it returns: the refresh keeps the relayed address, and the session completes "
            "through it")
    {
        pair(1U);
        REQUIRE(serve([&] { return a_ends == 1U; }, 45U)); // its gathering ended with nothing from the relay
        CHECK(relayed_told == 0U);
        const u64 refused = served.refused;
        sh("ip addr add 10.74.6.2/24 dev ice6");
        completes();
        CHECK(a->ice.counters().bases_restored == 1U);
        CHECK(relayed_told == 1U);
        CHECK(relayed_last == relayed);
        CHECK(served.allocated == 1U); // no Allocate: the server's allocation resumed
        CHECK(served.ended == 0U);
        CHECK(served.refused == refused); // no 437, no stale nonce, no challenge
        CHECK(turn.server().allocations() == 1U);
        CHECK(a->ice.relay()->client(relayed) == client);
    }
    SECTION("no session when it returns: deleted, then made anew for a session joining")
    {
        sh("ip addr add 10.74.6.2/24 dev ice6");
        REQUIRE(serve([&] { return turn.server().allocations() == 0U; }, 5U));
        CHECK(a->ice.counters().bases_restored == 1U);
        CHECK(served.ended == 1U);
        pair(1U);
        completes();
        CHECK(served.allocated == 2U);
        CHECK(turn.server().allocations() == 1U);
    }
    b->ice.remove(0U);
}

#endif

} // namespace
