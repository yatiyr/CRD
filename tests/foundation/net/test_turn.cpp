// crd-net -- TURN (NET-REACH; docs/design/network-foundation.md#turn): the long-term mechanism's server (RFC 8489
// section 9.2.4) against the STUN client and crafted requests, TURN's wire (ChannelData and the typed attributes), the
// peer policy, and the server (RFC 8656 sections 5 to 12) driven by long-term clients: allocations single and dual,
// retransmissions, every Allocate check in order, reservations, lifetimes, refreshes and deletion, permissions, Send
// and Data, channels both ways, ICMP, the user's rate, quotas, capacity, expiry and accounting.

#include <crd/crypto/provider.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/net/turn.hpp>

#include <catch2/catch_test_macros.hpp>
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

ConstSpan<u8> text(const char* value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

bool same(ConstSpan<u8> a, ConstSpan<u8> b)
{
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
}

constexpr const char* kRealm = "relay.example";

// Two users, their keys made from their passwords at each lookup as a server would read stored keys.
class Users final : public StunLongTermUsers
{
public:
    bool key(ConstSpan<u8> username, u16 algorithm, StunKey& key, u32& user) const noexcept override
    {
        for (u32 index = 0U; index < 2U; ++index)
        {
            if (same(username, text(kNames[index])))
            {
                user = index + 1U;
                return stun_long_term_key(algorithm, username, text(kRealm), text(kPasswords[index]), key) ==
                       StunTextError::None;
            }
        }
        return false;
    }

    bool key_by_userhash(ConstSpan<u8> userhash, u16 algorithm, StunKey& key, u32& user) const noexcept override
    {
        for (u32 index = 0U; index < 2U; ++index)
        {
            u8 hash[kStunUserhashBytes] = {};
            if (stun_userhash(text(kNames[index]), text(kRealm), hash) == StunTextError::None &&
                same(userhash, ConstSpan<u8>(hash, kStunUserhashBytes)))
            {
                return this->key(text(kNames[index]), algorithm, key, user);
            }
        }
        return false;
    }

    static constexpr const char* kNames[2] = {"alice", "bob"};
    static constexpr const char* kPasswords[2] = {"wonderland", "builder"};
};

const Users kUsers;

StunLongTermConfig auth_config(bool anonymity = false, ConstSpan<u16> algorithms = {})
{
    StunLongTermConfig config;
    config.realm = text(kRealm);
    config.users = &kUsers;
    config.algorithms = algorithms;
    config.anonymity = anonymity;
    return config;
}

const Endpoint kClientA{IpAddress::v4(198U, 51U, 100U, 7U), 40000U};
const Endpoint kClientB{IpAddress::v4(198U, 51U, 100U, 8U), 40001U};
const Endpoint kPeer1{IpAddress::v4(203U, 0U, 113U, 10U), 5000U};
const Endpoint kPeer2{IpAddress::v4(203U, 0U, 113U, 20U), 6000U};
const u8 kV6Peer[16] = {0x20U, 0x01U, 0x0DU, 0xB8U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0x99U};
const Endpoint kPeer6{IpAddress::v6(kV6Peer), 7000U};

// A request written by hand: its method, the long-term attributes a test chooses, integrity and its bytes.
struct Crafted
{
    u8 bytes[1024] = {};
    usize size = 0U;
    StunMessage message;

    template <typename Fill> Crafted(u16 method, Fill fill)
    {
        StunId id;
        REQUIRE(stun_new_id(id));
        StunWriter writer(bytes, method, StunClass::Request, id);
        fill(writer);
        REQUIRE(writer.ok());
        size = writer.bytes().size();
        REQUIRE(message.parse(ConstSpan<u8>(bytes, size)) == StunRefusal::None);
    }

    [[nodiscard]] ConstSpan<u8> span() const { return ConstSpan<u8>(bytes, size); }
};

// The challenge a server gives `source` now: its nonce, the list and the realm, read from a 401.
struct Challenge
{
    u8 nonce[kStunServerNonceBytes] = {};
    u8 list[16] = {};
    usize list_size = 0U;

    Challenge(const StunLongTermServer& server, const Endpoint& source, u64 now_ns)
    {
        u8 bytes[512] = {};
        StunId id;
        REQUIRE(stun_new_id(id));
        StunWriter writer(bytes, kStunMethodAllocate, StunClass::Error, id);
        REQUIRE(writer.add_error_code(401U, stun_reason_phrase(401U)));
        REQUIRE(server.challenge(writer, source, now_ns));
        StunMessage message;
        REQUIRE(message.parse(writer.bytes()) == StunRefusal::None);
        StunAttribute attribute;
        REQUIRE(message.find(kStunAttributeNonce, attribute));
        REQUIRE(attribute.value.size() == kStunServerNonceBytes);
        std::memcpy(nonce, attribute.value.data(), kStunServerNonceBytes);
        REQUIRE(message.find(kStunAttributePasswordAlgorithms, attribute));
        std::memcpy(list, attribute.value.data(), attribute.value.size());
        list_size = attribute.value.size();
        REQUIRE(message.find(kStunAttributeRealm, attribute));
        CHECK(same(attribute.value, text(kRealm)));
    }
};

StunKey key_of(u16 algorithm, const char* user, const char* password)
{
    StunKey key;
    REQUIRE(stun_long_term_key(algorithm, text(user), text(kRealm), text(password), key) == StunTextError::None);
    return key;
}

void add_chosen(StunWriter& writer, u16 algorithm)
{
    u8 value[4] = {static_cast<u8>(algorithm >> 8U), static_cast<u8>(algorithm), 0U, 0U};
    REQUIRE(writer.add(kStunAttributePasswordAlgorithm, value));
}
} // namespace

TEST_CASE("STUN long-term server: section 9.2.4's checks in their order", "[net][stun][turn][net-reach]")
{
    const StunLongTermServer server(auth_config());
    REQUIRE(server.ready());
    StunLongTermVerdict verdict;
    const u64 now = 100U * kSecond;
    const Challenge challenge(server, kClientA, now);
    const ConstSpan<u8> nonce(challenge.nonce, kStunServerNonceBytes);
    const ConstSpan<u8> list(challenge.list, challenge.list_size);
    const StunKey sha256 = key_of(kStunPasswordSha256, "alice", "wonderland");
    const StunKey md5 = key_of(kStunPasswordMd5, "alice", "wonderland");

    // The nonce: the cookie promising the password algorithms, the list SHA-256 then MD5.
    u32 features = 0U;
    CHECK((stun_nonce_features(nonce, features) && features == kStunFeaturePasswordAlgorithms));
    const u8 offered[8] = {0U, 2U, 0U, 0U, 0U, 1U, 0U, 0U};
    CHECK(same(list, offered));

    // A well-formed request under SHA-256, then with each piece changed.
    const auto request = [&](const char* user, ConstSpan<u8> realm, ConstSpan<u8> sent_nonce, ConstSpan<u8> sent_list,
                             u16 algorithm, const StunKey& key, StunIntegrity integrity)
    {
        return Crafted(kStunMethodAllocate,
                       [&](StunWriter& writer)
                       {
                           if (user != nullptr)
                           {
                               REQUIRE(writer.add_text(kStunAttributeUsername, text(user)));
                           }
                           if (!realm.empty())
                           {
                               REQUIRE(writer.add_text(kStunAttributeRealm, realm));
                           }
                           if (!sent_nonce.empty())
                           {
                               REQUIRE(writer.add(kStunAttributeNonce, sent_nonce));
                           }
                           if (!sent_list.empty())
                           {
                               REQUIRE(writer.add(kStunAttributePasswordAlgorithms, sent_list));
                           }
                           if (algorithm != 0U)
                           {
                               add_chosen(writer, algorithm);
                           }
                           if (integrity == StunIntegrity::Sha1 || integrity == StunIntegrity::Both)
                           {
                               REQUIRE(writer.add_integrity_sha1(key.span()));
                           }
                           if (integrity == StunIntegrity::Sha256 || integrity == StunIntegrity::Both)
                           {
                               REQUIRE(writer.add_integrity_sha256(key.span()));
                           }
                       });
    };
    const ConstSpan<u8> realm = text(kRealm);
    const Crafted good = request("alice", realm, nonce, list, kStunPasswordSha256, sha256, StunIntegrity::Sha256);
    server.judge(good.message, kClientA, now, verdict);
    CHECK((verdict.error == 0U && verdict.user == 1U && verdict.answer == StunIntegrity::Sha256));
    CHECK(same(verdict.key.span(), sha256.span()));

    // No integrity: 401.
    server.judge(request("alice", realm, nonce, list, kStunPasswordSha256, sha256, StunIntegrity::None).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 401U);
    // A missing USERNAME, REALM or NONCE: 400.
    server.judge(request(nullptr, realm, nonce, list, kStunPasswordSha256, sha256, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 400U);
    server.judge(request("alice", {}, nonce, list, kStunPasswordSha256, sha256, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 400U);
    server.judge(request("alice", realm, {}, list, kStunPasswordSha256, sha256, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 400U);
    // The algorithms under the cookie: the list without the choice, the choice without the list, a list not the one
    // sent, a choice outside it: 400.
    server.judge(request("alice", realm, nonce, list, 0U, sha256, StunIntegrity::Sha256).message, kClientA, now,
                 verdict);
    CHECK(verdict.error == 400U);
    server.judge(request("alice", realm, nonce, {}, kStunPasswordSha256, sha256, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 400U);
    const u8 reordered[8] = {0U, 1U, 0U, 0U, 0U, 2U, 0U, 0U};
    server.judge(request("alice", realm, nonce, reordered, kStunPasswordSha256, sha256, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 400U);
    server.judge(request("alice", realm, nonce, list, 7U, sha256, StunIntegrity::Sha256).message, kClientA, now,
                 verdict);
    CHECK(verdict.error == 400U);
    // Neither algorithm attribute: MD5, answered with MESSAGE-INTEGRITY (the legacy branch).
    server.judge(request("alice", realm, nonce, {}, 0U, md5, StunIntegrity::Sha1).message, kClientA, now, verdict);
    CHECK((verdict.error == 0U && verdict.answer == StunIntegrity::Sha1 && same(verdict.key.span(), md5.span())));
    // An MD5 choice from the list: SHA-256 integrity on the answer all the same.
    server.judge(request("alice", realm, nonce, list, kStunPasswordMd5, md5, StunIntegrity::Sha256).message, kClientA,
                 now, verdict);
    CHECK((verdict.error == 0U && verdict.answer == StunIntegrity::Sha256));
    // An unknown user, another realm, the wrong key: 401.
    server.judge(request("mallory", realm, nonce, list, kStunPasswordSha256, sha256, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 401U);
    server.judge(
        request("alice", text("other.example"), nonce, list, kStunPasswordSha256, sha256, StunIntegrity::Sha256)
            .message,
        kClientA, now, verdict);
    CHECK(verdict.error == 401U);
    const StunKey bob = key_of(kStunPasswordSha256, "bob", "builder");
    server.judge(request("alice", realm, nonce, list, kStunPasswordSha256, bob, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK((verdict.error == 401U && verdict.key.size == 0U));
    // The nonce last: another source's, an expired one, a changed byte: 438 (after integrity verified, so a wrong key
    // with another source's nonce is 401).
    server.judge(good.message, kClientB, now, verdict);
    CHECK(verdict.error == 438U);
    server.judge(request("alice", realm, nonce, list, kStunPasswordSha256, bob, StunIntegrity::Sha256).message,
                 kClientB, now, verdict);
    CHECK(verdict.error == 401U);
    server.judge(good.message, kClientA, now + 600U * kSecond, verdict);
    CHECK(verdict.error == 438U);
    server.judge(good.message, kClientA, now + 599U * kSecond, verdict);
    CHECK(verdict.error == 0U);
    u8 changed[kStunServerNonceBytes];
    std::memcpy(changed, challenge.nonce, kStunServerNonceBytes);
    changed[kStunServerNonceBytes - 1U] = (changed[kStunServerNonceBytes - 1U] == 'A') ? u8{'B'} : u8{'A'};
    server.judge(request("alice", realm, changed, list, kStunPasswordSha256, sha256, StunIntegrity::Sha256).message,
                 kClientA, now, verdict);
    CHECK(verdict.error == 438U);
    // Section 9.2.4: no two sources share a nonce; the same source and second do.
    const Challenge other(server, kClientB, now);
    const Challenge again(server, kClientA, now);
    CHECK(!same(nonce, ConstSpan<u8>(other.nonce, kStunServerNonceBytes)));
    CHECK(same(nonce, ConstSpan<u8>(again.nonce, kStunServerNonceBytes)));
    // A second server draws its own secret: its nonces are stale here.
    const StunLongTermServer fresh(auth_config());
    server.judge(good.message, kClientA, now, verdict);
    CHECK(verdict.error == 0U);
    fresh.judge(good.message, kClientA, now, verdict);
    CHECK(verdict.error == 438U);
}

TEST_CASE("STUN long-term server: USERHASH, offered algorithms and its configuration", "[net][stun][turn][net-reach]")
{
    const u64 now = 5U * kSecond;
    const ConstSpan<u8> realm = text(kRealm);
    u8 hash[kStunUserhashBytes] = {};
    REQUIRE(stun_userhash(text("bob"), realm, hash) == StunTextError::None);
    const StunKey bob = key_of(kStunPasswordSha256, "bob", "builder");
    const auto hashed = [&](const Challenge& challenge)
    {
        return Crafted(kStunMethodRefresh,
                       [&](StunWriter& writer)
                       {
                           REQUIRE(writer.add(kStunAttributeUserhash, hash));
                           REQUIRE(writer.add_text(kStunAttributeRealm, realm));
                           REQUIRE(writer.add(kStunAttributeNonce, challenge.nonce));
                           REQUIRE(writer.add(kStunAttributePasswordAlgorithms,
                                              ConstSpan<u8>(challenge.list, challenge.list_size)));
                           add_chosen(writer, kStunPasswordSha256);
                           REQUIRE(writer.add_integrity_sha256(bob.span()));
                       });
    };
    StunLongTermVerdict verdict;
    {
        const StunLongTermServer anonymous(auth_config(true));
        REQUIRE(anonymous.ready());
        const Challenge challenge(anonymous, kClientA, now);
        u32 features = 0U;
        CHECK((stun_nonce_features(challenge.nonce, features) &&
               features == (kStunFeaturePasswordAlgorithms | kStunFeatureUsernameAnonymity)));
        anonymous.judge(hashed(challenge).message, kClientA, now, verdict);
        CHECK((verdict.error == 0U && verdict.user == 2U));
    }
    {
        // Without anonymity a USERHASH names no user.
        const StunLongTermServer named(auth_config(false));
        const Challenge challenge(named, kClientA, now);
        named.judge(hashed(challenge).message, kClientA, now, verdict);
        CHECK(verdict.error == 401U);
    }
    {
        // A server offering SHA-256 alone refuses the legacy MD5 branch as an invalid user.
        const u16 only[] = {kStunPasswordSha256};
        const StunLongTermServer strict(auth_config(false, only));
        REQUIRE(strict.ready());
        const Challenge challenge(strict, kClientA, now);
        const u8 single[4] = {0U, 2U, 0U, 0U};
        CHECK(same(ConstSpan<u8>(challenge.list, challenge.list_size), single));
        const StunKey md5 = key_of(kStunPasswordMd5, "alice", "wonderland");
        const Crafted legacy(kStunMethodRefresh,
                             [&](StunWriter& writer)
                             {
                                 REQUIRE(writer.add_text(kStunAttributeUsername, text("alice")));
                                 REQUIRE(writer.add_text(kStunAttributeRealm, realm));
                                 REQUIRE(writer.add(kStunAttributeNonce, challenge.nonce));
                                 REQUIRE(writer.add_integrity_sha1(md5.span()));
                             });
        strict.judge(legacy.message, kClientA, now, verdict);
        CHECK(verdict.error == 401U);
    }
    // Configurations out of bounds are not ready.
    StunLongTermConfig config = auth_config();
    config.realm = {};
    CHECK(!StunLongTermServer(config).ready());
    config = auth_config();
    config.realm = text("r\xC3\xA9");
    CHECK(!StunLongTermServer(config).ready());
    config = auth_config();
    config.users = nullptr;
    CHECK(!StunLongTermServer(config).ready());
    config = auth_config();
    config.nonce_lifetime_ns = kSecond - 1U;
    CHECK(!StunLongTermServer(config).ready());
    config.nonce_lifetime_ns = kStunMaxNonceLifetimeNs + 1U;
    CHECK(!StunLongTermServer(config).ready());
    const u16 twice[] = {kStunPasswordMd5, kStunPasswordMd5};
    CHECK(!StunLongTermServer(auth_config(false, twice)).ready());
    const u16 unknown[] = {9U};
    CHECK(!StunLongTermServer(auth_config(false, unknown)).ready());
    const u16 three[] = {kStunPasswordMd5, kStunPasswordSha256, kStunPasswordMd5};
    CHECK(!StunLongTermServer(auth_config(false, three)).ready());
}

TEST_CASE("TURN: ChannelData and the typed attributes keep their forms", "[net][turn][net-reach]")
{
    u8 buffer[64] = {};
    const u8 data[5] = {1U, 2U, 3U, 4U, 5U};
    REQUIRE(turn_write_channel_data(0x4001U, data, buffer) == 9U);
    TurnChannelData read;
    REQUIRE(turn_read_channel_data(ConstSpan<u8>(buffer, 9U), read));
    CHECK((read.channel == 0x4001U && same(read.data, data)));
    // Padding to four bytes is taken over UDP; more, or less than the length claims, is not.
    CHECK(turn_read_channel_data(ConstSpan<u8>(buffer, 12U), read));
    CHECK(!turn_read_channel_data(ConstSpan<u8>(buffer, 13U), read));
    CHECK(!turn_read_channel_data(ConstSpan<u8>(buffer, 8U), read));
    CHECK(!turn_read_channel_data(ConstSpan<u8>(buffer, 3U), read));
    // An empty message is one (RFC 6263 section 4.1); channels outside 0x4000 to 0x4FFF are not.
    REQUIRE(turn_write_channel_data(0x4FFFU, {}, buffer) == 4U);
    CHECK((turn_read_channel_data(ConstSpan<u8>(buffer, 4U), read) && read.data.empty()));
    CHECK(turn_write_channel_data(0x3FFFU, data, buffer) == 0U);
    CHECK(turn_write_channel_data(0x5000U, data, buffer) == 0U);
    CHECK(turn_write_channel_data(0x4000U, data, Span<u8>(buffer, 8U)) == 0U);
    const u8 reserved[4] = {0x50U, 0x00U, 0x00U, 0x00U};
    CHECK(!turn_read_channel_data(reserved, read));
    const u8 low[4] = {0x3FU, 0xFFU, 0x00U, 0x00U};
    CHECK(!turn_read_channel_data(low, read));

    // Every typed attribute through a writer and back.
    StunId id;
    REQUIRE(stun_new_id(id));
    u8 bytes[512] = {};
    StunWriter writer(bytes, kStunMethodAllocate, StunClass::Success, id);
    REQUIRE(turn_add_lifetime(writer, 3600U));
    REQUIRE(turn_add_channel_number(writer, 0x4ABCU));
    REQUIRE(turn_add_transport(writer, kTurnProtocolUdp));
    REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, turn_family(AddressFamily::V6)));
    REQUIRE(turn_add_even_port(writer, true));
    REQUIRE(turn_add_icmp(writer, TurnIcmp{3U, 4U, 1400U}));
    REQUIRE(turn_add_address_error(writer, turn_family(AddressFamily::V4), 508U));
    StunMessage message;
    REQUIRE(message.parse(writer.bytes()) == StunRefusal::None);
    StunAttribute attribute;
    u32 lifetime = 0U;
    u16 channel = 0U;
    u8 protocol = 0U;
    u8 family = 0U;
    bool reserve = false;
    TurnIcmp icmp;
    u16 code = 0U;
    CHECK((message.find(kStunAttributeLifetime, attribute) && turn_read_lifetime(attribute, lifetime) &&
           lifetime == 3600U));
    CHECK((message.find(kStunAttributeChannelNumber, attribute) && turn_read_channel_number(attribute, channel) &&
           channel == 0x4ABCU));
    CHECK((message.find(kStunAttributeRequestedTransport, attribute) && turn_read_transport(attribute, protocol) &&
           protocol == 17U));
    CHECK((message.find(kStunAttributeRequestedAddressFamily, attribute) && turn_read_family(attribute, family) &&
           family == 2U));
    CHECK((message.find(kStunAttributeEvenPort, attribute) && attribute.value.size() == 1U &&
           turn_read_even_port(attribute, reserve) && reserve));
    CHECK((message.find(kStunAttributeIcmp, attribute) && turn_read_icmp(attribute, icmp) && icmp.type == 3U &&
           icmp.code == 4U && icmp.data == 1400U));
    CHECK((message.find(kStunAttributeAddressErrorCode, attribute) &&
           turn_read_address_error(attribute, family, code) && family == 1U && code == 508U &&
           same(attribute.value.subspan(4U), text("Insufficient Capacity"))));
    // Wrong lengths and codes are refused.
    const u8 three[3] = {};
    StunAttribute short_value{kStunAttributeLifetime, three};
    CHECK(!turn_read_lifetime(short_value, lifetime));
    CHECK(!turn_read_channel_number(short_value, channel));
    CHECK(!turn_read_transport(short_value, protocol));
    CHECK(!turn_read_family(short_value, family));
    CHECK(!turn_read_even_port(short_value, reserve));
    CHECK(!turn_read_icmp(short_value, icmp));
    CHECK(!turn_read_address_error(short_value, family, code));
    const u8 class_two[4] = {1U, 0U, 2U, 0U};
    CHECK(!turn_read_address_error(StunAttribute{kStunAttributeAddressErrorCode, class_two}, family, code));
    CHECK(!turn_add_address_error(writer, 1U, 200U));
}

TEST_CASE("TURN: the peer policy refuses tunnels always and special ranges by default", "[net][turn][net-reach]")
{
    const TurnPeerPolicy none;
    IpAddress address;
    const auto allowed = [&](const TurnPeerPolicy& policy, const char* text_address)
    {
        REQUIRE(parse_address(text_address, address));
        return turn_peer_allowed(policy, address);
    };
    for (const char* refused :
         {"0.0.0.0", "0.1.2.3", "224.0.0.1", "239.1.1.1", "240.0.0.1", "255.255.255.255", "::", "ff02::1", "2001::1",
          "2001:0:abcd::1", "2002:c000:0204::1", "::ffff:203.0.113.1", "::203.0.113.1"})
    {
        CHECK(!allowed(none, refused));
    }
    for (const char* special : {"10.1.2.3", "100.64.0.1", "127.0.0.1", "169.254.1.1", "172.16.0.1", "172.31.255.255",
                                "192.0.0.8", "192.168.1.1", "198.18.0.1", "::1", "fc00::1", "fd12::1", "fe80::1",
                                "fec0::1", "100::1", "64:ff9b::203.0.113.1", "64:ff9b:1::1"})
    {
        CHECK(!allowed(none, special));
    }
    for (const char* ordinary : {"203.0.113.10", "8.8.8.8", "172.32.0.1", "100.128.0.1", "2001:db8::1", "2a00::1"})
    {
        CHECK(allowed(none, ordinary));
    }
    // `allow` lifts the special ranges it names, never the tunnels; `deny` wins over `allow`.
    IpPrefix lab[3];
    REQUIRE(parse_address("10.0.0.0", lab[0].address));
    lab[0].bits = 8U;
    REQUIRE(parse_address("2001::", lab[1].address));
    lab[1].bits = 16U;
    REQUIRE(parse_address("127.0.0.0", lab[2].address));
    lab[2].bits = 8U;
    IpPrefix blocked[1];
    REQUIRE(parse_address("10.9.0.0", blocked[0].address));
    blocked[0].bits = 16U;
    const TurnPeerPolicy policy{lab, blocked};
    CHECK(allowed(policy, "10.1.2.3"));
    CHECK(allowed(policy, "127.0.0.1"));
    CHECK(!allowed(policy, "10.9.1.1"));
    CHECK(!allowed(policy, "2001::1"));
    CHECK(!allowed(policy, "192.168.1.1"));
    CHECK(allowed(policy, "203.0.113.1"));
}

namespace
{
// Relayed sockets the test opens: ids from 100, IPv4 ports from 49152 and IPv6 ports from 50000, each family able to
// fail on demand.
class Relays final : public TurnRelays
{
public:
    bool open(AddressFamily family, TurnPorts ports, TurnRelay& out, TurnRelay& pair) noexcept override
    {
        if ((family == AddressFamily::V4) ? fail_v4 : fail_v6)
        {
            return false;
        }
        u16& next = (family == AddressFamily::V4) ? next_v4 : next_v6;
        if (ports != TurnPorts::Any && (next & 1U) != 0U)
        {
            ++next;
        }
        out.id = next_id++;
        out.endpoint.address = (family == AddressFamily::V4) ? IpAddress::v4(192U, 0U, 2U, 1U) : IpAddress::v6(kRelay6);
        out.endpoint.port = next++;
        ++opened;
        if (ports == TurnPorts::EvenPair)
        {
            pair.id = next_id++;
            pair.endpoint.address = out.endpoint.address;
            pair.endpoint.port = next++;
            ++opened;
        }
        return true;
    }

    void close(u32 relay) noexcept override
    {
        ++closed;
        last_closed = relay;
    }

    static constexpr u8 kRelay6[16] = {0x20U, 0x01U, 0x0DU, 0xB8U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U};
    u32 next_id = 100U;
    u16 next_v4 = 49152U;
    u16 next_v6 = 50001U;
    u32 opened = 0U;
    u32 closed = 0U;
    u32 last_closed = kTurnNoRelay;
    bool fail_v4 = false;
    bool fail_v6 = false;
};

struct Datagram
{
    u8 bytes[2048] = {};
    usize size = 0U;
    Endpoint to;
    u16 listener = 0U;
    u32 relay = kTurnNoRelay;
    Ecn ecn = Ecn::NotEct;
    bool dont_fragment = false;

    [[nodiscard]] ConstSpan<u8> span() const { return ConstSpan<u8>(bytes, size); }
};

class Output final : public TurnServerOutput
{
public:
    void to_client(u16 listener, const Endpoint& client, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        Datagram& datagram = clients[client_count++ % kKept];
        store(datagram, bytes);
        datagram.to = client;
        datagram.listener = listener;
        datagram.ecn = ecn;
    }

    void to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn ecn, bool dont_fragment) noexcept override
    {
        Datagram& datagram = peers[peer_count++ % kKept];
        store(datagram, bytes);
        datagram.to = peer;
        datagram.relay = relay;
        datagram.ecn = ecn;
        datagram.dont_fragment = dont_fragment;
    }

    void on_ended(u32 user, const TurnUsage& usage) noexcept override
    {
        ended_user = user;
        ended = usage;
        ++ends;
    }

    [[nodiscard]] const Datagram& last_client() const { return clients[(client_count - 1U) % kKept]; }
    [[nodiscard]] const Datagram& last_peer() const { return peers[(peer_count - 1U) % kKept]; }

    static constexpr usize kKept = 8U;
    Datagram clients[kKept];
    Datagram peers[kKept];
    usize client_count = 0U;
    usize peer_count = 0U;
    u32 ended_user = 0U;
    TurnUsage ended;
    u32 ends = 0U;

private:
    static void store(Datagram& datagram, ConstSpan<u8> bytes)
    {
        REQUIRE(bytes.size() <= sizeof(datagram.bytes));
        std::memcpy(datagram.bytes, bytes.data(), bytes.size());
        datagram.size = bytes.size();
    }
};

// One long-term client on its 5-tuple: requests sealed by StunClient and retried on its challenges.
class Client
{
public:
    Client(const Endpoint& address, const char* user, const char* password) : m_address(address)
    {
        m_config.mechanism = StunMechanism::LongTerm;
        m_config.username = text(user);
        m_config.password = text(password);
        m_config.understood = turn_understood(true);
        m_stun.reset(m_config);
    }

    struct Answer
    {
        StunReply reply;
        Datagram response;
        StunMessage message;
        u16 code = 0U;
    };

    // Sends a `method` request whose own attributes `fill` writes through `server` at `now_ns` until it is answered.
    template <typename Fill> Answer request(TurnServer& server, Output& output, u16 method, Fill fill, u64 now_ns)
    {
        Answer answer;
        StunAttempt attempt;
        for (u32 round = 0U; round < 4U; ++round)
        {
            StunId id;
            REQUIRE(stun_new_id(id));
            u8 bytes[1024] = {};
            StunWriter writer(bytes, method, StunClass::Request, id);
            fill(writer);
            REQUIRE(m_stun.seal(writer, attempt));
            StunTransaction transaction;
            transaction.start(id, false, 500'000'000U, StunTimers{}, now_ns);
            const usize before = output.client_count;
            last_sent_size = writer.bytes().size();
            std::memcpy(last_sent, writer.bytes().data(), last_sent_size);
            server.on_client(0U, m_address, writer.bytes(), Ecn::NotEct, now_ns);
            REQUIRE(output.client_count == before + 1U);
            answer.response = output.last_client();
            REQUIRE(answer.response.to == m_address);
            REQUIRE(answer.message.parse(answer.response.span()) == StunRefusal::None);
            answer.reply = m_stun.on_response(attempt, transaction, answer.message, now_ns);
            answer.code = answer.reply.error;
            // Section 7.4: 508 ends the request (the STUN client's 5xx resend is not TURN's).
            if (answer.reply.kind != StunReplyKind::Retry || answer.code == 508U)
            {
                return answer;
            }
        }
        FAIL("the server kept challenging");
        return answer;
    }

    [[nodiscard]] const Endpoint& address() const { return m_address; }

    u8 last_sent[1024] = {};
    usize last_sent_size = 0U;

private:
    Endpoint m_address;
    StunClientConfig m_config;
    StunClient m_stun{StunClientConfig{}};
};

struct Harness
{
    explicit Harness(TurnServerConfig config_in = TurnServerConfig{}) : config(config_in)
    {
        config.auth = auth_config();
        server = new TurnServer(*crd::memory::default_allocator(), config, relays, output);
        REQUIRE(server->ready());
    }
    ~Harness() { delete server; }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;

    TurnServerConfig config;
    Relays relays;
    Output output;
    TurnServer* server = nullptr;
};

void udp(StunWriter& writer)
{
    REQUIRE(turn_add_transport(writer, kTurnProtocolUdp));
}

Endpoint relayed_of(const StunMessage& message, usize which = 0U)
{
    usize at = 0U;
    StunAttribute attribute;
    usize seen = 0U;
    while (message.next(at, attribute))
    {
        Endpoint endpoint;
        if (attribute.type == kStunAttributeXorRelayedAddress && seen++ == which)
        {
            REQUIRE(stun_read_address(message, attribute, true, endpoint));
            return endpoint;
        }
    }
    FAIL("no XOR-RELAYED-ADDRESS");
    return {};
}

u32 lifetime_in(const StunMessage& message)
{
    StunAttribute attribute;
    u32 seconds = 0U;
    REQUIRE((message.find(kStunAttributeLifetime, attribute) && turn_read_lifetime(attribute, seconds)));
    return seconds;
}

void peer_address(StunWriter& writer, const Endpoint& peer)
{
    REQUIRE(writer.add_address(kStunAttributeXorPeerAddress, peer, true));
}

// A Send indication from `client` (indications carry no credentials, section 5).
struct Indication
{
    u8 bytes[512] = {};
    usize size = 0U;

    Indication(const Endpoint& peer, ConstSpan<u8> data, bool dont_fragment = false, u16 extra = 0U)
    {
        StunId id;
        REQUIRE(stun_new_id(id));
        StunWriter writer(bytes, kStunMethodSend, StunClass::Indication, id);
        peer_address(writer, peer);
        REQUIRE(writer.add(kStunAttributeData, data));
        if (dont_fragment)
        {
            REQUIRE(writer.add(kStunAttributeDontFragment, {}));
        }
        if (extra != 0U)
        {
            REQUIRE(writer.add(extra, {}));
        }
        size = writer.bytes().size();
    }

    [[nodiscard]] ConstSpan<u8> span() const { return ConstSpan<u8>(bytes, size); }
};
} // namespace

TEST_CASE("TURN server: an allocation, its retransmission and the 5-tuple's mismatch", "[net][turn][net-reach]")
{
    TurnServerConfig config;
    config.software = text("cerid-turn test");
    Harness harness(config);
    Client alice(kClientA, "alice", "wonderland");
    u64 now = 10U * kSecond;
    const Client::Answer made = alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now);
    REQUIRE(made.reply.kind == StunReplyKind::Accepted);
    CHECK(made.message.integrity() == StunIntegrity::Sha256);
    const Endpoint relayed = relayed_of(made.message);
    CHECK((relayed.address == IpAddress::v4(192U, 0U, 2U, 1U) && relayed.port == 49152U));
    CHECK(lifetime_in(made.message) == kTurnDefaultLifetimeS);
    StunAttribute attribute;
    Endpoint mapped;
    CHECK((made.message.find(kStunAttributeXorMappedAddress, attribute) &&
           stun_read_address(made.message, attribute, true, mapped) && mapped == kClientA));
    CHECK(!made.message.find(kStunAttributeReservationToken, attribute));
    CHECK((harness.server->allocations() == 1U && harness.relays.opened == 1U));
    CHECK(harness.server->counters().refused == 1U); // the first request's 401
    // SOFTWARE on the authenticated answer only: the 401 to the first request carries none (decision S85.8).
    CHECK((made.message.find(kStunAttributeSoftware, attribute) && same(attribute.value, text("cerid-turn test"))));
    const usize answers = harness.output.client_count;
    u8 bare[64] = {};
    StunId bare_id;
    REQUIRE(stun_new_id(bare_id));
    StunWriter forged(bare, kStunMethodAllocate, StunClass::Request, bare_id);
    REQUIRE(turn_add_transport(forged, kTurnProtocolUdp));
    harness.server->on_client(0U, kClientB, forged.bytes(), Ecn::NotEct, now);
    REQUIRE(harness.output.client_count == answers + 1U);
    StunMessage challenge;
    REQUIRE(challenge.parse(harness.output.last_client().span()) == StunRefusal::None);
    CHECK((challenge.klass() == StunClass::Error && !challenge.find(kStunAttributeSoftware, attribute) &&
           harness.output.last_client().size == 120U));

    // The same request again (a retransmission) is answered again without a second relay, its lifetime counting down.
    now += 5U * kSecond;
    const usize before = harness.output.client_count;
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(alice.last_sent, alice.last_sent_size), Ecn::NotEct, now);
    REQUIRE(harness.output.client_count == before + 1U);
    StunMessage again;
    REQUIRE(again.parse(harness.output.last_client().span()) == StunRefusal::None);
    CHECK((again.klass() == StunClass::Success && relayed_of(again) == relayed && lifetime_in(again) == 595U));
    CHECK(harness.relays.opened == 1U);

    // A new Allocate on the 5-tuple: 437. Bob on Alice's 5-tuple: 437 for Allocate, 441 for anything else.
    CHECK(alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).code == 437U);
    Client mallory(kClientA, "bob", "builder");
    CHECK(mallory.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).code == 437U);
    CHECK(mallory.request(*harness.server, harness.output, kStunMethodRefresh, [](StunWriter&) {}, now).code == 441U);
    // Requests on a 5-tuple with no allocation: 437.
    Client bob(kClientB, "bob", "builder");
    CHECK(bob.request(*harness.server, harness.output, kStunMethodRefresh, [](StunWriter&) {}, now).code == 437U);
    CHECK(bob.request(
                 *harness.server, harness.output, kStunMethodCreatepermission,
                 [](StunWriter& writer) { peer_address(writer, kPeer1); }, now)
              .code == 437U);
    CHECK(harness.server->allocations() == 1U);
}

TEST_CASE("TURN server: section 7.2's Allocate checks in their order", "[net][turn][net-reach]")
{
    TurnServerConfig config;
    config.ipv6 = false;
    config.dont_fragment = false;
    Harness harness(config);
    Client alice(kClientA, "alice", "wonderland");
    const u64 now = kSecond;
    const auto code = [&](auto fill)
    {
        return alice.request(*harness.server, harness.output, kStunMethodAllocate, fill, now).code;
    };
    CHECK(code([](StunWriter&) {}) == 400U);
    CHECK(code([](StunWriter& writer) { REQUIRE(writer.add(kStunAttributeRequestedTransport, ConstSpan<u8>())); }) ==
          400U);
    CHECK(code([](StunWriter& writer) { REQUIRE(turn_add_transport(writer, 6U)); }) == 442U);
    // DONT-FRAGMENT where the relays cannot set DF is an unknown required attribute (420, listed).
    const Client::Answer df = alice.request(
        *harness.server, harness.output, kStunMethodAllocate,
        [](StunWriter& writer)
        {
            udp(writer);
            REQUIRE(writer.add(kStunAttributeDontFragment, {}));
        },
        now);
    CHECK(df.code == 420U);
    StunAttribute attribute;
    u16 listed[4] = {};
    usize count = 0U;
    CHECK((df.message.find(kStunAttributeUnknownAttributes, attribute) && stun_read_types(attribute, listed, count) &&
           count == 1U && listed[0] == kStunAttributeDontFragment));
    // The reserved BANDWIDTH is not understood either.
    CHECK(code(
              [](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(writer.add(0x0010U, {}));
              }) == 420U);
    const u8 token[kTurnTokenBytes] = {};
    CHECK(code(
              [&](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(writer.add(kStunAttributeReservationToken, token));
                  REQUIRE(turn_add_even_port(writer, false));
              }) == 400U);
    CHECK(code(
              [&](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(writer.add(kStunAttributeReservationToken, ConstSpan<u8>(token, 4U)));
              }) == 400U);
    CHECK(code(
              [&](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(writer.add(kStunAttributeReservationToken, token));
              }) == 508U);
    CHECK(code(
              [](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, 1U));
                  REQUIRE(turn_add_family(writer, kStunAttributeAdditionalAddressFamily, 2U));
              }) == 400U);
    CHECK(code(
              [](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, 2U));
              }) == 440U);
    CHECK(code(
              [](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, 3U));
              }) == 440U);
    CHECK(code(
              [](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(turn_add_even_port(writer, true));
                  REQUIRE(turn_add_family(writer, kStunAttributeAdditionalAddressFamily, 2U));
              }) == 400U);
    CHECK(code(
              [](StunWriter& writer)
              {
                  udp(writer);
                  REQUIRE(turn_add_family(writer, kStunAttributeAdditionalAddressFamily, 1U));
              }) == 400U);
    // Relays that cannot open: 508.
    harness.relays.fail_v4 = true;
    CHECK(code(udp) == 508U);
    harness.relays.fail_v4 = false;
    CHECK(harness.server->allocations() == 0U);
    // ADDITIONAL-ADDRESS-FAMILY on a server without IPv6: IPv4 alone, the other refused with 440.
    const Client::Answer dual = alice.request(
        *harness.server, harness.output, kStunMethodAllocate,
        [](StunWriter& writer)
        {
            udp(writer);
            REQUIRE(turn_add_family(writer, kStunAttributeAdditionalAddressFamily, 2U));
        },
        now);
    REQUIRE(dual.reply.kind == StunReplyKind::Accepted);
    u8 family = 0U;
    u16 error = 0U;
    CHECK((dual.message.find(kStunAttributeAddressErrorCode, attribute) &&
           turn_read_address_error(attribute, family, error) && family == 2U && error == 440U));
    CHECK(relayed_of(dual.message).address.family == AddressFamily::V4);
}

TEST_CASE("TURN server: quotas, capacity and a server without IPv4", "[net][turn][net-reach]")
{
    TurnServerConfig config;
    config.allocations = 2U;
    config.user_allocations = 1U;
    Harness harness(config);
    const u64 now = kSecond;
    Client alice(kClientA, "alice", "wonderland");
    Client alice_again(Endpoint{kClientA.address, 40100U}, "alice", "wonderland");
    Client bob(kClientB, "bob", "builder");
    Client carol(Endpoint{kClientB.address, 40200U}, "bob", "builder");
    REQUIRE(alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).reply.kind ==
            StunReplyKind::Accepted);
    // Section 5: the user's quota (486), counted by user and not by address.
    CHECK(alice_again.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).code == 486U);
    REQUIRE(bob.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).reply.kind ==
            StunReplyKind::Accepted);
    CHECK(carol.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).code == 486U);
    // The server's capacity: 508 once every allocation is taken.
    TurnServerConfig small;
    small.allocations = 1U;
    Harness full(small);
    REQUIRE(alice.request(*full.server, full.output, kStunMethodAllocate, udp, now).reply.kind ==
            StunReplyKind::Accepted);
    CHECK(bob.request(*full.server, full.output, kStunMethodAllocate, udp, now).code == 508U);
    // Deleting frees the slot and the user's quota.
    CHECK(alice
              .request(
                  *harness.server, harness.output, kStunMethodRefresh,
                  [](StunWriter& writer) { REQUIRE(turn_add_lifetime(writer, 0U)); }, now)
              .reply.kind == StunReplyKind::Accepted);
    CHECK(alice_again.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).reply.kind ==
          StunReplyKind::Accepted);
    // Without IPv4, an Allocate naming no family is refused (440); IPv6 named is served.
    TurnServerConfig v6_only;
    v6_only.ipv4 = false;
    Harness six(v6_only);
    CHECK(alice.request(*six.server, six.output, kStunMethodAllocate, udp, now).code == 440U);
    const Client::Answer made = alice.request(
        *six.server, six.output, kStunMethodAllocate,
        [](StunWriter& writer)
        {
            udp(writer);
            REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, 2U));
        },
        now);
    REQUIRE(made.reply.kind == StunReplyKind::Accepted);
    CHECK(relayed_of(made.message).address.family == AddressFamily::V6);
    // Configurations out of bounds are not ready.
    TurnServerConfig bad;
    bad.auth = auth_config();
    Relays relays;
    Output output;
    bad.max_lifetime_s = 599U;
    CHECK(!TurnServer(*crd::memory::default_allocator(), bad, relays, output).ready());
    bad.max_lifetime_s = 3601U;
    CHECK(!TurnServer(*crd::memory::default_allocator(), bad, relays, output).ready());
    bad = TurnServerConfig{};
    bad.auth = auth_config();
    bad.ipv4 = false;
    bad.ipv6 = false;
    CHECK(!TurnServer(*crd::memory::default_allocator(), bad, relays, output).ready());
    bad = TurnServerConfig{};
    bad.auth = auth_config();
    bad.permissions = 0U;
    CHECK(!TurnServer(*crd::memory::default_allocator(), bad, relays, output).ready());
    bad = TurnServerConfig{};
    CHECK(!TurnServer(*crd::memory::default_allocator(), bad, relays, output).ready()); // no users
}

TEST_CASE("TURN server: dual allocations, refreshes per family and deletion", "[net][turn][net-reach]")
{
    Harness harness;
    Client alice(kClientA, "alice", "wonderland");
    u64 now = kSecond;
    const auto dual = [](StunWriter& writer)
    {
        udp(writer);
        REQUIRE(turn_add_family(writer, kStunAttributeAdditionalAddressFamily, 2U));
        REQUIRE(turn_add_lifetime(writer, 1200U));
    };
    const Client::Answer made = alice.request(*harness.server, harness.output, kStunMethodAllocate, dual, now);
    REQUIRE(made.reply.kind == StunReplyKind::Accepted);
    CHECK(relayed_of(made.message, 0U).address.family == AddressFamily::V4);
    CHECK(relayed_of(made.message, 1U).address.family == AddressFamily::V6);
    CHECK(lifetime_in(made.message) == 1200U);
    StunAttribute attribute;
    CHECK(!made.message.find(kStunAttributeAddressErrorCode, attribute));
    // A permission on each family, a channel on IPv6.
    REQUIRE(alice
                .request(
                    *harness.server, harness.output, kStunMethodCreatepermission,
                    [](StunWriter& writer)
                    {
                        peer_address(writer, kPeer1);
                        peer_address(writer, kPeer6);
                    },
                    now)
                .reply.kind == StunReplyKind::Accepted);
    // Deleting IPv4 alone keeps IPv6, its permission and its relaying.
    const Client::Answer removed = alice.request(
        *harness.server, harness.output, kStunMethodRefresh,
        [](StunWriter& writer)
        {
            REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, 1U));
            REQUIRE(turn_add_lifetime(writer, 0U));
        },
        now);
    REQUIRE(removed.reply.kind == StunReplyKind::Accepted);
    CHECK((lifetime_in(removed.message) == 0U && harness.relays.closed == 1U && harness.server->allocations() == 1U));
    const u8 data[3] = {7U, 8U, 9U};
    const usize sent = harness.output.peer_count;
    harness.server->on_client(0U, kClientA, Indication(kPeer6, data).span(), Ecn::Ect1, now);
    CHECK(harness.output.peer_count == sent + 1U);
    harness.server->on_client(0U, kClientA, Indication(kPeer1, data).span(), Ecn::NotEct, now);
    CHECK(harness.output.peer_count == sent + 1U);
    // A family the allocation no longer has: 443; one it never names: 443.
    CHECK(alice
              .request(
                  *harness.server, harness.output, kStunMethodRefresh, [](StunWriter& writer)
                  { REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, 1U)); }, now)
              .code == 443U);
    CHECK(alice
              .request(
                  *harness.server, harness.output, kStunMethodRefresh, [](StunWriter& writer)
                  { REQUIRE(turn_add_family(writer, kStunAttributeRequestedAddressFamily, 9U)); }, now)
              .code == 443U);
    // The lifetime: below the default is the default, above the maximum is the maximum.
    CHECK(lifetime_in(alice
                          .request(
                              *harness.server, harness.output, kStunMethodRefresh,
                              [](StunWriter& writer) { REQUIRE(turn_add_lifetime(writer, 30U)); }, now)
                          .message) == kTurnDefaultLifetimeS);
    CHECK(lifetime_in(alice
                          .request(
                              *harness.server, harness.output, kStunMethodRefresh,
                              [](StunWriter& writer) { REQUIRE(turn_add_lifetime(writer, 7200U)); }, now)
                          .message) == kTurnMaxLifetimeS);
    CHECK(lifetime_in(alice.request(
                               *harness.server, harness.output, kStunMethodRefresh, [](StunWriter&) {}, now)
                          .message) == kTurnDefaultLifetimeS);
    // Expiry: unrefreshed, the allocation ends at its lifetime, with what it relayed reported.
    now += 599U * kSecond;
    CHECK(harness.server->on_timers(now) == kSecond + (600U * kSecond));
    CHECK(harness.server->allocations() == 1U);
    now = kSecond + (600U * kSecond);
    CHECK(harness.server->on_timers(now) == kNeverNs);
    CHECK((harness.server->allocations() == 0U && harness.output.ends == 1U && harness.output.ended_user == 1U));
    CHECK((harness.output.ended.to_peer_datagrams == 1U && harness.output.ended.to_peer_bytes == 3U &&
           harness.output.ended.started_ns == kSecond && harness.output.ended.ended_ns == now));
    CHECK(harness.relays.closed == 2U);
    // A delete after the end: 437 (section 8.3 has the client take it as done).
    CHECK(alice
              .request(
                  *harness.server, harness.output, kStunMethodRefresh,
                  [](StunWriter& writer) { REQUIRE(turn_add_lifetime(writer, 0U)); }, now)
              .code == 437U);
    // Dual on relays that open IPv4 only: IPv4, with IPv6 refused for capacity.
    harness.relays.fail_v6 = true;
    const Client::Answer partial = alice.request(*harness.server, harness.output, kStunMethodAllocate, dual, now);
    REQUIRE(partial.reply.kind == StunReplyKind::Accepted);
    u8 family = 0U;
    u16 error = 0U;
    CHECK((partial.message.find(kStunAttributeAddressErrorCode, attribute) &&
           turn_read_address_error(attribute, family, error) && family == 2U && error == 508U));
}

TEST_CASE("TURN server: EVEN-PORT and reservation tokens", "[net][turn][net-reach]")
{
    Harness harness;
    harness.relays.next_v4 = 49153U;
    Client alice(kClientA, "alice", "wonderland");
    Client bob(kClientB, "bob", "builder");
    const u64 now = kSecond;
    const Client::Answer paired = alice.request(
        *harness.server, harness.output, kStunMethodAllocate,
        [](StunWriter& writer)
        {
            udp(writer);
            REQUIRE(turn_add_even_port(writer, true));
        },
        now);
    REQUIRE(paired.reply.kind == StunReplyKind::Accepted);
    CHECK(relayed_of(paired.message).port == 49154U);
    StunAttribute attribute;
    REQUIRE(paired.message.find(kStunAttributeReservationToken, attribute));
    u8 token[kTurnTokenBytes];
    REQUIRE(attribute.value.size() == kTurnTokenBytes);
    std::memcpy(token, attribute.value.data(), kTurnTokenBytes);
    // Another 5-tuple takes the reserved port with the token, once.
    const auto with_token = [&](StunWriter& writer)
    {
        udp(writer);
        REQUIRE(writer.add(kStunAttributeReservationToken, token));
    };
    const Client::Answer reserved = bob.request(*harness.server, harness.output, kStunMethodAllocate, with_token, now);
    REQUIRE(reserved.reply.kind == StunReplyKind::Accepted);
    CHECK(relayed_of(reserved.message).port == 49155U);
    CHECK(harness.relays.opened == 2U);
    Client carol(Endpoint{kClientB.address, 41000U}, "alice", "wonderland");
    CHECK(carol.request(*harness.server, harness.output, kStunMethodAllocate, with_token, now).code == 508U);
    // EVEN-PORT without reservation: an even port, no token.
    const Client::Answer even = carol.request(
        *harness.server, harness.output, kStunMethodAllocate,
        [](StunWriter& writer)
        {
            udp(writer);
            REQUIRE(turn_add_even_port(writer, false));
        },
        now);
    REQUIRE(even.reply.kind == StunReplyKind::Accepted);
    CHECK((relayed_of(even.message).port % 2U == 0U && !even.message.find(kStunAttributeReservationToken, attribute)));
    // An unclaimed reservation is closed after its 30 seconds.
    Client dave(Endpoint{kClientA.address, 42000U}, "bob", "builder");
    const Client::Answer unclaimed = dave.request(
        *harness.server, harness.output, kStunMethodAllocate,
        [](StunWriter& writer)
        {
            udp(writer);
            REQUIRE(turn_add_even_port(writer, true));
        },
        now);
    REQUIRE(unclaimed.reply.kind == StunReplyKind::Accepted);
    const u32 closed = harness.relays.closed;
    static_cast<void>(harness.server->on_timers(now + (kTurnReservationS * kSecond) - 1U));
    CHECK(harness.relays.closed == closed);
    static_cast<void>(harness.server->on_timers(now + (kTurnReservationS * kSecond)));
    CHECK(harness.relays.closed == closed + 1U);
    // A server holding no reservations refuses R (508).
    TurnServerConfig none;
    none.reservations = 0U;
    Harness strict(none);
    CHECK(alice
              .request(
                  *strict.server, strict.output, kStunMethodAllocate,
                  [](StunWriter& writer)
                  {
                      udp(writer);
                      REQUIRE(turn_add_even_port(writer, true));
                  },
                  now)
              .code == 508U);
    CHECK(strict.relays.closed == 2U);
}

TEST_CASE("TURN server: permissions, Send and Data indications", "[net][turn][net-reach]")
{
    TurnServerConfig config;
    config.permissions = 2U;
    config.fingerprint = true;
    Harness harness(config);
    Client alice(kClientA, "alice", "wonderland");
    u64 now = kSecond;
    const Client::Answer made = alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now);
    REQUIRE(made.reply.kind == StunReplyKind::Accepted);
    CHECK(made.message.fingerprinted());
    const u32 relay = 100U;
    const u8 data[4] = {1U, 2U, 3U, 4U};
    const TurnServerCounters& counters = harness.server->counters();

    // Nothing passes either way before a permission.
    harness.server->on_client(0U, kClientA, Indication(kPeer1, data).span(), Ecn::NotEct, now);
    harness.server->on_peer(relay, kPeer1, data, Ecn::NotEct, now);
    CHECK((harness.output.peer_count == 0U && counters.no_permission == 2U));
    // Section 10.2: no address, a malformed one (400), another family (443), a refused peer (403), too many new (508).
    const auto permit = [&](auto fill)
    {
        return alice.request(*harness.server, harness.output, kStunMethodCreatepermission, fill, now).code;
    };
    CHECK(permit([](StunWriter&) {}) == 400U);
    CHECK(permit([](StunWriter& writer) { REQUIRE(writer.add(kStunAttributeXorPeerAddress, ConstSpan<u8>())); }) ==
          400U);
    CHECK(permit([](StunWriter& writer) { peer_address(writer, kPeer6); }) == 443U);
    CHECK(permit([](StunWriter& writer) { peer_address(writer, Endpoint{IpAddress::v4(10U, 0U, 0U, 1U), 5000U}); }) ==
          403U);
    CHECK(permit(
              [](StunWriter& writer)
              {
                  peer_address(writer, kPeer1);
                  peer_address(writer, kPeer2);
                  peer_address(writer, Endpoint{IpAddress::v4(203U, 0U, 113U, 30U), 1U});
              }) == 508U);
    const usize answered = harness.output.client_count;
    harness.server->on_peer(relay, kPeer1, data, Ecn::NotEct, now);
    CHECK(harness.output.client_count == answered); // a refused request installs nothing
    // The same address twice counts once.
    CHECK(permit(
              [](StunWriter& writer)
              {
                  peer_address(writer, kPeer1);
                  peer_address(writer, Endpoint{kPeer1.address, 9U});
                  peer_address(writer, kPeer2);
              }) == 0U);

    // Send: relayed from the allocation's relay with its ECN and DF; Data: the peer's address and bytes, any port.
    harness.server->on_client(0U, kClientA, Indication(kPeer1, data, true).span(), Ecn::Ect0, now);
    REQUIRE(harness.output.peer_count == 1U);
    const Datagram& out = harness.output.last_peer();
    CHECK((out.relay == relay && out.to == kPeer1 && same(out.span(), data) && out.ecn == Ecn::Ect0 &&
           out.dont_fragment));
    const Endpoint other_port{kPeer1.address, 7777U};
    harness.server->on_peer(relay, other_port, data, Ecn::Ce, now);
    const Datagram& in = harness.output.last_client();
    CHECK((in.to == kClientA && in.ecn == Ecn::Ce));
    StunMessage indication;
    REQUIRE(indication.parse(in.span()) == StunRefusal::None);
    CHECK((indication.method() == kStunMethodData && indication.klass() == StunClass::Indication &&
           indication.fingerprinted()));
    StunAttribute attribute;
    Endpoint from;
    CHECK((indication.find(kStunAttributeXorPeerAddress, attribute) &&
           stun_read_address(indication, attribute, true, from) && from == other_port));
    CHECK((indication.find(kStunAttributeData, attribute) && same(attribute.value, data)));
    // Dropped Sends: a refused peer, port 0, an unknown required attribute, a missing DATA, no allocation.
    const usize sent = harness.output.peer_count;
    harness.server->on_client(0U, kClientA, Indication(Endpoint{IpAddress::v4(10U, 0U, 0U, 1U), 1U}, data).span(),
                              Ecn::NotEct, now);
    harness.server->on_client(0U, kClientA, Indication(Endpoint{kPeer1.address, 0U}, data).span(), Ecn::NotEct, now);
    harness.server->on_client(0U, kClientA, Indication(kPeer1, data, false, 0x0010U).span(), Ecn::NotEct, now);
    harness.server->on_client(0U, kClientB, Indication(kPeer1, data).span(), Ecn::NotEct, now);
    CHECK(harness.output.peer_count == sent);
    CHECK((counters.refused_peer == 2U && counters.malformed == 1U && counters.no_allocation == 1U));

    // A permission lasts 300 s; Send and Data never refresh it; CreatePermission does.
    now += 299U * kSecond;
    harness.server->on_client(0U, kClientA, Indication(kPeer1, data).span(), Ecn::NotEct, now);
    CHECK(harness.output.peer_count == sent + 1U);
    CHECK(permit([](StunWriter& writer) { peer_address(writer, kPeer2); }) == 0U);
    now += kSecond;
    static_cast<void>(harness.server->on_timers(now));
    harness.server->on_client(0U, kClientA, Indication(kPeer1, data).span(), Ecn::NotEct, now);
    harness.server->on_client(0U, kClientA, Indication(kPeer2, data).span(), Ecn::NotEct, now);
    CHECK(harness.output.peer_count == sent + 2U);
    CHECK(harness.output.last_peer().to == kPeer2);
}

TEST_CASE("TURN server: channels bind, relay both ways and expire", "[net][turn][net-reach]")
{
    TurnServerConfig config;
    config.channels = 2U;
    Harness harness(config);
    Client alice(kClientA, "alice", "wonderland");
    u64 now = kSecond;
    REQUIRE(alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).reply.kind ==
            StunReplyKind::Accepted);
    const auto bind = [&](u16 number, const Endpoint& peer)
    {
        return alice
            .request(
                *harness.server, harness.output, kStunMethodChannelbind,
                [&](StunWriter& writer)
                {
                    REQUIRE(turn_add_channel_number(writer, number));
                    peer_address(writer, peer);
                },
                now)
            .code;
    };
    // Section 12.2: both attributes and a number in range (400), a family (443), an allowed peer (403).
    CHECK(alice
              .request(
                  *harness.server, harness.output, kStunMethodChannelbind,
                  [](StunWriter& writer) { REQUIRE(turn_add_channel_number(writer, 0x4000U)); }, now)
              .code == 400U);
    CHECK(bind(0x3FFFU, kPeer1) == 400U);
    CHECK(bind(0x5000U, kPeer1) == 400U);
    CHECK(bind(0x4000U, kPeer6) == 443U);
    CHECK(bind(0x4000U, Endpoint{IpAddress::v4(192U, 168U, 0U, 1U), 5000U}) == 403U);
    CHECK(bind(0x4000U, Endpoint{kPeer1.address, 0U}) == 403U);
    CHECK(bind(0x4000U, kPeer1) == 0U);
    // One-to-one: the number to another peer, the peer to another number (400); the same pair refreshes it.
    CHECK(bind(0x4000U, kPeer2) == 400U);
    CHECK(bind(0x4001U, kPeer1) == 400U);
    CHECK(bind(0x4000U, kPeer1) == 0U);
    CHECK(bind(0x4001U, kPeer2) == 0U);
    CHECK(bind(0x4002U, Endpoint{IpAddress::v4(203U, 0U, 113U, 40U), 1U}) == 508U);

    // The channel installs the permission: ChannelData out, and ChannelData back from exactly the bound endpoint.
    const u8 data[3] = {9U, 8U, 7U};
    u8 message[16] = {};
    const usize size = turn_write_channel_data(0x4000U, data, message);
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(message, size), Ecn::Ect1, now);
    REQUIRE(harness.output.peer_count == 1U);
    CHECK((harness.output.last_peer().to == kPeer1 && same(harness.output.last_peer().span(), data) &&
           harness.output.last_peer().ecn == Ecn::Ect1 && !harness.output.last_peer().dont_fragment));
    harness.server->on_peer(100U, kPeer1, data, Ecn::NotEct, now);
    TurnChannelData back;
    REQUIRE(turn_read_channel_data(harness.output.last_client().span(), back));
    CHECK((back.channel == 0x4000U && same(back.data, data)));
    harness.server->on_peer(100U, Endpoint{kPeer1.address, 1234U}, data, Ecn::NotEct, now);
    StunMessage indication;
    CHECK((indication.parse(harness.output.last_client().span()) == StunRefusal::None &&
           indication.method() == kStunMethodData));
    // ChannelData on an unbound channel, a malformed one, from another 5-tuple: dropped.
    const TurnServerCounters& counters = harness.server->counters();
    u8 other[16] = {};
    const usize unbound = turn_write_channel_data(0x4ABCU, data, other);
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(other, unbound), Ecn::NotEct, now);
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(other, 3U), Ecn::NotEct, now);
    harness.server->on_client(0U, kClientB, ConstSpan<u8>(message, size), Ecn::NotEct, now);
    CHECK((counters.no_channel == 1U && counters.malformed == 1U && counters.no_allocation == 1U));
    CHECK(harness.output.peer_count == 1U);
    // The permission ends at 300 s and the channel stops relaying though bound until 600 s (decision S85.3);
    // ChannelData refreshes neither.
    now += 300U * kSecond;
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(message, size), Ecn::NotEct, now);
    harness.server->on_peer(100U, kPeer1, data, Ecn::NotEct, now);
    CHECK(harness.output.peer_count == 1U);
    CHECK(counters.no_permission == 2U);
    // Rebinding refreshes both.
    CHECK(bind(0x4000U, kPeer1) == 0U);
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(message, size), Ecn::NotEct, now);
    CHECK(harness.output.peer_count == 2U);
    // After 600 s unrefreshed the number is free for another peer.
    now += 600U * kSecond;
    static_cast<void>(harness.server->on_timers(now));
    CHECK(bind(0x4001U, kPeer1) == 437U); // the allocation itself expired at 600 s
}

TEST_CASE("TURN server: a channel's number frees after its lifetime", "[net][turn][net-reach]")
{
    Harness harness;
    Client alice(kClientA, "alice", "wonderland");
    u64 now = kSecond;
    const auto allocate_long = [](StunWriter& writer)
    {
        udp(writer);
        REQUIRE(turn_add_lifetime(writer, 3600U));
    };
    REQUIRE(alice.request(*harness.server, harness.output, kStunMethodAllocate, allocate_long, now).reply.kind ==
            StunReplyKind::Accepted);
    const auto bind = [&](u16 number, const Endpoint& peer)
    {
        return alice
            .request(
                *harness.server, harness.output, kStunMethodChannelbind,
                [&](StunWriter& writer)
                {
                    REQUIRE(turn_add_channel_number(writer, number));
                    peer_address(writer, peer);
                },
                now)
            .code;
    };
    CHECK(bind(0x4000U, kPeer1) == 0U);
    now += 599U * kSecond;
    static_cast<void>(harness.server->on_timers(now));
    CHECK(bind(0x4000U, kPeer2) == 400U);
    now += kSecond;
    static_cast<void>(harness.server->on_timers(now));
    CHECK(bind(0x4000U, kPeer2) == 0U);
    CHECK(bind(0x4001U, kPeer1) == 0U);
}

TEST_CASE("TURN server: ICMP, the user's rate, Binding and what is not TURN", "[net][turn][net-reach]")
{
    TurnServerConfig config;
    config.user_bytes_per_second = 1000U;
    Harness harness(config);
    Client alice(kClientA, "alice", "wonderland");
    const u64 now = kSecond;
    REQUIRE(alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).reply.kind ==
            StunReplyKind::Accepted);
    REQUIRE(alice
                .request(
                    *harness.server, harness.output, kStunMethodCreatepermission,
                    [](StunWriter& writer) { peer_address(writer, kPeer1); }, now)
                .reply.kind == StunReplyKind::Accepted);
    const TurnServerCounters& counters = harness.server->counters();
    // Section 11.5: ICMPv4 3 and 11 relayed (the MTU kept only for fragmentation needed), other types and peers
    // without a permission dropped.
    harness.server->on_icmp(100U, kPeer1, TurnIcmp{3U, 4U, 1400U}, now);
    StunMessage message;
    REQUIRE(message.parse(harness.output.last_client().span()) == StunRefusal::None);
    StunAttribute attribute;
    TurnIcmp icmp;
    CHECK((message.method() == kStunMethodData && message.find(kStunAttributeIcmp, attribute) &&
           turn_read_icmp(attribute, icmp) && icmp.type == 3U && icmp.code == 4U && icmp.data == 1400U));
    CHECK(!message.find(kStunAttributeData, attribute));
    harness.server->on_icmp(100U, kPeer1, TurnIcmp{11U, 0U, 1400U}, now);
    REQUIRE(message.parse(harness.output.last_client().span()) == StunRefusal::None);
    CHECK((message.find(kStunAttributeIcmp, attribute) && turn_read_icmp(attribute, icmp) && icmp.data == 0U));
    harness.server->on_icmp(100U, kPeer1, TurnIcmp{5U, 0U, 0U}, now);
    harness.server->on_icmp(100U, kPeer2, TurnIcmp{3U, 1U, 0U}, now);
    harness.server->on_icmp(100U, kPeer6, TurnIcmp{1U, 0U, 0U}, now);
    harness.server->on_icmp(999U, kPeer1, TurnIcmp{3U, 1U, 0U}, now);
    CHECK((counters.icmp == 2U && counters.malformed == 1U && counters.no_permission == 1U &&
           counters.no_allocation == 2U));

    // The user's rate: a second's credit, then the excess dropped and counted until the gate reopens.
    u8 big[600] = {};
    const usize before = harness.output.peer_count;
    for (u32 index = 0U; index < 4U; ++index)
    {
        harness.server->on_client(0U, kClientA, Indication(kPeer1, ConstSpan<u8>(big, 400U)).span(), Ecn::NotEct, now);
    }
    CHECK(harness.output.peer_count - before < 4U);
    CHECK(counters.over_rate >= 1U);
    harness.server->on_client(0U, kClientA, Indication(kPeer1, ConstSpan<u8>(big, 400U)).span(), Ecn::NotEct,
                              now + (3U * kSecond));
    CHECK(harness.output.peer_count - before >= 2U);

    // Binding is answered without credentials; responses, other indications and other methods are dropped.
    u8 bytes[64] = {};
    StunId id;
    REQUIRE(stun_new_id(id));
    StunWriter binding(bytes, kStunMethodBinding, StunClass::Request, id);
    const usize sent = harness.output.client_count;
    harness.server->on_client(0U, kClientB, binding.bytes(), Ecn::NotEct, now);
    REQUIRE(harness.output.client_count == sent + 1U);
    Endpoint mapped;
    REQUIRE(message.parse(harness.output.last_client().span()) == StunRefusal::None);
    CHECK((stun_binding_address(message, {}, mapped) && mapped == kClientB && counters.bindings == 1U));
    const u64 not_turn = counters.not_turn;
    StunWriter response(bytes, kStunMethodAllocate, StunClass::Success, id);
    harness.server->on_client(0U, kClientA, response.bytes(), Ecn::NotEct, now);
    StunWriter data_indication(bytes, kStunMethodData, StunClass::Indication, id);
    harness.server->on_client(0U, kClientA, data_indication.bytes(), Ecn::NotEct, now);
    StunWriter unknown(bytes, 0x00AU, StunClass::Request, id);
    harness.server->on_client(0U, kClientA, unknown.bytes(), Ecn::NotEct, now);
    StunWriter send_request(bytes, kStunMethodSend, StunClass::Request, id);
    harness.server->on_client(0U, kClientA, send_request.bytes(), Ecn::NotEct, now);
    const u8 junk[8] = {0x80U, 1U, 2U, 3U, 4U, 5U, 6U, 7U};
    harness.server->on_client(0U, kClientA, junk, Ecn::NotEct, now);
    harness.server->on_client(0U, kClientA, {}, Ecn::NotEct, now);
    CHECK(counters.not_turn == not_turn + 6U);
    CHECK(harness.output.client_count == sent + 1U);
}

TEST_CASE("TURN server: its end reports every allocation and closes every relay", "[net][turn][net-reach]")
{
    Relays relays;
    Output output;
    TurnServerConfig config;
    config.auth = auth_config();
    Client alice(kClientA, "alice", "wonderland");
    Client bob(kClientB, "bob", "builder");
    {
        TurnServer server(*crd::memory::default_allocator(), config, relays, output);
        REQUIRE(server.ready());
        REQUIRE(alice.request(server, output, kStunMethodAllocate, udp, kSecond).reply.kind == StunReplyKind::Accepted);
        REQUIRE(bob.request(
                       server, output, kStunMethodAllocate,
                       [](StunWriter& writer)
                       {
                           udp(writer);
                           REQUIRE(turn_add_even_port(writer, true));
                       },
                       2U * kSecond)
                    .reply.kind == StunReplyKind::Accepted);
        CHECK(relays.opened == 3U);
    }
    CHECK((output.ends == 2U && relays.closed == 3U));
}

TEST_CASE("TURN server: an allocation past its lifetime is gone to requests before the timers run",
          "[net][turn][net-reach]")
{
    Harness harness;
    Client alice(kClientA, "alice", "wonderland");
    const u64 start = kSecond;
    REQUIRE(alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, start).reply.kind ==
            StunReplyKind::Accepted);
    REQUIRE(alice
                .request(
                    *harness.server, harness.output, kStunMethodCreatepermission,
                    [](StunWriter& writer) { peer_address(writer, kPeer1); }, start)
                .reply.kind == StunReplyKind::Accepted);
    // No on_timers: at its lifetime the allocation answers no Refresh, CreatePermission or ChannelBind (437), relays
    // nothing, and its 5-tuple takes a new Allocate.
    const u64 end = start + (kTurnDefaultLifetimeS * kSecond);
    CHECK(alice.request(*harness.server, harness.output, kStunMethodRefresh, [](StunWriter&) {}, end).code == 437U);
    CHECK(alice
              .request(
                  *harness.server, harness.output, kStunMethodCreatepermission,
                  [](StunWriter& writer) { peer_address(writer, kPeer1); }, end)
              .code == 437U);
    CHECK(alice
              .request(
                  *harness.server, harness.output, kStunMethodChannelbind,
                  [](StunWriter& writer)
                  {
                      REQUIRE(turn_add_channel_number(writer, 0x4000U));
                      peer_address(writer, kPeer1);
                  },
                  end)
              .code == 437U);
    CHECK((harness.output.ends == 1U && harness.relays.closed == 1U));
    const u8 data[2] = {1U, 2U};
    harness.server->on_client(0U, kClientA, Indication(kPeer1, data).span(), Ecn::NotEct, end);
    CHECK(harness.output.peer_count == 0U);
    const Client::Answer again = alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, end);
    CHECK((again.reply.kind == StunReplyKind::Accepted && harness.server->allocations() == 1U));
    // A refresh just before the end keeps it.
    const Client::Answer kept = alice.request(
        *harness.server, harness.output, kStunMethodRefresh, [](StunWriter&) {},
        end + (kTurnDefaultLifetimeS * kSecond) - 1U);
    CHECK(kept.reply.kind == StunReplyKind::Accepted);
}

TEST_CASE("TURN server: no allocation or channel for a client behind Teredo or 6to4", "[net][turn][net-reach]")
{
    Harness harness;
    const u8 teredo[16] = {0x20U, 0x01U, 0U, 0U, 0x41U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U};
    const u8 six_to_four[16] = {0x20U, 0x02U, 0xC6U, 0x33U, 0x64U, 0x07U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U};
    Client tunnelled(Endpoint{IpAddress::v6(teredo), 40000U}, "alice", "wonderland");
    Client relayed(Endpoint{IpAddress::v6(six_to_four), 40000U}, "bob", "builder");
    CHECK(tunnelled.request(*harness.server, harness.output, kStunMethodAllocate, udp, kSecond).code == 403U);
    CHECK(relayed
              .request(
                  *harness.server, harness.output, kStunMethodChannelbind,
                  [](StunWriter& writer)
                  {
                      REQUIRE(turn_add_channel_number(writer, 0x4000U));
                      peer_address(writer, kPeer1);
                  },
                  kSecond)
              .code == 403U);
    CHECK(harness.server->allocations() == 0U);
    // Any other IPv6 client is served.
    Client native(Endpoint{IpAddress::v6(kV6Peer), 40000U}, "alice", "wonderland");
    CHECK(native.request(*harness.server, harness.output, kStunMethodAllocate, udp, kSecond).reply.kind ==
          StunReplyKind::Accepted);
}
