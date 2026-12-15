// crd-net -- TURN (NET-REACH; docs/design/network-foundation.md#turn): the long-term mechanism's server (RFC 8489
// section 9.2.4) against the STUN client and crafted requests, TURN's wire (ChannelData and the typed attributes), the
// peer policy, and the server (RFC 8656 sections 5 to 12) driven by long-term clients: allocations single and dual,
// retransmissions, every Allocate check in order, reservations, lifetimes, refreshes and deletion, permissions, Send
// and Data, channels both ways, ICMP, the user's rate, quotas, capacity, expiry and accounting.

#include "turn_fixture.hpp"

#include <crd/crypto/provider.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/net/turn.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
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
using crd::net::testing::AnswerForge;
using crd::net::testing::auth_config;
using crd::net::testing::kRealm;
using crd::net::testing::same;
using crd::net::testing::text;

constexpr u64 kSecond = 1'000'000'000U;
constexpr u64 kMs = 1'000'000U;
constexpr u64 kTa = 50U * kMs; // RFC 8445 section 14.2's default Ta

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
    // Wrapped in place (S92): the data already behind the header's room, the header written over that room alone.
    u8 wrapped[4U + sizeof(data)] = {0xEEU, 0xEEU, 0xEEU, 0xEEU, 1U, 2U, 3U, 4U, 5U};
    REQUIRE(turn_wrap_channel_data(0x4ABCU, wrapped));
    CHECK((turn_read_channel_data(wrapped, read) && read.channel == 0x4ABCU && same(read.data, data)));
    REQUIRE(turn_wrap_channel_data(0x4000U, Span<u8>(wrapped, 4U)));
    CHECK((turn_read_channel_data(ConstSpan<u8>(wrapped, 4U), read) && read.data.empty()));
    u8 untouched[4U + sizeof(data)] = {0xEEU, 0xEEU, 0xEEU, 0xEEU};
    CHECK(!turn_wrap_channel_data(0x3FFFU, untouched));
    CHECK(!turn_wrap_channel_data(0x5000U, untouched));
    CHECK(!turn_wrap_channel_data(0x4000U, Span<u8>(untouched, 3U)));
    CHECK((untouched[0] == 0xEEU && untouched[1] == 0xEEU && untouched[2] == 0xEEU && untouched[3] == 0xEEU));
    static u8 longest[4U + 0x10000U];
    CHECK(turn_wrap_channel_data(0x4000U, Span<u8>(longest, 4U + 0xFFFFU)));
    CHECK((longest[2] == 0xFFU && longest[3] == 0xFFU));
    CHECK(!turn_wrap_channel_data(0x4000U, Span<u8>(longest)));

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

TEST_CASE("TURN: messages framed on a stream, ChannelData padded (RFC 8489 6.2.2, RFC 8656 12.5)",
          "[net][turn][net-reach]")
{
    const auto frame = [](ConstSpan<u8> stream, TurnFrameKind kind, usize bytes)
    {
        const TurnFrame read = turn_frame(stream);
        return read.kind == kind && read.bytes == bytes;
    };
    // A stream of three messages: ChannelData of 5 bytes (8 with its padding), a Binding request, an empty
    // ChannelData message.
    u8 stream[64] = {};
    const u8 data[5] = {1U, 2U, 3U, 4U, 5U};
    REQUIRE(turn_write_channel_data(0x4001U, data, stream) == 9U);
    CHECK((turn_stream_bytes(9U) == 12U && turn_stream_bytes(12U) == 12U && turn_stream_bytes(0U) == 0U));
    StunId id;
    REQUIRE(stun_new_id(id));
    StunWriter writer(Span<u8>(stream + 12U, 32U), kStunMethodBinding, StunClass::Request, id);
    REQUIRE(writer.add(kStunAttributeSoftware, text("abc")));
    const usize request = writer.bytes().size();
    REQUIRE(request == 28U);
    REQUIRE(turn_write_channel_data(0x4FFFU, {}, Span<u8>(stream + 40U, 4U)) == 4U);
    const ConstSpan<u8> all(stream, 44U);
    // Each prefix of a message is Partial, naming the header's bytes until its length is read, then the whole.
    CHECK(frame(all.first(0U), TurnFrameKind::Partial, 4U));
    for (usize size = 1U; size < 12U; ++size)
    {
        CHECK(frame(all.first(size), TurnFrameKind::Partial, (size < 4U) ? 4U : 12U));
    }
    CHECK(frame(all.first(12U), TurnFrameKind::ChannelData, 12U));
    CHECK(frame(all, TurnFrameKind::ChannelData, 12U));
    TurnChannelData read;
    CHECK((turn_read_channel_data(all.first(12U), read) && read.channel == 0x4001U && same(read.data, data)));
    const ConstSpan<u8> second = all.subspan(12U);
    for (usize size = 1U; size < request; ++size)
    {
        CHECK(frame(second.first(size), TurnFrameKind::Partial, (size < 4U) ? kStunHeaderBytes : request));
    }
    CHECK(frame(second, TurnFrameKind::Stun, request));
    StunMessage message;
    CHECK(message.parse(second.first(request)) == StunRefusal::None);
    CHECK(frame(second.subspan(request), TurnFrameKind::ChannelData, 4U));
    // The longest of each: ChannelData of 65535 bytes, padded to 65540; a STUN length of 0xFFFC.
    const u8 longest[4] = {0x40U, 0x00U, 0xFFU, 0xFFU};
    CHECK(frame(longest, TurnFrameKind::Partial, 65540U));
    const u8 longest_stun[8] = {0x00U, 0x01U, 0xFFU, 0xFCU, 0x21U, 0x12U, 0xA4U, 0x42U};
    CHECK(frame(longest_stun, TurnFrameKind::Partial, kStunMaxBytes));
    // What frames nothing, as soon as a byte shows it: the reserved range and every first byte past it; a STUN
    // length that is no whole of fours; another cookie (RFC 3489's header, or bytes out of step).
    const u8 reserved[1] = {0x50U};
    const u8 high[1] = {0xFFU};
    const u8 rtp[1] = {0x80U};
    CHECK((frame(reserved, TurnFrameKind::Invalid, 0U) && frame(high, TurnFrameKind::Invalid, 0U) &&
           frame(rtp, TurnFrameKind::Invalid, 0U)));
    // A TLS record (a ClientHello of 512 bytes) takes the STUN branch and fails its length; a DTLS 1.2 one (epoch 0)
    // passes the length and fails the cookie.
    const u8 tls[5] = {0x16U, 0x03U, 0x01U, 0x02U, 0x00U};
    const u8 dtls[8] = {0x16U, 0xFEU, 0xFDU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
    CHECK((frame(ConstSpan<u8>(tls, 3U), TurnFrameKind::Partial, kStunHeaderBytes) &&
           frame(tls, TurnFrameKind::Invalid, 0U)));
    CHECK((frame(ConstSpan<u8>(dtls, 7U), TurnFrameKind::Partial, kStunHeaderBytes + 0xFD00U) &&
           frame(dtls, TurnFrameKind::Invalid, 0U)));
    const u8 odd[4] = {0x00U, 0x01U, 0x00U, 0x06U};
    CHECK(frame(odd, TurnFrameKind::Invalid, 0U));
    const u8 cookie[8] = {0x00U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x43U};
    CHECK(frame(ConstSpan<u8>(cookie, 7U), TurnFrameKind::Partial, kStunHeaderBytes));
    CHECK(frame(cookie, TurnFrameKind::Invalid, 0U));
    // A STUN message's first byte is judged by its first two bits alone (the type's checks are the reader's).
    const u8 type[8] = {0x3FU, 0xFFU, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U};
    CHECK(frame(type, TurnFrameKind::Partial, kStunHeaderBytes));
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
        history[history_count++ % kHistory] = out;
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
    // The relay opened at `endpoint`, for a test that hands a peer's datagram to it.
    [[nodiscard]] u32 id_of(const Endpoint& endpoint) const
    {
        for (const TurnRelay& relay : history)
        {
            if (relay.endpoint == endpoint && relay.id != kTurnNoRelay)
            {
                return relay.id;
            }
        }
        FAIL("no relay opened there");
        return kTurnNoRelay;
    }

    static constexpr u32 kHistory = 16U;
    TurnRelay history[kHistory];
    u32 history_count = 0U;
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
            transaction.start(id, method, false, 500'000'000U, StunTimers{}, now_ns);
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
    // DONT-FRAGMENT sets DF from an IPv4 client to an IPv4 peer alone (section 14); to IPv6 it is ignored (section
    // 13), as it is from an IPv6 client to either family.
    const u8 bytes[3] = {7U, 8U, 9U};
    harness.server->on_client(0U, kClientA, Indication(kPeer1, bytes, true).span(), Ecn::NotEct, now);
    REQUIRE(harness.output.peer_count == 1U);
    CHECK(harness.output.last_peer().dont_fragment);
    harness.server->on_client(0U, kClientA, Indication(kPeer6, bytes, true).span(), Ecn::NotEct, now);
    REQUIRE(harness.output.peer_count == 2U);
    CHECK((harness.output.last_peer().to == kPeer6 && !harness.output.last_peer().dont_fragment));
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
    // Three Sends of three bytes: the two DONT-FRAGMENT ones and the one after IPv4's deletion.
    CHECK((harness.output.ended.to_peer_datagrams == 3U && harness.output.ended.to_peer_bytes == 9U &&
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

TEST_CASE("TURN server: a stream connection's close ends its allocation, and padded ChannelData relays",
          "[net][turn][net-reach]")
{
    Harness harness;
    Client alice(kClientA, "alice", "wonderland");
    u64 now = kSecond;
    REQUIRE(alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).reply.kind ==
            StunReplyKind::Accepted);
    const auto bind = [&]
    {
        return alice
            .request(
                *harness.server, harness.output, kStunMethodChannelbind,
                [](StunWriter& writer)
                {
                    REQUIRE(turn_add_channel_number(writer, 0x4000U));
                    peer_address(writer, kPeer1);
                },
                now)
            .code;
    };
    REQUIRE(bind() == 0U);
    // ChannelData as a stream carries it, its padding included (section 12.6).
    const u8 data[3] = {9U, 8U, 7U};
    u8 message[8] = {};
    REQUIRE(turn_write_channel_data(0x4000U, data, message) == 7U);
    REQUIRE(turn_frame(message).kind == TurnFrameKind::ChannelData);
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(message, turn_stream_bytes(7U)), Ecn::NotEct, now);
    REQUIRE(harness.output.peer_count == 1U);
    CHECK(same(harness.output.last_peer().span(), data));
    // Another 5-tuple's close, on this listener or the same client's on another, ends nothing.
    const TurnServerCounters& counters = harness.server->counters();
    harness.server->on_closed(0U, kClientB, now);
    harness.server->on_closed(1U, kClientA, now);
    CHECK((harness.server->allocations() == 1U && counters.closed == 0U && harness.output.ends == 0U));
    // Its own ends the allocation: the relay closed, the use reported, nothing relayed either way after it.
    now += kSecond;
    const usize answers = harness.output.client_count;
    harness.server->on_closed(0U, kClientA, now);
    CHECK((harness.server->allocations() == 0U && counters.closed == 1U && counters.ended == 1U));
    CHECK((harness.output.ends == 1U && harness.output.ended.ended_ns == now &&
           harness.output.ended.to_peer_bytes == 3U));
    CHECK((harness.relays.opened == 1U && harness.relays.closed == 1U && harness.relays.last_closed == 100U));
    harness.server->on_client(0U, kClientA, ConstSpan<u8>(message, 8U), Ecn::NotEct, now);
    harness.server->on_peer(100U, kPeer1, data, Ecn::NotEct, now);
    CHECK((harness.output.peer_count == 1U && harness.output.client_count == answers));
    CHECK(counters.no_allocation == 2U);
    // A close again, or of a 5-tuple with none, is nothing; a new connection on the 5-tuple allocates afresh.
    harness.server->on_closed(0U, kClientA, now);
    CHECK((counters.closed == 1U && harness.output.ends == 1U));
    REQUIRE(alice.request(*harness.server, harness.output, kStunMethodAllocate, udp, now).reply.kind ==
            StunReplyKind::Accepted);
    CHECK(bind() == 0U);
    CHECK(harness.server->allocations() == 1U);
    // Closed past its lifetime before the timers ran, it ends as expired: no close counted.
    const u64 expiry = now + (kTurnDefaultLifetimeS * kSecond);
    harness.server->on_closed(0U, kClientA, expiry + kSecond);
    CHECK((harness.server->allocations() == 0U && harness.output.ends == 2U && counters.closed == 1U &&
           counters.ended == 2U));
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
    const Endpoint native_address{IpAddress::v6(kV6Peer), 40000U};
    Client native(native_address, "alice", "wonderland");
    CHECK(native.request(*harness.server, harness.output, kStunMethodAllocate, udp, kSecond).reply.kind ==
          StunReplyKind::Accepted);
    // Its IPv4 relaying translates between the families: DONT-FRAGMENT is ignored (section 13.3).
    REQUIRE(native
                .request(
                    *harness.server, harness.output, kStunMethodCreatepermission,
                    [](StunWriter& writer) { peer_address(writer, kPeer1); }, kSecond)
                .reply.kind == StunReplyKind::Accepted);
    const u8 bytes[2] = {1U, 2U};
    harness.server->on_client(0U, native_address, Indication(kPeer1, bytes, true).span(), Ecn::NotEct, kSecond);
    REQUIRE(harness.output.peer_count == 1U);
    CHECK(!harness.output.last_peer().dont_fragment);
}

// ---- The client (RFC 8656 sections 6 to 12) against the server ----

namespace
{
const Endpoint kServerAddress{IpAddress::v4(192U, 0U, 2U, 100U), 3478U};
const Endpoint kRelay4{IpAddress::v4(192U, 0U, 2U, 1U), 49152U};
constexpr u32 kSockets = 8U;

class Wire;

// What the application above one client sees.
class Application final : public TurnClientOutput
{
public:
    void to_server(u32 socket, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept override;

    void on_data(const Endpoint& peer, ConstSpan<u8> data, Ecn ecn) noexcept override
    {
        ++data_count;
        last_peer = peer;
        last_ecn = ecn;
        last_size = (data.size() < sizeof(last_data)) ? data.size() : sizeof(last_data);
        if (last_size != 0U)
        {
            std::memcpy(last_data, data.data(), last_size);
        }
    }

    void on_icmp(const Endpoint& peer, const TurnIcmp& icmp) noexcept override
    {
        ++icmp_count;
        last_peer = peer;
        last_icmp = icmp;
    }

    void on_state(TurnClientState state) noexcept override
    {
        last_state = state;
        ++state_count;
    }

    void on_permission(const IpAddress& peer, const TurnError& error) noexcept override
    {
        last_permission = peer;
        last_error = error;
        if (error.code == 0U && error.outcome == StunOutcome::Pending)
        {
            ++lapsed_permissions;
            return;
        }
        ++((error.code == 0U && error.outcome == StunOutcome::Answered) ? permissions : refused_permissions);
    }

    void on_channel(const Endpoint& peer, u16 channel, const TurnError& error) noexcept override
    {
        last_peer = peer;
        last_channel = channel;
        last_error = error;
        ++((error.code == 0U && error.outcome == StunOutcome::Answered) ? channels : refused_channels);
    }

    // A pace as an ICE session's (RFC 8445 sections 5.1.1.2 and 14.2): a retry waits until `ta_next` (a test sets it
    // where the session's Ta slot would end), each retry moving it `ta_ns` on; any new transaction waits `floor_ns`
    // after the last one. Without either, every one goes at once.
    bool pace(TurnPace kind, u64 now_ns) noexcept override;
    [[nodiscard]] u64 pace_at_ns(TurnPace kind) const noexcept override
    {
        return (kind == TurnPace::Retry && ta_next > floor_next) ? ta_next : floor_next;
    }

    Wire* wire = nullptr;
    u32 data_count = 0U;
    Endpoint last_peer;
    Ecn last_ecn = Ecn::NotEct;
    u8 last_data[256] = {};
    usize last_size = 0U;
    u32 icmp_count = 0U;
    TurnIcmp last_icmp;
    TurnClientState last_state = TurnClientState::Idle;
    u32 state_count = 0U;
    IpAddress last_permission;
    TurnError last_error;
    u16 last_channel = 0U;
    u32 permissions = 0U;
    u32 refused_permissions = 0U;
    u32 lapsed_permissions = 0U; // a wanted one's lifetime passed unrefreshed: asked again
    u32 channels = 0U;
    u32 refused_channels = 0U;
    u64 ta_ns = 0U;
    u64 floor_ns = 0U;
    u64 ta_next = 0U;
    u64 floor_next = 0U;
    u32 asks[2] = {};   // TurnPace::New, TurnPace::Retry
    u32 grants[2] = {}; // of them, let go
    // Each new transaction the client sent (a request whose ID went never before): when, its method and its pace.
    struct Start
    {
        StunId id;
        u64 at = 0U;
        u16 method = 0U;
        TurnPace pace = TurnPace::New;
    };
    Start starts[64] = {};
    u32 start_count = 0U;
    u32 ungranted = 0U; // a new transaction no grant let go at that instant
    TurnPace granted = TurnPace::New;
    u64 granted_at = kNeverNs;
};

// The 5-tuples between clients and a server, with peers behind the relays: every datagram queued with a delivery
// time, lost, duplicated and delayed (so reordered) as drawn from a seed. Client socket s is 198.51.100.7, port
// 41000 + s, unless a test gives it another address.
class Wire final : public TurnServerOutput
{
public:
    explicit Wire(TurnServerConfig server_config = TurnServerConfig{}, StunLongTermConfig auth = auth_config())
        : config(server_config)
    {
        config.auth = auth;
        for (u32 socket = 0U; socket < kSockets; ++socket)
        {
            addresses[socket] = Endpoint{IpAddress::v4(198U, 51U, 100U, 7U), static_cast<u16>(41000U + socket)};
        }
        restart_server();
    }
    ~Wire() override
    {
        delete server;
        delete[] m_packets;
        delete[] m_log;
    }
    Wire(const Wire&) = delete;
    Wire& operator=(const Wire&) = delete;

    // A new server in place of the old: every allocation, nonce secret and relay forgotten.
    void restart_server()
    {
        delete server;
        server = new TurnServer(*crd::memory::default_allocator(), config, relays, *this);
        REQUIRE(server->ready());
    }

    [[nodiscard]] static TurnClientConfig client_config(const char* user = "alice", const char* password = "wonderland")
    {
        TurnClientConfig out;
        out.server = kServerAddress;
        out.stun.mechanism = StunMechanism::LongTerm;
        out.stun.username = text(user);
        out.stun.password = text(password);
        return out;
    }

    void attach(u32 socket, TurnClient& client, Application& application)
    {
        REQUIRE(client.ready());
        clients[socket] = &client;
        application.wire = this;
    }

    void queue(bool to_server, u32 socket, ConstSpan<u8> bytes, Ecn ecn)
    {
        if (bytes.size() > sizeof(Packet::bytes))
        {
            ++faults;
            return;
        }
        if (to_server)
        {
            // A retransmission is the same request byte for byte (RFC 8489 section 6.2.1).
            for (u32 back = 1U; back <= kLog && back <= m_log_count && bytes.size() >= kStunHeaderBytes; ++back)
            {
                const Sent& earlier = m_log[(m_log_count - back) % kLog];
                const bool same_id = earlier.size >= kStunHeaderBytes && bytes[0] < 4U &&
                                     std::memcmp(earlier.bytes + 8U, bytes.data() + 8U, kStunIdBytes) == 0;
                if (same_id && (stream || earlier.size != bytes.size() ||
                                std::memcmp(earlier.bytes, bytes.data(), bytes.size()) != 0))
                {
                    ++faults; // over a stream nothing goes twice (RFC 8489 section 6.2.2)
                }
            }
            StunMessage request;
            if (request.parse(bytes) == StunRefusal::None && request.klass() == StunClass::Request &&
                request.method() < kMethods)
            {
                ++requests[request.method()];
            }
            // Over a stream each write is one whole message, padded, and nothing carries ECN (RFC 8656 12.5, 15).
            const TurnFrame frame = turn_frame(bytes);
            const bool whole = frame.kind != TurnFrameKind::Partial && frame.kind != TurnFrameKind::Invalid &&
                               frame.bytes == bytes.size();
            faults += (stream && (!whole || ecn != Ecn::NotEct)) ? 1U : 0U;
            Sent& sent = m_log[m_log_count++ % kLog];
            std::memcpy(sent.bytes, bytes.data(), bytes.size());
            sent.size = bytes.size();
            sent.socket = socket;
            if (drop_to_server)
            {
                return;
            }
        }
        if (draw() % 1000U < loss_permille)
        {
            ++lost;
            return;
        }
        const u32 copies = (draw() % 1000U < duplicate_permille) ? 2U : 1U;
        for (u32 copy = 0U; copy < copies; ++copy)
        {
            Packet* free = nullptr;
            for (Packet& packet : Span<Packet>(m_packets, kPackets))
            {
                free = (free == nullptr && !packet.live) ? &packet : free;
            }
            if (free == nullptr)
            {
                ++faults;
                return;
            }
            std::memcpy(free->bytes, bytes.data(), bytes.size());
            free->size = bytes.size();
            free->due_ns = now + latency_ns + ((jitter_ns != 0U) ? draw() % jitter_ns : 0U);
            free->socket = socket;
            free->to_server = to_server;
            free->ecn = ecn;
            free->live = true;
        }
    }

    void to_client(u16 listener, const Endpoint& client, ConstSpan<u8> bytes, Ecn ecn) noexcept override
    {
        if (drop_to_clients)
        {
            return;
        }
        StunMessage message;
        if (drop_answer_to != 0U && message.parse(bytes) == StunRefusal::None && message.method() == drop_answer_to)
        {
            drop_answer_to = 0U; // this one answer lost
            return;
        }
        for (u32 socket = 0U; socket < kSockets; ++socket)
        {
            if (listener != listener_of(socket) || !(addresses[socket] == client))
            {
                continue;
            }
            const ConstSpan<u8> answer = forge.rewrite(bytes, faults);
            if (!stream)
            {
                queue(false, socket, answer, ecn);
                return;
            }
            // The server host's write: padded to four, without ECN (sections 12.5 and 16).
            u8 padded[2048] = {};
            const usize size = turn_stream_bytes(answer.size());
            faults += (size > sizeof(padded)) ? 1U : 0U;
            if (size <= sizeof(padded))
            {
                std::memcpy(padded, answer.data(), answer.size());
                queue(false, socket, ConstSpan<u8>(padded, size), Ecn::NotEct);
            }
            return;
        }
        ++faults; // an answer to no client
    }

    // Over a stream, socket s is a connection of its own, the server's listener 8 + s as a host numbers it.
    [[nodiscard]] u16 listener_of(u32 socket) const { return stream ? static_cast<u16>(8U + socket) : u16{0U}; }

    // Over a stream, client `socket`'s connection ends: both ends learn it, and what was on its way is lost.
    void close(u32 socket)
    {
        REQUIRE(stream);
        for (Packet& packet : Span<Packet>(m_packets, kPackets))
        {
            packet.live = packet.live && packet.socket != socket;
        }
        server->on_closed(listener_of(socket), addresses[socket], now);
        if (clients[socket] != nullptr)
        {
            clients[socket]->on_closed(socket);
        }
    }

    void to_peer(u32 relay, const Endpoint& peer, ConstSpan<u8> bytes, Ecn ecn, bool dont_fragment) noexcept override
    {
        ++peer_count;
        peer_relay = relay;
        peer_to = peer;
        peer_ecn = ecn;
        peer_dont_fragment = dont_fragment;
        peer_size = (bytes.size() < sizeof(peer_bytes)) ? bytes.size() : sizeof(peer_bytes);
        if (peer_size != 0U)
        {
            std::memcpy(peer_bytes, bytes.data(), peer_size);
        }
    }

    // A peer's datagram to relayed address `relayed`.
    void from_peer(const Endpoint& relayed, const Endpoint& peer, ConstSpan<u8> bytes, Ecn ecn = Ecn::NotEct)
    {
        server->on_peer(relays.id_of(relayed), peer, bytes, ecn, now);
    }

    // Runs until `until_ns`: deliveries in time order, the clients' and the server's timers when due.
    void run(u64 until_ns)
    {
        for (u32 step = 0U; step < 1'000'000U; ++step)
        {
            REQUIRE(faults == 0U);
            u64 next = until_ns;
            for (TurnClient* client : clients)
            {
                if (client != nullptr)
                {
                    const u64 due = client->on_timers(now);
                    REQUIRE(due > now);
                    next = (due < next) ? due : next;
                }
            }
            const u64 server_due = server->on_timers(now);
            next = (server_due > now && server_due < next) ? server_due : next;
            Packet* earliest = nullptr;
            for (Packet& packet : Span<Packet>(m_packets, kPackets))
            {
                const bool sooner = earliest == nullptr || packet.due_ns < earliest->due_ns;
                earliest = (packet.live && sooner) ? &packet : earliest;
            }
            if (earliest != nullptr && earliest->due_ns <= next)
            {
                now = (earliest->due_ns > now) ? earliest->due_ns : now;
                deliver(*earliest);
                continue;
            }
            now = next;
            if (now >= until_ns)
            {
                return;
            }
        }
        FAIL("the wire did not settle");
    }

    // The newest datagram on its way to client `socket`, taken off the wire.
    [[nodiscard]] ConstSpan<u8> answer_to(u32 socket)
    {
        Packet* newest = nullptr;
        for (Packet& packet : Span<Packet>(m_packets, kPackets))
        {
            const bool later = newest == nullptr || packet.due_ns >= newest->due_ns;
            newest = (packet.live && !packet.to_server && packet.socket == socket && later) ? &packet : newest;
        }
        REQUIRE(newest != nullptr);
        newest->live = false;
        return ConstSpan<u8>(newest->bytes, newest->size);
    }

    // The newest message of `klass` (a request unless named) a client sent with `method`.
    [[nodiscard]] StunMessage sent(u16 method, u32 skip = 0U, StunClass klass = StunClass::Request) const
    {
        for (u32 back = 1U; back <= kLog && back <= m_log_count; ++back)
        {
            const Sent& entry = m_log[(m_log_count - back) % kLog];
            StunMessage message;
            if (message.parse(ConstSpan<u8>(entry.bytes, entry.size)) == StunRefusal::None &&
                message.method() == method && message.klass() == klass && skip-- == 0U)
            {
                StunMessage out;
                REQUIRE(out.parse(ConstSpan<u8>(entry.bytes, entry.size)) == StunRefusal::None);
                return out;
            }
        }
        FAIL("no such request");
        return {};
    }

    TurnServerConfig config;
    Relays relays;
    TurnServer* server = nullptr;
    TurnClient* clients[kSockets] = {};
    Endpoint addresses[kSockets];
    u64 now = kSecond;
    bool stream = false; // each socket a TCP connection to the server: in order, never lost or duplicated
    u64 latency_ns = 10'000'000U;
    u64 jitter_ns = 0U;
    u32 loss_permille = 0U;
    u32 duplicate_permille = 0U;
    u64 seed = 0x9E3779B97F4A7C15U;
    u32 lost = 0U;
    u32 faults = 0U; // a datagram too large, a full wire, an answer to no client, a datagram to another server
    bool drop_to_server = false;
    bool drop_to_clients = false; // every answer the server sends is lost
    u16 drop_answer_to = 0U;      // the next answer to a request of this method is lost
    static constexpr u16 kMethods = 16U;
    u32 requests[kMethods] = {}; // the requests the clients sent, by method, retransmissions included
    AnswerForge forge; // the server's successes turned into errors (section 12.3's out-of-sync server's 400, a 500)
    u32 peer_count = 0U;
    u32 peer_relay = kTurnNoRelay;
    Endpoint peer_to;
    Ecn peer_ecn = Ecn::NotEct;
    bool peer_dont_fragment = false;
    u8 peer_bytes[256] = {};
    usize peer_size = 0U;

private:
    struct Packet
    {
        u8 bytes[2048] = {};
        usize size = 0U;
        u64 due_ns = 0U;
        u32 socket = 0U;
        bool to_server = false;
        Ecn ecn = Ecn::NotEct;
        bool live = false;
    };
    struct Sent
    {
        u8 bytes[2048] = {};
        usize size = 0U;
        u32 socket = 0U;
    };

    u64 draw()
    {
        seed ^= seed << 13U;
        seed ^= seed >> 7U;
        seed ^= seed << 17U;
        return seed;
    }

    void deliver(Packet& packet)
    {
        Packet copy = packet;
        packet.live = false;
        const ConstSpan<u8> bytes(copy.bytes, copy.size);
        if (copy.to_server)
        {
            server->on_client(listener_of(copy.socket), addresses[copy.socket], bytes, copy.ecn, now);
        }
        else if (clients[copy.socket] != nullptr)
        {
            clients[copy.socket]->on_datagram(copy.socket, kServerAddress, bytes, copy.ecn, now);
        }
    }

    static constexpr u32 kLog = 32U;
    static constexpr u32 kPackets = 256U;
    Packet* m_packets = new Packet[kPackets]; // on the heap: two wires overflow a test's stack
    Sent* m_log = new Sent[kLog];
    u32 m_log_count = 0U;
};

void Application::to_server(u32 socket, const Endpoint& server, ConstSpan<u8> bytes, Ecn ecn) noexcept
{
    wire->faults += (server == kServerAddress) ? 0U : 1U;
    StunMessage message;
    bool repeat = false;
    if (message.parse(bytes) == StunRefusal::None && message.klass() == StunClass::Request)
    {
        for (u32 index = 0U; index < start_count; ++index)
        {
            repeat = repeat || starts[index].id == message.id();
        }
        if (!repeat && start_count < 64U)
        {
            // Each new transaction is the one its grant let go at this instant (a grant is spent by one).
            ungranted += (granted_at == wire->now) ? 0U : 1U;
            starts[start_count++] = Start{message.id(), wire->now, message.method(), granted};
            granted_at = kNeverNs;
        }
    }
    wire->queue(true, socket, bytes, ecn);
}

// A copy of the newest `method` request client 0 sent with a byte of its USERNAME altered, from that client's address,
// as anyone on the path could send it: the server's 401 to it, unauthenticated, goes back under the request's ID.
void deliver_altered(Wire& wire, u16 method)
{
    const StunMessage sent = wire.sent(method);
    StunAttribute username;
    REQUIRE(sent.find(kStunAttributeUsername, username));
    u8 altered[512] = {};
    REQUIRE(sent.bytes().size() <= sizeof(altered));
    std::memcpy(altered, sent.bytes().data(), sent.bytes().size());
    const usize at = static_cast<usize>(username.value.data() - sent.bytes().data());
    altered[at] = static_cast<u8>(altered[at] ^ 0x01U);
    wire.server->on_client(0U, wire.addresses[0], ConstSpan<u8>(altered, sent.bytes().size()), Ecn::NotEct, wire.now);
}

bool Application::pace(TurnPace kind, u64 now_ns) noexcept
{
    const u32 index = (kind == TurnPace::Retry) ? 1U : 0U;
    ++asks[index];
    if (now_ns < pace_at_ns(kind))
    {
        return false;
    }
    ++grants[index];
    floor_next = now_ns + floor_ns;
    ta_next = (kind == TurnPace::Retry) ? now_ns + ta_ns : ta_next;
    granted = kind;
    granted_at = now_ns;
    return true;
}

// A client on socket 0 of `wire`, allocated.
struct Allocated
{
    explicit Allocated(Wire& wire_in, TurnClientConfig config = Wire::client_config(), u32 socket = 0U)
        : wire(wire_in), client(*crd::memory::default_allocator(), config, application)
    {
        wire.attach(socket, client, application);
        start_ns = wire.now;
        REQUIRE(client.allocate(socket, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        REQUIRE(client.state() == TurnClientState::Allocated);
    }

    Wire& wire;
    Application application;
    TurnClient client;
    u64 start_ns = 0U;
};

[[nodiscard]] u16 password_algorithm(const StunMessage& message)
{
    StunAttribute attribute;
    REQUIRE(message.find(kStunAttributePasswordAlgorithm, attribute));
    REQUIRE(attribute.value.size() >= 2U);
    return static_cast<u16>((u16{attribute.value[0]} << 8U) | attribute.value[1]);
}

[[nodiscard]] bool has(const StunMessage& message, u16 type)
{
    StunAttribute attribute;
    return message.find(type, attribute);
}
} // namespace

TEST_CASE("TURN client: an allocation refreshed a minute before it expires, its nonce renewed, then deleted",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    Allocated a(wire);
    TurnClient& client = a.client;
    CHECK(a.application.last_state == TurnClientState::Allocated);
    CHECK(client.relayed(AddressFamily::V4) == kRelay4);
    CHECK(client.relayed(AddressFamily::V6).port == 0U);
    CHECK(client.mapped() == wire.addresses[0]);
    CHECK(client.token().empty());
    CHECK(!client.dont_fragment());
    CHECK(client.allocate(0U, wire.now) == TurnStart::Busy);
    CHECK(wire.server->allocations() == 1U);
    // The 401's challenge, then the authenticated Allocate: REQUESTED-TRANSPORT UDP, no family attribute.
    CHECK(client.counters().requests == 2U);
    const StunMessage allocate = wire.sent(kStunMethodAllocate);
    StunAttribute attribute;
    u8 protocol = 0U;
    CHECK((allocate.find(kStunAttributeRequestedTransport, attribute) && turn_read_transport(attribute, protocol) &&
           protocol == kTurnProtocolUdp));
    CHECK(!has(allocate, kStunAttributeRequestedAddressFamily));
    CHECK(!has(allocate, kStunAttributeLifetime));
    // Its lifetime counts from the first send; the refresh goes a minute before the end.
    CHECK(client.expiry_ns() == a.start_ns + 600U * kSecond);
    wire.run(a.start_ns + 539U * kSecond);
    CHECK(client.counters().requests == 2U);
    wire.run(a.start_ns + 541U * kSecond);
    CHECK(client.counters().requests == 3U);
    CHECK(client.expiry_ns() == a.start_ns + 1140U * kSecond);
    // Three hours: the server's nonce (an hour at most) goes stale and is renewed by 438 on the way.
    wire.run(a.start_ns + 3U * 3600U * kSecond);
    CHECK(client.state() == TurnClientState::Allocated);
    CHECK(wire.server->allocations() == 1U);
    CHECK(client.counters().requests >= 20U);
    CHECK(client.counters().retransmissions == 0U);
    client.release(wire.now);
    CHECK(client.state() == TurnClientState::Deleting);
    StunAttribute lifetime;
    u32 seconds = 1U;
    CHECK((wire.sent(kStunMethodRefresh).find(kStunAttributeLifetime, lifetime) &&
           turn_read_lifetime(lifetime, seconds) && seconds == 0U));
    wire.run(wire.now + kSecond);
    CHECK(client.state() == TurnClientState::Idle);
    CHECK(client.end() == TurnEnd::Deleted);
    CHECK(wire.server->allocations() == 0U);
    CHECK(client.relayed(AddressFamily::V4).port == 0U);
    // A new allocation on the same 5-tuple.
    REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
    wire.run(wire.now + kSecond);
    CHECK(client.state() == TurnClientState::Allocated);
}

TEST_CASE("TURN client: SHA-256 whenever the server offers it beside MD5 (section 6)",
          "[net][turn][turn-client][net-reach]")
{
    const u16 md5_first[] = {kStunPasswordMd5, kStunPasswordSha256};
    Wire wire(TurnServerConfig{}, auth_config(false, md5_first));
    Allocated a(wire);
    CHECK(password_algorithm(wire.sent(kStunMethodAllocate)) == kStunPasswordSha256);
    // The server's list is MD5 first: a STUN client that takes the list's order picks MD5.
    StunClientConfig plain;
    plain.mechanism = StunMechanism::LongTerm;
    plain.username = text("alice");
    plain.password = text("wonderland");
    StunClient stun(plain);
    StunAttempt attempt;
    StunTransaction transaction;
    StunId id;
    REQUIRE(stun_new_id(id));
    u8 bytes[1024] = {};
    StunWriter first(bytes, kStunMethodAllocate, StunClass::Request, id);
    REQUIRE(turn_add_transport(first, kTurnProtocolUdp));
    REQUIRE(stun.seal(first, attempt));
    transaction.start(id, kStunMethodAllocate, false, kSecond, StunTimers{}, wire.now);
    wire.addresses[5] = Endpoint{IpAddress::v4(198U, 51U, 100U, 9U), 41005U};
    wire.latency_ns = 0U;
    wire.server->on_client(0U, wire.addresses[5], first.bytes(), Ecn::NotEct, wire.now);
    StunMessage challenge;
    REQUIRE(challenge.parse(wire.answer_to(5U)) == StunRefusal::None);
    REQUIRE(stun.on_response(attempt, transaction, challenge, wire.now).kind == StunReplyKind::Retry);
    StunWriter second(bytes, kStunMethodAllocate, StunClass::Request, id);
    REQUIRE(stun.seal(second, attempt));
    StunMessage sealed;
    REQUIRE(sealed.parse(second.bytes()) == StunRefusal::None);
    CHECK(password_algorithm(sealed) == kStunPasswordMd5);
}

TEST_CASE("TURN client: a wanted permission whose refreshes go unanswered is reported lapsed at its end, asked again "
          "and reported installed by the answer that comes, a ChannelBind's included",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    Allocated a(wire);
    TurnClient& client = a.client;
    Application& app = a.application;
    const u8 hello[] = {1U, 2U, 3U};
    SECTION("its CreatePermission's answers lost from just before its refresh to past its end")
    {
        const u64 asked = wire.now;
        REQUIRE(client.permit(kPeer1.address, wire.now));
        wire.run(wire.now + kSecond);
        REQUIRE(app.permissions == 1U);
        wire.run(asked + 239U * kSecond);
        wire.drop_to_clients = true;
        wire.run(asked + 299U * kSecond);
        CHECK(client.permitted(kPeer1.address, wire.now));
        CHECK(app.lapsed_permissions == 0U);
        wire.run(asked + 301U * kSecond);
        CHECK_FALSE(client.permitted(kPeer1.address, wire.now));
        CHECK(app.lapsed_permissions == 1U);
        CHECK(app.last_permission == kPeer1.address);
        CHECK(app.refused_permissions == 0U);
        CHECK(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::NoPermission);
        // Still asked for: the next answer installs it, reported once; the lapse once.
        wire.drop_to_clients = false;
        wire.run(wire.now + 60U * kSecond);
        CHECK(client.permitted(kPeer1.address, wire.now));
        CHECK(app.permissions == 2U);
        CHECK(app.lapsed_permissions == 1U);
        CHECK(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::Sent);
        CHECK(client.state() == TurnClientState::Allocated);
    }
    SECTION("forgotten, it runs out unreported: no one wants it")
    {
        REQUIRE(client.permit(kPeer1.address, wire.now));
        wire.run(wire.now + kSecond);
        client.forget(kPeer1.address);
        wire.run(wire.now + 301U * kSecond);
        CHECK_FALSE(client.permitted(kPeer1.address, wire.now));
        CHECK(app.lapsed_permissions == 0U);
        CHECK(app.permissions == 1U);
    }
    SECTION("its CreatePermission's answer lost and its peer's ChannelBind answered: installed by that (section "
            "12.3), reported once")
    {
        wire.drop_answer_to = kStunMethodCreatepermission;
        REQUIRE(client.permit(kPeer1.address, wire.now));
        REQUIRE(client.bind(kPeer1, wire.now) != 0U);
        wire.run(wire.now + 100U * kMs); // both answers due in 20 ms; the CreatePermission's next send in 500 ms
        CHECK(app.channels == 1U);
        CHECK(client.permitted(kPeer1.address, wire.now));
        CHECK(app.permissions == 1U);
        wire.run(wire.now + kSecond);
        CHECK(app.permissions == 1U);
        CHECK(app.lapsed_permissions == 0U);
    }
}

TEST_CASE("TURN client: permissions kept while wanted, Send out, Data in from permitted peers only",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    Allocated a(wire);
    TurnClient& client = a.client;
    Application& app = a.application;
    const u8 hello[] = {1U, 2U, 3U};
    // Section 11.1: no Send before the permission is installed, none to a family without a relayed address.
    CHECK(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::NoPermission);
    CHECK(client.send(kPeer6, hello, Ecn::NotEct, false, wire.now) == TurnSend::Family);
    CHECK(!client.permit(kPeer6.address, wire.now));
    const u64 asked = wire.now;
    REQUIRE(client.permit(kPeer1.address, wire.now));
    CHECK(!client.permitted(kPeer1.address, wire.now));
    wire.run(wire.now + kSecond);
    CHECK(app.permissions == 1U);
    CHECK(app.last_permission == kPeer1.address);
    CHECK(client.permitted(kPeer1.address, wire.now));
    // Sent as a Send indication with the application's ECN; nothing to an unpermitted peer.
    REQUIRE(client.send(kPeer1, hello, Ecn::Ect1, false, wire.now) == TurnSend::Sent);
    wire.run(wire.now + kSecond);
    CHECK(wire.peer_count == 1U);
    CHECK(wire.peer_to == kPeer1);
    CHECK(wire.peer_ecn == Ecn::Ect1);
    CHECK(!wire.peer_dont_fragment);
    CHECK(same(ConstSpan<u8>(wire.peer_bytes, wire.peer_size), hello));
    CHECK(client.send(kPeer2, hello, Ecn::NotEct, false, wire.now) == TurnSend::NoPermission);
    CHECK(client.send(kPeer1, hello, Ecn::NotEct, true, wire.now) == TurnSend::NoDontFragment);
    // A peer's datagram comes back as a Data indication, its ECN kept.
    const u8 reply[] = {9U, 8U};
    wire.from_peer(kRelay4, Endpoint{kPeer1.address, 9999U}, reply, Ecn::Ect0);
    wire.run(wire.now + kSecond);
    CHECK(app.data_count == 1U);
    CHECK(app.last_peer == Endpoint{kPeer1.address, 9999U});
    CHECK(app.last_ecn == Ecn::Ect0);
    CHECK(same(ConstSpan<u8>(app.last_data, app.last_size), reply));
    // Section 11.4: an indication for a peer the client never permitted is dropped, even from the server (a server
    // tricked into a permission the client did not want), and so is one without XOR-PEER-ADDRESS or DATA.
    const auto indication = [](const Endpoint* peer, bool data, u16 extra)
    {
        static u8 bytes[256];
        StunId id;
        REQUIRE(stun_new_id(id));
        StunWriter writer(bytes, kStunMethodData, StunClass::Indication, id);
        if (peer != nullptr)
        {
            REQUIRE(writer.add_address(kStunAttributeXorPeerAddress, *peer, true));
        }
        if (data)
        {
            REQUIRE(writer.add(kStunAttributeData, ConstSpan<u8>(bytes, 0U)));
        }
        if (extra != 0U)
        {
            REQUIRE(writer.add(extra, {}));
        }
        return writer.bytes();
    };
    const TurnClientCounters before = client.counters();
    client.on_datagram(0U, kServerAddress, indication(&kPeer2, true, 0U), Ecn::NotEct, wire.now);
    CHECK(client.counters().no_permission == before.no_permission + 1U);
    client.on_datagram(0U, kServerAddress, indication(nullptr, true, 0U), Ecn::NotEct, wire.now);
    client.on_datagram(0U, kServerAddress, indication(&kPeer1, false, 0U), Ecn::NotEct, wire.now);
    client.on_datagram(0U, kServerAddress, indication(&kPeer1, true, 0x0010U), Ecn::NotEct, wire.now);
    CHECK(client.counters().malformed == before.malformed + 3U);
    // A zero-byte DATA is data (section 11.4).
    client.on_datagram(0U, kServerAddress, indication(&kPeer1, true, 0U), Ecn::NotEct, wire.now);
    CHECK(app.data_count == 2U);
    CHECK(app.last_size == 0U);
    // ICMP comes as a Data indication with ICMP (section 11.6).
    wire.server->on_icmp(wire.relays.id_of(kRelay4), kPeer1, TurnIcmp{3U, 3U, 0U}, wire.now);
    wire.run(wire.now + kSecond);
    CHECK(app.icmp_count == 1U);
    CHECK((app.last_icmp.type == 3U && app.last_icmp.code == 3U));
    CHECK(app.last_peer == kPeer1);
    // Kept: CreatePermission again a minute before the five minutes end, so the peer is never cut off.
    const u64 requests = client.counters().requests;
    wire.run(asked + 239U * kSecond);
    CHECK(client.counters().requests == requests);
    wire.run(asked + 241U * kSecond);
    CHECK(client.counters().requests == requests + 1U);
    wire.run(asked + 3U * 3600U * kSecond);
    CHECK(client.permitted(kPeer1.address, wire.now));
    CHECK(app.permissions == 1U);
    REQUIRE(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::Sent);
    wire.run(wire.now + kSecond);
    CHECK(wire.peer_count == 2U);
    // Forgotten, it runs out unrefreshed: the client stops sending and hearing before the server stops relaying.
    client.forget(kPeer1.address);
    const u64 forgotten = wire.now;
    wire.run(forgotten + 300U * kSecond);
    CHECK(!client.permitted(kPeer1.address, wire.now));
    CHECK(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::NoPermission);
    wire.from_peer(kRelay4, kPeer1, reply);
    wire.run(wire.now + kSecond);
    CHECK(app.data_count == 2U);
    CHECK(wire.server->counters().no_permission == 1U);
}

TEST_CASE("TURN client: channels bound and kept, used both ways, and section 12's quiet time",
          "[net][turn][turn-client][net-reach]")
{
    TurnClientConfig config = Wire::client_config();
    config.channels = 2U;
    Wire wire;
    Allocated a(wire, config);
    TurnClient& client = a.client;
    Application& app = a.application;
    const u8 hello[] = {4U, 5U, 6U, 7U};
    CHECK(client.bind(kPeer6, wire.now) == 0U);
    CHECK(client.bind(Endpoint{kPeer1.address, 0U}, wire.now) == 0U);
    const u64 bound = wire.now;
    const u16 number = client.bind(kPeer1, wire.now);
    CHECK(number == kTurnChannelFirst);
    CHECK(client.bind(kPeer1, wire.now) == number);
    CHECK(client.channel(kPeer1, wire.now) == 0U);
    wire.run(wire.now + kSecond);
    CHECK(app.channels == 1U);
    CHECK(app.last_channel == number);
    CHECK(client.channel(kPeer1, wire.now) == number);
    CHECK(client.permitted(kPeer1.address, wire.now));
    // Bound: ChannelData out, and the peer's datagrams come back as ChannelData on the number.
    REQUIRE(client.send(kPeer1, hello, Ecn::Ect0, false, wire.now) == TurnSend::Sent);
    const u64 to_server = wire.server->counters().to_peer;
    wire.run(wire.now + kSecond);
    CHECK(wire.server->counters().to_peer == to_server + 1U);
    CHECK(wire.peer_to == kPeer1);
    CHECK(same(ConstSpan<u8>(wire.peer_bytes, wire.peer_size), hello));
    wire.from_peer(kRelay4, kPeer1, hello);
    wire.run(wire.now + kSecond);
    CHECK(app.data_count == 1U);
    CHECK(app.last_peer == kPeer1);
    // Another port of the same address has no channel: a Data indication.
    wire.from_peer(kRelay4, Endpoint{kPeer1.address, 1234U}, hello);
    wire.run(wire.now + kSecond);
    CHECK(app.data_count == 2U);
    CHECK(app.last_peer == Endpoint{kPeer1.address, 1234U});
    // ChannelData on a number not bound, or in the reserved range, is dropped.
    u8 stray[8] = {};
    REQUIRE(turn_write_channel_data(static_cast<u16>(number + 1U), hello, stray) == 8U);
    const TurnClientCounters before = client.counters();
    client.on_datagram(0U, kServerAddress, stray, Ecn::NotEct, wire.now);
    CHECK(client.counters().no_channel == before.no_channel + 1U);
    // DF goes as a Send indication even on a bound channel (ChannelData carries none), refused here: no DF taken.
    CHECK(client.send(kPeer1, hello, Ecn::NotEct, true, wire.now) == TurnSend::NoDontFragment);
    // Kept: the binding a minute before its ten minutes, the permission a minute before its five.
    wire.run(bound + 2U * 3600U * kSecond);
    CHECK(client.channel(kPeer1, wire.now) == number);
    CHECK(client.permitted(kPeer1.address, wire.now));
    CHECK(app.channels == 1U);
    wire.from_peer(kRelay4, kPeer1, hello);
    wire.run(wire.now + kSecond);
    CHECK(app.data_count == 3U);
    // Unbound, it expires; for five minutes after, neither its number nor its peer binds elsewhere.
    const u16 second = client.bind(kPeer2, wire.now);
    CHECK(second == kTurnChannelFirst + 1U);
    wire.run(wire.now + kSecond);
    client.unbind(kPeer1);
    client.unbind(kPeer2);
    wire.run(wire.now + 601U * kSecond);
    CHECK(client.channel(kPeer1, wire.now) == 0U);
    CHECK(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::NoPermission);
    const Endpoint other{IpAddress::v4(203U, 0U, 113U, 30U), 7000U};
    CHECK(client.bind(other, wire.now) == 0U);
    CHECK(client.bind(kPeer1, wire.now) == number);
    client.unbind(kPeer1);
    wire.run(wire.now + 300U * kSecond);
    CHECK(client.bind(other, wire.now) != 0U);
}

TEST_CASE("TURN client: section 7.4's errors and waits", "[net][turn][turn-client][net-reach]")
{
    SECTION("486: a minute before another allocation")
    {
        TurnServerConfig config;
        config.user_allocations = 1U;
        Wire wire(config);
        Allocated first(wire, Wire::client_config(), 1U);
        Application app;
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.error().code == 486U);
        CHECK(client.hold_ns() == wire.now - kSecond + 40'000'000U + TurnClient::kServerWaitNs);
        CHECK(client.allocate(0U, wire.now) == TurnStart::Waiting);
        wire.run(client.hold_ns());
        CHECK(client.allocate(0U, wire.now) == TurnStart::Started);
    }
    SECTION("508: never resent, then a minute; with EVEN-PORT, at once")
    {
        TurnServerConfig config;
        config.allocations = 1U;
        Wire wire(config);
        Allocated first(wire, Wire::client_config("bob", "builder"), 1U);
        Application app;
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + 10U * kSecond);
        CHECK(client.error().code == 508U);
        CHECK(client.counters().requests == 2U); // the challenge, then the request 508 refused: not again
        CHECK(client.allocate(0U, wire.now) == TurnStart::Waiting);
        TurnClientConfig even = Wire::client_config();
        even.ports = TurnPorts::Even;
        Application other_app;
        TurnClient other(*crd::memory::default_allocator(), even, other_app);
        wire.attach(2U, other, other_app);
        REQUIRE(other.allocate(2U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(other.error().code == 508U);
        CHECK(other.allocate(2U, wire.now) == TurnStart::Started);
    }
    SECTION("437: another client transport address, and two minutes after three")
    {
        Wire wire;
        Application apps[3];
        TurnClient* holders[3] = {};
        for (u32 socket = 0U; socket < 3U; ++socket)
        {
            holders[socket] =
                new TurnClient(*crd::memory::default_allocator(), Wire::client_config("bob", "builder"), apps[socket]);
            wire.attach(socket, *holders[socket], apps[socket]);
            REQUIRE(holders[socket]->allocate(socket, wire.now) == TurnStart::Started);
        }
        wire.run(wire.now + kSecond);
        // Alice on the 5-tuples of Bob's allocations: her delete there meets 441 (another user's), so each 437 stands.
        Application app;
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        for (u32 socket = 0U; socket < 3U; ++socket)
        {
            wire.attach(socket, client, app);
            REQUIRE(client.allocate(socket, wire.now) == TurnStart::Started);
            wire.run(wire.now + kSecond);
            CHECK(client.error().code == 437U);
            if (socket < 2U)
            {
                CHECK(client.allocate(socket, wire.now) == TurnStart::SameTuple);
            }
        }
        CHECK(wire.requests[kStunMethodRefresh] == 3U); // one delete on each 5-tuple, none again
        CHECK(wire.server->allocations() == 3U);
        CHECK(client.allocate(3U, wire.now) == TurnStart::Waiting);
        // The third 437 stood once its delete's 441 came, a round trip after it.
        CHECK(client.hold_ns() == wire.now - kSecond + 60'000'000U + TurnClient::kMismatchWaitNs);
        wire.run(client.hold_ns());
        wire.attach(3U, client, app);
        REQUIRE(client.allocate(3U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        for (u32 socket = 0U; socket < 3U; ++socket)
        {
            wire.clients[socket] = nullptr;
            delete holders[socket];
        }
    }
    SECTION("440: never that family again; 401 and 403 block until reset")
    {
        TurnServerConfig config;
        config.ipv6 = false;
        Wire wire(config);
        TurnClientConfig v6 = Wire::client_config();
        v6.families = TurnFamilies::V6;
        Application app;
        TurnClient client(*crd::memory::default_allocator(), v6, app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.error().code == 440U);
        CHECK(client.allocate(0U, wire.now) == TurnStart::Family);
        REQUIRE(client.reset(v6));
        CHECK(client.allocate(0U, wire.now) == TurnStart::Family);
        // A wrong password: 401 to credentials the client cannot change. An altered copy draws the same 401, so the
        // client deletes what the Allocate may have made; the delete meets 401 too, so the 5-tuple is kept from an
        // Allocate under these credentials, and new ones start afresh.
        TurnClientConfig wrong = Wire::client_config("alice", "looking-glass");
        REQUIRE(client.reset(wrong));
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.error().code == 401U);
        CHECK(client.error().failure == StunFailure::Refused);
        CHECK(client.allocate(0U, wire.now) == TurnStart::Blocked);
        REQUIRE(client.reset(wrong));
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        REQUIRE(client.reset(Wire::client_config()));
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        // 403 to a client behind Teredo (section 21.4).
        const u8 teredo[16] = {0x20U, 0x01U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 5U};
        wire.addresses[4] = Endpoint{IpAddress::v6(teredo), 41004U};
        Application tunnel_app;
        TurnClient tunnel(*crd::memory::default_allocator(), Wire::client_config(), tunnel_app);
        wire.attach(4U, tunnel, tunnel_app);
        REQUIRE(tunnel.allocate(4U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(tunnel.error().code == 403U);
        CHECK(tunnel.allocate(4U, wire.now) == TurnStart::Blocked);
    }
    SECTION("420 naming DONT-FRAGMENT: again without it; DF only where the server took it")
    {
        TurnServerConfig no_df;
        no_df.dont_fragment = false;
        Wire wire(no_df);
        TurnClientConfig df = Wire::client_config();
        df.dont_fragment = true;
        Allocated a(wire, df);
        CHECK(a.client.counters().requests == 3U);
        CHECK(!a.client.dont_fragment());
        CHECK(!has(wire.sent(kStunMethodAllocate), kStunAttributeDontFragment));
        CHECK(has(wire.sent(kStunMethodAllocate, 1U), kStunAttributeDontFragment));
        REQUIRE(a.client.permit(kPeer1.address, wire.now));
        wire.run(wire.now + kSecond);
        CHECK(a.client.send(kPeer1, ConstSpan<u8>(), Ecn::NotEct, true, wire.now) == TurnSend::NoDontFragment);

        Wire taken;
        Allocated b(taken, df);
        CHECK(b.client.dont_fragment());
        REQUIRE(b.client.permit(kPeer1.address, taken.now));
        CHECK(b.client.bind(kPeer1, taken.now) != 0U);
        taken.run(taken.now + kSecond);
        REQUIRE(b.client.send(kPeer1, ConstSpan<u8>(), Ecn::NotEct, true, taken.now) == TurnSend::Sent);
        taken.run(taken.now + kSecond);
        CHECK(taken.peer_dont_fragment);
        CHECK(taken.peer_size == 0U);
    }
}

TEST_CASE("TURN client: every new transaction waits for its pace, a retry for a Ta slot of its own (RFC 8445 5.1.1.2)",
          "[net][turn][turn-client][net-reach]")
{
    const auto paced = [](Application& app)
    {
        app.ta_ns = kTa;
        app.floor_ns = 5U * kMs;
    };
    // The newest new transaction of `method`, `skip` back.
    const auto started = [](const Application& app, u16 method, u32 skip = 0U)
    {
        for (u32 index = app.start_count; index-- > 0U;)
        {
            if (app.starts[index].method == method && skip-- == 0U)
            {
                return app.starts[index];
            }
        }
        FAIL("no such transaction");
        return Application::Start{};
    };
    SECTION("a challenge's retry waits for Ta; a copy of the challenge starts nothing")
    {
        Wire wire;
        wire.duplicate_permille = 1000U;
        Application app;
        paced(app);
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        const u64 start = wire.now;
        app.ta_next = start + kTa; // the session's Ta slot the first Allocate took
        REQUIRE(client.allocate(0U, start) == TurnStart::Started);
        wire.run(start + 30U * kMs); // both copies of the 401 came at 20 ms
        CHECK(client.state() == TurnClientState::Allocating);
        CHECK(client.counters().requests == 1U);
        CHECK(client.counters().paced == 1U);
        const u64 unmatched = client.counters().unmatched;
        CHECK(unmatched >= 1U); // the second copy: no transaction holds its ID
        wire.run(start + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.counters().requests == 2U);
        REQUIRE(app.start_count == 2U);
        CHECK(app.starts[0].at == start);
        CHECK(app.starts[0].pace == TurnPace::New);
        CHECK(app.starts[1].at == start + kTa);
        CHECK(app.starts[1].pace == TurnPace::Retry);
        CHECK(app.ungranted == 0U);
    }
    SECTION("a stale nonce's and a 5xx's retries wait for Ta; a refresh for the floor alone")
    {
        Wire wire;
        Allocated a(wire);
        Application& app = a.application;
        paced(app);
        const u32 retries = app.asks[1]; // the challenged Allocate's
        wire.run(a.start_ns + 541U * kSecond);
        CHECK(started(app, kStunMethodRefresh).pace == TurnPace::New);
        CHECK(app.asks[1] == retries);
        // The nonce (600 s, S85's default) went stale at 600 s; the refresh at 540 s used it, and nothing renews it
        // before the next at 1080 s: the CreatePermission meets 438.
        wire.run(a.start_ns + 700U * kSecond);
        const u64 asked = wire.now;
        app.ta_next = asked + kTa; // the Ta slot of the check that asked for the permission
        REQUIRE(a.client.permit(kPeer1.address, asked));
        wire.run(asked + 40U * kMs);
        CHECK(!a.client.permitted(kPeer1.address, wire.now));
        CHECK(a.client.counters().paced == 1U);
        wire.run(asked + kSecond);
        CHECK(a.client.permitted(kPeer1.address, wire.now));
        CHECK(started(app, kStunMethodCreatepermission, 1U).at == asked);
        CHECK(started(app, kStunMethodCreatepermission).at == asked + kTa);
        CHECK(started(app, kStunMethodCreatepermission).pace == TurnPace::Retry);
        // A 500: sent again (section 6.3.4) in a Ta slot of its own.
        REQUIRE(wire.forge.arm(kStunMethodCreatepermission, 500U, 1U));
        const u64 again = wire.now;
        app.ta_next = again + kTa;
        REQUIRE(a.client.permit(kPeer2.address, again));
        wire.run(again + kSecond);
        CHECK(a.client.permitted(kPeer2.address, wire.now));
        CHECK(wire.forge.count == 0U);
        CHECK(started(app, kStunMethodCreatepermission, 1U).at == again);
        CHECK(started(app, kStunMethodCreatepermission).at == again + kTa);
        CHECK(started(app, kStunMethodCreatepermission).pace == TurnPace::Retry);
        CHECK(a.client.counters().paced == 2U);
        CHECK(app.ungranted == 0U);
    }
    SECTION("420 naming DONT-FRAGMENT: each Allocate again a Ta slot apart")
    {
        TurnServerConfig no_df;
        no_df.dont_fragment = false;
        Wire wire(no_df);
        TurnClientConfig df = Wire::client_config();
        df.dont_fragment = true;
        Application app;
        paced(app);
        TurnClient client(*crd::memory::default_allocator(), df, app);
        wire.attach(0U, client, app);
        const u64 start = wire.now;
        app.ta_next = start + kTa;
        REQUIRE(client.allocate(0U, start) == TurnStart::Started);
        wire.run(start + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(!client.dont_fragment());
        REQUIRE(app.start_count == 3U);
        for (u32 index = 0U; index < 3U; ++index)
        {
            CHECK(app.starts[index].at == start + index * kTa);
            CHECK(app.starts[index].pace == ((index == 0U) ? TurnPace::New : TurnPace::Retry));
        }
        CHECK(client.counters().paced == 2U);
    }
    SECTION("a request that went unanswered is asked again as a retry")
    {
        Wire wire;
        Allocated a(wire);
        Application& app = a.application;
        paced(app);
        wire.drop_to_server = true;
        REQUIRE(a.client.permit(kPeer1.address, wire.now));
        wire.run(wire.now + 45U * kSecond); // its transaction ends unanswered at 39.5 s, and goes again
        CHECK(started(app, kStunMethodCreatepermission, 1U).pace == TurnPace::New);
        CHECK(started(app, kStunMethodCreatepermission).pace == TurnPace::Retry);
        wire.drop_to_server = false;
        wire.run(wire.now + 60U * kSecond);
        CHECK(a.client.permitted(kPeer1.address, wire.now));
        // The allocation's refresh, unanswered, the same way.
        wire.run(a.start_ns + 539U * kSecond);
        wire.drop_to_server = true;
        wire.run(a.start_ns + 585U * kSecond);
        wire.drop_to_server = false;
        CHECK(started(app, kStunMethodRefresh, 1U).pace == TurnPace::New);
        CHECK(started(app, kStunMethodRefresh).pace == TurnPace::Retry);
        wire.run(a.start_ns + 600U * kSecond);
        CHECK(a.client.state() == TurnClientState::Allocated);
        CHECK(a.client.expiry_ns() > a.start_ns + 600U * kSecond);
        CHECK(app.ungranted == 0U);
    }
    SECTION("requests asked together go a floor apart; a release while the challenged Allocate waits deletes nothing")
    {
        Wire wire;
        Allocated a(wire);
        Application& app = a.application;
        paced(app);
        const u64 asked = wire.now;
        REQUIRE(a.client.permit(kPeer1.address, asked));
        REQUIRE(a.client.permit(kPeer2.address, asked));
        CHECK(a.client.bind(kPeer1, asked) != 0U);
        wire.run(asked + kSecond);
        CHECK(a.client.permitted(kPeer2.address, wire.now));
        CHECK(a.client.channel(kPeer1, wire.now) != 0U);
        CHECK(started(app, kStunMethodChannelbind).at == asked + 10U * kMs);
        CHECK(started(app, kStunMethodCreatepermission).at == asked + 5U * kMs);
        CHECK(started(app, kStunMethodCreatepermission, 1U).at == asked);
        CHECK(a.client.counters().paced == 2U);
        // The delete, asked at once after a request, waits for the floor too.
        REQUIRE(a.client.permit(IpAddress::v4(203U, 0U, 113U, 30U), wire.now));
        const u64 released = wire.now;
        a.client.release(released);
        CHECK(a.client.state() == TurnClientState::Deleting);
        wire.run(released + kSecond);
        CHECK(a.client.end() == TurnEnd::Deleted);
        CHECK(started(app, kStunMethodRefresh).at == released + 5U * kMs);
        CHECK(wire.server->allocations() == 0U);
        CHECK(app.ungranted == 0U);

        // A 401 refused the only Allocate that went: the server holds no allocation to delete.
        Application waiting;
        paced(waiting);
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), waiting);
        wire.attach(1U, client, waiting);
        waiting.ta_next = wire.now + kTa;
        REQUIRE(client.allocate(1U, wire.now) == TurnStart::Started);
        wire.run(wire.now + 30U * kMs);
        CHECK(client.counters().paced == 1U);
        client.release(wire.now);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Deleted);
        wire.run(wire.now + kSecond);
        CHECK(waiting.start_count == 1U);
        CHECK(client.counters().requests == 1U);
        CHECK(wire.server->allocations() == 0U);
    }
}

TEST_CASE("TURN client: indication_room() is the largest datagram whose Send indication carrying DONT-FRAGMENT fits, "
          "toward each family, with and without FINGERPRINT, at every padding",
          "[net][turn][turn-client][net-reach][relayed-quic]")
{
    const bool fingerprint = GENERATE(false, true);
    INFO("FINGERPRINT " << fingerprint);
    TurnClientConfig config = Wire::client_config();
    config.families = TurnFamilies::Dual;
    config.dont_fragment = true;
    config.stun.fingerprint = fingerprint;
    TurnServerConfig server;
    server.fingerprint = fingerprint; // a client asking for FINGERPRINT requires it on responses
    Wire wire(server);
    Allocated a(wire, config);
    TurnClient& client = a.client;
    REQUIRE(client.dont_fragment());
    // Section 11.1 and RFC 8489 sections 14.1, 14.3 and 14.7: the header, XOR-PEER-ADDRESS (8 bytes of an IPv4
    // address, 20 of an IPv6 one), DATA's header and value padded to 4 bytes, DONT-FRAGMENT, FINGERPRINT.
    const usize trailer = 4U + (fingerprint ? 8U : 0U);
    CHECK(client.indication_room(AddressFamily::V4, 1300U) == ((1300U - 20U - 12U - 4U - trailer) & ~usize{3U}));
    CHECK(client.indication_room(AddressFamily::V6, 1300U) == ((1300U - 20U - 24U - 4U - trailer) & ~usize{3U}));
    CHECK(client.indication_room(AddressFamily::V4, 20U + 12U + 4U + trailer + 3U) == 0U);
    CHECK(client.indication_room(AddressFamily::V6, 0U) == 0U);
    static u8 data[1300];
    for (const Endpoint& peer : {kPeer1, kPeer6})
    {
        REQUIRE(client.permit(peer.address, wire.now));
    }
    wire.run(wire.now + kSecond);
    for (const Endpoint& peer : {kPeer1, kPeer6})
    {
        const AddressFamily family = peer.address.family;
        for (usize size = 1196U; size < 1208U; ++size)
        {
            INFO("toward " << (family == AddressFamily::V6 ? "IPv6" : "IPv4") << ", " << size << " bytes");
            REQUIRE(client.send(peer, ConstSpan<u8>(data, size), Ecn::NotEct, true, wire.now) == TurnSend::Sent);
            const StunMessage sent = wire.sent(kStunMethodSend, 0U, StunClass::Indication);
            CHECK(sent.fingerprinted() == fingerprint);
            // What it wrote holds the datagram, and a byte less holds a smaller one only.
            const usize written = sent.bytes().size();
            CHECK(client.indication_room(family, written) >= size);
            CHECK(client.indication_room(family, written - 1U) < size);
            CHECK(client.indication_room(family, written) + kTurnSendIndicationBytes >= written);
        }
    }
}

TEST_CASE("TURN client: a release while its Allocate is on the wire sends no delete before the answer; a success is "
          "deleted then, as is what an authenticated one's end may leave unknown; a first one's challenge or no answer "
          "ends it with nothing to delete (section 7.2)",
          "[net][turn][turn-client][net-reach]")
{
    // The wire takes 10 ms each way: the first Allocate meets its 401 at 20 ms, the authenticated one its success at
    // 40 ms. A delete sent before that answer could reach the server first and leave the allocation the Allocate then
    // makes on the 5-tuple, which nothing deletes (S91 decision 4).
    Wire wire;
    Application app;
    TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
    wire.attach(0U, client, app);
    const auto deletes = [&app]
    {
        u32 count = 0U;
        for (u32 index = 0U; index < app.start_count; ++index)
        {
            count += (app.starts[index].method == kStunMethodRefresh) ? 1U : 0U;
        }
        return count;
    };
    const u64 start = wire.now;
    SECTION("a success after the release is deleted when it comes")
    {
        REQUIRE(client.allocate(0U, start) == TurnStart::Started);
        wire.run(start + 25U * kMs);
        REQUIRE(client.counters().requests == 2U); // the authenticated Allocate is on the wire
        client.release(wire.now);
        CHECK(client.state() == TurnClientState::Deleting);
        CHECK(deletes() == 0U);
        wire.run(start + 35U * kMs);
        CHECK(wire.server->allocations() == 1U);
        CHECK(deletes() == 0U);
        CHECK(client.state() == TurnClientState::Deleting);
        wire.run(start + kSecond);
        REQUIRE(deletes() == 1U);
        CHECK(app.starts[app.start_count - 1U].at == start + 40U * kMs);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Deleted);
        CHECK(wire.server->allocations() == 0U);
        CHECK(client.relayed(AddressFamily::V4).port == 0U); // never Allocated
    }
    SECTION("a challenge to it ends the release: no retry and no delete")
    {
        REQUIRE(client.allocate(0U, start) == TurnStart::Started);
        wire.run(start + 5U * kMs);
        client.release(wire.now);
        CHECK(client.state() == TurnClientState::Deleting);
        wire.run(start + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Deleted);
        CHECK(client.counters().requests == 1U);
        CHECK(deletes() == 0U);
        CHECK(wire.server->allocations() == 0U);
    }
    SECTION("no answer ends it when its transaction times out, retransmitted until then")
    {
        wire.drop_to_server = true;
        REQUIRE(client.allocate(0U, start) == TurnStart::Started);
        wire.run(start + 5U * kMs);
        client.release(wire.now);
        wire.run(start + 10U * kSecond);
        CHECK(client.state() == TurnClientState::Deleting);
        CHECK(client.counters().retransmissions >= 4U);
        CHECK(client.allocate(0U, wire.now) == TurnStart::Busy);
        wire.run(start + 60U * kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Deleted);
        CHECK(client.counters().requests - client.counters().retransmissions == 1U);
        CHECK(deletes() == 0U);
    }
    SECTION("its success lost, an altered copy's 401 deletes what it made: a fresh Allocate meets no 437")
    {
        // crd-fuzz-net-ice-host: the success reached a base the host had lost, and a copy with one byte flipped drew
        // the server's 401 under the Allocate's ID; the release ended on it, leaving the allocation (S91 decision 4).
        REQUIRE(client.allocate(0U, start) == TurnStart::Started);
        wire.run(start + 25U * kMs);
        REQUIRE(client.counters().requests == 2U);
        client.release(wire.now);
        wire.drop_answer_to = kStunMethodAllocate;
        wire.run(start + 35U * kMs);
        REQUIRE(wire.server->allocations() == 1U);
        deliver_altered(wire, kStunMethodAllocate);
        wire.run(start + kSecond);
        CHECK(deletes() == 1U);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Deleted);
        CHECK(wire.server->allocations() == 0U);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.error().code == 0U);
    }
    SECTION("unanswered through its transaction after the server took it, it is deleted all the same")
    {
        REQUIRE(client.allocate(0U, start) == TurnStart::Started);
        wire.run(start + 25U * kMs);
        client.release(wire.now);
        wire.drop_to_clients = true;
        wire.run(start + 30U * kSecond);
        CHECK(wire.server->allocations() == 1U);
        CHECK(deletes() == 0U);
        wire.run(start + 45U * kSecond); // the Allocate's transaction ended at 39.5 s (RFC 8489 section 6.2.1)
        CHECK(client.state() == TurnClientState::Deleting);
        CHECK(deletes() == 1U);
        CHECK(wire.server->allocations() == 0U); // the delete reached the server; its answer is lost
        wire.drop_to_clients = false;
        wire.run(start + 90U * kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Deleted);
        CHECK(wire.server->allocations() == 0U);
    }
}

TEST_CASE("TURN client: an authenticated Allocate that ends leaving unknown whether it made the allocation deletes "
          "it before reporting the failure, or before asking again after a challenge; a 438 to one sent once is "
          "retried at once (S91 decision 4)",
          "[net][turn][turn-client][net-reach]")
{
    // The nonce lives 1 s, so an Allocate retransmitted past it meets 438 while an earlier send made the allocation.
    StunLongTermConfig auth = auth_config();
    auth.nonce_lifetime_ns = kSecond;
    Wire wire(TurnServerConfig{}, auth);
    Application app;
    TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
    wire.attach(0U, client, app);
    const auto deletes = [&app]
    {
        u32 count = 0U;
        for (u32 index = 0U; index < app.start_count; ++index)
        {
            count += (app.starts[index].method == kStunMethodRefresh) ? 1U : 0U;
        }
        return count;
    };
    const u64 start = wire.now;
    REQUIRE(client.allocate(0U, start) == TurnStart::Started);
    wire.run(start + 25U * kMs);
    REQUIRE(client.counters().requests == 2U); // the authenticated Allocate is on the wire
    SECTION("an altered copy's 401 after its success was lost")
    {
        wire.drop_answer_to = kStunMethodAllocate;
        wire.run(start + 35U * kMs);
        REQUIRE(wire.server->allocations() == 1U);
        deliver_altered(wire, kStunMethodAllocate);
        wire.run(start + 100U * kMs);
        CHECK(deletes() == 1U);
        wire.run(start + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.error().code == 401U);
        CHECK(app.last_state == TurnClientState::Idle);
        CHECK(wire.server->allocations() == 0U);
        CHECK(client.allocate(0U, wire.now) == TurnStart::Blocked); // section 9.2.5: the same credentials refused
        REQUIRE(client.reset(Wire::client_config()));
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
    }
    SECTION("every answer lost and its delete lost too: the 5-tuple waits the longest lifetime the server could grant "
            "from that delete, then is served")
    {
        wire.drop_to_clients = true;
        wire.run(start + 30U * kSecond);
        REQUIRE(wire.server->allocations() == 1U);
        wire.drop_to_server = true; // from before the Allocate's transaction ends at 39.52 s
        wire.run(start + 100U * kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(deletes() == 1U);
        CHECK(wire.server->allocations() == 1U);
        wire.drop_to_clients = false;
        wire.drop_to_server = false;
        wire.run(start + 39'520'000'000U + 600U * kSecond - kMs);
        CHECK(wire.server->allocations() == 0U); // made at 30 ms for 600 s
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        wire.run(start + 39'520'000'000U + 600U * kSecond);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
    }
    SECTION("a 438 to a retransmission after its earlier sends' successes were lost: deleted, then asked again")
    {
        wire.drop_to_clients = true;
        wire.run(start + 2500U * kMs);
        REQUIRE(wire.server->allocations() == 1U);
        REQUIRE(client.state() == TurnClientState::Allocating);
        REQUIRE(client.counters().retransmissions >= 1U);
        wire.drop_to_clients = false;
        const u32 states = app.state_count;
        wire.run(start + 45U * kSecond);
        CHECK(deletes() == 1U);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(app.state_count == states + 1U); // Allocated alone: no failure was reported
        CHECK(wire.server->allocations() == 1U);
        CHECK(client.error().code == 0U);
    }
    SECTION("a 438 from a restarted server to a retransmission: the delete meets 437, then it is asked again")
    {
        // The server forgot the allocation the first send made, and its new secret makes the nonce stale.
        wire.drop_to_clients = true;
        wire.run(start + 100U * kMs);
        REQUIRE(wire.server->allocations() == 1U);
        wire.restart_server();
        wire.drop_to_clients = false;
        wire.run(start + 45U * kSecond);
        CHECK(deletes() == 1U);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(wire.server->allocations() == 1U);
    }
    SECTION("a 5-tuple kept for an allocation the client held stays kept under new credentials")
    {
        wire.run(start + 100U * kMs);
        REQUIRE(client.state() == TurnClientState::Allocated);
        wire.drop_to_server = true;
        client.release(wire.now);
        wire.run(wire.now + 45U * kSecond);
        REQUIRE(client.state() == TurnClientState::Idle);
        REQUIRE(wire.server->allocations() == 1U);
        REQUIRE(client.reset(Wire::client_config("bob", "builder")));
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
    }
    SECTION("a 438 to an Allocate sent once, its nonce gone stale since, is retried under the new one")
    {
        wire.run(start + 100U * kMs);
        REQUIRE(client.state() == TurnClientState::Allocated);
        client.release(wire.now);
        wire.run(wire.now + 3U * kSecond);
        REQUIRE(client.state() == TurnClientState::Idle);
        REQUIRE(deletes() == 1U);
        const u64 requests = client.counters().requests;
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.counters().requests == requests + 2U); // the stale one, then its retry
        CHECK(deletes() == 1U);
        CHECK(wire.server->allocations() == 1U);
    }
}

TEST_CASE("TURN client: unauthenticated answers to the first Allocate that are no challenge, a success or another "
          "method's response under its ID, are discarded: no allocation, no delete, and its challenge still answers it",
          "[net][turn][turn-client][net-reach]")
{
    // The wire takes 10 ms each way, so these reach the client before the server's 401 (crd-fuzz-net-ice-host found a
    // 401 with its type byte flipped taken as a success, and the unusable allocation it named deleted, S91 decision 4).
    Wire wire;
    Application app;
    TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
    wire.attach(0U, client, app);
    const u64 start = wire.now;
    REQUIRE(client.allocate(0U, start) == TurnStart::Started);
    REQUIRE(app.start_count == 1U);
    const StunId first = app.starts[0].id;
    const auto answer = [&](u16 method, StunClass klass, u16 error)
    {
        u8 bytes[128] = {};
        StunWriter writer(bytes, method, klass, first);
        REQUIRE((error == 0U || writer.add_error_code(error, text("Forbidden"))));
        REQUIRE(writer.add_fingerprint());
        client.on_datagram(0U, kServerAddress, writer.bytes(), Ecn::NotEct, wire.now);
    };
    const u64 unmatched = client.counters().unmatched;
    // A success under the Allocate's method, as anyone who saw the request could write: unauthenticated, discarded.
    answer(kStunMethodAllocate, StunClass::Success, 0U);
    // Another method's success and error: never the Allocate's answer.
    answer(kStunMethodRefresh, StunClass::Success, 0U);
    answer(kStunMethodRefresh, StunClass::Error, 403U);
    CHECK(client.counters().unmatched == unmatched + 2U);
    CHECK(client.state() == TurnClientState::Allocating);
    CHECK(client.end() == TurnEnd::None);

    // The server's 401 still answers it, and the authenticated Allocate succeeds; nothing was deleted.
    wire.run(start + kSecond);
    CHECK(client.state() == TurnClientState::Allocated);
    CHECK(wire.server->allocations() == 1U);
    for (u32 index = 0U; index < app.start_count; ++index)
    {
        CHECK(app.starts[index].method == kStunMethodAllocate);
    }
}

TEST_CASE("TURN client: a retransmission is the request sent before, byte for byte, beside a retry under a new nonce",
          "[net][turn][turn-client][net-reach]")
{
    // The nonce lives 600 s (S85's default); the refresh at 540 s used it, so at 700 s it is stale and nothing has
    // renewed it (the next refresh is at 1080 s).
    Wire wire;
    Allocated a(wire);
    wire.run(a.start_ns + 700U * kSecond);
    const u64 retransmissions = a.client.counters().retransmissions;
    const u64 transactions = a.client.counters().requests - retransmissions;
    // CreatePermission and ChannelBind leave together under the stale nonce; the ChannelBind's 438 is lost, the
    // CreatePermission's teaches the new nonce, and the ChannelBind is sent again as it was (the wire counts a fault
    // for a transaction ID sent with other bytes) before its own 438 has it retried under the new nonce.
    wire.drop_answer_to = kStunMethodChannelbind;
    const u16 number = a.client.bind(kPeer1, wire.now);
    REQUIRE(number != 0U);
    wire.run(wire.now + 5U * kSecond);
    CHECK(a.client.counters().retransmissions > retransmissions);
    // Each request twice: under the stale nonce, then retried under the new one.
    CHECK(a.client.counters().requests - a.client.counters().retransmissions == transactions + 4U);
    CHECK(a.client.channel(kPeer1, wire.now) == number);
    CHECK(a.client.permitted(kPeer1.address, wire.now));
    CHECK(wire.faults == 0U);
}

TEST_CASE("TURN client: dual allocations, ADDRESS-ERROR-CODE and one family released (sections 7.3 and 8.1)",
          "[net][turn][turn-client][net-reach]")
{
    TurnClientConfig dual = Wire::client_config();
    dual.families = TurnFamilies::Dual;
    {
        Wire wire;
        Allocated a(wire, dual);
        TurnClient& client = a.client;
        CHECK(has(wire.sent(kStunMethodAllocate), kStunAttributeAdditionalAddressFamily));
        CHECK(client.relayed(AddressFamily::V4) == kRelay4);
        CHECK(client.relayed(AddressFamily::V6).address.family == AddressFamily::V6);
        REQUIRE(client.permit(kPeer1.address, wire.now));
        REQUIRE(client.permit(kPeer6.address, wire.now));
        CHECK(client.bind(kPeer6, wire.now) != 0U);
        wire.run(wire.now + kSecond);
        CHECK(client.permitted(kPeer6.address, wire.now));
        const u8 data[] = {6U};
        REQUIRE(client.send(kPeer6, data, Ecn::NotEct, false, wire.now) == TurnSend::Sent);
        wire.run(wire.now + kSecond);
        CHECK(wire.peer_to == kPeer6);
        // Releasing IPv6 deletes that family with its permissions and channels, never IPv4's.
        client.release_family(AddressFamily::V6, wire.now);
        const StunMessage release = wire.sent(kStunMethodRefresh);
        StunAttribute attribute;
        u8 family = 0U;
        CHECK((release.find(kStunAttributeRequestedAddressFamily, attribute) && turn_read_family(attribute, family) &&
               family == 0x02U));
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.relayed(AddressFamily::V6).port == 0U);
        CHECK(!client.permitted(kPeer6.address, wire.now));
        CHECK(client.channel(kPeer6, wire.now) == 0U);
        CHECK(client.send(kPeer6, data, Ecn::NotEct, false, wire.now) == TurnSend::Family);
        CHECK(client.permitted(kPeer1.address, wire.now));
        // Later refreshes name the family left, which the server answers.
        wire.run(a.start_ns + 541U * kSecond);
        const StunMessage refresh = wire.sent(kStunMethodRefresh);
        CHECK((refresh.find(kStunAttributeRequestedAddressFamily, attribute) && turn_read_family(attribute, family) &&
               family == 0x01U));
        CHECK(client.expiry_ns() > a.start_ns + 1100U * kSecond);
        wire.run(a.start_ns + 2U * 3600U * kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.permitted(kPeer1.address, wire.now));
        // The last family released is the allocation's delete.
        client.release_family(AddressFamily::V4, wire.now);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Deleted);
        CHECK(wire.server->allocations() == 0U);
    }
    {
        // A server without IPv6: the allocation stands on IPv4, and IPv6 is never asked of it again.
        TurnServerConfig v4_only;
        v4_only.ipv6 = false;
        Wire wire(v4_only);
        Allocated a(wire, dual);
        CHECK(a.client.relayed(AddressFamily::V4) == kRelay4);
        CHECK(a.client.relayed(AddressFamily::V6).port == 0U);
        a.client.release(wire.now);
        wire.run(wire.now + kSecond);
        REQUIRE(a.client.reset(dual));
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::Family);
        REQUIRE(a.client.reset(Wire::client_config()));
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::Started);
    }
    {
        // No IPv6 relay to be had (508 for that family): a minute before IPv6 is asked for again.
        Wire wire;
        wire.relays.fail_v6 = true;
        Allocated a(wire, dual);
        const u64 refused = wire.now - kSecond + 40'000'000U;
        CHECK(a.client.relayed(AddressFamily::V6).port == 0U);
        a.client.release(wire.now);
        wire.run(wire.now + kSecond);
        CHECK(a.client.hold_ns() == refused + TurnClient::kServerWaitNs);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::Waiting);
        REQUIRE(a.client.reset(Wire::client_config()));
        CHECK(a.client.hold_ns() == 0U);
        REQUIRE(a.client.reset(dual));
        wire.run(refused + TurnClient::kServerWaitNs);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::Started);
    }
}

TEST_CASE("TURN client: an answer the client cannot use is deleted (section 7.3)",
          "[net][turn][turn-client][net-reach]")
{
    // A client handling IPv6 only, on an IPv4 5-tuple: its mapped address is of a family it does not handle.
    TurnClientConfig config = Wire::client_config();
    config.families = TurnFamilies::V6;
    config.ipv4 = false;
    Wire wire;
    Application app;
    TurnClient client(*crd::memory::default_allocator(), config, app);
    wire.attach(0U, client, app);
    REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
    wire.run(wire.now + kSecond);
    CHECK(client.state() == TurnClientState::Idle);
    CHECK(client.end() == TurnEnd::Unusable);
    CHECK(wire.server->allocations() == 0U);
    CHECK(client.allocate(0U, wire.now) == TurnStart::Blocked);
}

TEST_CASE("TURN client: an allocation expires unrefreshed, is lost to a restarted server, and is dropped out of sync",
          "[net][turn][turn-client][net-reach]")
{
    {
        Wire wire;
        Allocated a(wire);
        wire.drop_to_server = true;
        wire.run(a.start_ns + 599U * kSecond);
        CHECK(a.client.state() == TurnClientState::Allocated);
        CHECK(a.client.counters().retransmissions != 0U);
        wire.run(a.start_ns + 600U * kSecond + 1U);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.end() == TurnEnd::Expired);
        CHECK(a.application.last_state == TurnClientState::Idle);
    }
    {
        // A refresh that went unanswered is sent again while the allocation lives.
        Wire wire;
        Allocated a(wire);
        wire.drop_to_server = true;
        wire.run(a.start_ns + 585U * kSecond);
        wire.drop_to_server = false;
        wire.run(a.start_ns + 700U * kSecond);
        CHECK(a.client.state() == TurnClientState::Allocated);
        CHECK(a.client.expiry_ns() > a.start_ns + 1100U * kSecond);
    }
    {
        // Section 8.3: a Refresh met by 437 (after the new server's 438) means the allocation is gone.
        Wire wire;
        Allocated a(wire);
        wire.restart_server();
        wire.run(a.start_ns + 541U * kSecond);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.end() == TurnEnd::Lost);
        CHECK(a.client.error().code == 437U);
    }
    {
        // Section 12.3: a ChannelBind's unexpected 400 deletes the allocation for a fresh one.
        Wire wire;
        Allocated a(wire);
        REQUIRE(wire.forge.arm(kStunMethodChannelbind, 400U, ~0U));
        CHECK(a.client.bind(kPeer1, wire.now) != 0U);
        wire.run(wire.now + kSecond);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.end() == TurnEnd::OutOfSync);
        CHECK(a.application.refused_channels == 0U);
        CHECK(wire.server->allocations() == 0U);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::Started);
    }
    {
        // The client reports Deleting as the 400 arrives, before its delete is answered: from then on no channel it
        // bound is a sender's route (a sender writing ChannelData in place asks channel()), and nothing is sent.
        Wire wire;
        Allocated a(wire);
        const u16 bound = a.client.bind(kPeer1, wire.now);
        REQUIRE(bound != 0U);
        wire.run(wire.now + kSecond);
        REQUIRE(a.client.channel(kPeer1, wire.now) == bound);
        REQUIRE(wire.forge.arm(kStunMethodChannelbind, 400U, 1U));
        const u32 states = a.application.state_count;
        CHECK(a.client.bind(kPeer2, wire.now) != 0U);
        for (u32 step = 0U; step < 1000U && a.client.state() == TurnClientState::Allocated; ++step)
        {
            wire.run(wire.now + kMs);
        }
        REQUIRE(a.client.state() == TurnClientState::Deleting);
        CHECK(a.application.last_state == TurnClientState::Deleting);
        CHECK(a.application.state_count == states + 1U);
        CHECK(a.client.channel(kPeer1, wire.now) == 0U);
        const u8 data[8] = {};
        CHECK(a.client.send(kPeer1, ConstSpan<u8>(data), Ecn::NotEct, false, wire.now) == TurnSend::NoAllocation);
        wire.run(wire.now + kSecond);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.end() == TurnEnd::OutOfSync);
        CHECK(a.application.state_count == states + 2U);
        CHECK(wire.server->allocations() == 0U);
    }
}

TEST_CASE("TURN client: resumed after its 5-tuple carried nothing, an allocation is refreshed at once and asks and "
          "carries nothing more until the server answers, which reports it again; a 437 ends it Lost",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    Allocated a(wire);
    TurnClient& client = a.client;
    Application& app = a.application;
    const u8 hello[] = {4U, 5U, 6U, 7U};
    const u16 number = client.bind(kPeer1, wire.now);
    REQUIRE(number != 0U);
    wire.run(wire.now + kSecond);
    REQUIRE(client.channel(kPeer1, wire.now) == number);
    // The host's address under its socket gone for 250 s, a CreatePermission for another peer just sent: nothing runs
    // the client, its answer reaches no one, and the first permission's refresh, due a minute before its 300 s end, is
    // not asked.
    REQUIRE(client.permit(kPeer2.address, wire.now));
    wire.clients[0] = nullptr;
    wire.run(wire.now + 250U * kSecond);
    wire.attach(0U, client, app);
    const u32 states = app.state_count;
    u32 before[Wire::kMethods] = {};
    std::memcpy(before, wire.requests, sizeof(before));
    const auto asked = [&](u16 method)
    {
        return wire.requests[method] - before[method];
    };
    const u64 requests = client.counters().requests;
    SECTION("the server still holds it: reported again, then the permission due meanwhile, the channel as before")
    {
        const u64 resumed = wire.now;
        const u32 retries = app.grants[1];
        REQUIRE(client.resume(wire.now));
        CHECK(client.counters().requests == requests + 1U);
        CHECK(!has(wire.sent(kStunMethodRefresh), kStunAttributeLifetime)); // a refresh, never a delete
        CHECK(client.channel(kPeer1, wire.now) == 0U);
        CHECK(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::NoAllocation);
        wire.run(wire.now + 15U * kMs); // the answer is still on the way: nothing else asked
        CHECK(asked(kStunMethodRefresh) == 1U);
        CHECK(asked(kStunMethodCreatepermission) == 0U);
        CHECK(app.state_count == states);
        wire.run(wire.now + kSecond);
        CHECK(app.state_count == states + 1U);
        CHECK(app.last_state == TurnClientState::Allocated);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.relayed(AddressFamily::V4) == kRelay4);
        CHECK(client.expiry_ns() == resumed + 600U * kSecond);
        CHECK(asked(kStunMethodRefresh) == 1U);
        // The first peer's refresh, and the other's request asked again as a retry (it went unanswered).
        CHECK(asked(kStunMethodCreatepermission) == 2U);
        CHECK(app.grants[1] == retries + 1U);
        CHECK(asked(kStunMethodChannelbind) == 0U);
        CHECK(wire.server->allocations() == 1U);
        CHECK(client.channel(kPeer1, wire.now) == number);
        CHECK(client.permitted(kPeer2.address, wire.now));
        const u32 data = app.data_count;
        wire.from_peer(kRelay4, kPeer1, hello);
        wire.run(wire.now + kSecond);
        CHECK(app.data_count == data + 1U);
        CHECK(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::Sent);
    }
    SECTION("the server restarted meanwhile: its 437 ends it Lost, and nothing else was asked")
    {
        wire.restart_server();
        REQUIRE(client.resume(wire.now));
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Lost);
        CHECK(client.error().code == 437U);
        CHECK(app.state_count == states + 1U);
        CHECK(app.last_state == TurnClientState::Idle);
        CHECK(asked(kStunMethodRefresh) == client.counters().requests - requests);
    }
    SECTION("no answer through its transaction: ended, nothing else asked, its 5-tuple kept until it would expire")
    {
        wire.drop_to_server = true;
        REQUIRE(client.resume(wire.now));
        wire.run(wire.now + 39U * kSecond);
        CHECK(client.counters().retransmissions != 0U);
        CHECK(client.channel(kPeer1, wire.now) == 0U);
        CHECK(app.state_count == states);
        wire.run(wire.now + 2U * kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Expired);
        CHECK(asked(kStunMethodRefresh) == 7U); // RFC 8489's Rc
        CHECK(asked(kStunMethodCreatepermission) == 0U);
        CHECK(asked(kStunMethodChannelbind) == 0U);
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        wire.run(a.start_ns + 600U * kSecond);
        CHECK(client.allocate(0U, wire.now) == TurnStart::Started);
    }
    SECTION("refused before the server looked the 5-tuple up (a 400): ended as unknown, its 5-tuple kept")
    {
        REQUIRE(wire.forge.arm(kStunMethodRefresh, 400U, 1U));
        REQUIRE(client.resume(wire.now));
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Expired);
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
    }
    SECTION("refused with an error code: the server's still, and reported")
    {
        // A 441 (another user's credentials) comes only from an allocation on the 5-tuple (section 5): it runs to
        // the expiry it had.
        REQUIRE(wire.forge.arm(kStunMethodRefresh, 441U, 1U));
        REQUIRE(client.resume(wire.now));
        wire.run(wire.now + kSecond);
        CHECK(wire.forge.forged == 1U);
        CHECK(client.error().code == 441U);
        CHECK(app.state_count == states + 1U);
        CHECK(app.last_state == TurnClientState::Allocated);
        CHECK(client.expiry_ns() == a.start_ns + 600U * kSecond);
        CHECK(client.channel(kPeer1, wire.now) == number);
    }
    SECTION("a second absence before the answer: the first refresh abandoned, its late answer no one's")
    {
        wire.latency_ns = 2U * kSecond;
        REQUIRE(client.resume(wire.now));
        const StunId first = wire.sent(kStunMethodRefresh).id();
        wire.clients[0] = nullptr;
        wire.run(wire.now + kSecond);
        wire.attach(0U, client, app);
        wire.latency_ns = 10U * kMs;
        REQUIRE(client.resume(wire.now));
        CHECK(asked(kStunMethodRefresh) == 2U); // a new transaction at once, the first one's never sent again
        CHECK(!(wire.sent(kStunMethodRefresh).id() == first));
        const u64 unmatched = client.counters().unmatched;
        wire.run(wire.now + 5U * kSecond);
        CHECK(app.state_count == states + 1U);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.counters().unmatched == unmatched + 1U);
        CHECK(asked(kStunMethodRefresh) == 2U);
    }
    SECTION("only an allocation whose lifetime has not passed resumes")
    {
        wire.clients[0] = nullptr;
        wire.run(a.start_ns + 600U * kSecond);
        wire.attach(0U, client, app);
        CHECK_FALSE(client.resume(wire.now));
        CHECK(asked(kStunMethodRefresh) == 0U);
        static_cast<void>(client.on_timers(wire.now));
        CHECK(client.end() == TurnEnd::Expired);
        CHECK_FALSE(client.resume(wire.now));
    }
}

TEST_CASE("TURN client: an Allocate met by 437 deletes what its 5-tuple holds under the client's credentials and is "
          "asked again; a delete refused, or a second 437, leaves the 5-tuple until what stands there may expire",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    Application app;
    SECTION("its own allocation, from a state it lost: deleted, then made again at once")
    {
        Allocated lost(wire);
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        const u32 allocates = wire.requests[kStunMethodAllocate];
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.error().code == 0U);
        CHECK(wire.requests[kStunMethodRefresh] == 1U);              // the delete
        CHECK(wire.requests[kStunMethodAllocate] == allocates + 3U); // the challenge's, 437's, and the one after
        CHECK(wire.server->allocations() == 1U);
    }
    SECTION("an Allocate whose success was lost to it (forged into 437): what it made is deleted, then made again")
    {
        REQUIRE(wire.forge.arm(kStunMethodAllocate, 437U, 1U));
        Allocated a(wire);
        CHECK(wire.forge.forged == 1U);
        CHECK(wire.requests[kStunMethodRefresh] == 1U);
        CHECK(wire.server->allocations() == 1U);
    }
    SECTION("a second 437 in one allocate(): no second delete, and the 5-tuple waits the longest lifetime the server "
            "could have granted")
    {
        TurnClientConfig config = Wire::client_config();
        config.lifetime_s = 900U;
        REQUIRE(wire.forge.arm(kStunMethodAllocate, 437U, 2U));
        TurnClient client(*crd::memory::default_allocator(), config, app);
        wire.attach(0U, client, app);
        const u64 start = wire.now;
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(start + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.error().code == 437U);
        CHECK(wire.forge.forged == 2U);
        CHECK(wire.requests[kStunMethodRefresh] == 1U);
        CHECK(wire.server->allocations() == 1U); // the second success's, made at 70 ms for 900 s
        // The second 437 came at 80 ms: kept for 900 s from then.
        wire.run(start + 80'000'000U + 900U * kSecond - kMs);
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        wire.run(start + 80'000'000U + 900U * kSecond);
        CHECK(wire.server->allocations() == 0U);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(wire.requests[kStunMethodRefresh] == 1U);
    }
    SECTION("another user's allocation: the delete meets 441, the 5-tuple waits, and is served once that one expired")
    {
        Allocated bob(wire, Wire::client_config("bob", "builder"));
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        const u64 start = wire.now;
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(start + kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.error().code == 437U);
        CHECK(wire.requests[kStunMethodRefresh] == 1U);
        CHECK(wire.server->allocations() == 1U);
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        CHECK(client.hold_ns() == 0U); // one 5-tuple of section 7.4's three
        // The delete went at 40 ms: kept for 600 s from then, by which Bob's, unrefreshed, expired.
        wire.run(start + 40'000'000U + 600U * kSecond - kMs);
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        CHECK(wire.server->allocations() == 0U);
        wire.run(start + 40'000'000U + 600U * kSecond);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
    }
    SECTION("its own allocation, the delete unanswered: the 5-tuple waits the longest lifetime the server could grant")
    {
        Allocated lost(wire);
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        const u64 start = wire.now;
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(start + 35U * kMs); // the 437 is on its way back; the delete goes at 40 ms
        wire.drop_to_server = true;
        wire.run(start + 60U * kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.error().code == 437U);
        CHECK(wire.requests[kStunMethodRefresh] == StunTimers{}.requests); // one delete, retransmitted to its end
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        CHECK(client.hold_ns() == 0U);
        wire.drop_to_server = false;
        wire.run(start + 40'000'000U + 600U * kSecond - kMs);
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        CHECK(wire.server->allocations() == 0U); // the lost one expired, unrefreshed
        wire.run(start + 40'000'000U + 600U * kSecond);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
    }
    SECTION("another user's allocation, then that user's credentials: the 5-tuple is tried at once, and deleted")
    {
        Allocated bob(wire, Wire::client_config("bob", "builder"));
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        REQUIRE(client.reset(Wire::client_config("bob", "builder")));
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(wire.requests[kStunMethodRefresh] == 2U);
        CHECK(wire.server->allocations() == 1U);
    }
}

TEST_CASE("TURN client: a delete that fails keeps its 5-tuple from an Allocate until what it was to delete expires",
          "[net][turn][turn-client][net-reach]")
{
    TurnClientConfig config = Wire::client_config();
    config.lifetime_s = 900U;
    Wire wire;
    SECTION("unanswered, then the server's copy expires")
    {
        Allocated a(wire, config);
        wire.drop_to_server = true;
        a.client.release(wire.now);
        wire.run(wire.now + 60U * kSecond);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.end() == TurnEnd::Deleted);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::SameTuple); // it would meet 437 (section 7.2)
        wire.drop_to_server = false;
        wire.run(a.start_ns + 899U * kSecond);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::SameTuple);
        CHECK(wire.server->allocations() == 1U);
        wire.run(a.start_ns + 901U * kSecond);
        CHECK(wire.server->allocations() == 0U);
        REQUIRE(a.client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(a.client.state() == TurnClientState::Allocated);
    }
    SECTION("refused with an answer")
    {
        Allocated a(wire, config);
        REQUIRE(wire.forge.arm(kStunMethodRefresh, 403U, 1U));
        a.client.release(wire.now);
        wire.run(wire.now + kSecond);
        CHECK(wire.forge.forged == 1U);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::SameTuple);
    }
    SECTION("met by 437 (section 8.3: done): nothing is kept")
    {
        Allocated a(wire, config);
        wire.restart_server();
        a.client.release(wire.now);
        wire.run(wire.now + kSecond);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::Started);
    }
    SECTION("an Allocate's success deleted on release, unanswered: kept for the lifetime that success granted")
    {
        Application app;
        TurnClient client(*crd::memory::default_allocator(), config, app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        // The challenge answered, the authenticated Allocate on the wire: released, its success to be deleted.
        wire.run(wire.now + 25U * kMs);
        REQUIRE(client.counters().requests == 2U);
        REQUIRE(client.state() == TurnClientState::Allocating);
        const u64 sent = wire.now;
        client.release(wire.now);
        wire.drop_to_server = true;
        wire.run(wire.now + 60U * kSecond);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(wire.server->allocations() == 1U);
        wire.run(sent + 800U * kSecond);
        CHECK(client.allocate(0U, wire.now) == TurnStart::SameTuple);
        wire.run(sent + 901U * kSecond);
        CHECK(client.allocate(0U, wire.now) == TurnStart::Started);
    }
}

TEST_CASE("TURN client: allocations, permissions, channels and data over a lossy, duplicating, reordering wire",
          "[net][turn][turn-client][net-reach]")
{
    const u64 seeds[] = {1U, 2U, 3U, 4U};
    const Endpoint peers[] = {kPeer1, kPeer2};
    for (const u64 seed : seeds)
    {
        CAPTURE(seed);
        Wire wire;
        wire.seed = seed * 0x9E3779B97F4A7C15U;
        wire.loss_permille = 200U;
        wire.duplicate_permille = 100U;
        wire.jitter_ns = 60'000'000U;
        Application app;
        TurnClient client(*crd::memory::default_allocator(), Wire::client_config(), app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + 60U * kSecond);
        REQUIRE(client.state() == TurnClientState::Allocated);
        REQUIRE(client.permit(kPeer1.address, wire.now));
        const u16 number = client.bind(kPeer2, wire.now);
        REQUIRE(number != 0U);
        wire.run(wire.now + 60U * kSecond);
        u32 sent = 0U;
        u32 received = 0U;
        const u8 data[] = {0xA5U, 0x5AU};
        for (u32 tick = 0U; tick < 720U; ++tick)
        {
            for (const Endpoint& peer : peers)
            {
                sent += (client.send(peer, data, Ecn::NotEct, false, wire.now) == TurnSend::Sent) ? 1U : 0U;
                wire.from_peer(kRelay4, peer, data);
            }
            wire.run(wire.now + 10U * kSecond);
            received = app.data_count;
        }
        // Two hours: the allocation, the permission and the channel were never lost.
        CHECK(client.state() == TurnClientState::Allocated);
        CHECK(client.permitted(kPeer1.address, wire.now));
        CHECK(client.channel(kPeer2, wire.now) == number);
        CHECK(app.refused_permissions == 0U);
        CHECK(app.lapsed_permissions == 0U);
        CHECK(app.refused_channels == 0U);
        CHECK(wire.server->allocations() == 1U);
        CHECK(sent == 2U * 720U);
        CHECK(received > 1000U);
        CHECK(received <= 2U * 720U * 2U);
        CHECK(client.counters().retransmissions != 0U);
        CHECK(wire.lost != 0U);
    }
}

TEST_CASE("TURN client: only the 5-tuple's datagrams, its configuration's bounds, and reservation tokens",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    Allocated a(wire);
    TurnClient& client = a.client;
    REQUIRE(client.permit(kPeer1.address, wire.now));
    wire.run(wire.now + kSecond);
    // A Data indication the server would send, from another socket or another source: not taken.
    u8 bytes[128] = {};
    const u8 payload[] = {1U, 2U};
    StunId id;
    REQUIRE(stun_new_id(id));
    StunWriter writer(bytes, kStunMethodData, StunClass::Indication, id);
    REQUIRE(writer.add_address(kStunAttributeXorPeerAddress, kPeer1, true));
    REQUIRE(writer.add(kStunAttributeData, payload));
    const TurnClientCounters before = client.counters();
    client.on_datagram(1U, kServerAddress, writer.bytes(), Ecn::NotEct, wire.now);
    client.on_datagram(0U, kPeer1, writer.bytes(), Ecn::NotEct, wire.now);
    client.on_datagram(0U, kServerAddress, ConstSpan<u8>(bytes, 3U), Ecn::NotEct, wire.now);
    CHECK(client.counters().not_turn == before.not_turn + 3U);
    CHECK(a.application.data_count == 0U);
    client.on_datagram(0U, kServerAddress, writer.bytes(), Ecn::NotEct, wire.now);
    CHECK(a.application.data_count == 1U);
    // A response no request is waiting for.
    u8 response[64] = {};
    StunWriter stray(response, kStunMethodRefresh, StunClass::Success, id);
    client.on_datagram(0U, kServerAddress, stray.bytes(), Ecn::NotEct, wire.now);
    CHECK(client.counters().unmatched == before.unmatched + 1U);
    // reset() only when Idle, toward the same server.
    CHECK(!client.reset(Wire::client_config()));

    // Section 7.1's combinations and the tables' bounds.
    Application app;
    const auto ready = [&app](const TurnClientConfig& config)
    {
        return TurnClient(*crd::memory::default_allocator(), config, app).ready();
    };
    TurnClientConfig config = Wire::client_config();
    CHECK(ready(config));
    const u8 token[kTurnTokenBytes] = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U};
    config.token = token;
    CHECK(ready(config));
    config.families = TurnFamilies::V4;
    CHECK(!ready(config));
    config.families = TurnFamilies::Default;
    config.ports = TurnPorts::Even;
    CHECK(!ready(config));
    config = Wire::client_config();
    config.token = ConstSpan<u8>(token, 4U);
    CHECK(!ready(config));
    config = Wire::client_config();
    config.families = TurnFamilies::Dual;
    config.ports = TurnPorts::EvenPair;
    CHECK(!ready(config));
    config.ports = TurnPorts::Even;
    CHECK(ready(config));
    config.ipv6 = false;
    CHECK(!ready(config));
    config = Wire::client_config();
    config.stun.mechanism = StunMechanism::ShortTerm;
    CHECK(!ready(config));
    config = Wire::client_config();
    config.server.port = 0U;
    CHECK(!ready(config));
    config = Wire::client_config();
    config.channels = 4097U;
    CHECK(!ready(config));
    config.channels = 4096U;
    config.transactions = 0U;
    CHECK(!ready(config));

    // EVEN-PORT's R: an even port, and a token another client's Allocate takes for the port after it.
    Wire pair;
    TurnClientConfig even = Wire::client_config();
    even.ports = TurnPorts::EvenPair;
    Allocated first(pair, even, 0U);
    CHECK((first.client.relayed(AddressFamily::V4).port & 1U) == 0U);
    REQUIRE(first.client.token().size() == kTurnTokenBytes);
    u8 held[kTurnTokenBytes] = {};
    std::memcpy(held, first.client.token().data(), kTurnTokenBytes);
    TurnClientConfig reserved = Wire::client_config("bob", "builder");
    reserved.token = held;
    Allocated second(pair, reserved, 1U);
    CHECK(second.client.relayed(AddressFamily::V4).port == first.client.relayed(AddressFamily::V4).port + 1U);
    CHECK(!has(pair.sent(kStunMethodAllocate), kStunAttributeEvenPort));
}

TEST_CASE("TURN client: a Binding indication holds the NAT's binding while nothing else goes to the server",
          "[net][turn][turn-client][net-reach]")
{
    // Section 9's note: NATs forget a UDP binding long before a refresh is due. 61 s after the Allocate's answer, the
    // silence holds a keepalive every 15 s: four, each a Binding indication the server takes and answers nothing.
    Wire wire;
    Allocated a(wire);
    TurnClient& client = a.client;
    const u64 requests = client.counters().requests;
    wire.run(a.start_ns + 61U * kSecond);
    CHECK(client.counters().keepalives == 4U);
    CHECK(wire.server->counters().keepalives == 4U);
    CHECK(wire.server->counters().not_turn == 0U);
    CHECK(client.counters().requests == requests);
    CHECK(client.state() == TurnClientState::Allocated);
    // Data to a peer every 10 s is traffic enough: no keepalive goes while it flows.
    REQUIRE(client.permit(kPeer1.address, wire.now));
    wire.run(wire.now + kSecond);
    REQUIRE(client.permitted(kPeer1.address, wire.now));
    const u64 held = client.counters().keepalives;
    const u8 hello[] = {1U, 2U, 3U};
    for (u32 round = 0U; round < 6U; ++round)
    {
        REQUIRE(client.send(kPeer1, hello, Ecn::NotEct, false, wire.now) == TurnSend::Sent);
        wire.run(wire.now + 10U * kSecond);
    }
    CHECK(client.counters().keepalives == held);
    // Without a keepalive period, none; a period below a second is out of the configuration's bounds.
    TurnClientConfig quiet = Wire::client_config();
    quiet.keepalive_ns = 0U;
    Allocated b(wire, quiet, 1U);
    wire.run(wire.now + 61U * kSecond);
    CHECK(b.client.counters().keepalives == 0U);
    Application application;
    TurnClientConfig fast = Wire::client_config();
    fast.keepalive_ns = kTurnMinKeepaliveNs - 1U;
    CHECK(!TurnClient(*crd::memory::default_allocator(), fast, application).ready());
    fast.keepalive_ns = kTurnMinKeepaliveNs;
    CHECK(TurnClient(*crd::memory::default_allocator(), fast, application).ready());
}

TEST_CASE("TURN client over a stream: nothing sent twice, ChannelData padded both ways, no ECN, and the connection's "
          "close ends the allocation (RFC 8489 6.2.2, RFC 8656 12.5 and 15)",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    wire.stream = true; // the wire faults a request sent twice, a write not one whole padded message, and ECN
    TurnClientConfig config = Wire::client_config();
    config.stream = true;
    Allocated a(wire, config);
    TurnClient& client = a.client;
    Application& app = a.application;
    CHECK(client.counters().requests == 2U); // the challenge, then the authenticated Allocate
    CHECK(wire.server->allocated(wire.listener_of(0U), wire.addresses[0]));
    const u16 number = client.bind(kPeer1, wire.now);
    REQUIRE(number == kTurnChannelFirst);
    wire.run(wire.now + kSecond);
    REQUIRE(client.channel(kPeer1, wire.now) == number);
    // Five bytes go as ChannelData of nine bytes padded to twelve, Not-ECT whatever the application asked for.
    const u8 odd[] = {1U, 2U, 3U, 4U, 5U};
    REQUIRE(client.send(kPeer1, odd, Ecn::Ect1, false, wire.now) == TurnSend::Sent);
    wire.run(wire.now + kSecond);
    CHECK(wire.peer_count == 1U);
    CHECK(same(ConstSpan<u8>(wire.peer_bytes, wire.peer_size), odd));
    CHECK(wire.peer_ecn == Ecn::NotEct);
    // The peer's three bytes come back as the server's ChannelData padded to eight: delivered without the padding.
    const u8 three[] = {7U, 8U, 9U};
    wire.from_peer(kRelay4, kPeer1, three, Ecn::Ect0);
    wire.run(wire.now + kSecond);
    CHECK(app.data_count == 1U);
    CHECK(same(ConstSpan<u8>(app.last_data, app.last_size), three));
    CHECK(app.last_ecn == Ecn::NotEct);
    // An hour of refreshes of the allocation, the channel and its permission: each request sent once.
    wire.run(wire.now + 3600U * kSecond);
    CHECK(client.state() == TurnClientState::Allocated);
    CHECK(client.channel(kPeer1, wire.now) == number);
    CHECK(client.counters().requests >= 20U);
    CHECK(client.counters().retransmissions == 0U);
    // The connection closes: the allocation ends at both ends with nothing more sent.
    const u64 requests = client.counters().requests;
    const u64 keepalives = client.counters().keepalives;
    const u32 states = app.state_count;
    wire.close(0U);
    CHECK(client.state() == TurnClientState::Idle);
    CHECK(client.end() == TurnEnd::Closed);
    CHECK(client.error().outcome == StunOutcome::Failed);
    CHECK(app.state_count == states + 1U);
    CHECK(app.last_state == TurnClientState::Idle);
    CHECK(wire.server->allocations() == 0U);
    CHECK(client.relayed(AddressFamily::V4).port == 0U);
    CHECK(client.channel(kPeer1, wire.now) == 0U);
    CHECK(client.send(kPeer1, odd, Ecn::NotEct, false, wire.now) == TurnSend::NoAllocation);
    wire.run(wire.now + 600U * kSecond);
    CHECK(client.counters().requests == requests);
    CHECK(client.counters().keepalives == keepalives);
    // The host's next connection on the socket is a new 5-tuple, allocated afresh.
    REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
    wire.run(wire.now + kSecond);
    CHECK(client.state() == TurnClientState::Allocated);
    CHECK(client.end() == TurnEnd::None);
}

TEST_CASE("TURN client over a stream: a request unanswered for Ti ends everything as the connection's failure, with "
          "no delete sent over it (RFC 8489 6.2.2)",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    wire.stream = true;
    TurnClientConfig config = Wire::client_config();
    config.stream = true;
    const u64 ti = StunTimers{}.reliable_timeout_ns;
    REQUIRE(ti == 39'500U * kMs);
    SECTION("a permission's, allocated")
    {
        Allocated a(wire, config);
        wire.drop_to_server = true;
        const u64 sent = wire.now;
        REQUIRE(a.client.permit(kPeer1.address, wire.now));
        wire.run(sent + ti - kMs);
        CHECK(a.client.state() == TurnClientState::Allocated);
        CHECK(wire.requests[kStunMethodCreatepermission] == 1U);
        wire.run(sent + ti + kMs);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.end() == TurnEnd::Closed);
        CHECK(a.client.error().outcome == StunOutcome::TimedOut);
        CHECK(a.client.counters().retransmissions == 0U);
        CHECK(wire.requests[kStunMethodCreatepermission] == 1U);
        CHECK(wire.requests[kStunMethodRefresh] == 0U);
        // The host resets the connection (the server's allocation ends with it) and makes a new one.
        wire.drop_to_server = false;
        wire.close(0U);
        CHECK(wire.server->allocations() == 0U);
        REQUIRE(a.client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(a.client.state() == TurnClientState::Allocated);
    }
    SECTION("the first Allocate")
    {
        Application app;
        TurnClient client(*crd::memory::default_allocator(), config, app);
        wire.attach(0U, client, app);
        wire.drop_to_server = true;
        const u64 sent = wire.now;
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(sent + ti - kMs);
        CHECK(client.state() == TurnClientState::Allocating);
        wire.run(sent + ti + kMs);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Closed);
        CHECK(client.error().outcome == StunOutcome::TimedOut);
        CHECK(wire.requests[kStunMethodAllocate] == 1U);
    }
    SECTION("the authenticated Allocate, whose allocation the server made: nothing more over the connection")
    {
        Application app;
        TurnClient client(*crd::memory::default_allocator(), config, app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + 25U * kMs); // the challenge answered; the authenticated Allocate on its way
        REQUIRE(client.counters().requests == 2U);
        const u64 sent = wire.now - 5U * kMs;
        wire.drop_to_clients = true;
        wire.run(sent + ti + kMs);
        CHECK(wire.server->allocations() == 1U);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Closed);
        CHECK(client.error().outcome == StunOutcome::TimedOut);
        CHECK(client.counters().requests == 2U); // a delete would go only over the connection that failed
        wire.close(0U);
        CHECK(wire.server->allocations() == 0U);
    }
}

TEST_CASE("TURN client over a stream: a close while allocating or deleting sends nothing more, frees a kept 5-tuple, "
          "and ends only its own connection's allocation",
          "[net][turn][turn-client][net-reach]")
{
    Wire wire;
    wire.stream = true;
    TurnClientConfig config = Wire::client_config();
    config.stream = true;
    SECTION("allocating")
    {
        Application app;
        TurnClient client(*crd::memory::default_allocator(), config, app);
        wire.attach(0U, client, app);
        REQUIRE(client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + 25U * kMs);
        REQUIRE(client.counters().requests == 2U);
        REQUIRE(client.state() == TurnClientState::Allocating);
        wire.close(0U);
        CHECK(client.state() == TurnClientState::Idle);
        CHECK(client.end() == TurnEnd::Closed);
        CHECK(client.error().outcome == StunOutcome::Failed);
        wire.run(wire.now + 60U * kSecond);
        CHECK(client.counters().requests == 2U);
        CHECK(wire.server->allocations() == 0U);
    }
    SECTION("a release's delete on its way")
    {
        Allocated a(wire, config);
        const u64 requests = a.client.counters().requests;
        a.client.release(wire.now);
        REQUIRE(a.client.state() == TurnClientState::Deleting);
        wire.close(0U);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.end() == TurnEnd::Closed);
        wire.run(wire.now + 60U * kSecond);
        CHECK(a.client.counters().requests == requests + 1U);
        CHECK(wire.server->allocations() == 0U);
    }
    SECTION("a delete refused kept the 5-tuple, which the close frees")
    {
        Allocated a(wire, config);
        REQUIRE(wire.forge.arm(kStunMethodRefresh, 403U, 1U));
        a.client.release(wire.now);
        wire.run(wire.now + kSecond);
        CHECK(wire.forge.forged == 1U);
        CHECK(a.client.state() == TurnClientState::Idle);
        CHECK(a.client.allocate(0U, wire.now) == TurnStart::SameTuple);
        wire.close(0U);
        CHECK(a.client.end() == TurnEnd::Deleted); // ended before the close, which changes nothing of it
        CHECK(wire.server->allocations() == 0U);
        REQUIRE(a.client.allocate(0U, wire.now) == TurnStart::Started);
        wire.run(wire.now + kSecond);
        CHECK(a.client.state() == TurnClientState::Allocated);
    }
    SECTION("another connection's close, a client over UDP, and the transport kept across reset()")
    {
        Allocated a(wire, config);
        Allocated b(wire, config, 1U);
        wire.close(1U);
        CHECK(a.client.state() == TurnClientState::Allocated);
        CHECK(b.client.state() == TurnClientState::Idle);
        CHECK(b.client.end() == TurnEnd::Closed);
        a.client.on_closed(1U);
        CHECK(a.client.state() == TurnClientState::Allocated);
        CHECK(wire.server->allocations() == 1U);
        CHECK(!b.client.reset(Wire::client_config()));
        CHECK(b.client.reset(config));
        Wire udp;
        Allocated c(udp);
        c.client.on_closed(0U);
        CHECK(c.client.state() == TurnClientState::Allocated);
    }
}
