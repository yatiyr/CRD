// crd-fuzz-net-turn: the TURN server of crd-net (NET-REACH; docs/design/network-foundation.md#turn) under the bounded
// fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one control byte (FINGERPRINT, the user's rate), then a program of operations: forged datagrams from three
// clients' 5-tuples, requests the clients seal with their long-term credentials (Allocate, Refresh, CreatePermission
// and ChannelBind with attributes of the input's choosing), Send indications, ChannelData, peers' datagrams and ICMP
// errors on any relay, time, relays that refuse to open, bytes of a client's stream (TCP or TLS) framed into its
// messages, and a client's connection closing.
//
// Oracles, against a model each client keeps from the success responses it authenticated:
//   - nothing reaches a peer but from a relay a client's live allocation holds, to an address that allocation holds
//     a permission for, the policy allows, on a port not 0; nothing reaches a client from a peer it holds no
//     permission for, and ChannelData only on a channel it bound;
//   - a forged datagram draws at most a response to itself: never a TURN success, at most kUnauthenticatedBytes
//     whatever its size (a bounded reflection, threat T13);
//   - every response to a client's request authenticates under its key (the STUN client never discards it);
//   - allocations stay within the server's and each user's quota; every relay opened is closed once, and all are
//     once the server ends; on_timers never asks for a busy loop;
//   - a stream frames whole messages of the length their header states (ChannelData padded to four), every prefix of
//     one Partial and needing no more than the whole; what frames nothing closes the connection, and a close ends
//     the 5-tuple's allocation alone, closing its relays;
//   - a datagram reaches a peer with DF exactly when its Send asked DONT-FRAGMENT of a server that understands it and
//     the peer is IPv4 (sections 13 and 14), so the dual-df-v6 seed's IPv6 Send fails it without section 13's rule.
#include <crd/fuzz/harness.hpp>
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

constexpr u64 kSecond = 1'000'000'000U;
constexpr usize kClients = 3U;
constexpr usize kPeers = 4U;
constexpr usize kMaxRelays = 64U;
// The largest answer to an unauthenticated request: a 401 with ERROR-CODE, REALM ("relay.example"), NONCE, both
// password algorithms and FINGERPRINT, and no SOFTWARE though one is configured (decision S85.8).
constexpr usize kUnauthenticatedBytes = 128U;
constexpr const char* kRealm = "relay.example";

ConstSpan<u8> text(const char* value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

bool same(ConstSpan<u8> a, ConstSpan<u8> b)
{
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
}

class Users final : public StunLongTermUsers
{
public:
    bool key(ConstSpan<u8> username, u16 algorithm, StunKey& key, u32& user) const noexcept override
    {
        const bool alice = same(username, text("alice"));
        if (!alice && !same(username, text("bob")))
        {
            return false;
        }
        user = alice ? 1U : 2U;
        return stun_long_term_key(algorithm, username, text(kRealm), text(alice ? "wonderland" : "builder"), key) ==
               StunTextError::None;
    }

    bool key_by_userhash(ConstSpan<u8>, u16, StunKey&, u32&) const noexcept override { return false; }
};

const Users kUsers;

const Endpoint kClient[kClients] = {
    {IpAddress::v4(198U, 51U, 100U, 7U), 40000U},
    {IpAddress::v4(198U, 51U, 100U, 7U), 40001U},
    {IpAddress::v4(198U, 51U, 100U, 8U), 40000U},
};
constexpr const char* kName[kClients] = {"alice", "alice", "bob"};
constexpr const char* kPassword[kClients] = {"wonderland", "wonderland", "builder"};
constexpr u8 kV6Peer[16] = {0x20U, 0x01U, 0x0DU, 0xB8U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0x99U};
const Endpoint kPeer[kPeers] = {
    {IpAddress::v4(203U, 0U, 113U, 10U), 5000U},
    {IpAddress::v4(203U, 0U, 113U, 20U), 6000U},
    {IpAddress::v6(kV6Peer), 7000U},
    {IpAddress::v4(10U, 0U, 0U, 1U), 1U}, // refused by the policy
};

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

// Relays: ids from 1, each opened and closed once, refusing to open on demand.
class Relays final : public TurnRelays
{
public:
    bool open(AddressFamily family, TurnPorts ports, TurnRelay& out, TurnRelay& pair) noexcept override
    {
        const usize wanted = (ports == TurnPorts::EvenPair) ? 2U : 1U;
        if (refuse || count + wanted > kMaxRelays)
        {
            return false;
        }
        next_port = static_cast<u16>(next_port + (((ports != TurnPorts::Any) && (next_port & 1U) != 0U) ? 1U : 0U));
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

    // The relay a success response names.
    [[nodiscard]] u32 id_of(const Endpoint& endpoint) const
    {
        for (usize index = 0U; index < count; ++index)
        {
            if (endpoints[index] == endpoint)
            {
                return static_cast<u32>(index + 1U);
            }
        }
        return 0U;
    }

    Endpoint endpoints[kMaxRelays];
    bool open_now[kMaxRelays] = {};
    usize count = 0U;
    usize closed = 0U;
    u16 next_port = 49152U;
    bool refuse = false;

private:
    void take(AddressFamily family, TurnRelay& relay)
    {
        relay.id = static_cast<u32>(count + 1U);
        relay.endpoint.address =
            (family == AddressFamily::V4) ? IpAddress::v4(192U, 0U, 2U, 1U) : IpAddress::v6(kV6Peer);
        relay.endpoint.address.bytes[(family == AddressFamily::V4) ? 3U : 15U] = 1U;
        relay.endpoint.port = next_port++;
        endpoints[count] = relay.endpoint;
        open_now[count] = true;
        ++count;
    }
};

// What a client knows of its allocation from the success responses it authenticated.
struct Model
{
    u32 relay[2] = {};  // per family; 0 for none
    u64 expiry_ns = 0U; // the allocation's, both families refreshed together unless one is named
    u64 family_expiry[2] = {};
    IpAddress permitted[8];
    u32 permitted_family[8] = {};
    u64 permitted_expiry[8] = {};
    u16 channels[4] = {};
    u64 channel_expiry[4] = {};

    [[nodiscard]] bool live(u32 family, u64 now) const { return relay[family] != 0U && family_expiry[family] > now; }

    [[nodiscard]] bool permits(u32 family, const IpAddress& address, u64 now) const
    {
        for (usize index = 0U; index < 8U; ++index)
        {
            if (permitted_family[index] == family && permitted_expiry[index] > now && permitted[index] == address)
            {
                return true;
            }
        }
        return false;
    }

    void permit(u32 family, const IpAddress& address, u64 now)
    {
        usize free_entry = 8U;
        for (usize index = 0U; index < 8U; ++index)
        {
            if (permitted_expiry[index] > now && permitted_family[index] == family && permitted[index] == address)
            {
                free_entry = index;
                break;
            }
            free_entry = (free_entry == 8U && permitted_expiry[index] <= now) ? index : free_entry;
        }
        CRD_FUZZ_REQUIRE(free_entry < 8U); // two families of two permissions each
        permitted[free_entry] = address;
        permitted_family[free_entry] = family;
        permitted_expiry[free_entry] = now + (kTurnPermissionLifetimeS * kSecond);
    }

    void bind(u16 number, u64 now)
    {
        usize free_entry = 4U;
        for (usize index = 0U; index < 4U; ++index)
        {
            free_entry = (channels[index] == number && channel_expiry[index] > now) ? index : free_entry;
        }
        for (usize index = 0U; index < 4U && free_entry == 4U; ++index)
        {
            free_entry = (channel_expiry[index] <= now) ? index : 4U;
        }
        CRD_FUZZ_REQUIRE(free_entry < 4U);
        channels[free_entry] = number;
        channel_expiry[free_entry] = now + (kTurnChannelLifetimeS * kSecond);
    }

    [[nodiscard]] bool bound(u16 number, u64 now) const
    {
        for (usize index = 0U; index < 4U; ++index)
        {
            if (channels[index] == number && channel_expiry[index] > now)
            {
                return true;
            }
        }
        return false;
    }

    void drop_family(u32 family)
    {
        relay[family] = 0U;
        family_expiry[family] = 0U;
        for (usize index = 0U; index < 8U; ++index)
        {
            permitted_expiry[index] = (permitted_family[index] == family) ? 0U : permitted_expiry[index];
        }
    }
};

class Output final : public TurnServerOutput
{
public:
    void to_client(u16 listener, const Endpoint& client, ConstSpan<u8> bytes, Ecn) noexcept override
    {
        CRD_FUZZ_REQUIRE(listener == 0U && bytes.size() <= kStunMaxBytes);
        usize which = kClients;
        for (usize index = 0U; index < kClients; ++index)
        {
            which = (kClient[index] == client) ? index : which;
        }
        CRD_FUZZ_REQUIRE(which < kClients);
        const Model& model = models[which];
        TurnChannelData channel;
        if (turn_read_channel_data(bytes, channel))
        {
            CRD_FUZZ_REQUIRE(model.bound(channel.channel, now));
            return;
        }
        StunMessage message;
        CRD_FUZZ_REQUIRE(message.parse(bytes) == StunRefusal::None);
        if (message.klass() == StunClass::Indication)
        {
            // A Data indication: from a peer this client's allocation permits, on a family it holds.
            StunAttribute attribute;
            Endpoint peer;
            CRD_FUZZ_REQUIRE(message.method() == kStunMethodData &&
                             message.find(kStunAttributeXorPeerAddress, attribute) &&
                             stun_read_address(message, attribute, true, peer));
            const u32 family = (peer.address.family == AddressFamily::V4) ? 0U : 1U;
            CRD_FUZZ_REQUIRE(model.live(family, now) && model.permits(family, peer.address, now));
            // It carries DATA or ICMP. An ICMP error is one section 11.5 relays for the peer's family (ICMPv4's
            // types 3 and 11, ICMPv6's 1 to 3), its data the hop's MTU for Packet Too Big alone (section 18.13).
            TurnIcmp icmp;
            const bool data = message.find(kStunAttributeData, attribute);
            const bool error = message.find(kStunAttributeIcmp, attribute) && turn_read_icmp(attribute, icmp);
            CRD_FUZZ_REQUIRE(data != error);
            if (error)
            {
                const bool v4 = family == 0U;
                const bool mtu = v4 ? (icmp.type == 3U && icmp.code == 4U) : icmp.type == 2U;
                CRD_FUZZ_REQUIRE(v4 ? (icmp.type == 3U || icmp.type == 11U) : (icmp.type >= 1U && icmp.type <= 3U));
                CRD_FUZZ_REQUIRE(icmp.data == (mtu ? 1280U : 0U));
            }
            return;
        }
        CRD_FUZZ_REQUIRE(message.klass() == StunClass::Success || message.klass() == StunClass::Error);
        CRD_FUZZ_REQUIRE(response_size == 0U); // one response per request
        std::memcpy(response, bytes.data(), bytes.size());
        response_size = bytes.size();
        response_to = which;
    }

    void to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8>, Ecn, bool dont_fragment) noexcept override
    {
        CRD_FUZZ_REQUIRE(relay >= 1U && relay <= relays->count && relays->open_now[relay - 1U]);
        CRD_FUZZ_REQUIRE(peer.port != 0U && turn_peer_allowed(TurnPeerPolicy{}, peer.address));
        // DF exactly where a Send asked it of a server that understands it, in IPv4-to-IPv4 relaying alone (RFC 8656
        // sections 13 and 14): every client here is IPv4, and ChannelData never asks it.
        CRD_FUZZ_REQUIRE(dont_fragment == (asked_df && peer.address.family == AddressFamily::V4));
        const u32 family = (peer.address.family == AddressFamily::V4) ? 0U : 1U;
        bool permitted = false;
        for (const Model& model : models)
        {
            permitted = permitted || (model.relay[family] == relay && model.live(family, now) &&
                                      model.permits(family, peer.address, now));
        }
        CRD_FUZZ_REQUIRE(permitted);
    }

    void on_ended(u32 user, const TurnUsage& usage) noexcept override
    {
        CRD_FUZZ_REQUIRE((user == 1U || user == 2U) && usage.ended_ns >= usage.started_ns);
        ++ends;
    }

    Model models[kClients];
    const Relays* relays = nullptr;
    u64 now = 0U;
    u8 response[kStunMaxBytes] = {};
    usize response_size = 0U;
    usize response_to = kClients;
    usize ends = 0U;
    bool asked_df = false; // the Send being served carries DONT-FRAGMENT, and the server understands it
};

// The last reservation token any client was given: any client may take it.
struct Token
{
    u8 bytes[kTurnTokenBytes] = {};
    bool held = false;
};

// Applies what an authenticated success response teaches the client's model.
void learn(Model& model, Token& token, const Relays& relays, u16 method, const StunMessage& response,
           const StunMessage& request, u64 now)
{
    StunAttribute attribute;
    u32 lifetime = 0U;
    const bool timed = response.find(kStunAttributeLifetime, attribute) && turn_read_lifetime(attribute, lifetime);
    if (method == kStunMethodAllocate)
    {
        CRD_FUZZ_REQUIRE(timed && lifetime >= kTurnDefaultLifetimeS && lifetime <= kTurnMaxLifetimeS);
        model = Model{};
        usize at = 0U;
        while (response.next(at, attribute))
        {
            Endpoint relayed;
            if (attribute.type == kStunAttributeXorRelayedAddress &&
                stun_read_address(response, attribute, true, relayed))
            {
                const u32 family = (relayed.address.family == AddressFamily::V4) ? 0U : 1U;
                CRD_FUZZ_REQUIRE(model.relay[family] == 0U);
                model.relay[family] = relays.id_of(relayed);
                CRD_FUZZ_REQUIRE(model.relay[family] != 0U && relays.open_now[model.relay[family] - 1U]);
                model.family_expiry[family] = now + (u64{lifetime} * kSecond);
            }
        }
        CRD_FUZZ_REQUIRE(model.relay[0] != 0U || model.relay[1] != 0U);
        if (response.find(kStunAttributeReservationToken, attribute))
        {
            CRD_FUZZ_REQUIRE(attribute.value.size() == kTurnTokenBytes);
            std::memcpy(token.bytes, attribute.value.data(), kTurnTokenBytes);
            token.held = true;
        }
        return;
    }
    if (method == kStunMethodRefresh)
    {
        CRD_FUZZ_REQUIRE(timed);
        u8 named = 0U;
        const bool one =
            request.find(kStunAttributeRequestedAddressFamily, attribute) && turn_read_family(attribute, named);
        for (u32 family = 0U; family < 2U; ++family)
        {
            if ((one && named != turn_family((family == 0U) ? AddressFamily::V4 : AddressFamily::V6)) ||
                !model.live(family, now))
            {
                continue;
            }
            if (lifetime == 0U)
            {
                model.drop_family(family);
            }
            else
            {
                model.family_expiry[family] = now + (u64{lifetime} * kSecond);
            }
        }
        return;
    }
    // CreatePermission installs every XOR-PEER-ADDRESS; ChannelBind the first.
    usize at = 0U;
    bool more = true;
    while (more && request.next(at, attribute))
    {
        Endpoint peer;
        if (attribute.type == kStunAttributeXorPeerAddress && stun_read_address(request, attribute, true, peer))
        {
            model.permit((peer.address.family == AddressFamily::V4) ? 0U : 1U, peer.address, now);
            more = method == kStunMethodCreatepermission;
        }
    }
    u16 number = 0U;
    if (method == kStunMethodChannelbind && request.find(kStunAttributeChannelNumber, attribute) &&
        turn_read_channel_number(attribute, number))
    {
        model.bind(number, now);
    }
}

struct Run
{
    Relays relays;
    Output output;
    StunClientConfig configs[kClients];
    StunClient* clients[kClients] = {};
    TurnServer* server = nullptr;
    Token token;
    u64 now = 1000U * kSecond;

    void step()
    {
        output.now = now;
        const u64 due = server->on_timers(now);
        CRD_FUZZ_REQUIRE(due == kNeverNs || due > now);
    }

    // A forged datagram: at most a small response to itself, never a TURN success.
    void forged(usize client, ConstSpan<u8> datagram)
    {
        output.response_size = 0U;
        server->on_client(0U, kClient[client], datagram, Ecn::NotEct, now);
        if (output.response_size == 0U)
        {
            return;
        }
        CRD_FUZZ_REQUIRE(output.response_size <= kUnauthenticatedBytes && output.response_to == client);
        StunMessage request;
        StunMessage response;
        CRD_FUZZ_REQUIRE(request.parse(datagram) == StunRefusal::None && request.klass() == StunClass::Request);
        CRD_FUZZ_REQUIRE(response.parse(ConstSpan<u8>(output.response, output.response_size)) == StunRefusal::None);
        CRD_FUZZ_REQUIRE(response.id() == request.id() && response.method() == request.method());
        CRD_FUZZ_REQUIRE(response.klass() == StunClass::Error || request.method() == kStunMethodBinding);
    }

    // Bytes of `client`'s stream: each whole message framed off it is a forged datagram; a prefix of one frames as
    // Partial (needing at most the whole) or as the whole; what frames nothing closes the connection.
    void streamed(usize client, ConstSpan<u8> stream)
    {
        usize at = 0U;
        for (;;)
        {
            const ConstSpan<u8> rest = stream.subspan(at);
            const TurnFrame frame = turn_frame(rest);
            if (frame.kind == TurnFrameKind::Partial)
            {
                CRD_FUZZ_REQUIRE(frame.bytes > rest.size() && frame.bytes <= kStunMaxBytes + 4U);
                return;
            }
            if (frame.kind == TurnFrameKind::Invalid)
            {
                CRD_FUZZ_REQUIRE(frame.bytes == 0U);
                closed(client);
                return;
            }
            CRD_FUZZ_REQUIRE(frame.bytes != 0U && frame.bytes <= rest.size() && frame.bytes % 4U == 0U);
            const ConstSpan<u8> message = rest.first(frame.bytes);
            for (usize size = 0U; size < frame.bytes; ++size)
            {
                const TurnFrame part = turn_frame(message.first(size));
                CRD_FUZZ_REQUIRE(part.kind == TurnFrameKind::Partial && part.bytes > size &&
                                 part.bytes <= frame.bytes);
            }
            if (frame.kind == TurnFrameKind::ChannelData)
            {
                TurnChannelData data;
                CRD_FUZZ_REQUIRE(turn_read_channel_data(message, data) &&
                                 turn_stream_bytes(kTurnChannelHeaderBytes + data.data.size()) == frame.bytes);
                output.response_size = 0U;
                server->on_client(0U, kClient[client], message, Ecn::NotEct, now);
                CRD_FUZZ_REQUIRE(output.response_size == 0U);
            }
            else
            {
                static constexpr u8 kCookie[4] = {0x21U, 0x12U, 0xA4U, 0x42U};
                CRD_FUZZ_REQUIRE(frame.bytes == kStunHeaderBytes + ((usize{message[2]} << 8U) | message[3]) &&
                                 message[0] < 0x40U && std::memcmp(message.data() + 4U, kCookie, 4U) == 0);
                forged(client, message);
            }
            at += frame.bytes;
        }
    }

    // `client`'s connection closes: its allocation ends, every relay it held closed.
    void closed(usize client)
    {
        const u32 live = server->allocations();
        const u64 ends = server->counters().ended;
        const u64 closes = server->counters().closed;
        Model& model = output.models[client];
        server->on_closed(0U, kClient[client], now);
        const u64 ended = server->counters().ended - ends;
        CRD_FUZZ_REQUIRE(ended <= 1U && server->counters().closed - closes == ended &&
                         server->allocations() + ended == live);
        for (u32 family = 0U; family < 2U; ++family)
        {
            CRD_FUZZ_REQUIRE(model.relay[family] == 0U || !relays.open_now[model.relay[family] - 1U]);
        }
        model = Model{};
    }

    void request(usize client, Input& input)
    {
        static constexpr u16 kMethods[] = {kStunMethodAllocate, kStunMethodRefresh, kStunMethodCreatepermission,
                                           kStunMethodChannelbind};
        const u16 method = kMethods[input.byte() % 4U];
        const u8 flags = input.byte();
        const u8 choice = input.byte();
        Model& model = output.models[client];
        StunAttempt attempt;
        for (u32 round = 0U; round < StunAttempt::kMaxChallenges + StunAttempt::kMaxServerErrors + 1U; ++round)
        {
            StunId id;
            CRD_FUZZ_REQUIRE(stun_new_id(id));
            u8 bytes[512] = {};
            StunWriter writer(bytes, method, StunClass::Request, id);
            write(writer, method, flags, choice);
            CRD_FUZZ_REQUIRE(clients[client]->seal(writer, attempt));
            StunTransaction transaction;
            transaction.start(id, method, false, 500'000'000U, StunTimers{}, now);
            StunMessage sent;
            CRD_FUZZ_REQUIRE(sent.parse(writer.bytes()) == StunRefusal::None);
            output.response_size = 0U;
            server->on_client(0U, kClient[client], writer.bytes(), Ecn::NotEct, now);
            CRD_FUZZ_REQUIRE(output.response_size != 0U && output.response_to == client);
            StunMessage response;
            CRD_FUZZ_REQUIRE(response.parse(ConstSpan<u8>(output.response, output.response_size)) == StunRefusal::None);
            const StunReply reply = clients[client]->on_response(attempt, transaction, response, now);
            CRD_FUZZ_REQUIRE(reply.kind != StunReplyKind::Ignored && reply.kind != StunReplyKind::Discarded);
            if (reply.kind == StunReplyKind::Accepted)
            {
                learn(model, token, relays, method, response, sent, now);
            }
            if (reply.kind != StunReplyKind::Retry || reply.error == kStunErrorInsufficientCapacity)
            {
                return;
            }
        }
        CRD_FUZZ_REQUIRE(false); // a request ends within the attempt's limits
    }

    // A request's own attributes, chosen by `flags` and `choice`.
    void write(StunWriter& writer, u16 method, u8 flags, u8 choice) const
    {
        if (method == kStunMethodAllocate && (flags & 0x01U) == 0U)
        {
            static_cast<void>(turn_add_transport(writer, ((flags & 0x02U) != 0U) ? u8{6U} : kTurnProtocolUdp));
        }
        if ((flags & 0x04U) != 0U)
        {
            static_cast<void>(turn_add_lifetime(writer, static_cast<u32>(choice) * 30U));
        }
        if ((flags & 0x08U) != 0U)
        {
            static_cast<void>(turn_add_family(writer, kStunAttributeRequestedAddressFamily, (choice & 3U)));
        }
        if ((flags & 0x10U) != 0U)
        {
            static_cast<void>(turn_add_family(writer, kStunAttributeAdditionalAddressFamily, (choice >> 2U) & 3U));
        }
        if ((flags & 0x20U) != 0U)
        {
            static_cast<void>(turn_add_even_port(writer, (choice & 0x80U) != 0U));
        }
        if ((flags & 0x40U) != 0U && token.held)
        {
            static_cast<void>(writer.add(kStunAttributeReservationToken, token.bytes));
        }
        if ((flags & 0x80U) != 0U)
        {
            static_cast<void>(writer.add((choice & 1U) != 0U ? kStunAttributeDontFragment : u16{0x0010U}, {}));
        }
        if (method == kStunMethodCreatepermission || method == kStunMethodChannelbind)
        {
            for (usize peer = 0U; peer < kPeers; ++peer)
            {
                if ((choice & (1U << peer)) != 0U)
                {
                    static_cast<void>(writer.add_address(kStunAttributeXorPeerAddress, kPeer[peer], true));
                }
            }
        }
        if (method == kStunMethodChannelbind)
        {
            const u16 number = ((choice & 0x40U) != 0U) ? u16{0x5000U} : static_cast<u16>(0x4000U + (flags & 3U));
            static_cast<void>(turn_add_channel_number(writer, number));
        }
    }
};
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
    run.output.relays = &run.relays;
    TurnServerConfig config;
    config.auth.realm = text(kRealm);
    config.auth.users = &kUsers;
    config.allocations = 3U;
    config.user_allocations = 2U;
    config.permissions = 2U;
    config.channels = 2U;
    config.reservations = 2U;
    config.software = text("cerid-turn fuzz");
    config.fingerprint = (control & 1U) != 0U;
    config.dont_fragment = (control & 2U) != 0U;
    config.user_bytes_per_second = ((control & 4U) != 0U) ? 4000U : 0U;
    config.ipv6 = (control & 8U) == 0U;
    {
        TurnServer server(allocator, config, run.relays, run.output);
        CRD_FUZZ_REQUIRE(server.ready());
        run.server = &server;
        StunClient a(StunClientConfig{});
        StunClient b(StunClientConfig{});
        StunClient c(StunClientConfig{});
        StunClient* clients[kClients] = {&a, &b, &c};
        for (usize index = 0U; index < kClients; ++index)
        {
            run.configs[index].mechanism = StunMechanism::LongTerm;
            run.configs[index].username = text(kName[index]);
            run.configs[index].password = text(kPassword[index]);
            run.configs[index].understood = turn_understood(true);
            clients[index]->reset(run.configs[index]);
            run.clients[index] = clients[index];
        }
        u32 operations = 0U;
        while (input.more() && operations++ < 256U)
        {
            const u8 op = input.byte();
            const usize client = (op >> 3U) % kClients;
            run.output.now = run.now;
            switch (op & 7U)
            {
                case 0U:
                {
                    const usize length = input.byte();
                    if ((op & 0x80U) != 0U)
                    {
                        run.streamed(client, input.bytes(length));
                    }
                    else
                    {
                        run.forged(client, input.bytes(length));
                    }
                    break;
                }
                case 1U:
                    run.request(client, input);
                    break;
                case 2U:
                {
                    const usize peer = input.byte() % kPeers;
                    u8 bytes[512] = {};
                    StunId id;
                    CRD_FUZZ_REQUIRE(stun_new_id(id));
                    StunWriter writer(bytes, kStunMethodSend, StunClass::Indication, id);
                    static_cast<void>(writer.add_address(kStunAttributeXorPeerAddress, kPeer[peer], true));
                    static_cast<void>(writer.add(kStunAttributeData, input.bytes(input.byte() % 64U)));
                    if ((op & 0x80U) != 0U)
                    {
                        static_cast<void>(writer.add(kStunAttributeDontFragment, {}));
                    }
                    run.output.asked_df = (op & 0x80U) != 0U && config.dont_fragment;
                    server.on_client(0U, kClient[client], writer.bytes(), Ecn::Ect0, run.now);
                    run.output.asked_df = false;
                    break;
                }
                case 3U:
                {
                    u8 bytes[256] = {};
                    const u16 number = static_cast<u16>(0x4000U + (input.byte() % 4U));
                    const usize length = turn_write_channel_data(number, input.bytes(input.byte() % 64U), bytes);
                    server.on_client(0U, kClient[client], ConstSpan<u8>(bytes, length), Ecn::Ect1, run.now);
                    break;
                }
                case 4U:
                {
                    const u8 which = input.byte();
                    const u32 relay = static_cast<u32>(which % (run.relays.count + 2U));
                    Endpoint peer = kPeer[(which >> 4U) % kPeers];
                    peer.port = static_cast<u16>(peer.port + (input.byte() % 2U));
                    server.on_peer(relay, peer, input.bytes(input.byte() % 64U), Ecn::Ce, run.now);
                    break;
                }
                case 5U:
                {
                    const u8 which = input.byte();
                    TurnIcmp icmp;
                    icmp.type = input.byte() % 12U;
                    icmp.code = input.byte() % 6U;
                    icmp.data = 1280U;
                    const u32 relay = static_cast<u32>(which % (run.relays.count + 2U));
                    server.on_icmp(relay, kPeer[(which >> 4U) % kPeers], icmp, run.now);
                    break;
                }
                case 6U:
                {
                    const u8 step = input.byte();
                    run.now += ((step & 0x80U) != 0U) ? u64{step & 0x7FU} * 10U * kSecond : u64{step} * 100'000'000U;
                    run.step();
                    break;
                }
                default:
                    if ((op & 0x80U) != 0U)
                    {
                        run.closed(client);
                    }
                    else
                    {
                        run.relays.refuse = !run.relays.refuse;
                    }
                    break;
            }
            CRD_FUZZ_REQUIRE(server.allocations() <= config.allocations);
        }
        run.server = nullptr;
    }
    // Every relay the server opened, it closed.
    CRD_FUZZ_REQUIRE(run.relays.closed == run.relays.count);
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    struct Seed
    {
        const char* name;
        u8 bytes[64];
        usize size;
    };
    // Programs (control byte first; each operation's bytes as LLVMFuzzerTestOneInput reads them).
    const Seed seeds[] = {
        // Allocate; permit peer 0; Send to it; its datagram back on relay 1.
        {"relay-both-ways",
         {0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x01U, 0x02U, 0x00U, 0x01U, 0x02U, 0x00U, 0x04U,
          0xAAU, 0xBBU, 0xCCU, 0xDDU, 0x04U, 0x01U, 0x00U, 0x03U, 0x11U, 0x22U, 0x33U},
         23U},
        // relay-both-ways, then ICMP errors about peer 0's datagrams: Source Quench (section 11.5 relays none), Time
        // Exceeded, host unreachable and fragmentation needed (data 1280, the only one carrying it).
        {"icmp-errors",
         {0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x01U, 0x02U, 0x00U, 0x01U, 0x02U, 0x00U, 0x04U, 0xAAU,
          0xBBU, 0xCCU, 0xDDU, 0x04U, 0x01U, 0x00U, 0x03U, 0x11U, 0x22U, 0x33U, 0x05U, 0x01U, 0x04U,
          0x00U, 0x05U, 0x01U, 0x0BU, 0x00U, 0x05U, 0x01U, 0x03U, 0x01U, 0x05U, 0x01U, 0x03U, 0x04U},
         39U},
        // A dual allocation (FINGERPRINT on); channel 0x4001 to peer 0; ChannelData out; peer 0 back; an ICMP error.
        {"dual-channel",
         {0x01U, 0x01U, 0x00U, 0x10U, 0x08U, 0x01U, 0x03U, 0x01U, 0x05U, 0x03U, 0x01U, 0x02U,
          0x09U, 0x09U, 0x04U, 0x01U, 0x00U, 0x02U, 0x07U, 0x07U, 0x05U, 0x01U, 0x03U, 0x04U},
         24U},
        // EVEN-PORT with R; the second client takes the token; the clock passes the reservation and the allocation.
        {"even-port-token",
         {0x00U, 0x01U, 0x00U, 0x20U, 0x80U, 0x09U, 0x00U, 0x40U, 0x00U, 0x06U, 0x84U, 0x06U, 0xFFU},
         13U},
        // A permission outlived (DF understood), then the allocation, then a delete answered 437.
        {"expiry",
         {0x02U, 0x01U, 0x00U, 0x04U, 0x00U, 0x01U, 0x02U, 0x00U, 0x01U, 0x06U, 0x9EU,
          0x02U, 0x00U, 0x02U, 0x01U, 0x02U, 0x06U, 0xBCU, 0x01U, 0x01U, 0x04U, 0x00U},
         22U},
        // DONT-FRAGMENT understood: a dual allocation, a permission for the IPv6 peer, a Send to it asking DF, which
        // section 13 ignores in IPv6 relaying (the oracle in to_peer), then a Send to peer 0 asking DF, which it keeps.
        {"dual-df-v6",
         {0x02U, 0x01U, 0x00U, 0x10U, 0x08U, 0x01U, 0x02U, 0x00U, 0x05U, 0x92U, 0x02U,
          0x04U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0x92U, 0x00U, 0x02U, 0x11U, 0x22U},
         21U},
        // An allocation and a permission, then its client's connection closes: peer 0's datagram on relay 1 reaches
        // no one, and the 5-tuple allocates again.
        {"stream-close",
         {0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x01U, 0x02U, 0x00U, 0x01U, 0x97U, 0x04U,
          0x01U, 0x00U, 0x03U, 0x11U, 0x22U, 0x33U, 0x01U, 0x00U, 0x00U, 0x00U},
         21U},
        // A client's stream: ChannelData padded to eight bytes, a Binding request, then a header of the reserved range
        // (whole, with STUN's cookie), which closes the connection at its first byte.
        {"stream-frames",
         {0x00U, 0x80U, 0x30U, 0x40U, 0x00U, 0x00U, 0x03U, 0xAAU, 0xBBU, 0xCCU, 0x00U, 0x00U, 0x01U, 0x00U,
          0x00U, 0x21U, 0x12U, 0xA4U, 0x42U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U,
          0x0AU, 0x0BU, 0x0CU, 0x50U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U, 0x01U, 0x02U, 0x03U,
          0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU},
         51U},
        // Two streams, each a whole header and more that frames nothing: a STUN length of 6 (no whole of fours), then
        // another cookie.
        {"stream-refused",
         {0x00U, 0x80U, 0x1CU, 0x00U, 0x01U, 0x00U, 0x06U, 0x21U, 0x12U, 0xA4U, 0x42U, 0x01U, 0x02U, 0x03U,
          0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
          0x00U, 0x00U, 0x00U, 0x80U, 0x14U, 0x00U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x43U, 0x01U,
          0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU},
         53U},
        // A forged Allocate (401), relays refusing, an Allocate answered 508.
        {"forged",
         {0x00U, 0x00U, 0x14U, 0x00U, 0x03U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U, 0x01U, 0x02U, 0x03U,
          0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x07U, 0x01U, 0x00U, 0x00U, 0x00U},
         28U},
    };
    for (const Seed& seed : seeds)
    {
        sink.add(seed.name, seed.bytes, seed.size);
    }
}
