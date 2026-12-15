// crd-net -- ICE (NET-REACH; contract: docs/design/network-foundation.md#ice). Two agents over a simulated network of
// NATs of every mapping and filtering class (RFC 4787), with loss, duplication, reordering and latency; scripted peers
// for the responses a real one never sends.

#include "turn_fixture.hpp"

#include <crd/containers/fixed_array.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_gather.hpp>
#include <crd/net/ice_relay.hpp>
#include <crd/net/ice_sdp.hpp>
#include <crd/net/register_ids.hpp>
#include <crd/net/stun.hpp>
#include <crd/net/turn.hpp>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstdio>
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

Endpoint endpoint(const char* text)
{
    Endpoint out;
    REQUIRE(parse_endpoint(text, out));
    return out;
}

ConstSpan<u8> text(const char* value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

// RFC 4787's mapping and filtering behaviours: endpoint independent, address dependent, address and port dependent.
enum class Behaviour : u8
{
    Independent,
    Address,
    AddressPort,
};

struct Nat
{
    Behaviour mapping = Behaviour::Independent;
    Behaviour filtering = Behaviour::Independent;
    IpAddress external;
    u64 timeout = 0U; // a mapping idle this long (no outbound datagram) is forgotten; 0: never
    struct Flow
    {
        Endpoint internal;
        Endpoint remote;
        Endpoint external;
        u64 used = 0U;
    };
    FixedArray<Flow, 256> flows;
    u16 next_port = 40000U;

    [[nodiscard]] bool live(const Flow& flow, u64 now) const { return timeout == 0U || now - flow.used < timeout; }

    [[nodiscard]] static bool same(Behaviour behaviour, const Endpoint& a, const Endpoint& b)
    {
        return behaviour == Behaviour::Independent || (behaviour == Behaviour::Address && a.address == b.address) ||
               a == b;
    }

    Endpoint map(const Endpoint& internal, const Endpoint& remote, u64 now = 0U)
    {
        for (usize index = flows.size(); index > 0U; --index)
        {
            if (!live(flows[index - 1U], now))
            {
                flows.swap_remove(index - 1U);
            }
        }
        Endpoint external_endpoint;
        bool mapped = false;
        bool known = false;
        for (const Flow& flow : flows)
        {
            if (flow.internal == internal && same(mapping, flow.remote, remote) && !mapped)
            {
                external_endpoint = flow.external;
                mapped = true;
            }
            known = known || (flow.internal == internal && flow.remote == remote);
        }
        if (!mapped)
        {
            external_endpoint.address = external;
            external_endpoint.port = next_port++;
        }
        if (!known)
        {
            REQUIRE(!flows.full());
            flows.push_back(Flow{internal, remote, external_endpoint, now});
        }
        // RFC 4787 REQ-6: outbound traffic refreshes the mapping, and so every flow through it.
        for (Flow& flow : flows)
        {
            flow.used = (flow.internal == internal && flow.external == external_endpoint) ? now : flow.used;
        }
        return external_endpoint;
    }

    bool inbound(const Endpoint& to, const Endpoint& from, Endpoint& internal, u64 now = 0U) const
    {
        for (const Flow& flow : flows)
        {
            if (flow.external == to && same(filtering, flow.remote, from) && live(flow, now))
            {
                internal = flow.internal;
                return true;
            }
        }
        return false;
    }
};

// The TURN server between the sides (S85), on the public side of every NAT, and its relayed addresses: 192.0.2.21,
// from port 49152 by relay ID.
Endpoint turn_server()
{
    return endpoint("192.0.2.20:3478");
}

Endpoint relayed_at(u32 relay)
{
    Endpoint out = endpoint("192.0.2.21:49152");
    out.port = static_cast<u16>(out.port + relay);
    return out;
}

class LabRelays final : public TurnRelays
{
public:
    bool open(AddressFamily family, TurnPorts ports, TurnRelay& out, TurnRelay& pair) noexcept override
    {
        static_cast<void>(ports);
        static_cast<void>(pair);
        if (family != AddressFamily::V4 && !v6)
        {
            return false;
        }
        out.id = next++;
        out.endpoint = relayed_at(out.id);
        if (family == AddressFamily::V6)
        {
            out.endpoint.address = endpoint("[2001:db8::21]:1").address;
        }
        return true;
    }

    void close(u32 relay) noexcept override
    {
        static_cast<void>(relay);
        ++closed;
    }

    u32 next = 0U;
    u32 closed = 0U;
    bool v6 = false; // IPv6 relays too, at 2001:db8::21 (no route in Net: for the pump's cases)
};

struct Net;

// What the TURN server sends, onto the wire.
class TurnLink final : public TurnServerOutput
{
public:
    void to_client(u16 listener, const Endpoint& client, ConstSpan<u8> bytes, Ecn ecn) noexcept override;
    void to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn ecn, bool dont_fragment) noexcept override;

    Net* net = nullptr;
};

// What a side's IceRelay sends to the TURN server, out through the side's NAT.
class RelayLink final : public IceRelayOutput
{
public:
    void to_server(const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept override;
    // Never called: the simulated network's TURN server is over UDP alone.
    void to_stream(u32 entry, const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes) noexcept override
    {
        static_cast<void>(entry);
        static_cast<void>(base);
        static_cast<void>(server);
        static_cast<void>(bytes);
    }
    void end_stream(u32 entry, bool reset) noexcept override
    {
        static_cast<void>(entry);
        static_cast<void>(reset);
    }

    Net* net = nullptr;
    usize side = 0U;
};

struct Side
{
    std::unique_ptr<IceAgent> agent;
    IceConfig config;
    u8 seed[crd::crypto::kPrfKeyBytes] = {};
    Endpoint hosts[2];
    usize host_count = 1U;
    bool natted = false;
    Nat nat;
    FixedArray<IceCandidate, 8> signalled;
    FixedArray<u64, 64> consent_sent; // when this side sent a request after completing
    u32 requests = 0U;                // requests its agent sent (checks, consent)
    // Live gathering: the gatherer asks stun_server() for the host's mapping and the candidates trickle as they come.
    std::unique_ptr<IceGatherer> gatherer;
    IceGatherConfig gather_config;
    IcePacer pacer;
    Endpoint servers[1];
    bool local_ended = false;
    // Section 14.2: while running, new transactions (first sends of an ID) go at least Ta apart; with `floored`, every
    // one of the side's, at any time, at least its host floor's interval apart.
    FixedArray<StunId, 512> started;
    u64 last_started = kNeverNs;
    u32 unpaced = 0U;
    IceFloor floor;
    bool floored = false;
    u64 last_any = kNeverNs;
    u32 unfloored = 0U;
    // A relayed candidate from turn_server() through IceRelay (live gathering only), as this user.
    bool relayed = false;
    const char* turn_user = "alice";
    const char* turn_password = "wonderland";
    TurnClientConfig turn_config;
    RelayLink link;
    std::unique_ptr<IceRelay> relay;
    bool relay_completed = false;
};

struct Datagram
{
    u64 at = 0U;
    u64 order = 0U;
    Endpoint from;
    Endpoint to;
    u8 bytes[512] = {};
    usize size = 0U;
};

Endpoint stun_server()
{
    return endpoint("192.0.2.10:3478");
}

struct Net
{
    Side sides[2];
    FixedArray<Datagram, 1024> wire;
    u64 now = 0U;
    u64 order = 0U;
    u64 latency = 20U * kMs;
    u64 jitter = 0U;
    u32 loss_percent = 0U;
    u32 duplicate_percent = 0U;
    u64 random = 0x9E3779B97F4A7C15ULL;
    bool blocked[2] = {};
    u64 transcript = 0xCBF29CE484222325ULL; // FNV-1a over every datagram sent
    u32 sent = 0U;
    bool live = false; // connect() gathers through IceGatherer and stun_server() instead of writing the candidates
    u8 out[2048] = {};
    // The TURN server, made when a side is relayed. Its default policy admits the lab's documentation ranges as peers
    // (none is special-purpose); with `lab_peers` false it denies them: 403 to every CreatePermission.
    TurnServerConfig turn_config;
    LabRelays turn_relays;
    TurnLink turn_link;
    std::unique_ptr<TurnServer> turn; // after its relays and output: its destructor closes the relays
    IpPrefix lab[3];
    bool lab_peers = true;
    u64 turn_due = kNeverNs;
    u32 refused_sends = 0U;  // sends from a relayed base the relay did not send
    u16 drop_answer_to = 0U; // the TURN server's next success to a request of this method is lost
    // After the next authenticated request of this method reaches the TURN server, a copy of it with a byte of its
    // USERNAME altered, as anyone on the path could send: the server's 401 goes back under the request's ID.
    u16 alter_to_turn = 0U;
    // Before each send from a relayed base whose permission is still asked, the same bytes as a path MTU probe
    // (DONT-FRAGMENT), which the relay never holds: those it refused, and those it took.
    bool probe_asked = false;
    u32 probes_refused = 0U;
    u32 probes_taken = 0U;

    Net(u8 seed_a, u8 seed_b, IceRole role_a = IceRole::Controlling, IceRole role_b = IceRole::Controlled)
    {
        sides[0].config.role = role_a;
        sides[1].config.role = role_b;
        sides[0].seed[0] = seed_a;
        sides[1].seed[0] = seed_b;
        sides[0].hosts[0] = endpoint("203.0.113.10:5000");
        sides[1].hosts[0] = endpoint("198.51.100.20:6000");
        sides[1].turn_user = "bob";
        sides[1].turn_password = "builder";
    }

    void put_behind_nat(usize index, Behaviour mapping, Behaviour filtering)
    {
        Side& side = sides[index];
        side.natted = true;
        side.nat.mapping = mapping;
        side.nat.filtering = filtering;
        side.hosts[0] = endpoint(index == 0U ? "10.0.0.1:5000" : "10.1.0.1:6000");
        side.nat.external = endpoint(index == 0U ? "203.0.113.1:1" : "198.51.100.1:1").address;
    }

    void start()
    {
        if (sides[0].relayed || sides[1].relayed)
        {
            const char* ranges[3] = {"192.0.2.0", "198.51.100.0", "203.0.113.0"};
            for (usize index = 0U; index < 3U; ++index)
            {
                REQUIRE(parse_address(ranges[index], lab[index].address));
                lab[index].bits = 24U;
            }
            turn_config.auth = crd::net::testing::auth_config();
            turn_config.peers.deny = lab_peers ? ConstSpan<IpPrefix>() : ConstSpan<IpPrefix>(lab, 3U);
            turn_link.net = this;
            turn = std::make_unique<TurnServer>(*crd::memory::default_allocator(), turn_config, turn_relays, turn_link);
            REQUIRE(turn->ready());
        }
        for (usize index = 0U; index < 2U; ++index)
        {
            Side& side = sides[index];
            side.config.entropy_seed = side.seed;
            side.pacer.floor = side.floored ? &side.floor : nullptr;
            if (live)
            {
                side.config.pacer = &side.pacer;
                side.servers[0] = stun_server();
                side.gather_config.servers = side.servers;
                side.gather_config.entropy_seed = side.seed;
                side.gather_config.pacer = &side.pacer;
                side.gatherer = std::make_unique<IceGatherer>(side.gather_config);
                REQUIRE(side.gatherer->ready());
            }
            if (live && side.relayed)
            {
                side.turn_config.server = turn_server();
                side.turn_config.stun.mechanism = StunMechanism::LongTerm;
                side.turn_config.stun.username = crd::net::testing::text(side.turn_user);
                side.turn_config.stun.password = crd::net::testing::text(side.turn_password);
                side.link.net = this;
                side.link.side = index;
                IceRelayConfig relay_config;
                relay_config.allocator = crd::memory::default_allocator();
                relay_config.servers = ConstSpan<TurnClientConfig>(&side.turn_config, 1U);
                relay_config.users = 1U;
                relay_config.ta_ns = side.config.timers.ta_ns;
                relay_config.floor = side.pacer.floor;
                side.relay = std::make_unique<IceRelay>(relay_config, side.link);
                REQUIRE(side.relay->ready());
                REQUIRE(side.relay->join(0U, side.pacer, side.gatherer.get()));
                side.config.permits = side.relay.get();
            }
            side.agent = std::make_unique<IceAgent>(side.config);
            REQUIRE(side.agent->ready());
        }
    }

    u64 draw()
    {
        random ^= random << 13U;
        random ^= random >> 7U;
        random ^= random << 17U;
        return random;
    }

    // Gathers side `index`'s host candidates and, behind a NAT, the server-reflexive one a STUN server would report.
    void gather(usize index, bool reflexive = true, bool conceal = false)
    {
        Side& side = sides[index];
        for (usize host = 0U; host < side.host_count; ++host)
        {
            IceGathered gathered;
            gathered.address = side.hosts[host];
            gathered.base = side.hosts[host];
            gathered.local_preference = static_cast<u16>(65535U - host);
            gathered.conceal = conceal;
            IceCandidate candidate;
            REQUIRE(side.agent->add_local(gathered, candidate));
            if (!conceal)
            {
                side.signalled.push_back(candidate);
            }
        }
        if (side.natted && reflexive)
        {
            IceGathered gathered;
            gathered.type = IceCandidateType::ServerReflexive;
            gathered.address = side.nat.map(side.hosts[0], stun_server(), now);
            gathered.base = side.hosts[0];
            gathered.server = stun_server();
            IceCandidate candidate;
            REQUIRE(side.agent->add_local(gathered, candidate));
            side.signalled.push_back(candidate);
        }
        side.agent->end_of_local_candidates();
    }

    // A candidate side `index` gathered goes to its agent and trickles to the peer at once.
    void trickle(usize index, const IceGathered& gathered)
    {
        Side& side = sides[index];
        IceCandidate candidate;
        if (side.agent->add_local(gathered, candidate))
        {
            REQUIRE(!side.signalled.full());
            side.signalled.push_back(candidate);
            CHECK(sides[1U - index].agent->add_remote(candidate));
        }
    }

    // Live gathering's host candidates: each a base of the gatherer.
    void gather_live(usize index)
    {
        Side& side = sides[index];
        for (usize host = 0U; host < side.host_count; ++host)
        {
            IceGathered gathered;
            gathered.address = side.hosts[host];
            gathered.base = side.hosts[host];
            gathered.local_preference = static_cast<u16>(65535U - host * kIceHostPreferenceStride);
            trickle(index, gathered);
            REQUIRE(side.gatherer->add_base(gathered));
            if (side.relay != nullptr)
            {
                REQUIRE(side.relay->add_base(gathered));
            }
        }
    }

    // Live gathering's end of candidates once every first transaction ended, and no keepalives after completion.
    void settle()
    {
        for (usize index = 0U; index < 2U && live; ++index)
        {
            Side& side = sides[index];
            if (!side.local_ended && side.gatherer->done() && (side.relay == nullptr || side.relay->done(0U)))
            {
                side.local_ended = true;
                side.agent->end_of_local_candidates();
                sides[1U - index].agent->end_of_remote_candidates();
            }
            if (side.agent->state() != IceState::Running)
            {
                side.gatherer->stop();
            }
            Endpoint base;
            Endpoint remote;
            if (side.relay != nullptr && !side.relay_completed && side.agent->state() == IceState::Completed &&
                side.agent->selected(base, remote))
            {
                side.relay_completed = true;
                side.relay->complete(0U, base, remote, now);
            }
        }
    }

    // A side's relay: its due work, then the candidates it found or lost.
    void drive_relay(usize index)
    {
        Side& side = sides[index];
        if (side.relay == nullptr)
        {
            return;
        }
        side.relay->poll(now);
        IceRelayEvent event;
        while (side.relay->next(0U, event))
        {
            if (event.kind == IceRelayEventKind::Candidate)
            {
                trickle(index, event.candidate);
            }
            else
            {
                static_cast<void>(side.agent->lose_base(event.candidate.address, now));
            }
        }
    }

    // Section 14.2's record of one side's new transactions: while running, each a Ta after the one before, and with a
    // floor, each at any time the floor's interval after the one before.
    void count_start(Side& side, const StunMessage& message)
    {
        bool repeat = false;
        for (const StunId& id : side.started)
        {
            repeat = repeat || id == message.id();
        }
        if (message.klass() != StunClass::Request || repeat || side.started.full())
        {
            return;
        }
        side.started.push_back(message.id());
        if (side.floored)
        {
            side.unfloored += (side.last_any != kNeverNs && now < side.last_any + side.floor.interval_ns()) ? 1U : 0U;
            side.last_any = now;
        }
        if (side.agent->state() == IceState::Running)
        {
            side.unpaced +=
                (side.last_started != kNeverNs && now < side.last_started + side.config.timers.ta_ns) ? 1U : 0U;
            side.last_started = now;
        }
    }

    // A datagram from a side's local socket `from`, out through its NAT unless the side is blocked.
    void out_from(usize index, const Endpoint& from, const Endpoint& to, ConstSpan<u8> bytes)
    {
        Side& side = sides[index];
        if (blocked[index])
        {
            return;
        }
        emit(side.natted ? side.nat.map(from, to, now) : from, to, bytes);
    }

    // What a side's relay sends to the TURN server. Each of its requests is a new transaction of the session's Ta
    // (section 5.1.1.2: a first Allocate, an Allocate or CreatePermission again after a challenge, section 7.2.1's
    // CreatePermission), and of the host's floor (section 14.2).
    void to_turn(usize index, const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes)
    {
        StunMessage message;
        if (message.parse(bytes) == StunRefusal::None)
        {
            count_start(sides[index], message);
        }
        out_from(index, base, server, bytes);
    }

    // Whether either side's selected pair runs through the relay.
    [[nodiscard]] bool via_relay() const
    {
        for (const Side& side : sides)
        {
            Endpoint base;
            Endpoint remote;
            if (side.agent->selected(base, remote) &&
                (base.address == relayed_at(0U).address || remote.address == relayed_at(0U).address))
            {
                return true;
            }
        }
        return false;
    }

    void signal(usize from, bool credentials = true, bool candidates = true, bool end = true)
    {
        Side& sender = sides[from];
        IceAgent& receiver = *sides[1U - from].agent;
        if (credentials)
        {
            REQUIRE(receiver.set_remote_credentials(sender.agent->local_ufrag(), sender.agent->local_password()));
        }
        if (candidates)
        {
            for (const IceCandidate& candidate : sender.signalled)
            {
                REQUIRE(receiver.add_remote(candidate));
            }
        }
        if (end)
        {
            receiver.end_of_remote_candidates();
        }
    }

    void connect(bool credentials = true)
    {
        start();
        if (live)
        {
            gather_live(0U);
            gather_live(1U);
            if (credentials)
            {
                signal(0U, true, false, false);
                signal(1U, true, false, false);
            }
            return;
        }
        gather(0U);
        gather(1U);
        signal(0U);
        signal(1U);
    }

    void send(usize index, const IceTransmit& transmit)
    {
        REQUIRE(!transmit.bytes.empty());
        ++sent;
        for (const u8 byte : transmit.bytes)
        {
            transcript = (transcript ^ byte) * 0x100000001B3ULL;
        }
        Side& side = sides[index];
        StunMessage message;
        REQUIRE(message.parse(transmit.bytes) == StunRefusal::None);
        side.requests += (message.klass() == StunClass::Request) ? 1U : 0U;
        if (side.agent->state() == IceState::Completed && message.klass() == StunClass::Request &&
            !side.consent_sent.full())
        {
            side.consent_sent.push_back(now);
        }
        count_start(side, message);
        if (side.relay != nullptr && side.relay->client(transmit.from) != nullptr)
        {
            // From a relayed base: through the TURN server (section 7.2.1 holds the check until its permission).
            if (probe_asked && side.relay->permission(transmit.from, transmit.to.address) == IcePermission::Asked)
            {
                const TurnSend probe =
                    side.relay->send(transmit.from, transmit.to, transmit.bytes, Ecn::NotEct, now, true);
                probes_refused += (probe == TurnSend::NoPermission) ? 1U : 0U;
                probes_taken += (probe == TurnSend::Sent) ? 1U : 0U;
            }
            const TurnSend result = side.relay->send(transmit.from, transmit.to, transmit.bytes, Ecn::NotEct, now);
            refused_sends += (result == TurnSend::Sent) ? 0U : 1U;
            return;
        }
        out_from(index, transmit.from, transmit.to, transmit.bytes);
    }

    // Puts a datagram on the wire, through the loss and duplication drawn.
    void emit(const Endpoint& from, const Endpoint& to, ConstSpan<u8> bytes)
    {
        const u32 copies = (duplicate_percent != 0U && draw() % 100U < duplicate_percent) ? 2U : 1U;
        for (u32 copy = 0U; copy < copies; ++copy)
        {
            if (loss_percent != 0U && draw() % 100U < loss_percent)
            {
                continue;
            }
            REQUIRE(!wire.full());
            Datagram datagram;
            datagram.at = now + latency + ((jitter != 0U) ? draw() % jitter : 0U);
            datagram.order = order++;
            datagram.from = from;
            datagram.to = to;
            REQUIRE(bytes.size() <= sizeof(datagram.bytes));
            std::memcpy(datagram.bytes, bytes.data(), bytes.size());
            datagram.size = bytes.size();
            wire.push_back(datagram);
        }
    }

    // Where a datagram to `to` from `from` lands: the side and its local socket.
    bool route(const Endpoint& to, const Endpoint& from, usize& index, Endpoint& base) const
    {
        for (usize candidate = 0U; candidate < 2U; ++candidate)
        {
            const Side& side = sides[candidate];
            if (side.natted)
            {
                if (to.address == side.nat.external)
                {
                    index = candidate;
                    return side.nat.inbound(to, from, base, now);
                }
                continue;
            }
            for (usize host = 0U; host < side.host_count; ++host)
            {
                if (side.hosts[host] == to)
                {
                    index = candidate;
                    base = to;
                    return true;
                }
            }
        }
        return false;
    }

    // Where a datagram to `to` lands: on a side's relayed base when `to` is one, else route()'s.
    bool arrival(const Endpoint& to, const Endpoint& from, usize& index, Endpoint& base) const
    {
        for (usize candidate = 0U; candidate < 2U; ++candidate)
        {
            if (sides[candidate].relay != nullptr && sides[candidate].relay->client(to) != nullptr)
            {
                index = candidate;
                base = to;
                return true;
            }
        }
        return route(to, from, index, base);
    }

    void poll_all()
    {
        settle();
        if (turn != nullptr)
        {
            turn_due = turn->on_timers(now);
        }
        for (usize index = 0U; index < 2U; ++index)
        {
            drive_relay(index);
            for (usize guard = 0U; live && guard < 1000U; ++guard)
            {
                const IceTransmit transmit = sides[index].gatherer->poll(now, out);
                if (transmit.bytes.empty())
                {
                    break;
                }
                send(index, transmit);
            }
            for (usize guard = 0U;; ++guard)
            {
                REQUIRE(guard < 1000U);
                const IceTransmit transmit = sides[index].agent->poll(now, out);
                if (transmit.bytes.empty())
                {
                    break;
                }
                send(index, transmit);
            }
        }
    }

    template <typename Stop> void run(u64 until, Stop stop)
    {
        usize stalls = 0U;
        while (true)
        {
            poll_all();
            if (stop())
            {
                return;
            }
            u64 next = until;
            for (const Datagram& datagram : wire)
            {
                next = (datagram.at < next) ? datagram.at : next;
            }
            for (const Side& side : sides)
            {
                const u64 deadline = side.agent->deadline_ns();
                next = (deadline < next) ? deadline : next;
                const u64 gathering = live ? side.gatherer->deadline_ns() : kNeverNs;
                next = (gathering < next) ? gathering : next;
                const u64 relaying = (side.relay != nullptr) ? side.relay->deadline_ns() : kNeverNs;
                next = (relaying < next) ? relaying : next;
            }
            next = (turn_due < next) ? turn_due : next;
            if (next >= until && wire.empty())
            {
                now = (until > now) ? until : now;
                poll_all();
                return;
            }
            if (next > until)
            {
                now = until;
                return;
            }
            stalls = (next <= now) ? stalls + 1U : 0U;
            REQUIRE(stalls < 1000U); // a deadline that never moves is a spin
            now = (next > now) ? next : now;
            deliver_due();
        }
    }

    void run(u64 until)
    {
        run(until, [] { return false; });
    }

    void deliver_due()
    {
        while (true)
        {
            isize best = -1;
            for (usize index = 0U; index < wire.size(); ++index)
            {
                const Datagram& datagram = wire[index];
                if (datagram.at <= now && (best < 0 || datagram.at < wire[static_cast<usize>(best)].at ||
                                           (datagram.at == wire[static_cast<usize>(best)].at &&
                                            datagram.order < wire[static_cast<usize>(best)].order)))
                {
                    best = static_cast<isize>(index);
                }
            }
            if (best < 0)
            {
                return;
            }
            const Datagram datagram = wire[static_cast<usize>(best)];
            wire.swap_remove(static_cast<usize>(best));
            const ConstSpan<u8> bytes(datagram.bytes, datagram.size);
            if (datagram.to == stun_server())
            {
                u8 answer[256];
                const ConstSpan<u8> reply = stun_answer_binding(bytes, datagram.from, StunServerConfig{}, answer);
                if (!reply.empty())
                {
                    emit(stun_server(), datagram.from, reply);
                }
                continue;
            }
            if (turn != nullptr && datagram.to == turn_server())
            {
                turn->on_client(0U, datagram.from, bytes, Ecn::NotEct, now);
                StunMessage request;
                StunAttribute username;
                if (alter_to_turn != 0U && request.parse(bytes) == StunRefusal::None &&
                    request.method() == alter_to_turn && request.find(kStunAttributeUsername, username))
                {
                    alter_to_turn = 0U;
                    Datagram altered = datagram;
                    const usize at = static_cast<usize>(username.value.data() - bytes.data());
                    altered.bytes[at] = static_cast<u8>(altered.bytes[at] ^ 0x01U);
                    turn->on_client(0U, altered.from, ConstSpan<u8>(altered.bytes, altered.size), Ecn::NotEct, now);
                }
                continue;
            }
            if (turn != nullptr && datagram.to.address == relayed_at(0U).address)
            {
                turn->on_peer(static_cast<u32>(datagram.to.port - relayed_at(0U).port), datagram.from, bytes,
                              Ecn::NotEct, now);
                continue;
            }
            usize index = 0U;
            Endpoint base;
            if (!route(datagram.to, datagram.from, index, base))
            {
                continue;
            }
            if (live)
            {
                IceGathered gathered;
                const IceGatherResult result =
                    sides[index].gatherer->on_datagram(base, datagram.from, bytes, now, gathered);
                if (result == IceGatherResult::Candidate)
                {
                    trickle(index, gathered);
                }
                if (result != IceGatherResult::Ignored)
                {
                    continue;
                }
            }
            if (sides[index].relay != nullptr)
            {
                IceRelayed relayed;
                const IceRelayResult result =
                    sides[index].relay->on_datagram(base, datagram.from, bytes, Ecn::NotEct, now, relayed);
                if (result == IceRelayResult::Data)
                {
                    const IceTransmit reply =
                        sides[index].agent->on_datagram(relayed.base, relayed.source, relayed.bytes, now, out);
                    if (!reply.bytes.empty())
                    {
                        send(index, reply);
                    }
                }
                if (result != IceRelayResult::Ignored)
                {
                    continue;
                }
            }
            const IceTransmit reply = sides[index].agent->on_datagram(
                base, datagram.from, ConstSpan<u8>(datagram.bytes, datagram.size), now, out);
            if (!reply.bytes.empty())
            {
                send(index, reply);
            }
        }
    }

    [[nodiscard]] bool completed() const
    {
        return sides[0].agent->state() == IceState::Completed && sides[1].agent->state() == IceState::Completed;
    }

    [[nodiscard]] bool ended() const
    {
        return sides[0].agent->state() != IceState::Running && sides[1].agent->state() != IceState::Running;
    }

    // Both selected pairs are the two ends of one path: what one side sends from its base to its remote arrives on
    // the other's selected base from the other's selected remote.
    void check_path()
    {
        for (usize index = 0U; index < 2U; ++index)
        {
            Endpoint base;
            Endpoint remote;
            REQUIRE(sides[index].agent->selected(base, remote));
            Side& side = sides[index];
            const bool relayed = side.relay != nullptr && side.relay->client(base) != nullptr;
            const Endpoint from = (side.natted && !relayed) ? side.nat.map(base, remote, now) : base;
            usize peer = 0U;
            Endpoint arrives;
            REQUIRE(arrival(remote, from, peer, arrives));
            CHECK(peer == 1U - index);
            Endpoint peer_base;
            Endpoint peer_remote;
            REQUIRE(sides[peer].agent->selected(peer_base, peer_remote));
            CHECK(peer_base == arrives);
            CHECK(peer_remote == from);
            CHECK(side.agent->consent(base, remote, now));
        }
    }
};

void TurnLink::to_client(u16 listener, const Endpoint& client, ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    static_cast<void>(listener);
    static_cast<void>(ecn);
    StunMessage message;
    if (net->drop_answer_to != 0U && message.parse(bytes) == StunRefusal::None &&
        message.method() == net->drop_answer_to && message.klass() == StunClass::Success)
    {
        net->drop_answer_to = 0U;
        return;
    }
    net->emit(turn_server(), client, bytes);
}

void TurnLink::to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn ecn, bool dont_fragment) noexcept
{
    static_cast<void>(ecn);
    static_cast<void>(dont_fragment);
    net->emit(relayed_at(relay), peer, bytes);
}

void RelayLink::to_server(const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    static_cast<void>(ecn);
    net->to_turn(side, base, server, bytes);
}

// A request the agent sent, read back.
struct Request
{
    u8 bytes[512] = {};
    usize size = 0U;
    IceTransmit transmit;
    StunMessage message;

    explicit Request(const IceTransmit& sent) { take(sent); }
    Request(const Request&) = delete;
    Request& operator=(const Request&) = delete;

    // Copies `sent` (which views storage the agent writes again) and reads it back.
    void take(const IceTransmit& sent)
    {
        REQUIRE(!sent.bytes.empty());
        std::memcpy(bytes, sent.bytes.data(), sent.bytes.size());
        size = sent.bytes.size();
        transmit = sent;
        transmit.bytes = ConstSpan<u8>(bytes, size);
        REQUIRE(message.parse(transmit.bytes) == StunRefusal::None);
        REQUIRE(message.klass() == StunClass::Request);
    }
};

// A response to `request` scripted as a peer (or an attacker) would write it.
ConstSpan<u8> scripted(Span<u8> out, const StunMessage& request, StunClass klass, u16 error, const Endpoint& mapped,
                       ConstSpan<u8> key)
{
    StunWriter writer(out, kStunMethodBinding, klass, request.id());
    if (klass == StunClass::Success)
    {
        REQUIRE(writer.add_address(kStunAttributeXorMappedAddress, mapped, true));
    }
    else
    {
        REQUIRE(writer.add_error_code(error, {}));
    }
    if (!key.empty())
    {
        REQUIRE(writer.add_integrity_sha1(key));
    }
    REQUIRE(writer.add_fingerprint());
    return writer.bytes();
}

// A connectivity check toward `agent` as a peer writes it (section 7.2).
ConstSpan<u8> check_toward(Span<u8> out, IceAgent& agent, ConstSpan<u8> peer_ufrag, u32 priority, bool controlling,
                           u64 tiebreaker, bool use_candidate)
{
    StunId id;
    REQUIRE(stun_new_id(id));
    StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
    u8 value[8];
    for (usize index = 0U; index < 4U; ++index)
    {
        value[index] = static_cast<u8>(priority >> (24U - 8U * index));
    }
    REQUIRE(writer.add(kStunAttributePriority, ConstSpan<u8>(value, 4U)));
    if (use_candidate)
    {
        REQUIRE(writer.add(kStunAttributeUseCandidate, {}));
    }
    for (usize index = 0U; index < 8U; ++index)
    {
        value[index] = static_cast<u8>(tiebreaker >> (56U - 8U * index));
    }
    REQUIRE(writer.add(controlling ? kStunAttributeIceControlling : kStunAttributeIceControlled, value));
    u8 username[64];
    const ConstSpan<u8> mine = agent.local_ufrag();
    std::memcpy(username, mine.data(), mine.size());
    username[mine.size()] = ':';
    std::memcpy(username + mine.size() + 1U, peer_ufrag.data(), peer_ufrag.size());
    REQUIRE(writer.add_text(kStunAttributeUsername, ConstSpan<u8>(username, mine.size() + 1U + peer_ufrag.size())));
    REQUIRE(writer.add_integrity_sha1(agent.local_password()));
    REQUIRE(writer.add_fingerprint());
    return writer.bytes();
}

u16 error_code(ConstSpan<u8> bytes)
{
    StunMessage message;
    REQUIRE(message.parse(bytes) == StunRefusal::None);
    StunAttribute attribute;
    if (!message.find(kStunAttributeErrorCode, attribute))
    {
        return 0U;
    }
    StunErrorCode error;
    REQUIRE(stun_read_error_code(attribute, error));
    return error.code;
}

IcePairState state_of(const IceAgent& agent, const Endpoint& remote)
{
    for (usize index = 0U; index < agent.pair_count(); ++index)
    {
        if (agent.pair_info(index).remote.address == remote)
        {
            return agent.pair_info(index).state;
        }
    }
    FAIL("no pair toward that remote candidate");
    return IcePairState::Failed;
}

} // namespace

TEST_CASE("ICE: priorities, pair priorities and the shared socket's demultiplexing", "[net][ice][net-reach]")
{
    // RFC 8838 section 9's candidate line: a host candidate of the single address, component 1.
    CHECK(ice_priority(IceCandidateType::Host, 65535U, 1U) == 2130706431U);
    CHECK(ice_priority(IceCandidateType::PeerReflexive, 65535U, 1U) == (110U << 24U) + (65535U << 8U) + 255U);
    CHECK(ice_priority(IceCandidateType::ServerReflexive, 0U, 1U) == (100U << 24U) + 255U);
    CHECK(ice_priority(IceCandidateType::Relayed, 1U, 256U) == 256U);
    CHECK(ice_priority(IceCandidateType::Host, 0x1FFFFU, 1U) == ice_priority(IceCandidateType::Host, 0xFFFFU, 1U));
    // Section 6.1.2.3: the same pair seen from both roles has one priority; the tie bit favours the controlling side.
    CHECK(ice_pair_priority(10U, 20U) == (10ULL << 32U) + 40U);
    CHECK(ice_pair_priority(20U, 10U) == (10ULL << 32U) + 41U);
    CHECK(ice_pair_priority(7U, 7U) == (7ULL << 32U) + 14U);
    CHECK(ice_pair_priority(0x7FFFFFFFU, 0x7FFFFFFFU) == (0x7FFFFFFFULL << 32U) + 0xFFFFFFFEULL);

    // RFC 9443 section 3 for a socket carrying STUN, TURN and QUIC (DTLS, RTP and ZRTP never ride it).
    for (u32 first = 0U; first < 256U; ++first)
    {
        const u8 byte = static_cast<u8>(first);
        const IceDatagram from_anyone = ice_demultiplex(byte, false);
        const IceDatagram from_turn = ice_demultiplex(byte, true);
        if (first <= 3U)
        {
            CHECK((from_anyone == IceDatagram::Stun && from_turn == IceDatagram::Stun));
        }
        else if (first >= 64U && first <= 79U)
        {
            CHECK((from_anyone == IceDatagram::Quic && from_turn == IceDatagram::TurnChannel));
        }
        else if ((first >= 80U && first <= 127U) || first >= 192U)
        {
            CHECK((from_anyone == IceDatagram::Quic && from_turn == IceDatagram::Quic));
        }
        else
        {
            CHECK((from_anyone == IceDatagram::Other && from_turn == IceDatagram::Other));
        }
    }

    CHECK(ice_chars(text("AZaz09+/")));
    CHECK(!ice_chars(text("a-b")));
    CHECK(!ice_chars(text("a b")));
    IceFoundation foundation;
    CHECK(foundation.assign(text("12345678901234567890123456789012")));
    CHECK(!foundation.assign(text("123456789012345678901234567890123")));
    CHECK(foundation.size == 0U);
    CHECK(!foundation.assign({}));
    CHECK(!foundation.assign(text("a:b")));
}

TEST_CASE("ICE: credentials, candidates, foundations and pairing", "[net][ice][net-reach]")
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {1U};
    IceConfig config;
    config.entropy_seed = seed;
    auto agent = std::make_unique<IceAgent>(config);
    REQUIRE(agent->ready());
    // RFC 8839's lengths, ice-chars, from the seeded generator: a second agent of another seed differs.
    CHECK(agent->local_ufrag().size() == 8U);
    CHECK(agent->local_password().size() == 24U);
    CHECK(ice_chars(agent->local_ufrag()));
    CHECK(ice_chars(agent->local_password()));
    seed[0] = 2U;
    auto other = std::make_unique<IceAgent>(config);
    CHECK(std::memcmp(other->local_password().data(), agent->local_password().data(), 24U) != 0);
    // A fresh agent from the CSPRNG.
    auto fresh = std::make_unique<IceAgent>(IceConfig{});
    CHECK(fresh->ready());

    CHECK(!agent->set_remote_credentials(text("abc"), text("0123456789012345678901")));
    CHECK(!agent->set_remote_credentials(text("abcd"), text("012345678901234567890")));
    CHECK(!agent->set_remote_credentials(text("ab-d"), text("0123456789012345678901")));
    CHECK(!agent->set_remote_credentials(text("abcd"), text("01234567890123456789:1")));
    CHECK(agent->set_remote_credentials(text("abcd"), text("0123456789012345678901")));
    CHECK(!agent->set_remote_credentials(text("efgh"), text("0123456789012345678901")));

    // Local candidates: forms refused, priorities and foundations (section 5.1.1.3).
    IceCandidate out;
    IceGathered host;
    host.address = endpoint("192.168.1.2:5000");
    host.base = host.address;
    CHECK(agent->add_local(host, out));
    CHECK(out.priority == 2130706431U);
    CHECK(out.foundation.span().size() != 0U);
    const IceFoundation host_foundation = out.foundation;
    CHECK(!agent->add_local(host, out)); // redundant
    IceGathered again = host;
    again.local_preference = 100U;
    CHECK(!agent->add_local(again, out)); // redundant whatever its priority (RFC 8838 section 9)
    IceGathered second = host;
    second.address = endpoint("192.168.1.2:5001");
    second.base = second.address;
    CHECK(!agent->add_local(second, out)); // the same priority as the first
    second.local_preference = 65000U;
    CHECK(agent->add_local(second, out));
    CHECK(out.foundation == host_foundation); // same type, same base IP, ports apart
    IceGathered v6 = host;
    v6.address = endpoint("[2001:db8::2]:5000");
    v6.base = v6.address;
    v6.local_preference = 60000U;
    CHECK(agent->add_local(v6, out));
    CHECK(!(out.foundation == host_foundation));
    IceGathered reflexive;
    reflexive.type = IceCandidateType::ServerReflexive;
    reflexive.address = endpoint("203.0.113.1:40000");
    reflexive.base = endpoint("192.168.1.9:5000"); // no host candidate has this base
    reflexive.server = stun_server();
    CHECK(!agent->add_local(reflexive, out));
    reflexive.base = host.address;
    reflexive.server = Endpoint{};
    CHECK(!agent->add_local(reflexive, out)); // no server
    reflexive.server = stun_server();
    CHECK(agent->add_local(reflexive, out));
    CHECK(out.priority == ice_priority(IceCandidateType::ServerReflexive, 65535U, 1U));
    const IceFoundation reflexive_foundation = out.foundation;
    CHECK(!(reflexive_foundation == host_foundation));
    IceGathered via_other = reflexive;
    via_other.address = endpoint("203.0.113.1:40001");
    via_other.server = endpoint("192.0.2.77:3478"); // another server: another foundation
    via_other.local_preference = 100U;
    CHECK(agent->add_local(via_other, out));
    CHECK(!(out.foundation == reflexive_foundation));
    IceGathered peer = host;
    peer.type = IceCandidateType::PeerReflexive;
    peer.address = endpoint("192.168.1.2:5009");
    CHECK(!agent->add_local(peer, out)); // learnt from checks only
    IceGathered relayed = host;
    relayed.type = IceCandidateType::Relayed;
    relayed.address = endpoint("192.0.2.50:49152");
    relayed.base = endpoint("192.0.2.51:49152"); // a relayed candidate is its own base
    relayed.server = endpoint("192.0.2.50:3478");
    CHECK(!agent->add_local(relayed, out));
    relayed.base = relayed.address;
    CHECK(agent->add_local(relayed, out));
    CHECK(out.priority == ice_priority(IceCandidateType::Relayed, 65535U, 1U));
    IceGathered no_port = host;
    no_port.address.port = 0U;
    no_port.base = no_port.address;
    CHECK(!agent->add_local(no_port, out));
    CHECK(agent->local_count() == 6U);

    // Remote candidates: forms refused, and pairs by family; the server-reflexive candidates pair through their base,
    // and are pruned against the host's own pair (section 6.1.2.4).
    IceCandidate remote;
    remote.address = endpoint("198.51.100.7:7000");
    remote.priority = 0U;
    CHECK(!agent->add_remote(remote));
    remote.priority = 0x80000000U;
    CHECK(!agent->add_remote(remote));
    remote.priority = 1000U;
    CHECK(!agent->add_remote(remote)); // no foundation
    REQUIRE(remote.foundation.assign(text("r1")));
    CHECK(!agent->add_remote(remote, 2U)); // component 2: left out
    CHECK(agent->add_remote(remote));
    CHECK(!agent->add_remote(remote)); // known
    // Pairs: host 5000, host 5001 and the relayed base with the IPv4 remote; the reflexive ones collapse into 5000's.
    CHECK(agent->pair_count() == 3U);
    usize from_host = 0U;
    for (usize index = 0U; index < agent->pair_count(); ++index)
    {
        const IcePairInfo info = agent->pair_info(index);
        CHECK(info.local.address.address.family == AddressFamily::V4);
        CHECK(info.local.type != IceCandidateType::ServerReflexive);
        from_host += (info.local.address == host.address) ? 1U : 0U;
        CHECK(info.priority == ice_pair_priority(info.local.priority, 1000U));
    }
    CHECK(from_host == 1U);
    // Link-local IPv6 pairs only with link-local.
    IceCandidate link;
    link.address = endpoint("[fe80::1%3]:7000");
    link.priority = 900U;
    REQUIRE(link.foundation.assign(text("r2")));
    CHECK(agent->add_remote(link));
    CHECK(agent->pair_count() == 3U);
    IceCandidate global = link;
    global.address = endpoint("[2001:db8::7]:7000");
    global.priority = 800U;
    REQUIRE(global.foundation.assign(text("r3")));
    CHECK(agent->add_remote(global));
    CHECK(agent->pair_count() == 4U);
    agent->end_of_remote_candidates();
    global.address.port = 7001U;
    CHECK(!agent->add_remote(global)); // RFC 8838 section 14: nothing after end-of-candidates
    agent->end_of_local_candidates();
    host.address.port = 5002U;
    host.base = host.address;
    host.local_preference = 1U;
    CHECK(!agent->add_local(host, out));
}

TEST_CASE("ICE: the pair limit keeps the best pairs and makes room from failed ones", "[net][ice][net-reach]")
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {3U};
    IceConfig config;
    config.entropy_seed = seed;
    config.max_pairs = 4U;
    auto agent = std::make_unique<IceAgent>(config);
    IceCandidate out;
    IceGathered host;
    host.address = endpoint("192.168.1.2:5000");
    host.base = host.address;
    REQUIRE(agent->add_local(host, out));
    for (u32 index = 0U; index < 6U; ++index)
    {
        IceCandidate remote;
        remote.address = endpoint("198.51.100.7:7000");
        remote.address.port = static_cast<u16>(7000U + index);
        remote.priority = 100U + index; // each later one higher
        REQUIRE(remote.foundation.assign(text("f")));
        REQUIRE(agent->add_remote(remote));
    }
    // Six remote candidates, four pairs: each newcomer above the lowest Frozen or Waiting one displaced it.
    CHECK(agent->pair_count() == 4U);
    u32 lowest = 0xFFFFFFFFU;
    for (usize index = 0U; index < agent->pair_count(); ++index)
    {
        lowest = (agent->pair_info(index).remote.priority < lowest) ? agent->pair_info(index).remote.priority : lowest;
    }
    CHECK(lowest == 102U);
    // A newcomer below every pair finds no room.
    IceCandidate low;
    low.address = endpoint("198.51.100.7:6999");
    low.priority = 1U;
    REQUIRE(low.foundation.assign(text("g")));
    REQUIRE(agent->add_remote(low));
    for (usize index = 0U; index < agent->pair_count(); ++index)
    {
        CHECK(agent->pair_info(index).remote.priority != 1U);
    }
}

TEST_CASE("ICE: two public hosts complete on one path, paced by Ta", "[net][ice][net-reach]")
{
    auto net = std::make_unique<Net>(1U, 2U);
    net->connect();
    net->run(10U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();
    // One pair each, nominated by the controlling side after a round trip and a nomination round trip.
    CHECK(net->sides[0].agent->pair_count() == 1U);
    CHECK(net->sides[1].agent->pair_count() == 1U);
    CHECK(net->now < 200U * kMs);
    CHECK(net->sides[0].agent->role() == IceRole::Controlling);
    CHECK(net->sides[1].agent->role() == IceRole::Controlled);
    CHECK(net->sides[0].agent->failure() == IceFailure::None);

    // Several candidates: the first checks leave Ta apart (section 6.1.4.2).
    auto many = std::make_unique<Net>(3U, 4U);
    many->sides[0].host_count = 2U;
    many->sides[0].hosts[1] = endpoint("203.0.113.11:5000");
    many->sides[1].host_count = 2U;
    many->sides[1].hosts[1] = endpoint("198.51.100.21:6000");
    many->start();
    many->gather(0U);
    many->gather(1U);
    many->signal(0U);
    many->signal(1U);
    u64 first[4] = {};
    usize checks = 0U;
    for (u64 at = 0U; at <= 160U * kMs && checks < 4U; at += kMs)
    {
        const IceTransmit sent = many->sides[0].agent->poll(at, many->out);
        if (!sent.bytes.empty())
        {
            first[checks++] = at;
        }
    }
    REQUIRE(checks == 4U);
    for (usize index = 1U; index < 4U; ++index)
    {
        CHECK(first[index] - first[index - 1U] == 50U * kMs);
    }
}

TEST_CASE("ICE: every NAT class pair connects or fails as its mappings allow", "[net][ice][net-reach]")
{
    const Behaviour kinds[] = {Behaviour::Independent, Behaviour::Address, Behaviour::AddressPort};
    struct Class
    {
        Behaviour mapping;
        Behaviour filtering;
    };
    // Full cone, address restricted, port restricted, and symmetric (address and port dependent mapping).
    const Class classes[] = {{kinds[0], kinds[0]}, {kinds[0], kinds[1]}, {kinds[0], kinds[2]}, {kinds[2], kinds[2]}};
    u8 seed = 10U;
    // Written candidates, then candidates IceGatherer gathers from a STUN server and trickles as they come.
    for (const bool live : {false, true})
    {
        for (const Class a : classes)
        {
            for (const Class b : classes)
            {
                auto net = std::make_unique<Net>(seed, static_cast<u8>(seed + 1U));
                seed = static_cast<u8>(seed + 2U);
                net->live = live;
                net->put_behind_nat(0U, a.mapping, a.filtering);
                net->put_behind_nat(1U, b.mapping, b.filtering);
                net->connect();
                net->run(120U * kSecond, [&] { return net->ended(); });
                // A symmetric NAT's mapping toward the peer is not the one its STUN server saw: the peer reaches it
                // only through a filter that admits a new port from its address (independent or address dependent), the
                // way the symmetric side learns the peer as peer reflexive. Two port-dependent filters with one
                // symmetric mapping, or two symmetric NATs, leave no path without a relay.
                const bool a_symmetric = a.mapping == Behaviour::AddressPort;
                const bool b_symmetric = b.mapping == Behaviour::AddressPort;
                const bool reachable = !(a_symmetric && b.filtering == Behaviour::AddressPort) &&
                                       !(b_symmetric && a.filtering == Behaviour::AddressPort);
                INFO((live ? "gathered: " : "written: ")
                     << "A mapping " << int(a.mapping) << " filtering " << int(a.filtering) << ", B mapping "
                     << int(b.mapping) << " filtering " << int(b.filtering));
                if (reachable)
                {
                    REQUIRE(net->completed());
                    net->check_path();
                    // A symmetric side's mapping toward the peer is a peer-reflexive candidate it learnt from an
                    // answer.
                    for (usize index = 0U; index < 2U; ++index)
                    {
                        const IceAgent& agent = *net->sides[index].agent;
                        bool learnt = false;
                        for (usize local = 0U; local < agent.local_count(); ++local)
                        {
                            learnt = learnt || agent.local(local).type == IceCandidateType::PeerReflexive;
                        }
                        CHECK(learnt == (net->sides[index].nat.mapping == Behaviour::AddressPort));
                    }
                }
                else
                {
                    CHECK(net->sides[0].agent->state() == IceState::Failed);
                    CHECK(net->sides[0].agent->failure() == IceFailure::NoPath);
                    CHECK(net->sides[1].agent->state() == IceState::Failed);
                    CHECK(net->sides[1].agent->failure() == IceFailure::NoPath);
                }
            }
        }
    }
}

namespace
{

// Two sides behind symmetric NATs with port-dependent filters: no path but through a relay.
std::unique_ptr<Net> relayed_net(u8 seed, bool relay_a, bool relay_b)
{
    auto net = std::make_unique<Net>(seed, static_cast<u8>(seed + 1U));
    net->live = true;
    net->put_behind_nat(0U, Behaviour::AddressPort, Behaviour::AddressPort);
    net->put_behind_nat(1U, Behaviour::AddressPort, Behaviour::AddressPort);
    net->sides[0].relayed = relay_a;
    net->sides[1].relayed = relay_b;
    return net;
}

bool has_candidate(const Side& side, IceCandidateType type, const Endpoint& address)
{
    return std::any_of(side.signalled.begin(), side.signalled.end(), [&](const IceCandidate& candidate)
                       { return candidate.type == type && candidate.address == address; });
}

} // namespace

TEST_CASE("ICE relay: every NAT class pair completes, through the relay exactly where no direct path exists",
          "[net][ice][ice-relay][net-reach]")
{
    const Behaviour kinds[] = {Behaviour::Independent, Behaviour::Address, Behaviour::AddressPort};
    struct Class
    {
        Behaviour mapping;
        Behaviour filtering;
    };
    const Class classes[] = {{kinds[0], kinds[0]}, {kinds[0], kinds[1]}, {kinds[0], kinds[2]}, {kinds[2], kinds[2]}};
    u8 seed = 40U;
    for (const Class a : classes)
    {
        for (const Class b : classes)
        {
            auto net = std::make_unique<Net>(seed, static_cast<u8>(seed + 1U));
            seed = static_cast<u8>(seed + 2U);
            net->live = true;
            net->put_behind_nat(0U, a.mapping, a.filtering);
            net->put_behind_nat(1U, b.mapping, b.filtering);
            net->sides[0].relayed = true;
            net->sides[1].relayed = true;
            net->connect();
            net->run(120U * kSecond, [&] { return net->completed(); });
            const bool direct = !(a.mapping == Behaviour::AddressPort && b.filtering == Behaviour::AddressPort) &&
                                !(b.mapping == Behaviour::AddressPort && a.filtering == Behaviour::AddressPort);
            INFO("A mapping " << int(a.mapping) << " filtering " << int(a.filtering) << ", B mapping " << int(b.mapping)
                              << " filtering " << int(b.filtering));
            REQUIRE(net->completed());
            net->check_path();
            // A relayed candidate has the lowest type preference: the relay carries the session only without a path.
            CHECK(net->via_relay() == !direct);
            for (const Side& side : net->sides)
            {
                CHECK(side.unpaced == 0U); // Allocates and permissions in Ta slots of their own
                CHECK(side.relay->relay_count() == 1U);
            }
            CHECK(net->refused_sends == 0U); // no check went before its permission
        }
    }
}

// A keeper whose every permission is in flight once asked (IcePermits).
class AskedPermits final : public IcePermits
{
public:
    [[nodiscard]] IcePermission permission(const Endpoint&, const IpAddress&) const noexcept override { return state; }
    [[nodiscard]] bool ask(const Endpoint&, const IpAddress&, u64) noexcept override
    {
        ++asks;
        state = IcePermission::Asked;
        return true;
    }

    IcePermission state = IcePermission::Absent;
    usize asks = 0U;
};

TEST_CASE("ICE relay: a Waiting pair whose permission is in flight leaves its Frozen sibling unready, so the agent "
          "asks for no turn until the answer",
          "[net][ice][ice-relay][net-reach]")
{
    // One relayed base, two remote candidates of one foundation: one pair Waiting (its permission asked, in flight),
    // the other Frozen behind it. Nothing can be checked, so the deadline is never in the past.
    u8 seed[crd::crypto::kPrfKeyBytes] = {7U};
    AskedPermits permits;
    IceConfig config;
    config.entropy_seed = seed;
    config.permits = &permits;
    auto agent = std::make_unique<IceAgent>(config);
    REQUIRE(agent->ready());
    REQUIRE(agent->set_remote_credentials(text("abcd"), text("0123456789012345678901")));
    IceGathered relayed;
    relayed.type = IceCandidateType::Relayed;
    relayed.address = relayed_at(0U);
    relayed.base = relayed_at(0U);
    relayed.server = turn_server();
    IceCandidate out;
    REQUIRE(agent->add_local(relayed, out));
    const u16 ports[2] = {7000U, 7001U};
    for (const u16 port : ports)
    {
        IceCandidate remote;
        remote.address = endpoint("198.51.100.7:7000");
        remote.address.port = port;
        remote.priority = (port == 7000U) ? 1000U : 900U;
        REQUIRE(remote.foundation.assign(text("f")));
        REQUIRE(agent->add_remote(remote));
    }
    REQUIRE(agent->pair_count() == 2U);
    u8 bytes[512] = {};
    const u64 start = 1U * kSecond;
    CHECK(agent->poll(start, Span<u8>(bytes)).bytes.empty()); // the Ta slot asks the permission, no check
    CHECK(permits.asks == 1U);
    for (u64 at = start + 50U * kMs; at <= start + 500U * kMs; at += 50U * kMs)
    {
        CHECK(agent->poll(at, Span<u8>(bytes)).bytes.empty());
        CHECK(agent->deadline_ns() > at);
    }
    CHECK(permits.asks == 1U);
    // The answer lets the Waiting pair's check go at the next Ta.
    permits.state = IcePermission::Granted;
    const IceTransmit check = agent->poll(start + 550U * kMs, Span<u8>(bytes));
    REQUIRE(!check.bytes.empty());
    CHECK(check.to == endpoint("198.51.100.7:7000"));
}

TEST_CASE("ICE relay: a check from a relayed base waits for its permission, which a Ta slot of its own asks for",
          "[net][ice][ice-relay][net-reach]")
{
    // Only A is relayed: B reaches A's relayed address, A answers and checks from it. No check from the relayed base
    // went before the client held its permission (the server had installed it: its answer came back).
    auto net = relayed_net(60U, true, false);
    net->connect();
    net->run(60U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();
    CHECK(net->via_relay());
    CHECK(net->refused_sends == 0U);
    CHECK(net->turn->counters().to_peer > 0U);
    CHECK(net->sides[0].unpaced == 0U);
    CHECK(net->sides[1].unpaced == 0U);
    Endpoint base;
    Endpoint remote;
    REQUIRE(net->sides[0].agent->selected(base, remote));
    const TurnClient* client = net->sides[0].relay->client(base);
    REQUIRE(client != nullptr);
    CHECK(client->permitted(remote.address, net->now));
    CHECK(net->sides[0].relay->permission(base, remote.address) == IcePermission::Granted);
    // The relayed candidate and the Allocate's mapped address, each signalled once.
    CHECK(has_candidate(net->sides[0], IceCandidateType::Relayed, base));
    CHECK(has_candidate(net->sides[0], IceCandidateType::ServerReflexive, client->mapped()));
}

TEST_CASE("ICE relay: an answer to a check the server let through before the client saw its permission is held",
          "[net][ice][ice-relay][net-reach]")
{
    // A's CreatePermission is installed on the server, but its success is lost: until the retransmission's answer,
    // the client does not believe in the permission (decision S89.2), while B's checks already come through to A's
    // relayed base. A's answer to them is held and sent on the grant.
    // A path MTU probe meanwhile is refused, never held: what is held is sent without DONT-FRAGMENT.
    auto net = relayed_net(76U, true, false);
    net->drop_answer_to = kStunMethodCreatepermission;
    net->probe_asked = true;
    net->connect();
    net->run(60U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();
    CHECK(net->via_relay());
    CHECK(net->drop_answer_to == 0U);
    CHECK(net->sides[0].relay->held_answers() >= 1U);
    CHECK(net->probes_refused >= 1U);
    CHECK(net->probes_taken == 0U);
    CHECK(net->refused_sends == 0U);
    CHECK(net->sides[0].unpaced == 0U);
}

TEST_CASE("ICE relay: a permission the server refuses fails its pairs at once", "[net][ice][ice-relay][net-reach]")
{
    // The server's policy denies the lab's addresses as peers: every CreatePermission meets 403, and each pair from
    // a relayed base fails on that answer, within 5 s, long before a check's 39.5 s timeout. The checks toward a
    // relayed address the server will not open time out as checks; then, with no path but the relay, both sides fail.
    auto net = relayed_net(62U, true, true);
    net->lab_peers = false;
    net->connect();
    net->run(5U * kSecond);
    usize relayed_pairs = 0U;
    for (const Side& side : net->sides)
    {
        for (usize index = 0U; index < side.agent->pair_count(); ++index)
        {
            const IcePairInfo pair = side.agent->pair_info(index);
            if (pair.local.type == IceCandidateType::Relayed)
            {
                ++relayed_pairs;
                CHECK(pair.state == IcePairState::Failed);
            }
        }
    }
    CHECK(relayed_pairs >= 4U); // each relayed base to the peer's host, reflexive and relayed candidates
    net->run(120U * kSecond, [&] { return net->ended(); });
    REQUIRE(net->ended());
    for (const Side& side : net->sides)
    {
        CHECK(side.agent->failure() == IceFailure::NoPath);
    }
    CHECK(net->refused_sends == 0U);
    CHECK(net->turn->counters().to_peer == 0U);
    CHECK(net->turn->counters().refused > 0U);
}

TEST_CASE("ICE relay: a server without the resources for an allocation is asked by Binding instead",
          "[net][ice][ice-relay][net-reach]")
{
    // Section 5.1.1.2: one allocation per user, and both sides are alice. B's Allocate meets 486, and B's gatherer
    // asks the TURN server for B's mapping by Binding: a server-reflexive candidate toward it (B's NAT is symmetric, so
    // it differs from the STUN server's). A's relay alone carries the session.
    auto net = relayed_net(64U, true, true);
    net->turn_config.user_allocations = 1U;
    net->sides[1].turn_user = "alice";
    net->sides[1].turn_password = "wonderland";
    net->connect();
    net->run(60U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();
    CHECK(net->turn->counters().bindings >= 1U);
    CHECK(net->turn->allocations() == 1U);
    usize reflexive = 0U;
    for (const IceCandidate& candidate : net->sides[1].signalled)
    {
        reflexive += (candidate.type == IceCandidateType::ServerReflexive) ? 1U : 0U;
        CHECK(candidate.type != IceCandidateType::Relayed);
    }
    CHECK(reflexive == 2U); // the STUN server's mapping and the TURN server's
    CHECK(net->sides[1].relay->done(0U));
}

TEST_CASE("ICE relay: an Allocate whose end leaves unknown whether it made the allocation tells its users at once, "
          "and a user joining has it made anew once its delete is answered",
          "[net][ice][ice-relay][net-reach]")
{
    // A's authenticated Allocate makes the allocation, its success is lost, and an altered copy draws the server's
    // 401 under its ID: the client deletes what it may have made (S91 decision 4). A's gathering ends without a
    // relayed candidate while that delete is on the wire; once it is answered, a user joining has the allocation made
    // anew, which meets no 437.
    auto net = relayed_net(88U, true, false);
    net->drop_answer_to = kStunMethodAllocate;
    net->alter_to_turn = kStunMethodAllocate;
    net->connect();
    IceRelay& relay = *net->sides[0].relay;
    net->run(10U * kSecond, [&] { return relay.done(0U); });
    REQUIRE(relay.done(0U));
    CHECK(net->alter_to_turn == 0U);
    CHECK(net->turn->allocations() == 1U); // told before the delete was answered
    net->run(net->now + 5U * kSecond, [&] { return net->turn->allocations() == 0U; });
    CHECK(net->turn->allocations() == 0U);
    for (const IceCandidate& candidate : net->sides[0].signalled)
    {
        CHECK(candidate.type != IceCandidateType::Relayed);
    }
    relay.leave(0U, net->now);
    REQUIRE(relay.join(0U, net->sides[0].pacer, net->sides[0].gatherer.get()));
    net->run(net->now + 10U * kSecond, [&] { return relay.done(0U); });
    CHECK(relay.done(0U));
    CHECK(net->turn->allocations() == 1U); // a 437 would have made none
}

TEST_CASE("ICE relay: completion binds the selected pair's channel and deletes the other allocations 3 s later",
          "[net][ice][ice-relay][net-reach]")
{
    auto net = relayed_net(66U, true, true);
    net->connect();
    net->run(60U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    REQUIRE(net->via_relay());
    usize selected = 0U;
    for (Side& side : net->sides)
    {
        Endpoint base;
        Endpoint remote;
        REQUIRE(side.agent->selected(base, remote));
        selected += (side.relay->client(base) != nullptr) ? 1U : 0U;
    }
    // Consent runs over the selected pairs for two minutes; past release_ns only the selected allocations stay, and
    // each binds its channel to the remote and keeps that permission alone.
    net->run(net->now + 120U * kSecond);
    REQUIRE(net->completed());
    net->check_path();
    CHECK(net->turn->allocations() == selected);
    for (Side& side : net->sides)
    {
        Endpoint base;
        Endpoint remote;
        REQUIRE(side.agent->selected(base, remote));
        const TurnClient* client = side.relay->client(base);
        if (client != nullptr)
        {
            CHECK(client->channel(remote, net->now) != 0U);
            CHECK(client->state() == TurnClientState::Allocated);
        }
    }
    CHECK(net->turn->counters().no_channel == 0U);
}

TEST_CASE("ICE relay: a challenge's retry takes a Ta slot of its own, and the deletes and the channel the host's floor",
          "[net][ice][ice-relay][net-reach]")
{
    // Every Allocate meets a 401 (long-term credentials) a round trip of 40 ms after it left, inside Ta: section
    // 5.1.1.2 makes its retry a new transaction of the session's Ta. A has two host addresses, so two allocations;
    // completion's ChannelBind, the unselected allocation's delete 3 s later and the session's release then go a host
    // floor apart, as every other request of the side does.
    auto net = relayed_net(74U, true, true);
    net->sides[0].host_count = 2U;
    net->sides[0].hosts[1] = endpoint("10.0.0.2:5001");
    for (Side& side : net->sides)
    {
        side.floored = true;
    }
    net->connect();
    net->run(60U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();
    REQUIRE(net->via_relay());
    CHECK(net->sides[0].relay->relay_count() == 2U);
    for (Side& side : net->sides)
    {
        CHECK(side.unpaced == 0U);
        for (const IceCandidate& candidate : side.signalled)
        {
            const TurnClient* client =
                (candidate.type == IceCandidateType::Relayed) ? side.relay->client(candidate.address) : nullptr;
            if (client != nullptr)
            {
                CHECK(client->counters().paced >= 1U); // the retry waited for Ta
            }
        }
    }
    CHECK(net->turn->allocations() == 3U);
    net->run(net->now + 5U * kSecond);
    REQUIRE(net->completed());
    for (Side& side : net->sides)
    {
        side.relay->release(net->now);
    }
    net->run(net->now + 5U * kSecond);
    CHECK(net->turn->allocations() == 0U);
    for (const Side& side : net->sides)
    {
        CHECK(side.unfloored == 0U);
        CHECK(side.started.size() >= 8U);
    }
}

TEST_CASE("ICE relay: the TURN client's keepalives hold its NAT binding until the peer's credentials come",
          "[net][ice][ice-relay][net-reach]")
{
    // Both NATs forget a mapping after 30 s of silence, and the credentials come a minute after gathering. With the
    // keepalive every 15 s the relayed candidates still work; without it the next request leaves from a new mapping,
    // the server holds no allocation there (437), and with no path but the relay both sides fail.
    for (const u64 keepalive : {15U * kSecond, u64{0U}})
    {
        auto net = relayed_net(68U, true, true);
        for (Side& side : net->sides)
        {
            side.nat.timeout = 30U * kSecond;
            side.turn_config.keepalive_ns = keepalive;
        }
        net->connect(false);
        net->run(60U * kSecond);
        net->signal(0U, true, false, false);
        net->signal(1U, true, false, false);
        net->run(180U * kSecond, [&] { return net->ended(); });
        INFO("keepalive every " << keepalive / kSecond << " s");
        if (keepalive != 0U)
        {
            REQUIRE(net->completed());
            net->check_path();
            CHECK(net->via_relay());
        }
        else
        {
            CHECK(net->sides[0].agent->state() == IceState::Failed);
            CHECK(net->sides[1].agent->state() == IceState::Failed);
        }
    }
}

TEST_CASE("ICE relay: a host address that leaves loses its relayed candidates, failing a session selected on one",
          "[net][ice][ice-relay][net-reach]")
{
    auto net = relayed_net(70U, true, false);
    net->connect();
    net->run(60U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    Endpoint base;
    Endpoint remote;
    REQUIRE(net->sides[0].agent->selected(base, remote));
    REQUIRE(net->sides[0].relay->client(base) != nullptr);
    const Endpoint host = net->sides[0].hosts[0];
    CHECK(net->sides[0].relay->lose_base(host));
    CHECK(!net->sides[0].relay->lose_base(endpoint("10.9.9.9:1")));
    static_cast<void>(net->sides[0].gatherer->lose_base(host));
    static_cast<void>(net->sides[0].agent->lose_base(host, net->now));
    net->run(net->now + kSecond);
    CHECK(net->sides[0].agent->state() == IceState::Failed);
    CHECK(net->sides[0].agent->failure() == IceFailure::BaseLost);
    CHECK(net->sides[0].relay->client(base) == nullptr); // its relayed candidate is gone
    CHECK(net->sides[0].relay->permission(base, remote.address) == IcePermission::Refused);
    u8 bytes[4] = {};
    CHECK(net->sides[0].relay->send(base, remote, bytes, Ecn::NotEct, net->now) == TurnSend::NoAllocation);
}

TEST_CASE("ICE relay: loss, duplication, reordering and jitter", "[net][ice][ice-relay][net-reach]")
{
    // Under loss a peer's check can reach a relayed base after the server installed its permission and before the
    // answer reaches the client: the agent's answer is held, and sent on the grant (the case above proves it).
    for (u8 seed = 0U; seed < 8U; ++seed)
    {
        auto net = relayed_net(static_cast<u8>(80U + 2U * seed), true, (seed & 1U) != 0U);
        net->loss_percent = 10U;
        net->duplicate_percent = 10U;
        net->jitter = 40U * kMs;
        net->random ^= seed;
        net->connect();
        net->run(120U * kSecond, [&] { return net->completed(); });
        INFO("seed " << int(seed));
        REQUIRE(net->completed());
        net->check_path();
        CHECK(net->via_relay());
        CHECK(net->refused_sends == 0U);
        for (const Side& side : net->sides)
        {
            CHECK(side.unpaced == 0U);
        }
    }
}

namespace
{

// A message on a stream entry's connection, padded as the host writes it.
struct Piece
{
    u32 entry = 0U;
    u8 bytes[512] = {};
    usize size = 0U;
};

// The server's listener the stream connections arrive on, as a host numbers its listeners.
constexpr u16 kConnectionListener = 9U;

// One relay and S85's server with nothing between: each datagram handed across at once. A stream server's entries are
// connections of their own, each from its base's address at a port of its own, every message on them whole and
// padded both ways (RFC 8656 section 12.5) and nothing carried once either end closed one.
struct Pump final : IceRelayOutput, TurnServerOutput
{
    void to_server(const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        static_cast<void>(server);
        static_cast<void>(ecn);
        ++datagrams;
        channel_data += (!bytes.empty() && (bytes[0] & 0xC0U) == 0x40U) ? 1U : 0U;
        const ConstSpan<u8> refusal = forge.refuse(bytes, faults);
        if (!refusal.empty())
        {
            judge(refusal);
            put(down, base, refusal);
            return;
        }
        put(up, base, bytes);
    }
    void to_stream(u32 entry, const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes) noexcept override
    {
        static_cast<void>(server);
        REQUIRE(entry < kIceMaxRelays);
        channel_data += (!bytes.empty() && (bytes[0] & 0xC0U) == 0x40U) ? 1U : 0U;
        if (!open[entry])
        {
            open[entry] = true;
            tuple[entry] = Endpoint{base.address, static_cast<u16>(40000U + connections++)};
        }
        stream_put(stream_up, entry, bytes);
    }
    void end_stream(u32 entry, bool reset) noexcept override
    {
        REQUIRE(entry < kIceMaxRelays);
        CHECK(open[entry]);
        open[entry] = false;
        ends.push_back(StreamEnd{entry, reset});
        closing.push_back(tuple[entry]);
        drop(entry);
    }
    void to_client(u16 listener, const Endpoint& client, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        static_cast<void>(ecn);
        judge(bytes);
        if (listener != kConnectionListener)
        {
            put(down, Endpoint{client.address, static_cast<u16>(client.port - nat_shift)}, bytes);
            return;
        }
        for (u32 entry = 0U; entry < kIceMaxRelays; ++entry)
        {
            if (open[entry] && tuple[entry] == client)
            {
                stream_put(stream_down, entry, forge.rewrite(bytes, faults));
                return;
            }
        }
        ++strays;
    }
    static void stream_put(FixedArray<Piece, 16>& queue, u32 entry, ConstSpan<u8> bytes)
    {
        REQUIRE(!queue.full());
        REQUIRE(turn_stream_bytes(bytes.size()) <= sizeof(Piece::bytes));
        Piece piece;
        piece.entry = entry;
        std::memcpy(piece.bytes, bytes.data(), bytes.size());
        piece.size = turn_stream_bytes(bytes.size()); // zeros to four
        queue.push_back(piece);
    }
    // What entry `entry`'s connection carried that neither end took is gone with it.
    void drop(u32 entry)
    {
        for (FixedArray<Piece, 16>* queue : {&stream_up, &stream_down})
        {
            const FixedArray<Piece, 16> held = *queue;
            queue->clear();
            for (const Piece& piece : held)
            {
                if (piece.entry != entry)
                {
                    queue->push_back(piece);
                }
            }
        }
    }
    // Entry `entry`'s connection ends at the server or on the wire, and the host tells the relay.
    void cut(IceRelay& relay, TurnServer& server, u32 entry, u64 now)
    {
        REQUIRE(open[entry]);
        open[entry] = false;
        drop(entry);
        server.on_closed(kConnectionListener, tuple[entry], now);
        const usize told = ends.size();
        CHECK(relay.on_stream_closed(entry, now));
        CHECK(ends.size() == told); // the owner's own report draws no end_stream
        CHECK(!relay.on_stream_closed(entry, now));
    }
    // Counts an answer to a ChannelBind that is not a challenge.
    void judge(ConstSpan<u8> answer)
    {
        StunMessage message;
        StunAttribute attribute;
        StunErrorCode error;
        if (message.parse(answer) == StunRefusal::None && message.method() == kStunMethodChannelbind)
        {
            const bool challenge = message.klass() == StunClass::Error &&
                                   message.find(kStunAttributeErrorCode, attribute) &&
                                   stun_read_error_code(attribute, error) &&
                                   (error.code == kStunErrorUnauthenticated || error.code == kStunErrorStaleNonce);
            binds += challenge ? 0U : 1U;
        }
    }
    void to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn ecn, bool df) noexcept override
    {
        static_cast<void>(bytes);
        static_cast<void>(ecn);
        static_cast<void>(df);
        peer_relay = relay;
        peer_to = peer;
        ++to_peer_count;
    }
    static void put(FixedArray<Datagram, 16>& queue, const Endpoint& at, ConstSpan<u8> bytes)
    {
        REQUIRE(!queue.full());
        REQUIRE(bytes.size() <= sizeof(Datagram::bytes));
        Datagram datagram;
        datagram.from = at;
        std::memcpy(datagram.bytes, bytes.data(), bytes.size());
        datagram.size = bytes.size();
        queue.push_back(datagram);
    }
    // Every datagram across until none is left; the relay's events kept, a peer's data in `data` when it comes.
    void exchange(IceRelay& relay, TurnServer& server, u64 now, IceRelayed* data = nullptr)
    {
        while (!up.empty() || !down.empty() || !stream_up.empty() || !stream_down.empty() || !closing.empty())
        {
            for (const Endpoint& client : closing)
            {
                server.on_closed(kConnectionListener, client, now);
            }
            closing.clear();
            const FixedArray<Piece, 16> written = stream_up;
            stream_up.clear();
            for (const Piece& piece : written)
            {
                server.on_client(kConnectionListener, tuple[piece.entry], ConstSpan<u8>(piece.bytes, piece.size),
                                 Ecn::NotEct, now);
            }
            const FixedArray<Piece, 16> read = stream_down;
            stream_down.clear();
            for (const Piece& piece : read)
            {
                if (deaf || !open[piece.entry])
                {
                    continue;
                }
                IceRelayed out;
                const IceRelayResult result =
                    relay.on_stream(piece.entry, ConstSpan<u8>(piece.bytes, piece.size), now, out);
                CHECK(result != IceRelayResult::Ignored);
                if (result == IceRelayResult::Data && data != nullptr)
                {
                    *data = out;
                }
            }
            for (const Datagram& datagram : up)
            {
                const Endpoint mapped{datagram.from.address, static_cast<u16>(datagram.from.port + nat_shift)};
                server.on_client(0U, mapped, ConstSpan<u8>(datagram.bytes, datagram.size), Ecn::NotEct, now);
            }
            up.clear();
            FixedArray<Datagram, 16> arrived = down;
            down.clear();
            for (const Datagram& datagram : arrived)
            {
                IceRelayed out;
                const IceRelayResult result = relay.on_datagram(
                    datagram.from, turn_server(), ConstSpan<u8>(datagram.bytes, datagram.size), Ecn::NotEct, now, out);
                CHECK(result != IceRelayResult::Ignored);
                if (result == IceRelayResult::Data && data != nullptr)
                {
                    *data = out;
                }
            }
        }
        CHECK(strays == 0U);
        IceRelayEvent event;
        while (drain && relay.next(0U, event))
        {
            REQUIRE(!events.full());
            events.push_back(event);
        }
    }
    FixedArray<Datagram, 16> up;
    FixedArray<Datagram, 16> down;
    FixedArray<IceRelayEvent, 8> events;
    bool drain = true; // user 0's events into `events`
    u32 peer_relay = 0U;
    Endpoint peer_to;
    u32 to_peer_count = 0U;
    crd::net::testing::AnswerForge forge; // requests the server never sees, answered with errors
    u32 faults = 0U;                      // a forge that did not fit
    u32 binds = 0U;                       // answers to ChannelBind, a challenge's (401, 438) not counted
    u32 channel_data = 0U;                // ChannelData messages to the server
    u16 nat_shift = 0U;                   // a NAT before the server: a base's port this much higher there
    u32 datagrams = 0U;                   // to_server's
    struct StreamEnd
    {
        u32 entry = 0U;
        bool reset = false;
    };
    FixedArray<Piece, 16> stream_up;
    FixedArray<Piece, 16> stream_down;
    bool open[kIceMaxRelays] = {};
    Endpoint tuple[kIceMaxRelays];    // each open connection's address at the server
    u32 connections = 0U;             // made
    FixedArray<StreamEnd, 16> ends;   // end_stream's
    FixedArray<Endpoint, 16> closing; // connections the relay ended, for the server to learn
    bool deaf = false;                // the server's stream messages are lost on the way (a connection that hangs)
    u32 strays = 0U;                  // the server's stream messages for no open connection
};

TurnClientConfig alice_at_turn()
{
    return crd::net::testing::first_user_entry(turn_server());
}

} // namespace

TEST_CASE("ICE relay: a relayed address identical to a host candidate is discarded", "[net][ice][ice-relay][net-reach]")
{
    // Section 5.1.1.2's rare case: the server relays from the very address a host candidate holds (192.0.2.21:49152,
    // its first relay). The other base's allocation is the only relayed candidate.
    Pump pump;
    TurnServerConfig server_config;
    server_config.auth = crd::net::testing::auth_config();
    LabRelays relays;
    TurnServer server(*crd::memory::default_allocator(), server_config, relays, pump);
    const TurnClientConfig turn = alice_at_turn();
    IceRelayConfig config;
    config.allocator = crd::memory::default_allocator();
    config.servers = ConstSpan<TurnClientConfig>(&turn, 1U);
    IceRelay relay(config, pump);
    REQUIRE(relay.ready());
    IcePacer pacer;
    REQUIRE(relay.join(0U, pacer, nullptr));
    for (const Endpoint& address : {relayed_at(0U), endpoint("10.0.0.1:5000")})
    {
        IceGathered host;
        host.address = address;
        host.base = address;
        REQUIRE(relay.add_base(host));
    }
    for (u64 now = 0U; now < 2U * kSecond; now += 10U * kMs)
    {
        relay.poll(now);
        pump.exchange(relay, server, now);
    }
    CHECK(server.allocations() == 2U);
    REQUIRE(pump.events.size() == 1U);
    CHECK(pump.events[0].candidate.address == relayed_at(1U));
    CHECK(relay.done(0U));
}

TEST_CASE("ICE relay: a dual allocation's relayed candidates, each relaying its own family",
          "[net][ice][ice-relay][net-reach]")
{
    // RFC 8656's dual allocation: an IPv4 and an IPv6 relayed address from one Allocate, each a relayed candidate of
    // its own preference whose related address (RFC 8839 section 5.1's rel-addr) is the Allocate's mapped address.
    Pump pump;
    TurnServerConfig server_config;
    server_config.auth = crd::net::testing::auth_config();
    LabRelays relays;
    relays.v6 = true;
    TurnServer server(*crd::memory::default_allocator(), server_config, relays, pump);
    TurnClientConfig turn = alice_at_turn();
    turn.families = TurnFamilies::Dual;
    IceRelayConfig config;
    config.allocator = crd::memory::default_allocator();
    config.servers = ConstSpan<TurnClientConfig>(&turn, 1U);
    IceRelay relay(config, pump);
    IcePacer pacer;
    REQUIRE(relay.join(0U, pacer, nullptr));
    IceGathered host;
    host.address = endpoint("10.0.0.1:5000");
    host.base = host.address;
    REQUIRE(relay.add_base(host));
    u64 now = 0U;
    for (; now < kSecond; now += 10U * kMs)
    {
        relay.poll(now);
        pump.exchange(relay, server, now);
    }
    REQUIRE(pump.events.size() == 2U);
    const IceRelayEvent& four = pump.events[0];
    const IceRelayEvent& six = pump.events[1];
    CHECK(four.candidate.address.address.family == AddressFamily::V4);
    CHECK(six.candidate.address.address.family == AddressFamily::V6);
    CHECK(four.candidate.local_preference == 65535U);
    CHECK(six.candidate.local_preference == 65534U);
    for (const IceRelayEvent& event : pump.events)
    {
        CHECK(event.kind == IceRelayEventKind::Candidate);
        CHECK(event.candidate.type == IceCandidateType::Relayed);
        CHECK(event.candidate.base == event.candidate.address);
        CHECK(event.related == host.address); // no NAT here: the server saw the base itself
    }
    // The signalled text carries the related address as raddr and rport.
    IceCandidate candidate;
    candidate.type = IceCandidateType::Relayed;
    candidate.address = six.candidate.address;
    candidate.priority = ice_priority(IceCandidateType::Relayed, six.candidate.local_preference, 1U);
    REQUIRE(candidate.foundation.assign(text("7")));
    char line[kIceMaxCandidateText] = {};
    const usize size = write_ice_candidate(candidate, 1U, &six.related, Span<char>(line, sizeof(line)));
    REQUIRE(size != 0U);
    CHECK(std::strstr(line, " typ relay raddr 10.0.0.1 rport 5000") != nullptr);
    // An IPv6 peer through the IPv6 relayed address alone: its permission, a send, and its datagram back on it.
    const Endpoint peer = endpoint("[2001:db8::99]:7000");
    CHECK(relay.permission(six.candidate.address, peer.address) == IcePermission::Absent);
    REQUIRE(relay.ask(six.candidate.address, peer.address, now));
    pump.exchange(relay, server, now);
    CHECK(relay.permission(six.candidate.address, peer.address) == IcePermission::Granted);
    const u8 hello[] = {1U, 2U, 3U};
    CHECK(relay.send(four.candidate.address, peer, hello, Ecn::NotEct, now) == TurnSend::Family);
    REQUIRE(relay.send(six.candidate.address, peer, hello, Ecn::NotEct, now) == TurnSend::Sent);
    pump.exchange(relay, server, now);
    REQUIRE(pump.to_peer_count == 1U);
    CHECK(pump.peer_to == peer);
    server.on_peer(pump.peer_relay, peer, hello, Ecn::NotEct, now);
    IceRelayed data;
    pump.exchange(relay, server, now, &data);
    CHECK(data.base == six.candidate.address);
    CHECK(data.source == peer);
    CHECK(data.bytes.size() == sizeof(hello));
    // Completion on the IPv6 relayed address binds the peer's channel: a route from that relayed socket alone, never
    // from its IPv4 sibling of the same allocation (a datagram there would leave the server from the other address).
    relay.complete(0U, six.candidate.address, peer, now);
    for (u64 end = now + kSecond; now < end; now += 10U * kMs)
    {
        relay.poll(now);
        pump.exchange(relay, server, now);
    }
    const crd::isize v6 = relay.relayed_socket(six.candidate.address);
    const crd::isize v4 = relay.relayed_socket(four.candidate.address);
    REQUIRE(v6 >= 0);
    REQUIRE(v4 == v6 - 1);
    u64 until = 0U;
    CHECK(relay.channel(static_cast<u32>(v6), peer, now, until) != 0U);
    CHECK(relay.channel(static_cast<u32>(v4), peer, now, until) == 0U);
}

namespace
{

// A relay of `users` users over S85's server, with alice's credentials, and the pump between them.
// What a Shared relay's server and client hold (S85's quotas, S86's table).
struct SharedLimits
{
    u32 user_allocations = TurnServerConfig{}.user_allocations;
    u32 server_channels = TurnServerConfig{}.channels; // per allocation: 508 past it
    u32 client_channels = TurnClientConfig{}.channels;
    bool stream = false; // the server over a stream (TurnClientConfig::stream)
};

struct Shared
{
    explicit Shared(u32 users, const SharedLimits& limits = SharedLimits{})
    {
        pump.drain = false;
        server_config.auth = crd::net::testing::auth_config();
        server_config.user_allocations = limits.user_allocations;
        server_config.channels = limits.server_channels;
        turn.channels = limits.client_channels;
        turn.stream = limits.stream;
        server = std::make_unique<TurnServer>(*crd::memory::default_allocator(), server_config, relays, pump);
        config.allocator = crd::memory::default_allocator();
        config.servers = ConstSpan<TurnClientConfig>(&turn, 1U);
        config.users = users;
        relay = std::make_unique<IceRelay>(config, pump);
        REQUIRE(relay->ready());
        host.address = endpoint("10.0.0.1:5000");
        host.base = host.address;
    }

    // `span` of polls every `step`, everything across after each.
    void run(u64 span, u64 step = 10U * kMs)
    {
        for (const u64 end = now + span; now < end; now += step)
        {
            relay->poll(now);
            pump.exchange(*relay, *server, now);
        }
    }

    // The next event of `user`, which must be one.
    IceRelayEvent next(u32 user)
    {
        IceRelayEvent event;
        REQUIRE(relay->next(user, event));
        return event;
    }

    Pump pump;
    TurnServerConfig server_config;
    LabRelays relays;
    std::unique_ptr<TurnServer> server;
    TurnClientConfig turn = alice_at_turn();
    IceRelayConfig config;
    std::unique_ptr<IceRelay> relay;
    IcePacer pacers[4];
    IceGathered host;
    u64 now = 0U;
};

} // namespace

TEST_CASE("ICE relay: sessions on one socket share its allocation, each told its candidates and completing on it with "
          "its own peer, and it is deleted once none holds it and made again for a session joining after",
          "[net][ice][ice-relay][net-reach]")
{
    // RFC 8656 section 7.2: one allocation per 5-tuple. Sessions of one host share its sockets, so a second Allocate
    // from the socket would meet 437: they share the allocation instead.
    Shared shared(3U);
    IceRelay& relay = *shared.relay;
    REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
    REQUIRE(relay.join(1U, shared.pacers[1], nullptr));
    REQUIRE(relay.add_base(shared.host));
    CHECK(!relay.done(0U));
    CHECK(!relay.done(1U));
    shared.run(kSecond);
    CHECK(shared.server->allocations() == 1U);
    CHECK(shared.server->counters().allocated == 1U);
    CHECK(shared.server->counters().refused == 1U); // the challenge alone: no 437
    // The first user's Ta paid for the Allocate and for the challenge's retry.
    CHECK(shared.pacers[0].claims == 2U);
    CHECK(shared.pacers[1].claims == 0U);
    const Endpoint relayed = shared.next(0U).candidate.address;
    const IceRelayEvent told = shared.next(1U);
    CHECK(told.kind == IceRelayEventKind::Candidate);
    CHECK(told.candidate.address == relayed);
    CHECK(told.candidate.local_preference == 65535U);
    CHECK(told.related == shared.host.address);
    IceRelayEvent event;
    CHECK(!relay.next(1U, event));
    CHECK(relay.done(0U));
    CHECK(relay.done(1U));

    // A session joining once it is made is told at once, with no Allocate and no Ta.
    const TurnClient& client = *relay.client(relayed);
    const u64 requests = client.counters().requests;
    REQUIRE(relay.join(2U, shared.pacers[2], nullptr));
    CHECK(!relay.done(2U));
    CHECK(shared.next(2U).candidate.address == relayed);
    CHECK(relay.done(2U));
    CHECK(shared.pacers[2].claims == 0U);
    CHECK(client.counters().requests == requests);

    // Each asks its own peer's permission (the union is held), and sessions 0 and 1 complete on the relayed base.
    const Endpoint peers[3] = {endpoint("198.51.100.1:7000"), endpoint("198.51.100.2:7000"),
                               endpoint("198.51.100.3:7000")};
    for (const Endpoint& peer : peers)
    {
        REQUIRE(relay.ask(relayed, peer.address, shared.now));
        shared.pump.exchange(relay, *shared.server, shared.now);
        CHECK(relay.permission(relayed, peer.address) == IcePermission::Granted);
    }
    relay.complete(0U, relayed, peers[0], shared.now);
    relay.complete(1U, relayed, peers[1], shared.now);
    shared.pump.exchange(relay, *shared.server, shared.now);
    CHECK(client.channel(peers[0], shared.now) != 0U);
    CHECK(client.channel(peers[1], shared.now) != 0U);
    // Session 2 still checks: past release_ns every permission is kept for it.
    shared.run(shared.config.release_ns + 10U * kMs);
    for (const Endpoint& peer : peers)
    {
        CHECK(relay.permission(relayed, peer.address) == IcePermission::Granted);
    }
    // It completes on a host pair: once it settles, the allocation keeps its selecting sessions' remotes alone.
    relay.complete(2U, shared.host.address, peers[2], shared.now);
    shared.run(shared.config.release_ns + 10U * kMs);
    CHECK(relay.permission(relayed, peers[0].address) == IcePermission::Granted);
    CHECK(relay.permission(relayed, peers[1].address) == IcePermission::Granted);
    CHECK(relay.permission(relayed, peers[2].address) == IcePermission::Absent);
    CHECK(shared.server->allocations() == 1U);

    // Session 0 leaves: its channel and permission go, session 1's stay refreshed past their 10 and 5 minutes.
    const u64 routes = relay.routes();
    const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
    u64 until = 0U;
    CHECK(relay.channel(number, peers[0], shared.now, until) != 0U);
    relay.leave(0U, shared.now);
    CHECK(!relay.next(0U, event));
    CHECK(!relay.done(0U));
    CHECK(relay.permission(relayed, peers[0].address) == IcePermission::Absent);
    // Its channel stays bound at the server until it expires, but is no route (a route found before it is not kept).
    CHECK(relay.routes() != routes);
    CHECK(client.channel(peers[0], shared.now) != 0U);
    CHECK(relay.channel(number, peers[0], shared.now, until) == 0U);
    CHECK(relay.channel(number, peers[1], shared.now, until) != 0U);
    // The server holds that permission until it expires, but the relay sends nothing toward a peer no session asked
    // for.
    CHECK(client.permitted(peers[0].address, shared.now));
    const u8 late[] = {1U, 2U, 3U};
    CHECK(relay.send(relayed, peers[0], late, Ecn::NotEct, shared.now) == TurnSend::NoPermission);
    CHECK(relay.send(relayed, peers[1], late, Ecn::NotEct, shared.now) == TurnSend::Sent);
    shared.run(11U * 60U * kSecond);
    CHECK(client.channel(peers[0], shared.now) == 0U);
    CHECK(client.channel(peers[1], shared.now) != 0U);
    CHECK(client.permitted(peers[1].address, shared.now));
    CHECK(!client.permitted(peers[0].address, shared.now));

    // The last session selecting it leaves: the allocation is deleted, and session 2 is told its candidate is lost.
    relay.leave(1U, shared.now);
    // A session joining while the delete is on the wire has it made again once the delete is answered, at its own
    // Ta: a new relayed address, told to every session joined.
    REQUIRE(relay.join(0U, shared.pacers[3], nullptr));
    CHECK(!relay.done(0U));
    shared.pump.exchange(relay, *shared.server, shared.now);
    CHECK(shared.server->allocations() == 0U);
    CHECK(shared.server->counters().ended == 1U);
    shared.run(kSecond);
    CHECK(shared.server->allocations() == 1U);
    CHECK(shared.server->counters().allocated == 2U);
    CHECK(shared.pacers[3].claims != 0U);
    const IceRelayEvent again = shared.next(0U);
    CHECK(again.kind == IceRelayEventKind::Candidate);
    CHECK(!(again.candidate.address == relayed));
    CHECK(relay.done(0U));
    // Session 2 looks only now: the first allocation's candidate is told lost before the second's is told.
    const IceRelayEvent lost = shared.next(2U);
    CHECK(lost.kind == IceRelayEventKind::Lost);
    CHECK(lost.candidate.address == relayed);
    const IceRelayEvent found = shared.next(2U);
    CHECK(found.kind == IceRelayEventKind::Candidate);
    CHECK(found.candidate.address == again.candidate.address);
    CHECK(!relay.next(2U, event));
}

TEST_CASE("ICE relay: a base whose socket closed frees its entry for a later base once every session was told its "
          "candidate lost, the selections on it ending with it; a base no entry is free for is refused",
          "[net][ice][ice-relay][net-reach]")
{
    // Sessions 0 and 2 complete on the first base's relayed address, each with its own peer; session 1 still checks,
    // its gatherer taking each allocation's mapped address (a NAT before the server) as a server-reflexive candidate.
    Shared shared(3U);
    shared.pump.nat_shift = 10000U;
    IceRelay& relay = *shared.relay;
    const Endpoint stun = turn_server();
    u8 seed[crd::crypto::kPrfKeyBytes] = {0x5AU};
    IceGatherConfig gather;
    gather.servers = ConstSpan<Endpoint>(&stun, 1U);
    gather.entropy_seed = ConstSpan<u8>(seed);
    gather.pacer = &shared.pacers[1];
    IceGatherer gatherer(gather);
    REQUIRE(gatherer.ready());
    for (u32 user = 0U; user < 3U; ++user)
    {
        REQUIRE(relay.join(user, shared.pacers[user], (user == 1U) ? &gatherer : nullptr));
    }
    REQUIRE(gatherer.add_base(shared.host));
    REQUIRE(relay.add_base(shared.host));
    shared.run(kSecond);
    const Endpoint relayed = shared.next(0U).candidate.address;
    CHECK(shared.next(1U).candidate.address == relayed);
    CHECK(shared.next(1U).candidate.type == IceCandidateType::ServerReflexive);
    CHECK(shared.next(2U).candidate.address == relayed);
    const Endpoint peers[2] = {endpoint("198.51.100.1:7000"), endpoint("198.51.100.2:7000")};
    for (const Endpoint& peer : peers)
    {
        REQUIRE(relay.ask(relayed, peer.address, shared.now));
        shared.pump.exchange(relay, *shared.server, shared.now);
    }
    relay.complete(0U, relayed, peers[0], shared.now);
    relay.complete(2U, relayed, peers[1], shared.now);
    shared.pump.exchange(relay, *shared.server, shared.now);
    const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
    u64 until = 0U;
    REQUIRE(relay.channel(number, peers[0], shared.now, until) != 0U);

    // Its socket closes in place: lost, forgotten (never restored), nothing sent, no route left.
    const auto heard = [&]
    {
        return shared.server->counters().answered + shared.server->counters().refused;
    };
    const u64 sent = heard();
    CHECK(relay.remove_base(shared.host.address));
    CHECK(!relay.remove_base(shared.host.address));
    CHECK(!relay.remove_base(endpoint("10.9.9.9:1")));
    CHECK(!relay.restore_base(shared.host.address, shared.now));
    CHECK(relay.relayed_socket(relayed) == -1);
    CHECK(relay.channel(number, peers[0], shared.now, until) == 0U);
    // Session 2 leaves with its selection gone: nothing of the freed entry is touched (it holds no client).
    relay.leave(2U, shared.now);
    shared.pump.exchange(relay, *shared.server, shared.now);
    CHECK(heard() == sent);
    CHECK(shared.server->allocations() == 1U); // what the server holds expires there

    // A base gained before sessions 0 and 1 looked: the entry still owes them its loss, so a new one is taken.
    IceGathered second = shared.host;
    second.address = endpoint("10.0.0.2:5000");
    second.base = second.address;
    REQUIRE(gatherer.add_base(second));
    REQUIRE(relay.add_base(second));
    CHECK(relay.relay_count() == 2U);
    for (u32 user = 0U; user < 2U; ++user)
    {
        const IceRelayEvent lost = shared.next(user);
        CHECK(lost.kind == IceRelayEventKind::Lost);
        CHECK(lost.candidate.address == relayed);
    }
    // One gained after: the freed entry, its relayed address taking the entry's number and preference on.
    IceGathered third = second;
    third.address = endpoint("10.0.0.3:5000");
    third.base = third.address;
    REQUIRE(gatherer.add_base(third));
    REQUIRE(relay.add_base(third));
    CHECK(relay.relay_count() == 2U);
    shared.run(kSecond);
    CHECK(shared.server->allocations() == 3U);
    // Each allocation's relayed candidate, then its reflexive one: the freed entry's epoch carried on, so the first
    // base's allocation told to session 1 is not taken for the third's (whose reflexive candidate would go untold).
    Endpoint reused;
    usize reflexive = 0U;
    for (usize told = 0U; told < 4U; ++told)
    {
        const IceRelayEvent found = shared.next(1U);
        CHECK(found.kind == IceRelayEventKind::Candidate);
        reflexive += (found.candidate.type == IceCandidateType::ServerReflexive) ? 1U : 0U;
        const bool first =
            found.candidate.type == IceCandidateType::Relayed && found.candidate.local_preference == 65535U;
        reused = first ? found.candidate.address : reused;
    }
    CHECK(reflexive == 2U);
    REQUIRE(relay.client(reused) != nullptr);
    CHECK(relay.client(reused)->mapped().address == third.address.address);
    CHECK(relay.relayed_socket(reused) == static_cast<crd::isize>(number));
    CHECK(relay.channel(number, peers[0], shared.now, until) == 0U);
    // Session 1 completes on a host pair: once both settle, no session selects either allocation, both deleted (a
    // selection of the closed base's kept would keep the entry's new allocation).
    relay.complete(1U, second.address, peers[1], shared.now);
    shared.run(shared.config.release_ns + 10U * kMs);
    CHECK(shared.server->allocations() == 1U);
    for (usize lost = 0U; lost < 2U; ++lost)
    {
        CHECK(shared.next(1U).kind == IceRelayEventKind::Lost);
    }
    IceRelayEvent event;
    CHECK(!relay.next(0U, event)); // told neither: nothing owed

    // Every entry taken (one server: one each), the next base is refused until one is freed; nothing is owed then.
    for (u8 last = 4U; relay.relay_count() < kIceMaxRelays; ++last)
    {
        IceGathered more = second;
        more.address = Endpoint{IpAddress::v4(10, 0, 0, last), u16{5000U}};
        more.base = more.address;
        REQUIRE(relay.add_base(more));
    }
    IceGathered refused = second;
    refused.address = endpoint("10.0.1.1:5000");
    refused.base = refused.address;
    CHECK(!relay.add_base(refused));
    REQUIRE(relay.remove_base(refused.address)); // known, though it holds no entry
    CHECK(relay.remove_base(second.address));
    CHECK(relay.add_base(refused));
    CHECK(relay.relay_count() == kIceMaxRelays);

    // A base of the other family takes a freed entry under its own server (another permissions table).
    TurnClientConfig servers[2] = {shared.turn, shared.turn};
    servers[1].server = endpoint("[2001:db8::20]:3478");
    servers[1].permissions = 3U;
    IceRelayConfig both = shared.config;
    both.servers = ConstSpan<TurnClientConfig>(servers, 2U);
    IceRelay mixed(both, shared.pump);
    REQUIRE(mixed.ready());
    REQUIRE(mixed.add_base(shared.host));
    REQUIRE(mixed.remove_base(shared.host.address));
    IceGathered six = shared.host;
    six.address = endpoint("[2001:db8::1]:5000");
    six.base = six.address;
    CHECK(mixed.add_base(six));
    CHECK(mixed.relay_count() == 1U);
    CHECK(mixed.remove_base(six.address)); // the relay ends holding a free entry
}

TEST_CASE("ICE relay: an answer runs the relay's timers at once, a peer's data leaves them to the relay's deadline, "
          "which keeps the allocation, permission and channel refreshed: every datagram arrives for 25 minutes",
          "[net][ice][ice-relay][net-reach]")
{
    // A peer's data refuses, grants and retimes nothing, so the relayed path's datagrams run no TURN timers (S89
    // decision 6, 2026-12-14), while an answer still runs them: the relay is polled here only at deadline_ns(), as a
    // host that waits for it would.
    Shared shared(1U);
    IceRelay& relay = *shared.relay;
    REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
    REQUIRE(relay.add_base(shared.host));
    shared.run(kSecond);
    const Endpoint relayed = shared.next(0U).candidate.address;
    const Endpoint peer = endpoint("198.51.100.1:7000");
    REQUIRE(relay.ask(relayed, peer.address, shared.now));
    shared.pump.exchange(relay, *shared.server, shared.now);
    relay.complete(0U, relayed, peer, shared.now);
    shared.run(shared.config.release_ns + 10U * kMs);
    const TurnClient& client = *relay.client(relayed);
    REQUIRE(client.channel(peer, shared.now) != 0U);
    const u8 hello[] = {1U, 2U, 3U};
    REQUIRE(relay.send(relayed, peer, hello, Ecn::NotEct, shared.now) == TurnSend::Sent);
    shared.pump.exchange(relay, *shared.server, shared.now);
    REQUIRE(shared.pump.to_peer_count == 1U);
    // An answer runs them: an answer held for its permission leaves when the grant arrives, not at the next poll.
    const Endpoint other = endpoint("198.51.100.2:7000");
    REQUIRE(relay.ask(relayed, other.address, shared.now));
    REQUIRE(relay.send(relayed, other, hello, Ecn::NotEct, shared.now) == TurnSend::Sent); // held
    CHECK(shared.pump.to_peer_count == 1U);
    shared.pump.exchange(relay, *shared.server, shared.now);
    CHECK(relay.permission(relayed, other.address) == IcePermission::Granted);
    CHECK(shared.pump.to_peer_count == 2U);
    CHECK(shared.pump.peer_to == other);
    const u64 requests = client.counters().requests;
    u64 sent = 0U;
    u64 delivered = 0U;
    for (const u64 end = shared.now + (25U * 60U * kSecond); shared.now < end; shared.now += 20U * kMs)
    {
        if (shared.now >= relay.deadline_ns())
        {
            relay.poll(shared.now);
            shared.pump.exchange(relay, *shared.server, shared.now);
        }
        shared.server->on_peer(shared.pump.peer_relay, peer, hello, Ecn::NotEct, shared.now);
        ++sent;
        IceRelayed data;
        shared.pump.exchange(relay, *shared.server, shared.now, &data);
        delivered += (data.source == peer && data.bytes.size() == sizeof(hello)) ? 1U : 0U;
    }
    // Nothing the server holds lapsed: every datagram came through the channel (a lapsed permission or channel drops
    // the peer's data at the server, an expired allocation every one).
    CHECK(delivered == sent);
    CHECK(client.channel(peer, shared.now) != 0U);
    CHECK(client.permitted(peer.address, shared.now));
    CHECK(shared.server->allocations() == 1U);
    // In 25 minutes the allocation (600 s) and the channel (10 minutes) are each refreshed twice at least, each
    // answered before its retransmission was due (this wire loses nothing).
    CHECK(client.counters().requests >= requests + 4U);
    CHECK(client.counters().retransmissions == 0U);
}

TEST_CASE("ICE relay: a restart's next generation takes the allocation at once and both keep the shared channel "
          "while either selects it; a session leaving hands the Allocate it paid for to the relay's own Ta",
          "[net][ice][ice-relay][net-reach]")
{
    Shared shared(2U);
    IceRelay& relay = *shared.relay;
    REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
    REQUIRE(relay.add_base(shared.host));
    shared.run(kSecond);
    const Endpoint relayed = shared.next(0U).candidate.address;
    const Endpoint peer = endpoint("198.51.100.1:7000");
    REQUIRE(relay.ask(relayed, peer.address, shared.now));
    relay.complete(0U, relayed, peer, shared.now);
    shared.run(shared.config.release_ns + 10U * kMs);
    const TurnClient& client = *relay.client(relayed);
    const u16 channel = client.channel(peer, shared.now);
    REQUIRE(channel != 0U);
    // The next generation (RFC 8445 section 9) is told the allocation at once and selects the same pair.
    REQUIRE(relay.join(1U, shared.pacers[1], nullptr));
    CHECK(shared.next(1U).candidate.address == relayed);
    CHECK(relay.done(1U));
    relay.complete(1U, relayed, peer, shared.now);
    // The previous generation leaves once its data moved: the channel stays, refreshed for the new one.
    relay.leave(0U, shared.now);
    shared.run(11U * 60U * kSecond);
    CHECK(client.channel(peer, shared.now) == channel);
    CHECK(relay.permission(relayed, peer.address) == IcePermission::Granted);
    CHECK(shared.server->allocations() == 1U);
    CHECK(shared.server->counters().allocated == 1U);
    relay.release(shared.now);
    shared.pump.exchange(relay, *shared.server, shared.now);
    CHECK(shared.server->allocations() == 0U);

    // Two sessions wait for an allocation; the one whose Ta paid for the Allocate leaves while the challenge's retry
    // waits for that Ta. The retry goes on the relay's own Ta at once, and the other session takes the candidate.
    Shared orphan(2U);
    IceRelay& second = *orphan.relay;
    REQUIRE(second.join(0U, orphan.pacers[0], nullptr));
    REQUIRE(second.join(1U, orphan.pacers[1], nullptr));
    REQUIRE(second.add_base(orphan.host));
    second.poll(0U);
    orphan.pump.exchange(second, *orphan.server, 0U);
    CHECK(orphan.pacers[0].claims == 1U);
    CHECK(orphan.server->allocations() == 0U); // challenged, its retry held for user 0's Ta
    second.leave(0U, 10U * kMs);
    CHECK(second.pacer().claims == 1U);
    orphan.now = 10U * kMs;
    orphan.pump.exchange(second, *orphan.server, orphan.now);
    CHECK(orphan.server->allocations() == 1U);
    CHECK(orphan.pacers[0].claims == 1U);
    CHECK(orphan.pacers[1].claims == 0U);
    CHECK(orphan.next(1U).kind == IceRelayEventKind::Candidate);
    CHECK(second.done(1U));

    // A base lost while its Allocate is in flight: the session waits for it no more, and is told nothing.
    Shared lost(1U);
    REQUIRE(lost.relay->join(0U, lost.pacers[0], nullptr));
    REQUIRE(lost.relay->add_base(lost.host));
    lost.relay->poll(0U);
    CHECK(!lost.relay->done(0U));
    REQUIRE(lost.relay->lose_base(lost.host.address));
    CHECK(lost.relay->done(0U));
    lost.run(kSecond);
    CHECK(lost.server->allocations() == 0U);
    CHECK(lost.relay->done(0U));

    // One allocation per user at the server: the second base's Allocate meets 486, whose minute's wait (section 7.4)
    // the client keeps. A session joining within it has that allocation tried for it, refused at once by the wait,
    // and waits for it no more: no second Allocate leaves.
    SharedLimits one_each;
    one_each.user_allocations = 1U;
    Shared quota(2U, one_each);
    REQUIRE(quota.relay->join(0U, quota.pacers[0], nullptr));
    REQUIRE(quota.relay->add_base(quota.host));
    IceGathered other = quota.host;
    other.address = endpoint("10.0.0.2:5000");
    other.base = other.address;
    REQUIRE(quota.relay->add_base(other));
    quota.run(kSecond);
    CHECK(quota.server->allocations() == 1U);
    CHECK(quota.relay->done(0U) == false); // its candidate not yet looked at
    CHECK(quota.next(0U).kind == IceRelayEventKind::Candidate);
    CHECK(quota.relay->done(0U));
    const u64 refused = quota.server->counters().refused;
    REQUIRE(quota.relay->join(1U, quota.pacers[1], nullptr));
    CHECK(!quota.relay->done(1U));
    quota.run(kSecond);
    CHECK(quota.next(1U).kind == IceRelayEventKind::Candidate);
    CHECK(quota.relay->done(1U));
    CHECK(quota.server->counters().refused == refused);
    CHECK(quota.pacers[1].claims == 1U); // the refused try's Ta
}

namespace
{

// Users 0 to `users - 1` of `shared` joined and told its host's one allocation, whose permission toward each of
// `peers` ICE asked for: the relayed address.
Endpoint allocated(Shared& shared, u32 users, ConstSpan<Endpoint> peers)
{
    IceRelay& relay = *shared.relay;
    for (u32 user = 0U; user < users; ++user)
    {
        REQUIRE(relay.join(user, shared.pacers[user], nullptr));
    }
    REQUIRE(relay.add_base(shared.host));
    shared.run(kSecond);
    const Endpoint relayed = shared.next(0U).candidate.address;
    for (u32 user = 1U; user < users; ++user)
    {
        CHECK(shared.next(user).candidate.address == relayed);
    }
    for (const Endpoint& peer : peers)
    {
        REQUIRE(relay.ask(relayed, peer.address, shared.now));
        shared.run(100U * kMs);
        REQUIRE(relay.permission(relayed, peer.address) == IcePermission::Granted);
    }
    return relayed;
}

// Whether three bytes the relay sends from `relayed` reach `peer` through the server.
bool relays_to(Shared& shared, const Endpoint& relayed, const Endpoint& peer)
{
    const u32 before = shared.pump.to_peer_count;
    const u8 data[] = {1U, 2U, 3U};
    if (shared.relay->send(relayed, peer, data, Ecn::NotEct, shared.now) != TurnSend::Sent)
    {
        return false;
    }
    shared.pump.exchange(*shared.relay, *shared.server, shared.now);
    return shared.pump.to_peer_count == before + 1U && shared.pump.peer_to == peer;
}

} // namespace

TEST_CASE("ICE relay: a selected pair's ChannelBind refused for the server's capacity (508) is asked for again each "
          "minute while the pair stays selected, its data on Send indications meanwhile, and bound once there is room",
          "[net][ice][ice-relay][net-reach]")
{
    // S89 decision 6, against S85's server binding one channel per allocation.
    SharedLimits limits;
    limits.server_channels = 1U;
    Shared shared(2U, limits);
    IceRelay& relay = *shared.relay;
    const Endpoint peers[2] = {endpoint("198.51.100.1:7000"), endpoint("198.51.100.2:7000")};
    const Endpoint relayed = allocated(shared, 2U, ConstSpan<Endpoint>(peers, 2U));
    const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
    u64 until = 0U;
    relay.complete(0U, relayed, peers[0], shared.now);
    shared.run(kSecond);
    REQUIRE(relay.channel(number, peers[0], shared.now, until) != 0U);
    const u64 routes = relay.routes();
    const u64 refused = shared.now;
    relay.complete(1U, relayed, peers[1], shared.now);
    shared.run(kSecond);
    CHECK(shared.pump.binds == 2U);
    CHECK(relay.channel(number, peers[1], shared.now, until) == 0U);
    CHECK(relay.routes() != routes); // a sender's hint is found again: no channel, so a Send indication
    u32 channel_data = shared.pump.channel_data;
    CHECK(relays_to(shared, relayed, peers[1]));
    CHECK(shared.pump.channel_data == channel_data);
    // Nothing before the minute; at it, asked again, and refused again while session 0's channel holds the room.
    shared.run(refused + TurnClient::kServerWaitNs - kSecond - shared.now);
    CHECK(shared.pump.binds == 2U);
    shared.run(2U * kSecond);
    CHECK(shared.pump.binds == 3U);
    CHECK(relay.channel(number, peers[1], shared.now, until) == 0U);
    // Session 0 leaves: its binding stays at the server until its ten minutes end (section 12). Meanwhile the data
    // keeps going as Send indications past the permission's five minutes, which the pair being selected refreshes.
    relay.leave(0U, shared.now);
    shared.run(7U * 60U * kSecond, 100U * kMs);
    CHECK(relays_to(shared, relayed, peers[1]));
    CHECK(relay.channel(number, peers[1], shared.now, until) == 0U);
    shared.run(4U * 60U * kSecond, 100U * kMs);
    CHECK(relay.channel(number, peers[1], shared.now, until) != 0U);
    CHECK(shared.pump.binds == 3U + 9U); // one each minute until the room came, at 600 s
    channel_data = shared.pump.channel_data;
    CHECK(relays_to(shared, relayed, peers[1]));
    CHECK(shared.pump.channel_data == channel_data + 1U);
    CHECK(shared.pump.faults == 0U);
}

TEST_CASE("ICE relay: a refused channel waits as its refusal says and is asked again only while its pair is selected "
          "on that allocation",
          "[net][ice][ice-relay][net-reach]")
{
    const Endpoint peers[2] = {endpoint("198.51.100.1:7000"), endpoint("198.51.100.2:7000")};
    u64 until = 0U;
    SECTION("a 500 after its four resends: a minute, then bound")
    {
        Shared shared(1U);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 1U, ConstSpan<Endpoint>(peers, 1U));
        const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
        REQUIRE(shared.pump.forge.arm(kStunMethodChannelbind, 500U, 5U));
        relay.complete(0U, relayed, peers[0], shared.now);
        shared.run(5U * kSecond);
        CHECK(shared.pump.forge.forged == 5U);
        CHECK(shared.pump.binds == 5U);
        CHECK(relay.channel(number, peers[0], shared.now, until) == 0U);
        CHECK(relays_to(shared, relayed, peers[0]));
        shared.run(TurnClient::kServerWaitNs, 100U * kMs);
        CHECK(shared.pump.binds == 6U);
        CHECK(relay.channel(number, peers[0], shared.now, until) != 0U);
    }
    SECTION("403, the server's policy for that peer: never again on the allocation; the data on Send indications")
    {
        Shared shared(1U);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 1U, ConstSpan<Endpoint>(peers, 1U));
        REQUIRE(shared.pump.forge.arm(kStunMethodChannelbind, 403U, ~0U));
        relay.complete(0U, relayed, peers[0], shared.now);
        shared.run(20U * 60U * kSecond, 100U * kMs);
        CHECK(shared.pump.binds == 1U);
        CHECK(relays_to(shared, relayed, peers[0]));
    }
    SECTION("420, a server without channels: never again")
    {
        Shared shared(1U);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 1U, ConstSpan<Endpoint>(peers, 1U));
        REQUIRE(shared.pump.forge.arm(kStunMethodChannelbind, 420U, ~0U));
        relay.complete(0U, relayed, peers[0], shared.now);
        shared.run(5U * 60U * kSecond, 100U * kMs);
        CHECK(shared.pump.binds == 1U);
    }
    SECTION("a server that always answers 508: one request a minute for an hour, the data on Send indications")
    {
        Shared shared(1U);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 1U, ConstSpan<Endpoint>(peers, 1U));
        REQUIRE(shared.pump.forge.arm(kStunMethodChannelbind, 508U, ~0U));
        relay.complete(0U, relayed, peers[0], shared.now);
        shared.run(3600U * kSecond, kSecond);
        CHECK(shared.pump.binds == 60U); // at completion, then at each of the next 59 minutes
        CHECK(relays_to(shared, relayed, peers[0]));
    }
    SECTION("two sessions on one refused pair ask once, and the one staying asks after the other leaves")
    {
        Shared shared(2U);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 2U, ConstSpan<Endpoint>(peers, 1U));
        const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
        REQUIRE(shared.pump.forge.arm(kStunMethodChannelbind, 508U, 1U));
        relay.complete(0U, relayed, peers[0], shared.now);
        relay.complete(1U, relayed, peers[0], shared.now);
        shared.run(kSecond);
        CHECK(shared.pump.binds == 1U);
        // The session whose bind went leaves: the pair stays selected by the other, which asks at the minute.
        shared.run(30U * kSecond, 100U * kMs);
        relay.leave(0U, shared.now);
        shared.run(TurnClient::kServerWaitNs, 100U * kMs);
        CHECK(shared.pump.binds == 2U);
        CHECK(relay.channel(number, peers[0], shared.now, until) != 0U);
    }
    SECTION("a session that leaves before the minute, its next generation selecting another pair, asks nothing more")
    {
        Shared shared(2U);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 2U, ConstSpan<Endpoint>(peers, 2U));
        const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
        REQUIRE(shared.pump.forge.arm(kStunMethodChannelbind, 508U, 1U));
        relay.complete(0U, relayed, peers[0], shared.now);
        shared.run(30U * kSecond, 100U * kMs);
        CHECK(shared.pump.binds == 1U);
        relay.complete(1U, relayed, peers[1], shared.now);
        relay.leave(0U, shared.now);
        shared.run(3U * TurnClient::kServerWaitNs, 100U * kMs);
        CHECK(shared.pump.binds == 2U); // the next generation's own alone
        CHECK(relay.channel(number, peers[1], shared.now, until) != 0U);
    }
    SECTION("no number free at completion: asked each minute, bound once one leaves its quiet time")
    {
        SharedLimits limits;
        limits.client_channels = 1U;
        Shared shared(2U, limits);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 2U, ConstSpan<Endpoint>(peers, 2U));
        const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
        relay.complete(0U, relayed, peers[0], shared.now);
        relay.complete(1U, relayed, peers[1], shared.now);
        shared.run(kSecond);
        CHECK(shared.pump.binds == 1U);
        CHECK(relay.channel(number, peers[1], shared.now, until) == 0U);
        // Session 0 leaves: its number is bound until its ten minutes end, then quiet for five (section 12).
        const u64 left = shared.now;
        relay.leave(0U, shared.now);
        shared.run(14U * 60U * kSecond, 100U * kMs);
        CHECK(shared.pump.binds == 1U);
        CHECK(relay.channel(number, peers[1], shared.now, until) == 0U);
        shared.run(left + 16U * 60U * kSecond - shared.now, 100U * kMs);
        CHECK(shared.pump.binds == 2U);
        CHECK(relay.channel(number, peers[1], shared.now, until) != 0U);
        CHECK(relays_to(shared, relayed, peers[1]));
    }
    SECTION("an allocation made again after the pair's was lost is not the pair's")
    {
        Shared shared(3U);
        IceRelay& relay = *shared.relay;
        const Endpoint relayed = allocated(shared, 1U, ConstSpan<Endpoint>(peers, 1U));
        REQUIRE(shared.pump.forge.arm(kStunMethodChannelbind, 508U, 1U));
        relay.complete(0U, relayed, peers[0], shared.now);
        shared.run(kSecond);
        CHECK(shared.pump.binds == 1U);
        // A restarted server holds no allocation: the next request meets 437 and the allocation ends.
        shared.server.reset();
        shared.server = std::make_unique<TurnServer>(*crd::memory::default_allocator(), shared.server_config,
                                                     shared.relays, shared.pump);
        REQUIRE(relay.join(1U, shared.pacers[1], nullptr));
        CHECK(shared.next(1U).candidate.address == relayed);
        REQUIRE(relay.ask(relayed, peers[1].address, shared.now));
        shared.run(kSecond);
        CHECK(relay.client(relayed) == nullptr);
        // A session joining has it made again; session 0's refused pair was on the old one, so nothing is bound.
        REQUIRE(relay.join(2U, shared.pacers[2], nullptr));
        shared.run(kSecond);
        CHECK(shared.server->allocations() == 1U);
        shared.run(3U * TurnClient::kServerWaitNs, 100U * kMs);
        CHECK(shared.pump.binds == 1U);
    }
}

TEST_CASE("ICE relay over a stream server: each allocation on a connection of its own from its base, its messages "
          "there alone, no server-reflexive candidate from the connection's mapping, and the connection's end ending "
          "the allocation, made anew on another for a session joining after",
          "[net][ice][ice-relay][net-reach]")
{
    // S89 decision 8 (RFC 8656 sections 3.1 and 5.1.1.2, RFC 8489 section 6.2.2). Session 1's gatherer would take the
    // allocation's mapped address as a server-reflexive candidate: over a stream it is the connection's mapping.
    SharedLimits limits;
    limits.stream = true;
    Shared shared(3U, limits);
    IceRelay& relay = *shared.relay;
    u8 seed[crd::crypto::kPrfKeyBytes] = {0x5BU};
    IceGatherConfig gather;
    gather.entropy_seed = ConstSpan<u8>(seed);
    gather.pacer = &shared.pacers[1];
    IceGatherer gatherer(gather);
    REQUIRE(gatherer.ready());
    REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
    REQUIRE(relay.join(1U, shared.pacers[1], &gatherer));
    REQUIRE(gatherer.add_base(shared.host));
    REQUIRE(relay.add_base(shared.host));
    shared.run(kSecond);
    const Endpoint relayed = shared.next(0U).candidate.address;
    CHECK(shared.next(1U).candidate.address == relayed);
    IceRelayEvent event;
    CHECK(!relay.next(1U, event));
    CHECK(relay.done(1U));
    CHECK(shared.pump.datagrams == 0U);
    CHECK(shared.pump.connections == 1U);
    CHECK(shared.pump.tuple[0].address == shared.host.address.address);
    CHECK(shared.server->allocations() == 1U);
    CHECK(shared.server->allocated(kConnectionListener, shared.pump.tuple[0]));
    CHECK(!relay.allocated_on(shared.host.address)); // no channel data of its comes on the base's UDP socket
    const u32 number = static_cast<u32>(relay.relayed_socket(relayed));
    // A datagram from the server's address on the base is not the stream allocation's, whatever it holds.
    const u8 channel[] = {0x40U, 0x00U, 0x00U, 0x00U};
    IceRelayed out;
    CHECK(relay.on_datagram(shared.host.address, turn_server(), channel, Ecn::NotEct, shared.now, out) ==
          IceRelayResult::Ignored);
    CHECK(relay.on_stream(1U, channel, shared.now, out) == IceRelayResult::Ignored); // an entry it does not hold

    // Data both ways, padded on the connection, through the channel completion binds.
    const Endpoint peer = endpoint("198.51.100.1:7000");
    REQUIRE(relay.ask(relayed, peer.address, shared.now));
    shared.pump.exchange(relay, *shared.server, shared.now);
    relay.complete(0U, relayed, peer, shared.now);
    shared.run(shared.config.release_ns + 10U * kMs);
    const TurnClient& client = *relay.client(relayed);
    u64 until = 0U;
    REQUIRE(relay.channel(number, peer, shared.now, until) != 0U);
    const u8 odd[] = {1U, 2U, 3U, 4U, 5U};
    REQUIRE(relay.send(relayed, peer, odd, Ecn::Ect0, shared.now) == TurnSend::Sent);
    shared.pump.exchange(relay, *shared.server, shared.now);
    CHECK(shared.pump.to_peer_count == 1U);
    CHECK(shared.pump.channel_data == 1U);
    const u8 three[] = {7U, 8U, 9U};
    shared.server->on_peer(shared.pump.peer_relay, peer, three, Ecn::NotEct, shared.now);
    IceRelayed data;
    shared.pump.exchange(relay, *shared.server, shared.now, &data);
    CHECK(data.base == relayed);
    CHECK(data.source == peer);
    CHECK(data.bytes.size() == sizeof(three));
    CHECK(client.counters().retransmissions == 0U);
    CHECK(shared.pump.datagrams == 0U);

    // The connection ends: the allocation with it, at both ends, each session told its candidate lost; nothing is
    // sent more and no end_stream answers the host's own report.
    shared.pump.cut(relay, *shared.server, 0U, shared.now);
    CHECK(shared.server->allocations() == 0U);
    CHECK(relay.relayed_socket(relayed) == -1);
    CHECK(relay.channel(number, peer, shared.now, until) == 0U);
    for (u32 user = 0U; user < 2U; ++user)
    {
        const IceRelayEvent lost = shared.next(user);
        CHECK(lost.kind == IceRelayEventKind::Lost);
        CHECK(lost.candidate.address == relayed);
    }
    shared.run(10U * kSecond);
    CHECK(shared.pump.connections == 1U);
    CHECK(shared.pump.ends.empty());

    // Session 2 joins: the allocation is made anew on a new connection, which the server holds as a new 5-tuple.
    REQUIRE(relay.join(2U, shared.pacers[2], nullptr));
    shared.run(kSecond);
    CHECK(shared.next(2U).kind == IceRelayEventKind::Candidate);
    CHECK(shared.pump.connections == 2U);
    CHECK(shared.server->counters().allocated == 2U);
    CHECK(shared.server->allocations() == 1U);
    CHECK(shared.server->allocated(kConnectionListener, shared.pump.tuple[0]));
    CHECK(shared.pump.datagrams == 0U);
}

TEST_CASE("ICE relay over a stream server: a server without the resources is asked for no Binding, a request "
          "unanswered for Ti resets the connection, a delete answered ends it with a FIN, and a lost base resets it, "
          "allocated anew on a new connection when the address returns",
          "[net][ice][ice-relay][net-reach]")
{
    const u8 channel[] = {0x40U, 0x00U, 0x00U, 0x00U};
    IceRelayed out;
    // Section 5.1.1.2: one allocation per user, so the second base's Allocate meets 486. Over UDP the gatherer asks
    // the server for that base's mapping by Binding; over a stream the mapping is the connection's, so none.
    for (const bool stream : {false, true})
    {
        SharedLimits limits;
        limits.stream = stream;
        limits.user_allocations = 1U;
        Shared shared(1U, limits);
        IceRelay& relay = *shared.relay;
        u8 seed[crd::crypto::kPrfKeyBytes] = {0x5CU};
        IceGatherConfig gather;
        gather.entropy_seed = ConstSpan<u8>(seed);
        gather.pacer = &shared.pacers[0];
        IceGatherer gatherer(gather);
        REQUIRE(gatherer.ready());
        REQUIRE(relay.join(0U, shared.pacers[0], &gatherer));
        IceGathered second = shared.host;
        second.address = endpoint("10.0.0.2:5000");
        second.base = second.address;
        for (const IceGathered& base : {shared.host, second})
        {
            REQUIRE(gatherer.add_base(base));
            REQUIRE(relay.add_base(base));
        }
        shared.run(2U * kSecond);
        IceRelayEvent event;
        while (relay.next(0U, event))
        {
        }
        CHECK(relay.done(0U));
        CHECK(shared.server->allocations() == 1U);
        CHECK(gatherer.binding_count() == (stream ? 0U : 1U));
        CHECK(!relay.on_stream_closed(1U, shared.now)); // ended, or no stream at all
        if (stream)
        {
            REQUIRE(shared.pump.ends.size() == 1U);
            CHECK(shared.pump.ends[0].entry == 1U);
            CHECK(!shared.pump.ends[0].reset); // a refusal: the connection ends with a FIN
        }
        else
        {
            CHECK(relay.on_stream(0U, channel, shared.now, out) == IceRelayResult::Ignored);
            CHECK(!relay.on_stream_closed(0U, shared.now));
        }
    }

    SharedLimits limits;
    limits.stream = true;
    const Endpoint peer = endpoint("198.51.100.1:7000");

    // A connection that carries nothing back: its request ends everything at Ti, sent once, and the connection is
    // reset.
    {
        Shared shared(1U, limits);
        IceRelay& relay = *shared.relay;
        REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
        REQUIRE(relay.add_base(shared.host));
        shared.run(kSecond);
        const Endpoint relayed = shared.next(0U).candidate.address;
        const u64 requests = relay.client(relayed)->counters().requests;
        shared.pump.deaf = true;
        REQUIRE(relay.ask(relayed, peer.address, shared.now));
        shared.run(39U * kSecond);
        CHECK(shared.pump.ends.empty());
        CHECK(relay.client(relayed)->counters().requests == requests + 1U);
        CHECK(relay.client(relayed)->counters().retransmissions == 0U);
        shared.run(kSecond);
        REQUIRE(shared.pump.ends.size() == 1U);
        CHECK(shared.pump.ends[0].entry == 0U);
        CHECK(shared.pump.ends[0].reset);
        CHECK(shared.next(0U).kind == IceRelayEventKind::Lost);
        CHECK(shared.server->allocations() == 0U); // the server learns the reset
        // A session joining after has it made anew on a new connection.
        shared.pump.deaf = false;
        relay.leave(0U, shared.now);
        REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
        shared.run(kSecond);
        CHECK(shared.next(0U).kind == IceRelayEventKind::Candidate);
        CHECK(shared.pump.connections == 2U);
        CHECK(shared.server->allocations() == 1U);
    }

    // The relay's release: the delete goes on the connection, and its answer ends the connection with a FIN. The
    // second time the delete is refused (403), which over UDP keeps the 5-tuple from an Allocate until the server's
    // copy would have expired; over a stream the close ended that copy, and the next allocation is on a new
    // connection.
    for (const bool refused : {false, true})
    {
        Shared shared(1U, limits);
        IceRelay& relay = *shared.relay;
        REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
        REQUIRE(relay.add_base(shared.host));
        shared.run(kSecond);
        CHECK(shared.next(0U).kind == IceRelayEventKind::Candidate);
        REQUIRE((!refused || shared.pump.forge.arm(kStunMethodRefresh, kStunErrorForbidden, 1U)));
        relay.release(shared.now);
        CHECK(shared.pump.ends.empty()); // not before the delete is answered
        shared.pump.exchange(relay, *shared.server, shared.now);
        REQUIRE(shared.pump.ends.size() == 1U);
        CHECK(!shared.pump.ends[0].reset);
        CHECK(shared.server->allocations() == 0U);
        CHECK(shared.server->counters().closed == 0U); // the server took the delete; its answer was forged
        CHECK(shared.pump.connections == 1U);
        CHECK(shared.pump.forge.count == 0U);
        REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
        shared.run(kSecond);
        CHECK(shared.next(0U).kind == IceRelayEventKind::Candidate);
        CHECK(shared.pump.connections == 2U);
        CHECK(shared.server->allocations() == 1U);
    }

    // The base's address leaves: its connection is reset at once, and the allocation ends with it. When the address
    // returns, the allocation is made anew on a new connection, never resumed by a refresh on the old 5-tuple.
    {
        Shared shared(1U, limits);
        IceRelay& relay = *shared.relay;
        REQUIRE(relay.join(0U, shared.pacers[0], nullptr));
        REQUIRE(relay.add_base(shared.host));
        shared.run(kSecond);
        const Endpoint relayed = shared.next(0U).candidate.address;
        CHECK(relay.lose_base(shared.host.address));
        REQUIRE(shared.pump.ends.size() == 1U);
        CHECK(shared.pump.ends[0].reset);
        CHECK(shared.next(0U).kind == IceRelayEventKind::Lost);
        CHECK(relay.relayed_socket(relayed) == -1);
        shared.run(5U * kSecond);
        CHECK(shared.server->allocations() == 0U);
        CHECK(shared.pump.connections == 1U); // nothing leaves the gone address
        CHECK(relay.restore_base(shared.host.address, shared.now));
        shared.run(kSecond);
        CHECK(shared.next(0U).kind == IceRelayEventKind::Candidate);
        CHECK(shared.pump.connections == 2U);
        CHECK(shared.server->counters().allocated == 2U);
        CHECK(shared.server->allocations() == 1U);
        CHECK(shared.pump.ends.size() == 1U);
    }
}

TEST_CASE("ICE relay: its bounds and refusals", "[net][ice][ice-relay][net-reach]")
{
    class Quiet final : public IceRelayOutput
    {
    public:
        void to_server(const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept override
        {
            static_cast<void>(base);
            static_cast<void>(server);
            static_cast<void>(bytes);
            static_cast<void>(ecn);
            ++sent;
        }
        void to_stream(u32 entry, const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes) noexcept override
        {
            static_cast<void>(entry);
            static_cast<void>(base);
            static_cast<void>(server);
            static_cast<void>(bytes);
            ++sent;
        }
        void end_stream(u32 entry, bool reset) noexcept override
        {
            static_cast<void>(entry);
            static_cast<void>(reset);
        }
        u32 sent = 0U;
    } quiet;
    TurnClientConfig servers[kIceMaxServers + 1U];
    for (TurnClientConfig& server : servers)
    {
        server = crd::net::testing::first_user_entry(turn_server());
    }
    IceRelayConfig config;
    config.servers = ConstSpan<TurnClientConfig>(servers, 1U);
    CHECK(!IceRelay(config, quiet).ready()); // no allocator
    config.allocator = crd::memory::default_allocator();
    config.servers = ConstSpan<TurnClientConfig>(servers, kIceMaxServers + 1U);
    CHECK(!IceRelay(config, quiet).ready());
    config.servers = ConstSpan<TurnClientConfig>(servers, 1U);
    config.users = 0U;
    CHECK(!IceRelay(config, quiet).ready());
    config.users = kIceMaxRelayUsers + 1U;
    CHECK(!IceRelay(config, quiet).ready());
    config.users = 2U;
    IceRelay relay(config, quiet);
    REQUIRE(relay.ready());
    IcePacer pacer;
    CHECK(!relay.join(2U, pacer, nullptr)); // out of range
    REQUIRE(relay.join(0U, pacer, nullptr));
    CHECK(!relay.join(0U, pacer, nullptr)); // joined
    IceGathered host;
    host.address = endpoint("10.0.0.1:5000");
    host.base = host.address;
    IceGathered reflexive = host;
    reflexive.type = IceCandidateType::ServerReflexive;
    CHECK(!relay.add_base(reflexive));
    IceGathered unbound = host;
    unbound.address.port = 0U;
    unbound.base = unbound.address;
    CHECK(!relay.add_base(unbound));
    IceGathered six;
    six.address = endpoint("[2001:db8::1]:5000");
    six.base = six.address;
    CHECK(relay.add_base(six)); // known, but no TURN server of its family: no allocation
    CHECK(relay.relay_count() == 0U);
    CHECK(relay.add_base(host));
    CHECK(!relay.add_base(host));
    CHECK(relay.relay_count() == 1U);
    CHECK(!relay.done(0U));
    CHECK(!relay.done(1U)); // not joined
    // Nothing is relayed before the Allocate's answer: no permission, no send, nothing taken from elsewhere.
    relay.poll(0U);
    CHECK(quiet.sent == 1U);
    const Endpoint peer = endpoint("198.51.100.1:7000");
    CHECK(relay.permission(endpoint("192.0.2.21:49152"), peer.address) == IcePermission::Refused);
    CHECK(!relay.ask(endpoint("192.0.2.21:49152"), peer.address, 0U));
    u8 bytes[4] = {};
    CHECK(relay.send(endpoint("192.0.2.21:49152"), peer, bytes, Ecn::NotEct, 0U) == TurnSend::NoAllocation);
    IceRelayed out;
    CHECK(relay.on_datagram(host.address, peer, bytes, Ecn::NotEct, 0U, out) == IceRelayResult::Ignored);
    CHECK(relay.on_datagram(endpoint("10.0.0.2:5000"), turn_server(), bytes, Ecn::NotEct, 0U, out) ==
          IceRelayResult::Ignored);
    CHECK(relay.on_datagram(host.address, turn_server(), bytes, Ecn::NotEct, 0U, out) == IceRelayResult::Taken);
    IceRelayEvent event;
    CHECK(!relay.next(0U, event));
    CHECK(!relay.next(1U, event));
    // Every user leaves before an answer: the Allocate is deleted, nobody is told anything more.
    relay.release(0U);
    CHECK(!relay.done(0U));
    CHECK(!relay.next(0U, event));
    CHECK(!relay.add_base(six));
    // ICE completes before an Allocate started: none starts, and no deadline waits for Ta (a busy loop until
    // release_ns, which libFuzzer found).
    IceRelay early(config, quiet);
    REQUIRE(early.join(0U, pacer, nullptr));
    REQUIRE(early.add_base(host));
    early.complete(0U, host.address, peer, 0U);
    CHECK(early.done(0U));
    CHECK(early.deadline_ns() == config.release_ns); // the release step alone
    const u32 sent = quiet.sent;
    early.poll(kSecond);
    CHECK(quiet.sent == sent);
}

TEST_CASE("ICE: gathering's keepalives keep a server-reflexive candidate usable past the NAT's timeout",
          "[net][ice][ice-gather][net-reach]")
{
    // Two port-restricted NATs forget a mapping after 30 s of silence. The peer's credentials arrive a minute after
    // gathering: only the keepalives every 15 s keep each side's server-reflexive candidate (its only path) mapped.
    for (const u64 refresh : {15U * kSecond, 3600U * kSecond})
    {
        auto net = std::make_unique<Net>(90U, 91U);
        net->live = true;
        for (usize index = 0U; index < 2U; ++index)
        {
            net->put_behind_nat(index, Behaviour::Independent, Behaviour::AddressPort);
            net->sides[index].nat.timeout = 30U * kSecond;
            net->sides[index].gather_config.refresh_ns = refresh;
        }
        net->connect(false);
        net->run(60U * kSecond);
        CHECK(net->sides[0].signalled.size() == 2U); // the host candidate and the server-reflexive one
        CHECK(net->sides[1].signalled.size() == 2U);
        net->signal(0U, true, false, false);
        net->signal(1U, true, false, false);
        net->run(120U * kSecond, [&] { return net->ended(); });
        INFO("refresh every " << refresh / kSecond << " s");
        if (refresh == 15U * kSecond)
        {
            REQUIRE(net->completed());
            net->check_path();
        }
        else
        {
            CHECK(net->sides[0].agent->state() == IceState::Failed);
            CHECK(net->sides[1].agent->state() == IceState::Failed);
        }
    }
}

TEST_CASE("ICE: gathering and checks share one Ta", "[net][ice][ice-gather][net-reach]")
{
    // Two STUN bindings' keepalives and both hosts' checks: with credentials known from the start, trickled candidates
    // are checked while gathering still runs, and every new transaction of a side keeps Ta from the one before.
    auto net = std::make_unique<Net>(92U, 93U);
    net->live = true;
    net->put_behind_nat(0U, Behaviour::Independent, Behaviour::Address);
    net->put_behind_nat(1U, Behaviour::Independent, Behaviour::Independent);
    net->sides[0].host_count = 2U;
    net->sides[0].hosts[1] = endpoint("10.0.0.2:5001");
    net->connect();
    net->run(30U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();
    for (const Side& side : net->sides)
    {
        CHECK(side.started.size() >= 3U); // gathering requests and checks
        CHECK(side.unpaced == 0U);
    }
}

TEST_CASE("ICE: role conflicts resolve to one controlling agent", "[net][ice][net-reach]")
{
    for (const IceRole role : {IceRole::Controlling, IceRole::Controlled})
    {
        for (u8 seed = 20U; seed < 28U; seed = static_cast<u8>(seed + 2U))
        {
            auto net = std::make_unique<Net>(seed, static_cast<u8>(seed + 1U), role, role);
            net->connect();
            net->run(30U * kSecond, [&] { return net->completed(); });
            REQUIRE(net->completed());
            net->check_path();
            CHECK(net->sides[0].agent->role() != net->sides[1].agent->role());
        }
    }
}

TEST_CASE("ICE: loss, duplication, reordering and jitter", "[net][ice][net-reach]")
{
    // 10% loss each way: a check's seven sends all fail with probability 0.19^7 (about 1e-5), so every seed completes
    // inside the first check's 39.5 s schedule; duplicated answers and requests change nothing.
    for (u8 seed = 30U; seed < 62U; seed = static_cast<u8>(seed + 1U))
    {
        auto net = std::make_unique<Net>(seed, static_cast<u8>(seed + 100U));
        net->put_behind_nat(0U, Behaviour::Independent, Behaviour::AddressPort);
        net->put_behind_nat(1U, Behaviour::Independent, Behaviour::Address);
        net->loss_percent = 10U;
        net->duplicate_percent = 10U;
        net->jitter = 40U * kMs; // reorders datagrams sent within 40 ms of each other
        net->random += seed;
        net->connect();
        net->run(40U * kSecond, [&] { return net->completed(); });
        REQUIRE(net->completed());
        net->check_path();
    }
}

TEST_CASE("ICE: trickled candidates and checks that arrive before the answer", "[net][ice][net-reach]")
{
    auto net = std::make_unique<Net>(70U, 71U);
    net->put_behind_nat(0U, Behaviour::Independent, Behaviour::Independent); // B's first checks get through
    net->start();
    net->gather(0U);
    net->gather(1U);
    // B has everything of A and checks at once; A knows nothing of B yet: it answers (section 7.3), learns B as peer
    // reflexive and queues a triggered check it cannot send before B's credentials arrive.
    net->signal(0U);
    net->run(300U * kMs);
    IceAgent& a = *net->sides[0].agent;
    CHECK(a.state() == IceState::Running);
    REQUIRE(a.remote_count() == 1U);
    CHECK(a.remote(0U).type == IceCandidateType::PeerReflexive);
    CHECK(a.pair_count() == 1U);
    CHECK(a.pair_info(0U).state == IcePairState::Waiting);
    CHECK(net->sides[1].agent->valid_count() == 1U); // A's answers made B's pair valid
    // Then B's credentials and its candidate (the same address: it takes the learnt one's place, RFC 8838 11 4.A).
    net->signal(1U, true, false, false);
    const IceCandidate trickled = net->sides[1].signalled[0];
    REQUIRE(a.add_remote(trickled));
    CHECK(a.remote_count() == 1U);
    CHECK(a.remote(0U).type == IceCandidateType::Host);
    CHECK(a.pair_info(0U).remote.priority == trickled.priority);
    a.end_of_remote_candidates();
    net->run(10U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();

    // Without end-of-candidates a checklist whose pairs all failed keeps running (RFC 8838 section 8); the
    // indications end it.
    auto lonely = std::make_unique<Net>(72U, 73U);
    lonely->blocked[0] = true;
    lonely->blocked[1] = true;
    lonely->start();
    lonely->gather(0U);
    lonely->gather(1U);
    lonely->signal(0U, true, true, false);
    lonely->signal(1U, true, true, false);
    lonely->run(60U * kSecond);
    CHECK(lonely->sides[0].agent->state() == IceState::Running);
    CHECK(state_of(*lonely->sides[0].agent, lonely->sides[1].hosts[0]) == IcePairState::Failed);
    lonely->sides[0].agent->end_of_remote_candidates();
    lonely->run(61U * kSecond);
    CHECK(lonely->sides[0].agent->state() == IceState::Failed);
    CHECK(lonely->sides[0].agent->failure() == IceFailure::NoPath);
    // An agent with no candidates at all fails at once once both sides are done.
    auto empty = std::make_unique<IceAgent>(IceConfig{});
    empty->end_of_local_candidates();
    empty->end_of_remote_candidates();
    u8 out[256];
    CHECK(empty->poll(0U, out).bytes.empty());
    CHECK(empty->state() == IceState::Failed);
}

TEST_CASE("ICE: forged, misrouted and conflicting answers to a check", "[net][ice][net-reach]")
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {80U};
    IceConfig config;
    config.entropy_seed = seed;
    config.role = IceRole::Controlled;
    auto agent = std::make_unique<IceAgent>(config);
    const ConstSpan<u8> peer_password = text("PeerPasswordOf22Chars+/");
    REQUIRE(agent->set_remote_credentials(text("peer"), peer_password));
    IceCandidate out;
    IceGathered host;
    host.address = endpoint("203.0.113.10:5000");
    host.base = host.address;
    REQUIRE(agent->add_local(host, out));
    IceCandidate remote;
    remote.address = endpoint("198.51.100.20:6000");
    remote.priority = 2130706431U;
    REQUIRE(remote.foundation.assign(text("1")));
    REQUIRE(agent->add_remote(remote));
    u8 storage[512];
    u8 answer[512];
    const Request first(agent->poll(0U, storage));
    CHECK(first.transmit.from == host.address);
    CHECK(first.transmit.to == remote.address);
    // The check's form: PRIORITY of a peer-reflexive candidate, ICE-CONTROLLED, USERNAME "peer:<ufrag>", SHA-1
    // integrity under the peer's password, FINGERPRINT (sections 7.1 and 7.2).
    StunAttribute attribute;
    REQUIRE(first.message.find(kStunAttributePriority, attribute));
    CHECK(attribute.value.size() == 4U);
    CHECK(first.message.find(kStunAttributeIceControlled, attribute));
    CHECK(!first.message.find(kStunAttributeIceControlling, attribute));
    CHECK(!first.message.find(kStunAttributeUseCandidate, attribute));
    CHECK(first.message.integrity() == StunIntegrity::Sha1);
    CHECK(first.message.verify(StunIntegrity::Sha1, peer_password) == StunVerdict::Valid);
    CHECK(first.message.fingerprinted());
    REQUIRE(first.message.find(kStunAttributeUsername, attribute));
    CHECK(attribute.value.size() == 13U);
    CHECK(std::memcmp(attribute.value.data(), "peer:", 5U) == 0);

    // Under another key: discarded, the check goes on. A role conflict without integrity: discarded, no switch.
    CHECK(agent
              ->on_datagram(host.address, remote.address,
                            scripted(answer, first.message, StunClass::Success, 0U, host.address, text("wrong")),
                            10U * kMs, storage)
              .bytes.empty());
    CHECK(state_of(*agent, remote.address) == IcePairState::InProgress);
    static_cast<void>(agent->on_datagram(host.address, remote.address,
                                         scripted(answer, first.message, StunClass::Error, 487U, host.address, {}),
                                         11U * kMs, storage));
    CHECK(agent->role() == IceRole::Controlled);
    CHECK(state_of(*agent, remote.address) == IcePairState::InProgress);
    // An authenticated 487: the agent takes the controlling role (it claimed controlled) and checks the pair again
    // with ICE-CONTROLLING and a new tiebreaker (section 7.2.5.1).
    u64 old_tiebreaker = 0U;
    REQUIRE(first.message.find(kStunAttributeIceControlled, attribute));
    old_tiebreaker = crd::containers::wire_load<u64>(attribute.value, 0U);
    static_cast<void>(agent->on_datagram(
        host.address, remote.address,
        scripted(answer, first.message, StunClass::Error, 487U, host.address, peer_password), 12U * kMs, storage));
    CHECK(agent->role() == IceRole::Controlling);
    CHECK(state_of(*agent, remote.address) == IcePairState::Waiting);
    const Request second(agent->poll(60U * kMs, storage));
    REQUIRE(second.message.find(kStunAttributeIceControlling, attribute));
    CHECK(crd::containers::wire_load<u64>(attribute.value, 0U) != old_tiebreaker);
    // A success from another address than the check went to fails the pair (section 7.2.5.2.1).
    static_cast<void>(agent->on_datagram(
        host.address, endpoint("198.51.100.20:6001"),
        scripted(answer, second.message, StunClass::Success, 0U, host.address, peer_password), 70U * kMs, storage));
    CHECK(state_of(*agent, remote.address) == IcePairState::Failed);
    CHECK(agent->valid_count() == 0U);
    // A response nobody asked for changes nothing.
    static_cast<void>(agent->on_datagram(
        host.address, remote.address,
        scripted(answer, second.message, StunClass::Success, 0U, host.address, peer_password), 80U * kMs, storage));
    CHECK(agent->valid_count() == 0U);
}

TEST_CASE("ICE: requests are answered, authenticated, and judged for roles and nominations", "[net][ice][net-reach]")
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {90U};
    IceConfig config;
    config.entropy_seed = seed;
    config.role = IceRole::Controlling;
    auto agent = std::make_unique<IceAgent>(config);
    IceCandidate out;
    IceGathered host;
    host.address = endpoint("203.0.113.10:5000");
    host.base = host.address;
    REQUIRE(agent->add_local(host, out));
    const Endpoint peer = endpoint("198.51.100.20:6000");
    u8 storage[512];
    u8 request[512];
    // Wrong credentials: 401 without integrity; a request on a socket the agent never gathered on: nothing.
    StunId id;
    REQUIRE(stun_new_id(id));
    {
        StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_text(kStunAttributeUsername, text("nobody:peer")));
        REQUIRE(writer.add_integrity_sha1(text("whatever")));
        REQUIRE(writer.add_fingerprint());
        const IceTransmit reply = agent->on_datagram(host.address, peer, writer.bytes(), 0U, storage);
        CHECK(error_code(reply.bytes) == 401U);
    }
    const u64 mine = 0x8000000000000000ULL;
    ConstSpan<u8> check = check_toward(request, *agent, text("peer"), 1000U, false, mine, false);
    CHECK(agent->on_datagram(endpoint("203.0.113.10:5999"), peer, check, 0U, storage).bytes.empty());
    // No PRIORITY: 400.
    {
        u8 value[8] = {};
        u8 username[16];
        std::memcpy(username, agent->local_ufrag().data(), 8U);
        std::ranges::copy(text(":peer"), username + 8U);
        StunWriter named(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(named.add(kStunAttributeIceControlled, value));
        REQUIRE(named.add_text(kStunAttributeUsername, ConstSpan<u8>(username, 13U)));
        REQUIRE(named.add_integrity_sha1(agent->local_password()));
        REQUIRE(named.add_fingerprint());
        CHECK(error_code(agent->on_datagram(host.address, peer, named.bytes(), 0U, storage).bytes) == 400U);
    }
    // A controlled peer's check before the agent knows the peer: a success with the source as XOR-MAPPED-ADDRESS, a
    // peer-reflexive remote candidate, and a triggered check queued.
    check = check_toward(request, *agent, text("peer"), 1000U, false, mine, false);
    IceTransmit reply = agent->on_datagram(host.address, peer, check, 0U, storage);
    StunMessage message;
    REQUIRE(message.parse(reply.bytes) == StunRefusal::None);
    CHECK(message.klass() == StunClass::Success);
    CHECK(message.verify(StunIntegrity::Sha1, agent->local_password()) == StunVerdict::Valid);
    Endpoint mapped;
    REQUIRE(stun_binding_address(message, {}, mapped));
    CHECK(mapped == peer);
    CHECK(reply.from == host.address);
    CHECK(reply.to == peer);
    REQUIRE(agent->remote_count() == 1U);
    CHECK(agent->remote(0U).type == IceCandidateType::PeerReflexive);
    CHECK(agent->remote(0U).priority == 1000U);
    CHECK(agent->pair_info(0U).state == IcePairState::Waiting);
    // A controlling peer with a smaller tiebreaker: 487, the agent stays controlling; a larger one: the agent yields.
    const u64 agent_tiebreaker_probe = 0U;
    check = check_toward(request, *agent, text("peer"), 1000U, true, agent_tiebreaker_probe, false);
    reply = agent->on_datagram(host.address, peer, check, 0U, storage);
    CHECK(error_code(reply.bytes) == 487U);
    REQUIRE(message.parse(reply.bytes) == StunRefusal::None);
    CHECK(message.verify(StunIntegrity::Sha1, agent->local_password()) == StunVerdict::Valid);
    CHECK(agent->role() == IceRole::Controlling);
    check = check_toward(request, *agent, text("peer"), 1000U, true, ~u64{0}, false);
    reply = agent->on_datagram(host.address, peer, check, 0U, storage);
    CHECK(error_code(reply.bytes) == 0U);
    CHECK(agent->role() == IceRole::Controlled);
    // Now controlled: a controlled peer with a larger tiebreaker gets 487; with a smaller one the agent takes control.
    check = check_toward(request, *agent, text("peer"), 1000U, false, ~u64{0}, false);
    CHECK(error_code(agent->on_datagram(host.address, peer, check, 0U, storage).bytes) == 487U);
    check = check_toward(request, *agent, text("peer"), 1000U, false, 0U, false);
    CHECK(error_code(agent->on_datagram(host.address, peer, check, 0U, storage).bytes) == 0U);
    CHECK(agent->role() == IceRole::Controlling);
}

TEST_CASE("ICE: consent freshness keeps, loses and is revoked", "[net][ice][net-reach]")
{
    auto net = std::make_unique<Net>(100U, 101U);
    net->put_behind_nat(1U, Behaviour::Independent, Behaviour::AddressPort);
    net->connect();
    net->run(10U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    const u64 completed = net->now;
    // Two minutes of consent: a request every 4 to 6 s from each side (RFC 7675 section 5.1), never lapsing.
    net->run(completed + 120U * kSecond);
    for (const Side& side : net->sides)
    {
        REQUIRE(side.agent->state() == IceState::Completed);
        REQUIRE(side.consent_sent.size() >= 20U);
        CHECK(side.consent_sent[0] - completed <= 6U * kSecond);
        u64 low = ~u64{0};
        u64 high = 0U;
        for (usize index = 1U; index < side.consent_sent.size(); ++index)
        {
            const u64 period = side.consent_sent[index] - side.consent_sent[index - 1U];
            low = (period < low) ? period : low;
            high = (period > high) ? period : high;
        }
        CHECK(low >= 4U * kSecond);
        CHECK(high <= 6U * kSecond);
        CHECK(high - low >= 500U * kMs); // drawn, not fixed
    }
    net->check_path();
    // B goes silent: A's consent lapses 30 s after its last answer and A stops (consent() false at once).
    Endpoint base;
    Endpoint remote;
    REQUIRE(net->sides[0].agent->selected(base, remote));
    net->blocked[1] = true;
    const u64 silent = net->now;
    net->run(silent + 60U * kSecond, [&] { return net->sides[0].agent->state() != IceState::Completed; });
    CHECK(net->sides[0].agent->state() == IceState::Failed);
    CHECK(net->sides[0].agent->failure() == IceFailure::ConsentExpired);
    CHECK(net->now <= silent + 30U * kSecond + 2U * net->latency);
    CHECK(net->now >= silent + 24U * kSecond); // the last answer came at most one period (6 s) before the silence
    CHECK(!net->sides[0].agent->consent(base, remote, net->now));
    CHECK(net->sides[0].agent->poll(net->now, net->out).bytes.empty());

    // An authenticated 403 to a consent request revokes at once (section 5.2); an unauthenticated one does nothing.
    auto revoked = std::make_unique<Net>(102U, 103U);
    revoked->connect();
    revoked->run(10U * kSecond, [&] { return revoked->completed(); });
    REQUIRE(revoked->completed());
    IceAgent& a = *revoked->sides[0].agent;
    u64 at = revoked->now;
    IceTransmit sent;
    while (sent.bytes.empty())
    {
        at += 10U * kMs;
        sent = a.poll(at, revoked->out);
    }
    const Request consent(sent);
    u8 answer[512];
    static_cast<void>(a.on_datagram(consent.transmit.from, consent.transmit.to,
                                    scripted(answer, consent.message, StunClass::Error, 403U, Endpoint{}, {}), at,
                                    revoked->out));
    CHECK(a.state() == IceState::Completed);
    Endpoint selected_base;
    Endpoint selected_remote;
    REQUIRE(a.selected(selected_base, selected_remote));
    CHECK(a.consent(selected_base, selected_remote, at));
    static_cast<void>(a.on_datagram(consent.transmit.from, consent.transmit.to,
                                    scripted(answer, consent.message, StunClass::Error, 403U, Endpoint{},
                                             revoked->sides[1].agent->local_password()),
                                    at, revoked->out));
    CHECK(a.state() == IceState::Failed);
    CHECK(a.failure() == IceFailure::ConsentRevoked);
    // Revoked at that instant, while the pair still carries a QUIC connection over it, which then sends nothing.
    CHECK_FALSE(a.consent(selected_base, selected_remote, at));
    CHECK(a.carries(selected_base, selected_remote));
    // The pair read backwards (the peer's address as the base) is no pair.
    const Endpoint& backwards_base = selected_remote;
    const Endpoint& backwards_remote = selected_base;
    CHECK_FALSE(a.carries(backwards_base, backwards_remote));
}

TEST_CASE("ICE: a failed nomination fails the checklist", "[net][ice][net-reach]")
{
    auto net = std::make_unique<Net>(110U, 111U);
    net->connect();
    // The controlling agent's pair becomes valid; then its peer goes silent before the nomination is answered.
    net->run(5U * kSecond, [&] { return net->sides[0].agent->valid_count() != 0U; });
    REQUIRE(net->sides[0].agent->valid_count() == 1U);
    REQUIRE(net->sides[0].agent->state() == IceState::Running);
    net->blocked[1] = true;
    net->run(60U * kSecond, [&] { return net->sides[0].agent->state() != IceState::Running; });
    CHECK(net->sides[0].agent->state() == IceState::Failed);
    CHECK(net->sides[0].agent->failure() == IceFailure::Nomination);
    CHECK(net->sides[0].agent->valid_count() == 0U);
}

TEST_CASE("ICE: after completion other bases stop answering, and a repeated nomination takes the best pair",
          "[net][ice][net-reach]")
{
    auto net = std::make_unique<Net>(120U, 121U);
    net->sides[1].host_count = 2U;
    net->sides[1].hosts[1] = endpoint("198.51.100.21:6000");
    net->connect();
    net->run(10U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    IceAgent& b = *net->sides[1].agent;
    Endpoint base;
    Endpoint remote;
    REQUIRE(b.selected(base, remote));
    const Endpoint other = (base == net->sides[1].hosts[0]) ? net->sides[1].hosts[1] : net->sides[1].hosts[0];
    u8 request[512];
    // Within three seconds both bases answer; after, only the selected one (section 8.3.1).
    const ConstSpan<u8> a_ufrag = net->sides[0].agent->local_ufrag();
    ConstSpan<u8> check = check_toward(request, b, a_ufrag, 1000U, true, 1U, false);
    CHECK(!b.on_datagram(other, remote, check, net->now + kSecond, net->out).bytes.empty());
    check = check_toward(request, b, a_ufrag, 1000U, true, 1U, false);
    CHECK(b.on_datagram(other, remote, check, net->now + 4U * kSecond, net->out).bytes.empty());
    check = check_toward(request, b, a_ufrag, 1000U, true, 1U, false);
    CHECK(!b.on_datagram(base, remote, check, net->now + 4U * kSecond, net->out).bytes.empty());
}

TEST_CASE("ICE: a run is reproducible from its seeds", "[net][ice][net-reach]")
{
    u64 transcripts[3] = {};
    const u8 seeds[3][2] = {{130U, 131U}, {130U, 131U}, {132U, 131U}};
    for (usize run = 0U; run < 3U; ++run)
    {
        auto net = std::make_unique<Net>(seeds[run][0], seeds[run][1]);
        net->put_behind_nat(0U, Behaviour::Independent, Behaviour::Address);
        net->loss_percent = 10U;
        net->connect();
        net->run(30U * kSecond);
        REQUIRE(net->completed());
        transcripts[run] = net->transcript;
    }
    CHECK(transcripts[0] == transcripts[1]);
    CHECK(transcripts[0] != transcripts[2]);
}

namespace
{
// One agent against scripted peers: a host base and remote candidates of the caller's choosing.
struct Scripted
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {};
    std::unique_ptr<IceAgent> agent;
    Endpoint host = endpoint("203.0.113.10:5000");
    u8 out[512] = {};
    u8 answer[512] = {};
    u8 request[512] = {};
    const char* peer_password = "PeerPasswordOf22Chars+/";

    Scripted(u8 seed_byte, IceRole role, usize hosts = 1U)
    {
        seed[0] = seed_byte;
        IceConfig config;
        config.entropy_seed = seed;
        config.role = role;
        agent = std::make_unique<IceAgent>(config);
        REQUIRE(agent->set_remote_credentials(text("peer"), text(peer_password)));
        for (usize index = 0U; index < hosts; ++index)
        {
            IceGathered gathered;
            gathered.address = host;
            gathered.address.port = static_cast<u16>(5000U + index);
            gathered.base = gathered.address;
            gathered.local_preference = static_cast<u16>(65535U - index);
            IceCandidate out_candidate;
            REQUIRE(agent->add_local(gathered, out_candidate));
        }
    }

    void remote(const char* address, u32 priority, const char* foundation)
    {
        IceCandidate candidate;
        candidate.address = endpoint(address);
        candidate.priority = priority;
        REQUIRE(candidate.foundation.assign(text(foundation)));
        REQUIRE(agent->add_remote(candidate));
    }

    // Answers `sent` as its peer would, from where it went to where it came from.
    void succeed(const Request& sent, u64 now)
    {
        static_cast<void>(agent->on_datagram(
            sent.transmit.from, sent.transmit.to,
            scripted(answer, sent.message, StunClass::Success, 0U, sent.transmit.from, text(peer_password)), now, out));
    }

    IceTransmit check_from(const char* source, const Endpoint& base, bool use_candidate, u64 now)
    {
        const ConstSpan<u8> check =
            check_toward(request, *agent, text("peer"), 1000U, agent->role() == IceRole::Controlled, 1U, use_candidate);
        return agent->on_datagram(base, endpoint(source), check, now, out);
    }
};
} // namespace

TEST_CASE("ICE: pairs of one foundation wait their turn and thaw on a success", "[net][ice][net-reach]")
{
    // Two bases on one IP address share a foundation (section 5.1.1.3): the better pair waits, the other is frozen
    // (section 6.1.2.6); the first one's success unfreezes it at once (section 7.2.5.3.3).
    Scripted one(140U, IceRole::Controlling, 2U);
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    REQUIRE(one.agent->pair_count() == 2U);
    const usize best = (one.agent->pair_info(0U).priority > one.agent->pair_info(1U).priority) ? 0U : 1U;
    CHECK(one.agent->pair_info(best).state == IcePairState::Waiting);
    CHECK(one.agent->pair_info(1U - best).state == IcePairState::Frozen);
    const Request first(one.agent->poll(0U, one.out));
    CHECK(first.transmit.from == one.agent->pair_info(best).local.address);
    CHECK(one.agent->pair_info(1U - best).state == IcePairState::Frozen);
    one.succeed(first, 10U * kMs);
    CHECK(one.agent->pair_info(best).state == IcePairState::Succeeded);
    CHECK(one.agent->pair_info(1U - best).state == IcePairState::Waiting);
}

TEST_CASE("ICE: a triggered check cancels the check in flight, whose answer still counts", "[net][ice][net-reach]")
{
    Scripted one(141U, IceRole::Controlled);
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    const Request first(one.agent->poll(0U, one.out));
    CHECK(one.agent->pair_info(0U).state == IcePairState::InProgress);
    // The peer's own check over the same pair: answered, and the pair queued for a triggered check (7.3.1.4).
    CHECK(!one.check_from("198.51.100.20:6000", one.host, false, 10U * kMs).bytes.empty());
    CHECK(one.agent->pair_info(0U).state == IcePairState::Waiting);
    const Request triggered(one.agent->poll(50U * kMs, one.out));
    CHECK(!(triggered.message.id() == first.message.id()));
    // The first check is never sent again (its RTO, 500 ms, passes in silence); the triggered one retransmits at its
    // own, 550 ms.
    CHECK(one.agent->poll(520U * kMs, one.out).bytes.empty());
    const Request again(one.agent->poll(550U * kMs, one.out));
    CHECK(again.message.id() == triggered.message.id());
    // The cancelled check's answer is still taken.
    one.succeed(first, 600U * kMs);
    CHECK(one.agent->pair_info(0U).state == IcePairState::Succeeded);
    CHECK(one.agent->valid_count() == 1U);
}

TEST_CASE("ICE: a check's RTO grows with the checks waiting and in progress", "[net][ice][net-reach]")
{
    // Section 14.3 (decision S81.5): RTO = MAX(500 ms, Ta x (Waiting + In-Progress)). Twenty Waiting pairs give the
    // first check a 1000 ms RTO: its first retransmission follows all twenty first checks, sent Ta apart.
    Scripted one(142U, IceRole::Controlling);
    for (u32 index = 0U; index < 20U; ++index)
    {
        char address[32];
        std::snprintf(address, sizeof(address), "198.51.100.%u:6000", 20U + index);
        char foundation[8];
        std::snprintf(foundation, sizeof(foundation), "f%u", index);
        one.remote(address, 1000U + index, foundation);
    }
    u8 first_id[kStunIdBytes] = {};
    u64 resent_at = 0U;
    usize sent = 0U;
    for (u64 at = 0U; at <= 1200U * kMs && resent_at == 0U; at += 10U * kMs)
    {
        const IceTransmit transmit = one.agent->poll(at, one.out);
        if (transmit.bytes.empty())
        {
            continue;
        }
        const Request request(transmit);
        if (sent == 0U)
        {
            std::memcpy(first_id, request.message.id().bytes, kStunIdBytes);
        }
        else if (std::memcmp(first_id, request.message.id().bytes, kStunIdBytes) == 0)
        {
            resent_at = at;
        }
        ++sent;
    }
    CHECK(resent_at == 1000U * kMs);
    CHECK(sent == 21U); // twenty first checks at 0 to 950 ms, then the retransmission
}

TEST_CASE("ICE: a peer that nominates more than once gets its best pair selected", "[net][ice][net-reach]")
{
    // Section 8.1.1: an RFC 5245 controlling peer may nominate several pairs; the controlled agent selects the
    // highest-priority nominated one. Both pairs succeed first, then the low one is nominated, then the high one.
    Scripted one(143U, IceRole::Controlled);
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    one.remote("198.51.100.30:6000", 1000U, "2");
    // The low pair's check is answered first, so the valid list holds the pairs out of priority order.
    const Request high(one.agent->poll(0U, one.out));
    const Request low(one.agent->poll(50U * kMs, one.out));
    CHECK(high.transmit.to == endpoint("198.51.100.20:6000"));
    one.succeed(low, 60U * kMs);
    one.succeed(high, 61U * kMs);
    REQUIRE(one.agent->valid_count() == 2U);
    // Before a pair is selected data may go on any valid pair; after, on the selected one only (section 12.1).
    CHECK(one.agent->consent(one.host, endpoint("198.51.100.20:6000"), 100U * kMs));
    CHECK(one.agent->consent(one.host, endpoint("198.51.100.30:6000"), 100U * kMs));
    CHECK(!one.check_from("198.51.100.30:6000", one.host, true, 200U * kMs).bytes.empty());
    CHECK(!one.agent->consent(one.host, endpoint("198.51.100.20:6000"), 200U * kMs));
    CHECK(one.agent->consent(one.host, endpoint("198.51.100.30:6000"), 200U * kMs));
    // Both pairs still carry a connection's path, the unselected one too (its sends are refused), a stranger's none.
    CHECK(one.agent->carries(one.host, endpoint("198.51.100.20:6000")));
    CHECK(one.agent->carries(one.host, endpoint("198.51.100.30:6000")));
    CHECK_FALSE(one.agent->carries(one.host, endpoint("198.51.100.40:6000")));
    Endpoint base;
    Endpoint remote;
    REQUIRE(one.agent->selected(base, remote));
    CHECK(remote == endpoint("198.51.100.30:6000"));
    CHECK(!one.check_from("198.51.100.20:6000", one.host, true, 300U * kMs).bytes.empty());
    REQUIRE(one.agent->selected(base, remote));
    CHECK(remote == endpoint("198.51.100.20:6000"));
    CHECK(!one.check_from("198.51.100.30:6000", one.host, true, 400U * kMs).bytes.empty());
    REQUIRE(one.agent->selected(base, remote));
    CHECK(remote == endpoint("198.51.100.20:6000"));
    // A username of this agent's fragment without the colon is not this session's: 401.
    u8 request[512];
    StunId id;
    REQUIRE(stun_new_id(id));
    StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
    u8 username[16];
    std::memcpy(username, one.agent->local_ufrag().data(), 8U);
    std::ranges::copy(text("xpeer"), username + 8U);
    REQUIRE(writer.add_text(kStunAttributeUsername, ConstSpan<u8>(username, 13U)));
    REQUIRE(writer.add_integrity_sha1(one.agent->local_password()));
    REQUIRE(writer.add_fingerprint());
    CHECK(
        error_code(one.agent->on_datagram(one.host, endpoint("198.51.100.20:6000"), writer.bytes(), 500U * kMs, one.out)
                       .bytes) == 401U);
}

TEST_CASE("ICE: a lite peer, another session's fragment, server errors and full tables", "[net][ice][net-reach]")
{
    // A full agent facing a lite one controls, whatever role it was given (section 6.1.1).
    u8 seed[crd::crypto::kPrfKeyBytes] = {150U};
    IceConfig lite;
    lite.entropy_seed = seed;
    lite.role = IceRole::Controlled;
    lite.peer_lite = true;
    CHECK(std::make_unique<IceAgent>(lite)->role() == IceRole::Controlling);

    // A check naming another remote fragment is answered and teaches nothing.
    Scripted one(151U, IceRole::Controlling);
    u8 request[512];
    const ConstSpan<u8> other = check_toward(request, *one.agent, text("else"), 1000U, false, 1U, false);
    StunMessage message;
    REQUIRE(message.parse(one.agent->on_datagram(one.host, endpoint("198.51.100.9:9000"), other, 0U, one.out).bytes) ==
            StunRefusal::None);
    CHECK(message.klass() == StunClass::Success);
    CHECK(one.agent->remote_count() == 0U);
    CHECK(one.agent->pair_count() == 0U);

    // A 5xx is resent in a new transaction, at most four times; the fifth fails the pair (RFC 8489 6.3.4). Each is a
    // new transaction, so Ta paces it as any other (section 14.2).
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    Request sent(one.agent->poll(0U, one.out));
    u8 answer[512];
    u64 at = 0U;
    for (u32 round = 0U; round < 4U; ++round)
    {
        static_cast<void>(one.agent->on_datagram(
            sent.transmit.from, sent.transmit.to,
            scripted(answer, sent.message, StunClass::Error, 500U, Endpoint{}, text(one.peer_password)), at + kMs,
            one.out));
        const u64 due = at + 50U * kMs;
        CHECK(one.agent->deadline_ns() == due);
        CHECK(one.agent->poll(due - 1U, one.out).bytes.empty());
        const StunId previous = sent.message.id();
        sent.take(one.agent->poll(due, one.out));
        CHECK(!(sent.message.id() == previous));
        at = due;
    }
    static_cast<void>(one.agent->on_datagram(
        sent.transmit.from, sent.transmit.to,
        scripted(answer, sent.message, StunClass::Error, 503U, Endpoint{}, text(one.peer_password)), at + kMs,
        one.out));
    CHECK(one.agent->pair_info(0U).state == IcePairState::Failed);

    // Under the pair limit a Failed pair gives its room to a newcomer, even one of lower priority (RFC 8838 item 6).
    u8 limit_seed[crd::crypto::kPrfKeyBytes] = {152U};
    IceConfig config;
    config.entropy_seed = limit_seed;
    config.max_pairs = 1U;
    auto limited = std::make_unique<IceAgent>(config);
    IceGathered host;
    host.address = endpoint("203.0.113.10:5000");
    host.base = host.address;
    IceCandidate out;
    REQUIRE(limited->add_local(host, out));
    REQUIRE(limited->set_remote_credentials(text("peer"), text(one.peer_password)));
    IceCandidate remote;
    remote.address = endpoint("198.51.100.20:6000");
    remote.priority = 2000U;
    REQUIRE(remote.foundation.assign(text("1")));
    REQUIRE(limited->add_remote(remote));
    const Request lone(limited->poll(0U, one.out));
    static_cast<void>(limited->on_datagram(
        lone.transmit.from, lone.transmit.to,
        scripted(answer, lone.message, StunClass::Error, 400U, Endpoint{}, text(one.peer_password)), kMs, one.out));
    REQUIRE(limited->pair_info(0U).state == IcePairState::Failed);
    remote.address.port = 6001U;
    remote.priority = 1000U;
    REQUIRE(limited->add_remote(remote));
    REQUIRE(limited->pair_count() == 1U);
    CHECK(limited->pair_info(0U).remote.address == remote.address);
    CHECK(limited->pair_info(0U).state == IcePairState::Waiting);

    // A full local table: a success whose mapped address would be a new peer-reflexive candidate fails the pair.
    u8 full_seed[crd::crypto::kPrfKeyBytes] = {153U};
    config.entropy_seed = full_seed;
    config.max_pairs = kIceMaxPairs;
    auto full = std::make_unique<IceAgent>(config);
    for (usize index = 0U; index < kIceMaxLocal; ++index)
    {
        IceGathered gathered;
        gathered.address = endpoint("203.0.113.10:5000");
        gathered.address.port = static_cast<u16>(5000U + index);
        gathered.base = gathered.address;
        gathered.local_preference = static_cast<u16>(65535U - index);
        REQUIRE(full->add_local(gathered, out));
    }
    CHECK(!full->add_local(host, out));
    REQUIRE(full->set_remote_credentials(text("peer"), text(one.peer_password)));
    remote.address.port = 6000U;
    REQUIRE(full->add_remote(remote));
    const Request first(full->poll(0U, one.out));
    static_cast<void>(full->on_datagram(
        first.transmit.from, first.transmit.to,
        scripted(answer, first.message, StunClass::Success, 0U, endpoint("203.0.113.1:40000"), text(one.peer_password)),
        kMs, one.out));
    CHECK(full->local_count() == kIceMaxLocal);
    CHECK(full->valid_count() == 0U);
    CHECK(state_of(*full, remote.address) == IcePairState::Failed);
}

TEST_CASE("ICE: completion cancels checks in flight, and their errors fail nothing", "[net][ice][net-reach]")
{
    Scripted one(154U, IceRole::Controlled);
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    one.remote("198.51.100.30:6000", 1000U, "2");
    const Request high(one.agent->poll(0U, one.out));
    const Request low(one.agent->poll(50U * kMs, one.out));
    one.succeed(low, 60U * kMs);
    CHECK(!one.check_from("198.51.100.30:6000", one.host, true, 70U * kMs).bytes.empty());
    REQUIRE(one.agent->state() == IceState::Completed);
    // The high pair's check, cancelled by completion, is not sent again; its authenticated error fails nothing.
    CHECK(one.agent->poll(600U * kMs, one.out).bytes.empty());
    u8 answer[512];
    static_cast<void>(one.agent->on_datagram(
        high.transmit.from, high.transmit.to,
        scripted(answer, high.message, StunClass::Error, 400U, Endpoint{}, text(one.peer_password)), 700U * kMs,
        one.out));
    CHECK(state_of(*one.agent, high.transmit.to) != IcePairState::Failed);
    CHECK(one.agent->state() == IceState::Completed);
}

TEST_CASE("ICE: a concealed host address is sent from but never signalled", "[net][ice][net-reach]")
{
    auto net = std::make_unique<Net>(160U, 161U);
    net->put_behind_nat(0U, Behaviour::Independent, Behaviour::Address);
    net->start();
    net->gather(0U, true, true);
    net->gather(1U);
    REQUIRE(net->sides[0].signalled.size() == 1U);
    CHECK(net->sides[0].signalled[0].type == IceCandidateType::ServerReflexive);
    net->signal(0U);
    net->signal(1U);
    // A pairs only through its server-reflexive candidate, whose base is the concealed host.
    for (usize index = 0U; index < net->sides[0].agent->pair_count(); ++index)
    {
        CHECK(net->sides[0].agent->pair_info(index).priority ==
              ice_pair_priority(net->sides[0].signalled[0].priority,
                                net->sides[0].agent->pair_info(index).remote.priority));
    }
    net->run(10U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    net->check_path();
    CHECK(net->sides[1].agent->remote_count() == 1U);
}

TEST_CASE("ICE: a base that leaves the host fails its pairs, and the session carries on over its other bases",
          "[net][ice][net-reach][host-watch]")
{
    auto net = std::make_unique<Net>(150U, 151U);
    net->sides[0].host_count = 2U;
    net->sides[0].hosts[1] = endpoint("203.0.113.11:5000");
    net->connect();
    IceAgent& a = *net->sides[0].agent;
    const Endpoint lost = net->sides[0].hosts[0]; // the better base
    const u64 revision = a.revision();
    REQUIRE(a.lose_base(lost, net->now));
    CHECK(a.revision() != revision);
    CHECK_FALSE(a.lose_base(lost, net->now)); // already lost
    CHECK_FALSE(a.lose_base(endpoint("203.0.113.99:5000"), net->now));
    for (usize index = 0U; index < a.pair_count(); ++index)
    {
        const IcePairInfo info = a.pair_info(index);
        CHECK((info.local.address == lost) == (info.state == IcePairState::Failed));
    }
    // B's checks toward the lost base go unanswered (they time out); A completes over its other base.
    net->run(10U * kSecond, [&] { return net->completed(); });
    REQUIRE(net->completed());
    Endpoint base;
    Endpoint remote;
    REQUIRE(a.selected(base, remote));
    CHECK(base == net->sides[0].hosts[1]);
    CHECK(a.state() == IceState::Completed);
    u8 request[512];
    const ConstSpan<u8> b_ufrag = net->sides[1].agent->local_ufrag();
    ConstSpan<u8> check = check_toward(request, a, b_ufrag, 1000U, false, 1U, false);
    CHECK(a.on_datagram(lost, remote, check, net->now, net->out).bytes.empty());
    check = check_toward(request, a, b_ufrag, 1000U, false, 1U, false);
    CHECK(!a.on_datagram(base, remote, check, net->now, net->out).bytes.empty());

    // A lost base takes no candidate on it, and its own does not come back in this generation.
    auto fresh = std::make_unique<Net>(152U, 153U);
    fresh->start();
    IceAgent& agent = *fresh->sides[0].agent;
    IceGathered hosts[2];
    for (usize index = 0U; index < 2U; ++index)
    {
        hosts[index].address = endpoint(index == 0U ? "10.0.0.1:5000" : "10.0.1.1:5001");
        hosts[index].base = hosts[index].address;
        hosts[index].local_preference = static_cast<u16>(65535U - index);
        IceCandidate out;
        REQUIRE(agent.add_local(hosts[index], out));
    }
    REQUIRE(agent.lose_base(hosts[0].address, 0U));
    IceGathered reflexive;
    reflexive.type = IceCandidateType::ServerReflexive;
    reflexive.address = endpoint("203.0.113.1:7000");
    reflexive.base = hosts[0].address;
    reflexive.server = stun_server();
    IceCandidate out;
    CHECK_FALSE(agent.add_local(reflexive, out));
    CHECK_FALSE(agent.add_local(hosts[0], out));
    reflexive.base = hosts[1].address;
    CHECK(agent.add_local(reflexive, out));
    // A remote candidate pairs with the bases left alone.
    IceCandidate peer;
    peer.address = endpoint("198.51.100.20:6000");
    peer.priority = 2130706431U;
    REQUIRE(peer.foundation.assign(text("9")));
    REQUIRE(agent.add_remote(peer));
    REQUIRE(agent.pair_count() == 1U);
    CHECK(agent.pair_info(0U).local.address == hosts[1].address);
}

TEST_CASE("ICE: a completed session keeps its selected pair when another base leaves, and fails when its own does",
          "[net][ice][net-reach][host-watch]")
{
    // Two bases on one address, both valid (the second checked first), the peer nominating the second: the selected
    // pair sits after the first base's in the valid list, which the first base's loss reorders.
    Scripted one(154U, IceRole::Controlled, 2U);
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    const Request first(one.agent->poll(0U, one.out));
    one.succeed(first, 10U * kMs);
    const Request second(one.agent->poll(60U * kMs, one.out));
    REQUIRE(!(second.transmit.from == first.transmit.from));
    one.succeed(second, 70U * kMs);
    REQUIRE(one.agent->valid_count() == 2U);
    CHECK(!one.check_from("198.51.100.20:6000", second.transmit.from, true, 80U * kMs).bytes.empty());
    REQUIRE(one.agent->state() == IceState::Completed);
    Endpoint base;
    Endpoint remote;
    REQUIRE(one.agent->selected(base, remote));
    REQUIRE(base == second.transmit.from);

    REQUIRE(one.agent->lose_base(first.transmit.from, 90U * kMs));
    CHECK(one.agent->state() == IceState::Completed);
    CHECK(one.agent->valid_count() == 1U);
    Endpoint kept_base;
    Endpoint kept_remote;
    REQUIRE(one.agent->selected(kept_base, kept_remote));
    CHECK(kept_base == base);
    CHECK(kept_remote == remote);
    CHECK(one.agent->consent(base, remote, 90U * kMs));
    CHECK_FALSE(one.agent->consent(first.transmit.from, remote, 90U * kMs));
    // Consent goes on from the selected base alone.
    const Request consent(one.agent->poll(10U * kSecond, one.out));
    CHECK(consent.transmit.from == base);
    one.succeed(consent, 10U * kSecond + kMs);
    CHECK(one.agent->consent(base, remote, 35U * kSecond));

    // The selected base leaves: the session fails at that instant, sends nothing more and grants nothing, while the
    // pair still carries the connection a QUIC host guards.
    REQUIRE(one.agent->lose_base(base, 11U * kSecond));
    CHECK(one.agent->state() == IceState::Failed);
    CHECK(one.agent->failure() == IceFailure::BaseLost);
    CHECK_FALSE(one.agent->consent(base, remote, 11U * kSecond));
    CHECK(one.agent->carries(base, remote));
    CHECK(one.agent->poll(20U * kSecond, one.out).bytes.empty());
    CHECK(one.agent->deadline_ns() == kNeverNs);
}

TEST_CASE("ICE: a base that leaves while a pair on it is being nominated fails the session on either side",
          "[net][ice][net-reach][host-watch]")
{
    // Controlling: the nomination is in flight on the lost base. Restarting is the way on (section 9): the peer may
    // already have selected the pair, so nominating another would leave the two sides on different pairs.
    Scripted controlling(155U, IceRole::Controlling, 2U);
    controlling.remote("198.51.100.20:6000", 2130706431U, "1");
    const Request check(controlling.agent->poll(0U, controlling.out));
    controlling.succeed(check, 10U * kMs);
    REQUIRE(controlling.agent->valid_count() == 1U);
    const Request nominating(controlling.agent->poll(60U * kMs, controlling.out));
    StunAttribute attribute;
    REQUIRE(nominating.message.find(kStunAttributeUseCandidate, attribute));
    REQUIRE(controlling.agent->lose_base(nominating.transmit.from, 70U * kMs));
    CHECK(controlling.agent->state() == IceState::Failed);
    CHECK(controlling.agent->failure() == IceFailure::BaseLost);

    // Controlled: the peer nominated a pair on the base before its check succeeded.
    Scripted controlled(156U, IceRole::Controlled, 2U);
    controlled.remote("198.51.100.20:6000", 2130706431U, "1");
    CHECK(!controlled.check_from("198.51.100.20:6000", controlled.host, true, 0U).bytes.empty());
    REQUIRE(controlled.agent->state() == IceState::Running);
    REQUIRE(controlled.agent->lose_base(controlled.host, 10U * kMs));
    CHECK(controlled.agent->state() == IceState::Failed);
    CHECK(controlled.agent->failure() == IceFailure::BaseLost);

    // A base no nomination touches leaves the session running.
    Scripted running(157U, IceRole::Controlled, 2U);
    running.remote("198.51.100.20:6000", 2130706431U, "1");
    CHECK(!running.check_from("198.51.100.20:6000", running.host, true, 0U).bytes.empty());
    Endpoint other = running.host;
    other.port = 5001U;
    REQUIRE(running.agent->lose_base(other, 10U * kMs));
    CHECK(running.agent->state() == IceState::Running);
}

TEST_CASE("ICE: a running session's valid pair on a lost base loses its consent at once, and the session goes on over "
          "the other base; a frozen pair of the lost base's foundation is checked next",
          "[net][ice][net-reach][host-watch]")
{
    // A valid pair the peer has not nominated: consent ends with its base, and the other base's pair, of the same
    // foundation (one address, two ports), thaws and completes.
    Scripted one(158U, IceRole::Controlled, 2U);
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    const Request first(one.agent->poll(0U, one.out));
    one.succeed(first, 10U * kMs);
    REQUIRE(one.agent->valid_count() == 1U);
    const Endpoint peer = endpoint("198.51.100.20:6000");
    REQUIRE(one.agent->consent(first.transmit.from, peer, 20U * kMs));
    REQUIRE(one.agent->lose_base(first.transmit.from, 20U * kMs));
    CHECK(one.agent->state() == IceState::Running);
    CHECK(one.agent->valid_count() == 0U);
    CHECK_FALSE(one.agent->consent(first.transmit.from, peer, 20U * kMs));
    const Request second(one.agent->poll(70U * kMs, one.out));
    CHECK(!(second.transmit.from == first.transmit.from));
    one.succeed(second, 80U * kMs);
    CHECK(!one.check_from("198.51.100.20:6000", second.transmit.from, true, 90U * kMs).bytes.empty());
    CHECK(one.agent->state() == IceState::Completed);

    // Before any check: the better pair Waiting, the other Frozen behind it; its base lost, the Frozen one goes next.
    Scripted frozen(159U, IceRole::Controlling, 2U);
    frozen.remote("198.51.100.20:6000", 2130706431U, "1");
    const usize best = (frozen.agent->pair_info(0U).priority > frozen.agent->pair_info(1U).priority) ? 0U : 1U;
    REQUIRE(frozen.agent->pair_info(1U - best).state == IcePairState::Frozen);
    REQUIRE(frozen.agent->lose_base(frozen.agent->pair_info(best).local.address, 0U));
    const Request thawed(frozen.agent->poll(0U, frozen.out));
    CHECK(thawed.transmit.from == frozen.agent->pair_info(1U - best).local.address);
}

TEST_CASE("ICE: losing every valid pair starts the nomination wait again from the next one",
          "[net][ice][net-reach][host-watch]")
{
    // The best pair's check stays unanswered (a better pair pending throughout). The second base's pair becomes valid
    // and its base is lost; the third's becomes valid after the first one's wait would have ended: the controlling
    // agent still waits the full nomination wait from it for the better pair (decision S81.6), then nominates it.
    Scripted one(160U, IceRole::Controlling, 3U);
    one.remote("198.51.100.20:6000", 2130706431U, "1");
    const Request best(one.agent->poll(0U, one.out));
    Endpoint second = one.host;
    second.port = 5001U;
    Endpoint third = one.host;
    third.port = 5002U;
    CHECK(!one.check_from("198.51.100.20:6000", second, false, 10U * kMs).bytes.empty());
    const Request triggered(one.agent->poll(50U * kMs, one.out));
    REQUIRE(triggered.transmit.from == second);
    one.succeed(triggered, 60U * kMs);
    REQUIRE(one.agent->valid_count() == 1U);
    REQUIRE(one.agent->lose_base(second, 100U * kMs));
    CHECK(!one.check_from("198.51.100.20:6000", third, false, 110U * kMs).bytes.empty());
    const Request late(one.agent->poll(150U * kMs, one.out));
    REQUIRE(late.transmit.from == third);
    one.succeed(late, 700U * kMs);
    REQUIRE(one.agent->valid_count() == 1U);
    bool nominated_early = false;
    for (u64 at = 700U * kMs; at < 1200U * kMs; at += 10U * kMs)
    {
        const IceTransmit sent = one.agent->poll(at, one.out);
        if (!sent.bytes.empty())
        {
            const Request request(sent);
            StunAttribute attribute;
            nominated_early = nominated_early || request.message.find(kStunAttributeUseCandidate, attribute);
        }
    }
    CHECK_FALSE(nominated_early);
    bool nominated = false;
    for (u64 at = 1200U * kMs; at < 1400U * kMs && !nominated; at += 10U * kMs)
    {
        const IceTransmit sent = one.agent->poll(at, one.out);
        if (!sent.bytes.empty())
        {
            const Request request(sent);
            StunAttribute attribute;
            nominated = request.message.find(kStunAttributeUseCandidate, attribute) && request.transmit.from == third;
        }
    }
    CHECK(nominated);
    CHECK(!(best.transmit.from == third));
}

namespace
{

// A lite agent (S90) on one or two host addresses, the peer's credentials given unless `credentials` is false.
struct Lite
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {};
    std::unique_ptr<IceAgent> agent;
    u8 out[512] = {};
    u8 request[512] = {};

    Lite(u8 seed_byte, const char* first, const char* second = nullptr, bool peer_lite = false,
         IceRole role = IceRole::Controlled, bool credentials = true)
    {
        seed[0] = seed_byte;
        IceConfig config;
        config.entropy_seed = seed;
        config.role = role;
        config.lite = true;
        config.peer_lite = peer_lite;
        agent = std::make_unique<IceAgent>(config);
        REQUIRE(agent->ready());
        if (credentials)
        {
            REQUIRE(agent->set_remote_credentials(text("peer"), text("PeerPasswordOf22Chars+/")));
        }
        host(first, 65535U);
        if (second != nullptr)
        {
            host(second, 65534U);
        }
    }

    void host(const char* address, u16 preference)
    {
        IceGathered gathered;
        gathered.address = endpoint(address);
        gathered.base = gathered.address;
        gathered.local_preference = preference;
        IceCandidate candidate;
        REQUIRE(agent->add_local(gathered, candidate));
    }

    // A check from `source` to `base` as a full peer of fragment `fragment` writes it.
    IceTransmit check(const char* source, const char* base, bool use_candidate, bool controlling, u64 now,
                      const char* fragment = "peer")
    {
        const ConstSpan<u8> bytes =
            check_toward(request, *agent, text(fragment), 1862270975U, controlling, 7U, use_candidate);
        return agent->on_datagram(endpoint(base), endpoint(source), bytes, now, out);
    }
};

StunClass class_of(const IceTransmit& reply)
{
    StunMessage message;
    REQUIRE(message.parse(reply.bytes) == StunRefusal::None);
    return message.klass();
}

IceCandidateType remote_type(const IceAgent& agent, const Endpoint& address)
{
    for (usize index = 0U; index < agent.remote_count(); ++index)
    {
        if (agent.remote(index).address == address)
        {
            return agent.remote(index).type;
        }
    }
    FAIL("no remote candidate at that address");
    return IceCandidateType::Host;
}

// Two lite agents' candidates exchanged and ended on both sides.
void exchange(IceAgent& a, IceAgent& b)
{
    for (usize index = 0U; index < a.local_count(); ++index)
    {
        REQUIRE(b.add_remote(a.local(index)));
    }
    for (usize index = 0U; index < b.local_count(); ++index)
    {
        REQUIRE(a.add_remote(b.local(index)));
    }
    a.end_of_local_candidates();
    a.end_of_remote_candidates();
    b.end_of_local_candidates();
    b.end_of_remote_candidates();
}

} // namespace

TEST_CASE("ICE lite: a full agent behind every NAT class, or none, completes with a public lite agent that never "
          "sends a request, and its consent checks keep both",
          "[net][ice][ice-lite][net-reach]")
{
    struct Class
    {
        Behaviour mapping;
        Behaviour filtering;
    };
    // Full cone, address restricted, port restricted, symmetric; then no NAT.
    const Class classes[] = {{Behaviour::Independent, Behaviour::Independent},
                             {Behaviour::Independent, Behaviour::Address},
                             {Behaviour::Independent, Behaviour::AddressPort},
                             {Behaviour::AddressPort, Behaviour::AddressPort}};
    u8 seed = 170U;
    for (usize kind = 0U; kind < 5U; ++kind)
    {
        INFO("class " << kind);
        // The roles given are the wrong way round: section 6.1.1 makes the full agent control.
        auto net = std::make_unique<Net>(seed, static_cast<u8>(seed + 1U), IceRole::Controlled, IceRole::Controlling);
        seed = static_cast<u8>(seed + 2U);
        net->sides[0].config.peer_lite = true;
        net->sides[1].config.lite = true;
        const bool natted = kind < 4U;
        if (natted)
        {
            net->put_behind_nat(0U, classes[kind].mapping, classes[kind].filtering);
        }
        net->connect();
        REQUIRE(net->sides[0].agent->role() == IceRole::Controlling);
        REQUIRE(net->sides[1].agent->role() == IceRole::Controlled);
        net->run(10U * kSecond, [&] { return net->completed(); });
        REQUIRE(net->completed());
        net->check_path();
        IceAgent& lite = *net->sides[1].agent;
        CHECK(net->sides[1].requests == 0U);
        CHECK(lite.pacer().claims == 0U);
        CHECK(lite.pair_count() == 1U);
        CHECK(lite.valid_count() == 1U);
        CHECK(lite.local_count() == 1U);
        CHECK(lite.local(0U).type == IceCandidateType::Host);
        // The pair the nomination came over: a symmetric NAT's mapping toward the lite host is learnt from it.
        Endpoint base;
        Endpoint remote;
        REQUIRE(lite.selected(base, remote));
        IceCandidateType expected = IceCandidateType::Host;
        if (natted)
        {
            expected = (classes[kind].mapping == Behaviour::AddressPort) ? IceCandidateType::PeerReflexive
                                                                         : IceCandidateType::ServerReflexive;
        }
        CHECK(remote_type(lite, remote) == expected);
        // A minute on: the full agent's consent requests, answered, keep the lite agent's consent (decision S90.3).
        net->run(net->now + 60U * kSecond);
        CHECK(net->completed());
        net->check_path();
        CHECK(net->sides[1].requests == 0U);
        CHECK(net->sides[0].requests > 10U);
    }
}

TEST_CASE("ICE lite: loss, duplication, reordering and jitter", "[net][ice][ice-lite][net-reach]")
{
    for (u8 seed = 190U; seed < 222U; seed = static_cast<u8>(seed + 1U))
    {
        auto net = std::make_unique<Net>(seed, static_cast<u8>(seed + 40U));
        net->sides[0].config.peer_lite = true;
        net->sides[1].config.lite = true;
        net->put_behind_nat(0U, Behaviour::Independent, Behaviour::AddressPort);
        net->loss_percent = 10U;
        net->duplicate_percent = 10U;
        net->jitter = 40U * kMs;
        net->random += seed;
        net->connect();
        net->run(40U * kSecond, [&] { return net->completed(); });
        REQUIRE(net->completed());
        net->check_path();
        CHECK(net->sides[1].requests == 0U);
        CHECK(net->sides[1].agent->pair_count() == 1U);
    }
}

TEST_CASE("ICE lite: host candidates alone, one per IP address, no checklist and nothing sent",
          "[net][ice][ice-lite][net-reach]")
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {180U};
    IceConfig config;
    config.entropy_seed = seed;
    config.lite = true;
    config.role = IceRole::Controlling;
    auto agent = std::make_unique<IceAgent>(config);
    REQUIRE(agent->ready());
    CHECK(agent->lite());
    CHECK_FALSE(agent->peer_lite());
    CHECK(agent->role() == IceRole::Controlled); // section 6.1.1: facing a full peer, whatever it was given

    IceGathered host;
    host.address = endpoint("203.0.113.10:5000");
    host.base = host.address;
    IceCandidate out;
    REQUIRE(agent->add_local(host, out));
    // Section 5.2: zero or one candidate per IP address, host candidates alone.
    IceGathered other_port = host;
    other_port.address.port = 5001U;
    other_port.base = other_port.address;
    other_port.local_preference = 65000U;
    CHECK_FALSE(agent->add_local(other_port, out));
    IceGathered reflexive;
    reflexive.type = IceCandidateType::ServerReflexive;
    reflexive.address = endpoint("198.51.100.1:40000");
    reflexive.base = host.address;
    reflexive.server = endpoint("192.0.2.10:3478");
    CHECK_FALSE(agent->add_local(reflexive, out));
    IceGathered relayed;
    relayed.type = IceCandidateType::Relayed;
    relayed.address = endpoint("192.0.2.21:49152");
    relayed.base = relayed.address;
    relayed.server = endpoint("192.0.2.20:3478");
    CHECK_FALSE(agent->add_local(relayed, out));
    IceGathered second;
    second.address = endpoint("203.0.113.11:5000");
    second.base = second.address;
    second.local_preference = 65000U;
    REQUIRE(agent->add_local(second, out));
    IceGathered v6;
    v6.address = endpoint("[2001:db8::10]:5000");
    v6.base = v6.address;
    v6.local_preference = 64000U;
    REQUIRE(agent->add_local(v6, out));
    CHECK(agent->local_count() == 3U);

    // The peer's candidates are kept and never paired; nothing is ever sent, nothing claims Ta, and the agent runs
    // until a nomination whatever both sides' candidates (section 6.1.1: no NoPath).
    REQUIRE(agent->set_remote_credentials(text("peer"), text("PeerPasswordOf22Chars+/")));
    IceCandidate remote;
    remote.address = endpoint("198.51.100.20:6000");
    remote.priority = 2130706431U;
    REQUIRE(remote.foundation.assign(text("1")));
    REQUIRE(agent->add_remote(remote));
    agent->end_of_local_candidates();
    agent->end_of_remote_candidates();
    u8 buffer[512];
    for (u64 at = 0U; at <= 60U * kSecond; at += kSecond)
    {
        CHECK(agent->poll(at, buffer).bytes.empty());
    }
    CHECK(agent->pair_count() == 0U);
    CHECK(agent->state() == IceState::Running);
    CHECK(agent->deadline_ns() == kNeverNs);
    CHECK(agent->pacer().claims == 0U);
    CHECK_FALSE(agent->conclude(host.address, remote.address, kSecond)); // a full peer's lite agent concludes nothing
}

TEST_CASE("ICE lite: the first nomination of a controlling peer selects its pair, the peer's requests on it keep "
          "consent, and 30 s without one end it",
          "[net][ice][ice-lite][net-reach]")
{
    Lite lite(181U, "203.0.113.10:5000", "203.0.113.11:5000");
    const Endpoint base = endpoint("203.0.113.10:5000");
    const Endpoint peer = endpoint("198.51.100.7:7000");
    // A plain check is answered and teaches nothing (section 7.3.1.3 is a full agent's).
    IceTransmit reply = lite.check("198.51.100.7:7000", "203.0.113.10:5000", false, true, 0U);
    CHECK(class_of(reply) == StunClass::Success);
    CHECK(lite.agent->remote_count() == 0U);
    CHECK(lite.agent->pair_count() == 0U);
    // USE-CANDIDATE from a peer claiming the controlled role is no nomination (section 7.1.2), and a lite agent
    // repairs no role conflict (section 7.3.1.1 is a full agent's): answered with success.
    reply = lite.check("198.51.100.7:7000", "203.0.113.10:5000", true, false, kMs);
    CHECK(class_of(reply) == StunClass::Success);
    CHECK(lite.agent->state() == IceState::Running);
    CHECK(lite.agent->role() == IceRole::Controlled);
    // Another session's fragment is answered and nominates nothing.
    reply = lite.check("198.51.100.7:7000", "203.0.113.10:5000", true, true, kMs, "else");
    CHECK(class_of(reply) == StunClass::Success);
    CHECK(lite.agent->state() == IceState::Running);

    // Section 7.3.2: the nomination's pair, its remote learnt as peer reflexive with the request's priority.
    reply = lite.check("198.51.100.7:7000", "203.0.113.10:5000", true, true, 2U * kMs);
    CHECK(class_of(reply) == StunClass::Success);
    REQUIRE(lite.agent->state() == IceState::Completed);
    Endpoint selected_base;
    Endpoint selected_remote;
    REQUIRE(lite.agent->selected(selected_base, selected_remote));
    CHECK(selected_base == base);
    CHECK(selected_remote == peer);
    CHECK(remote_type(*lite.agent, peer) == IceCandidateType::PeerReflexive);
    CHECK(lite.agent->remote(0U).priority == 1862270975U);
    CHECK(lite.agent->pair_info(0U).state == IcePairState::Succeeded);
    CHECK(lite.agent->consent(base, peer, 2U * kMs));
    CHECK_FALSE(lite.agent->consent(endpoint("203.0.113.11:5000"), peer, 2U * kMs));

    // A later nomination of another pair, from another source or from the peer over the other base, is answered and
    // changes nothing (decision S90.2).
    reply = lite.check("198.51.100.8:7000", "203.0.113.11:5000", true, true, kSecond);
    CHECK(class_of(reply) == StunClass::Success);
    reply = lite.check("198.51.100.7:7000", "203.0.113.11:5000", true, true, kSecond);
    CHECK(class_of(reply) == StunClass::Success);
    REQUIRE(lite.agent->selected(selected_base, selected_remote));
    CHECK(selected_base == base);
    CHECK(selected_remote == peer);
    CHECK(lite.agent->pair_count() == 1U);

    // Consent (decision S90.3): 30 s from the peer's last request on the selected pair, which nothing else renews.
    CHECK(lite.agent->deadline_ns() == 2U * kMs + 30U * kSecond);
    CHECK(class_of(lite.check("198.51.100.7:7000", "203.0.113.10:5000", false, true, 10U * kSecond)) ==
          StunClass::Success);
    CHECK(lite.agent->deadline_ns() == 40U * kSecond);
    CHECK(class_of(lite.check("198.51.100.8:7000", "203.0.113.10:5000", false, true, 20U * kSecond)) ==
          StunClass::Success);
    CHECK(lite.agent->deadline_ns() == 40U * kSecond);
    // Section 8.3.2: once completed, the other base no longer answers (after S81's 3 s).
    CHECK(lite.check("198.51.100.7:7000", "203.0.113.11:5000", false, true, 20U * kSecond).bytes.empty());
    CHECK(lite.agent->poll(40U * kSecond - 1U, lite.out).bytes.empty());
    CHECK(lite.agent->state() == IceState::Completed);
    CHECK(lite.agent->consent(base, peer, 40U * kSecond - 1U));
    CHECK(lite.agent->poll(40U * kSecond, lite.out).bytes.empty());
    CHECK(lite.agent->state() == IceState::Failed);
    CHECK(lite.agent->failure() == IceFailure::ConsentExpired);
    CHECK_FALSE(lite.agent->consent(base, peer, 40U * kSecond));
    CHECK(lite.agent->deadline_ns() == kNeverNs);
    CHECK(lite.check("198.51.100.7:7000", "203.0.113.10:5000", true, true, 41U * kSecond).bytes.empty());

    // A request on the selected pair at the expiry, with no poll between, restores nothing (RFC 7675 section 5.1).
    Lite late(187U, "203.0.113.10:5000");
    REQUIRE(class_of(late.check("198.51.100.7:7000", "203.0.113.10:5000", true, true, 0U)) == StunClass::Success);
    REQUIRE(late.agent->state() == IceState::Completed);
    static_cast<void>(late.check("198.51.100.7:7000", "203.0.113.10:5000", false, true, 30U * kSecond));
    CHECK(late.agent->state() == IceState::Failed);
    CHECK(late.agent->failure() == IceFailure::ConsentExpired);
    CHECK_FALSE(late.agent->consent(endpoint("203.0.113.10:5000"), peer, 30U * kSecond));
}

TEST_CASE("ICE lite: a nomination before the peer's credentials, and bases that leave the host",
          "[net][ice][ice-lite][net-reach]")
{
    // Section 7.3: a request before the peer's answer is answered at once; its nomination counts (decision S90.5).
    Lite early(182U, "203.0.113.10:5000", nullptr, false, IceRole::Controlled, false);
    CHECK(class_of(early.check("198.51.100.7:7000", "203.0.113.10:5000", true, true, 0U)) == StunClass::Success);
    CHECK(early.agent->state() == IceState::Completed);

    // A lost base answers nothing and is nominated on by nothing; a nomination on the other base completes, and
    // losing that base fails the session (BaseLost: a restart).
    Lite lost(183U, "203.0.113.10:5000", "203.0.113.11:5000");
    REQUIRE(lost.agent->lose_base(endpoint("203.0.113.11:5000"), 0U));
    CHECK(lost.agent->state() == IceState::Running);
    CHECK(lost.check("198.51.100.7:7000", "203.0.113.11:5000", true, true, kMs).bytes.empty());
    CHECK(lost.agent->state() == IceState::Running);
    CHECK(class_of(lost.check("198.51.100.7:7000", "203.0.113.10:5000", true, true, 2U * kMs)) == StunClass::Success);
    REQUIRE(lost.agent->state() == IceState::Completed);
    REQUIRE(lost.agent->lose_base(endpoint("203.0.113.10:5000"), 3U * kMs));
    CHECK(lost.agent->state() == IceState::Failed);
    CHECK(lost.agent->failure() == IceFailure::BaseLost);
}

TEST_CASE("ICE lite: a full agent facing a lite peer keeps the controlling role through a 487 and a conflicting "
          "request",
          "[net][ice][ice-lite][net-reach]")
{
    for (const bool lite_peer : {true, false})
    {
        INFO("lite peer " << lite_peer);
        u8 seed[crd::crypto::kPrfKeyBytes] = {184U};
        IceConfig config;
        config.entropy_seed = seed;
        config.peer_lite = lite_peer;
        auto agent = std::make_unique<IceAgent>(config);
        IceGathered host;
        host.address = endpoint("203.0.113.10:5000");
        host.base = host.address;
        IceCandidate out;
        REQUIRE(agent->add_local(host, out));
        REQUIRE(agent->set_remote_credentials(text("peer"), text("PeerPasswordOf22Chars+/")));
        IceCandidate remote;
        remote.address = endpoint("198.51.100.20:6000");
        remote.priority = 2130706431U;
        REQUIRE(remote.foundation.assign(text("1")));
        REQUIRE(agent->add_remote(remote));
        // A request claiming the controlling role with the largest tiebreaker: a full peer's takes the role, a lite
        // peer's (which section 6.1.1 never lets control) is told 487.
        u8 request[512];
        u8 buffer[512];
        const ConstSpan<u8> conflicting =
            check_toward(request, *agent, text("peer"), 1000U, true, ~u64{0U}, false);
        const IceTransmit reply = agent->on_datagram(host.address, remote.address, conflicting, 0U, buffer);
        CHECK(error_code(reply.bytes) == (lite_peer ? 487U : 0U));
        CHECK(agent->role() == (lite_peer ? IceRole::Controlling : IceRole::Controlled));
        if (!lite_peer)
        {
            continue;
        }
        // An authenticated 487 to a check fails the pair rather than give up the role.
        const Request sent(agent->poll(0U, buffer));
        u8 answer[512];
        static_cast<void>(agent->on_datagram(
            sent.transmit.from, sent.transmit.to,
            scripted(answer, sent.message, StunClass::Error, 487U, Endpoint{}, text("PeerPasswordOf22Chars+/")), kMs,
            buffer));
        CHECK(agent->role() == IceRole::Controlling);
        CHECK(state_of(*agent, remote.address) == IcePairState::Failed);
    }
}

TEST_CASE("ICE lite: two lite agents conclude without checks, by RFC 6724 and the controlling agent's updated "
          "candidates where several pairs remain",
          "[net][ice][ice-lite][ice-sdp][net-reach]")
{
    u8 buffer[512];
    // One address each: one pair, both completed at once, consent on it for the session's life (decision S90.4).
    {
        Lite a(185U, "203.0.113.10:5000", nullptr, true, IceRole::Controlling);
        Lite b(186U, "198.51.100.20:6000", nullptr, true, IceRole::Controlled);
        CHECK(a.agent->role() == IceRole::Controlling);
        CHECK(b.agent->role() == IceRole::Controlled);
        exchange(*a.agent, *b.agent);
        CHECK(a.agent->poll(0U, buffer).bytes.empty());
        CHECK(b.agent->poll(0U, buffer).bytes.empty());
        REQUIRE(a.agent->state() == IceState::Completed);
        REQUIRE(b.agent->state() == IceState::Completed);
        Endpoint base;
        Endpoint remote;
        REQUIRE(a.agent->selected(base, remote));
        CHECK(base == endpoint("203.0.113.10:5000"));
        CHECK(remote == endpoint("198.51.100.20:6000"));
        CHECK(a.agent->poll(3600U * kSecond, buffer).bytes.empty());
        CHECK(a.agent->state() == IceState::Completed);
        CHECK(a.agent->consent(base, remote, 3600U * kSecond));
        CHECK(a.agent->deadline_ns() == kNeverNs);
        CHECK(a.agent->pacer().claims == 0U);
    }
    // Dual stack: the controlling agent selects the IPv6 pair (RFC 6724 rule 6: precedence 40 over IPv4's 35); the
    // controlled one waits for its updated candidates, carried as RFC 8839's remote-candidates.
    {
        Lite a(187U, "203.0.113.10:5000", "[2001:db8:a::10]:5000", true, IceRole::Controlling);
        Lite b(188U, "198.51.100.20:6000", "[2001:db8:b::20]:6000", true, IceRole::Controlled);
        exchange(*a.agent, *b.agent);
        static_cast<void>(a.agent->poll(0U, buffer));
        static_cast<void>(b.agent->poll(0U, buffer));
        REQUIRE(a.agent->state() == IceState::Completed);
        CHECK(b.agent->state() == IceState::Running);
        Endpoint base;
        Endpoint remote;
        REQUIRE(a.agent->selected(base, remote));
        CHECK(base == endpoint("[2001:db8:a::10]:5000"));
        CHECK(remote == endpoint("[2001:db8:b::20]:6000"));
        char line[kIceMaxRemoteCandidatesText];
        const usize size = write_ice_remote_candidates(remote, line);
        REQUIRE(size != 0U);
        const IceSdpAttribute read = read_ice_attribute(ConstSpan<u8>(reinterpret_cast<const u8*>(line), size));
        REQUIRE(read.kind == IceSdpKind::RemoteCandidates);
        // Refusals: an unknown address, another family, the peer's address as this agent's.
        CHECK_FALSE(b.agent->conclude(endpoint("[2001:db8:b::99]:6000"), base, kMs));
        CHECK_FALSE(b.agent->conclude(endpoint("198.51.100.20:6000"), base, kMs));
        CHECK_FALSE(b.agent->conclude(base, read.chosen, kMs));
        CHECK(b.agent->state() == IceState::Running);
        REQUIRE(b.agent->conclude(read.chosen, base, kMs));
        Endpoint b_base;
        Endpoint b_remote;
        REQUIRE(b.agent->selected(b_base, b_remote));
        CHECK(b_base == remote);
        CHECK(b_remote == base);
        CHECK(b.agent->consent(b_base, b_remote, 3600U * kSecond));
        // Glare (RFC 8839 section 4.4.2.2): the controlling agent takes the winner's updated candidates instead.
        REQUIRE(a.agent->conclude(endpoint("203.0.113.10:5000"), endpoint("198.51.100.20:6000"), 2U * kMs));
        CHECK(a.agent->role() == IceRole::Controlled);
        REQUIRE(a.agent->selected(base, remote));
        CHECK(base == endpoint("203.0.113.10:5000"));
        CHECK(remote == endpoint("198.51.100.20:6000"));
        CHECK(a.agent->valid_count() == 1U);
    }
    // RFC 6724 rules 9 and 6: of two IPv6 peers the longer shared prefix (listed second), and IPv4 over a unique local
    // address (precedence 35 over 3).
    {
        Lite a(189U, "[2001:db8:1::10]:5000", nullptr, true, IceRole::Controlling);
        Lite b(190U, "[2001:db8:2::20]:6000", "[2001:db8:1::20]:6000", true, IceRole::Controlled);
        exchange(*a.agent, *b.agent);
        static_cast<void>(a.agent->poll(0U, buffer));
        Endpoint base;
        Endpoint remote;
        REQUIRE(a.agent->selected(base, remote));
        CHECK(remote == endpoint("[2001:db8:1::20]:6000"));
        // One local candidate against two of one family is two pairs: the controlled side waits.
        static_cast<void>(b.agent->poll(0U, buffer));
        CHECK(b.agent->state() == IceState::Running);
    }
    {
        Lite a(191U, "[fd00::10]:5000", "203.0.113.10:5000", true, IceRole::Controlling);
        Lite b(192U, "[fd00::20]:6000", "198.51.100.20:6000", true, IceRole::Controlled);
        exchange(*a.agent, *b.agent);
        static_cast<void>(a.agent->poll(0U, buffer));
        Endpoint base;
        Endpoint remote;
        REQUIRE(a.agent->selected(base, remote));
        CHECK(base == endpoint("203.0.113.10:5000"));
        CHECK(remote == endpoint("198.51.100.20:6000"));
    }
    // Rule 2: a link-local IPv4 base toward a global peer is out of scope, though it shares the longer prefix; rule 5:
    // a 6to4 base's own label (precedence 30) over a native peer's 40; rule 8: of two pairs alike but for scope, the
    // smaller (the link-local pair, listed second).
    struct Choice
    {
        const char* locals[2];
        const char* remotes[2];
        const char* base;
        const char* remote;
    };
    const Choice choices[] = {
        {{"169.254.1.1:5000", "203.0.113.10:5000"}, {"169.255.0.20:6000", nullptr}, "203.0.113.10:5000",
         "169.255.0.20:6000"},
        {{"[2002:c000:204::10]:5000", nullptr}, {"[2001:db8::20]:6000", "[2002:c633:6414::20]:6000"},
         "[2002:c000:204::10]:5000", "[2002:c633:6414::20]:6000"},
        {{"[2001:db8::10]:5000", "[fe80::10]:5000"}, {"[2001:db8::20]:6000", "[fe80::20]:6000"}, "[fe80::10]:5000",
         "[fe80::20]:6000"},
    };
    u8 seed = 195U;
    for (const Choice& choice : choices)
    {
        INFO(choice.base);
        Lite a(seed, choice.locals[0], choice.locals[1], true, IceRole::Controlling);
        Lite b(static_cast<u8>(seed + 1U), choice.remotes[0], choice.remotes[1], true, IceRole::Controlled);
        seed = static_cast<u8>(seed + 2U);
        exchange(*a.agent, *b.agent);
        static_cast<void>(a.agent->poll(0U, buffer));
        Endpoint base;
        Endpoint remote;
        REQUIRE(a.agent->selected(base, remote));
        CHECK(base == endpoint(choice.base));
        CHECK(remote == endpoint(choice.remote));
    }
    // No pair of one family: both fail, and conclude() refuses a failed agent.
    {
        Lite a(193U, "203.0.113.10:5000", nullptr, true, IceRole::Controlling);
        Lite b(194U, "[2001:db8:b::20]:6000", nullptr, true, IceRole::Controlled);
        exchange(*a.agent, *b.agent);
        static_cast<void>(a.agent->poll(0U, buffer));
        static_cast<void>(b.agent->poll(0U, buffer));
        CHECK(a.agent->state() == IceState::Failed);
        CHECK(a.agent->failure() == IceFailure::NoPath);
        CHECK(b.agent->state() == IceState::Failed);
        CHECK_FALSE(a.agent->conclude(endpoint("203.0.113.10:5000"), endpoint("[2001:db8:b::20]:6000"), kMs));
    }
}
