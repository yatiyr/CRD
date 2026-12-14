// crd-net -- STUN (NET-REACH; docs/design/network-foundation.md#stun): RFC 5769's four messages read, verified and the
// long-term one written byte for byte, RFC 8489 appendix B.1's USERHASH, the message type's bit interleave, every
// refusal and byte cut of the reader, the writer's forms and order, the keys and the nonce cookie, the transaction's
// schedule and outcomes, the Binding server and client over real loopback sockets, and the client's judgement of
// responses: integrity and the algorithm match, both discards, the long-term challenges and their bid-down checks, and
// section 6.3.4's error classes.

#include <crd/crypto/provider.hpp>
#include <crd/net/stun.hpp>
#include <crd/net/udp.hpp>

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

struct Hex
{
    u8 bytes[256] = {};
    usize size = 0U;

    explicit Hex(const char* text) noexcept
    {
        const auto nibble = [](char c) { return static_cast<u8>((c <= '9') ? c - '0' : (c | 0x20) - 'a' + 10); };
        for (; text[0] != '\0'; ++text)
        {
            if (text[0] == ' ')
            {
                continue;
            }
            bytes[size++] = static_cast<u8>((nibble(text[0]) << 4U) | nibble(text[1]));
            ++text;
        }
    }

    [[nodiscard]] ConstSpan<u8> span() const { return ConstSpan<u8>(bytes, size); }
};

ConstSpan<u8> text(const char* value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value));
}

bool same(ConstSpan<u8> a, ConstSpan<u8> b)
{
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
}

// RFC 5769 section 2: the ICE password of the first three messages and their transaction ID.
constexpr const char* kPassword = "VOkJxbRl1RmTxUk/WvJxBt";

const Hex kRequest("000100582112a442b7e7a701bc34d686fa87dfae802200105354554e20746573742063"
                   "6c69656e74002400046e0001ff80290008932ff9b151263b36000600096576746a3a68"
                   "367659202020000800149aeaa70cbfd8cb56781ef2b5b2d3f249c1b571a280280004e57a3bcf");
const Hex kIpv4Response("010100 3c2112a442b7e7a701bc34d686fa87dfae8022000b7465737420766563746f72"
                        "20002000080001a147e112a643000800142b91f599fd9e90c38c7489f92af9ba53f06b"
                        "e7d780280004c07d4c96");
const Hex kIpv6Response("010100482112a442b7e7a701bc34d686fa87dfae8022000b7465737420766563746f72"
                        "20002000140002a1470113a9faa5d3f179bc25f4b5bed2b9d900080014a382954e4be6"
                        "7bf11784c97c8292c275bfe3ed4180280004c8fb0b4c");
// Section 2.4: long-term credentials, NUL padding (so a writer that pads with zero reproduces it).
const Hex kLongTerm("000100602112a442 78ad3433c6ad72c029da412e 00060012e3839ee38388e383aae38383e382afe382b90000"
                    "0015001c662f2f343939 6b393534 64364f4c 33346f4c 39465354 76793634 7341"
                    "0014000b6578616d706c652e6f726700 00080014f67024656dd64a3e02b8e0712e85c9a28ca89666");
const char* const kUsername = "\xE3\x83\x9E\xE3\x83\x88\xE3\x83\xAA\xE3\x83\x83\xE3\x82\xAF\xE3\x82\xB9";

StunMessage parsed(ConstSpan<u8> bytes)
{
    StunMessage message;
    REQUIRE(message.parse(bytes) == StunRefusal::None);
    return message;
}

} // namespace

TEST_CASE("STUN: the message type interleaves method and class", "[net][stun][net-reach]")
{
    CHECK(stun_type(kStunMethodBinding, StunClass::Request) == 0x0001U);
    CHECK(stun_type(kStunMethodBinding, StunClass::Indication) == 0x0011U);
    CHECK(stun_type(kStunMethodBinding, StunClass::Success) == 0x0101U);
    CHECK(stun_type(kStunMethodBinding, StunClass::Error) == 0x0111U);
    for (u16 method = 0U; method < 0x1000U; ++method)
    {
        for (const StunClass klass : {StunClass::Request, StunClass::Indication, StunClass::Success, StunClass::Error})
        {
            const u16 type = stun_type(method, klass);
            REQUIRE((type & 0xC000U) == 0U);
            REQUIRE(stun_method(type) == method);
            REQUIRE(stun_class(type) == klass);
        }
    }
}

TEST_CASE("STUN: RFC 5769's request, IPv4 and IPv6 responses read and verify", "[net][stun][net-reach]")
{
    const StunMessage request = parsed(kRequest.span());
    CHECK(request.method() == kStunMethodBinding);
    CHECK(request.klass() == StunClass::Request);
    CHECK(request.fingerprinted());
    CHECK(request.integrity() == StunIntegrity::Sha1);
    CHECK(request.verify(StunIntegrity::Sha1, text(kPassword)) == StunVerdict::Valid);
    CHECK(request.verify(StunIntegrity::Sha1, text("VOkJxbRl1RmTxUk/WvJxBu")) == StunVerdict::Invalid);
    CHECK(request.verify(StunIntegrity::Sha256, text(kPassword)) == StunVerdict::Absent);
    // The attributes before MESSAGE-INTEGRITY, in order; ICE's PRIORITY is comprehension-required and unknown to STUN.
    u16 types[8] = {};
    usize count = 0U;
    usize at = 0U;
    StunAttribute attribute;
    while (request.next(at, attribute))
    {
        types[count++] = attribute.type;
    }
    REQUIRE(count == 4U);
    CHECK(types[0] == kStunAttributeSoftware);
    CHECK(types[1] == 0x0024U);
    CHECK(types[2] == 0x8029U);
    CHECK(types[3] == kStunAttributeUsername);
    u16 unknown[4] = {};
    CHECK(request.unknown_required({}, unknown) == 1U);
    CHECK(unknown[0] == 0x0024U);
    const u16 priority[] = {0x0024U};
    CHECK(request.unknown_required(priority, unknown) == 0U);
    REQUIRE(request.find(kStunAttributeUsername, attribute));
    ConstSpan<u8> username;
    REQUIRE(stun_read_text(attribute, username));
    CHECK(same(username, text("evtj:h6vY")));

    Endpoint expected;
    REQUIRE(parse_endpoint("192.0.2.1:32853", expected));
    for (const Hex* response : {&kIpv4Response, &kIpv6Response})
    {
        const StunMessage message = parsed(response->span());
        CHECK(message.klass() == StunClass::Success);
        CHECK(message.id() == request.id());
        CHECK(message.verify(StunIntegrity::Sha1, text(kPassword)) == StunVerdict::Valid);
        REQUIRE(message.find(kStunAttributeSoftware, attribute));
        CHECK(same(attribute.value, text("test vector")));
        Endpoint mapped;
        REQUIRE(stun_binding_address(message, {}, mapped));
        if (response == &kIpv6Response)
        {
            REQUIRE(parse_endpoint("[2001:db8:1234:5678:11:2233:4455:6677]:32853", expected));
        }
        CHECK(mapped == expected);
        // The writer's XOR-MAPPED-ADDRESS is the vector's, byte for byte, and its message verifies the same way.
        u8 out[128];
        StunWriter writer(out, kStunMethodBinding, StunClass::Success, request.id());
        REQUIRE(writer.add_text(kStunAttributeSoftware, text("test vector")));
        REQUIRE(writer.add_address(kStunAttributeXorMappedAddress, expected, true));
        REQUIRE(writer.add_integrity_sha1(text(kPassword)));
        REQUIRE(writer.add_fingerprint());
        const StunMessage written = parsed(writer.bytes());
        REQUIRE(response->size == writer.bytes().size());
        StunAttribute ours;
        StunAttribute theirs;
        REQUIRE(written.find(kStunAttributeXorMappedAddress, ours));
        REQUIRE(message.find(kStunAttributeXorMappedAddress, theirs));
        CHECK(same(ours.value, theirs.value));
        CHECK(written.verify(StunIntegrity::Sha1, text(kPassword)) == StunVerdict::Valid);
    }
}

TEST_CASE("STUN: RFC 5769's long-term request is written byte for byte", "[net][stun][net-reach]")
{
    // The password is "TheMatrIX" after preparation (RFC 5769 section 2.4); the username is taken as carried.
    StunKey key;
    REQUIRE(stun_long_term_key(kStunPasswordMd5, text(kUsername), text("example.org"), text("TheMatrIX"), key) ==
            StunTextError::None);
    REQUIRE(key.size == 16U);
    const StunMessage vector = parsed(kLongTerm.span());
    CHECK(vector.verify(StunIntegrity::Sha1, key.span()) == StunVerdict::Valid);
    CHECK(!vector.fingerprinted());

    u8 out[128];
    StunWriter writer(out, kStunMethodBinding, StunClass::Request, vector.id());
    REQUIRE(writer.add_text(kStunAttributeUsername, text(kUsername)));
    REQUIRE(writer.add_text(kStunAttributeNonce, text("f//499k954d6OL34oL9FSTvy64sA")));
    REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
    REQUIRE(writer.add_integrity_sha1(key.span()));
    CHECK(same(writer.bytes(), kLongTerm.span()));

    // Quotes and trailing NUL bytes are removed before the key is made (RFC 8489 section 9.2.2).
    StunKey quoted;
    const u8 password[] = {'T', 'h', 'e', 'M', 'a', 't', 'r', 'I', 'X', 0U, 0U};
    REQUIRE(stun_long_term_key(kStunPasswordMd5, text(kUsername), text("\"example.org\""),
                               ConstSpan<u8>(password, sizeof(password)), quoted) == StunTextError::None);
    CHECK(same(quoted.span(), key.span()));
}

TEST_CASE("STUN: RFC 8489's long-term key, USERHASH and SHA-256 integrity", "[net][stun][net-reach]")
{
    // Section 9.2.2's example key.
    StunKey key;
    REQUIRE(stun_long_term_key(kStunPasswordMd5, text("user"), text("realm"), text("pass"), key) ==
            StunTextError::None);
    CHECK(same(key.span(), Hex("8493fbc53ba582fb4c044c456bdc40eb").span()));
    // Appendix B.1's USERHASH. Its MESSAGE-INTEGRITY-SHA256 was computed over a header stating 156 bytes while the
    // attributes it prints come to 136, so the printed message cannot verify; the SHA-256 key and tag are proven by
    // the round trips below instead.
    u8 userhash[kStunUserhashBytes] = {};
    REQUIRE(stun_userhash(text(kUsername), text("example.org"), userhash) == StunTextError::None);
    CHECK(same(ConstSpan<u8>(userhash, kStunUserhashBytes),
               Hex("4a3cf38fef6992bda952c6780417da0f24819415569e60b205c46e41407f1704").span()));

    StunKey sha256;
    REQUIRE(stun_long_term_key(kStunPasswordSha256, text(kUsername), text("example.org"), text("TheMatrIX"), sha256) ==
            StunTextError::None);
    REQUIRE(sha256.size == 32U);
    StunId id;
    REQUIRE(stun_new_id(id));
    for (const usize bytes : {usize{16U}, usize{20U}, usize{28U}, usize{32U}})
    {
        u8 out[256];
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add(kStunAttributeUserhash, ConstSpan<u8>(userhash, kStunUserhashBytes)));
        REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
        REQUIRE(writer.add_integrity_sha1(sha256.span()));
        REQUIRE(writer.add_integrity_sha256(sha256.span(), bytes));
        REQUIRE(writer.add_fingerprint());
        const StunMessage message = parsed(writer.bytes());
        CHECK(message.integrity() == StunIntegrity::Both);
        CHECK(message.verify(StunIntegrity::Sha1, sha256.span()) == StunVerdict::Valid);
        // Truncated tags verify only where the usage allows them (section 14.6).
        CHECK(message.verify(StunIntegrity::Sha256, sha256.span()) ==
              ((bytes == kStunSha256Bytes) ? StunVerdict::Valid : StunVerdict::Invalid));
        CHECK(message.verify(StunIntegrity::Sha256, sha256.span(), bytes) == StunVerdict::Valid);
        CHECK(message.verify(StunIntegrity::Sha256, sha256.span(), kStunMinSha256Bytes) == StunVerdict::Valid);
        CHECK(message.verify(StunIntegrity::Sha256, key.span(), bytes) == StunVerdict::Invalid);
        CHECK(message.verify(StunIntegrity::None, key.span()) == StunVerdict::Absent);
    }
    // The refusals: unprepared or control text, empty parts, an unknown algorithm, text too long.
    StunKey refused;
    CHECK(stun_long_term_key(3U, text("u"), text("r"), text("p"), refused) == StunTextError::Unsupported);
    CHECK(stun_long_term_key(kStunPasswordMd5, text("u"), text("r"), text("p\xC3\xA6ss"), refused) ==
          StunTextError::Unprepared);
    CHECK(stun_long_term_key(kStunPasswordMd5, text("u"), text("re\talm"), text("p"), refused) ==
          StunTextError::Control);
    CHECK(stun_long_term_key(kStunPasswordMd5, text("u"), text("r"), text(""), refused) == StunTextError::Empty);
    CHECK(stun_long_term_key(kStunPasswordMd5, text(""), text("r"), text("p"), refused) == StunTextError::Empty);
    CHECK(stun_long_term_key(kStunPasswordMd5, text("\xC0\xAF"), text("r"), text("p"), refused) ==
          StunTextError::NotUtf8);
    u8 long_text[800];
    std::memset(long_text, 'a', sizeof(long_text));
    CHECK(stun_long_term_key(kStunPasswordMd5, ConstSpan<u8>(long_text, 764U), text("r"), text("p"), refused) ==
          StunTextError::TooLong);
    CHECK(stun_opaque_check(ConstSpan<u8>(long_text, 764U)) == StunTextError::TooLong);
    CHECK(stun_opaque_check(text("\x7F")) == StunTextError::Control);
    CHECK(stun_opaque_check(text(" ~")) == StunTextError::None);
    CHECK(stun_userhash(text("u"), text("r\xC3\xA6"), userhash) == StunTextError::Unprepared);
}

TEST_CASE("STUN: the nonce cookie's security features", "[net][stun][net-reach]")
{
    u32 features = 0U;
    // Appendix B.1's nonce: its cookie "AAAC" sets bit 22, which IANA has not assigned.
    REQUIRE(stun_nonce_features(text("obMatJos2AAACf//499k954d6OL34oL9FSTvy64sA"), features));
    CHECK(features == 2U);
    for (const u32 bits : {kStunFeaturePasswordAlgorithms, kStunFeatureUsernameAnonymity,
                           kStunFeaturePasswordAlgorithms | kStunFeatureUsernameAnonymity, 0xFFFFFFU})
    {
        u8 cookie[kStunNonceCookieBytes];
        stun_write_nonce_cookie(bits, cookie);
        REQUIRE(stun_nonce_features(ConstSpan<u8>(cookie, kStunNonceCookieBytes), features));
        CHECK(features == bits);
    }
    u8 cookie[kStunNonceCookieBytes];
    stun_write_nonce_cookie(kStunFeaturePasswordAlgorithms, cookie);
    CHECK(same(ConstSpan<u8>(cookie, kStunNonceCookieBytes), text("obMatJos2gAAA")));
    CHECK(!stun_nonce_features(text("f//499k954d6OL34oL9FSTvy64sA"), features));
    CHECK(!stun_nonce_features(text("obMatJos2AA="), features));
    CHECK(!stun_nonce_features(text("obMatJos2AA=A"), features));
}

TEST_CASE("STUN: the reader refuses every malformed message and cut", "[net][stun][net-reach]")
{
    StunMessage message;
    // Every cut of a valid message is refused (the length no longer matches, or a header is short).
    for (usize size = 0U; size < kRequest.size; ++size)
    {
        CHECK(message.parse(ConstSpan<u8>(kRequest.bytes, size)) != StunRefusal::None);
    }
    Hex bytes = kRequest;
    const auto refusal = [&bytes, &message]() { return message.parse(bytes.span()); };
    bytes.bytes[0] |= 0x80U;
    CHECK(refusal() == StunRefusal::NotStun);
    bytes = kRequest;
    bytes.bytes[4] ^= 1U;
    CHECK(refusal() == StunRefusal::NotStun);
    bytes = kRequest;
    bytes.bytes[3] = static_cast<u8>(bytes.bytes[3] + 1U); // a length not a multiple of 4
    CHECK(refusal() == StunRefusal::NotStun);
    // Every flipped bit of the body fails FINGERPRINT or the attribute walk, but for those that hide FINGERPRINT (its
    // own type turned into another attribute, or a length that walks past it): the message then has none, which a
    // usage that requires it refuses. FINGERPRINT's 16 type bits are among them.
    usize unfingerprinted = 0U;
    for (usize at = kStunHeaderBytes; at < kRequest.size; ++at)
    {
        for (u32 bit = 0U; bit < 8U; ++bit)
        {
            bytes = kRequest;
            bytes.bytes[at] ^= static_cast<u8>(1U << bit);
            const bool accepted = refusal() == StunRefusal::None;
            CHECK((!accepted || !message.fingerprinted()));
            unfingerprinted += accepted ? 1U : 0U;
        }
    }
    CHECK(unfingerprinted >= 16U);
    // An attribute running past the end; an integrity attribute of the wrong length; one after FINGERPRINT; a
    // FINGERPRINT of the wrong length.
    StunId id;
    const auto message_of = [&id](Hex& into, const char* attributes)
    {
        const Hex body(attributes);
        u8* out = into.bytes;
        out[0] = 0U;
        out[1] = 1U;
        out[2] = static_cast<u8>(body.size >> 8U);
        out[3] = static_cast<u8>(body.size);
        out[4] = 0x21U;
        out[5] = 0x12U;
        out[6] = 0xA4U;
        out[7] = 0x42U;
        std::memcpy(out + 8U, id.bytes, kStunIdBytes);
        std::memcpy(out + kStunHeaderBytes, body.bytes, body.size);
        into.size = kStunHeaderBytes + body.size;
    };
    message_of(bytes, "80220008 41424344");
    CHECK(refusal() == StunRefusal::Malformed);
    message_of(bytes, "00080010 00000000 00000000 00000000 00000000");
    CHECK(refusal() == StunRefusal::Malformed);
    message_of(bytes, "001c000c 00000000 00000000 00000000");
    CHECK(refusal() == StunRefusal::Malformed);
    message_of(bytes, "001c0012 00000000 00000000 00000000 00000000 00000000");
    CHECK(refusal() == StunRefusal::Malformed);
    message_of(bytes, "80280008 00000000 00000000");
    CHECK(refusal() == StunRefusal::BadFingerprint);
    message_of(bytes, "80280004 00000000");
    CHECK(refusal() == StunRefusal::BadFingerprint);
    message_of(bytes, "80280004 00000000 80220000");
    CHECK(refusal() == StunRefusal::Misplaced);
    // A well-formed message's attributes after MESSAGE-INTEGRITY are ignored, but MESSAGE-INTEGRITY-SHA256 counts;
    // MESSAGE-INTEGRITY after a lone MESSAGE-INTEGRITY-SHA256 is ignored (RFC 8489 section 9).
    message_of(bytes, "00060004 75736572 00080014 00000000 00000000 00000000 00000000 00000000 80220000"
                      "001c0010 00000000 00000000 00000000 00000000");
    REQUIRE(refusal() == StunRefusal::None);
    CHECK(message.integrity() == StunIntegrity::Both);
    StunAttribute attribute;
    CHECK(!message.find(kStunAttributeSoftware, attribute));
    CHECK(message.find(kStunAttributeUsername, attribute));
    message_of(bytes, "001c0010 00000000 00000000 00000000 00000000 00080014 00000000 00000000 00000000 00000000"
                      "00000000 00010008 00010000 01020304");
    REQUIRE(refusal() == StunRefusal::None);
    CHECK(message.integrity() == StunIntegrity::Sha256);
    CHECK(!message.find(kStunAttributeMappedAddress, attribute));
    // A message too short for a header, and the framing size of a stream's prefix.
    CHECK(stun_message_size(ConstSpan<u8>(kRequest.bytes, 19U)) == 0U);
    CHECK(stun_message_size(ConstSpan<u8>(kRequest.bytes, 20U)) == kRequest.size);
    CHECK(stun_message_size(text("GET / HTTP/1.1\r\nHost: x\r\n")) == 0U);
}

TEST_CASE("STUN: attribute values keep their forms", "[net][stun][net-reach]")
{
    StunMessage message = parsed(kIpv4Response.span());
    Endpoint endpoint;
    const auto attribute_of = [](const char* hex, StunAttribute& out, Hex& storage)
    {
        storage = Hex(hex);
        out.value = storage.span();
    };
    Hex storage("");
    StunAttribute attribute;
    attribute_of("0003a147 e112a643", attribute, storage); // family 3
    CHECK(!stun_read_address(message, attribute, true, endpoint));
    attribute_of("0001a147 e112a6", attribute, storage);
    CHECK(!stun_read_address(message, attribute, true, endpoint));
    attribute_of("ff01a147 e112a643", attribute, storage); // the first byte is ignored
    REQUIRE(stun_read_address(message, attribute, true, endpoint));
    attribute_of("00018055 c0000201", attribute, storage); // MAPPED-ADDRESS, plain
    REQUIRE(stun_read_address(message, attribute, false, endpoint));
    Endpoint expected;
    REQUIRE(parse_endpoint("192.0.2.1:32853", expected));
    CHECK(endpoint == expected);

    StunErrorCode error;
    attribute_of("ffff0414 5374616c65204e6f6e6365", attribute, storage); // reserved bits ignored, class 4 number 20
    REQUIRE(stun_read_error_code(attribute, error));
    CHECK(error.code == 420U);
    CHECK(same(error.reason, text("Stale Nonce")));
    for (const char* bad : {"00000264", "00000700", "000002", "00000300 c0af"})
    {
        attribute_of(bad, attribute, storage);
        CHECK(!stun_read_error_code(attribute, error));
    }
    u16 types[2] = {};
    usize count = 0U;
    attribute_of("00240025 8029", attribute, storage);
    REQUIRE(stun_read_types(attribute, types, count));
    CHECK(count == 3U);
    CHECK(types[0] == 0x0024U);
    CHECK(types[1] == 0x0025U);
    attribute_of("002400", attribute, storage);
    CHECK(!stun_read_types(attribute, types, count));
    attribute_of("c0af", attribute, storage);
    ConstSpan<u8> value;
    CHECK(!stun_read_text(attribute, value));

    // PASSWORD-ALGORITHMS: MD5 and SHA-256 with empty parameters, one with three bytes of parameters and padding.
    const Hex list("00010000 00020000 80000003 41424300");
    usize at = 0U;
    StunPasswordAlgorithm algorithm;
    bool malformed = false;
    u16 seen[3] = {};
    usize entries = 0U;
    while (stun_next_password_algorithm(list.span(), at, algorithm, malformed))
    {
        seen[entries++] = algorithm.algorithm;
    }
    CHECK(!malformed);
    REQUIRE(entries == 3U);
    CHECK(seen[0] == kStunPasswordMd5);
    CHECK(seen[1] == kStunPasswordSha256);
    CHECK(same(algorithm.parameters, text("ABC")));
    at = 0U;
    const Hex cut("00010004 4142");
    CHECK(!stun_next_password_algorithm(cut.span(), at, algorithm, malformed));
    CHECK(malformed);
    at = 0U;
    const Hex short_entry("000100");
    CHECK(!stun_next_password_algorithm(short_entry.span(), at, algorithm, malformed));
    CHECK(malformed);
}

TEST_CASE("STUN: the writer keeps forms, limits and the integrity order", "[net][stun][net-reach]")
{
    StunId id;
    REQUIRE(stun_new_id(id));
    u8 out[1024];
    // Too small for a header, or a method past 12 bits.
    CHECK(!StunWriter(Span<u8>(out, 19U), kStunMethodBinding, StunClass::Request, id).ok());
    CHECK(!StunWriter(out, 0x1000U, StunClass::Request, id).ok());
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        CHECK(!writer.add(kStunAttributeMessageIntegrity, text("x"))); // the dedicated adds only
        CHECK(!writer.ok());
        CHECK(writer.bytes().empty());
    }
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_fingerprint());
        CHECK(!writer.add_integrity_sha1(text("k"))); // nothing after FINGERPRINT
    }
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_integrity_sha256(text("k")));
        CHECK(!writer.add_integrity_sha1(text("k"))); // MESSAGE-INTEGRITY never follows the SHA-256 one
    }
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_integrity_sha1(text("k")));
        CHECK(!writer.add(kStunAttributeSoftware, text("late"))); // nothing but integrity and FINGERPRINT after
    }
    for (const usize bytes : {usize{12U}, usize{18U}, usize{36U}})
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        CHECK(!writer.add_integrity_sha256(text("k"), bytes));
    }
    // Text limits: a USERNAME under 509 bytes, others under 128 characters, all well-formed UTF-8.
    u8 long_text[600];
    std::memset(long_text, 'a', sizeof(long_text));
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        CHECK(writer.add_text(kStunAttributeUsername, ConstSpan<u8>(long_text, 508U)));
        CHECK(!writer.add_text(kStunAttributeUsername, ConstSpan<u8>(long_text, 509U)));
    }
    {
        // 127 two-byte characters (254 bytes) pass, 128 do not.
        u8 wide[256];
        for (usize index = 0U; index < sizeof(wide); index += 2U)
        {
            wide[index] = 0xC3U;
            wide[index + 1U] = 0xA7U;
        }
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        CHECK(writer.add_text(kStunAttributeRealm, ConstSpan<u8>(wide, 254U)));
        CHECK(!writer.add_text(kStunAttributeRealm, ConstSpan<u8>(wide, 256U)));
    }
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Request, id);
        CHECK(!writer.add_text(kStunAttributeSoftware, text("\xC0\xAF")));
    }
    for (const u16 code : {u16{299U}, u16{700U}})
    {
        StunWriter writer(out, kStunMethodBinding, StunClass::Error, id);
        CHECK(!writer.add_error_code(code, text("x")));
    }
    {
        // Out of room: an attribute that does not fit fails, and the writer stays failed.
        StunWriter writer(Span<u8>(out, 27U), kStunMethodBinding, StunClass::Request, id);
        CHECK(!writer.add(kStunAttributeSoftware, text("12345")));
        CHECK(!writer.add(kStunAttributeSoftware, text("")));
    }
    {
        // Padding is zero; the length counts it; unknown types round-trip.
        StunWriter writer(out, kStunMethodBinding, StunClass::Error, id);
        const u16 unknown[] = {0x0024U, 0x7FFFU, 0x0001U};
        REQUIRE(writer.add_error_code(420U, text("Unknown Attribute")));
        REQUIRE(writer.add_types(kStunAttributeUnknownAttributes, unknown));
        REQUIRE(writer.add(0xC001U, text("a")));
        const ConstSpan<u8> bytes = writer.bytes();
        CHECK(bytes.size() == kStunHeaderBytes + 28U + 12U + 8U);
        CHECK(bytes[bytes.size() - 1U] == 0U);
        CHECK(bytes[bytes.size() - 3U] == 0U);
        const StunMessage message = parsed(bytes);
        StunAttribute attribute;
        REQUIRE(message.find(kStunAttributeErrorCode, attribute));
        StunErrorCode error;
        REQUIRE(stun_read_error_code(attribute, error));
        CHECK(error.code == 420U);
        REQUIRE(message.find(kStunAttributeUnknownAttributes, attribute));
        u16 types[3] = {};
        usize count = 0U;
        REQUIRE(stun_read_types(attribute, types, count));
        CHECK(count == 3U);
        CHECK(types[1] == 0x7FFFU);
    }
}

TEST_CASE("STUN: a transaction's retransmissions, timeout and outcomes", "[net][stun][net-reach]")
{
    const StunTimers timers;
    StunId id;
    REQUIRE(stun_new_id(id));
    constexpr u64 ms = 1'000'000U;
    // Section 6.2.1's schedule with a 500 ms RTO: sends at 0, 500, 1500, 3500, 7500, 15500, 31500 ms, failure at 39500.
    StunTransaction transaction;
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, timers, 0U);
    const u64 sends[] = {500U, 1500U, 3500U, 7500U, 15500U, 31500U};
    for (const u64 send : sends)
    {
        REQUIRE(transaction.deadline_ns() == send * ms);
        CHECK(!transaction.on_timer((send * ms) - 1U));
        CHECK(transaction.on_timer(send * ms));
    }
    CHECK(transaction.sent() == 7U);
    CHECK(transaction.deadline_ns() == 39500U * ms);
    CHECK(!transaction.on_timer(39500U * ms));
    CHECK(transaction.outcome() == StunOutcome::TimedOut);
    CHECK(transaction.deadline_ns() == kNeverNs);

    // An answer to the first send yields its RTT; after a retransmission none (Karn's rule).
    const Hex response_bytes("01010000 2112a442 000000000000000000000000");
    Hex matching = response_bytes;
    std::memcpy(matching.bytes + 8U, id.bytes, kStunIdBytes);
    const StunMessage response = parsed(matching.span());
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, timers, 1000U);
    REQUIRE(transaction.matches(response));
    CHECK(!transaction.matches(parsed(response_bytes.span())));
    // Its ID under another method (an Allocate success; one bit of a 401 flipped) answers no Binding request.
    Hex other_method("01030000 2112a442 000000000000000000000000");
    std::memcpy(other_method.bytes + 8U, id.bytes, kStunIdBytes);
    CHECK(!transaction.matches(parsed(other_method.span())));
    CHECK(transaction.on_answer(1000U + (42U * ms)) == 42U * ms);
    CHECK(transaction.outcome() == StunOutcome::Answered);
    CHECK(!transaction.matches(response));
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, timers, 0U);
    REQUIRE(transaction.on_timer(500U * ms));
    CHECK(transaction.on_answer(600U * ms) == 0U);

    // Responses discarded for their integrity end it IntegrityViolated, at once on a reliable transport.
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, timers, 0U);
    transaction.on_discarded();
    CHECK(transaction.outcome() == StunOutcome::Pending);
    for (const u64 send : sends)
    {
        REQUIRE(transaction.on_timer(send * ms));
    }
    CHECK(!transaction.on_timer(39500U * ms));
    CHECK(transaction.outcome() == StunOutcome::IntegrityViolated);
    transaction.start(id, iana::kStunMethodBinding, true, 500U * ms, timers, 0U);
    CHECK(transaction.deadline_ns() == timers.reliable_timeout_ns);
    transaction.on_discarded();
    CHECK(transaction.outcome() == StunOutcome::IntegrityViolated);
    transaction.start(id, iana::kStunMethodBinding, true, 500U * ms, timers, 0U);
    CHECK(!transaction.on_timer(timers.reliable_timeout_ns));
    CHECK(transaction.outcome() == StunOutcome::TimedOut);
    CHECK(transaction.sent() == 1U);
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, timers, 0U);
    transaction.on_transport_failure();
    CHECK(transaction.outcome() == StunOutcome::Failed);
    // One request only: the wait is Rm times the RTO.
    StunTimers single = timers;
    single.requests = 1U;
    transaction.start(id, iana::kStunMethodBinding, false, 100U * ms, single, 0U);
    CHECK(transaction.deadline_ns() == 1600U * ms);

    // The per-server RTO: the initial one until a sample, RFC 6298 after, never under the floor, stale in ten minutes.
    StunRto rto;
    CHECK(rto.rto_ns(timers, 0U) == 500U * ms);
    rto.on_sample(200U * ms, 1U);
    CHECK(rto.rto_ns(timers, 2U) == 600U * ms); // 200 + 4 * 100
    StunTimers fast = timers;
    fast.min_rto_ns = 0U;
    for (u64 sample = 0U; sample < 20U; ++sample)
    {
        rto.on_sample(20U * ms, 3U + sample);
    }
    CHECK(rto.rto_ns(fast, 23U) < 200U * ms);
    CHECK(rto.rto_ns(timers, 23U) == 500U * ms);
    CHECK(rto.rto_ns(fast, 22U + StunRto::kStaleNs + 1U) == 500U * ms);
    // A transaction without a sample keeps the estimate fresh from its own end.
    rto.on_transaction(22U + StunRto::kStaleNs);
    CHECK(rto.rto_ns(fast, 22U + StunRto::kStaleNs + 1U) < 200U * ms);
    CHECK(rto.rto_ns(fast, 23U + (2U * StunRto::kStaleNs)) == 500U * ms);
}

namespace
{
class Passwords final : public StunCredentials
{
public:
    [[nodiscard]] bool password(ConstSpan<u8> username, ConstSpan<u8>& out) const noexcept override
    {
        if (!same(username, text("evtj:h6vY")))
        {
            return false;
        }
        out = text(kPassword);
        return true;
    }
};

ConstSpan<u8> answer(ConstSpan<u8> request, const StunServerConfig& config, Span<u8> out)
{
    Endpoint source;
    REQUIRE(parse_endpoint("192.0.2.1:32853", source));
    return stun_answer_binding(request, source, config, out);
}

u16 error_of(ConstSpan<u8> response)
{
    const StunMessage message = parsed(response);
    REQUIRE(message.klass() == StunClass::Error);
    StunAttribute attribute;
    REQUIRE(message.find(kStunAttributeErrorCode, attribute));
    StunErrorCode error;
    REQUIRE(stun_read_error_code(attribute, error));
    return error.code;
}
} // namespace

TEST_CASE("STUN: the Binding server answers, authenticates and refuses", "[net][stun][net-reach]")
{
    u8 out[512];
    const Passwords passwords;
    const u16 ice[] = {0x0024U, 0x0025U}; // PRIORITY and USE-CANDIDATE, which ICE defines
    StunServerConfig config;
    config.software = text("Cerid");
    config.credentials = &passwords;
    config.understood = ice;
    config.fingerprint = true;

    // RFC 5769's request authenticates: a success with the source's address, MESSAGE-INTEGRITY by the same algorithm
    // under the same password, no USERNAME, and FINGERPRINT.
    ConstSpan<u8> response = answer(kRequest.span(), config, out);
    StunMessage message = parsed(response);
    CHECK(message.klass() == StunClass::Success);
    CHECK(message.integrity() == StunIntegrity::Sha1);
    CHECK(message.verify(StunIntegrity::Sha1, text(kPassword)) == StunVerdict::Valid);
    CHECK(message.fingerprinted());
    StunAttribute attribute;
    CHECK(!message.find(kStunAttributeUsername, attribute));
    Endpoint mapped;
    REQUIRE(stun_binding_address(message, {}, mapped));
    Endpoint source;
    REQUIRE(parse_endpoint("192.0.2.1:32853", source));
    CHECK(mapped == source);

    // Without PRIORITY understood, 420 listing it (after authentication: integrity included).
    config.understood = {};
    response = answer(kRequest.span(), config, out);
    CHECK(error_of(response) == 420U);
    message = parsed(response);
    CHECK(message.verify(StunIntegrity::Sha1, text(kPassword)) == StunVerdict::Valid);
    REQUIRE(message.find(kStunAttributeUnknownAttributes, attribute));
    CHECK(same(attribute.value, Hex("0024").span()));
    config.understood = ice;

    // Another password: 401, no integrity. No USERNAME or integrity: 400.
    StunId id;
    REQUIRE(stun_new_id(id));
    u8 request[256];
    {
        StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_text(kStunAttributeUsername, text("evtj:h6vY")));
        REQUIRE(writer.add_integrity_sha256(text("wrong")));
        REQUIRE(writer.add_fingerprint());
        response = answer(writer.bytes(), config, out);
        CHECK(error_of(response) == 401U);
        CHECK(parsed(response).integrity() == StunIntegrity::None);
    }
    {
        StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_text(kStunAttributeUsername, text("someone:else")));
        REQUIRE(writer.add_integrity_sha256(text(kPassword)));
        REQUIRE(writer.add_fingerprint());
        CHECK(error_of(answer(writer.bytes(), config, out)) == 401U);
    }
    {
        StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_fingerprint());
        CHECK(error_of(answer(writer.bytes(), config, out)) == 400U);
    }
    {
        // SHA-256 integrity is answered with SHA-256 (section 9.1.3), whole; a truncated tag is refused unless the
        // usage allows truncation (section 14.6).
        StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_text(kStunAttributeUsername, text("evtj:h6vY")));
        REQUIRE(writer.add_integrity_sha1(text(kPassword)));
        REQUIRE(writer.add_integrity_sha256(text(kPassword), 16U));
        REQUIRE(writer.add_fingerprint());
        CHECK(error_of(answer(writer.bytes(), config, out)) == 401U);
        config.min_sha256 = 16U;
        message = parsed(answer(writer.bytes(), config, out));
        config.min_sha256 = kStunSha256Bytes;
        CHECK(message.klass() == StunClass::Success);
        CHECK(message.integrity() == StunIntegrity::Sha256);
        CHECK(message.verify(StunIntegrity::Sha256, text(kPassword)) == StunVerdict::Valid);
    }
    {
        // Nothing for: no FINGERPRINT where it is required, an indication, a response, another method, not STUN.
        StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_text(kStunAttributeUsername, text("evtj:h6vY")));
        REQUIRE(writer.add_integrity_sha1(text(kPassword)));
        CHECK(answer(writer.bytes(), config, out).empty());
        StunWriter indication(request, kStunMethodBinding, StunClass::Indication, id);
        REQUIRE(indication.add_fingerprint());
        CHECK(answer(indication.bytes(), config, out).empty());
        CHECK(answer(kIpv4Response.span(), StunServerConfig{}, out).empty());
        StunWriter other(request, 0x003U, StunClass::Request, id);
        REQUIRE(other.add_fingerprint());
        CHECK(answer(other.bytes(), config, out).empty());
        CHECK(answer(text("not a STUN message at all"), config, out).empty());
        CHECK(answer(kRequest.span(), config, Span<u8>(out, 40U)).empty()); // no room
    }
    {
        // A public server: no credentials, no FINGERPRINT; RFC 8489's attributes it does not expect are ignored.
        StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
        Endpoint seven;
        REQUIRE(parse_endpoint("[2001:db8::7]:7", seven));
        REQUIRE(writer.add_address(kStunAttributeXorMappedAddress, seven, true));
        message = parsed(answer(writer.bytes(), StunServerConfig{}, out));
        CHECK(message.klass() == StunClass::Success);
        CHECK(!message.fingerprinted());
        CHECK(!message.find(kStunAttributeSoftware, attribute));
        REQUIRE(stun_binding_address(message, {}, mapped));
        CHECK(mapped == source);
        // A response with an unknown comprehension-required attribute fails the client's transaction.
        StunWriter success(request, kStunMethodBinding, StunClass::Success, id);
        REQUIRE(success.add_address(kStunAttributeXorMappedAddress, source, true));
        REQUIRE(success.add(0x0024U, text("abcd")));
        CHECK(!stun_binding_address(parsed(success.bytes()), {}, mapped));
        CHECK(stun_binding_address(parsed(success.bytes()), ice, mapped));
    }
}

TEST_CASE("STUN: a usage judges an authenticated Binding request before it is answered", "[net][stun][net-reach]")
{
    u8 out[512];
    const Passwords passwords;
    const u16 ice[] = {0x0024U, 0x0025U};
    StunServerConfig config;
    config.credentials = &passwords;
    config.understood = ice;
    config.fingerprint = true;
    Endpoint source;
    REQUIRE(parse_endpoint("192.0.2.1:32853", source));

    // RFC 5769's request authenticates: its username and key are the usage's to read, and a usage's error (ICE's 487)
    // is answered with the request's integrity and FINGERPRINT.
    StunBindingRequest request;
    REQUIRE(stun_judge_binding(kRequest.span(), config, request));
    CHECK(request.error == 0U);
    CHECK(request.answer == StunIntegrity::Sha1);
    CHECK(same(request.username, text("evtj:h6vY")));
    CHECK(same(request.key, text(kPassword)));
    StunAttribute attribute;
    REQUIRE(request.message.find(0x0024U, attribute)); // PRIORITY, the usage's to read
    CHECK(attribute.value.size() == 4U);
    ConstSpan<u8> response = stun_write_binding_answer(request, source, kStunErrorRoleConflict, config, out);
    StunMessage message = parsed(response);
    CHECK(error_of(response) == 487U);
    CHECK(message.verify(StunIntegrity::Sha1, text(kPassword)) == StunVerdict::Valid);
    CHECK(message.fingerprinted());
    CHECK(!message.find(kStunAttributeXorMappedAddress, attribute));
    REQUIRE(message.find(kStunAttributeErrorCode, attribute));
    StunErrorCode error;
    REQUIRE(stun_read_error_code(attribute, error));
    CHECK(same(error.reason, text("Role Conflict")));
    // No usage error: the success stun_answer_binding writes, byte for byte.
    u8 whole[512];
    response = stun_write_binding_answer(request, source, 0U, config, out);
    CHECK(same(response, stun_answer_binding(kRequest.span(), source, config, whole)));

    // A request that did not authenticate keeps its own error whatever the usage says, and is answered without
    // integrity; one the server refuses outright is never judged.
    config.credentials = nullptr;
    StunServerConfig strict = config;
    class Nobody final : public StunCredentials
    {
    public:
        [[nodiscard]] bool password(ConstSpan<u8>, ConstSpan<u8>&) const noexcept override { return false; }
    } nobody{};
    strict.credentials = &nobody;
    REQUIRE(stun_judge_binding(kRequest.span(), strict, request));
    CHECK(request.error == 401U);
    CHECK(request.key.empty());
    response = stun_write_binding_answer(request, source, kStunErrorRoleConflict, strict, out);
    CHECK(error_of(response) == 401U);
    CHECK(parsed(response).integrity() == StunIntegrity::None);
    CHECK(!stun_judge_binding(kIpv4Response.span(), strict, request));
    CHECK(!stun_judge_binding(text("not STUN"), strict, request));
}

TEST_CASE("STUN: a cancelled transaction sends no more and ends neither answered nor failed", "[net][stun][net-reach]")
{
    const StunTimers timers;
    StunId id;
    REQUIRE(stun_new_id(id));
    constexpr u64 ms = 1'000'000U;
    // Cancelled at once: the schedule's end, 39.5 s, with no request sent in between, then Cancelled.
    StunTransaction transaction;
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, timers, 0U);
    transaction.cancel();
    CHECK(transaction.cancelled());
    CHECK(transaction.deadline_ns() == 39500U * ms);
    for (u64 at = 0U; at < 39500U; at += 250U)
    {
        CHECK(!transaction.on_timer(at * ms));
    }
    CHECK(transaction.outcome() == StunOutcome::Pending);
    CHECK(!transaction.on_timer(39500U * ms));
    CHECK(transaction.outcome() == StunOutcome::Cancelled);
    CHECK(transaction.deadline_ns() == kNeverNs);

    // Cancelled after three sends: the same end; an answer before it is still taken (Karn's rule: no sample).
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, timers, 0U);
    CHECK(transaction.on_timer(500U * ms));
    CHECK(transaction.on_timer(1500U * ms));
    transaction.cancel();
    CHECK(transaction.deadline_ns() == 39500U * ms);
    CHECK(transaction.sent() == 3U);
    CHECK(!transaction.on_timer(3500U * ms));
    StunMessage answer;
    u8 bytes[64];
    StunWriter writer(bytes, kStunMethodBinding, StunClass::Success, id);
    REQUIRE(writer.ok());
    REQUIRE(answer.parse(writer.bytes()) == StunRefusal::None);
    CHECK(transaction.matches(answer));
    CHECK(transaction.on_answer(20000U * ms) == 0U);
    CHECK(transaction.outcome() == StunOutcome::Answered);
    transaction.cancel(); // an ended transaction stays ended
    CHECK(transaction.outcome() == StunOutcome::Answered);
    CHECK(transaction.deadline_ns() == kNeverNs);

    // A single-request schedule and a reliable transport keep their ends: Rm RTOs, and Ti.
    StunTimers once = timers;
    once.requests = 1U;
    transaction.start(id, iana::kStunMethodBinding, false, 500U * ms, once, 0U);
    transaction.cancel();
    CHECK(transaction.deadline_ns() == 8000U * ms);
    transaction.start(id, iana::kStunMethodBinding, true, 500U * ms, timers, 0U);
    transaction.cancel();
    CHECK(transaction.deadline_ns() == 39500U * ms);
    CHECK(!transaction.on_timer(39500U * ms));
    CHECK(transaction.outcome() == StunOutcome::Cancelled);
}

TEST_CASE("STUN: a Binding transaction over real loopback sockets", "[net][stun][net-reach]")
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    SocketError error = SocketError::Failed;
    UdpSocket server = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    UdpSocket client = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);

    StunId id;
    REQUIRE(stun_new_id(id));
    u8 request[64];
    StunWriter writer(request, kStunMethodBinding, StunClass::Request, id);
    REQUIRE(writer.add_text(kStunAttributeSoftware, text("Cerid test client")));
    REQUIRE(writer.add_fingerprint());
    const OutgoingDatagram sent[] = {{writer.bytes(), server.local_endpoint()}};
    REQUIRE(client.send(sent).count == 1U);
    StunTransaction transaction;
    transaction.start(id, iana::kStunMethodBinding, false, 500'000'000U, StunTimers{}, 0U);

    u8 storage[2048];
    ReceivedDatagram slot;
    slot.storage = Span<u8>(storage);
    REQUIRE(server.wait_readable(2'000'000'000U));
    REQUIRE(server.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 1U);
    StunServerConfig config;
    config.fingerprint = true;
    u8 out[256];
    const ConstSpan<u8> reply = stun_answer_binding(ConstSpan<u8>(storage, slot.size), slot.peer, config, out);
    REQUIRE(!reply.empty());
    const OutgoingDatagram back[] = {{reply, slot.peer}};
    REQUIRE(server.send(back).count == 1U);

    REQUIRE(client.wait_readable(2'000'000'000U));
    ReceivedDatagram answer_slot;
    answer_slot.storage = Span<u8>(storage);
    REQUIRE(client.receive(Span<ReceivedDatagram>(&answer_slot, 1U)).count == 1U);
    const StunMessage response = parsed(ConstSpan<u8>(storage, answer_slot.size));
    REQUIRE(transaction.matches(response));
    CHECK(response.fingerprinted());
    Endpoint mapped;
    REQUIRE(stun_binding_address(response, {}, mapped));
    CHECK(mapped == client.local_endpoint());
    CHECK(transaction.on_answer(1U) == 1U);
}

namespace
{
// A scripted server's response: ERROR-CODE when `error` is not 0, the attributes `extra` adds, then the integrity
// `integrity` names under `key` and FINGERPRINT.
struct Scripted
{
    u8 bytes[2048] = {};
    usize size = 0U;

    template <typename Extra>
    Scripted(const StunId& id, StunClass klass, u16 error, StunIntegrity integrity, ConstSpan<u8> key, Extra extra)
    {
        StunWriter writer(bytes, kStunMethodBinding, klass, id);
        if (error != 0U)
        {
            REQUIRE(writer.add_error_code(error, text("scripted")));
        }
        extra(writer);
        if (integrity == StunIntegrity::Sha1 || integrity == StunIntegrity::Both)
        {
            REQUIRE(writer.add_integrity_sha1(key));
        }
        if (integrity == StunIntegrity::Sha256 || integrity == StunIntegrity::Both)
        {
            REQUIRE(writer.add_integrity_sha256(key));
        }
        REQUIRE(writer.add_fingerprint());
        REQUIRE(writer.ok());
        size = writer.bytes().size();
    }

    Scripted(const StunId& id, StunClass klass, u16 error, StunIntegrity integrity, ConstSpan<u8> key)
        : Scripted(id, klass, error, integrity, key, [](StunWriter&) {})
    {
    }

    [[nodiscard]] ConstSpan<u8> span() const { return ConstSpan<u8>(bytes, size); }
};

// A request sealed by `client` and its transaction, started at time 0 with a 500 ms RTO.
struct Sent
{
    u8 bytes[2048] = {};
    usize size = 0U;
    StunId id;
    StunTransaction transaction;
    StunMessage message;

    Sent(StunClient& client, StunAttempt& attempt, bool reliable = false)
    {
        REQUIRE(stun_new_id(id));
        StunWriter writer(bytes, kStunMethodBinding, StunClass::Request, id);
        REQUIRE(client.seal(writer, attempt));
        size = writer.bytes().size();
        REQUIRE(message.parse(ConstSpan<u8>(bytes, size)) == StunRefusal::None);
        transaction.start(id, kStunMethodBinding, reliable, 500'000'000U, StunTimers{}, 0U);
    }

    StunReply judge(StunClient& client, StunAttempt& attempt, ConstSpan<u8> response, u64 now_ns = 20'000'000U)
    {
        StunMessage parsed_response;
        REQUIRE(parsed_response.parse(response) == StunRefusal::None);
        return client.on_response(attempt, transaction, parsed_response, now_ns);
    }

    // Runs the transaction's timers out.
    StunOutcome run_out()
    {
        while (transaction.outcome() == StunOutcome::Pending)
        {
            static_cast<void>(transaction.on_timer(transaction.deadline_ns()));
        }
        return transaction.outcome();
    }
};

void add_password_algorithms(StunWriter& writer, ConstSpan<u8> list)
{
    REQUIRE(writer.add(kStunAttributePasswordAlgorithms, list));
}

void add_nonce(StunWriter& writer, u32 features, const char* rest)
{
    u8 nonce[64];
    stun_write_nonce_cookie(features, Span<u8, kStunNonceCookieBytes>(nonce, kStunNonceCookieBytes));
    usize size = kStunNonceCookieBytes;
    for (; rest[0] != '\0'; ++rest)
    {
        nonce[size++] = static_cast<u8>(rest[0]);
    }
    REQUIRE(writer.add(kStunAttributeNonce, ConstSpan<u8>(nonce, size)));
}

ConstSpan<u8> attribute_of(const StunMessage& message, u16 type)
{
    StunAttribute attribute;
    REQUIRE(message.find(type, attribute));
    return attribute.value;
}

StunKey long_term(u16 algorithm, const char* realm)
{
    StunKey key;
    REQUIRE(stun_long_term_key(algorithm, text("user"), text(realm), text("pass"), key) == StunTextError::None);
    return key;
}

// SHA-256 then an unknown algorithm then MD5, none with parameters.
const Hex kOffered("0002 0000 0007 0000 0001 0000");
constexpr u32 kBothFeatures = kStunFeaturePasswordAlgorithms | kStunFeatureUsernameAnonymity;
} // namespace

TEST_CASE("STUN client: short-term integrity, the algorithm match and both discards", "[net][stun][net-reach]")
{
    StunClientConfig config;
    config.mechanism = StunMechanism::ShortTerm;
    config.username = text("evtj:h6vY");
    config.password = text(kPassword);
    config.fingerprint = true;
    StunClient client(config);
    const ConstSpan<u8> key = text(kPassword);

    // Without an external indication the first request carries both integrity attributes (section 9.1.2); the
    // Binding server answers SHA-256, which every later request then carries alone (section 9.1.5).
    StunAttempt attempt;
    Sent first(client, attempt);
    CHECK(attempt.sent == StunIntegrity::Both);
    CHECK(same(attribute_of(first.message, kStunAttributeUsername), text("evtj:h6vY")));
    CHECK(first.message.verify(StunIntegrity::Sha1, key) == StunVerdict::Valid);
    CHECK(first.message.verify(StunIntegrity::Sha256, key) == StunVerdict::Valid);
    CHECK(first.message.fingerprinted());
    const Passwords passwords;
    StunServerConfig server;
    server.credentials = &passwords;
    server.fingerprint = true;
    u8 out[512];
    const ConstSpan<u8> answered = answer(ConstSpan<u8>(first.bytes, first.size), server, out);
    StunReply reply = first.judge(client, attempt, answered);
    CHECK(reply.kind == StunReplyKind::Accepted);
    CHECK(reply.rtt_ns == 20'000'000U);
    CHECK(first.transaction.outcome() == StunOutcome::Answered);
    CHECK(client.integrity() == StunIntegrity::Sha256);
    Endpoint mapped;
    CHECK(stun_binding_address(parsed(answered), {}, mapped));
    // The same response again matches no pending transaction.
    CHECK(first.judge(client, attempt, answered).kind == StunReplyKind::Ignored);

    StunAttempt second_attempt;
    Sent second(client, second_attempt);
    CHECK(second.message.integrity() == StunIntegrity::Sha256);
    CHECK(second_attempt.sent == StunIntegrity::Sha256);
    // Discarded: another key, no integrity, and SHA-1 to a request that carried SHA-256 alone (section 9.1.4).
    CHECK(second
              .judge(client, second_attempt,
                     Scripted(second.id, StunClass::Success, 0U, StunIntegrity::Sha256, text("wrong")).span())
              .kind == StunReplyKind::Discarded);
    CHECK(
        second
            .judge(client, second_attempt, Scripted(second.id, StunClass::Success, 0U, StunIntegrity::None, key).span())
            .kind == StunReplyKind::Discarded);
    CHECK(
        second
            .judge(client, second_attempt, Scripted(second.id, StunClass::Success, 0U, StunIntegrity::Sha1, key).span())
            .kind == StunReplyKind::Discarded);
    // An unauthenticated 401 is discarded too under short-term credentials, not taken as a failure.
    CHECK(
        second
            .judge(client, second_attempt, Scripted(second.id, StunClass::Error, 401U, StunIntegrity::None, key).span())
            .kind == StunReplyKind::Discarded);
    CHECK(second.transaction.outcome() == StunOutcome::Pending);
    // Not this transaction's: another ID; no FINGERPRINT where the usage requires it.
    StunId other;
    REQUIRE(stun_new_id(other));
    CHECK(
        second.judge(client, second_attempt, Scripted(other, StunClass::Success, 0U, StunIntegrity::Sha256, key).span())
            .kind == StunReplyKind::Ignored);
    {
        u8 bare[128];
        StunWriter writer(bare, kStunMethodBinding, StunClass::Success, second.id);
        REQUIRE(writer.add_integrity_sha256(key));
        CHECK(second.judge(client, second_attempt, writer.bytes()).kind == StunReplyKind::Ignored);
    }
    // Every response discarded: the end is IntegrityViolated, not TimedOut (section 9.1.4).
    CHECK(second.run_out() == StunOutcome::IntegrityViolated);

    // Over a reliable transport the first discard ends the transaction.
    StunAttempt reliable_attempt;
    Sent reliable(client, reliable_attempt, true);
    CHECK(reliable
              .judge(client, reliable_attempt,
                     Scripted(reliable.id, StunClass::Success, 0U, StunIntegrity::Sha256, text("wrong")).span())
              .kind == StunReplyKind::Discarded);
    CHECK(reliable.transaction.outcome() == StunOutcome::IntegrityViolated);

    // A truncated SHA-256 tag verifies only where the usage allows truncation.
    {
        StunAttempt truncated_attempt;
        Sent truncated(client, truncated_attempt);
        u8 bytes[128];
        StunWriter writer(bytes, kStunMethodBinding, StunClass::Success, truncated.id);
        REQUIRE(writer.add_integrity_sha256(key, 16U));
        REQUIRE(writer.add_fingerprint());
        CHECK(truncated.judge(client, truncated_attempt, writer.bytes()).kind == StunReplyKind::Discarded);
        config.min_sha256 = 16U;
        StunClient lenient(config);
        config.min_sha256 = kStunSha256Bytes;
        StunAttempt lenient_attempt;
        Sent allowed(lenient, lenient_attempt);
        StunWriter again(bytes, kStunMethodBinding, StunClass::Success, allowed.id);
        REQUIRE(again.add_integrity_sha256(key, 16U));
        REQUIRE(again.add_fingerprint());
        CHECK(allowed.judge(lenient, lenient_attempt, again.bytes()).kind == StunReplyKind::Accepted);
    }

    // An external indication of SHA-1 alone (ICE, RFC 8445): only MESSAGE-INTEGRITY, and only it back.
    config.integrity = StunIntegrity::Sha1;
    StunClient ice(config);
    StunAttempt ice_attempt;
    Sent check(ice, ice_attempt);
    CHECK(check.message.integrity() == StunIntegrity::Sha1);
    CHECK(check.judge(ice, ice_attempt, Scripted(check.id, StunClass::Success, 0U, StunIntegrity::Both, key).span())
              .kind == StunReplyKind::Discarded);
    CHECK(check.judge(ice, ice_attempt, Scripted(check.id, StunClass::Success, 0U, StunIntegrity::Sha1, key).span())
              .kind == StunReplyKind::Accepted);
}

TEST_CASE("STUN client: section 6.3.4's error classes after authentication", "[net][stun][net-reach]")
{
    StunClientConfig config;
    config.mechanism = StunMechanism::ShortTerm;
    config.username = text("evtj:h6vY");
    config.password = text(kPassword);
    config.integrity = StunIntegrity::Sha256;
    const u16 priority[] = {0x0024U};
    config.understood = priority;
    StunClient client(config);
    const ConstSpan<u8> key = text(kPassword);

    const auto judged = [&](u16 error, StunClass klass, auto extra)
    {
        StunAttempt attempt;
        Sent sent(client, attempt);
        return sent.judge(client, attempt, Scripted(sent.id, klass, error, StunIntegrity::Sha256, key, extra).span());
    };
    const auto none = [](StunWriter&) {};
    StunReply reply = judged(420U, StunClass::Error,
                             [](StunWriter& writer)
                             {
                                 const u16 listed[] = {0x7FFFU};
                                 REQUIRE(writer.add_types(kStunAttributeUnknownAttributes, listed));
                             });
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::Rejected && reply.error == 420U));
    const u16 codes[] = {300U, 400U, 401U, 403U, 438U, 487U, 600U, 699U};
    for (const u16 code : codes)
    {
        reply = judged(code, StunClass::Error, none);
        CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::Rejected && reply.error == code));
    }
    // Comprehension-required attributes neither RFC 8489 nor the usage defines fail a success and an error alike;
    // ones the usage understands and comprehension-optional ones do not.
    reply = judged(0U, StunClass::Success, [](StunWriter& writer) { REQUIRE(writer.add(0x7FFFU, text("abcd"))); });
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::UnknownAttributes));
    reply = judged(500U, StunClass::Error, [](StunWriter& writer) { REQUIRE(writer.add(0x0042U, text("abcd"))); });
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::UnknownAttributes));
    reply = judged(0U, StunClass::Success,
                   [](StunWriter& writer)
                   {
                       REQUIRE(writer.add(0x0024U, text("abcd")));
                       REQUIRE(writer.add(0xC001U, text("abcd")));
                   });
    CHECK(reply.kind == StunReplyKind::Accepted);
    // An error response without ERROR-CODE, or with a malformed one.
    reply = judged(0U, StunClass::Error, none);
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::NoErrorCode));
    reply = judged(0U, StunClass::Error,
                   [](StunWriter& writer) { REQUIRE(writer.add(kStunAttributeErrorCode, text("x"))); });
    CHECK(reply.failure == StunFailure::NoErrorCode);

    // 5xx: resent in new transactions at most four times (section 6.3.4), counted across them.
    StunAttempt attempt;
    for (u32 resend = 0U; resend < StunAttempt::kMaxServerErrors; ++resend)
    {
        Sent sent(client, attempt);
        const u16 code = static_cast<u16>(500U + resend);
        reply =
            sent.judge(client, attempt, Scripted(sent.id, StunClass::Error, code, StunIntegrity::Sha256, key).span());
        CHECK((reply.kind == StunReplyKind::Retry && reply.error == code));
        CHECK(sent.transaction.outcome() == StunOutcome::Answered);
    }
    Sent last(client, attempt);
    reply = last.judge(client, attempt, Scripted(last.id, StunClass::Error, 599U, StunIntegrity::Sha256, key).span());
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::ServerErrors));
    // The RTT sample follows Karn's rule: none after a retransmission.
    StunAttempt late_attempt;
    Sent late(client, late_attempt);
    CHECK(late.transaction.on_timer(late.transaction.deadline_ns()));
    reply = late.judge(client, late_attempt,
                       Scripted(late.id, StunClass::Success, 0U, StunIntegrity::Sha256, key).span(), 900'000'000U);
    CHECK((reply.kind == StunReplyKind::Accepted && reply.rtt_ns == 0U));

    // An unauthenticated 487 or 403 (ICE's role conflict, consent's revocation) is discarded, never acted on.
    for (const u16 code : {u16{487U}, u16{403U}})
    {
        StunAttempt forged_attempt;
        Sent forged(client, forged_attempt);
        reply = forged.judge(client, forged_attempt,
                             Scripted(forged.id, StunClass::Error, code, StunIntegrity::None, key).span());
        CHECK(reply.kind == StunReplyKind::Discarded);
    }

    // reset() forgets what was learnt and takes the new credentials.
    StunClientConfig other = config;
    other.integrity = StunIntegrity::Sha1;
    other.username = text("abcd:efgh");
    client.reset(other);
    CHECK(client.integrity() == StunIntegrity::Sha1);
    StunAttempt renewed;
    Sent fresh(client, renewed);
    CHECK(fresh.message.integrity() == StunIntegrity::Sha1);
    StunAttribute name;
    REQUIRE(fresh.message.find(kStunAttributeUsername, name));
    CHECK(same(name.value, text("abcd:efgh")));

    // No credentials (a public server): responses are taken as they come, a 401 is a failure.
    StunClient anyone(StunClientConfig{});
    StunAttempt open_attempt;
    Sent plain(anyone, open_attempt);
    CHECK(plain.message.integrity() == StunIntegrity::None);
    CHECK(!plain.message.fingerprinted());
    CHECK(plain.judge(anyone, open_attempt, Scripted(plain.id, StunClass::Error, 401U, StunIntegrity::None, key).span())
              .failure == StunFailure::Rejected);
    Sent public_binding(anyone, open_attempt);
    CHECK(public_binding
              .judge(anyone, open_attempt,
                     Scripted(public_binding.id, StunClass::Success, 0U, StunIntegrity::None, key).span())
              .kind == StunReplyKind::Accepted);
}

TEST_CASE("STUN client: the long-term challenge, bid-down checks and retries", "[net][stun][net-reach]")
{
    StunClientConfig config;
    config.mechanism = StunMechanism::LongTerm;
    config.username = text("user");
    config.password = text("pass");
    StunClient client(config);

    // The first request carries no credentials (section 9.2.3.1).
    StunAttempt attempt;
    Sent first(client, attempt);
    CHECK(attempt.sent == StunIntegrity::None);
    StunAttribute attribute;
    CHECK(!first.message.find(kStunAttributeUsername, attribute));
    CHECK(!first.message.find(kStunAttributeRealm, attribute));
    CHECK(!client.challenged());
    // A success to it, which no authenticating server sends (a forgery, or a 401 with one bit flipped), is discarded
    // as an integrity failure: the transaction goes on, and the challenge below still answers it.
    const Scripted bare_success(first.id, StunClass::Success, 0U, StunIntegrity::None, {});
    CHECK(first.judge(client, attempt, bare_success.span()).kind == StunReplyKind::Discarded);
    CHECK(first.transaction.outcome() == StunOutcome::Pending);

    // 401 with the nonce cookie (password algorithms, username anonymity) and a list: the first supported entry of
    // the server's order is chosen, SHA-256 here.
    const Scripted challenge(first.id, StunClass::Error, 401U, StunIntegrity::None, {},
                             [](StunWriter& writer)
                             {
                                 REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                                 add_nonce(writer, kBothFeatures, "first");
                                 add_password_algorithms(writer, kOffered.span());
                             });
    StunReply reply = first.judge(client, attempt, challenge.span());
    CHECK((reply.kind == StunReplyKind::Retry && reply.error == 401U && reply.rtt_ns == 20'000'000U));
    CHECK(client.challenged());
    CHECK(client.integrity() == StunIntegrity::Sha256);

    // The retry: USERHASH, REALM and NONCE copied, PASSWORD-ALGORITHMS echoed byte for byte with PASSWORD-ALGORITHM,
    // and MESSAGE-INTEGRITY-SHA256 alone under the SHA-256 key.
    const StunKey sha256 = long_term(kStunPasswordSha256, "example.org");
    Sent second(client, attempt);
    u8 hash[kStunUserhashBytes];
    REQUIRE(stun_userhash(text("user"), text("example.org"), hash) == StunTextError::None);
    CHECK(same(attribute_of(second.message, kStunAttributeUserhash), ConstSpan<u8>(hash, kStunUserhashBytes)));
    CHECK(!second.message.find(kStunAttributeUsername, attribute));
    CHECK(same(attribute_of(second.message, kStunAttributeRealm), text("example.org")));
    CHECK(same(attribute_of(second.message, kStunAttributePasswordAlgorithms), kOffered.span()));
    CHECK(same(attribute_of(second.message, kStunAttributePasswordAlgorithm), Hex("0002 0000").span()));
    CHECK(second.message.integrity() == StunIntegrity::Sha256);
    CHECK(second.message.verify(StunIntegrity::Sha256, sha256.span()) == StunVerdict::Valid);
    u32 features = 0U;
    CHECK(stun_nonce_features(attribute_of(second.message, kStunAttributeNonce), features));

    // 438 with a new nonce: retried with it; a 438 repeating the nonce the request carried fails.
    const auto stale = [](const StunId& id, const char* rest)
    {
        return Scripted(id, StunClass::Error, 438U, StunIntegrity::None, {},
                        [rest](StunWriter& writer)
                        {
                            REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                            add_nonce(writer, kBothFeatures, rest);
                            add_password_algorithms(writer, kOffered.span());
                        });
    };
    reply = second.judge(client, attempt, stale(second.id, "second").span());
    CHECK((reply.kind == StunReplyKind::Retry && reply.error == 438U));
    Sent third(client, attempt);
    ConstSpan<u8> nonce = attribute_of(third.message, kStunAttributeNonce);
    CHECK(same(nonce.subspan(kStunNonceCookieBytes), text("second")));
    reply = third.judge(client, attempt, stale(third.id, "second").span());
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::StaleNonce));

    // An authenticated success; one under another key, or bearing the bid-down sign, is discarded.
    StunAttempt next_attempt;
    Sent next(client, next_attempt);
    CHECK(next.judge(client, next_attempt,
                     Scripted(next.id, StunClass::Success, 0U, StunIntegrity::Sha256, text("wrong")).span())
              .kind == StunReplyKind::Discarded);
    CHECK(next.judge(client, next_attempt,
                     Scripted(next.id, StunClass::Success, 0U, StunIntegrity::Sha256, sha256.span(),
                              [](StunWriter& writer) { add_nonce(writer, kStunFeaturePasswordAlgorithms, "x"); })
                         .span())
              .kind == StunReplyKind::Discarded);
    CHECK(next.judge(client, next_attempt,
                     Scripted(next.id, StunClass::Success, 0U, StunIntegrity::Sha256, sha256.span()).span())
              .kind == StunReplyKind::Accepted);

    // A 400 without integrity is as if never received: the transaction ends TimedOut, not IntegrityViolated.
    StunAttempt bad_attempt;
    Sent bad(client, bad_attempt);
    CHECK(
        bad.judge(client, bad_attempt, Scripted(bad.id, StunClass::Error, 400U, StunIntegrity::None, {}).span()).kind ==
        StunReplyKind::Discarded);
    CHECK(bad.run_out() == StunOutcome::TimedOut);

    // A 401 to these credentials in the same realm: nothing to change, no retry. In a new realm: a new key, while a
    // request sealed before it still verifies its answer under the key it was sealed with.
    StunAttempt before_attempt;
    Sent before(client, before_attempt);
    StunAttempt refused_attempt;
    Sent refused(client, refused_attempt);
    reply = refused.judge(client, refused_attempt, stale(refused.id, "third").span()); // a fresh nonce: retried
    CHECK(reply.kind == StunReplyKind::Retry);
    Sent refused_again(client, refused_attempt);
    const auto unauthenticated = [](const StunId& id, const char* realm)
    {
        return Scripted(id, StunClass::Error, 401U, StunIntegrity::None, {},
                        [realm](StunWriter& writer)
                        {
                            REQUIRE(writer.add_text(kStunAttributeRealm, text(realm)));
                            add_nonce(writer, kBothFeatures, "realm");
                            add_password_algorithms(writer, kOffered.span());
                        });
    };
    reply = refused_again.judge(client, refused_attempt, unauthenticated(refused_again.id, "example.org").span());
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::Refused));
    StunAttempt moved_attempt;
    Sent moved(client, moved_attempt);
    reply = moved.judge(client, moved_attempt, unauthenticated(moved.id, "other.example").span());
    CHECK(reply.kind == StunReplyKind::Retry);
    Sent moved_again(client, moved_attempt);
    CHECK(moved_again.message.verify(StunIntegrity::Sha256, long_term(kStunPasswordSha256, "other.example").span()) ==
          StunVerdict::Valid);
    CHECK(before
              .judge(client, before_attempt,
                     Scripted(before.id, StunClass::Success, 0U, StunIntegrity::Sha256, sha256.span()).span())
              .kind == StunReplyKind::Accepted);

    // Four challenge retries at most for one request.
    StunAttempt looping;
    for (u32 round = 0U; round < StunAttempt::kMaxChallenges; ++round)
    {
        Sent sent(client, looping);
        const char* rests[] = {"a", "b", "c", "d"};
        CHECK(sent.judge(client, looping, stale(sent.id, rests[round]).span()).kind == StunReplyKind::Retry);
    }
    Sent capped(client, looping);
    reply = capped.judge(client, looping, stale(capped.id, "e").span());
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::Challenges));
}

TEST_CASE("STUN client: long challenge text is echoed whole, and seal refusals", "[net][stun][net-reach]")
{
    StunClientConfig config;
    config.mechanism = StunMechanism::LongTerm;
    config.username = text("user");
    config.password = text("pass");
    StunClient client(config);

    // A realm of 200 characters and a nonce of 700 bytes: past what a sender writes as text (127 characters) yet
    // within what a receiver reads (763 bytes), so they are copied as received, byte for byte (section 9.2.5).
    u8 realm[200];
    std::memset(realm, 'r', sizeof(realm));
    u8 nonce[700];
    std::memset(nonce, 'n', sizeof(nonce));
    const ConstSpan<u8> long_realm(realm, sizeof(realm));
    const ConstSpan<u8> long_nonce(nonce, sizeof(nonce));
    StunAttempt attempt;
    Sent first(client, attempt);
    const Scripted challenge(first.id, StunClass::Error, 401U, StunIntegrity::None, {},
                             [&](StunWriter& writer)
                             {
                                 REQUIRE(writer.add(kStunAttributeRealm, long_realm));
                                 REQUIRE(writer.add(kStunAttributeNonce, long_nonce));
                             });
    CHECK(first.judge(client, attempt, challenge.span()).kind == StunReplyKind::Retry);
    Sent second(client, attempt);
    CHECK(same(attribute_of(second.message, kStunAttributeRealm), long_realm));
    CHECK(same(attribute_of(second.message, kStunAttributeNonce), long_nonce));
    StunKey key;
    REQUIRE(stun_long_term_key(kStunPasswordMd5, text("user"), long_realm, text("pass"), key) == StunTextError::None);
    CHECK(second.message.verify(StunIntegrity::Sha1, key.span()) == StunVerdict::Valid);
    CHECK(second.message.verify(StunIntegrity::Sha256, key.span()) == StunVerdict::Valid);

    // A nonce one byte past the reader's text limit cannot be taken.
    StunClient other(config);
    StunAttempt other_attempt;
    Sent refused(other, other_attempt);
    u8 too_long[kStunMaxReadText + 1U];
    std::memset(too_long, 'n', sizeof(too_long));
    const Scripted past(refused.id, StunClass::Error, 401U, StunIntegrity::None, {},
                        [&](StunWriter& writer)
                        {
                            REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                            REQUIRE(writer.add(kStunAttributeNonce, ConstSpan<u8>(too_long, sizeof(too_long))));
                        });
    const StunReply reply = refused.judge(other, other_attempt, past.span());
    CHECK((reply.kind == StunReplyKind::Failed && reply.failure == StunFailure::Unusable));
    CHECK(!other.challenged());
    // The bid-down sign on any other response is ignored, also before credentials were sent (section 9.2.5).
    StunAttempt plain_attempt;
    Sent plain(other, plain_attempt);
    const Scripted signed_down(plain.id, StunClass::Success, 0U, StunIntegrity::None, {},
                               [](StunWriter& writer) { add_nonce(writer, kStunFeaturePasswordAlgorithms, "n"); });
    CHECK(plain.judge(other, plain_attempt, signed_down.span()).kind == StunReplyKind::Discarded);
    CHECK(plain.run_out() == StunOutcome::IntegrityViolated);

    // seal is false when the request cannot be written: storage too small for the credentials, a USERNAME of 509
    // bytes (section 14.3 keeps it under 509).
    StunId id;
    REQUIRE(stun_new_id(id));
    u8 small[kStunHeaderBytes + 8U];
    StunWriter cramped(small, kStunMethodBinding, StunClass::Request, id);
    StunAttempt cramped_attempt;
    CHECK(!client.seal(cramped, cramped_attempt));
    u8 name[kStunMaxUsername + 1U];
    std::memset(name, 'u', sizeof(name));
    StunClientConfig short_term;
    short_term.mechanism = StunMechanism::ShortTerm;
    short_term.username = ConstSpan<u8>(name, sizeof(name));
    short_term.password = text(kPassword);
    StunClient long_name(short_term);
    u8 bytes[2048];
    StunWriter writer(bytes, kStunMethodBinding, StunClass::Request, id);
    StunAttempt long_name_attempt;
    CHECK(!long_name.seal(writer, long_name_attempt));
    short_term.username = ConstSpan<u8>(name, kStunMaxUsername);
    StunClient longest_name(short_term);
    StunWriter fits(bytes, kStunMethodBinding, StunClass::Request, id);
    CHECK(longest_name.seal(fits, long_name_attempt));
}

TEST_CASE("STUN client: challenges it must not retry, and an RFC 5389 server", "[net][stun][net-reach]")
{
    StunClientConfig config;
    config.mechanism = StunMechanism::LongTerm;
    config.username = text("user");
    config.password = text("pass");

    const auto first_reply = [&config](auto extra, u16 error = 401U)
    {
        StunClient client(config);
        StunAttempt attempt;
        Sent sent(client, attempt);
        return sent.judge(client, attempt,
                          Scripted(sent.id, StunClass::Error, error, StunIntegrity::None, {}, extra).span());
    };
    const auto failure = [&first_reply](auto extra)
    {
        return first_reply(extra).failure;
    };
    // The nonce cookie promises PASSWORD-ALGORITHMS that are absent: a bid-down, never retried (section 9.2.5).
    CHECK(failure(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                  add_nonce(writer, kStunFeaturePasswordAlgorithms, "n");
              }) == StunFailure::BidDown);
    // A list without a supported algorithm; one supported only with parameters; a malformed list; one too long.
    CHECK(failure(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                  add_nonce(writer, kBothFeatures, "n");
                  add_password_algorithms(writer, Hex("0007 0000").span());
              }) == StunFailure::NoAlgorithm);
    CHECK(failure(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                  add_nonce(writer, kBothFeatures, "n");
                  add_password_algorithms(writer, Hex("0002 0004 01020304").span());
              }) == StunFailure::NoAlgorithm);
    CHECK(failure(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                  add_nonce(writer, kBothFeatures, "n");
                  add_password_algorithms(writer, Hex("0002 00").span());
              }) == StunFailure::Unusable);
    CHECK(failure(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                  add_nonce(writer, kBothFeatures, "n");
                  u8 list[kStunMaxReadText + 4U] = {};
                  for (usize at = 0U; at < sizeof(list); at += 4U)
                  {
                      list[at + 1U] = 2U; // SHA-256, repeated past what the client keeps to echo
                  }
                  add_password_algorithms(writer, ConstSpan<u8>(list, sizeof(list)));
              }) == StunFailure::Unusable);
    // No REALM, no NONCE, a realm OpaqueString is not applied to (non-ASCII), a realm past the reader's text limit.
    CHECK(failure([](StunWriter& writer) { add_nonce(writer, 0U, "n"); }) == StunFailure::Unusable);
    CHECK(failure([](StunWriter& writer) { REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org"))); }) ==
          StunFailure::Unusable);
    CHECK(failure(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("\xC3\xA9xample.org")));
                  add_nonce(writer, 0U, "n");
              }) == StunFailure::Unusable);
    CHECK(failure(
              [](StunWriter& writer)
              {
                  u8 realm[kStunMaxReadText + 1U];
                  std::memset(realm, 'r', sizeof(realm));
                  REQUIRE(writer.add(kStunAttributeRealm, ConstSpan<u8>(realm, sizeof(realm))));
                  add_nonce(writer, 0U, "n");
              }) == StunFailure::Unusable);
    // An unknown comprehension-required attribute fails a challenge before it is taken.
    CHECK(failure(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                  add_nonce(writer, 0U, "n");
                  REQUIRE(writer.add(0x7FFEU, text("abcd")));
              }) == StunFailure::UnknownAttributes);
    // A 438 to a request that carried no nonce.
    CHECK(first_reply(
              [](StunWriter& writer)
              {
                  REQUIRE(writer.add_text(kStunAttributeRealm, text("example.org")));
                  add_nonce(writer, 0U, "n");
              },
              438U)
              .failure == StunFailure::Rejected);

    // An RFC 5389 server: no cookie, no list. The retry carries USERNAME, no algorithm attributes and both integrity
    // attributes under the MD5 key; its MESSAGE-INTEGRITY answer makes later requests SHA-1 only.
    StunClient client(config);
    StunAttempt attempt;
    Sent first(client, attempt);
    StunAttempt concurrent_attempt;
    Sent concurrent(client, concurrent_attempt);
    const auto plain = [](const StunId& id, const char* nonce)
    {
        return Scripted(id, StunClass::Error, 401U, StunIntegrity::None, {},
                        [nonce](StunWriter& writer)
                        {
                            REQUIRE(writer.add_text(kStunAttributeRealm, text("\"example.org\"")));
                            REQUIRE(writer.add_text(kStunAttributeNonce, text(nonce)));
                        });
    };
    CHECK(first.judge(client, attempt, plain(first.id, "f00d").span()).kind == StunReplyKind::Retry);
    // A second request's challenge arrives after the first was learnt: retried with the newer credentials as they are.
    CHECK(concurrent.judge(client, concurrent_attempt, plain(concurrent.id, "beef").span()).kind ==
          StunReplyKind::Retry);
    Sent second(client, attempt);
    StunAttribute attribute;
    CHECK(same(attribute_of(second.message, kStunAttributeUsername), text("user")));
    CHECK(same(attribute_of(second.message, kStunAttributeRealm), text("\"example.org\"")));
    CHECK(same(attribute_of(second.message, kStunAttributeNonce), text("f00d")));
    CHECK(!second.message.find(kStunAttributePasswordAlgorithms, attribute));
    CHECK(!second.message.find(kStunAttributePasswordAlgorithm, attribute));
    CHECK(!second.message.find(kStunAttributeUserhash, attribute));
    const StunKey md5 = long_term(kStunPasswordMd5, "example.org");
    CHECK(second.message.integrity() == StunIntegrity::Both);
    CHECK(second.message.verify(StunIntegrity::Sha1, md5.span()) == StunVerdict::Valid);
    CHECK(second.message.verify(StunIntegrity::Sha256, md5.span()) == StunVerdict::Valid);
    CHECK(
        second
            .judge(client, attempt, Scripted(second.id, StunClass::Success, 0U, StunIntegrity::Sha1, md5.span()).span())
            .kind == StunReplyKind::Accepted);
    CHECK(client.integrity() == StunIntegrity::Sha1);
    StunAttempt third_attempt;
    Sent third(client, third_attempt);
    CHECK(third.message.integrity() == StunIntegrity::Sha1);
    // A 401 without a nonce cookie or REALM to a credentialed request cannot be taken.
    CHECK(third
              .judge(client, third_attempt,
                     Scripted(third.id, StunClass::Error, 401U, StunIntegrity::None, {},
                              [](StunWriter& writer) { REQUIRE(writer.add_text(kStunAttributeNonce, text("n"))); })
                         .span())
              .failure == StunFailure::Unusable);
}
