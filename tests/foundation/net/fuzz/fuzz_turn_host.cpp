// crd-fuzz-net-turn-host: S87's TurnServerHost (NET-REACH; docs/design/network-foundation.md#turn-host) on a scripted
// poller (datagram_poller_fixture.hpp, NET-SIM's stand-in) under the bounded fuzz harness (REPO.DEV.9;
// docs/design/test-instruments.md).
//
// Input: five configuration bytes (relays, the port range and its draws, batch and batches a turn, EVEN-PORT per
// client, whether sockets switch DF, whether the host asks to coalesce, whether the poller does and train slots; their
// high bits a TCP listener, its connections, their send buffer and longest message, their bounds, whether a source
// holds one connection not yet allocated, whether the second client comes over a connection and whether writes are
// freed before the host goes), then a program: two TURN clients'
// Allocates, permissions, channels, Send indications with and without DF and releases; bursts of a peer's datagrams to
// any relayed slot, some longer than a slot, which a coalescing socket joins into trains the host splits; ICMP errors;
// forged datagrams on the listener; turns and time; and every refusal the host meets: opens refused (a port taken or
// kept, or for good), sends that meet Busy or are refused for good, failed receives and DF switches refused. With a TCP
// listener (section 3.1) the program also connects the second client and strangers, writes bytes, message headers
// longer than a connection holds, padding and Binding requests on any connection, ends and resets them, cuts their
// reads, and gives their writes a little room, none, a write that takes nothing, or one refused for good; and refuses
// accepts.
//
// Oracles:
//   - the poller's contract: no slot opened twice or closed while free, no read or send on a closed socket;
//   - conservation: the host's sent is what the sockets took, send_dropped what they refused, left with Busy, and the
//     DF switches they refused; received, truncated, receive_errors and trains what they handed (each of a train's
//     datagrams), cut or held longer than a slot, failed and joined;
//     relays_opened and port_taken the relayed opens and their taken refusals;
//   - relays_open is the poller's open relayed sockets, at most `relays`, the listener open throughout, every relayed
//     socket on the relay address within the range, a client's live relayed address an open one, even under
//     EVEN-PORT;
//   - a datagram cut to its slot never reaches a client;
//   - a relayed datagram whose Send asked DF leaves with DF; one that did not leaves without, unless its socket's
//     last switch to allow fragmentation was refused;
//   - a turn allocates nothing, and every socket is closed once the host ends;
//   - streams: the poller's contract (no accept into a held slot, nothing on a free one or after a write refused for
//     good, which closes it with a reset; room asked for exactly while a write is blocked); accepted, source_refused,
//     stream_refused, accept_errors and stream_closed the connections the poller handed into free slots (those its
//     source refused each reset at once), those into the spare slot (each reset at once), the accepts it refused and
//     those closed, and connections_open the open ones; no source holding more than source_setups open connections
//     the server holds no allocation for (draining ones too); a connection refused as it came, or closed with no
//     allocation (source_closed), only while source_setups others of its address are open without an allocation;
//     every connection's bytes whole messages, ChannelData padded with zeros, a FIN only at a message's end, after
//     the client's end was read, as the host goes or as source_closed closes; the listener resting 100 ms after a
//     refused accept and listening again after; a connection the server never allocated for closed stream_setup_ns
//     after its accept; once writes are free again, no connection holding a message or asking for room; every
//     Binding request a stranger's connection sent whole answered (an answer's room) before its FIN, and once writes
//     are free; after the client's end, a connection of whole requests reset only stream_drain_ns from the end or at
//     its setup bound (a refused connection's reset in its slot apart), and none open stream_drain_ns past it;
//     a closed connection's allocation ended;
//   - no spin: a host asleep after two turns in a row holds no connection or listener that both turns' waits reported
//     unchanged and that is still unchanged (the peer's end stays readable after it is read, as a host's socket
//     reports it).
#include "datagram_poller_fixture.hpp"
#include "turn_users.hpp"

#include <crd/fuzz/harness.hpp>
#include <crd/net/turn.hpp>
#include <crd/net/turn_host.hpp>

#include <cstring>
#include <initializer_list>
#include <memory>

namespace
{
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using namespace crd::net;
using namespace crd::net::testing;

constexpr u64 kMs = 1'000'000U;
constexpr usize kClients = 2U;
constexpr u32 kSlotBytes = 1280U;
constexpr u16 kFirstPort = 50000U;
constexpr u8 kSendTag = 0xD0U; // a client's Send: its low bit DF, the next its client
constexpr u8 kPeerTag = 0xA0U; // a peer's datagram: its id in the next byte
constexpr usize kIds = 256U;

const Endpoint kListener{IpAddress::v4(192U, 0U, 2U, 1U), 3478U};
const IpAddress kRelay = IpAddress::v4(192U, 0U, 2U, 2U);
const IpPrefix kAllowed{IpAddress::v4(203U, 0U, 113U, 0U), 24U};
const Endpoint kPeers[2] = {{IpAddress::v4(203U, 0U, 113U, 9U), 5000U}, {IpAddress::v4(10U, 0U, 0U, 1U), 1U}};
const Endpoint kClientEnds[kClients] = {{IpAddress::v4(198U, 51U, 100U, 7U), 40000U},
                                        {IpAddress::v4(198U, 51U, 100U, 8U), 40000U}};
// Connections of no client's: their bytes are the program's.
const Endpoint kStrangers[4] = {{IpAddress::v4(198U, 51U, 100U, 20U), 1024U},
                                {IpAddress::v4(198U, 51U, 100U, 21U), 2048U},
                                {IpAddress::v4(198U, 51U, 100U, 22U), 4096U},
                                {IpAddress::v4(198U, 51U, 100U, 20U), 1025U}};
constexpr u64 kListenerRestNs = 100U * kMs; // a listener's rest after a refused accept (turn_host.cpp)
constexpr TurnPorts kPorts[3] = {TurnPorts::Any, TurnPorts::Even, TurnPorts::EvenPair};

struct Reader
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool done() const { return at >= size; }
    u8 byte() { return (at < size) ? data[at++] : u8{0U}; }
    // The next `count` bytes into `out`, which keeps what it held past the input's end (zeros, as byte() reads it).
    void take(u8* out, usize count)
    {
        const usize taken = (count < size - at) ? count : size - at;
        if (taken != 0U)
        {
            std::memcpy(out, data + at, taken);
            at += taken;
        }
    }
};

class Clock final : public TransportClock
{
public:
    [[nodiscard]] u64 monotonic_ns() const noexcept override { return now; }
    [[nodiscard]] u64 unix_seconds() const noexcept override { return 1'800'000'000U + now / 1'000'000'000U; }

    u64 now = 1'000'000'000U;
};

class Client final : public TurnClientOutput
{
public:
    Client(crd::memory::IAllocator& allocator, ScriptedPoller& poller_, const Endpoint& self_, TurnPorts ports_,
           const bool* cut_, bool stream_)
        : poller(poller_), self(self_), ports(ports_), cut(cut_), stream(stream_),
          client(allocator, config(ports_), *this)
    {
        CRD_FUZZ_REQUIRE(client.ready());
    }

    static TurnClientConfig config(TurnPorts ports)
    {
        TurnClientConfig out;
        out.server = kListener;
        out.families = TurnFamilies::Default;
        out.stun.mechanism = StunMechanism::LongTerm;
        out.stun.username = text(Users::kNames[0]);
        out.stun.password = text(Users::kPasswords[0]);
        out.dont_fragment = true;
        out.ports = ports;
        out.permissions = 2U;
        out.channels = 2U;
        return out;
    }

    void to_server(u32, const Endpoint&, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        CRD_FUZZ_REQUIRE(bytes.size() <= kScriptedBytes);
        if (stream)
        {
            // Over its connection, padded to four (section 12.5); lost while it has none, as a closed socket loses it.
            for (ScriptedStream& connection : poller.streams)
            {
                if (connection.open && connection.peer == self)
                {
                    u8 padded[kScriptedBytes + 3U] = {};
                    std::memcpy(padded, bytes.data(), bytes.size());
                    static_cast<void>(connection.deliver(ConstSpan<u8>(padded, turn_stream_bytes(bytes.size()))));
                }
            }
            return;
        }
        ScriptedDatagram datagram;
        datagram.peer = self;
        std::memcpy(datagram.bytes, bytes.data(), bytes.size());
        datagram.size = bytes.size();
        datagram.ecn = ecn;
        static_cast<void>(poller.sockets[0].deliver(datagram)); // a full queue loses it, as a full buffer does
    }

    void on_data(const Endpoint&, ConstSpan<u8> data, Ecn) noexcept override
    {
        // A datagram cut to its slot never reaches the server, so never a client.
        CRD_FUZZ_REQUIRE(data.size() < 2U || data[0] != kPeerTag || !cut[data[1]]);
    }

    ScriptedPoller& poller;
    Endpoint self;
    TurnPorts ports;
    const bool* cut;
    bool stream;       // over a TCP connection
    bool lost = false; // its connection closed or ended since its Allocate began: the server may hold nothing for it
    TurnClient client;
};

// What the program saw of a connection slot: its connection, when it came and whether the server allocated for it.
struct Tracked
{
    u64 generation = 0U;
    u64 accepted_ns = 0U;
    bool allocated = false;
    Endpoint peer;
    bool live = false; // its connection open when last seen
    // A stranger's connection carrying whole Binding requests alone (clean), each answered once: the answers its
    // socket took, and its FINs when it opened.
    bool clean = true;
    u32 requests = 0U;
    u32 answers = 0U;
    u64 fins = 0U;
    u64 resets = 0U;
    // The client's end read, and when; a reset, a write refused for good or an error made its socket's (faulted).
    bool ended = false;
    u64 ended_ns = 0U;
    bool faulted = false;
};

struct World final : ScriptedCloseWatch
{
    explicit World(crd::fuzz::BudgetAllocator& allocator_) : allocator(allocator_) {}

    // The resets of slot `slot`'s connections, but those of the ones refused as they came: one refused in the turn
    // the slot's last connection closed is no reset of that connection's.
    [[nodiscard]] u64 resets(u32 slot) const { return poller->resets[slot] - refused_resets[slot]; }

    // Whether the server holds an allocation for the connection in `slot` now.
    [[nodiscard]] bool holds(u32 slot) const
    {
        return host->server().allocated(static_cast<u16>(kTurnMaxListeners + slot), poller->streams[slot].peer);
    }

    // A close the host asks for, as it does: one for a source's cap (source_refused or source_closed counted first)
    // only while source_setups other connections of its address are open without an allocation; source_closed's
    // with the server holding none for it, and its FINs the only ones before the client's end.
    void closing(u32 slot, bool reset) noexcept override
    {
        if (poller->releasing)
        {
            return; // the host is going (host is null by then): it closes every connection
        }
        const TurnHostCounters& counters = host->counters();
        const bool refused = counters.source_refused != source_refused;
        const bool closed = counters.source_closed != source_closed;
        CRD_FUZZ_REQUIRE(counters.source_refused + counters.source_closed - source_refused - source_closed <= 1U);
        source_refused = counters.source_refused;
        source_closed = counters.source_closed;
        if (!refused && !closed)
        {
            return;
        }
        const ScriptedStream& stream = poller->streams[slot];
        u32 held = 0U;
        for (u32 other = 0U; other < connections; ++other)
        {
            const ScriptedStream& peer = poller->streams[other];
            held += (other != slot && peer.open && peer.peer.address == stream.peer.address && !holds(other)) ? 1U : 0U;
        }
        CRD_FUZZ_REQUIRE(held >= source_setups);
        CRD_FUZZ_REQUIRE(!refused || reset);
        refused_resets[slot] += refused ? 1U : 0U;
        CRD_FUZZ_REQUIRE(!closed || !holds(slot));
        source_fins += (closed && !reset && !stream.end_read) ? 1U : 0U;
    }

    // Every oracle but the DF one, which reads each send as it is drained, and the streams' bounds, which a turn
    // checks.
    void check()
    {
        if (tcp)
        {
            check_streams();
        }
        const ScriptedPoller& scripted = *poller;
        const TurnHostCounters& counters = host->counters();
        CRD_FUZZ_REQUIRE(scripted.faults == 0U);
        CRD_FUZZ_REQUIRE(counters.sent == scripted.taken);
        CRD_FUZZ_REQUIRE(counters.send_dropped == scripted.refused + scripted.busy_dropped + scripted.df_refused);
        CRD_FUZZ_REQUIRE(counters.received == scripted.read);
        CRD_FUZZ_REQUIRE(counters.truncated == scripted.read_truncated);
        CRD_FUZZ_REQUIRE(counters.receive_errors == scripted.failed_receives);
        CRD_FUZZ_REQUIRE(counters.trains == scripted.trains_read);
        CRD_FUZZ_REQUIRE(counters.relays_opened == scripted.relays_opened - opened_at_start);
        CRD_FUZZ_REQUIRE(counters.port_taken == scripted.relay_taken);
        CRD_FUZZ_REQUIRE(host->relays_open() == scripted.open_count(1U));
        CRD_FUZZ_REQUIRE(host->relays_open() <= relays);
        CRD_FUZZ_REQUIRE(scripted.sockets[0].open);
        for (u32 slot = 1U; slot < kScriptedSlots; ++slot)
        {
            const ScriptedSocket& socket = scripted.sockets[slot];
            CRD_FUZZ_REQUIRE(!socket.open || (socket.local.address == kRelay && socket.local.port >= kFirstPort &&
                                              socket.local.port <= last_port));
        }
        for (const std::unique_ptr<Client>& end : clients)
        {
            const TurnClient& client = end->client;
            // A client that heard its allocation live for at least another second: the server ends it no sooner, unless
            // the connection it came over closed or the server read its end.
            if (client.state() == TurnClientState::Allocated && client.expiry_ns() > clock.now + 1'000'000'000U &&
                !end->lost)
            {
                const Endpoint relayed = client.relayed(AddressFamily::V4);
                CRD_FUZZ_REQUIRE(scripted.holds(relayed));
                CRD_FUZZ_REQUIRE(end->ports == TurnPorts::Any || (relayed.port & 1U) == 0U);
            }
        }
    }

    void check_streams()
    {
        const ScriptedPoller& scripted = *poller;
        const TurnHostCounters& counters = host->counters();
        CRD_FUZZ_REQUIRE(scripted.misframed == 0U);
        CRD_FUZZ_REQUIRE(scripted.unprompted_fins == source_fins);
        CRD_FUZZ_REQUIRE(scripted.writes_unblocked == 0U);
        u64 accepted = 0U;
        u64 closed = 0U;
        u32 open = 0U;
        for (u32 slot = 0U; slot < connections; ++slot)
        {
            const ScriptedStream& stream = scripted.streams[slot];
            accepted += scripted.accepts[slot];
            closed += scripted.fins[slot] + scripted.resets[slot];
            open += stream.open ? 1U : 0U;
            CRD_FUZZ_REQUIRE(!stream.open || !stream.refused); // a write refused for good closes it with a reset
            // Room asked for exactly while a write is blocked: never for nothing, never forgotten.
            CRD_FUZZ_REQUIRE(!stream.open || stream.error != SocketError::None ||
                             ((stream.interests & kStreamWritable) != 0U) == stream.short_write);
            Tracked& seen = tracked[slot];
            if (seen.live && (!stream.open || seen.generation != stream.generation))
            {
                lose(seen.peer);
                // Its close ended its allocation, however it closed (a slot taken again by the same peer aside).
                const bool reused = stream.open && stream.peer == seen.peer;
                CRD_FUZZ_REQUIRE(reused ||
                                 !host->server().allocated(static_cast<u16>(kTurnMaxListeners + slot), seen.peer));
                // A FIN after the client's end: every request it sent whole was answered first.
                CRD_FUZZ_REQUIRE(scripted.fins[slot] == seen.fins || !answerable(seen) ||
                                 seen.answers == seen.requests);
                // After the client's end a connection of whole requests is reset only at a bound, stream_drain_ns
                // from the end or its setup bound: room may come until then (the end read in this turn counts).
                const bool same = seen.generation == stream.generation;
                const bool ended = seen.ended || (same && stream.end_read);
                const u64 ended_ns = seen.ended ? seen.ended_ns : clock.now;
                const bool faulted = seen.faulted || (same && (stream.refused || stream.error != SocketError::None));
                CRD_FUZZ_REQUIRE(resets(slot) == seen.resets || !ended || !requests_only(seen) || faulted ||
                                 clock.now >= ended_ns + drain_ns ||
                                 (!seen.allocated && clock.now >= seen.accepted_ns + setup_ns));
                seen.live = false;
            }
            if (stream.open && !seen.live)
            {
                seen = Tracked{};
                seen.generation = stream.generation;
                seen.accepted_ns = clock.now;
                seen.peer = stream.peer;
                seen.live = true;
                seen.fins = scripted.fins[slot];
                seen.resets = resets(slot);
            }
            if (stream.open)
            {
                seen.allocated =
                    seen.allocated || host->server().allocated(static_cast<u16>(kTurnMaxListeners + slot), stream.peer);
                seen.faulted =
                    seen.faulted || stream.error != SocketError::None || stream.refuse_write || stream.refused;
                if (stream.end_read && !seen.ended)
                {
                    seen.ended = true;
                    seen.ended_ns = clock.now;
                    lose(stream.peer); // once none of its whole messages waits, its allocation ends
                }
            }
        }
        // A connection its source refused is taken into a free slot and reset at once.
        CRD_FUZZ_REQUIRE(counters.accepted + counters.source_refused == accepted);
        CRD_FUZZ_REQUIRE(counters.stream_closed + counters.source_refused == closed);
        CRD_FUZZ_REQUIRE(host->connections_open() == open);
        // A source's connections not yet allocated, at most source_setups: those the server holds no allocation for
        // now (never or no longer), draining ones too, are among them.
        for (u32 slot = 0U; slot < connections; ++slot)
        {
            u32 held = 0U;
            for (u32 other = 0U; other < connections; ++other)
            {
                const Tracked& seen = tracked[other];
                held += (seen.live && !holds(other) && seen.peer.address == tracked[slot].peer.address) ? 1U : 0U;
            }
            CRD_FUZZ_REQUIRE(!tracked[slot].live || held <= source_setups);
        }
        // The spare slot: each connection taken into it is reset at once.
        CRD_FUZZ_REQUIRE(!scripted.streams[connections].open);
        CRD_FUZZ_REQUIRE(counters.stream_refused == scripted.accepts[connections]);
        CRD_FUZZ_REQUIRE(scripted.resets[connections] == scripted.accepts[connections]);
        // A refused accept rests the listener for kListenerRestNs; the first turn after listens again.
        CRD_FUZZ_REQUIRE(counters.accept_errors == scripted.accept_errors);
        if (scripted.accept_errors != rested)
        {
            rested = scripted.accept_errors;
            rest_ns = clock.now;
        }
        const bool resting = rested != 0U && clock.now < rest_ns + kListenerRestNs;
        CRD_FUZZ_REQUIRE(scripted.listeners[0].open);
        CRD_FUZZ_REQUIRE(scripted.listeners[0].interests == (resting ? 0U : kStreamReadable));
    }

    // The client over the connection from `peer`, if any: its allocation may end from now on.
    void lose(const Endpoint& peer)
    {
        for (const std::unique_ptr<Client>& end : clients)
        {
            end->lost = end->lost || (end->stream && end->self == peer);
        }
    }

    // Whether a connection carried whole Binding requests alone: a stranger's (the second client writes its own
    // messages on its connection, past deliver()).
    [[nodiscard]] static bool requests_only(const Tracked& seen)
    {
        return seen.clean && !(seen.peer == kClientEnds[1]);
    }

    // Whether a connection's answers are counted: one of requests alone, every answer seen.
    [[nodiscard]] bool answerable(const Tracked& seen) const
    {
        return requests_only(seen) && poller->messages_lost == 0U;
    }

    // Whether an open connection that is still answerable has requests unanswered.
    [[nodiscard]] bool unanswered() const
    {
        for (u32 slot = 0U; slot < connections; ++slot)
        {
            const ScriptedStream& stream = poller->streams[slot];
            const Tracked& seen = tracked[slot];
            if (stream.open && stream.error == SocketError::None && seen.live && answerable(seen) &&
                seen.answers != seen.requests)
            {
                return true;
            }
        }
        return false;
    }

    // Writes and reads free again, turns until every answerable request is answered (each turn hands one on at least):
    // then no connection holds part of a message, asks for room or has a request unanswered (an answer's room).
    void drain()
    {
        for (ScriptedStream& stream : poller->streams)
        {
            stream.room = kScriptedUnlimited;
            stream.takes_nothing = false;
            stream.refuse_write = false;
            stream.read_limit = 0U;
        }
        constexpr u32 most = 1U + static_cast<u32>(kScriptedStreamBytes / 20U); // a socket's Binding requests
        for (u32 turns = 0U; turns < 2U || (turns < most && unanswered()); ++turns)
        {
            turn();
        }
        CRD_FUZZ_REQUIRE(!unanswered());
        for (u32 slot = 0U; slot < connections; ++slot)
        {
            const ScriptedStream& stream = poller->streams[slot];
            CRD_FUZZ_REQUIRE(!stream.open || stream.frame_size == 0U);
            CRD_FUZZ_REQUIRE(!stream.open || (stream.interests & kStreamWritable) == 0U);
        }
    }

    // One turn: it allocates nothing; a host asleep after it and after the turn before holds no connection or
    // listener both turns' waits reported unchanged, and still unchanged (a spin; one asleep turn may leave a stream
    // its budget did not read, which the next turn's budget reads); what the listener and the connections sent reaches
    // the clients, and what a relay sent leaves with the DF its Send asked for; a connection the server never
    // allocated for lasts stream_setup_ns, and none stream_drain_ns past its client's end.
    void turn()
    {
        const usize allocations = allocator.allocations();
        const bool asleep = host->poll() > clock.now;
        CRD_FUZZ_REQUIRE(allocator.allocations() == allocations);
        CRD_FUZZ_REQUIRE(!(asleep && asleep_before) || poller->spinning() == 0U);
        asleep_before = asleep;
        for (const ScriptedSend& sent : poller->sent)
        {
            if (sent.slot != 0U)
            {
                if (sent.size != 0U && (sent.bytes[0] & 0xF0U) == kSendTag)
                {
                    const bool asked = (sent.bytes[0] & 1U) != 0U;
                    CRD_FUZZ_REQUIRE(!asked || sent.dont_fragment);
                    CRD_FUZZ_REQUIRE(asked || !sent.dont_fragment || sent.kept_dont_fragment);
                }
                continue;
            }
            for (const std::unique_ptr<Client>& end : clients)
            {
                if (sent.peer == end->self)
                {
                    end->client.on_datagram(0U, kListener, ConstSpan<u8>(sent.bytes, sent.size), sent.ecn, clock.now);
                }
            }
        }
        poller->sent.clear();
        for (const ScriptedMessage& message : poller->messages)
        {
            if (message.slot < connections && tracked[message.slot].live && message.peer == tracked[message.slot].peer)
            {
                ++tracked[message.slot].answers;
            }
            for (const std::unique_ptr<Client>& end : clients)
            {
                if (end->stream && message.peer == end->self)
                {
                    end->client.on_datagram(0U, kListener, ConstSpan<u8>(message.bytes, message.size), Ecn::NotEct,
                                            clock.now);
                }
            }
        }
        poller->messages.clear();
        for (const std::unique_ptr<Client>& end : clients)
        {
            static_cast<void>(end->client.on_timers(clock.now));
        }
        check();
        for (u32 slot = 0U; tcp && slot < connections; ++slot)
        {
            const Tracked& seen = tracked[slot];
            CRD_FUZZ_REQUIRE(!seen.live || seen.allocated || clock.now < seen.accepted_ns + setup_ns);
            CRD_FUZZ_REQUIRE(!seen.live || !seen.ended || clock.now < seen.ended_ns + drain_ns);
        }
    }

    crd::fuzz::BudgetAllocator& allocator;
    Clock clock;
    std::unique_ptr<ScriptedPoller> poller;
    std::unique_ptr<TurnServerHost> host;
    std::unique_ptr<Client> clients[kClients];
    u64 opened_at_start = 0U;
    u32 relays = 0U;
    u16 last_port = kFirstPort;
    bool cut[kIds] = {};
    u8 next_id = 0U;
    // The streams'.
    bool tcp = false;
    u32 connections = 0U; // the host's; the spare slot is this one
    u64 setup_ns = 0U;
    u64 drain_ns = 0U;
    u32 source_setups = 0U;
    u64 source_refused = 0U; // the host's counts at the last close
    u64 source_closed = 0U;
    u64 source_fins = 0U;                      // source_closed's FINs, before their client's end
    u64 refused_resets[kScriptedStreams] = {}; // per slot, the connections source_refused reset as they came
    Tracked tracked[kScriptedStreams];
    u64 rested = 0U;  // refused accepts seen
    u64 rest_ns = 0U; // when the last of them came
    bool asleep_before = false; // the last turn left the host asleep
};

// A relayed slot the input names, or the listener's.
u32 any_slot(Reader& input, u32 relays)
{
    return input.byte() % (relays + 1U);
}

// A connection's peer's bytes, as many as its socket holds (none for a closed one); its answers are counted only while
// they are whole Binding requests.
void deliver(World& world, ScriptedStream& stream, const u8* bytes, usize size, bool request = false)
{
    if (!stream.open)
    {
        return;
    }
    const usize taken = stream.deliver(ConstSpan<u8>(bytes, size));
    const auto slot = static_cast<u32>(&stream - world.poller->streams);
    if (slot < world.connections)
    {
        Tracked& seen = world.tracked[slot];
        seen.clean = seen.clean && request && taken == size;
        seen.requests += (request && taken == size) ? 1U : 0U;
    }
}

// A TCP operation (an op with bit 4 set, with a TCP listener): a connection's peer's doing, its socket's, or a turn.
void stream_op(World& world, Reader& input, u8 op, u8 arg)
{
    ScriptedPoller& poller = *world.poller;
    ScriptedStream& stream = poller.streams[arg % kScriptedStreams];
    switch (op % 16U)
    {
        case 0U: // a connection waits: the second client's, or a stranger's
        {
            ScriptedListener& listener = poller.listeners[0];
            const bool client = (arg & 2U) == 0U && world.clients[1]->stream;
            if (!listener.waiting.full())
            {
                listener.waiting.push_back(client ? world.clients[1]->self : kStrangers[(arg >> 2U) & 3U]);
            }
            break;
        }
        case 1U: // the program's bytes
        {
            u8 bytes[64] = {};
            const usize size = input.byte() % sizeof(bytes);
            input.take(bytes, size);
            deliver(world, stream, bytes, size);
            break;
        }
        case 2U: // a message's header, its length up to 6,120 bytes: past what a connection holds
        {
            const u32 length = u32{input.byte()} * 24U;
            u8 header[20] = {0x00U, 0x01U, static_cast<u8>(length >> 8U), static_cast<u8>(length), 0x21U, 0x12U,
                             0xA4U, 0x42U};
            usize size = sizeof(header);
            if ((arg & 4U) != 0U) // ChannelData
            {
                header[0] = static_cast<u8>(0x40U | (input.byte() & 0x0FU));
                header[1] = 0U;
                size = 4U;
            }
            deliver(world, stream, header, size);
            break;
        }
        case 3U: // zeros: a message's rest, or a long one's
        {
            const u8 zeros[256] = {};
            for (u32 left = u32{input.byte()} * 16U; left != 0U;)
            {
                const u32 part = (left < sizeof(zeros)) ? left : static_cast<u32>(sizeof(zeros));
                deliver(world, stream, zeros, part);
                left -= part;
            }
            break;
        }
        case 4U: // a Binding request, which the server answers without credentials
        {
            u8 request[20] = {0x00U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U};
            request[8] = input.byte();
            deliver(world, stream, request, sizeof(request), true);
            break;
        }
        case 5U: // the peer's end, alone or with its last bytes
            stream.ended = stream.open;
            stream.ends_with_bytes = (arg & 4U) != 0U;
            break;
        case 6U:
            stream.error = stream.open ? SocketError::Reset : SocketError::None;
            break;
        case 7U:
            stream.read_limit = input.byte() % 32U;
            break;
        case 8U: // writes take a few bytes more, or any
        {
            const u8 room = input.byte();
            stream.room = (room == 255U) ? kScriptedUnlimited : usize{room} * 4U;
            break;
        }
        case 9U:
            stream.takes_nothing = !stream.takes_nothing;
            break;
        case 10U:
            stream.refuse_write = stream.open;
            break;
        case 11U:
            if (!poller.listeners[0].errors.full())
            {
                poller.listeners[0].errors.push_back(((arg & 4U) != 0U) ? SocketError::Resources : SocketError::Failed);
            }
            break;
        default:
            world.turn();
            return;
    }
    world.check();
}

void run(World& world, Reader& input)
{
    ScriptedPoller& poller = *world.poller;
    const u32 relays = world.relays;
    while (!input.done())
    {
        const u8 op = input.byte();
        const u8 arg = input.byte();
        if (world.tcp && (op & 0x10U) != 0U)
        {
            stream_op(world, input, op, arg);
            continue;
        }
        Client& end = *world.clients[arg & 1U];
        TurnClient& client = end.client;
        const Endpoint& peer = kPeers[(arg >> 1U) & 1U];
        switch (op % 16U)
        {
            case 0U: // a turn
                break;
            case 1U: // time, then a turn: a few milliseconds to past a lifetime
                world.clock.now += ((arg & 0x80U) != 0U) ? u64{arg & 0x7FU} * 8U * 1'000'000'000U : u64{arg} * 8U * kMs;
                break;
            case 2U:
            {
                const bool began = client.allocate(0U, world.clock.now) == TurnStart::Started;
                end.lost = end.lost && !began;
                break;
            }
            case 3U:
                static_cast<void>(client.permit(peer.address, world.clock.now));
                break;
            case 4U:
            {
                u8 data[256] = {};
                const usize size = 2U + input.byte();
                const bool df = (arg & 4U) != 0U;
                data[0] = static_cast<u8>(kSendTag | (df ? 1U : 0U) | ((arg & 1U) << 1U));
                data[1] = input.byte();
                static_cast<void>(client.send(peer, ConstSpan<u8>(data, (size < sizeof(data)) ? size : sizeof(data)),
                                              Ecn::NotEct, df, world.clock.now));
                break;
            }
            case 5U:
                client.release(world.clock.now);
                break;
            case 6U: // a burst of a peer's datagrams of one size to a relayed slot, longer than a slot when asked
            {
                const u32 slot = 1U + (input.byte() % relays);
                if (slot >= kScriptedSlots || !poller.sockets[slot].open)
                {
                    break;
                }
                ScriptedDatagram datagram;
                datagram.peer = peer;
                datagram.size = ((arg & 4U) != 0U) ? kSlotBytes + 1U + input.byte() : 2U + input.byte();
                datagram.bytes[0] = kPeerTag;
                for (u32 burst = 0U; burst <= ((arg >> 3U) & 7U); ++burst)
                {
                    datagram.bytes[1] = world.next_id;
                    if (poller.sockets[slot].deliver(datagram) && datagram.size > kSlotBytes)
                    {
                        world.cut[world.next_id] = true;
                    }
                    ++world.next_id;
                }
                break;
            }
            case 7U: // an ICMP error a relayed datagram met
            {
                const u32 slot = 1U + (input.byte() % relays);
                if (slot >= kScriptedSlots || !poller.sockets[slot].open)
                {
                    break;
                }
                ScriptedDatagram report;
                report.peer = peer;
                report.icmp_type = static_cast<u8>(1U + input.byte() % 12U);
                report.icmp_code = static_cast<u8>(input.byte() % 5U);
                report.too_big = (report.icmp_type == 3U && report.icmp_code == 4U) ? 1252U : 0U;
                report.size = 8U;
                static_cast<void>(poller.sockets[slot].deliver(report));
                break;
            }
            case 8U: // a forged datagram on the listener from a client's address or a stranger's
            {
                ScriptedDatagram forged;
                forged.peer = ((arg & 2U) != 0U) ? end.self : kPeers[0];
                forged.size = input.byte() % 64U;
                input.take(forged.bytes, forged.size);
                static_cast<void>(poller.sockets[0].deliver(forged));
                break;
            }
            case 9U:
                if (!poller.refusals.full())
                {
                    constexpr SocketError outcomes[5] = {SocketError::None, SocketError::AddressInUse,
                                                         SocketError::Permission, SocketError::Resources,
                                                         SocketError::AddressUnavailable};
                    poller.refusals.push_back(outcomes[arg % 5U]);
                }
                break;
            case 10U:
                poller.sockets[any_slot(input, relays)].busy_after = arg % 4U;
                break;
            case 11U:
                poller.sockets[any_slot(input, relays)].refuse = arg % 3U;
                break;
            case 12U:
                poller.sockets[any_slot(input, relays)].fail_receive = true;
                break;
            case 13U:
            {
                ScriptedSocket& socket = poller.sockets[1U + (input.byte() % relays)];
                socket.switches = !socket.switches;
                break;
            }
            case 14U:
                poller.switches = !poller.switches;
                break;
            default:
                static_cast<void>(client.bind(peer, world.clock.now));
                break;
        }
        // The host turns on 0 and on time alone, so a turn may find several datagrams staged for one socket.
        if (op % 16U <= 1U)
        {
            world.turn();
        }
        else
        {
            world.check();
        }
    }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 5U || size > crd::fuzz::kMaxInputBytes)
    {
        return 0;
    }
    crd::fuzz::BudgetAllocator allocator;
    Reader input{data, size};
    World world(allocator);
    const u8 relays = input.byte();
    const u8 range = input.byte();
    const u8 draws = input.byte();
    const u8 batch = input.byte();
    const u8 shape = input.byte();
    TurnHostConfig config;
    config.server.auth = auth_config();
    config.server.peers.allow = ConstSpan<IpPrefix>(&kAllowed, 1U);
    config.server.allocations = 3U;
    config.server.user_allocations = 2U;
    config.server.reservations = 2U;
    config.server.permissions = 2U;
    config.server.channels = 2U;
    config.listeners = ConstSpan<Endpoint>(&kListener, 1U);
    config.relay_v4 = kRelay;
    config.relays = relays % 7U; // 0: every allocation's and reservation's, 2 * 3 + 2
    config.first_port = kFirstPort;
    config.last_port = static_cast<u16>(kFirstPort + range % 16U);
    config.port_draws = 1U + draws % 8U;
    config.batch = 1U + batch % 4U;
    config.batches_per_poll = 1U + (batch >> 2U) % 2U;
    config.slot_bytes = kSlotBytes;
    config.coalesce_receive = (shape & 0x20U) != 0U;
    config.train_slots = 1U + ((shape >> 7U) & 1U);
    // The high bits: a TCP listener, its connections and their buffers and bounds, the second client over one.
    world.tcp = (range & 0x10U) != 0U;
    if (world.tcp)
    {
        config.tcp_listeners = ConstSpan<Endpoint>(&kListener, 1U);
        config.connections = 1U + ((range >> 5U) & 3U) % 3U;
        config.stream_send_bytes = (((range & 0x80U) != 0U) ? 2U : 4U) * kTurnStreamAnswerBytes;
        config.stream_message_bytes = ((draws & 0x10U) != 0U) ? 1280U : 2048U;
        config.stream_setup_ns = (1U + ((batch >> 3U) & 3U)) * 1'000'000'000U;
        config.stream_frame_ns = (1U + ((batch >> 5U) & 3U)) * 500U * kMs;
        config.stream_drain_ns = (1U + ((draws >> 5U) & 3U)) * 500U * kMs;
        if ((draws & 0x80U) != 0U)
        {
            config.source_setups = 1U;
        }
        world.connections = config.connections;
        world.source_setups = config.source_setups;
        world.setup_ns = config.stream_setup_ns;
        world.drain_ns = config.stream_drain_ns;
    }
    world.relays = (config.relays != 0U) ? config.relays : 8U;
    world.last_port = config.last_port;
    world.poller = std::make_unique<ScriptedPoller>(1U);
    world.poller->switches = (shape & 0x10U) == 0U;
    world.poller->coalesces = (shape & 0x40U) != 0U;
    world.poller->datagram_bytes = kSlotBytes;
    world.poller->close_watch = &world;
    // A UDP host on the datagram seam alone, as a caller with no streams injects one.
    world.host = world.tcp ? std::make_unique<TurnServerHost>(allocator, world.clock, config,
                                                              static_cast<SocketPoller&>(*world.poller))
                           : std::make_unique<TurnServerHost>(allocator, world.clock, config,
                                                              static_cast<DatagramPoller&>(*world.poller));
    CRD_FUZZ_REQUIRE(world.host->ready());
    CRD_FUZZ_REQUIRE(world.host->switches_df() == world.poller->switches);
    CRD_FUZZ_REQUIRE(world.poller->open_count() == 1U); // the listener; the DF probe's socket closed
    world.opened_at_start = world.poller->relays_opened;
    for (usize index = 0U; index < kClients; ++index)
    {
        world.clients[index] = std::make_unique<Client>(allocator, *world.poller, kClientEnds[index],
                                                        kPorts[((shape >> (2U * index)) & 3U) % 3U], world.cut,
                                                        index == 1U && world.tcp && (draws & 0x08U) != 0U);
    }
    world.check();
    run(world, input);
    if (world.tcp && (batch & 0x80U) == 0U)
    {
        world.drain();
    }
    world.poller->releasing = true;
    world.host.reset();
    const ScriptedPoller& poller = *world.poller;
    CRD_FUZZ_REQUIRE(poller.open_count() == 0U);
    CRD_FUZZ_REQUIRE(poller.faults == 0U);
    CRD_FUZZ_REQUIRE(poller.relays_closed == poller.relays_opened);
    // Every connection and listener closed, each connection's stream ending where a message does.
    CRD_FUZZ_REQUIRE(poller.misframed == 0U);
    for (const ScriptedStream& stream : poller.streams)
    {
        CRD_FUZZ_REQUIRE(!stream.open);
    }
    for (const ScriptedListener& listener : poller.listeners)
    {
        CRD_FUZZ_REQUIRE(!listener.open);
    }
    return 0;
}

namespace
{
// A seed's program, built op by op.
struct Program
{
    u8 bytes[640] = {};
    usize size = 0U;

    Program& add(std::initializer_list<u8> values)
    {
        for (const u8 value : values)
        {
            bytes[size++] = value;
        }
        return *this;
    }
    // Allocate for client `c`, then turns enough for the challenge and the answer.
    Program& allocate(u8 c) { return add({2U, c, 0U, 0U, 0U, 0U, 0U, 0U}); }
    // Permit peer 0 for client `c`, then turns.
    Program& permit(u8 c) { return add({3U, c, 0U, 0U, 0U, 0U}); }
    // Client 0's Send of four bytes with id `id`, DF when asked.
    Program& send(bool df, u8 id) { return add({4U, static_cast<u8>(df ? 4U : 0U), 2U, id}); }
    // TCP: the second client's connection (or a stranger's, `stranger` 1 to 4) waits, then a turn.
    Program& connect(u8 stranger = 0U)
    {
        return add({0x10U, static_cast<u8>((stranger != 0U) ? 2U | ((stranger - 1U) << 2U) : 0U), 0x1CU, 0U});
    }
    // TCP: a Binding request on connection `slot`.
    Program& binding(u8 slot, u8 id) { return add({0x14U, slot, id}); }
    // TCP: a turn.
    Program& turn() { return add({0x1CU, 0U}); }
};
} // namespace

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    struct Seed
    {
        const char* name;
        Program program;
    };
    // Configuration bytes: relays, port range, draws, batch, shape (EVEN-PORT per client; 0x10 sockets keep DF; 0x20
    // the host asks to coalesce, 0x40 sockets do; 0x80 two train slots).
    Seed seeds[26];
    usize count = 0U;
    // Allocate, permit, Send; the peer's datagram back, then one longer than its slot.
    seeds[count].name = "relay-both-ways-and-cut";
    seeds[count++].program.add({4U, 15U, 3U, 0U, 0U}).allocate(0U).permit(0U).send(false, 1U).add({0U, 0U, 6U, 0U, 0U,
                                                                                                   9U, 0U, 0U, 6U, 4U,
                                                                                                   0U, 9U, 6U, 0U, 0U,
                                                                                                   9U, 0U, 0U, 0U, 0U});
    // Busy after one datagram on the relay, three Sends staged for one turn; then the first of three refused for good.
    seeds[count].name = "busy-and-refused-sends";
    seeds[count++]
        .program.add({4U, 15U, 3U, 0U, 0U})
        .allocate(0U)
        .permit(0U)
        .add({10U, 1U, 1U})
        .send(false, 1U)
        .send(false, 2U)
        .send(false, 3U)
        .add({0U, 0U, 10U, 3U, 1U, 11U, 1U, 1U})
        .send(false, 4U)
        .send(false, 5U)
        .send(false, 6U)
        .add({0U, 0U});
    // A failed receive on the relay, the peer's datagram waiting behind it; a failed receive on the listener.
    seeds[count].name = "failed-receives";
    seeds[count++]
        .program.add({4U, 15U, 3U, 0U, 0U})
        .allocate(0U)
        .permit(0U)
        .add({12U, 0U, 1U, 6U, 0U, 0U, 7U, 0U, 0U, 0U, 0U, 12U, 0U, 0U, 0U, 0U, 0U, 0U});
    // One relayed slot: the second client's Allocate meets 508 without a draw.
    seeds[count].name = "no-free-slot";
    seeds[count++].program.add({1U, 15U, 3U, 0U, 0U}).allocate(0U).allocate(1U);
    // Two ports taken or kept, then a refusal for good, then draws exhausted.
    seeds[count].name = "refused-port-redraw";
    seeds[count++]
        .program.add({4U, 15U, 2U, 0U, 0U})
        .add({9U, 1U, 9U, 2U})
        .allocate(0U)
        .add({9U, 3U})
        .allocate(1U)
        .add({9U, 1U, 9U, 1U, 9U, 1U})
        .allocate(1U);
    // EVEN-PORT's R bit for client 0: N + 1 refused, then taken and drawn again.
    seeds[count].name = "even-pair-both-or-neither";
    seeds[count++]
        .program.add({4U, 15U, 3U, 0U, 2U})
        .add({9U, 0U, 9U, 3U})
        .allocate(0U)
        .add({9U, 0U, 9U, 1U})
        .allocate(0U);
    // DF asked, then the relay refuses to switch: an allow keeps DF, a DF Send after it needs no switch; a new relay
    // opened while sockets keep DF.
    seeds[count].name = "df-switches-refused";
    seeds[count++]
        .program.add({4U, 15U, 3U, 0U, 0U})
        .allocate(0U)
        .permit(0U)
        .send(true, 1U)
        .add({0U, 0U, 13U, 0U, 0U})
        .send(false, 2U)
        .send(true, 3U)
        .add({0U, 0U, 13U, 0U, 0U})
        .send(false, 4U)
        .add({0U, 0U, 14U, 0U})
        .allocate(1U)
        .permit(1U)
        .add({4U, 5U, 2U, 5U, 4U, 1U, 2U, 6U, 0U, 0U});
    // Sockets that keep DF from the start: the DF probe refused, DONT-FRAGMENT answered 420 and retried without.
    seeds[count].name = "df-probe-refused";
    seeds[count++].program.add({4U, 15U, 3U, 0U, 0x10U}).allocate(0U).permit(0U).send(false, 1U).add({0U, 0U});
    // A coalescing host: four of the peer's datagrams and a shorter fifth ending their train; one longer than a slot
    // leading a train; then a burst and a report. A batch of one, so a turn's bound falls inside a train.
    seeds[count].name = "trains-split";
    seeds[count++]
        .program.add({4U, 15U, 3U, 0U, 0xE0U})
        .allocate(0U)
        .permit(0U)
        .add({6U, 0x18U, 0U, 40U, 6U, 0U, 0U, 20U, 0U, 0U, 6U, 4U, 0U, 9U, 6U, 0U, 0U, 3U, 0U, 0U, 6U, 0x30U, 0U, 7U})
        .add({7U, 0U, 0U, 2U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U});
    // The host asks to coalesce and the poller refuses: every datagram is read into the batch, none as a train.
    seeds[count].name = "coalescing-refused";
    seeds[count++]
        .program.add({4U, 15U, 3U, 0U, 0x20U})
        .allocate(0U)
        .permit(0U)
        .add({6U, 0x18U, 0U, 40U, 6U, 4U, 0U, 9U, 0U, 0U, 0U, 0U, 0U, 0U});
    // TCP configuration: range 0x1F a listener, one connection and a send buffer of four answers (0x3F two, 0x5F
    // three; 0x80 a buffer of two answers); draws 0x08 the second client over a connection, 0x10 messages of 1,280
    // bytes, 0x20 to 0x60 the drain bound 1 to 2 s, 0x80 one connection not yet allocated a source; batch 0x08 to 0x18
    // the setup bound 2 to 4 s, 0x20 to 0x60 the frame bound 1 to 2 s, 0x80 no turns with writes free before the host
    // goes.
    // The second client allocates over its connection, relays both ways and releases.
    seeds[count].name = "tcp-client-relays";
    seeds[count++].program.add({4U, 0x1FU, 0x0BU, 0U, 0U}).connect().allocate(1U).add({3U, 1U,    0U, 0U, 0U, 0U,
                                                                                       4U, 1U,    4U, 7U, 0U, 0U,
                                                                                       6U, 0x08U, 0U, 9U, 0U, 0U,
                                                                                       5U, 1U,    0U, 0U, 0U, 0U});
    // Three Binding requests in one read, a batch of one a turn: two wait in the connection for the next turns.
    seeds[count].name = "tcp-budget-carry";
    seeds[count++]
        .program.add({4U, 0x1FU, 3U, 0U, 0U})
        .connect(1U)
        .binding(0U, 1U)
        .binding(0U, 2U)
        .binding(0U, 3U)
        .turn()
        .turn()
        .turn()
        .turn();
    // A refused accept rests the listener 100 ms: 40 ms on it still rests, 64 ms more it takes the connection.
    seeds[count].name = "tcp-accept-rest";
    seeds[count++]
        .program.add({4U, 0x1FU, 3U, 0U, 0U})
        .add({0x1BU, 4U})
        .connect(1U)
        .add({1U, 5U, 1U, 8U})
        .turn()
        .binding(0U, 1U)
        .turn();
    // A write refused for good resets the connection; a write that takes nothing and one that takes part.
    seeds[count].name = "tcp-writes-refused-and-cut";
    seeds[count++]
        .program.add({4U, 0x3FU, 3U, 0U, 0U})
        .connect(1U)
        .connect(2U)
        .add({0x1AU, 0U})
        .binding(0U, 1U)
        .add({0x19U, 1U, 0x18U, 1U, 0U})
        .binding(1U, 2U)
        .turn()
        .add({0x18U, 1U, 3U})
        .turn()
        .add({0x18U, 1U, 255U})
        .turn();
    // The client's end after part of an answer: it waits for room, reset as the host goes; after all of it: a FIN;
    // the host going with part written: a reset, with all of it: a FIN (batch 0x80: no turns with writes free before
    // it goes).
    seeds[count].name = "tcp-fin-only-after-all";
    seeds[count++]
        .program.add({4U, 0x5FU, 3U, 0x80U, 0U})
        .connect(1U)
        .connect(2U)
        .connect(3U)
        .add({0x18U, 0U, 3U, 0x18U, 2U, 3U})
        .binding(0U, 1U)
        .binding(1U, 2U)
        .binding(2U, 3U)
        .turn()
        .add({0x15U, 0U, 0x15U, 1U})
        .turn();
    // Two clients end with their answers unwritten: room comes for one, its answer and a FIN; the other is reset at
    // the drain bound, 1 s after its end (setup bound 4 s).
    seeds[count].name = "tcp-drain-fin-or-reset";
    seeds[count++]
        .program.add({4U, 0x3FU, 0x23U, 0x18U, 0U})
        .connect(1U)
        .connect(2U)
        .add({0x18U, 0U, 0U, 0x18U, 1U, 0U})
        .binding(0U, 1U)
        .binding(1U, 2U)
        .turn()
        .add({0x15U, 0U, 0x15U, 1U})
        .turn()
        .add({0x18U, 0U, 255U})
        .turn()
        .add({1U, 124U, 1U, 1U});
    // A header longer than the connection holds, read past through its zeros; then bytes no message starts with.
    seeds[count].name = "tcp-oversize-then-invalid";
    seeds[count++]
        .program.add({4U, 0x1FU, 0x13U, 0U, 0U})
        .connect(1U)
        .add({0x12U, 0U, 100U, 0x13U, 0U, 100U})
        .turn()
        .add({0x13U, 0U, 50U, 0x12U, 4U, 0U, 2U})
        .turn()
        .binding(0U, 1U)
        .add({0x11U, 0U, 4U, 0xFFU, 0xFFU, 0xFFU, 0xFFU})
        .turn();
    // One connection: a second is reset as it comes; the first, never allocated for, closes at its setup bound; one
    // inside a message closes at its frame bound.
    seeds[count].name = "tcp-spare-and-bounds";
    seeds[count++]
        .program.add({4U, 0x1FU, 3U, 0x08U, 0U})
        .connect(1U)
        .connect(2U)
        .add({1U, 0x81U})
        .connect(3U)
        .add({0x12U, 0U, 1U})
        .turn()
        .add({1U, 0x40U});
    // The client's end with its last bytes, behind three requests, one handed on a turn: each answered before the FIN.
    seeds[count].name = "tcp-fin-after-requests";
    seeds[count++]
        .program.add({4U, 0x1FU, 3U, 0U, 0U})
        .connect(1U)
        .binding(0U, 1U)
        .binding(0U, 2U)
        .binding(0U, 3U)
        .add({0x15U, 4U})
        .turn()
        .turn()
        .turn()
        .turn();
    // A client that reads nothing behind 140 requests, eight read a turn: their answers (32 bytes each) fill its
    // connection's 8 KiB until reading stops with room still kept for one, and none is dropped (batch 4, two a turn).
    seeds[count].name = "tcp-answers-keep-room";
    seeds[count].program.add({4U, 0x9FU, 3U, 0x07U, 0U}).connect(1U).add({0x18U, 0U, 0U});
    for (u8 id = 0U; id < 140U; ++id)
    {
        seeds[count].program.binding(0U, id);
    }
    for (u8 turn = 0U; turn < 20U; ++turn)
    {
        seeds[count].program.turn();
    }
    ++count;
    // Reads cut to a byte, and a reset with a message under way.
    seeds[count].name = "tcp-cut-reads-and-reset";
    seeds[count++]
        .program.add({4U, 0x1FU, 3U, 0U, 0U})
        .connect(1U)
        .add({0x17U, 0U, 7U})
        .binding(0U, 1U)
        .turn()
        .turn()
        .add({0x12U, 0U, 1U, 0x16U, 0U})
        .turn();
    // A source holds one connection not yet allocated: the second client allocates over a connection, a second
    // connection of its address takes the source's place, and its release closes the first (its answer, then a FIN)
    // while the second, which meets the delete with no allocation, stays.
    seeds[count].name = "tcp-source-release";
    seeds[count++].program.add({4U, 0x3FU, 0x88U, 0U, 0U}).connect().allocate(1U).connect().add({5U, 1U}).turn().turn();
    // As above, but the first connection ends with a Binding request while its socket takes 12 bytes of the answer:
    // its drain ends its allocation, finds the source at its cap and resets it.
    seeds[count].name = "tcp-source-drain";
    seeds[count++]
        .program.add({4U, 0x3FU, 0x88U, 0U, 0U})
        .connect()
        .allocate(1U)
        .connect()
        .add({0x18U, 0U, 3U})
        .binding(0U, 1U)
        .add({0x15U, 4U})
        .turn()
        .turn();
    // A stranger's request and end, its socket taking nothing: it drains, still open 320 ms into its 500 ms bound.
    seeds[count].name = "tcp-drain-bound";
    seeds[count++]
        .program.add({4U, 0x1FU, 3U, 0U, 0U})
        .connect(1U)
        .add({0x18U, 0U, 0U})
        .binding(0U, 1U)
        .add({0x15U, 4U})
        .turn()
        .add({1U, 40U})
        .turn();
    // A source holds one connection not yet allocated: the first stranger's second (stranger 4, its address on another
    // port) is reset as it comes and another stranger's taken; the first's end frees its place for the next.
    seeds[count].name = "tcp-source-setups";
    seeds[count++]
        .program.add({4U, 0x5FU, 0x83U, 0U, 0U})
        .connect(1U)
        .connect(4U)
        .connect(2U)
        .binding(0U, 1U)
        .add({0x15U, 0U})
        .turn()
        .connect(4U)
        .binding(0U, 2U)
        .turn();
    for (usize index = 0U; index < count; ++index)
    {
        sink.add(seeds[index].name, seeds[index].program.bytes, seeds[index].program.size);
    }
}
