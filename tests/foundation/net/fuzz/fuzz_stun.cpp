// crd-fuzz-net-stun: STUN messages of crd-net (NET-REACH; docs/design/network-foundation.md#stun) under the bounded
// fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: one byte of control (which key, whether the server asks for credentials and FINGERPRINT, the client's
// mechanism and transport), then a datagram.
//
// Oracles. The reader never sees past the datagram, and what it accepts it accepts again. Its counted attributes,
// written again by StunWriter with fresh integrity under a key and FINGERPRINT, read back to the same attributes and
// verify under that key and under no other. Every address, error code and nonce cookie read writes back to the same
// value. The Binding server's answer, when there is one, is a response with the request's ID that the reader accepts,
// carries the source's address when it succeeds, and stays inside its storage. A transaction driven by the input's
// times sends at most Rc requests, never moves its deadline back and ends once. A client of the control's mechanism
// takes the datagram as the response to its own requests again and again: every request it seals reads back, carries
// what the attempt records and verifies under the key its credentials make; each verdict moves the transaction as it
// says; retries stop within the attempt's limits (4 server errors, 4 challenges) and a request ends. The TURN quote
// reader (turn_read_quote, an ICMP error's quote of a client's datagram) names only bytes of what it reads: the
// channel data a whole ChannelData carries, the peer and DATA of a whole Send indication, and of a cut quote a prefix
// of what the whole datagram names.
#include <crd/fuzz/harness.hpp>
#include <crd/net/stun.hpp>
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

constexpr usize kMaxDatagram = 2048U;

ConstSpan<u8> text(const char* value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

class OneUser final : public StunCredentials
{
public:
    [[nodiscard]] bool password(ConstSpan<u8> username, ConstSpan<u8>& out) const noexcept override
    {
        if (username.size() != 4U || std::memcmp(username.data(), "user", 4U) != 0)
        {
            return false;
        }
        out = text("pass");
        return true;
    }
};

// The counted attributes written again with integrity under `key` and FINGERPRINT read back the same.
void check_rewrite(const StunMessage& message, ConstSpan<u8> key)
{
    u8 out[kMaxDatagram + 128U];
    StunWriter writer(out, message.method(), message.klass(), message.id());
    usize at = 0U;
    StunAttribute attribute;
    usize count = 0U;
    while (message.next(at, attribute))
    {
        CRD_FUZZ_REQUIRE(attribute.value.data() >= message.bytes().data());
        CRD_FUZZ_REQUIRE(attribute.value.data() + attribute.value.size() <=
                         message.bytes().data() + message.bytes().size());
        const u16 type = attribute.type;
        if (type == kStunAttributeMessageIntegrity || type == kStunAttributeMessageIntegritySha256 ||
            type == kStunAttributeFingerprint)
        {
            return; // counted only before the first integrity attribute: never one of these
        }
        CRD_FUZZ_REQUIRE(writer.add(attribute.type, attribute.value));
        ++count;
    }
    CRD_FUZZ_REQUIRE(writer.add_integrity_sha1(key));
    CRD_FUZZ_REQUIRE(writer.add_integrity_sha256(key, 20U));
    CRD_FUZZ_REQUIRE(writer.add_fingerprint());
    StunMessage again;
    CRD_FUZZ_REQUIRE(again.parse(writer.bytes()) == StunRefusal::None);
    CRD_FUZZ_REQUIRE(again.integrity() == StunIntegrity::Both && again.fingerprinted());
    CRD_FUZZ_REQUIRE(again.verify(StunIntegrity::Sha1, key) == StunVerdict::Valid);
    CRD_FUZZ_REQUIRE(again.verify(StunIntegrity::Sha256, key, 20U) == StunVerdict::Valid);
    CRD_FUZZ_REQUIRE(again.verify(StunIntegrity::Sha256, key) == StunVerdict::Invalid); // truncated, not allowed
    CRD_FUZZ_REQUIRE(again.verify(StunIntegrity::Sha256, text("another key"), 20U) == StunVerdict::Invalid);
    usize mine = 0U;
    usize theirs = 0U;
    StunAttribute a;
    StunAttribute b;
    for (usize n = 0U; n < count; ++n)
    {
        CRD_FUZZ_REQUIRE(message.next(mine, a) && again.next(theirs, b));
        CRD_FUZZ_REQUIRE(a.type == b.type && crd::fuzz::bytes_equal(a.value.data(), a.value.size(), b.value.data(),
                                                                     b.value.size()));
    }
    CRD_FUZZ_REQUIRE(!again.next(theirs, b));
}

void check_values(const StunMessage& message)
{
    usize at = 0U;
    StunAttribute attribute;
    while (message.next(at, attribute))
    {
        Endpoint endpoint;
        for (const bool xored : {false, true})
        {
            if (stun_read_address(message, attribute, xored, endpoint))
            {
                u8 out[64];
                StunWriter writer(out, message.method(), message.klass(), message.id());
                CRD_FUZZ_REQUIRE(writer.add_address(kStunAttributeXorMappedAddress, endpoint, xored));
                StunMessage again;
                CRD_FUZZ_REQUIRE(again.parse(writer.bytes()) == StunRefusal::None);
                StunAttribute written;
                usize first = 0U;
                CRD_FUZZ_REQUIRE(again.next(first, written));
                Endpoint read;
                CRD_FUZZ_REQUIRE(stun_read_address(again, written, xored, read));
                CRD_FUZZ_REQUIRE(read == endpoint);
            }
        }
        StunErrorCode error;
        if (stun_read_error_code(attribute, error))
        {
            CRD_FUZZ_REQUIRE(error.code >= 300U && error.code <= 699U);
            u8 out[kMaxDatagram];
            StunWriter writer(out, message.method(), StunClass::Error, message.id());
            if (writer.add_error_code(error.code, error.reason))
            {
                StunMessage again;
                CRD_FUZZ_REQUIRE(again.parse(writer.bytes()) == StunRefusal::None);
                StunAttribute written;
                StunErrorCode read;
                CRD_FUZZ_REQUIRE(again.find(kStunAttributeErrorCode, written) && stun_read_error_code(written, read));
                CRD_FUZZ_REQUIRE(read.code == error.code);
            }
        }
        u32 features = 0U;
        if (stun_nonce_features(attribute.value, features))
        {
            CRD_FUZZ_REQUIRE(features <= 0xFFFFFFU);
            u8 cookie[kStunNonceCookieBytes];
            stun_write_nonce_cookie(features, cookie);
            u32 again = 0U;
            CRD_FUZZ_REQUIRE(stun_nonce_features(ConstSpan<u8>(cookie, kStunNonceCookieBytes), again));
            CRD_FUZZ_REQUIRE(again == features);
        }
        usize list = 0U;
        StunPasswordAlgorithm algorithm;
        bool malformed = false;
        while (stun_next_password_algorithm(attribute.value, list, algorithm, malformed))
        {
            CRD_FUZZ_REQUIRE(list <= attribute.value.size());
        }
    }
}

void check_server(ConstSpan<u8> datagram, const StunMessage* request, u8 control)
{
    const OneUser user;
    const u16 understood[] = {0x0024U};
    StunServerConfig config;
    config.software = text("fuzz");
    config.credentials = ((control & 1U) != 0U) ? &user : nullptr;
    config.fingerprint = (control & 2U) != 0U;
    config.understood = ((control & 4U) != 0U) ? ConstSpan<u16>(understood) : ConstSpan<u16>();
    Endpoint source;
    source.address = ((control & 8U) != 0U) ? IpAddress::v6_loopback() : IpAddress::v4(198U, 51U, 100U, 7U);
    source.port = 3478U;
    u8 out[kMaxDatagram + 1U];
    out[sizeof(out) - 1U] = 0xA5U;
    const ConstSpan<u8> answer = stun_answer_binding(datagram, source, config, Span<u8>(out, kMaxDatagram));
    CRD_FUZZ_REQUIRE(out[sizeof(out) - 1U] == 0xA5U);
    if (answer.empty())
    {
        return;
    }
    CRD_FUZZ_REQUIRE(request != nullptr && request->klass() == StunClass::Request);
    StunMessage response;
    CRD_FUZZ_REQUIRE(response.parse(answer) == StunRefusal::None);
    CRD_FUZZ_REQUIRE(response.id() == request->id() && response.method() == kStunMethodBinding);
    CRD_FUZZ_REQUIRE(response.fingerprinted() == config.fingerprint);
    if (response.klass() == StunClass::Success)
    {
        Endpoint mapped;
        CRD_FUZZ_REQUIRE(stun_binding_address(response, {}, mapped) && mapped == source);
        CRD_FUZZ_REQUIRE(config.credentials == nullptr || response.integrity() != StunIntegrity::None);
    }
    else
    {
        CRD_FUZZ_REQUIRE(response.klass() == StunClass::Error);
    }
    if (response.integrity() != StunIntegrity::None)
    {
        const StunIntegrity which =
            (response.integrity() == StunIntegrity::Sha1) ? StunIntegrity::Sha1 : StunIntegrity::Sha256;
        CRD_FUZZ_REQUIRE(response.verify(which, text("pass")) == StunVerdict::Valid);
    }
}

// turn_read_quote on the datagram and on its first `cut` bytes.
void check_quote(ConstSpan<u8> datagram, const StunMessage* message, usize cut)
{
    const auto inside = [](ConstSpan<u8> part, ConstSpan<u8> whole)
    {
        return !part.empty() && part.data() >= whole.data() && part.size() <= whole.size() &&
               static_cast<usize>(part.data() - whole.data()) <= whole.size() - part.size();
    };
    TurnQuote whole;
    const bool read = turn_read_quote(datagram, whole);
    CRD_FUZZ_REQUIRE(!read || inside(whole.data, datagram));
    TurnChannelData channel;
    if (turn_read_channel_data(datagram, channel) && !channel.data.empty())
    {
        CRD_FUZZ_REQUIRE(read && whole.channel == channel.channel && whole.data.data() == channel.data.data() &&
                         whole.data.size() == channel.data.size());
    }
    StunAttribute peer_attribute;
    StunAttribute data_attribute;
    Endpoint peer;
    if (message != nullptr && message->method() == kStunMethodSend && message->klass() == StunClass::Indication &&
        message->find(kStunAttributeXorPeerAddress, peer_attribute) &&
        message->find(kStunAttributeData, data_attribute) && !data_attribute.value.empty() &&
        stun_read_address(*message, peer_attribute, true, peer))
    {
        CRD_FUZZ_REQUIRE(read && whole.channel == 0U && whole.peer == peer &&
                         whole.data.data() == data_attribute.value.data() &&
                         whole.data.size() == data_attribute.value.size());
    }
    TurnQuote part;
    const ConstSpan<u8> prefix = datagram.first(cut);
    if (turn_read_quote(prefix, part))
    {
        CRD_FUZZ_REQUIRE(read && inside(part.data, prefix) && part.channel == whole.channel &&
                         part.peer == whole.peer && part.data.data() == whole.data.data() &&
                         part.data.size() <= whole.data.size());
    }
}

void check_transaction(ConstSpan<u8> times)
{
    StunTimers timers;
    timers.requests = 1U + (times.empty() ? 0U : times[0] % 9U);
    StunTransaction transaction;
    StunId id;
    transaction.start(id, kStunMethodBinding, !times.empty() && (times[0] & 0x80U) != 0U, 1'000'000U, timers, 0U);
    u64 now = 0U;
    u64 deadline = transaction.deadline_ns();
    for (usize index = 1U; index < times.size() && index < 64U; ++index)
    {
        now += u64{times[index]} * 1'000'000U;
        static_cast<void>(transaction.on_timer(now));
        CRD_FUZZ_REQUIRE(transaction.sent() <= timers.requests);
        CRD_FUZZ_REQUIRE(transaction.deadline_ns() >= deadline);
        deadline = transaction.deadline_ns();
        CRD_FUZZ_REQUIRE((transaction.outcome() == StunOutcome::Pending) == (deadline != kNeverNs));
    }
}

// The key a sealed request's integrity must verify under: the short-term password, or the long-term key of its REALM
// and PASSWORD-ALGORITHM (MD5 without one).
bool key_of(const StunClientConfig& config, const StunMessage& request, StunKey& key)
{
    if (config.mechanism == StunMechanism::ShortTerm)
    {
        std::memcpy(key.bytes, config.password.data(), config.password.size());
        key.size = static_cast<u8>(config.password.size());
        return true;
    }
    StunAttribute realm;
    StunAttribute chosen;
    u16 algorithm = kStunPasswordMd5;
    if (request.find(kStunAttributePasswordAlgorithm, chosen))
    {
        CRD_FUZZ_REQUIRE(chosen.value.size() == 4U);
        algorithm = static_cast<u16>((chosen.value[0] << 8U) | chosen.value[1]);
    }
    return request.find(kStunAttributeRealm, realm) &&
           stun_long_term_key(algorithm, config.username, realm.value, config.password, key) == StunTextError::None;
}

void check_client(const StunMessage& response, u8 control)
{
    StunClientConfig config;
    config.mechanism = static_cast<StunMechanism>(((control >> 5U) & 3U) % 3U);
    config.username = text("user");
    config.password = text("pass");
    config.fingerprint = (control & 2U) != 0U;
    const bool reliable = (control & 0x80U) != 0U;
    // Section 9.2.5 restated: a nonce cookie promising PASSWORD-ALGORITHMS that are absent is never taken.
    StunAttribute attribute;
    u32 features = 0U;
    const bool bid_down =
        config.mechanism == StunMechanism::LongTerm && response.find(kStunAttributeNonce, attribute) &&
        stun_nonce_features(attribute.value, features) && (features & kStunFeaturePasswordAlgorithms) != 0U &&
        !response.find(kStunAttributePasswordAlgorithms, attribute);
    StunClient client(config);
    StunAttempt attempt;
    constexpr u32 most_rounds = 1U + StunAttempt::kMaxServerErrors + StunAttempt::kMaxChallenges;
    for (u32 round = 0U;; ++round)
    {
        CRD_FUZZ_REQUIRE(round < most_rounds);
        u8 out[kMaxDatagram + 128U];
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, response.id());
        CRD_FUZZ_REQUIRE(client.seal(writer, attempt));
        StunMessage request;
        CRD_FUZZ_REQUIRE(request.parse(writer.bytes()) == StunRefusal::None);
        CRD_FUZZ_REQUIRE(request.integrity() == attempt.sent && request.fingerprinted() == config.fingerprint);
        CRD_FUZZ_REQUIRE((attempt.sent == StunIntegrity::None) ==
                         (config.mechanism == StunMechanism::None ||
                          (config.mechanism == StunMechanism::LongTerm && !client.challenged())));
        if (attempt.sent != StunIntegrity::None)
        {
            StunKey key;
            CRD_FUZZ_REQUIRE(key_of(config, request, key));
            if (attempt.sent != StunIntegrity::Sha256)
            {
                CRD_FUZZ_REQUIRE(request.verify(StunIntegrity::Sha1, key.span()) == StunVerdict::Valid);
            }
            if (attempt.sent != StunIntegrity::Sha1)
            {
                CRD_FUZZ_REQUIRE(request.verify(StunIntegrity::Sha256, key.span()) == StunVerdict::Valid);
            }
        }
        StunTransaction transaction;
        transaction.start(response.id(), response.method(), reliable, 1'000'000U, StunTimers{}, 0U);
        const StunReply reply = client.on_response(attempt, transaction, response, 500'000U);
        CRD_FUZZ_REQUIRE(attempt.server_errors <= StunAttempt::kMaxServerErrors);
        CRD_FUZZ_REQUIRE(attempt.challenges <= StunAttempt::kMaxChallenges);
        const StunOutcome outcome = transaction.outcome();
        CRD_FUZZ_REQUIRE(!bid_down || reply.kind == StunReplyKind::Ignored || reply.kind == StunReplyKind::Discarded ||
                         (reply.kind == StunReplyKind::Failed && reply.error != 0U));
        switch (reply.kind)
        {
            case StunReplyKind::Ignored:
                CRD_FUZZ_REQUIRE(outcome == StunOutcome::Pending);
                return;
            case StunReplyKind::Discarded:
                CRD_FUZZ_REQUIRE(outcome == StunOutcome::Pending ||
                                 (reliable && outcome == StunOutcome::IntegrityViolated));
                return;
            case StunReplyKind::Accepted:
                CRD_FUZZ_REQUIRE(outcome == StunOutcome::Answered && response.klass() == StunClass::Success);
                CRD_FUZZ_REQUIRE(reply.failure == StunFailure::None && reply.rtt_ns == 500'000U);
                return;
            case StunReplyKind::Failed:
                CRD_FUZZ_REQUIRE(outcome == StunOutcome::Answered && reply.failure != StunFailure::None);
                return;
            case StunReplyKind::Retry:
                CRD_FUZZ_REQUIRE(outcome == StunOutcome::Answered && response.klass() == StunClass::Error);
                CRD_FUZZ_REQUIRE(reply.failure == StunFailure::None && reply.error != 0U);
                CRD_FUZZ_REQUIRE(config.mechanism == StunMechanism::LongTerm || reply.error >= 500U);
                break;
        }
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0U || size > kMaxDatagram + 1U)
    {
        return 0;
    }
    const u8 control = data[0];
    const ConstSpan<u8> datagram(data + 1U, size - 1U);
    StunMessage message;
    const StunRefusal refusal = message.parse(datagram);
    if (refusal == StunRefusal::None)
    {
        StunMessage again;
        CRD_FUZZ_REQUIRE(again.parse(datagram) == StunRefusal::None);
        CRD_FUZZ_REQUIRE(stun_message_size(datagram) == datagram.size());
        u16 unknown[8] = {};
        CRD_FUZZ_REQUIRE(message.unknown_required({}, unknown) <= datagram.size() / 4U);
        static_cast<void>(message.verify(StunIntegrity::Sha1, text("pass")));
        static_cast<void>(message.verify(StunIntegrity::Sha256, text("pass")));
        check_rewrite(message, ((control & 16U) != 0U) ? text("pass") : text("a longer key than one block of SHA-256 "
                                                                              "takes, so HMAC hashes it first......"));
        check_values(message);
        check_client(message, control);
    }
    check_server(datagram, (refusal == StunRefusal::None) ? &message : nullptr, control);
    check_quote(datagram, (refusal == StunRefusal::None) ? &message : nullptr, (datagram.size() * control) / 255U);
    check_transaction(datagram);
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    // RFC 5769's request (its ICE PRIORITY understood when control bit 4 is set), IPv4 and IPv6 responses and
    // long-term request, each behind a control byte.
    struct Seed
    {
        const char* name;
        u8 control;
        const char* hex;
    };
    const Seed seeds[] = {
        {"rfc5769-request", 0x07U,
         "000100582112a442b7e7a701bc34d686fa87dfae802200105354554e207465737420636c69656e7400240004"
         "6e0001ff80290008932ff9b151263b36000600096576746a3a6836765920202000080014"
         "9aeaa70cbfd8cb56781ef2b5b2d3f249c1b571a280280004e57a3bcf"},
        {"rfc5769-ipv4", 0x00U,
         "0101003c2112a442b7e7a701bc34d686fa87dfae8022000b7465737420766563746f7220002000080001a147"
         "e112a643000800142b91f599fd9e90c38c7489f92af9ba53f06be7d780280004c07d4c96"},
        {"rfc5769-ipv6", 0x10U,
         "010100482112a442b7e7a701bc34d686fa87dfae8022000b7465737420766563746f7220002000140002a147"
         "0113a9faa5d3f179bc25f4b5bed2b9d900080014a382954e4be67bf11784c97c8292c275bfe3ed4180280004c8fb0b4c"},
        {"rfc5769-long-term", 0x01U,
         "000100602112a44278ad3433c6ad72c029da412e00060012e3839ee38388e383aae38383e382afe382b90000"
         "0015001c662f2f3439396b39353464364f4c33346f4c39465354767936347341"
         "0014000b6578616d706c652e6f72670000080014f67024656dd64a3e02b8e0712e85c9a28ca89666"},
        {"error-420", 0x08U,
         "011100242112a442000102030405060708090a0b0009001500000414556e6b6e6f776e20417474726962757465000000"
         "000a000400247fff"},
        {"nonce-cookie", 0x00U,
         "000100302112a442000102030405060708090a0b0015001a6f624d61744a6f733267414141726573742d6f662d6e6f6e63"
         "6500000014000b6578616d706c652e6f726700"},
    };
    u8 bytes[512];
    for (const Seed& seed : seeds)
    {
        bytes[0] = seed.control;
        usize size = 1U;
        for (const char* at = seed.hex; at[0] != '\0' && at[1] != '\0'; at += 2)
        {
            const auto nibble = [](char c) { return static_cast<u8>((c <= '9') ? c - '0' : (c | 0x20) - 'a' + 10); };
            bytes[size++] = static_cast<u8>((nibble(at[0]) << 4U) | nibble(at[1]));
        }
        sink.add(seed.name, bytes, size);
    }
    // The client's seeds, written: a long-term 401 and 438 (realm, the nonce cookie, SHA-256 then MD5), a short-term
    // success under "pass" and a 500 to a client without credentials (the mechanism in control bits 5 and 6).
    const StunId id;
    const u8 offered[] = {0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U};
    u8 nonce[kStunNonceCookieBytes + 4U] = {'-', '-', '-', '-', '-', '-', '-', '-', '-', '-', '-', '-', '-', 'a', 'b'};
    stun_write_nonce_cookie(kStunFeaturePasswordAlgorithms | kStunFeatureUsernameAnonymity,
                            Span<u8, kStunNonceCookieBytes>(nonce, kStunNonceCookieBytes));
    const Span<u8> body(bytes + 1U, sizeof(bytes) - 1U);
    for (const u16 code : {u16{401U}, u16{438U}})
    {
        StunWriter writer(body, kStunMethodBinding, StunClass::Error, id);
        static_cast<void>(writer.add_error_code(code, text("challenge")));
        static_cast<void>(writer.add_text(kStunAttributeRealm, text("example.org")));
        static_cast<void>(writer.add(kStunAttributeNonce, ConstSpan<u8>(nonce, sizeof(nonce))));
        static_cast<void>(writer.add(kStunAttributePasswordAlgorithms, offered));
        bytes[0] = 0x40U;
        sink.add((code == 401U) ? "long-term-401" : "long-term-438", bytes, 1U + writer.bytes().size());
    }
    {
        StunWriter writer(body, kStunMethodBinding, StunClass::Success, id);
        Endpoint mapped;
        mapped.address = IpAddress::v4(192U, 0U, 2U, 1U);
        mapped.port = 32853U;
        static_cast<void>(writer.add_address(kStunAttributeXorMappedAddress, mapped, true));
        static_cast<void>(writer.add_integrity_sha256(text("pass")));
        bytes[0] = 0x20U;
        sink.add("short-term-success", bytes, 1U + writer.bytes().size());
    }
    {
        StunWriter writer(body, kStunMethodBinding, StunClass::Error, id);
        static_cast<void>(writer.add_error_code(500U, text("Server Error")));
        bytes[0] = 0x00U;
        sink.add("server-error", bytes, 1U + writer.bytes().size());
    }
    // What an ICMP error quotes of a TURN client's datagram: a Send indication carrying DONT-FRAGMENT to an IPv6 peer
    // (cut inside DATA by the control byte), and ChannelData.
    const u8 packet[] = {0x41U, 0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU};
    {
        StunWriter writer(body, kStunMethodSend, StunClass::Indication, id);
        Endpoint peer;
        peer.address = IpAddress::v6_loopback();
        peer.port = 4433U;
        static_cast<void>(writer.add_address(kStunAttributeXorPeerAddress, peer, true));
        static_cast<void>(writer.add(kStunAttributeData, ConstSpan<u8>(packet)));
        static_cast<void>(writer.add(kStunAttributeDontFragment, {}));
        bytes[0] = 0xD0U;
        sink.add("send-indication-quote", bytes, 1U + writer.bytes().size());
    }
    bytes[0] = 0x80U;
    const usize channel = turn_write_channel_data(kTurnChannelFirst, ConstSpan<u8>(packet), body);
    sink.add("channel-data-quote", bytes, 1U + channel);
}
