// crd-fuzz-net-turn-client: the TURN client of crd-net (NET-REACH; docs/design/network-foundation.md#turn-client)
// under the bounded fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one control byte (FINGERPRINT, DONT-FRAGMENT, a dual allocation, the server's IPv6, a pace as an ICE
// session's, each socket a TCP connection: the client over a stream), then a program of
// operations: the application's calls (allocate on either socket, permit, forget, bind, unbind, send, release, release
// a family, reset), a wire between the client and an honest TurnServer that the input delivers, drops and duplicates,
// peers' datagrams and ICMP errors at the relays, time, and a hostile server: datagrams of the input's bytes from the
// server's address or another, answers forged to the client's newest request (any class, error code and TURN
// attribute, sealed under the user's key or not), and Data indications and ChannelData for any peer. Over a stream the
// wire keeps each connection's order and loses and duplicates nothing, writes the server's messages padded, and the
// drop becomes the connection's close at both ends.
//
// Oracles:
//   - nothing reaches the application but from the 5-tuple's server, and only from a peer it asked for (permit or
//     bind) since its allocation began (section 11.4's note: a server tricked into a permission delivers nothing);
//   - an Allocate goes out only while the client is allocating (508 and the other refusals are never resent), or again
//     (retransmitted, never a new one) while a release waits for its answer; a CreatePermission, ChannelBind or Send
//     only while it is allocated, and data only to a peer it asked for;
//   - a delete (a Refresh of LIFETIME 0) goes out only once an answer to the latest Allocate (its success, or an
//     error that leaves unknown whether the server made it) reached the client or its last send (Rc) went: never
//     beside an unanswered Allocate, which it could overtake (S91 decision 4);
//   - every datagram goes to the configured server on the socket of the 5-tuple, each request a well-formed STUN
//     request of TURN's methods within kTurnRequestBytes, each Binding indication (the NAT keepalive) bare and sent
//     only while allocated;
//   - an Allocated client holds a relayed address and a live lifetime, a Sent datagram had a live permission;
//   - each new transaction (a request whose ID never went before) leaves at the instant a grant of the pace let it, one
//     grant each: none bypasses TurnClientOutput::pace, held or not;
//   - a permission or a channel is reported installed only for a peer a CreatePermission or ChannelBind of the
//     allocation named (a request held for its pace never went, and no answer is its), a permission while the client
//     believes it live, and one reported lapsed only for such a peer once the client no longer does;
//   - over a stream, no request goes twice, each write is one whole message padded to four (turn_frame), nothing
//     carries ECN, nothing goes on a connection after its close until an Allocate starts there, and a close under
//     the allocation ends it Closed at once;
//   - on_timers never asks for a busy loop; the server's relays all close.
#include <crd/fuzz/harness.hpp>
#include <crd/net/turn.hpp>

#include <algorithm>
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

constexpr u64 kSecond = 1'000'000'000U;
constexpr u64 kTaNs = 50'000'000U;   // RFC 8445 section 14.2's default Ta
constexpr u64 kFloorNs = 5'000'000U; // and its floor across sessions
constexpr usize kPeers = 4U;
constexpr usize kQueue = 16U;
constexpr const char* kRealm = "relay.example";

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
const Endpoint kServer{IpAddress::v4(192U, 0U, 2U, 100U), 3478U};
const Endpoint kSockets[2] = {{IpAddress::v4(198U, 51U, 100U, 7U), 41000U},
                              {IpAddress::v4(198U, 51U, 100U, 7U), 41001U}};
constexpr u8 kV6Peer[16] = {0x20U, 0x01U, 0x0DU, 0xB8U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0x99U};
const Endpoint kPeer[kPeers] = {
    {IpAddress::v4(203U, 0U, 113U, 10U), 5000U},
    {IpAddress::v4(203U, 0U, 113U, 20U), 6000U},
    {IpAddress::v6(kV6Peer), 7000U},
    {IpAddress::v4(203U, 0U, 113U, 30U), 1U},
};
constexpr u16 kCodes[] = {300U, 400U, 401U, 403U, 420U, 437U, 438U, 440U, 441U, 442U, 443U, 486U, 500U, 508U, 0U};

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

// Relays: ids from 1, each closed once.
class Relays final : public TurnRelays
{
public:
    bool open(AddressFamily family, TurnPorts ports, TurnRelay& out, TurnRelay& pair) noexcept override
    {
        if (count + 2U > kMax)
        {
            return false;
        }
        take(family, out);
        if (ports == TurnPorts::EvenPair)
        {
            take(family, pair);
        }
        return true;
    }

    void close(u32 relay) noexcept override
    {
        CRD_FUZZ_REQUIRE(relay >= 1U && relay <= count && open_now[relay - 1U]);
        open_now[relay - 1U] = false;
        ++closed;
    }

    static constexpr usize kMax = 48U;
    bool open_now[kMax] = {};
    usize count = 0U;
    usize closed = 0U;

private:
    void take(AddressFamily family, TurnRelay& relay)
    {
        relay.id = static_cast<u32>(count + 1U);
        relay.endpoint.address =
            (family == AddressFamily::V4) ? IpAddress::v4(192U, 0U, 2U, 1U) : IpAddress::v6(kV6Peer);
        relay.endpoint.port = static_cast<u16>(49152U + count);
        open_now[count] = true;
        ++count;
    }
};

struct Datagram
{
    u8 bytes[512] = {};
    usize size = 0U;
    u32 socket = 0U;
    u64 order = 0U; // when it was queued: a stream delivers each connection's oldest first
    bool live = false;
};

// The wire, the application above the client, and what the oracles hold against them.
class Run final : public TurnClientOutput, public TurnServerOutput
{
public:
    void to_server(u32 socket, const Endpoint& to, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        CRD_FUZZ_REQUIRE(to == kServer && socket < 2U && !bytes.empty());
        const TurnClientState state = client->state();
        if (stream)
        {
            const TurnFrame frame = turn_frame(bytes);
            CRD_FUZZ_REQUIRE(frame.kind != TurnFrameKind::Partial && frame.kind != TurnFrameKind::Invalid &&
                             frame.bytes == bytes.size() && ecn == Ecn::NotEct && !closed[socket]);
        }
        if ((bytes[0] & 0xF0U) == 0x40U)
        {
            TurnChannelData data;
            CRD_FUZZ_REQUIRE(turn_read_channel_data(bytes, data) && state == TurnClientState::Allocated);
        }
        else
        {
            StunMessage message;
            CRD_FUZZ_REQUIRE(message.parse(bytes) == StunRefusal::None);
            const u16 method = message.method();
            if (message.klass() == StunClass::Indication && method == kStunMethodBinding)
            {
                // The NAT keepalive (section 9's note): only while allocated, carrying nothing but its FINGERPRINT.
                usize at = 0U;
                StunAttribute attribute;
                CRD_FUZZ_REQUIRE(state == TurnClientState::Allocated && !message.next(at, attribute) &&
                                 message.integrity() == StunIntegrity::None);
            }
            else if (message.klass() == StunClass::Indication)
            {
                StunAttribute attribute;
                Endpoint peer;
                CRD_FUZZ_REQUIRE(method == kStunMethodSend && state == TurnClientState::Allocated &&
                                 message.find(kStunAttributeXorPeerAddress, attribute) &&
                                 stun_read_address(message, attribute, true, peer) && asked_for(peer.address));
            }
            else
            {
                CRD_FUZZ_REQUIRE(message.klass() == StunClass::Request && bytes.size() <= kTurnRequestBytes);
                const bool first = fresh(message.id());
                CRD_FUZZ_REQUIRE(!stream || first || id_count == kIds); // RFC 8489 section 6.2.2: never sent twice
                if (first)
                {
                    CRD_FUZZ_REQUIRE(grant_open && granted_at == now);
                    grant_open = false;
                }
                if (method == kStunMethodCreatepermission || method == kStunMethodChannelbind)
                {
                    usize at = 0U;
                    StunAttribute attribute;
                    while (message.next(at, attribute))
                    {
                        Endpoint peer;
                        if (attribute.type == kStunAttributeXorPeerAddress &&
                            stun_read_address(message, attribute, true, peer))
                        {
                            named(peer.address);
                        }
                    }
                }
                if (method == kStunMethodAllocate && first)
                {
                    latest_allocate = message.id();
                    allocate_answered = false;
                    allocate_sends = 0U;
                }
                allocate_sends += (method == kStunMethodAllocate && message.id() == latest_allocate) ? 1U : 0U;
                StunAttribute lifetime;
                const bool deletes = method == kStunMethodRefresh && message.find(kStunAttributeLifetime, lifetime) &&
                                     lifetime.value.size() == 4U && lifetime.value[0] == 0U &&
                                     lifetime.value[1] == 0U && lifetime.value[2] == 0U && lifetime.value[3] == 0U;
                CRD_FUZZ_REQUIRE(!deletes || allocate_answered || allocate_sends >= StunTimers{}.requests);
                const bool resent = !first && message.id() == latest_allocate;
                const bool allowed = (method == kStunMethodAllocate && state == TurnClientState::Allocating) ||
                                     (method == kStunMethodAllocate && state == TurnClientState::Deleting && resent) ||
                                     (method == kStunMethodRefresh && state != TurnClientState::Idle) ||
                                     ((method == kStunMethodCreatepermission || method == kStunMethodChannelbind) &&
                                      state == TurnClientState::Allocated);
                // 508 and section 7.4's other final refusals end the Allocate: none is sent again on their account
                // (a 437's goes only after its delete is answered).
                CRD_FUZZ_REQUIRE(allowed && !(refusing && method == kStunMethodAllocate));
                if (method == kStunMethodAllocate || method == kStunMethodRefresh)
                {
                    newest_size = bytes.size(); // the hostile server answers what the client asked last
                    std::memcpy(newest, bytes.data(), bytes.size());
                }
            }
        }
        queue(true, socket, bytes);
    }

    void on_data(const Endpoint& peer, ConstSpan<u8>, Ecn) noexcept override
    {
        CRD_FUZZ_REQUIRE(from_server && asked_for(peer.address));
        ++delivered;
    }

    // With `pacing`, as an ICE session's (RFC 8445 sections 5.1.1.2 and 14.2): a retry a Ta after the last retry, and
    // any new transaction a floor after the last one. Without it, every one at once.
    bool pace(TurnPace kind, u64 now_ns) noexcept override
    {
        CRD_FUZZ_REQUIRE(now_ns == now);
        if (now_ns < pace_at_ns(kind))
        {
            return false;
        }
        floor_next = pacing ? now_ns + kFloorNs : 0U;
        ta_next = (pacing && kind == TurnPace::Retry) ? now_ns + kTaNs : ta_next;
        grant_open = true;
        granted_at = now_ns;
        return true;
    }

    [[nodiscard]] u64 pace_at_ns(TurnPace kind) const noexcept override
    {
        return (kind == TurnPace::Retry && ta_next > floor_next) ? ta_next : floor_next;
    }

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

    void on_icmp(const Endpoint& peer, const TurnIcmp&) noexcept override
    {
        CRD_FUZZ_REQUIRE(from_server && asked_for(peer.address));
    }

    void on_permission(const IpAddress& peer, const TurnError& error) noexcept override
    {
        CRD_FUZZ_REQUIRE(error.code != 0U || error.outcome != StunOutcome::Answered ||
                         (was_named(peer) && client->permitted(peer, now)));
        // A lapse: a permission the allocation asked for, no longer believed live and asked for again.
        CRD_FUZZ_REQUIRE(error.outcome != StunOutcome::Pending ||
                         (error.code == 0U && was_named(peer) && !client->permitted(peer, now)));
    }

    void on_channel(const Endpoint& peer, u16, const TurnError& error) noexcept override
    {
        CRD_FUZZ_REQUIRE(error.code != 0U || error.outcome != StunOutcome::Answered || was_named(peer.address));
    }

    void on_state(TurnClientState state) noexcept override
    {
        if (state == TurnClientState::Idle)
        {
            asked_count = 0U; // a new allocation hears only the peers asked for again
            named_count = 0U;
        }
        CRD_FUZZ_REQUIRE(state != TurnClientState::Allocated || client->relayed(AddressFamily::V4).port != 0U ||
                         client->relayed(AddressFamily::V6).port != 0U);
    }

    void to_client(u16, const Endpoint& to, ConstSpan<u8> bytes, Ecn) noexcept override
    {
        const u32 socket = (to == kSockets[1]) ? 1U : 0U;
        u8 padded[sizeof(Datagram::bytes)] = {};
        if (!stream || bytes.size() > sizeof(padded))
        {
            queue(false, socket, bytes); // one too large for the wire is lost
            return;
        }
        // The server host's write on a stream: padded to four (section 12.5).
        std::memcpy(padded, bytes.data(), bytes.size());
        queue(false, socket, ConstSpan<u8>(padded, turn_stream_bytes(bytes.size())));
    }

    // Over a stream, socket s is a connection of its own, the server's listener 8 + s as a host numbers it.
    [[nodiscard]] u16 listener_of(u32 socket) const { return stream ? static_cast<u16>(8U + socket) : u16{0U}; }

    // The queued datagram an operation's byte names: over a stream, the oldest of the socket it names.
    Datagram* pick(Datagram* slots, u8 choice)
    {
        if (!stream)
        {
            return &slots[choice % kQueue];
        }
        Datagram* oldest = nullptr;
        for (usize index = 0U; index < kQueue; ++index)
        {
            const bool older = oldest == nullptr || slots[index].order < oldest->order;
            oldest = (slots[index].live && slots[index].socket == (choice & 1U) && older) ? &slots[index] : oldest;
        }
        return oldest;
    }

    // Over a stream, `socket`'s connection ends at both ends, and what was on its way is gone.
    void close(u32 socket)
    {
        for (usize index = 0U; index < kQueue; ++index)
        {
            up[index].live = up[index].live && up[index].socket != socket;
            down[index].live = down[index].live && down[index].socket != socket;
        }
        const bool held = socket == current_socket && client->state() != TurnClientState::Idle;
        closed[socket] = true;
        server->on_closed(listener_of(socket), kSockets[socket], now);
        client->on_closed(socket);
        CRD_FUZZ_REQUIRE(!held || (client->state() == TurnClientState::Idle && client->end() == TurnEnd::Closed));
    }

    void to_peer(u32, const Endpoint&, ConstSpan<u8>, Ecn, bool) noexcept override {}

    [[nodiscard]] bool asked_for(const IpAddress& address) const
    {
        for (usize index = 0U; index < asked_count; ++index)
        {
            if (asked[index] == address)
            {
                return true;
            }
        }
        return false;
    }

    void named(const IpAddress& address)
    {
        if (!was_named(address) && named_count < kPeers)
        {
            named_peers[named_count++] = address;
        }
    }

    [[nodiscard]] bool was_named(const IpAddress& address) const
    {
        for (usize index = 0U; index < named_count; ++index)
        {
            if (named_peers[index] == address)
            {
                return true;
            }
        }
        return false;
    }

    void ask(const IpAddress& address)
    {
        if (!asked_for(address) && asked_count < kPeers)
        {
            asked[asked_count++] = address;
        }
    }

    void queue(bool to_server, u32 socket, ConstSpan<u8> bytes)
    {
        Datagram* slots = to_server ? up : down;
        for (usize index = 0U; index < kQueue; ++index)
        {
            if (!slots[index].live && bytes.size() <= sizeof(slots[index].bytes))
            {
                std::memcpy(slots[index].bytes, bytes.data(), bytes.size());
                slots[index].size = bytes.size();
                slots[index].socket = socket;
                slots[index].order = queued++;
                slots[index].live = true;
                return;
            }
        }
    }

    // Hands a datagram to the client, as the server's or as another source's.
    void to_client_now(u32 socket, const Endpoint& source, ConstSpan<u8> bytes)
    {
        from_server = source == kServer && socket == current_socket;
        refusing = final_refusal(bytes);
        StunMessage message;
        const bool answers = from_server && message.parse(bytes) == StunRefusal::None &&
                             message.method() == kStunMethodAllocate && message.id() == latest_allocate;
        allocate_answered = allocate_answered ||
                            (answers && (message.klass() == StunClass::Success || message.klass() == StunClass::Error));
        StunAttribute attribute;
        StunErrorCode error;
        const bool mismatch = answers && message.klass() == StunClass::Error &&
                              message.find(kStunAttributeErrorCode, attribute) &&
                              stun_read_error_code(attribute, error) && error.code == 437U;
        const bool allocating = client->state() == TurnClientState::Allocating;
        client->on_datagram(socket, source, bytes, stream ? Ecn::NotEct : Ecn::Ect0, now);
        // RFC 8656 section 7.2's note: the first 437 of an allocate() is the client's own orphan, deleted before the
        // Allocate goes again, so the client is still allocating (a 437 it discarded leaves it so too).
        CRD_FUZZ_REQUIRE(!mismatch || !allocating || mismatches > 0U || client->state() == TurnClientState::Allocating);
        mismatches += mismatch ? 1U : 0U;
        from_server = false;
        refusing = false;
    }

    // An Allocate error response whose code section 7.4 makes final (no resend, whatever the STUN client's rules).
    [[nodiscard]] static bool final_refusal(ConstSpan<u8> bytes)
    {
        StunMessage message;
        StunAttribute attribute;
        StunErrorCode error;
        if (message.parse(bytes) != StunRefusal::None || message.method() != kStunMethodAllocate ||
            message.klass() != StunClass::Error || !message.find(kStunAttributeErrorCode, attribute) ||
            !stun_read_error_code(attribute, error))
        {
            return false;
        }
        const u16 final_codes[] = {300U, 400U, 403U, 437U, 440U, 441U, 442U, 486U, 508U};
        return std::ranges::any_of(final_codes, [&error](u16 code) { return error.code == code; });
    }

    TurnClient* client = nullptr;
    TurnServer* server = nullptr;
    Datagram up[kQueue];
    Datagram down[kQueue];
    IpAddress asked[kPeers];
    usize asked_count = 0U;
    IpAddress named_peers[kPeers]; // peers a CreatePermission or ChannelBind of the allocation named
    usize named_count = 0U;
    u32 current_socket = 0U;
    bool stream = false;
    bool closed[2] = {}; // over a stream: the connection closed, and no Allocate started on its socket since
    u64 queued = 0U;
    bool from_server = false;
    bool refusing = false; // a final refusal of the Allocate is being handed to the client
    StunId latest_allocate;          // the newest Allocate the client sent
    bool allocate_answered = false;  // and its success or an error handed to the client
    u32 allocate_sends = 0U;         // and the times it went
    u64 delivered = 0U;
    u64 now = kSecond;
    u8 newest[kTurnRequestBytes] = {};
    usize newest_size = 0U;
    StunKey key;
    bool pacing = false;
    u64 ta_next = 0U;
    u64 floor_next = 0U;
    u32 mismatches = 0U; // 437s to an Allocate handed to the client since its allocate() started
    bool grant_open = false;
    u64 granted_at = 0U;
    static constexpr usize kIds = 1024U; // every ID a run sends: past it, none is held to the oracle
    StunId ids[kIds] = {};
    usize id_count = 0U;
};

// An answer forged to the client's newest Allocate or Refresh: its class, error code and TURN attributes chosen by the
// input, sealed under the user's SHA-256 key or not.
usize forge(const Run& run, Input& input, Span<u8> out)
{
    StunMessage request;
    if (run.newest_size == 0U || request.parse(ConstSpan<u8>(run.newest, run.newest_size)) != StunRefusal::None)
    {
        return 0U;
    }
    const u8 choice = input.byte();
    const u16 code = kCodes[input.byte() % (sizeof(kCodes) / sizeof(kCodes[0]))];
    const bool error = code != 0U;
    StunWriter writer(out, request.method(), error ? StunClass::Error : StunClass::Success, request.id());
    if (error)
    {
        static_cast<void>(writer.add_error_code(code, stun_reason_phrase(code)));
        if (code == 420U)
        {
            const u16 unknown[] = {kStunAttributeDontFragment};
            static_cast<void>(writer.add_types(kStunAttributeUnknownAttributes, unknown));
        }
    }
    const usize relays = choice & 3U;
    for (usize index = 0U; index < relays; ++index)
    {
        Endpoint relayed = kPeer[input.byte() % kPeers];
        relayed.port = static_cast<u16>(relayed.port + index);
        static_cast<void>(writer.add_address(kStunAttributeXorRelayedAddress, relayed, true));
    }
    if ((choice & 4U) != 0U)
    {
        static_cast<void>(turn_add_lifetime(writer, u32{input.byte()} * 16U));
    }
    if ((choice & 8U) != 0U)
    {
        static_cast<void>(writer.add_address(kStunAttributeXorMappedAddress, kPeer[input.byte() % kPeers], true));
    }
    if ((choice & 0x10U) != 0U)
    {
        static_cast<void>(turn_add_address_error(writer, static_cast<u8>(1U + (input.byte() & 1U)),
                                                 ((input.byte() & 1U) != 0U) ? u16{440U} : u16{508U}));
    }
    if ((choice & 0x20U) != 0U)
    {
        static_cast<void>(writer.add(kStunAttributeReservationToken, input.bytes(8U)));
    }
    if ((choice & 0x40U) != 0U)
    {
        static_cast<void>(writer.add_integrity_sha256(run.key.span()));
    }
    return writer.ok() ? writer.bytes().size() : 0U;
}

// A Data indication or ChannelData the hostile server sends for any peer.
usize forge_data(Input& input, Span<u8> out)
{
    const u8 choice = input.byte();
    const Endpoint& peer = kPeer[choice % kPeers];
    if ((choice & 0x10U) != 0U)
    {
        const u16 number = static_cast<u16>(kTurnChannelFirst + ((choice >> 5U) & 3U));
        return turn_write_channel_data(number, input.bytes(input.byte() % 32U), out);
    }
    StunId id;
    CRD_FUZZ_REQUIRE(stun_new_id(id));
    StunWriter writer(out, kStunMethodData, StunClass::Indication, id);
    static_cast<void>(writer.add_address(kStunAttributeXorPeerAddress, peer, true));
    if ((choice & 0x20U) != 0U)
    {
        static_cast<void>(turn_add_icmp(writer, TurnIcmp{3U, 4U, 1200U}));
    }
    else
    {
        static_cast<void>(writer.add(kStunAttributeData, input.bytes(input.byte() % 32U)));
    }
    return writer.ok() ? writer.bytes().size() : 0U;
}

TurnClientConfig client_config(u8 control, bool wrong, bool stream)
{
    TurnClientConfig config;
    config.server = kServer;
    config.stun.mechanism = StunMechanism::LongTerm;
    config.stun.username = text("alice");
    config.stun.password = text(wrong ? "looking-glass" : "wonderland");
    config.stun.fingerprint = (control & 1U) != 0U;
    config.dont_fragment = (control & 2U) != 0U;
    config.families = ((control & 4U) != 0U) ? TurnFamilies::Dual : TurnFamilies::Default;
    config.permissions = 3U;
    config.channels = 2U;
    config.transactions = 4U;
    config.stream = stream;
    return config;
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
    run.pacing = (control & 0x10U) != 0U;
    run.stream = (control & 0x20U) != 0U;
    Relays relays;
    TurnServerConfig server_config;
    server_config.auth.realm = text(kRealm);
    server_config.auth.users = &kUsers;
    server_config.allocations = 4U;
    server_config.permissions = 3U;
    server_config.channels = 2U;
    server_config.fingerprint = (control & 1U) != 0U;
    server_config.ipv6 = (control & 8U) == 0U;
    CRD_FUZZ_REQUIRE(stun_long_term_key(kStunPasswordSha256, text("alice"), text(kRealm), text("wonderland"),
                                        run.key) == StunTextError::None);
    {
        TurnServer server(allocator, server_config, relays, run);
        TurnClient client(allocator, client_config(control, false, run.stream), run);
        CRD_FUZZ_REQUIRE(server.ready() && client.ready());
        run.server = &server;
        run.client = &client;
        u8 bytes[1024] = {};
        u32 operations = 0U;
        while (input.more() && operations++ < 256U)
        {
            const u8 op = input.byte();
            const Endpoint& peer = kPeer[(op >> 4U) % kPeers];
            switch (op & 15U)
            {
                case 0U:
                {
                    const u32 socket = (op >> 4U) & 1U;
                    const bool closed = run.closed[socket];
                    run.closed[socket] = false; // the host's new connection, should the Allocate start
                    if (client.allocate(socket, run.now) == TurnStart::Started)
                    {
                        run.current_socket = socket;
                        run.mismatches = 0U;
                    }
                    else
                    {
                        run.closed[socket] = closed;
                    }
                    break;
                }
                case 1U:
                    if (client.permit(peer.address, run.now))
                    {
                        run.ask(peer.address);
                    }
                    break;
                case 2U:
                    client.forget(peer.address);
                    break;
                case 3U:
                    if (client.bind(peer, run.now) != 0U)
                    {
                        run.ask(peer.address);
                    }
                    break;
                case 4U:
                    client.unbind(peer);
                    break;
                case 5U:
                {
                    const bool permitted = client.permitted(peer.address, run.now);
                    const TurnSend sent =
                        client.send(peer, input.bytes(input.byte() % 48U), Ecn::Ect1, (op & 0x40U) != 0U, run.now);
                    CRD_FUZZ_REQUIRE(sent != TurnSend::Sent || permitted);
                    break;
                }
                case 6U:
                case 7U:
                {
                    // Deliver (and with the top bit, keep as a duplicate, never over a stream) one queued datagram
                    // each way.
                    Datagram* const datagram = run.pick(((op & 1U) != 0U) ? run.down : run.up, input.byte());
                    if (datagram == nullptr || !datagram->live)
                    {
                        break;
                    }
                    Datagram copy = *datagram;
                    datagram->live = (op & 0x80U) != 0U && !run.stream;
                    const ConstSpan<u8> payload(copy.bytes, copy.size);
                    if ((op & 1U) != 0U)
                    {
                        run.to_client_now(copy.socket, kServer, payload);
                    }
                    else
                    {
                        server.on_client(run.listener_of(copy.socket), kSockets[copy.socket], payload, Ecn::NotEct,
                                         run.now);
                    }
                    break;
                }
                case 8U:
                {
                    // A datagram lost; over a stream, the connection's close instead.
                    const u8 choice = input.byte();
                    if (run.stream)
                    {
                        run.close(choice & 1U);
                        break;
                    }
                    Datagram* slots = ((op & 0x10U) != 0U) ? run.down : run.up;
                    slots[choice % kQueue].live = false;
                    break;
                }
                case 9U:
                {
                    // A peer's datagram, or an ICMP error, at any relay.
                    const u32 relay = static_cast<u32>(1U + input.byte() % (relays.count + 1U));
                    if ((op & 0x40U) != 0U)
                    {
                        server.on_icmp(relay, peer, TurnIcmp{3U, 3U, 0U}, run.now);
                    }
                    else
                    {
                        server.on_peer(relay, peer, input.bytes(input.byte() % 48U), Ecn::Ce, run.now);
                    }
                    break;
                }
                case 10U:
                {
                    const ConstSpan<u8> raw = input.bytes(input.byte() % 96U);
                    const u8 where = input.byte();
                    const Endpoint& source = ((where & 1U) != 0U) ? kServer : peer;
                    run.to_client_now(((where & 2U) != 0U) ? 1U - run.current_socket : run.current_socket, source, raw);
                    break;
                }
                case 11U:
                {
                    const usize length = forge(run, input, bytes);
                    run.to_client_now(run.current_socket, kServer, ConstSpan<u8>(bytes, length));
                    break;
                }
                case 12U:
                {
                    const usize length = forge_data(input, bytes);
                    run.to_client_now(run.current_socket, kServer, ConstSpan<u8>(bytes, length));
                    break;
                }
                case 13U:
                {
                    const u8 step = input.byte();
                    run.now += ((step & 0x80U) != 0U) ? u64{step & 0x7FU} * 10U * kSecond : u64{step} * 50'000'000U;
                    const u64 due = client.on_timers(run.now);
                    CRD_FUZZ_REQUIRE(due > run.now);
                    static_cast<void>(server.on_timers(run.now));
                    break;
                }
                case 14U:
                    if ((op & 0x10U) != 0U)
                    {
                        client.release_family(((op & 0x20U) != 0U) ? AddressFamily::V6 : AddressFamily::V4, run.now);
                    }
                    else
                    {
                        client.release(run.now);
                    }
                    break;
                default:
                    static_cast<void>(client.reset(client_config(input.byte(), (op & 0x10U) != 0U, run.stream)));
                    break;
            }
            // An Allocated client holds a relayed address and a lifetime not yet over.
            CRD_FUZZ_REQUIRE(
                client.state() != TurnClientState::Allocated ||
                ((client.relayed(AddressFamily::V4).port != 0U || client.relayed(AddressFamily::V6).port != 0U) &&
                 client.expiry_ns() > run.now));
        }
        run.client = nullptr;
        run.server = nullptr;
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
    // names the queue slot: the challenge is slot 0 up, its 401 slot 0 down, and so on as slots free.
    const Seed seeds[] = {
        // Allocate; its challenge both ways; the authenticated Allocate both ways; permit peer 0; Send to it.
        {"allocate-permit-send",
         {0x00U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x01U, 0x06U, 0x00U,
          0x07U, 0x00U, 0x05U, 0x02U, 0xAAU, 0xBBU, 0x09U, 0x00U, 0x02U, 0x01U, 0x02U, 0x07U, 0x00U},
         26U},
        // A dual allocation, a channel to peer 1, a forged answer and a forged Data indication for peer 3.
        {"dual-channel-forged",
         {0x04U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x13U, 0x06U, 0x00U, 0x07U, 0x00U,
          0x0BU, 0x47U, 0x0DU, 0x01U, 0x10U, 0x00U, 0x0CU, 0x03U, 0x05U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U},
         29U},
        // An allocation's time passes unrefreshed, then a release and a reset with the wrong password.
        {"expire-release-reset",
         {0x01U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x0DU,
          0xBCU, 0x0DU, 0xFFU, 0x0EU, 0x1FU, 0x00U, 0x00U, 0x10U, 0x06U, 0x00U},
         21U},
        // Raw datagrams from another source and socket, a forged 508 to an Allocate.
        {"hostile",
         {0x02U, 0x00U, 0x0AU, 0x04U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x0AU, 0x04U, 0x40U,
          0x01U, 0x02U, 0x03U, 0x03U, 0x0BU, 0x40U, 0x0DU, 0x06U, 0x00U, 0x07U, 0x00U},
         23U},
        // An allocation left quiet past the keepalive period: the bare Binding indication (2026-12-13).
        {"keepalive",
         {0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0xFDU, 0xAAU, 0x06U, 0x00U},
         15U},
        // Paced: the challenge's retry waits for the floor, goes 50 ms later; two permissions asked together a floor
        // apart; a release while a request waits.
        {"paced-retry",
         {0x10U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x0DU, 0x01U, 0x06U, 0x00U, 0x07U, 0x00U, 0x01U,
          0x11U, 0x0DU, 0x01U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x01U, 0x07U, 0x01U, 0x05U, 0x02U,
          0xAAU, 0xBBU, 0x01U, 0x21U, 0x0EU, 0x0DU, 0x01U, 0x06U, 0x00U, 0x07U, 0x00U},
         37U},
        // Paced: peer 1's CreatePermission waits for the floor when a success with an all-zero transaction ID comes
        // from the server's address. No transaction holds that ID: a held request never went.
        {"held-request-forged-answer",
         {0x10U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x0DU, 0x01U, 0x06U, 0x00U, 0x07U, 0x00U, 0x01U,
          0x11U, 0x0AU, 0x14U, 0x01U, 0x08U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U, 0x00U, 0x00U,
          0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U},
         37U},
        // Over a stream (2026-12-15): allocate, bind a channel to peer 1 (its ChannelBind and CreatePermission both
        // ways), five bytes out as padded ChannelData and three back; the connection closes, and a new one allocates
        // afresh.
        {"stream-channel-close",
         {0x20U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x13U, 0x06U, 0x00U,
          0x06U, 0x00U, 0x07U, 0x00U, 0x07U, 0x00U, 0x15U, 0x05U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U,
          0x06U, 0x00U, 0x19U, 0x00U, 0x03U, 0x07U, 0x08U, 0x09U, 0x07U, 0x00U, 0x08U, 0x00U, 0x0DU,
          0x84U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U},
         49U},
        // Over a stream: the authenticated Allocate's success held past Ti ends everything Closed; an Allocate on the
        // same connection meets its own orphan (437) and deletes it, then the connection closes and a new one
        // allocates.
        {"stream-ti",
         {0x20U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x0DU, 0x84U, 0x00U,
          0x06U, 0x00U, 0x07U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x08U,
          0x00U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U, 0x06U, 0x00U, 0x07U, 0x00U},
         32U},
    };
    for (const Seed& seed : seeds)
    {
        sink.add(seed.name, seed.bytes, seed.size);
    }
}
