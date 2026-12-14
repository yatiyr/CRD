// crd-fuzz-net-ice-relay: ICE's relayed candidates in crd-net (NET-REACH; docs/design/network-foundation.md#ice-relay)
// under the bounded fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one control byte (FINGERPRINT, a second TURN server, the server's one allocation per user), then a program of
// operations: host bases added, lost and closed (their entries freed for bases added after, so a base is refused only
// when known), time, a wire between the relay and an honest TurnServer that the input delivers, drops and duplicates,
// peers' datagrams at the relays, two sessions sharing the relay (user 0 joined at the start; each joins, leaves and
// completes), their agents' calls (permissions asked, checks and answers sent from relayed bases, completion,
// release), and hostile datagrams of the input's bytes from a server's address or another source.
//
// Oracles:
//   - every datagram leaves a base the relay was given and has not lost, toward a configured server of its family, as
//     a TURN request, a Send or Binding indication, or ChannelData;
//   - a relayed candidate is reported to a user once while it lives, never at a host candidate's address, and lost at
//     most once, only after it was reported to that user; nothing is relayed through it once lost;
//   - a peer's datagram comes out only on a reported relayed base, from a peer a permission was asked for, its bytes
//     inside the datagram handed in;
//   - a permission is Granted only to a peer asked for; a send is Sent only with it Granted or Asked (the held answer);
//   - a relayed socket's channel to a peer is a route only while a joined user's completion selected that relayed
//     address and peer (a leaver's channel, bound at the server until it expires, is none);
//   - each new transaction (a request whose ID never went before) a host floor after the one before, and each Allocate
//     (a first one or a challenge's retry) in a Ta a pacer claimed at that instant, a user's or (its user gone) the
//     relay's own (RFC 8445 sections 5.1.1.2 and 14.2), none unpaid by a claim of a pacer (permissions are asked as
//     IceAgent asks them, in a Ta slot it claimed);
//   - two polls at one time leave no deadline at that time (no busy loop); the server's relays all close.
#include <crd/fuzz/harness.hpp>
#include <crd/net/ice_relay.hpp>
#include <crd/net/turn.hpp>

#include <cstring>

namespace
{
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::net;
using namespace crd::net::iana;

constexpr u64 kMs = 1'000'000U;
constexpr usize kBases = 2U;
constexpr usize kPeers = 3U;
constexpr usize kQueue = 16U;
constexpr usize kKnown = 32U; // Relays::kMax: every relayed address a run can be told of
constexpr crd::u32 kSessions = 2U;
constexpr const char* kRealm = "relay.example";
constexpr u64 kTaNs = 50U * kMs;   // IceRelayConfig::ta_ns's default
constexpr u64 kFloorNs = 5U * kMs; // the host's floor

ConstSpan<u8> text(const char* value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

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
// Two configured addresses of the one honest server (it listens on both), and a third no relay knows.
const Endpoint kServers[3] = {{IpAddress::v4(192U, 0U, 2U, 100U), 3478U},
                              {IpAddress::v4(192U, 0U, 2U, 101U), 3478U},
                              {IpAddress::v4(192U, 0U, 2U, 102U), 3478U}};
const Endpoint kBase[kBases] = {{IpAddress::v4(198U, 51U, 100U, 7U), 41000U},
                                {IpAddress::v4(198U, 51U, 100U, 8U), 41001U}};
const Endpoint kPeer[kPeers] = {{IpAddress::v4(203U, 0U, 113U, 10U), 5000U},
                                {IpAddress::v4(203U, 0U, 113U, 20U), 6000U},
                                {IpAddress::v4(198U, 51U, 100U, 7U), 41000U}}; // a host base's own address

struct Input
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool more() const { return at < size; }
    u8 byte() { return (at < size) ? data[at++] : u8{0U}; }
    ConstSpan<u8> bytes(usize count)
    {
        const usize taken = (count < size - at) ? count : size - at;
        const ConstSpan<u8> out(data + at, taken);
        at += taken;
        return out;
    }
};

class Relays final : public TurnRelays
{
public:
    bool open(AddressFamily family, TurnPorts, TurnRelay& out, TurnRelay&) noexcept override
    {
        if (family != AddressFamily::V4 || count >= kMax)
        {
            return false;
        }
        out.id = static_cast<u32>(count + 1U);
        out.endpoint = Endpoint{IpAddress::v4(192U, 0U, 2U, 1U), static_cast<u16>(49152U + count)};
        open_now[count++] = true;
        return true;
    }

    void close(u32 relay) noexcept override
    {
        CRD_FUZZ_REQUIRE(relay >= 1U && relay <= count && open_now[relay - 1U]);
        open_now[relay - 1U] = false;
        ++closed;
    }

    static constexpr usize kMax = 32U;
    bool open_now[kMax] = {};
    usize count = 0U;
    usize closed = 0U;
};

struct Datagram
{
    u8 bytes[600] = {};
    usize size = 0U;
    Endpoint base;
    u16 server = 0U; // index into kServers
    bool live = false;
};

// The wire, the agent above the relay, and what the oracles hold against them.
class Run final : public IceRelayOutput, public TurnServerOutput
{
public:
    void to_server(const Endpoint& base, const Endpoint& server, ConstSpan<u8> bytes, Ecn) noexcept override
    {
        CRD_FUZZ_REQUIRE(!bytes.empty() && bytes.size() <= sizeof(up[0].bytes));
        CRD_FUZZ_REQUIRE(holds(base) && !lost(base));
        u16 index = 0U;
        CRD_FUZZ_REQUIRE(configured(server, index));
        if ((bytes[0] & 0xF0U) == 0x40U)
        {
            TurnChannelData data;
            CRD_FUZZ_REQUIRE(turn_read_channel_data(bytes, data));
        }
        else
        {
            StunMessage message;
            CRD_FUZZ_REQUIRE(message.parse(bytes) == StunRefusal::None);
            const u16 method = message.method();
            const bool indication =
                message.klass() == StunClass::Indication && (method == kStunMethodSend || method == kStunMethodBinding);
            const bool request = message.klass() == StunClass::Request &&
                                 (method == kStunMethodAllocate || method == kStunMethodRefresh ||
                                  method == kStunMethodCreatepermission || method == kStunMethodChannelbind);
            CRD_FUZZ_REQUIRE(indication || request);
            if (request && fresh(message.id()))
            {
                CRD_FUZZ_REQUIRE(last_new == kNeverNs || now >= last_new + kFloorNs);
                last_new = now;
                if (method == kStunMethodAllocate)
                {
                    bool paid = relay != nullptr && relay->pacer().next_ns == now + kTaNs;
                    for (const IcePacer& pacer : pacers)
                    {
                        paid = paid || pacer.next_ns == now + kTaNs;
                    }
                    CRD_FUZZ_REQUIRE(paid);
                }
                ++transactions;
            }
        }
        queue(up, base, index, bytes);
    }

    void to_client(u16 listener, const Endpoint& to, ConstSpan<u8> bytes, Ecn) noexcept override
    {
        queue(down, to, listener, bytes);
    }

    void to_peer(u32, const Endpoint&, ConstSpan<u8>, Ecn, bool) noexcept override {}

    // Whether a request's ID never went before (a retransmission's did); false once kIds are held.
    bool fresh(const StunId& id)
    {
        for (usize index = 0U; index < id_count; ++index)
        {
            if (ids[index] == id)
            {
                return false;
            }
        }
        if (id_count == kIds)
        {
            return false;
        }
        ids[id_count++] = id;
        return true;
    }

    static bool configured(const Endpoint& server, u16& index)
    {
        for (u16 at = 0U; at < 2U; ++at)
        {
            if (kServers[at] == server)
            {
                index = at;
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool holds(const Endpoint& base) const
    {
        for (usize index = 0U; index < kBases; ++index)
        {
            if (added[index] && kBase[index] == base)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool lost(const Endpoint& base) const
    {
        for (usize index = 0U; index < kBases; ++index)
        {
            if (gone[index] && kBase[index] == base)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool asked_for(const IpAddress& peer) const
    {
        for (usize index = 0U; index < kPeers; ++index)
        {
            if (asked[index] && kPeer[index].address == peer)
            {
                return true;
            }
        }
        return false;
    }

    // The reported relayed candidate at `address`; -1 for none.
    [[nodiscard]] int find(const Endpoint& address) const
    {
        for (usize index = 0U; index < known_count; ++index)
        {
            if (known[index] == address)
            {
                return static_cast<int>(index);
            }
        }
        return -1;
    }

    static void queue(Datagram* slots, const Endpoint& base, u16 server, ConstSpan<u8> bytes)
    {
        for (usize index = 0U; index < kQueue; ++index)
        {
            if (!slots[index].live && bytes.size() <= sizeof(slots[index].bytes))
            {
                std::memcpy(slots[index].bytes, bytes.data(), bytes.size());
                slots[index].size = bytes.size();
                slots[index].base = base;
                slots[index].server = server;
                slots[index].live = true;
                return;
            }
        }
    }

    // Each joined user's events, held against what it was told before and what any user was told.
    void drain(IceRelay& target)
    {
        for (u32 user = 0U; user < kSessions; ++user)
        {
            IceRelayEvent event;
            while (target.next(user, event))
            {
                CRD_FUZZ_REQUIRE(joined[user]);
                const IceGathered& candidate = event.candidate;
                CRD_FUZZ_REQUIRE(candidate.type == IceCandidateType::Relayed && candidate.address == candidate.base);
                const int at = find(candidate.address);
                bool live = false;
                for (usize index = 0U; index < kKnown; ++index)
                {
                    live = live || (told[user][index] && known[index] == candidate.address);
                }
                if (event.kind == IceRelayEventKind::Candidate)
                {
                    u16 server = 0U;
                    CRD_FUZZ_REQUIRE(!live && configured(candidate.server, server));
                    CRD_FUZZ_REQUIRE(!(candidate.address == kBase[0]) && !(candidate.address == kBase[1]));
                    CRD_FUZZ_REQUIRE(at < 0 || !known_lost[at]); // a lost address is never reported again
                    if (at < 0)
                    {
                        CRD_FUZZ_REQUIRE(known_count < kKnown);
                        known[known_count] = candidate.address;
                        known_lost[known_count++] = false;
                    }
                    told[user][static_cast<usize>(find(candidate.address))] = true;
                }
                else
                {
                    CRD_FUZZ_REQUIRE(at >= 0 && live);
                    known_lost[at] = true;
                    told[user][at] = false;
                }
            }
        }
    }

    // A user leaves: it is told nothing more, and selects nothing.
    void leave(u32 user)
    {
        joined[user] = false;
        completed[user] = false;
        for (bool& each : told[user])
        {
            each = false;
        }
    }

    Datagram up[kQueue];
    Datagram down[kQueue];
    bool added[kBases] = {};
    bool gone[kBases] = {};
    bool asked[kPeers] = {};
    Endpoint known[kKnown];
    bool known_lost[kKnown] = {};
    usize known_count = 0U;
    bool told[kSessions][kKnown] = {}; // the live candidates each user was told of
    bool joined[kSessions] = {true, false};
    bool completed[kSessions] = {}; // and the pair its completion selected
    Endpoint selected_base[kSessions];
    Endpoint selected_peer[kSessions];
    IcePacer pacers[kSessions];
    const IceRelay* relay = nullptr;
    u64 now = kMs;
    static constexpr usize kIds = 1024U; // every ID a run sends: past it, none is held to the oracle
    StunId ids[kIds] = {};
    usize id_count = 0U;
    u64 last_new = kNeverNs;
    u64 transactions = 0U;
};

// A relayed address the program names: a reported one, or (past them) one nothing reported.
Endpoint relayed_of(const Run& run, u8 choice)
{
    if (run.known_count != 0U && (choice & 0x80U) == 0U)
    {
        return run.known[choice % run.known_count];
    }
    return Endpoint{IpAddress::v4(192U, 0U, 2U, 1U), static_cast<u16>(49152U + (choice & 7U))};
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0U || size > crd::fuzz::kMaxInputBytes)
    {
        return 0;
    }
    crd::fuzz::BudgetAllocator allocator;
    Input input{data, size};
    const u8 control = input.byte();
    Run run;
    Relays relays;
    TurnServerConfig server_config;
    server_config.auth.realm = text(kRealm);
    server_config.auth.users = &kUsers;
    server_config.allocations = 4U;
    server_config.user_allocations = ((control & 4U) != 0U) ? 1U : 4U;
    server_config.permissions = 3U;
    server_config.channels = 2U;
    server_config.fingerprint = (control & 1U) != 0U;
    TurnClientConfig servers[2];
    for (usize index = 0U; index < 2U; ++index)
    {
        servers[index].server = kServers[index];
        servers[index].stun.mechanism = StunMechanism::LongTerm;
        servers[index].stun.username = text("alice");
        servers[index].stun.password = text("wonderland");
        servers[index].stun.fingerprint = (control & 1U) != 0U;
        servers[index].permissions = 3U;
        servers[index].channels = 2U;
        servers[index].transactions = 4U;
    }
    {
        TurnServer server(allocator, server_config, relays, run);
        IceFloor floor(kFloorNs);
        for (IcePacer& pacer : run.pacers)
        {
            pacer.floor = &floor;
        }
        IceRelayConfig config;
        config.allocator = &allocator;
        config.users = kSessions;
        config.floor = &floor;
        config.servers = ConstSpan<TurnClientConfig>(servers, ((control & 2U) != 0U) ? 2U : 1U);
        IceRelay relay(config, run);
        run.relay = &relay;
        CRD_FUZZ_REQUIRE(server.ready() && relay.ready() && relay.join(0U, run.pacers[0], nullptr));
        u8 bytes[600] = {};
        u32 operations = 0U;
        while (input.more() && operations++ < 256U)
        {
            const u8 op = input.byte();
            switch (op & 0x0FU) // the low nibble names the operation, the high one its parameter
            {
                case 0U:
                {
                    const usize index = (op >> 4U) % kBases;
                    IceGathered host;
                    host.address = kBase[index];
                    host.base = host.address;
                    // Refused only when known: one closed (remove_base) is new again, and its entries free.
                    const bool added = relay.add_base(host);
                    CRD_FUZZ_REQUIRE(added != run.added[index]);
                    run.gone[index] = run.gone[index] && !added;
                    run.added[index] = true;
                    break;
                }
                case 1U:
                {
                    run.now += u64{input.byte()} * 10U * kMs;
                    relay.poll(run.now);
                    relay.poll(run.now);
                    // No busy loop: after two polls at one time, nothing is due then.
                    CRD_FUZZ_REQUIRE(relay.deadline_ns() > run.now);
                    break;
                }
                case 2U:
                case 3U:
                {
                    // A datagram up to the server, or down to the relay: delivered, dropped or delivered twice.
                    const bool upward = (op & 0x0FU) == 2U;
                    Datagram& datagram = (upward ? run.up : run.down)[input.byte() % kQueue];
                    if (!datagram.live)
                    {
                        break;
                    }
                    const u32 copies = (op >> 4U) % 3U;
                    for (u32 copy = 0U; copy < copies; ++copy)
                    {
                        const ConstSpan<u8> payload(datagram.bytes, datagram.size);
                        if (upward)
                        {
                            server.on_client(datagram.server, datagram.base, payload, Ecn::NotEct, run.now);
                            continue;
                        }
                        IceRelayed out;
                        const IceRelayResult result = relay.on_datagram(datagram.base, kServers[datagram.server],
                                                                        payload, Ecn::NotEct, run.now, out);
                        if (result == IceRelayResult::Data)
                        {
                            const int at = run.find(out.base);
                            CRD_FUZZ_REQUIRE(at >= 0 && !run.known_lost[at] && run.asked_for(out.source.address));
                            CRD_FUZZ_REQUIRE(out.bytes.empty() ||
                                             (out.bytes.data() >= payload.data() &&
                                              out.bytes.data() + out.bytes.size() <= payload.data() + payload.size()));
                        }
                    }
                    datagram.live = false;
                    break;
                }
                case 4U:
                {
                    const Endpoint relayed = relayed_of(run, input.byte());
                    const usize peer = input.byte() % kPeers;
                    // IceAgent asks in a check's Ta slot: only once it claimed one.
                    if (run.pacers[(op >> 4U) & 1U].claim(run.now, config.ta_ns) &&
                        relay.ask(relayed, kPeer[peer].address, run.now))
                    {
                        run.asked[peer] = true;
                    }
                    break;
                }
                case 5U:
                {
                    const Endpoint relayed = relayed_of(run, input.byte());
                    const Endpoint& peer = kPeer[input.byte() % kPeers];
                    const IcePermission before = relay.permission(relayed, peer.address);
                    CRD_FUZZ_REQUIRE(before != IcePermission::Granted || run.asked_for(peer.address));
                    const ConstSpan<u8> payload = input.bytes(input.byte() % 64U);
                    if (relay.send(relayed, peer, payload, Ecn::NotEct, run.now) == TurnSend::Sent)
                    {
                        const int at = run.find(relayed);
                        CRD_FUZZ_REQUIRE(at >= 0 && !run.known_lost[at]);
                        CRD_FUZZ_REQUIRE(before == IcePermission::Granted || before == IcePermission::Asked);
                    }
                    break;
                }
                case 6U:
                {
                    const u8 choice = input.byte();
                    const Endpoint base = ((choice & 0x40U) != 0U) ? kBase[choice & 1U] : relayed_of(run, choice);
                    const usize peer = input.byte() % kPeers;
                    run.asked[peer] = run.asked[peer] || run.find(base) >= 0; // a channel holds its permission
                    const u32 user = (op >> 4U) & 1U;
                    relay.complete(user, base, kPeer[peer], run.now);
                    if (run.joined[user] && !run.completed[user])
                    {
                        run.completed[user] = true;
                        run.selected_base[user] = base;
                        run.selected_peer[user] = kPeer[peer];
                    }
                    break;
                }
                case 7U:
                    relay.release(run.now);
                    run.leave(0U);
                    run.leave(1U);
                    break;
                case 8U:
                {
                    // Lost, or (bit 7) its socket closed: forgotten, its entries free for a base added after.
                    const usize index = (op >> 4U) % kBases;
                    const bool closed = (op & 0x80U) != 0U;
                    if (closed ? relay.remove_base(kBase[index]) : relay.lose_base(kBase[index]))
                    {
                        run.gone[index] = true;
                        run.added[index] = run.added[index] && !closed;
                    }
                    break;
                }
                case 9U:
                {
                    // Hostile bytes from a configured server's address or another, on a base.
                    const u8 choice = input.byte();
                    const ConstSpan<u8> payload = input.bytes(input.byte() % 96U);
                    std::memcpy(bytes, payload.data(), payload.size());
                    IceRelayed out;
                    const IceRelayResult result =
                        relay.on_datagram(kBase[choice & 1U], kServers[(choice >> 1U) % 3U],
                                          ConstSpan<u8>(bytes, payload.size()), Ecn::NotEct, run.now, out);
                    if (result == IceRelayResult::Data)
                    {
                        const int at = run.find(out.base);
                        CRD_FUZZ_REQUIRE(at >= 0 && !run.known_lost[at] && run.asked_for(out.source.address));
                    }
                    break;
                }
                case 10U:
                {
                    // A peer's datagram at a relay of the server.
                    const u8 choice = input.byte();
                    const ConstSpan<u8> payload = input.bytes(input.byte() % 32U);
                    if (relays.count != 0U)
                    {
                        server.on_peer(static_cast<u32>(1U + choice % relays.count), kPeer[(choice >> 4U) % kPeers],
                                       payload, Ecn::NotEct, run.now);
                    }
                    break;
                }
                case 13U:
                {
                    const u32 user = (op >> 4U) & 1U;
                    const bool joins = relay.join(user, run.pacers[user], nullptr);
                    CRD_FUZZ_REQUIRE(joins != run.joined[user]);
                    run.joined[user] = true;
                    break;
                }
                case 14U:
                {
                    const u32 user = (op >> 4U) & 1U;
                    relay.leave(user, run.now);
                    run.leave(user);
                    break;
                }
                default:
                    run.now += u64{input.byte()} * 1000U * kMs;
                    static_cast<void>(server.on_timers(run.now));
                    break;
            }
            run.drain(relay);
            // A peer's permission is Granted only when it was asked for, and its channel a route only while a joined
            // user selected it.
            for (usize index = 0U; index < run.known_count; ++index)
            {
                const crd::isize number = relay.relayed_socket(run.known[index]);
                for (const Endpoint& peer : kPeer)
                {
                    CRD_FUZZ_REQUIRE(relay.permission(run.known[index], peer.address) != IcePermission::Granted ||
                                     run.asked_for(peer.address));
                    u64 until = 0U;
                    if (number >= 0 && relay.channel(static_cast<u32>(number), peer, run.now, until) != 0U)
                    {
                        bool selected = false;
                        for (u32 user = 0U; user < kSessions; ++user)
                        {
                            selected = selected ||
                                       (run.joined[user] && run.completed[user] &&
                                        run.selected_base[user] == run.known[index] && run.selected_peer[user] == peer);
                        }
                        CRD_FUZZ_REQUIRE(selected);
                    }
                }
            }
        }
        // Each paid by a claim of a user's pacer or the relay's own.
        CRD_FUZZ_REQUIRE(run.transactions <= run.pacers[0].claims + run.pacers[1].claims + relay.pacer().claims);
        run.relay = nullptr;
    }
    CRD_FUZZ_REQUIRE(relays.closed == relays.count);
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    struct Seed
    {
        const char* name;
        u8 bytes[56];
        usize size;
    };
    // Programs (control byte first; each operation's bytes as LLVMFuzzerTestOneInput reads them). A delivery's byte
    // names the queue slot: the Allocate is slot 0 up, its 401 slot 0 down, and so on as slots free.
    const Seed seeds[] = {
        // Base 0; poll (the Allocate); its challenge both ways; the authenticated Allocate both ways; ask peer 0's
        // permission from the relayed candidate; deliver it both ways; send to peer 0; a peer's datagram back.
        {"allocate-permit-send",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x12U, 0x00U, 0x13U,
          0x00U, 0x04U, 0x00U, 0x00U, 0x12U, 0x00U, 0x13U, 0x00U, 0x05U, 0x00U, 0x00U,
          0x03U, 0xAAU, 0xBBU, 0xCCU, 0x0AU, 0x00U, 0x02U, 0x01U, 0x02U, 0x13U, 0x00U},
         33U},
        // As above, with the challenge's retry and the permission's Ta slot each a poll 50 ms on (S89: a retry is a
        // new transaction of Ta).
        {"allocate-permit-send-paced",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U,
          0x00U, 0x01U, 0x05U, 0x04U, 0x00U, 0x00U, 0x12U, 0x00U, 0x13U, 0x00U, 0x05U, 0x00U, 0x00U,
          0x03U, 0xAAU, 0xBBU, 0xCCU, 0x0AU, 0x00U, 0x02U, 0x01U, 0x02U, 0x13U, 0x00U},
         37U},
        // Two servers and two bases, then completion, a lost base and a release.
        {"two-servers-complete-lose",
         {0x02U, 0x00U, 0x10U, 0x01U, 0x01U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U, 0x00U,
          0x12U, 0x00U, 0x13U, 0x00U, 0x06U, 0x00U, 0x00U, 0x08U, 0x07U, 0x01U, 0x20U},
         22U},
        // One allocation per user: the second server's Allocate meets 486.
        {"quota",
         {0x06U, 0x00U, 0x01U, 0x01U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U, 0x00U, 0x12U, 0x01U, 0x13U, 0x01U},
         14U},
        // Hostile bytes from each source, and a time jump past the allocation's lifetime.
        {"hostile",
         {0x01U, 0x00U, 0x01U, 0x01U, 0x09U, 0x00U, 0x04U, 0x00U, 0x01U, 0x00U, 0x00U,
          0x09U, 0x02U, 0x04U, 0x40U, 0x00U, 0x00U, 0x04U, 0x0BU, 0xFFU, 0x01U, 0x01U},
         22U},
        // Completion before any Allocate started: the allocations still due end, and no deadline waits for Ta
        // (a busy loop libFuzzer found, 2026-12-13).
        {"complete-before-allocate",
         {0xFFU, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x26U, 0x26U, 0x26U, 0x26U,
          0x26U, 0x00U, 0x00U, 0x01U, 0x01U, 0x01U, 0x05U, 0x06U, 0x00U, 0x00U, 0x00U,
          0x00U, 0x00U, 0x01U, 0x01U, 0x00U, 0x00U, 0xCBU, 0x06U, 0x01U, 0x02U, 0x01U},
         33U},
        // Completion binds the selected peer's channel, whose permission the relay then reports (libFuzzer,
        // 2026-12-13: a send went out while the relay still reported that permission absent).
        {"complete-then-send",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x12U, 0x00U, 0x13U,
          0x00U, 0x06U, 0x00U, 0x00U, 0x12U, 0x00U, 0x13U, 0x00U, 0x05U, 0x00U, 0x00U,
          0x03U, 0xAAU, 0xBBU, 0xCCU, 0x0AU, 0x00U, 0x2FU, 0x01U, 0x02U, 0x13U, 0x00U},
         33U},
        // As above, paced: the challenge's retry after Ta, completion's ChannelBind after the host's floor.
        {"complete-then-send-paced",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U,
          0x00U, 0x06U, 0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x05U, 0x00U, 0x00U,
          0x03U, 0xAAU, 0xBBU, 0xCCU, 0x0AU, 0x00U, 0x2FU, 0x01U, 0x02U, 0x13U, 0x00U},
         37U},
        // A base lost while its Allocate's answer is on the wire: the answer is taken, and nothing more leaves the
        // base (libFuzzer, 2026-12-13: the client sent its authenticated retry from the lost base).
        {"lost-base-late-answer",
         {0x02U, 0x00U, 0x30U, 0x01U, 0x01U, 0xE2U, 0x9CU, 0x48U, 0x25U, 0x52U, 0x75U, 0x00U, 0x00U, 0x13U, 0x00U,
          0x06U, 0x1DU, 0x00U, 0x13U, 0x00U, 0x12U, 0x00U, 0x13U, 0x00U, 0x00U, 0x08U, 0x07U, 0x01U, 0x20U},
         29U},
        // Base 0 allocated, its socket closed (remove_base) and the base added again: the new client's Allocate meets
        // the 5-tuple's allocation with 437, deletes it and allocates anew, each step a Ta on.
        {"closed-base-added-again",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U, 0x00U,
          0x13U, 0x00U, 0x88U, 0x00U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U,
          0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U,
          0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U, 0x00U},
         46U},
        // The challenge comes back at once and a poll 10 ms on is inside Ta: the retry waits for the poll at 61 ms.
        {"challenge-retry-waits-ta",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x01U, 0x01U, 0x04U, 0x12U, 0x00U, 0x13U,
          0x00U},
         16U},
        // Allocated, then 540 s pass unpolled: the refresh is due when a permission is asked in a claimed slot. The
        // refresh takes the slot; the permission waits for the floor, never riding the same slot.
        {"permission-slot-carries-one",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U, 0x00U, 0x13U, 0x00U,
          0x0BU, 0xFFU, 0x0BU, 0xFFU, 0x0BU, 0x1EU, 0x04U, 0x00U, 0x00U, 0x12U, 0x00U, 0x13U, 0x00U},
         27U},
        // Two sessions share one allocation (RFC 8656 section 7.2): user 1 joins, both are told the candidate;
        // user 1 asks peer 0's permission and completes on it; user 0, whose Ta paid for the Allocate, leaves; time
        // passes past the release and a refresh; user 0 joins again and is told the allocation at once.
        {"two-users-share",
         {0x00U, 0x1DU, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U,
          0x00U, 0x13U, 0x00U, 0x14U, 0x00U, 0x00U, 0x12U, 0x00U, 0x13U, 0x00U, 0x16U, 0x00U,
          0x00U, 0x12U, 0x00U, 0x13U, 0x00U, 0x0EU, 0x01U, 0xFFU, 0x0BU, 0xFFU, 0x0DU, 0x01U},
         36U},
        // The paying user leaves while the challenge's retry waits for its Ta: the retry goes on the relay's own.
        {"starter-leaves-held-retry",
         {0x00U, 0x1DU, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x0EU, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U,
          0x00U},
         16U},
        // A session leaves after completing toward a peer, which the relay then forgets: a later send toward it is
        // refused although the server still holds the permission until it expires (libFuzzer, 2026-12-13: it went
        // out while the relay reported the permission absent).
        {"leaver-permission-not-sent",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x07U, 0x12U, 0x00U, 0x13U, 0x00U,
          0x06U, 0x2AU, 0x08U, 0xFFU, 0xFFU, 0xD4U, 0x43U, 0x00U, 0x00U, 0xB0U, 0x50U, 0x00U, 0x00U, 0x3FU,
          0x40U, 0x00U, 0x1DU, 0x00U, 0x76U, 0x01U, 0x01U, 0x12U, 0x00U, 0x0DU, 0xFFU, 0x01U, 0x40U, 0xFFU,
          0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x13U, 0x00U, 0xFBU, 0x01U, 0x05U, 0x12U, 0x5DU, 0x13U},
         55U},
        // Users 0 and 1 share the allocation; user 0 completes on peer 0 (its permission, then its channel bound),
        // user 1 on peer 1, and user 0 leaves while user 1 has not settled: the channel stays bound at the server, and
        // is no route.
        {"leaver-channel-no-route",
         {0x00U, 0x00U, 0x1DU, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x01U, 0x05U, 0x12U,
          0x00U, 0x13U, 0x00U, 0x06U, 0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U,
          0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x16U, 0x00U, 0x01U, 0x0EU},
         34U},
        // A base lost while its challenged Allocate's retry waits for Ta: the retry never leaves it.
        {"lost-base-held-retry",
         {0x00U, 0x00U, 0x01U, 0x01U, 0x12U, 0x00U, 0x13U, 0x00U, 0x08U, 0x01U, 0x05U, 0x07U, 0x01U, 0x20U},
         14U},
    };
    for (const Seed& seed : seeds)
    {
        sink.add(seed.name, seed.bytes, seed.size);
    }
}
