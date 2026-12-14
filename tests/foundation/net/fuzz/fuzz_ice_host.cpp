// crd-fuzz-net-ice-host: ICE on the host's sockets of crd-net (NET-REACH; docs/design/network-foundation.md#ice-host)
// under the bounded fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one control byte (sessions per host, 1 to 3; bit 7: A holds a TURN relay; bit 6: its Allocates carry
// DONT-FRAGMENT, which the server takes), then operations, one byte each with
// their arguments: advance the clock and turn both I/O loops, the datagrams they sent joining the wire; deliver,
// duplicate or drop a datagram of the wire; inject one into a socket of either host, or (bit 7) to a relayed address of
// A at the TURN server, from any source (the TURN server's address among them) with a first byte, length and bytes of
// the input's choosing (STUN, QUIC, TURN channel data, DTLS, anything); replay a wire datagram with one byte flipped;
// remove a session of A, or restart a session on both hosts (IceHost::restart: new agents, A's on a base
// host_candidates() lists); read A's addresses, any of its two and two more it may gain (IceHost::on_addresses, S84),
// its slot opener failing or its slots refused by the loop as the input says; block or unblock the direct path between
// the hosts (the wire drops what either sends to the other's host addresses, so only the relay connects them); wrap a
// datagram of the input's on a relayed socket of A toward a peer (IceHost::wrap, S92), with that sender's hint kept
// from its last call or (bit 7) a new one, as a QUIC connection on the relayed path does; send a path MTU probe of the
// input's on a relayed socket of A toward a peer (IceHost::probe, S92 decision 2); or (bit 7) report Packet Too Big to
// a socket of A, from the TURN server or the attacker, quoting a datagram the wire holds from A to its server, cut
// where the input says, under a limit of its choosing (IoLoop's report on a server's leg, S92); restart the TURN server
// (one that holds none of the allocations before it, so A's next request on one meets 437), or (bit 7) jump the clock
// 1 to 256 seconds (refreshes the wire loses let an allocation expire).
//
// Host A has two sockets and a free slot it opens for a gained address (S84 decision 7), B two sockets, every socket
// shared by QUIC and the host's IceHost (RFC 9443), each session of A controlling a session of B over their host
// candidates (B's even sessions on its first socket, its odd ones on its second). With a relay (S91), A's host makes
// its allocations on an honest TurnServer (S85) the wire carries, every session of A a user of them. Oracles. QUIC's
// handler is handed only datagrams whose first byte is QUIC's (64 to 127, 192 to 255), never 64 to 79 from the TURN
// server on a socket the host names as relaying, and on a relayed socket only while its allocation stands, from a peer
// of B's addresses (the only ones permitted); the IceHost only STUN ones, each counted. Every datagram an IceHost sends
// is a STUN Binding message no longer than kIceHostDatagram, but A's to its TURN server, each a TURN message or
// ChannelData. A host's new transactions (checks, 5xx resends, consent requests, every TURN request) leave at least 5
// ms apart (section 14.2's floor across sessions and the relay). The server never answers a new Allocate of A with 437
// (one allocation per 5-tuple, S89 decision 3) unless an old Allocate the wire replayed made it one A's relay never
// asked for, or A's relay made it from a socket since closed (which the relay forgets, S89 decision 7), still alive;
// A puts no delete (a Refresh of LIFETIME 0) on the wire from a 5-tuple whose latest Allocate
// is still unanswered, before an answer to it (its success, or an error an altered copy may have drawn) reached the
// 5-tuple or its last send (Rc) went (S91 decision 4: a delete beside an unanswered Allocate may overtake it and leave
// the allocation it makes); a candidate names a related address exactly when it is not a host one; the relaying sockets
// are served bases. A turn never asks to run again at the time it ran. Each host grants a QUIC path (PathConsent, RFC
// 7675 section 5.1), a relayed socket's too, exactly when a live session's agent consents to it, and only a path a live
// session's pair carries, at every turn; under every hint again at each turn the sessions' answers changed. A wrap
// moves exactly its result's counter: ChannelData only toward the peer a live, completed session of A selected from
// that relayed address, under the channel the relay names for it now, leaving by a served base toward the server; a
// Send indication only toward a pair a live session of A that has not failed carries; nothing where no allocation
// stands (S92 decision 6: the relay sends to no peer no live session asked for). A probe moves only relayed_probes
// when sent, else relayed_dropped, and is sent only through an allocation whose server took DONT-FRAGMENT, no larger
// than RelayRoute::probe_bytes, toward a pair a live session of A that has not failed carries. QUIC hears a Packet Too
// Big report on a relayed socket only from the TURN server, while that socket's allocation stands, from a peer of its
// family, its limit the largest probe whose Send indication toward that family fits what the report left
// (TurnClient::indication_room); the loop counts each. A restart is refused exactly when the session is gone or
// A's base for it is lost, and leaves its previous generation live exactly when that had completed.
// A session of A selected on a relayed address whose allocation ended is Completed at the end of one turn at most.
// The relay reads a permission Granted only while the allocation's client believes it live (a check goes through an
// allocation only under a permission its client holds: none of an ended allocation's, none lapsed unrefreshed).
// The relay takes every base A offers it, a closed socket's entries freed for the next.
// A read loses a base lost exactly while its address is absent; a socket that is no base (lost, a free slot, opening or
// closing for a gained address) is never granted and sends nothing; a slot is a base exactly when the loop took it up,
// the loop's count of slots taken up the host's; host_candidates() lists served bases only, under unique descending
// preferences.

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
#include <crd/net/turn.hpp>

#include <algorithm>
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

// A's two sockets, B's first, and an address nobody owns (an attacker).
constexpr Endpoint kEndpoints[] = {at(10, 0, 0, 1, 5000), at(10, 0, 0, 2, 5001), at(10, 0, 1, 1, 6000),
                                   at(192, 0, 2, 66, 7000)};
// B's two sockets.
constexpr Endpoint kB[] = {kEndpoints[2], at(10, 0, 1, 2, 6001)};
// Addresses A may gain, each opened at port 5000 + its socket.
constexpr IpAddress kGained[] = {IpAddress::v4(10, 0, 0, 3), IpAddress::v4(10, 0, 0, 4)};
// The TURN server and its relayed addresses, 192.0.2.21 from port 49152 by relay ID.
constexpr Endpoint kTurn = at(192, 0, 2, 20, 3478);
constexpr IpAddress kRelayed = IpAddress::v4(192, 0, 2, 21);
constexpr const char* kRealm = "relay.example";
// The relayed sockets a wrap names, kFirstRelayedSocket on: the first four allocations' IPv4 and IPv6 numbers. The
// oracles read every one (kIceRelayedSockets): under address churn a later allocation of the relay's table stands.
constexpr u32 kRelayNumbers = 8U;
// The largest limit a Packet Too Big report of the input's names.
constexpr u32 kMostReported = 40U + 255U * 6U;
// The peers a wrap sends toward: B's sockets, B's first address at another port (a permission is per address, a pair
// per transport address) and the attacker.
constexpr usize kWrapPeerCount = 4U;
constexpr Endpoint kWrapPeers[kWrapPeerCount] = {kB[0], kB[1], at(10, 0, 1, 1, 6001), kEndpoints[3]};
// Every address a host's consent is asked about: the wrap's peers, A's sockets and A's first relayed addresses.
constexpr usize kPeerCount = 9U;
constexpr Endpoint kPeers[kPeerCount] = {kB[0],
                               kB[1],
                               kWrapPeers[2],
                               kEndpoints[3],
                               kEndpoints[0],
                               kEndpoints[1],
                               at(192, 0, 2, 21, 49152),
                               at(192, 0, 2, 21, 49153),
                               at(192, 0, 2, 21, 49154)};

ConstSpan<u8> text(const char* value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

// The server's one user, alice.
class Users final : public StunLongTermUsers
{
public:
    bool key(ConstSpan<u8> username, u16 algorithm, StunKey& key, u32& user) const noexcept override
    {
        const ConstSpan<u8> alice = text("alice");
        if (username.size() != alice.size() || std::memcmp(username.data(), alice.data(), alice.size()) != 0)
        {
            return false;
        }
        user = 1U;
        return stun_long_term_key(algorithm, username, text(kRealm), text("wonderland"), key) == StunTextError::None;
    }

    bool key_by_userhash(ConstSpan<u8>, u16, StunKey&, u32&) const noexcept override { return false; }
};

const Users kUsers;

// The server's relayed sockets: IPv4 alone, ID i at port 49152 + i.
class Relays final : public TurnRelays
{
public:
    bool open(AddressFamily family, TurnPorts, TurnRelay& out, TurnRelay&) noexcept override
    {
        if (family != AddressFamily::V4 || next == 64U)
        {
            return false;
        }
        out.id = next++;
        out.endpoint = Endpoint{kRelayed, static_cast<u16>(49152U + out.id)};
        return true;
    }

    void close(u32) noexcept override {}

    u32 next = 0U;
};

struct Packet
{
    Endpoint from;
    Endpoint to;
    u8 bytes[kIceHostDatagram] = {};
    usize size = 0U;
    u32 too_big = 0U; // a Packet Too Big report quoting `bytes`, under this limit
};

// A socket of fixed queues: what the wire delivers is read, what the host sends is kept for the wire.
class Pipe final : public DatagramSocket
{
public:
    [[nodiscard]] Endpoint local_endpoint() const noexcept override { return local; }
    [[nodiscard]] bool is_open() const noexcept override { return open; }
    [[nodiscard]] SocketFeatures features() const noexcept override { return offers; }

    [[nodiscard]] BatchResult receive(Span<ReceivedDatagram> slots) noexcept override
    {
        BatchResult result;
        if (!open)
        {
            result.error = SocketError::Closed;
            return result;
        }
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
            slot.too_big = packet.too_big;
        }
        inbound.clear();
        return result;
    }

    [[nodiscard]] BatchResult send(ConstSpan<OutgoingDatagram> datagrams) noexcept override
    {
        BatchResult result;
        if (!open)
        {
            result.error = SocketError::Closed;
            return result;
        }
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

    [[nodiscard]] bool wait_readable(u64) noexcept override { return open && !inbound.empty(); }

    Endpoint local;
    bool open = true;
    SocketFeatures offers;
    FixedArray<Packet, 32> inbound;
    FixedArray<Packet, 64> outbound;
};

// QUIC's side of a shared socket: only QUIC's first bytes may reach it, channel data from the TURN server only on a
// socket the host does not name as relaying, and a peer's QUIC on a relayed socket only while its allocation stands,
// from a peer A's relay permits (RFC 8656 section 11.6).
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
    void on_too_big(const ReceivedDatagram& report, u64) noexcept override
    {
        CRD_FUZZ_REQUIRE(report.too_big != 0U && report.size != 0U);
        if (!is_relayed_socket(report.socket))
        {
            return;
        }
        ++relayed_reports;
        IceRelayRoute route;
        CRD_FUZZ_REQUIRE(ice->relay() != nullptr &&
                         ice->relay()->relayed_route(report.socket - kFirstRelayedSocket, route));
        CRD_FUZZ_REQUIRE(report.peer.address.family == route.relayed.address.family);
        const TurnClient* const client = ice->relay()->client(route.relayed);
        CRD_FUZZ_REQUIRE(client != nullptr);
        CRD_FUZZ_REQUIRE(report.too_big <= client->indication_room(report.peer.address.family, kMostReported));
        CRD_FUZZ_REQUIRE((report.too_big & 3U) == 0U); // DATA's padding
    }

    const IceHost* ice = nullptr;
    usize relayed_reports = 0U; // Packet Too Big reports handed on as a relayed socket's

private:
    void seen(const ReceivedDatagram& datagram) const
    {
        CRD_FUZZ_REQUIRE(datagram.size != 0U);
        CRD_FUZZ_REQUIRE(ice_demultiplex(datagram.storage[0], false) == IceDatagram::Quic);
        const bool relaying = ((ice->channel_sockets() >> datagram.socket) & 1U) != 0U;
        CRD_FUZZ_REQUIRE(datagram.truncated || !relaying || !(datagram.peer == kTurn) || datagram.storage[0] > 79U);
        if (is_relayed_socket(datagram.socket))
        {
            IceRelayRoute route;
            CRD_FUZZ_REQUIRE(ice->relay() != nullptr &&
                             ice->relay()->relayed_route(datagram.socket - kFirstRelayedSocket, route));
            // Only B's addresses hold permissions: they are the only remote candidates A's sessions check.
            CRD_FUZZ_REQUIRE(datagram.peer.address == kB[0].address || datagram.peer.address == kB[1].address);
        }
    }
};

// The sockets a host's consent is asked about: its own (three at most), then A's relayed sockets.
constexpr usize kViewSockets = 3U + kIceRelayedSockets; // the bases, then every relayed socket

// What a host's consent answers are a function of, by the world's own account: each socket's base and whether it is
// served, the live sessions, and which of them consents to each peer from each base (bit i: session i).
struct ConsentView
{
    Endpoint bases[kViewSockets];
    bool serving[kViewSockets] = {};
    const IceAgent* live[kMaxAgents] = {};
    u8 consents[kViewSockets][kPeerCount] = {};

    friend bool operator==(const ConsentView&, const ConsentView&) noexcept = default;
};
static_assert(kMaxAgents <= 8U, "a session's consent is a bit of a u8");

class Signals final : public IceHostEvents
{
public:
    void on_candidate(u32 session, const IceCandidate& candidate, const Endpoint* related) noexcept override
    {
        CRD_FUZZ_REQUIRE(session < kMaxAgents);
        CRD_FUZZ_REQUIRE(
            candidate.type == IceCandidateType::Host ||
            (relayed && candidate.type == IceCandidateType::Relayed && candidate.address.address == kRelayed));
        CRD_FUZZ_REQUIRE((related != nullptr) == (candidate.type != IceCandidateType::Host));
        if (candidate.type == IceCandidateType::Relayed)
        {
            static_cast<void>(trickled.try_push_back(Trickled{session, candidate}));
            return;
        }
        static_cast<void>(candidates.try_push_back(candidate));
    }
    // No session gathers from a STUN server: gathering ends only with a relay's first Allocates.
    void on_gathered(u32 session) noexcept override
    {
        CRD_FUZZ_REQUIRE(relayed && session < kMaxAgents);
        gathered |= 1U << session;
    }

    struct Trickled
    {
        u32 session = 0U;
        IceCandidate candidate;
    };
    void on_state(u32 session, IceState) noexcept override { CRD_FUZZ_REQUIRE(session < kMaxAgents); }

    FixedArray<IceCandidate, 8> candidates;
    FixedArray<Trickled, 16> trickled; // relayed candidates, to the session's peer at the next turn
    u32 gathered = 0U;                 // bit i: session i's gathering ended, its candidates ended at the next turn
    bool relayed = false;              // its host holds a relay
};

class ServerLink;

// Opens A's pipes in place as UdpSlotOpener its sockets: socket i at port 5000 + i, failing while `fail`, holding
// less than the loop's slots (which the loop refuses) while `small`. A close tells `link` the 5-tuple is gone.
class PipeSlots final : public IceSlotOpener
{
public:
    bool open(u32 socket, const IpAddress& address) noexcept override
    {
        CRD_FUZZ_REQUIRE(socket < 3U && !pipes[socket].open);
        if (fail)
        {
            return false;
        }
        pipes[socket].local = Endpoint{address, static_cast<u16>(5000U + socket)};
        pipes[socket].offers.receive_bytes = small ? 64U : 0U;
        pipes[socket].inbound.clear();
        pipes[socket].outbound.clear();
        pipes[socket].open = true;
        return true;
    }

    void close(u32 socket) noexcept override;

    Pipe* pipes = nullptr;
    ServerLink* link = nullptr;
    bool fail = false;
    bool small = false;
};

struct Host
{
    // `slots` free slots after the `sockets` open ones, opened by `opener` (A's); `turn`, its TURN servers.
    Host(crd::memory::IAllocator& heap, const TransportClock& clock, usize sockets, const Endpoint* locals,
         PipeSlots* opener = nullptr, usize slots = 0U, ConstSpan<TurnClientConfig> turn = {})
        : routes(heap, 8U), buckets(heap, HandshakeRules{}),
          ingress(IngressConfig{}, routes, buckets, nullptr, nullptr), count(sockets + slots),
          ice(heap, set(locals, sockets), signals, config(opener, pipes, turn, clock)),
          loop(heap, set(locals, sockets), clock, ingress, quic, loop_config(sockets + slots), &ice)
    {
        quic.ice = &ice;
        signals.relayed = !turn.empty();
    }

    static IceHostConfig config(PipeSlots* opener, Pipe* pipes, ConstSpan<TurnClientConfig> turn,
                                const TransportClock& clock)
    {
        IceHostConfig config;
        config.relay.servers = turn;
        config.clock = &clock;
        if (opener != nullptr)
        {
            opener->pipes = pipes;
            config.slots = opener;
        }
        return config;
    }

    static IoLoopConfig loop_config(usize sockets)
    {
        IoLoopConfig config;
        config.batch = 8U;
        config.queued_answers = 4U;
        config.multiplexed = (1U << sockets) - 1U;
        return config;
    }

    SocketSet set(const Endpoint* locals, usize open)
    {
        DatagramSocket* list[3] = {&pipes[0], &pipes[1], &pipes[2]};
        // Every pipe, not `count`: GCC's LTO reads a bound it cannot see as a write past the array.
        for (usize index = 0U; index < 3U; ++index)
        {
            pipes[index].local = (index < open) ? locals[index] : Endpoint{};
            pipes[index].open = index < open;
        }
        return SocketSet(ConstSpan<DatagramSocket*>(list, count));
    }

    ConnectionIdTable routes;
    HandshakeBuckets buckets;
    Ingress ingress;
    QuicSide quic;
    Pipe pipes[3];
    usize count = 1U;
    Signals signals;
    IceHost ice;
    IoLoop loop;
    FixedArray<StunId, 256> started; // new transactions seen
    u64 last_started = kNeverNs;
    ConsentView view; // at the last turn's consent check
    bool viewed = false;
};

class Clock final : public TransportClock
{
public:
    [[nodiscard]] u64 monotonic_ns() const noexcept override { return now; }
    [[nodiscard]] u64 unix_seconds() const noexcept override { return 1793577600U + now / 1'000'000'000U; }

    u64 now = 1'000'000'000U;
};

struct World;

// The TURN server's datagrams, onto the wire. A new Allocate of A it answers with 437 fails the run, unless an old
// Allocate the wire delivered again made the server an allocation on that 5-tuple after A's was deleted (the replay
// carries a nonce still valid, so RFC 8656 section 7.2 lets it allocate; 437 is then the server's due answer, which
// A's relay takes as the allocation's end).
class ServerLink final : public TurnServerOutput
{
public:
    void to_client(u16, const Endpoint& client, ConstSpan<u8> bytes, Ecn) noexcept override;
    void to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn, bool) noexcept override;

    // A's socket on `client` closed: what A's relay allocated there is no longer its own (IceRelay::remove_base),
    // and a 437 to the next Allocate on that 5-tuple is due as after a replay.
    void forget(const Endpoint& client) noexcept;

    World* world = nullptr;
    // An allocation A's relay does not know of (a replayed Allocate made it, or the relay forgot it): its client, until
    // its granted lifetime ends.
    struct Replayed
    {
        Endpoint client;
        u64 until_ns = 0U;
    };

    bool fresh_allocate = false;       // the request being delivered is an Allocate whose ID the server never saw
    bool replayed_allocate = false;    // or one it saw before
    FixedArray<Replayed, 12> replayed; // one a 5-tuple: A's three sockets on any of its four addresses
    FixedArray<Replayed, 12> granted;  // what A's relay allocated, until the lifetime last granted
};

void PipeSlots::close(u32 socket) noexcept
{
    CRD_FUZZ_REQUIRE(socket < 3U && pipes[socket].open);
    pipes[socket].open = false;
    link->forget(pipes[socket].local);
}

void ServerLink::forget(const Endpoint& client) noexcept
{
    for (usize index = granted.size(); index > 0U; --index)
    {
        if (granted[index - 1U].client == client)
        {
            CRD_FUZZ_REQUIRE(replayed.try_push_back(granted[index - 1U]));
            granted.swap_remove(index - 1U);
        }
    }
}

// The hosts' private range, which a public relay refuses (RFC 6890), allowed as peers here.
const IpPrefix kLab{IpAddress::v4(10, 0, 0, 0), 8U};

// A server of a few allocations, so its tables fit the run's arena.
TurnServerConfig server_config()
{
    TurnServerConfig config;
    config.auth.realm = text(kRealm);
    config.auth.users = &kUsers;
    config.peers.allow = ConstSpan<IpPrefix>(&kLab, 1U);
    config.allocations = 8U;
    config.user_allocations = 8U;
    config.reservations = 4U;
    return config;
}

TurnClientConfig turn_config(bool dont_fragment)
{
    TurnClientConfig config;
    config.server = kTurn;
    config.dont_fragment = dont_fragment;
    config.stun.mechanism = StunMechanism::LongTerm;
    config.stun.username = text("alice");
    config.stun.password = text("wonderland");
    return config;
}

struct World
{
    World(crd::memory::IAllocator& heap_in, bool relayed, bool dont_fragment)
        : heap(heap_in), turn(turn_config(dont_fragment)),
          server(std::make_unique<TurnServer>(heap, server_config(), relays, link)),
          a(heap, clock, 2U, &kEndpoints[0], &slots, 1U,
            relayed ? ConstSpan<TurnClientConfig>(&turn, 1U) : ConstSpan<TurnClientConfig>()),
          b(heap, clock, 2U, kB)
    {
        link.world = this;
        slots.link = &link;
    }

    // The TURN server restarted: one that holds none of the allocations before it, its relayed ports new (a peer's
    // datagram to an old one reaches no allocation). The Allocate IDs it was given stay known: a copy the wire still
    // holds, delivered to the new server, is a replay whose allocation may meet A's next Allocate with 437.
    void restart_server()
    {
        server.reset();
        server = std::make_unique<TurnServer>(heap, server_config(), relays, link);
        link.replayed.clear();
        link.granted.clear();
    }

    crd::memory::IAllocator& heap;
    Clock clock;
    PipeSlots slots;
    TurnClientConfig turn; // A's relay's server, which outlives A
    Relays relays;
    ServerLink link;
    std::unique_ptr<TurnServer> server;
    FixedArray<StunId, 64> allocates; // the Allocate IDs the server was given
    // Each 5-tuple of A's latest Allocate on the wire (a socket reclaimed for another address is another 5-tuple),
    // whether an answer to it reached that 5-tuple, and its sends.
    struct AllocateOnWire
    {
        Endpoint local;
        StunId id;
        bool answered = false;
        u32 sends = 0U;
    };
    FixedArray<AllocateOnWire, 12> latest_allocates; // A's three sockets on any of its four addresses
    AllocateOnWire* latest_allocate(const Endpoint& local) noexcept
    {
        for (AllocateOnWire& each : latest_allocates)
        {
            if (each.local == local)
            {
                return &each;
            }
        }
        return nullptr;
    }
    std::unique_ptr<IceAgent> agents[2][kMaxAgents]; // before the hosts: a host outlives none of its sessions
    u8 seeds[2][kMaxAgents][crd::crypto::kPrfKeyBytes] = {};
    Host a;
    Host b;
    FixedArray<Packet, 64> wire;
    usize made = 0U;                    // agents made on each side
    IceAgent* live[2][kMaxAgents] = {}; // each host's sessions by index, null once ended
    IceAgent* peer_of[kMaxAgents] = {}; // the B agent each A session index was paired with
    u32 current[2][kMaxSessions] = {};  // each session's latest generation's index on each host
    usize sessions = 0U;
    usize server_reports = 0U;                      // Packet Too Big reports injected from the TURN server
    bool direct_blocked = false;                    // the wire drops what each host sends to the other's
    RelayHint hints[kRelayNumbers][kWrapPeerCount]; // each sender's on A's relayed sockets (wrap)
    const IceAgent* orphaned[kMaxAgents] = {};      // A's sessions selected on a relayed address no allocation holds
};

void ServerLink::to_client(u16, const Endpoint& client, ConstSpan<u8> bytes, Ecn) noexcept
{
    StunMessage message;
    const bool parsed = message.parse(bytes) == StunRefusal::None;
    const u64 now = world->clock.now;
    StunAttribute lifetime;
    if (parsed && message.klass() == StunClass::Success && message.find(kStunAttributeLifetime, lifetime) &&
        lifetime.value.size() == 4U)
    {
        const u64 seconds = (u64{lifetime.value[0]} << 24U) | (u64{lifetime.value[1]} << 16U) |
                            (u64{lifetime.value[2]} << 8U) | u64{lifetime.value[3]};
        const u64 until = now + seconds * 1'000'000'000U;
        const auto erase = [&](FixedArray<Replayed, 12>& list)
        {
            for (usize index = list.size(); index > 0U; --index)
            {
                if (list[index - 1U].client == client)
                {
                    list.swap_remove(index - 1U);
                }
            }
        };
        const bool own = std::ranges::any_of(granted, [&](const Replayed& each) { return each.client == client; });
        if (message.method() == kStunMethodAllocate && fresh_allocate)
        {
            // A new allocation: the 5-tuple held none before it, and it is A's relay's.
            erase(replayed);
            erase(granted);
            CRD_FUZZ_REQUIRE(granted.try_push_back(Replayed{client, until}));
        }
        else if (message.method() == kStunMethodAllocate && replayed_allocate && !own)
        {
            // A replay's allocation (a copy of A's own Allocate gets that allocation's answer again: A's still).
            erase(replayed);
            CRD_FUZZ_REQUIRE(replayed.try_push_back(Replayed{client, until}));
        }
        else if (message.method() == kStunMethodRefresh && seconds != 0U)
        {
            // A refresh (a replayed one's too) extends whatever stands there.
            for (FixedArray<Replayed, 12>* list : {&replayed, &granted})
            {
                for (Replayed& each : *list)
                {
                    each.until_ns = (each.client == client) ? until : each.until_ns;
                }
            }
        }
    }
    // A delete the server answered (its success, LIFETIME 0, ends the whole of the single-family allocations here), or
    // a 437 to any request but an Allocate, says the 5-tuple holds none now: a replay's allocation there excuses no
    // later 437 (A's relay deletes one it meets, RFC 8656 section 7.2's note, and asks again).
    StunAttribute code;
    StunErrorCode answer;
    const bool none_held =
        parsed &&
        ((message.method() == kStunMethodRefresh && message.klass() == StunClass::Success &&
          message.find(kStunAttributeLifetime, lifetime) && lifetime.value.size() == 4U && lifetime.value[0] == 0U &&
          lifetime.value[1] == 0U && lifetime.value[2] == 0U && lifetime.value[3] == 0U) ||
         (message.method() != kStunMethodAllocate && message.klass() == StunClass::Error &&
          message.find(kStunAttributeErrorCode, code) && stun_read_error_code(code, answer) && answer.code == 437U));
    for (FixedArray<Replayed, 12>* list : {&replayed, &granted})
    {
        for (usize index = list->size(); none_held && index > 0U; --index)
        {
            if ((*list)[index - 1U].client == client)
            {
                list->swap_remove(index - 1U);
            }
        }
    }
    bool replay_made = false;
    for (const Replayed& made : replayed)
    {
        replay_made = replay_made || (made.client == client && now < made.until_ns);
    }
    if (fresh_allocate && parsed && message.klass() == StunClass::Error && !replay_made)
    {
        StunAttribute attribute;
        StunErrorCode error;
        CRD_FUZZ_REQUIRE(!message.find(kStunAttributeErrorCode, attribute) || !stun_read_error_code(attribute, error) ||
                         error.code != 437U);
    }
    Packet packet;
    packet.from = kTurn;
    packet.to = client;
    if (bytes.size() <= sizeof(packet.bytes))
    {
        std::memcpy(packet.bytes, bytes.data(), bytes.size());
        packet.size = bytes.size();
        static_cast<void>(world->wire.try_push_back(packet));
    }
}

void ServerLink::to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn, bool) noexcept
{
    Packet packet;
    packet.from = Endpoint{kRelayed, static_cast<u16>(49152U + relay)};
    packet.to = peer;
    if (bytes.size() <= sizeof(packet.bytes))
    {
        std::memcpy(packet.bytes, bytes.data(), bytes.size());
        packet.size = bytes.size();
        static_cast<void>(world->wire.try_push_back(packet));
    }
}

// RFC 7675 in the host: each socket of `host` (and A's relayed sockets, based at their relayed addresses while their
// allocations stand, S92) grants each peer exactly when a live session's agent of `side` consents there, and carries
// every peer it grants; a socket that is no base grants and carries nothing. Whatever the caller's hint, stale or out
// of range: one answer, the hint moved only to a grantor. The answers are a function of the host's ConsentView, so
// every hint is asked again whenever the view changed since the last check (an incremental check), the hintless
// question at every check; sockets of one base share their sessions' answers.
void check_consent(const World& world, Host& host, usize side)
{
    ConsentView view;
    u32 sockets[kViewSockets] = {};
    usize count = 0U;
    for (u32 socket = 0U; socket < host.count; ++socket)
    {
        view.bases[count] = host.pipes[socket].local;
        view.serving[count] =
            host.pipes[socket].open && host.ice.socket_of(view.bases[count]) == static_cast<isize>(socket);
        sockets[count++] = socket;
    }
    for (u32 number = 0U; side == 0U && number < kIceRelayedSockets; ++number)
    {
        IceRelayRoute route;
        const bool standing = host.ice.relay() != nullptr && host.ice.relay()->relayed_route(number, route);
        view.bases[count] = standing ? route.relayed : Endpoint{};
        view.serving[count] = standing;
        sockets[count++] = kFirstRelayedSocket + number;
    }
    for (usize index = 0U; index < kMaxAgents; ++index)
    {
        view.live[index] = world.live[side][index];
    }
    for (usize entry = 0U; entry < count; ++entry)
    {
        usize same = 0U;
        while (same < entry && !(view.bases[same] == view.bases[entry]))
        {
            ++same;
        }
        for (usize peer = 0U; peer < kPeerCount; ++peer)
        {
            for (usize index = 0U; same == entry && index < kMaxAgents; ++index)
            {
                const bool consents = view.live[index] != nullptr &&
                                      view.live[index]->consent(view.bases[entry], kPeers[peer], world.clock.now);
                view.consents[entry][peer] |= static_cast<u8>(consents ? (1U << index) : 0U);
            }
            view.consents[entry][peer] = view.consents[same][peer];
        }
    }
    const bool changed = !host.viewed || !(view == host.view);
    const auto live = [&](u32 index)
    {
        return index < kMaxAgents && view.live[index] != nullptr;
    };
    for (usize entry = 0U; entry < count; ++entry)
    {
        const u32 socket = sockets[entry];
        for (usize at = 0U; at < kPeerCount; ++at)
        {
            const Endpoint& peer = kPeers[at];
            const bool consented = view.consents[entry][at] != 0U;
            CRD_FUZZ_REQUIRE(!consented || !host.ice.base_lost(socket));
            u32 hint = ~0U; // out of every range
            const bool granted = host.ice.granted(socket, peer, world.clock.now, hint);
            CRD_FUZZ_REQUIRE(granted == consented);
            CRD_FUZZ_REQUIRE(granted == live(hint));
            for (u32 start = 0U; changed && start <= kMaxAgents; ++start)
            {
                u32 other = start;
                CRD_FUZZ_REQUIRE(host.ice.granted(socket, peer, world.clock.now, other) == granted);
                CRD_FUZZ_REQUIRE(granted ? live(other) : other == start);
            }
            CRD_FUZZ_REQUIRE(!granted || host.ice.carries(socket, peer));
            CRD_FUZZ_REQUIRE(view.serving[entry] || (!granted && !host.ice.carries(socket, peer)));
        }
    }
    host.view = view;
    host.viewed = true;
}

// The sockets of `host` that are no base now (lost, a free slot, opening or closing), bit i for socket i.
u32 idle_of(const Host& host)
{
    u32 idle = 0U;
    for (u32 socket = 0U; socket < host.count; ++socket)
    {
        const bool serving =
            host.pipes[socket].open && host.ice.socket_of(host.pipes[socket].local) == static_cast<isize>(socket);
        idle |= serving ? 0U : (1U << socket);
    }
    return idle;
}

// host_candidates(): every base served, and only those, best first under unique descending preferences.
void check_hosts(const Host& host)
{
    IceGathered hosts[4];
    const usize listed = host.ice.host_candidates(Span<IceGathered>(hosts));
    const u32 idle = idle_of(host);
    usize served = 0U;
    for (u32 socket = 0U; socket < host.count; ++socket)
    {
        served += ((idle >> socket) & 1U) == 0U ? 1U : 0U;
    }
    CRD_FUZZ_REQUIRE(listed == served);
    for (usize index = 0U; index < listed; ++index)
    {
        CRD_FUZZ_REQUIRE(hosts[index].type == IceCandidateType::Host && hosts[index].address == hosts[index].base);
        CRD_FUZZ_REQUIRE(host.ice.socket_of(hosts[index].base) >= 0);
        CRD_FUZZ_REQUIRE(index == 0U || hosts[index].local_preference < hosts[index - 1U].local_preference);
    }
}

// Whether `message` is a Refresh of LIFETIME 0: a delete (RFC 8656 section 7.2).
bool deletes(const StunMessage& message)
{
    StunAttribute lifetime;
    return message.find(kStunAttributeLifetime, lifetime) && lifetime.value.size() == 4U && lifetime.value[0] == 0U &&
           lifetime.value[1] == 0U && lifetime.value[2] == 0U && lifetime.value[3] == 0U;
}

// `packet` onto the wire, unless the direct path between the hosts is blocked and it would take it: only datagrams to
// or from the TURN server and its relayed addresses pass then.
void put(World& world, const Packet& packet)
{
    const auto relay_side = [](const Endpoint& endpoint)
    {
        return endpoint == kTurn || endpoint.address == kRelayed;
    };
    if (!world.direct_blocked || relay_side(packet.from) || relay_side(packet.to))
    {
        static_cast<void>(world.wire.try_push_back(packet));
    }
}

// What a host sent: STUN Binding messages, and A's TURN messages and ChannelData to its server; section 14.2's floor
// on its new transactions.
void collect(World& world, Host& host, u32 lost)
{
    for (usize socket = 0U; socket < host.count; ++socket)
    {
        CRD_FUZZ_REQUIRE(((lost >> socket) & 1U) == 0U || host.pipes[socket].outbound.empty());
        for (const Packet& packet : host.pipes[socket].outbound)
        {
            const bool to_server = packet.to == kTurn;
            CRD_FUZZ_REQUIRE(!to_server || &host == &world.a);
            StunMessage message;
            if (message.parse(ConstSpan<u8>(packet.bytes, packet.size)) != StunRefusal::None)
            {
                // ChannelData (RFC 8656 section 12.4): a channel number of 0x4000 to 0x4FFF, then its length.
                CRD_FUZZ_REQUIRE(to_server && packet.size >= 4U && packet.bytes[0] >= 0x40U &&
                                 packet.bytes[0] <= 0x4FU);
                put(world, packet);
                continue;
            }
            CRD_FUZZ_REQUIRE(to_server || message.method() == kStunMethodBinding);
            const Endpoint& local = host.pipes[socket].local;
            if (to_server && message.klass() == StunClass::Request && message.method() == kStunMethodAllocate)
            {
                World::AllocateOnWire* latest = world.latest_allocate(local);
                if (latest == nullptr)
                {
                    CRD_FUZZ_REQUIRE(world.latest_allocates.try_push_back(World::AllocateOnWire{local, message.id()}));
                    latest = &world.latest_allocates[world.latest_allocates.size() - 1U];
                }
                if (!(latest->id == message.id()))
                {
                    *latest = World::AllocateOnWire{local, message.id()};
                }
                ++latest->sends;
            }
            if (to_server && message.klass() == StunClass::Request && message.method() == kStunMethodRefresh &&
                deletes(message))
            {
                const World::AllocateOnWire* latest = world.latest_allocate(local);
                CRD_FUZZ_REQUIRE(latest != nullptr && (latest->answered || latest->sends >= StunTimers{}.requests));
            }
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
            put(world, packet);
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
    for (Pipe& pipe : world.b.pipes)
    {
        if (pipe.local == to)
        {
            return &pipe;
        }
    }
    return nullptr;
}

void deliver(World& world, const Packet& packet)
{
    const ConstSpan<u8> bytes(packet.bytes, packet.size);
    if (packet.to == kTurn)
    {
        StunMessage message;
        bool allocate = false;
        bool fresh = false;
        if (message.parse(bytes) == StunRefusal::None && message.method() == kStunMethodAllocate &&
            message.klass() == StunClass::Request)
        {
            allocate = true;
            fresh = true;
            for (const StunId& id : world.allocates)
            {
                fresh = fresh && !(id == message.id());
            }
            fresh = fresh && world.allocates.try_push_back(message.id());
        }
        world.link.fresh_allocate = fresh;
        world.link.replayed_allocate = allocate && !fresh;
        world.server->on_client(0U, packet.from, bytes, Ecn::NotEct, world.clock.now);
        world.link.fresh_allocate = false;
        world.link.replayed_allocate = false;
        return;
    }
    if (packet.to.address == kRelayed && packet.to.port >= 49152U)
    {
        world.server->on_peer(packet.to.port - 49152U, packet.from, bytes, Ecn::NotEct, world.clock.now);
        return;
    }
    Pipe* const pipe = pipe_at(world, packet.to);
    if (pipe != nullptr)
    {
        StunMessage message;
        World::AllocateOnWire* const latest = world.latest_allocate(packet.to);
        if (packet.from == kTurn && latest != nullptr && message.parse(bytes) == StunRefusal::None &&
            message.method() == kStunMethodAllocate && message.klass() != StunClass::Request &&
            message.klass() != StunClass::Indication && message.id() == latest->id)
        {
            latest->answered = true;
        }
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
    config.permits = (side == 0U) ? world.a.ice.permits() : nullptr;
    world.agents[side][slot] = std::make_unique<IceAgent>(config);
    return *world.agents[side][slot];
}

// The application's signalling for a generation both hosts took: the host candidates they reported, then every
// candidate list ended, A's (and so B's remote one) only once its gathering ended when A relays (trickle()).
void exchange(World& world, IceAgent& a, IceAgent& b)
{
    const bool relayed = world.a.signals.relayed;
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
    a.end_of_remote_candidates();
    b.end_of_local_candidates();
    if (!relayed)
    {
        a.end_of_local_candidates();
        b.end_of_remote_candidates();
    }
}

// A's relayed candidates trickled to their sessions' peers, and the candidates of a session whose gathering ended
// ended on both sides.
void trickle(World& world)
{
    Signals& signals = world.a.signals;
    for (const Signals::Trickled& trickled : signals.trickled)
    {
        if (world.peer_of[trickled.session] != nullptr)
        {
            static_cast<void>(world.peer_of[trickled.session]->add_remote(trickled.candidate));
        }
    }
    signals.trickled.clear();
    for (u32 session = 0U; session < kMaxAgents; ++session)
    {
        if (((signals.gathered >> session) & 1U) != 0U && world.live[0][session] != nullptr)
        {
            world.live[0][session]->end_of_local_candidates();
            if (world.peer_of[session] != nullptr)
            {
                world.peer_of[session]->end_of_remote_candidates();
            }
        }
    }
    signals.gathered = 0U;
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
        world.peer_of[index] = (side == 0U) ? next[1] : world.peer_of[index];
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

// A session of A selected on a relayed address whose allocation ended (expired, lost to a 437, deleted out of sync)
// is Completed there at the end of one turn at most: the next fails it on the lost base (S92 decision 7).
void check_orphans(World& world)
{
    const IceRelay* const relay = world.a.ice.relay();
    for (usize index = 0U; index < kMaxAgents; ++index)
    {
        const IceAgent* const agent = world.live[0][index];
        Endpoint base;
        Endpoint remote;
        bool orphan = agent != nullptr && agent->state() == IceState::Completed && agent->selected(base, remote) &&
                      base.address == kRelayed;
        for (u32 number = 0U; orphan && relay != nullptr && number < kIceRelayedSockets; ++number)
        {
            IceRelayRoute route;
            orphan = !(relay->relayed_route(number, route) && route.relayed == base);
        }
        CRD_FUZZ_REQUIRE(!orphan || world.orphaned[index] != agent);
        world.orphaned[index] = orphan ? agent : nullptr;
    }
}

// A check goes through an allocation only under a permission its client holds (RFC 8656 section 9: a permission is
// its allocation's, and lapses unrefreshed): the relay reads Granted toward a peer only while the allocation's client
// believes that permission live.
void check_permissions(const World& world)
{
    const IceRelay* const relay = world.a.ice.relay();
    for (u32 number = 0U; relay != nullptr && number < kIceRelayedSockets; ++number)
    {
        IceRelayRoute route;
        if (!relay->relayed_route(number, route))
        {
            continue;
        }
        const TurnClient* const client = relay->client(route.relayed);
        for (const Endpoint& peer : kPeers)
        {
            CRD_FUZZ_REQUIRE(relay->permission(route.relayed, peer.address) != IcePermission::Granted ||
                             (client != nullptr && client->permitted(peer.address, world.clock.now)));
        }
    }
}

void turn(World& world)
{
    trickle(world);
    static_cast<void>(world.server->on_timers(world.clock.now));
    const u32 lost = lost_of(world.a);
    for (Host* host : {&world.a, &world.b})
    {
        const u64 next = host->loop.poll();
        CRD_FUZZ_REQUIRE(next > world.clock.now);
        const IoLoopCounters& counters = host->loop.counters();
        CRD_FUZZ_REQUIRE(counters.multiplexed == host->ice.counters().received);
        CRD_FUZZ_REQUIRE(host->ice.counters().unmatched <= host->ice.counters().received);
        CRD_FUZZ_REQUIRE(counters.sockets_opened == host->ice.counters().slots_opened); // only the host opens slots
    }
    // A slot taken up this turn may send in it: what is no base after the turn sent nothing.
    collect(world, world.a, lost | idle_of(world.a));
    collect(world, world.b, 0U);
    check_consent(world, world.a, 0U);
    check_consent(world, world.b, 1U);
    check_hosts(world.a);
    check_orphans(world);
    check_permissions(world);
    // The relay's counts, and only served bases relaying.
    const IceHostCounters& counted = world.a.ice.counters();
    CRD_FUZZ_REQUIRE(counted.relayed_received + counted.relayed_unrouted <= counted.turn_received);
    CRD_FUZZ_REQUIRE(world.a.loop.counters().channel_data <= counted.turn_received);
    CRD_FUZZ_REQUIRE((world.a.ice.channel_sockets() & idle_of(world.a)) == 0U);
    CRD_FUZZ_REQUIRE(world.a.ice.channel_sockets() == 0U || world.a.signals.relayed);
    CRD_FUZZ_REQUIRE(world.a.loop.counters().relayed_too_big == world.a.quic.relayed_reports);
    CRD_FUZZ_REQUIRE(world.a.quic.relayed_reports <= world.server_reports);
    CRD_FUZZ_REQUIRE(world.b.quic.relayed_reports == 0U);
    // One TURN server, of the family of all A's addresses, and three sockets: with a closed socket's entries freed
    // (IceRelay::remove_base) the relay always has one for a base, the same address and port back included.
    CRD_FUZZ_REQUIRE(counted.relay_bases_refused == 0U);
}

// What the application's calls between turns sent (a session leaving the relay: its deletes), at their time.
void sent_between_turns(World& world)
{
    collect(world, world.a, lost_of(world.a) | idle_of(world.a));
    collect(world, world.b, 0U);
}

// A datagram of the input's wrapped on relayed socket kFirstRelayedSocket + `number` of A toward one of kWrapPeers
// (IceHost::wrap, as the QUIC host sends on a relayed path, S92), under that sender's hint, new when `fresh`. Exactly
// the result's counter moves. ChannelData goes only toward the peer a live, completed session selected from the
// socket's relayed address, under the channel the relay names for it now, by a served base toward the server, and
// joins the wire; a Send indication only toward a pair a live session that has not failed carries; with no allocation
// standing, nothing (S92 decision 6).
void wrap(World& world, Reader& input, bool fresh)
{
    const u32 number = input.byte() % kRelayNumbers;
    const usize which = input.byte() % kWrapPeerCount;
    const Endpoint& peer = kWrapPeers[which];
    Packet packet;
    packet.size = kRelayHeaderBytes + input.byte();
    for (usize index = kRelayHeaderBytes; index < packet.size; ++index)
    {
        packet.bytes[index] = input.byte();
    }
    RelayHint& hint = world.hints[number][which];
    hint = fresh ? RelayHint{} : hint;
    const IceHostCounters before = world.a.ice.counters();
    RelayRoute route;
    const RelayWrap result = world.a.ice.wrap(kFirstRelayedSocket + number, peer, Span<u8>(packet.bytes, packet.size),
                                              Ecn::NotEct, world.clock.now, hint, route);
    const IceHostCounters& after = world.a.ice.counters();
    CRD_FUZZ_REQUIRE(after.relayed_wrapped - before.relayed_wrapped == ((result == RelayWrap::Wrapped) ? 1U : 0U));
    CRD_FUZZ_REQUIRE(after.relayed_indicated - before.relayed_indicated == ((result == RelayWrap::Sent) ? 1U : 0U));
    CRD_FUZZ_REQUIRE(after.relayed_dropped - before.relayed_dropped == ((result == RelayWrap::Dropped) ? 1U : 0U));
    // What A's live sessions ask for from the socket's relayed address, by the world's own account of them.
    IceRelayRoute under;
    const IceRelay* const relay = world.a.ice.relay();
    const bool standing = relay != nullptr && relay->relayed_route(number, under);
    bool selected = false;
    bool carried = false;
    for (const IceAgent* agent : world.live[0])
    {
        Endpoint base;
        Endpoint remote;
        selected = selected || (standing && agent != nullptr && agent->state() == IceState::Completed &&
                                agent->selected(base, remote) && base == under.relayed && remote == peer);
        carried = carried || (standing && agent != nullptr && agent->state() != IceState::Failed &&
                              agent->carries(under.relayed, peer));
    }
    CRD_FUZZ_REQUIRE(result != RelayWrap::Sent || carried);
    if (result != RelayWrap::Wrapped)
    {
        return;
    }
    // ChannelData's header (RFC 8656 section 12.4): the channel, then the data's length.
    const u16 channel = static_cast<u16>((u32{packet.bytes[0]} << 8U) | packet.bytes[1]);
    const usize length = (usize{packet.bytes[2]} << 8U) | packet.bytes[3];
    u64 until = 0U;
    CRD_FUZZ_REQUIRE(selected);
    CRD_FUZZ_REQUIRE(channel >= 0x4000U && channel <= 0x4FFFU && length == packet.size - kRelayHeaderBytes);
    CRD_FUZZ_REQUIRE(relay->channel(number, peer, world.clock.now, until) == channel);
    CRD_FUZZ_REQUIRE(route.server == kTurn && route.socket < world.a.count &&
                     (((lost_of(world.a) | idle_of(world.a)) >> route.socket) & 1U) == 0U &&
                     world.a.ice.socket_of(under.base) == static_cast<isize>(route.socket));
    packet.from = world.a.pipes[route.socket].local;
    packet.to = route.server;
    put(world, packet);
}

// A path MTU probe of the input's on relayed socket kFirstRelayedSocket + `number` of A toward one of kWrapPeers
// (IceHost::probe, S92 decision 2), at a size the wire's datagrams carry inside its Send indication or above what the
// relay may send (RelayRoute::probe_bytes). Exactly the result's counter moves; a probe leaves only through an
// allocation whose server took DONT-FRAGMENT, no larger than probe_bytes, toward a pair a live session of A that has
// not failed carries.
void probe(World& world, Reader& input)
{
    const u32 number = input.byte() % kRelayNumbers;
    const Endpoint& peer = kWrapPeers[input.byte() % kWrapPeerCount];
    const u8 size_byte = input.byte();
    u8 bytes[kIceHostSlotBytes + 64U] = {};
    bytes[0] = input.byte();
    const usize most = kIceHostSlotBytes - kTurnSendIndicationBytes;
    const usize size = (size_byte < 192U) ? usize{size_byte} * 6U : most + 1U + (size_byte - 192U);
    static_assert(191U * 6U + kTurnSendIndicationBytes <= kIceHostDatagram, "a probe sent fits the wire's datagrams");
    const IceHostCounters before = world.a.ice.counters();
    const RelayWrap result =
        world.a.ice.probe(kFirstRelayedSocket + number, peer, ConstSpan<u8>(bytes, size), Ecn::NotEct, world.clock.now);
    const IceHostCounters& after = world.a.ice.counters();
    CRD_FUZZ_REQUIRE(result != RelayWrap::Wrapped);
    CRD_FUZZ_REQUIRE(after.relayed_probes - before.relayed_probes == ((result == RelayWrap::Sent) ? 1U : 0U));
    CRD_FUZZ_REQUIRE(after.relayed_dropped - before.relayed_dropped == ((result == RelayWrap::Dropped) ? 1U : 0U));
    CRD_FUZZ_REQUIRE(after.relayed_wrapped == before.relayed_wrapped &&
                     after.relayed_indicated == before.relayed_indicated);
    if (result != RelayWrap::Sent)
    {
        return;
    }
    IceRelayRoute under;
    const IceRelay* const relay = world.a.ice.relay();
    CRD_FUZZ_REQUIRE(relay != nullptr && relay->relayed_route(number, under) && under.dont_fragment && size <= most);
    bool carried = false;
    for (const IceAgent* agent : world.live[0])
    {
        carried =
            carried || (agent != nullptr && agent->state() != IceState::Failed && agent->carries(under.relayed, peer));
    }
    CRD_FUZZ_REQUIRE(carried);
}

// A Packet Too Big report to A's socket `socket % 2`, from the TURN server or the `attacker`, quoting the `pick`th
// datagram the wire holds from A to its server, cut after `cut` x 5 + 1 bytes, under a limit of 40 + `limit` x 6
// bytes (to kMostReported). With no such datagram on the wire, nothing (the input's bytes are read all the same).
void report(World& world, Reader& input, bool attacker)
{
    const u8 pick = input.byte();
    const u8 cut = input.byte();
    const u8 limit = input.byte();
    const u8 socket = input.byte();
    usize count = 0U;
    for (const Packet& packet : world.wire)
    {
        count += (packet.to == kTurn) ? 1U : 0U;
    }
    if (count == 0U)
    {
        return;
    }
    usize skip = pick % count;
    for (const Packet& packet : world.wire)
    {
        if (!(packet.to == kTurn) || skip-- != 0U)
        {
            continue;
        }
        Packet quote = packet;
        const usize kept = usize{cut} * 5U + 1U;
        quote.size = (kept < packet.size) ? kept : packet.size;
        quote.from = attacker ? kEndpoints[3] : kTurn;
        quote.to = kEndpoints[socket % 2U];
        quote.too_big = 40U + u32{limit} * 6U;
        world.server_reports += attacker ? 0U : 1U;
        deliver(world, quote);
        return;
    }
}

// A's addresses read (IceHost::on_addresses): bit i of `mask` holds A's socket i's (0 and 1), bits 2 and 3 the gained
// ones; bit 4 fails the slot opener's opens, bit 5 has the loop refuse the slots it opens. A socket open on an address
// is a lost base exactly when the read lacks it; a base it serves is one the read holds.
void change_addresses(World& world, u8 mask)
{
    HostAddress addresses[4];
    usize count = 0U;
    const IpAddress all[4] = {kEndpoints[0].address, kEndpoints[1].address, kGained[0], kGained[1]};
    const auto present = [&](const IpAddress& address)
    {
        for (usize index = 0U; index < 4U; ++index)
        {
            if (((mask >> index) & 1U) != 0U && all[index] == address)
            {
                return true;
            }
        }
        return false;
    };
    for (usize index = 0U; index < 4U; ++index)
    {
        if (((mask >> index) & 1U) != 0U)
        {
            addresses[count++].address = all[index];
        }
    }
    world.slots.fail = (mask & 0x10U) != 0U;
    world.slots.small = (mask & 0x20U) != 0U;
    world.a.ice.on_addresses(ConstSpan<HostAddress>(addresses, count), true, world.clock.now);
    for (u32 socket = 0U; socket < world.a.count; ++socket)
    {
        const Pipe& pipe = world.a.pipes[socket];
        if (!pipe.open)
        {
            continue;
        }
        CRD_FUZZ_REQUIRE(world.a.ice.base_lost(socket) == !present(pipe.local.address));
        CRD_FUZZ_REQUIRE(world.a.ice.socket_of(pipe.local) != static_cast<isize>(socket) ||
                         present(pipe.local.address));
    }
    check_hosts(world.a);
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
    const u8 control = input.byte();
    const usize sessions = 1U + (control & 0x7FU) % kMaxSessions;
    World world(heap, (control & 0x80U) != 0U, (control & 0x40U) != 0U);
    world.sessions = sessions;
    CRD_FUZZ_REQUIRE(world.server->ready() && world.a.ice.ready() && world.a.loop.ready() && world.b.ice.ready() &&
                     world.b.loop.ready());
    IceGathered a_hosts[2];
    for (usize index = 0U; index < 2U; ++index)
    {
        a_hosts[index].address = kEndpoints[index];
        a_hosts[index].base = kEndpoints[index];
        a_hosts[index].local_preference = static_cast<u16>(65535U - 256U * index);
    }
    IceGathered b_hosts[2];
    for (usize index = 0U; index < 2U; ++index)
    {
        b_hosts[index].address = kB[index];
        b_hosts[index].base = kB[index];
    }
    for (usize index = 0U; index < sessions; ++index)
    {
        IceAgent& a = make_agent(world, 0U, index, IceRole::Controlling);
        IceAgent& b = make_agent(world, 1U, index, IceRole::Controlled);
        CRD_FUZZ_REQUIRE(a.set_remote_credentials(b.local_ufrag(), b.local_password()));
        CRD_FUZZ_REQUIRE(b.set_remote_credentials(a.local_ufrag(), a.local_password()));
        CRD_FUZZ_REQUIRE(world.a.ice.add(IceSession{&a, nullptr}, ConstSpan<IceGathered>(a_hosts, 2U)) ==
                         static_cast<isize>(index));
        CRD_FUZZ_REQUIRE(world.b.ice.add(IceSession{&b, nullptr}, ConstSpan<IceGathered>(&b_hosts[index % 2U], 1U)) ==
                         static_cast<isize>(index));
        world.live[0][index] = &a;
        world.live[1][index] = &b;
        world.peer_of[index] = &b;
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
                const u8 source = input.byte() % 5U;
                packet.from = (source < 4U) ? kEndpoints[source] : kTurn;
                const u8 target = input.byte();
                // Bit 7: to a relayed address of A at the server, which relays it as a peer's (B's when it is the
                // source) once A permits it.
                packet.to = ((operation & 0x80U) != 0U) ? Endpoint{kRelayed, static_cast<u16>(49152U + target % 4U)}
                                                        : kEndpoints[target % 3U];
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
                    // An empty datagram (a Send indication's empty DATA, relayed) has no byte to flip: replayed as is.
                    Packet packet = world.wire[pick % world.wire.size()];
                    if (packet.size != 0U)
                    {
                        const usize at = place % packet.size;
                        packet.bytes[at] = static_cast<u8>(packet.bytes[at] ^ (1U + flip));
                    }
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
                    // A on a base host_candidates() lists, or on one of its first two (perhaps lost or reclaimed).
                    IceGathered choices[6];
                    const usize served = world.a.ice.host_candidates(Span<IceGathered>(choices, 4U));
                    choices[served] = a_hosts[0];
                    choices[served + 1U] = a_hosts[1];
                    restart(world, session, choices[input.byte() % (served + 2U)], b_hosts[session % 2U]);
                    sent_between_turns(world);
                    break;
                }
                world.a.ice.remove(world.current[0][session]);
                world.live[0][world.current[0][session]] = nullptr;
                sent_between_turns(world);
                break;
            }
            default:
                if ((operation & 0x10U) != 0U)
                {
                    change_addresses(world, input.byte());
                    sent_between_turns(world);
                    break;
                }
                if ((operation & 0x60U) == 0x60U) // the direct path between the hosts blocked or unblocked
                {
                    world.direct_blocked = !world.direct_blocked;
                    break;
                }
                if ((operation & 0x20U) != 0U) // a wrap, with a new hint on bit 7
                {
                    wrap(world, input, (operation & 0x80U) != 0U);
                    sent_between_turns(world);
                    break;
                }
                if ((operation & 0x40U) != 0U) // a probe, or (bit 7) a Packet Too Big report from the attacker on bit 3
                {
                    if ((operation & 0x80U) != 0U)
                    {
                        report(world, input, (operation & 0x08U) != 0U);
                    }
                    else
                    {
                        probe(world, input);
                        sent_between_turns(world);
                    }
                    break;
                }
                if ((operation & 0x08U) != 0U) // the TURN server restarts, or (bit 7) the clock jumps seconds
                {
                    if ((operation & 0x80U) != 0U)
                    {
                        world.clock.now += (1U + u64{input.byte()}) * 1000U * kMs;
                        turn(world);
                        break;
                    }
                    world.restart_server();
                    break;
                }
                world.clock.now += 1U;
                turn(world);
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
            moved[length++] = 0x17U; // A's addresses without socket 0's
            moved[length++] = 0x02U;
        }
        if (step == 110U)
        {
            moved[length++] = 0x17U; // both again
            moved[length++] = 0x03U;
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
    // The same session completed; A gains an address (its slot opened); then socket 0's address leaves as a second is
    // gained (socket 0 reclaimed for it); the session restarted onto the slot's base, later onto the reclaimed one.
    u8 gained[2560] = {0U};
    length = 1U;
    for (usize step = 0U; step < 240U; ++step)
    {
        const u8 changes[][3] = {{0x17U, 0x07U, 0U}, {0x17U, 0x0EU, 0U}, {0x0EU, 0x00U, 0x01U}, {0x0EU, 0x00U, 0x02U}};
        const usize at_step[] = {100U, 110U, 120U, 180U};
        for (usize change = 0U; change < 4U; ++change)
        {
            if (step == at_step[change])
            {
                gained[length++] = changes[change][0];
                gained[length++] = changes[change][1];
                if (changes[change][0] == 0x0EU)
                {
                    gained[length++] = changes[change][2];
                }
            }
        }
        gained[length++] = 0x00U; // advance 10 ms and turn
        gained[length++] = 9U;
        for (usize datagram = 0U; datagram < 4U; ++datagram)
        {
            gained[length++] = 0x01U; // deliver the first datagram of the wire
            gained[length++] = 0x00U;
        }
    }
    sink.add("gained", gained, length);
    // With A's relay: one session turned every 10 ms with four datagrams delivered a turn for two seconds (its
    // allocation made, its relayed candidate trickled and checked), channel data from the server's address before the
    // allocation and after it, then a Data indication's bare header; then socket 0's address lost and restored; then
    // the session removed between turns 10 ms apart (its deletes, each on the floor: libFuzzer found two leaving at
    // once when the relay heard of the removal before the turn); then a second more.
    u8 relayed[kMaxInput] = {0x80U};
    length = 1U;
    const auto channel_data = [&]
    {
        // Inject from the server to A's socket 0: 48 bytes of ChannelData on channel 0x4000, long enough for the
        // ingress to hand on as a short header if the loop gave it to QUIC.
        const u8 head[] = {0x04U, 0x04U, 0x00U, 48U, 0x40U, 0x00U, 0x00U, 44U};
        for (const u8 byte : head)
        {
            relayed[length++] = byte;
        }
        for (usize index = 0U; index < 44U; ++index)
        {
            relayed[length++] = static_cast<u8>(index);
        }
    };
    channel_data();
    for (usize step = 0U; step < 360U; ++step)
    {
        if (step == 200U)
        {
            channel_data();
            const u8 header[] = {0x04U, 0x04U, 0x00U, 0x14U, 0x00U, 0x17U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U,
                                 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU};
            for (const u8 byte : header)
            {
                relayed[length++] = byte;
            }
        }
        if (step == 220U)
        {
            relayed[length++] = 0x17U; // A's addresses without socket 0's
            relayed[length++] = 0x02U;
        }
        if (step == 230U)
        {
            relayed[length++] = 0x17U; // both again
            relayed[length++] = 0x03U;
        }
        if (step == 260U)
        {
            relayed[length++] = 0x06U; // A's session 0 removed
            relayed[length++] = 0x00U;
        }
        relayed[length++] = 0x00U; // advance 10 ms and turn
        relayed[length++] = 9U;
        for (usize datagram = 0U; datagram < 4U; ++datagram)
        {
            relayed[length++] = 0x01U; // deliver the first datagram of the wire
            relayed[length++] = 0x00U;
        }
    }
    sink.add("relayed", relayed, length);
    // With A's relay, two sessions and the direct path between the hosts blocked, so each completes through the relay
    // (B's session 0 on its first socket, its session 1 on its second): turned every 10 ms with six datagrams
    // delivered a turn for two seconds (allocations, permissions, checks as Send and Data indications, nomination,
    // ChannelBind, then consent as ChannelData); B's QUIC to A's relayed addresses at the server; wraps on both
    // allocations toward every wrap peer; session 0 removed, the same wraps under the hints kept and under new ones;
    // then 0.4 s more and the wraps again. Each of S92 decision 6's rules fails it alone: the routes a leave changes,
    // the selection a channel needs and the pair a Send indication needs.
    u8 through[kMaxInput] = {0x81U};
    length = 1U;
    const auto wraps = [&](u8 operation)
    {
        for (const u8 number : {u8{0U}, u8{2U}})
        {
            for (u8 peer = 0U; peer < kWrapPeerCount; ++peer)
            {
                const u8 bytes[] = {operation, number, peer, 8U, 0x40U, 1U, 2U, 3U, 4U, 5U, 6U, 7U};
                for (const u8 byte : bytes)
                {
                    through[length++] = byte;
                }
            }
        }
    };
    through[length++] = 0x67U; // the direct path blocked
    for (usize step = 0U; step < 240U; ++step)
    {
        if (step == 190U)
        {
            for (u8 target = 0U; target < 4U; ++target)
            {
                // B's first socket to A's relayed address `target`: 44 bytes from a QUIC short header's first byte,
                // long enough for the ingress to hand on.
                const u8 head[] = {0x84U, 0x02U, target, 44U};
                for (const u8 byte : head)
                {
                    through[length++] = byte;
                }
                for (u8 index = 0U; index < 44U; ++index)
                {
                    through[length++] = static_cast<u8>(0x41U + index);
                }
            }
        }
        if (step == 200U)
        {
            wraps(0x27U);
            through[length++] = 0x06U; // A's session 0 removed
            through[length++] = 0x00U;
            wraps(0x27U);
            wraps(0xA7U);
        }
        through[length++] = 0x00U; // advance 10 ms and turn
        through[length++] = 9U;
        for (usize datagram = 0U; datagram < 6U; ++datagram)
        {
            through[length++] = 0x01U; // deliver the first datagram of the wire
            through[length++] = 0x00U;
        }
    }
    wraps(0x27U);
    wraps(0xA7U);
    sink.add("through-relay", through, length);
    // The same two sessions through the relay, A's Allocates carrying DONT-FRAGMENT: at 1.9 s path MTU probes on both
    // allocations toward every wrap peer, at 600 bytes and above what the relay may send, then Packet Too Big reports
    // to both of A's sockets quoting what the wire holds from A to its server (whole, then cut after 11 bytes under a
    // limit that leaves nothing), from the server and from the attacker; the reports again after each of the next
    // turns.
    u8 probed[kMaxInput] = {0xC0U};
    length = 1U;
    const auto reports = [&]
    {
        for (u8 pick = 0U; pick < 3U; ++pick)
        {
            const u8 bytes[] = {0xC7U, pick, 255U, 200U, pick, 0xC7U, pick, 2U, 5U, 0U, 0xCFU, pick, 255U, 200U, 0U};
            for (const u8 byte : bytes)
            {
                probed[length++] = byte;
            }
        }
    };
    probed[length++] = 0x67U; // the direct path blocked
    for (usize step = 0U; step < 230U; ++step)
    {
        if (step == 190U)
        {
            for (const u8 number : {u8{0U}, u8{2U}})
            {
                for (u8 peer = 0U; peer < kWrapPeerCount; ++peer)
                {
                    const u8 bytes[] = {0x47U, number, peer, 100U, 0x41U, 0x47U, number, peer, 200U, 0x41U};
                    for (const u8 byte : bytes)
                    {
                        probed[length++] = byte;
                    }
                }
            }
        }
        if (step >= 191U && step < 196U)
        {
            reports();
        }
        probed[length++] = 0x00U; // advance 10 ms and turn
        probed[length++] = 9U;
        for (usize datagram = 0U; datagram < 6U; ++datagram)
        {
            probed[length++] = 0x01U; // deliver the first datagram of the wire
            probed[length++] = 0x00U;
        }
    }
    sink.add("probed", probed, length);
    // The two sessions through the relay, complete by 1.8 s; then the clock jumps 25 s nine times, 80 ms of turns
    // after each keeping consent; at 228 s the TURN server restarts, and the clock jumps 16 s: the permissions'
    // refreshes, due a minute before their 300 s end, meet the new server's 437 well inside consent's 30 s, the
    // allocation ends and both sessions, selected on its relayed address, fail at the next turn; then wraps on both
    // relayed sockets toward every wrap peer under the hints kept from before the end and under new ones.
    u8 ended[kMaxInput] = {0x81U};
    length = 1U;
    ended[length++] = 0x67U; // the direct path blocked
    const auto turns = [&](usize count)
    {
        for (usize step = 0U; step < count; ++step)
        {
            ended[length++] = 0x00U; // advance 10 ms and turn
            ended[length++] = 9U;
            for (usize datagram = 0U; datagram < 6U; ++datagram)
            {
                ended[length++] = 0x01U; // deliver the first datagram of the wire
                ended[length++] = 0x00U;
            }
        }
    };
    turns(120U);
    for (usize jump = 0U; jump < 9U; ++jump)
    {
        ended[length++] = 0x8FU; // the clock jumps 25 s
        ended[length++] = 24U;
        turns(8U);
    }
    const auto ended_wraps = [&](u8 operation)
    {
        for (const u8 number : {u8{0U}, u8{2U}})
        {
            for (u8 peer = 0U; peer < kWrapPeerCount; ++peer)
            {
                const u8 bytes[] = {operation, number, peer, 8U, 0x40U, 1U, 2U, 3U, 4U, 5U, 6U, 7U};
                for (const u8 byte : bytes)
                {
                    ended[length++] = byte;
                }
            }
        }
    };
    ended_wraps(0xA7U);      // hints taken while the allocation stands
    ended[length++] = 0x0FU; // the TURN server restarts
    ended[length++] = 0x8FU; // the clock jumps 16 s
    ended[length++] = 15U;
    turns(20U);
    ended_wraps(0x27U); // under the hints kept
    ended_wraps(0xA7U); // under new ones
    turns(2U);
    sink.add("allocation-ended", ended, length);
    // The two sessions through the relay, complete by 1.2 s; then socket 0's address leaves for 320 s, past the
    // permissions' 300 s and within its allocation's lifetime; both sessions restart on socket 1, gathering again when
    // the address returns, so socket 0's allocation is resumed by a refresh. Its client asks again for the permissions
    // that lapsed while nothing ran it, and the relay reads them Asked, not Granted, until the server answers.
    u8 resumed[kMaxInput] = {0x81U, 0x67U};
    length = 2U;
    const auto resumed_turns = [&](usize count)
    {
        for (usize step = 0U; step < count; ++step)
        {
            resumed[length++] = 0x00U; // advance 10 ms and turn
            resumed[length++] = 9U;
            for (usize datagram = 0U; datagram < 6U; ++datagram)
            {
                resumed[length++] = 0x01U; // deliver the first datagram of the wire
                resumed[length++] = 0x00U;
            }
        }
    };
    resumed_turns(120U);
    const u8 away[] = {0x17U, 0x02U}; // A's addresses without socket 0's
    for (const u8 byte : away)
    {
        resumed[length++] = byte;
    }
    resumed_turns(2U);
    // The clock jumps 256 s and 64 s; both sessions restart, A on socket 1 (host_candidates()' first); both addresses.
    const u8 restarted_away[] = {0x8FU, 255U, 0x8FU, 63U, 0x0EU, 0x00U, 0x00U, 0x0EU, 0x01U, 0x00U};
    for (const u8 byte : restarted_away)
    {
        resumed[length++] = byte;
    }
    resumed_turns(3U);
    resumed[length++] = 0x17U;
    resumed[length++] = 0x03U;
    resumed_turns(80U);
    sink.add("resumed-past-permissions", resumed, length);
    // The two sessions through the relay (on socket 0's allocation), complete by 1.2 s, kept by 60 ms of turns after
    // each of 23 jumps of 25 s and one of 22 s, the allocation's Refresh dropped each time it is sent (at 553 s, 578 s
    // and 600.6 s). At 601.09 s, past its 601.01 s expiry and with no timer of the host's due, the poll first reads two
    // datagrams from the server on a channel A never bound: the first runs the allocation's timers, which end it.
    // Then session 0 restarts, its new generation joining the relay, which makes the allocation anew (Due), and more
    // of the server's channel data arrives on socket 0: the relay takes it as no allocation's, so it goes to QUIC.
    // Without 67955f1d1's IceHost::on_channel noting the routes, the host still names socket 0 as relaying there.
    u8 expired[kMaxInput] = {0x81U, 0x67U};
    length = 2U;
    const auto expired_turns = [&](usize count)
    {
        for (usize step = 0U; step < count; ++step)
        {
            expired[length++] = 0x00U; // advance 10 ms and turn
            expired[length++] = 9U;
            for (usize datagram = 0U; datagram < 6U; ++datagram)
            {
                expired[length++] = 0x01U; // deliver the first datagram of the wire
                expired[length++] = 0x00U;
            }
        }
    };
    const auto server_data = [&]
    {
        // From the server to A's socket 0: ChannelData on 0x4FFF, 44 bytes, long enough for the ingress to hand on.
        const u8 head[] = {0x04U, 0x04U, 0x00U, 48U, 0x4FU, 0xFFU, 0x00U, 44U};
        for (const u8 byte : head)
        {
            expired[length++] = byte;
        }
        for (u8 index = 0U; index < 44U; ++index)
        {
            expired[length++] = index;
        }
    };
    expired_turns(120U);
    for (usize jump = 0U; jump < 24U; ++jump)
    {
        expired[length++] = 0x8FU; // the clock jumps 25 s, the last time 22 s
        expired[length++] = static_cast<u8>((jump < 23U) ? 24U : 21U);
        if (jump >= 21U)
        {
            expired[length++] = 0x03U; // drop the first datagram of the wire: the Refresh just sent
            expired[length++] = 0x00U;
        }
        expired_turns(6U);
    }
    expired[length++] = 0x00U; // advance 250 ms and turn
    expired[length++] = 249U;
    server_data();
    server_data();
    expired[length++] = 0x00U; // advance 200 ms and turn
    expired[length++] = 199U;
    expired[length++] = 0x0EU; // restart session 0
    expired[length++] = 0x00U;
    expired[length++] = 0x00U;
    server_data();
    expired_turns(2U);
    sink.add("channel-data-past-expiry", expired, length);
    // With A's relay and the direct path blocked: A gains 10.0.0.3 (the free slot, 5002), which then leaves as 10.0.0.4
    // comes (the slot reclaimed for it), and then the other way round: 10.0.0.3:5002 is a base again. Without the
    // relay's remove_base the relay still knows that base and refuses it.
    u8 reopened[kMaxInput] = {0x80U, 0x67U};
    length = 2U;
    for (usize step = 0U; step < 300U; ++step)
    {
        const usize at_step[] = {3U, 100U, 200U};
        const u8 masks[] = {0x07U, 0x0BU, 0x07U};
        for (usize change = 0U; change < 3U; ++change)
        {
            if (step == at_step[change])
            {
                reopened[length++] = 0x17U;
                reopened[length++] = masks[change];
            }
        }
        reopened[length++] = 0x00U; // advance 10 ms and turn
        reopened[length++] = 9U;
        for (usize datagram = 0U; datagram < 4U; ++datagram)
        {
            reopened[length++] = 0x01U; // deliver the first datagram of the wire
            reopened[length++] = 0x00U;
        }
    }
    sink.add("reopened-base", reopened, length);
}
