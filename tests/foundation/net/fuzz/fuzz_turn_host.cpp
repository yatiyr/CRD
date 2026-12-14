// crd-fuzz-net-turn-host: S87's TurnServerHost (NET-REACH; docs/design/network-foundation.md#turn-host) on a scripted
// poller (datagram_poller_fixture.hpp, NET-SIM's stand-in) under the bounded fuzz harness (REPO.DEV.9;
// docs/design/test-instruments.md).
//
// Input: five configuration bytes (relays, the port range and its draws, batch and batches a turn, EVEN-PORT per
// client, whether sockets switch DF, whether the host asks to coalesce, whether the poller does and train slots), then
// a program: two TURN clients' Allocates, permissions, channels, Send indications with and without DF and releases;
// bursts of a peer's datagrams to any relayed slot, some longer than a slot, which a coalescing socket joins into
// trains the host splits; ICMP errors; forged datagrams on the listener; turns and time; and every refusal the host
// meets: opens refused (a port taken or kept, or for good), sends that meet Busy or are refused for good, failed
// receives and DF switches refused.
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
//   - a turn allocates nothing, and every socket is closed once the host ends.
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
constexpr TurnPorts kPorts[3] = {TurnPorts::Any, TurnPorts::Even, TurnPorts::EvenPair};

struct Reader
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool done() const { return at >= size; }
    u8 byte() { return (at < size) ? data[at++] : u8{0U}; }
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
           const bool* cut_)
        : poller(poller_), self(self_), ports(ports_), cut(cut_), client(allocator, config(ports_), *this)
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
    TurnClient client;
};

struct World
{
    explicit World(crd::fuzz::BudgetAllocator& allocator_) : allocator(allocator_) {}

    // Every oracle but the DF one, which reads each send as it is drained.
    void check() const
    {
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
            // A client that heard its allocation live for at least another second: the server ends it no sooner.
            if (client.state() == TurnClientState::Allocated && client.expiry_ns() > clock.now + 1'000'000'000U)
            {
                const Endpoint relayed = client.relayed(AddressFamily::V4);
                CRD_FUZZ_REQUIRE(scripted.holds(relayed));
                CRD_FUZZ_REQUIRE(end->ports == TurnPorts::Any || (relayed.port & 1U) == 0U);
            }
        }
    }

    // One turn: it allocates nothing; what the listener sent reaches the clients, and what a relay sent leaves with
    // the DF its Send asked for.
    void turn()
    {
        const usize allocations = allocator.allocations();
        static_cast<void>(host->poll());
        CRD_FUZZ_REQUIRE(allocator.allocations() == allocations);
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
        for (const std::unique_ptr<Client>& end : clients)
        {
            static_cast<void>(end->client.on_timers(clock.now));
        }
        check();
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
};

// A relayed slot the input names, or the listener's.
u32 any_slot(Reader& input, u32 relays)
{
    return input.byte() % (relays + 1U);
}

void run(World& world, Reader& input)
{
    ScriptedPoller& poller = *world.poller;
    const u32 relays = world.relays;
    while (!input.done())
    {
        const u8 op = input.byte();
        const u8 arg = input.byte();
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
                static_cast<void>(client.allocate(0U, world.clock.now));
                break;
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
                for (usize index = 0U; index < forged.size; ++index)
                {
                    forged.bytes[index] = input.byte();
                }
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
    world.relays = (config.relays != 0U) ? config.relays : 8U;
    world.last_port = config.last_port;
    world.poller = std::make_unique<ScriptedPoller>(1U);
    world.poller->switches = (shape & 0x10U) == 0U;
    world.poller->coalesces = (shape & 0x40U) != 0U;
    world.poller->datagram_bytes = kSlotBytes;
    world.host = std::make_unique<TurnServerHost>(allocator, world.clock, config, *world.poller);
    CRD_FUZZ_REQUIRE(world.host->ready());
    CRD_FUZZ_REQUIRE(world.host->switches_df() == world.poller->switches);
    CRD_FUZZ_REQUIRE(world.poller->open_count() == 1U); // the listener; the DF probe's socket closed
    world.opened_at_start = world.poller->relays_opened;
    for (usize index = 0U; index < kClients; ++index)
    {
        world.clients[index] = std::make_unique<Client>(allocator, *world.poller, kClientEnds[index],
                                                        kPorts[((shape >> (2U * index)) & 3U) % 3U], world.cut);
    }
    world.check();
    run(world, input);
    world.host.reset();
    CRD_FUZZ_REQUIRE(world.poller->open_count() == 0U);
    CRD_FUZZ_REQUIRE(world.poller->faults == 0U);
    CRD_FUZZ_REQUIRE(world.poller->relays_closed == world.poller->relays_opened);
    return 0;
}

namespace
{
// A seed's program, built op by op.
struct Program
{
    u8 bytes[128] = {};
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
    Seed seeds[10];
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
    for (usize index = 0U; index < count; ++index)
    {
        sink.add(seeds[index].name, seeds[index].program.bytes, seeds[index].program.size);
    }
}
