// crd-net -- STUN (NET-REACH; docs/design/network-foundation.md#stun; RFC 8489).

#include <crd/containers/checksum.hpp>
#include <crd/containers/wire_bytes.hpp>
#include <crd/core/base64.hpp>
#include <crd/core/utf8.hpp>
#include <crd/crypto/provider.hpp>
#include <crd/net/stun.hpp>

#include <cstring>

namespace crd::net
{
namespace
{
using cont::wire_load;
using cont::wire_store;

constexpr u8 kCookieText[] = {'o', 'b', 'M', 'a', 't', 'J', 'o', 's', '2'};
constexpr usize kCookieTextBytes = sizeof(kCookieText);
constexpr usize kAttributeHeaderBytes = 4U;
constexpr usize kFingerprintBytes = 4U;
// The longest username, realm and password a long-term key or USERHASH is made of, with the two colons.
constexpr usize kMaxKeyText = (3U * kStunMaxReadText) + 2U;

[[nodiscard]] constexpr usize padded(usize length) noexcept
{
    return (length + 3U) & ~usize{3U};
}

[[nodiscard]] bool header_valid(cont::ConstSpan<u8> bytes) noexcept
{
    return bytes.size() >= kStunHeaderBytes && (bytes[0] & 0xC0U) == 0U &&
           wire_load<u32>(bytes, 4U) == kStunMagicCookie && (wire_load<u16>(bytes, 2U) & 3U) == 0U;
}

// The CRC FINGERPRINT holds for the message before `at` (section 14.7).
[[nodiscard]] u32 fingerprint_of(cont::ConstSpan<u8> message, usize at) noexcept
{
    return cont::crc32(message.first(at)) ^ kStunFingerprintXor;
}

// Section 14: the characters of well-formed UTF-8 text.
[[nodiscard]] usize characters(cont::ConstSpan<u8> text) noexcept
{
    usize count = 0U;
    for (usize at = 0U; at < text.size(); ++count)
    {
        at += utf8_sequence_length(text.data() + at, text.size() - at);
    }
    return count;
}

// Trailing NUL bytes, and with `quotes` one pair of double quotes around the rest (section 9.2.2), removed.
[[nodiscard]] cont::ConstSpan<u8> trimmed(cont::ConstSpan<u8> text, bool quotes) noexcept
{
    usize size = text.size();
    while (size != 0U && text[size - 1U] == 0U)
    {
        --size;
    }
    text = text.first(size);
    if (quotes && size >= 2U && text[0] == '"' && text[size - 1U] == '"')
    {
        text = text.subspan(1U, size - 2U);
    }
    return text;
}

// username ":" realm [":" password] into `out`; its length, or 0 when a part is too long.
[[nodiscard]] usize joined(cont::ConstSpan<u8> username, cont::ConstSpan<u8> realm, const cont::ConstSpan<u8>* password,
                           u8 (&out)[kMaxKeyText]) noexcept
{
    if (username.size() > kStunMaxReadText || realm.size() > kStunMaxReadText ||
        (password != nullptr && password->size() > kStunMaxReadText))
    {
        return 0U;
    }
    usize at = 0U;
    const auto put = [&out, &at](cont::ConstSpan<u8> part)
    {
        if (!part.empty())
        {
            std::memcpy(out + at, part.data(), part.size());
        }
        at += part.size();
    };
    put(username);
    out[at++] = ':';
    put(realm);
    if (password != nullptr)
    {
        out[at++] = ':';
        put(*password);
    }
    return at;
}

[[nodiscard]] StunTextError worse(StunTextError a, StunTextError b) noexcept
{
    return (a != StunTextError::None) ? a : b;
}

// Every comprehension-required attribute RFC 8489 defines: one a usage does not expect is known and ignored (section
// 6.3), never answered with 420.
constexpr u16 kStunDefined[] = {
    iana::kStunAttributeMappedAddress,     iana::kStunAttributeUsername,   iana::kStunAttributeErrorCode,
    iana::kStunAttributeUnknownAttributes, iana::kStunAttributeRealm,      iana::kStunAttributeNonce,
    iana::kStunAttributePasswordAlgorithm, iana::kStunAttributeUserhash,   iana::kStunAttributeXorMappedAddress,
};
} // namespace

cont::ConstSpan<u8> stun_reason_phrase(u16 code) noexcept
{
    struct Phrase
    {
        u16 code;
        const char* text;
    };
    // RFC 8489 section 14.8, RFC 8445 section 7.3.1.1, RFC 7675 section 5.1 and RFC 8656 section 19.
    static constexpr Phrase kPhrases[] = {
        {iana::kStunErrorTryAlternate, "Try Alternate"},
        {iana::kStunErrorBadRequest, "Bad Request"},
        {iana::kStunErrorUnauthenticated, "Unauthenticated"},
        {iana::kStunErrorForbidden, "Forbidden"},
        {iana::kStunErrorUnknownAttribute, "Unknown Attribute"},
        {iana::kStunErrorAllocationMismatch, "Allocation Mismatch"},
        {iana::kStunErrorStaleNonce, "Stale Nonce"},
        {iana::kStunErrorAddressFamilyNotSupported, "Address Family not Supported"},
        {iana::kStunErrorWrongCredentials, "Wrong Credentials"},
        {iana::kStunErrorUnsupportedTransportProtocol, "Unsupported Transport Protocol"},
        {iana::kStunErrorPeerAddressFamilyMismatch, "Peer Address Family Mismatch"},
        {iana::kStunErrorAllocationQuotaReached, "Allocation Quota Reached"},
        {iana::kStunErrorRoleConflict, "Role Conflict"},
        {iana::kStunErrorServerError, "Server Error"},
        {iana::kStunErrorInsufficientCapacity, "Insufficient Capacity"},
    };
    for (const Phrase& phrase : kPhrases)
    {
        if (phrase.code == code)
        {
            return cont::ConstSpan<u8>(reinterpret_cast<const u8*>(phrase.text), std::strlen(phrase.text));
        }
    }
    return {};
}

bool stun_new_id(StunId& out) noexcept
{
    StunId id;
    if (crypto::random_bytes(cont::Span<u8>(id.bytes, kStunIdBytes)) != crypto::CryptoError::None)
    {
        return false;
    }
    out = id;
    return true;
}

usize stun_message_size(cont::ConstSpan<u8> prefix) noexcept
{
    return header_valid(prefix) ? kStunHeaderBytes + wire_load<u16>(prefix, 2U) : 0U;
}

// ---- StunMessage ----

StunRefusal StunMessage::parse(cont::ConstSpan<u8> bytes) noexcept
{
    *this = StunMessage{};
    if (!header_valid(bytes) || kStunHeaderBytes + wire_load<u16>(bytes, 2U) != bytes.size())
    {
        return StunRefusal::NotStun;
    }
    // Section 9: once MESSAGE-INTEGRITY is seen only MESSAGE-INTEGRITY-SHA256 and FINGERPRINT count; once a
    // MESSAGE-INTEGRITY-SHA256 is seen only FINGERPRINT does; FINGERPRINT is last (section 14.7).
    usize sha1 = 0U;
    usize sha256 = 0U;
    usize fingerprint = 0U;
    usize counted = bytes.size();
    for (usize at = kStunHeaderBytes; at < bytes.size();)
    {
        if (bytes.size() - at < kAttributeHeaderBytes)
        {
            return StunRefusal::Malformed;
        }
        const u16 type = wire_load<u16>(bytes, at);
        const usize length = wire_load<u16>(bytes, at + 2U);
        if (bytes.size() - at - kAttributeHeaderBytes < padded(length))
        {
            return StunRefusal::Malformed;
        }
        if (fingerprint != 0U)
        {
            return StunRefusal::Misplaced;
        }
        if (type == iana::kStunAttributeFingerprint)
        {
            if (length != kFingerprintBytes)
            {
                return StunRefusal::BadFingerprint;
            }
            fingerprint = at;
        }
        else if (type == iana::kStunAttributeMessageIntegrity && sha1 == 0U && sha256 == 0U)
        {
            if (length != kStunSha1Bytes)
            {
                return StunRefusal::Malformed;
            }
            sha1 = at;
        }
        else if (type == iana::kStunAttributeMessageIntegritySha256 && sha256 == 0U)
        {
            if (length < kStunMinSha256Bytes || length > kStunSha256Bytes || (length & 3U) != 0U)
            {
                return StunRefusal::Malformed;
            }
            sha256 = at;
        }
        if (counted == bytes.size() && (sha1 != 0U || sha256 != 0U || fingerprint != 0U))
        {
            counted = at;
        }
        at += kAttributeHeaderBytes + padded(length);
    }
    if (fingerprint != 0U && wire_load<u32>(bytes, fingerprint + kAttributeHeaderBytes) !=
                                 fingerprint_of(bytes, fingerprint))
    {
        return StunRefusal::BadFingerprint;
    }
    m_bytes = bytes;
    std::memcpy(m_id.bytes, bytes.data() + 8U, kStunIdBytes);
    m_type = wire_load<u16>(bytes, 0U);
    m_counted = counted;
    m_sha1 = sha1;
    m_sha256 = sha256;
    m_fingerprint = fingerprint;
    return StunRefusal::None;
}

StunIntegrity StunMessage::integrity() const noexcept
{
    return static_cast<StunIntegrity>((m_sha1 != 0U ? 1U : 0U) | (m_sha256 != 0U ? 2U : 0U));
}

bool StunMessage::next(usize& at, StunAttribute& out) const noexcept
{
    if (at < kStunHeaderBytes)
    {
        at = kStunHeaderBytes;
    }
    if (at >= m_counted)
    {
        return false;
    }
    const usize length = wire_load<u16>(m_bytes, at + 2U);
    out.type = wire_load<u16>(m_bytes, at);
    out.value = m_bytes.subspan(at + kAttributeHeaderBytes, length);
    at += kAttributeHeaderBytes + padded(length);
    return true;
}

bool StunMessage::find(u16 type, StunAttribute& out) const noexcept
{
    usize at = 0U;
    StunAttribute attribute;
    while (next(at, attribute))
    {
        if (attribute.type == type)
        {
            out = attribute;
            return true;
        }
    }
    return false;
}

usize StunMessage::unknown_required(cont::ConstSpan<u16> understood, cont::Span<u16> out) const noexcept
{
    // One bit per comprehension-required type: each is listed once, in linear time whatever the message holds.
    u64 seen[0x8000U / 64U] = {};
    usize count = 0U;
    usize at = 0U;
    StunAttribute attribute;
    while (next(at, attribute))
    {
        const u16 type = attribute.type;
        if (!stun_comprehension_required(type) || (seen[type / 64U] & (u64{1} << (type % 64U))) != 0U)
        {
            continue;
        }
        seen[type / 64U] |= u64{1} << (type % 64U);
        bool known = false;
        for (const u16 defined : kStunDefined)
        {
            known = known || defined == type;
        }
        for (usize index = 0U; !known && index < understood.size(); ++index)
        {
            known = understood[index] == type;
        }
        if (!known)
        {
            if (count < out.size())
            {
                out[count] = type;
            }
            ++count;
        }
    }
    return count;
}

StunVerdict StunMessage::verify(StunIntegrity which, cont::ConstSpan<u8> key, usize min_sha256) const noexcept
{
    const bool sha1 = which == StunIntegrity::Sha1;
    const usize at = sha1 ? m_sha1 : m_sha256;
    if ((which != StunIntegrity::Sha1 && which != StunIntegrity::Sha256) || at == 0U)
    {
        return StunVerdict::Absent;
    }
    const usize length = wire_load<u16>(m_bytes, at + 2U);
    if (!sha1 && length < min_sha256)
    {
        return StunVerdict::Invalid;
    }
    // The header with its length ending at this attribute, then everything between the header and the attribute.
    u8 header[kStunHeaderBytes];
    std::memcpy(header, m_bytes.data(), kStunHeaderBytes);
    wire_store<u16>(header, 2U, static_cast<u16>(at + kAttributeHeaderBytes + length - kStunHeaderBytes));
    const cont::ConstSpan<u8> parts[] = {cont::ConstSpan<u8>(header, kStunHeaderBytes),
                                         m_bytes.subspan(kStunHeaderBytes, at - kStunHeaderBytes)};
    u8 tag[kStunSha256Bytes] = {};
    const crypto::CryptoError error =
        sha1 ? crypto::legacy_hmac_sha1(key, parts, cont::Span<u8, kStunSha1Bytes>(tag, kStunSha1Bytes))
             : crypto::kdf_mac(crypto::AlgorithmId::HkdfSha256, key, parts, cont::Span<u8>(tag, kStunSha256Bytes));
    const bool same = crypto::constant_time_equal(cont::ConstSpan<u8>(tag, length),
                                                  m_bytes.subspan(at + kAttributeHeaderBytes, length));
    return (error == crypto::CryptoError::None && same) ? StunVerdict::Valid : StunVerdict::Invalid;
}

// ---- Attribute values ----

bool stun_read_address(const StunMessage& message, const StunAttribute& attribute, bool xored,
                       Endpoint& out) noexcept
{
    return stun_read_address(message.bytes(), attribute, xored, out);
}

bool stun_read_address(cont::ConstSpan<u8> header, const StunAttribute& attribute, bool xored, Endpoint& out) noexcept
{
    const cont::ConstSpan<u8> value = attribute.value;
    if (value.size() < 4U || header.size() < kStunHeaderBytes)
    {
        return false;
    }
    const u8 family = value[1];
    const bool v4 = family == 0x01U;
    const usize bytes = v4 ? 4U : 16U;
    if ((!v4 && family != 0x02U) || value.size() != 4U + bytes)
    {
        return false;
    }
    // The cookie and transaction ID as the header holds them, the mask of X-Port and X-Address.
    const cont::ConstSpan<u8> mask = header.subspan(4U, 16U);
    Endpoint endpoint;
    endpoint.address.family = v4 ? AddressFamily::V4 : AddressFamily::V6;
    endpoint.port = static_cast<u16>(wire_load<u16>(value, 2U) ^ (xored ? (kStunMagicCookie >> 16U) : 0U));
    for (usize index = 0U; index < bytes; ++index)
    {
        endpoint.address.bytes[index] = static_cast<u8>(value[4U + index] ^ (xored ? mask[index] : 0U));
    }
    out = endpoint;
    return true;
}

bool stun_read_error_code(const StunAttribute& attribute, StunErrorCode& out) noexcept
{
    const cont::ConstSpan<u8> value = attribute.value;
    if (value.size() < 4U || value.size() - 4U > kStunMaxReadText)
    {
        return false;
    }
    const u32 klass = value[2] & 0x07U; // the reserved bits are ignored (section 14.8)
    const u32 number = value[3];
    const cont::ConstSpan<u8> reason = value.subspan(4U);
    if (klass < 3U || klass > 6U || number > 99U || !utf8_valid(reason.data(), reason.size()))
    {
        return false;
    }
    out.code = static_cast<u16>((klass * 100U) + number);
    out.reason = reason;
    return true;
}

bool stun_read_text(const StunAttribute& attribute, cont::ConstSpan<u8>& out) noexcept
{
    if (attribute.value.size() > kStunMaxReadText || !utf8_valid(attribute.value.data(), attribute.value.size()))
    {
        return false;
    }
    out = attribute.value;
    return true;
}

bool stun_read_types(const StunAttribute& attribute, cont::Span<u16> out, usize& count) noexcept
{
    if ((attribute.value.size() & 1U) != 0U)
    {
        return false;
    }
    count = attribute.value.size() / 2U;
    for (usize index = 0U; index < count && index < out.size(); ++index)
    {
        out[index] = wire_load<u16>(attribute.value, 2U * index);
    }
    return true;
}

bool stun_next_password_algorithm(cont::ConstSpan<u8> list, usize& at, StunPasswordAlgorithm& out,
                                  bool& malformed) noexcept
{
    malformed = false;
    if (at >= list.size())
    {
        return false;
    }
    if (list.size() - at < 4U)
    {
        malformed = true;
        return false;
    }
    const usize length = wire_load<u16>(list, at + 2U);
    // The last entry's padding may be cut by its attribute's own: the attribute's length excludes it.
    const usize room = list.size() - at - 4U;
    if (room < length)
    {
        malformed = true;
        return false;
    }
    out.algorithm = wire_load<u16>(list, at);
    out.parameters = list.subspan(at + 4U, length);
    at += 4U + ((padded(length) <= room) ? padded(length) : room);
    return true;
}

bool stun_nonce_features(cont::ConstSpan<u8> nonce, u32& features) noexcept
{
    if (nonce.size() < kStunNonceCookieBytes || std::memcmp(nonce.data(), kCookieText, kCookieTextBytes) != 0)
    {
        return false;
    }
    u32 bits = 0U;
    for (usize index = kCookieTextBytes; index < kStunNonceCookieBytes; ++index)
    {
        const u32 value = base64_value(nonce[index]);
        if (value == 64U)
        {
            return false;
        }
        bits = (bits << 6U) | value;
    }
    features = bits;
    return true;
}

void stun_write_nonce_cookie(u32 features, cont::Span<u8, kStunNonceCookieBytes> out) noexcept
{
    const u8 bits[3] = {static_cast<u8>(features >> 16U), static_cast<u8>(features >> 8U), static_cast<u8>(features)};
    std::memcpy(out.data(), kCookieText, kCookieTextBytes);
    base64_encode(bits, sizeof(bits), out.data() + kCookieTextBytes);
}

// ---- Keys ----

StunTextError stun_opaque_check(cont::ConstSpan<u8> text) noexcept
{
    if (text.empty())
    {
        return StunTextError::Empty;
    }
    if (text.size() > kStunMaxReadText)
    {
        return StunTextError::TooLong;
    }
    for (const u8 c : text)
    {
        if (c >= 0x80U)
        {
            return StunTextError::Unprepared;
        }
        if (c < 0x20U || c == 0x7FU)
        {
            return StunTextError::Control;
        }
    }
    return StunTextError::None;
}

StunTextError stun_long_term_key(u16 algorithm, cont::ConstSpan<u8> username, cont::ConstSpan<u8> realm,
                                 cont::ConstSpan<u8> password, StunKey& out) noexcept
{
    if (algorithm != iana::kStunPasswordMd5 && algorithm != iana::kStunPasswordSha256)
    {
        return StunTextError::Unsupported;
    }
    username = trimmed(username, true);
    realm = trimmed(realm, true);
    password = trimmed(password, false);
    const StunTextError error = worse(stun_opaque_check(realm), stun_opaque_check(password));
    if (error != StunTextError::None)
    {
        return error;
    }
    if (username.empty() || !utf8_valid(username.data(), username.size()))
    {
        return username.empty() ? StunTextError::Empty : StunTextError::NotUtf8;
    }
    u8 text[kMaxKeyText];
    const usize size = joined(username, realm, &password, text);
    if (size == 0U)
    {
        return StunTextError::TooLong;
    }
    StunKey key;
    if (algorithm == iana::kStunPasswordMd5)
    {
        crypto::legacy_md5(cont::ConstSpan<u8>(text, size), cont::Span<u8, crypto::kMd5Bytes>(key.bytes, 16U));
        key.size = static_cast<u8>(crypto::kMd5Bytes);
    }
    else
    {
        crypto::sha256(cont::ConstSpan<u8>(text, size), cont::Span<u8, crypto::kSha256Bytes>(key.bytes, 32U));
        key.size = static_cast<u8>(crypto::kSha256Bytes);
    }
    crypto::secure_zero(cont::Span<u8>(text, size));
    out = key;
    return StunTextError::None;
}

StunTextError stun_userhash(cont::ConstSpan<u8> username, cont::ConstSpan<u8> realm,
                            cont::Span<u8, kStunUserhashBytes> out) noexcept
{
    const StunTextError error = stun_opaque_check(realm);
    if (error != StunTextError::None)
    {
        return error;
    }
    if (username.empty() || !utf8_valid(username.data(), username.size()))
    {
        return username.empty() ? StunTextError::Empty : StunTextError::NotUtf8;
    }
    u8 text[kMaxKeyText];
    const usize size = joined(username, realm, nullptr, text);
    if (size == 0U)
    {
        return StunTextError::TooLong;
    }
    crypto::sha256(cont::ConstSpan<u8>(text, size), cont::Span<u8, crypto::kSha256Bytes>(out.data(), 32U));
    return StunTextError::None;
}

// ---- StunWriter ----

StunWriter::StunWriter(cont::Span<u8> out, u16 method, StunClass klass, const StunId& id) noexcept : m_out(out)
{
    if (out.size() < kStunHeaderBytes || method > 0x0FFFU)
    {
        return;
    }
    wire_store<u16>(out, 0U, stun_type(method, klass));
    wire_store<u16>(out, 2U, 0U);
    wire_store<u32>(out, 4U, kStunMagicCookie);
    std::memcpy(out.data() + 8U, id.bytes, kStunIdBytes);
    m_size = kStunHeaderBytes;
    m_ok = true;
}

bool StunWriter::fail() noexcept
{
    m_ok = false;
    return false;
}

u8* StunWriter::reserve(u16 type, usize length) noexcept
{
    const usize total = kAttributeHeaderBytes + padded(length);
    if (!m_ok || length > 0xFFFFU || m_out.size() - m_size < total || m_size + total - kStunHeaderBytes > 0xFFFCU)
    {
        static_cast<void>(fail());
        return nullptr;
    }
    u8* at = m_out.data() + m_size;
    wire_store<u16>(m_out, m_size, type);
    wire_store<u16>(m_out, m_size + 2U, static_cast<u16>(length));
    std::memset(at + kAttributeHeaderBytes + length, 0, padded(length) - length);
    m_size += total;
    wire_store<u16>(m_out, 2U, static_cast<u16>(m_size - kStunHeaderBytes));
    return at + kAttributeHeaderBytes;
}

bool StunWriter::add(u16 type, cont::ConstSpan<u8> value) noexcept
{
    if (m_stage != 0U || type == iana::kStunAttributeMessageIntegrity ||
        type == iana::kStunAttributeMessageIntegritySha256 || type == iana::kStunAttributeFingerprint)
    {
        return fail();
    }
    u8* at = reserve(type, value.size());
    if (at != nullptr && !value.empty())
    {
        std::memcpy(at, value.data(), value.size());
    }
    return at != nullptr;
}

bool StunWriter::add_text(u16 type, cont::ConstSpan<u8> text) noexcept
{
    if (!utf8_valid(text.data(), text.size()) ||
        (type == iana::kStunAttributeUsername ? text.size() > kStunMaxUsername : characters(text) > kStunMaxCharacters))
    {
        return fail();
    }
    return add(type, text);
}

bool StunWriter::add_address(u16 type, const Endpoint& endpoint, bool xored) noexcept
{
    if (!m_ok)
    {
        return false;
    }
    const bool v4 = endpoint.address.family == AddressFamily::V4;
    const usize bytes = v4 ? 4U : 16U;
    u8 value[20] = {0U, static_cast<u8>(v4 ? 0x01U : 0x02U)};
    wire_store<u16>(value, 2U, static_cast<u16>(endpoint.port ^ (xored ? (kStunMagicCookie >> 16U) : 0U)));
    for (usize index = 0U; index < bytes; ++index)
    {
        // The mask is the header's cookie and transaction ID, written already.
        value[4U + index] = static_cast<u8>(endpoint.address.bytes[index] ^ (xored ? m_out[4U + index] : 0U));
    }
    return add(type, cont::ConstSpan<u8>(value, 4U + bytes));
}

bool StunWriter::add_error_code(u16 code, cont::ConstSpan<u8> reason) noexcept
{
    if (code < 300U || code > 699U || !utf8_valid(reason.data(), reason.size()) ||
        characters(reason) > kStunMaxCharacters)
    {
        return fail();
    }
    u8* at = (m_stage == 0U) ? reserve(iana::kStunAttributeErrorCode, 4U + reason.size()) : nullptr;
    if (at == nullptr)
    {
        return fail();
    }
    at[0] = 0U;
    at[1] = 0U;
    at[2] = static_cast<u8>(code / 100U);
    at[3] = static_cast<u8>(code % 100U);
    if (!reason.empty())
    {
        std::memcpy(at + 4U, reason.data(), reason.size());
    }
    return true;
}

bool StunWriter::add_types(u16 type, cont::ConstSpan<u16> types) noexcept
{
    u8* at = (m_stage == 0U) ? reserve(type, 2U * types.size()) : nullptr;
    if (at == nullptr)
    {
        return fail();
    }
    for (usize index = 0U; index < types.size(); ++index)
    {
        at[2U * index] = static_cast<u8>(types[index] >> 8U);
        at[(2U * index) + 1U] = static_cast<u8>(types[index]);
    }
    return true;
}

bool StunWriter::add_integrity_sha1(cont::ConstSpan<u8> key) noexcept
{
    if (m_stage != 0U)
    {
        return fail();
    }
    const usize start = m_size;
    u8* at = reserve(iana::kStunAttributeMessageIntegrity, kStunSha1Bytes);
    if (at == nullptr)
    {
        return false;
    }
    // The header's length already ends at this attribute (section 14.5).
    const cont::ConstSpan<u8> parts[] = {cont::ConstSpan<u8>(m_out.data(), start)};
    if (crypto::legacy_hmac_sha1(key, parts, cont::Span<u8, kStunSha1Bytes>(at, kStunSha1Bytes)) !=
        crypto::CryptoError::None)
    {
        return fail();
    }
    m_stage = 1U;
    return true;
}

bool StunWriter::add_integrity_sha256(cont::ConstSpan<u8> key, usize bytes) noexcept
{
    if (m_stage > 1U || bytes < kStunMinSha256Bytes || bytes > kStunSha256Bytes || (bytes & 3U) != 0U)
    {
        return fail();
    }
    const usize start = m_size;
    u8* at = reserve(iana::kStunAttributeMessageIntegritySha256, bytes);
    if (at == nullptr)
    {
        return false;
    }
    const cont::ConstSpan<u8> parts[] = {cont::ConstSpan<u8>(m_out.data(), start)};
    u8 tag[kStunSha256Bytes] = {};
    if (crypto::kdf_mac(crypto::AlgorithmId::HkdfSha256, key, parts, tag) != crypto::CryptoError::None)
    {
        return fail();
    }
    std::memcpy(at, tag, bytes);
    m_stage = 2U;
    return true;
}

bool StunWriter::add_fingerprint() noexcept
{
    if (m_stage > 2U)
    {
        return fail();
    }
    const usize start = m_size;
    u8* at = reserve(iana::kStunAttributeFingerprint, kFingerprintBytes);
    if (at == nullptr)
    {
        return false;
    }
    wire_store<u32>(m_out, start + kAttributeHeaderBytes, fingerprint_of(m_out, start));
    m_stage = 3U;
    return true;
}

cont::ConstSpan<u8> StunWriter::bytes() const noexcept
{
    return m_ok ? cont::ConstSpan<u8>(m_out.data(), m_size) : cont::ConstSpan<u8>();
}

// ---- Transactions ----

u64 StunRto::rto_ns(const StunTimers& timers, u64 now_ns) const noexcept
{
    if (!m_rtt.sampled() || now_ns - m_last_ns > kStaleNs)
    {
        return timers.initial_rto_ns;
    }
    const u64 rto = m_rtt.probe_base_ns();
    return (rto > timers.min_rto_ns) ? rto : timers.min_rto_ns;
}

void StunRto::on_sample(u64 rtt_ns, u64 now_ns) noexcept
{
    if (now_ns - m_last_ns > kStaleNs)
    {
        m_rtt = QuicRtt{};
    }
    m_rtt.sample(rtt_ns, 0U, false, 0U, now_ns);
    m_last_ns = now_ns;
}

void StunTransaction::start(const StunId& id, u16 method, bool reliable, u64 rto_ns, const StunTimers& timers,
                            u64 now_ns) noexcept
{
    *this = StunTransaction{};
    m_id = id;
    m_method = method;
    m_timers = timers;
    m_start_ns = now_ns;
    m_timers.requests = (timers.requests != 0U) ? timers.requests : 1U;
    m_base_rto_ns = (rto_ns != 0U) ? rto_ns : timers.initial_rto_ns;
    m_rto_ns = m_base_rto_ns;
    m_reliable = reliable;
    m_sent = 1U;
    m_outcome = StunOutcome::Pending;
    // A reliable transport waits Ti; otherwise the first RTO, or Rm of them when this is the only request.
    m_deadline_ns = now_ns + ((m_timers.requests > 1U) ? m_rto_ns : m_base_rto_ns * timers.last_wait);
    if (reliable)
    {
        m_deadline_ns = now_ns + timers.reliable_timeout_ns;
    }
}

bool StunTransaction::on_timer(u64 now_ns) noexcept
{
    if (m_outcome != StunOutcome::Pending || now_ns < m_deadline_ns)
    {
        return false;
    }
    if (m_cancelled || m_reliable || m_sent >= m_timers.requests)
    {
        m_outcome = m_discarded ? StunOutcome::IntegrityViolated : StunOutcome::TimedOut;
        if (m_cancelled)
        {
            m_outcome = StunOutcome::Cancelled;
        }
        m_deadline_ns = kNeverNs;
        return false;
    }
    // Each wait doubles; after the last request the wait is Rm times the first RTO (section 6.2.1: with 500 ms, sends
    // at 0, 0.5, 1.5, 3.5, 7.5, 15.5 and 31.5 s and the end at 39.5 s).
    m_rto_ns *= 2U;
    ++m_sent;
    m_deadline_ns = now_ns + ((m_sent < m_timers.requests) ? m_rto_ns : m_base_rto_ns * m_timers.last_wait);
    return true;
}

bool StunTransaction::matches(const StunMessage& response) const noexcept
{
    // A response is its request's by transaction ID and method (RFC 8489 section 6.3: the method is the request's).
    const StunClass klass = response.klass();
    return m_outcome == StunOutcome::Pending && (klass == StunClass::Success || klass == StunClass::Error) &&
           response.id() == m_id && response.method() == m_method;
}

u64 StunTransaction::on_answer(u64 now_ns) noexcept
{
    m_outcome = StunOutcome::Answered;
    m_deadline_ns = kNeverNs;
    return (m_sent == 1U && now_ns >= m_start_ns) ? now_ns - m_start_ns : 0U;
}

void StunTransaction::on_discarded() noexcept
{
    m_discarded = true;
    if (m_reliable && m_outcome == StunOutcome::Pending)
    {
        m_outcome = StunOutcome::IntegrityViolated;
        m_deadline_ns = kNeverNs;
    }
}

void StunTransaction::cancel() noexcept
{
    if (m_outcome != StunOutcome::Pending || m_cancelled)
    {
        return;
    }
    m_cancelled = true;
    if (m_reliable)
    {
        return; // Ti already ends it
    }
    // The end the schedule would have reached: each remaining request's doubled wait, then Rm first RTOs.
    u64 rto = m_rto_ns;
    for (u32 sent = m_sent; sent < m_timers.requests; ++sent)
    {
        rto *= 2U;
        m_deadline_ns += (sent + 1U < m_timers.requests) ? rto : m_base_rto_ns * m_timers.last_wait;
    }
}

void StunTransaction::on_transport_failure() noexcept
{
    if (m_outcome == StunOutcome::Pending)
    {
        m_outcome = StunOutcome::Failed;
        m_deadline_ns = kNeverNs;
    }
}

// ---- The Binding method ----

bool stun_judge_binding(cont::ConstSpan<u8> datagram, const StunServerConfig& config, StunBindingRequest& out) noexcept
{
    out = StunBindingRequest{};
    StunMessage& request = out.message;
    if (request.parse(datagram) != StunRefusal::None || request.method() != iana::kStunMethodBinding ||
        request.klass() != StunClass::Request || (config.fingerprint && !request.fingerprinted()))
    {
        return false;
    }
    // Section 9.1.3, in order: both USERNAME and an integrity attribute, a username valid now, the integrity.
    if (config.credentials != nullptr)
    {
        StunAttribute username;
        const StunIntegrity integrity = request.integrity();
        const StunIntegrity used = (integrity == StunIntegrity::Sha1) ? StunIntegrity::Sha1 : StunIntegrity::Sha256;
        if (integrity == StunIntegrity::None || !request.find(iana::kStunAttributeUsername, username) ||
            !stun_read_text(username, out.username))
        {
            out.error = iana::kStunErrorBadRequest;
        }
        else if (!config.credentials->password(out.username, out.key) ||
                 request.verify(used, out.key, config.min_sha256) != StunVerdict::Valid)
        {
            out.error = iana::kStunErrorUnauthenticated;
            out.key = {};
        }
        else
        {
            out.answer = used;
        }
    }
    // Section 6.3.1: after authentication, the comprehension-required attributes neither STUN nor the usage defines.
    if (out.error == 0U)
    {
        out.unknowns = request.unknown_required(config.understood, out.unknown);
        if (out.unknowns != 0U)
        {
            out.error = iana::kStunErrorUnknownAttribute;
        }
    }
    return true;
}

cont::ConstSpan<u8> stun_write_binding_answer(const StunBindingRequest& request, const Endpoint& source,
                                              u16 usage_error, const StunServerConfig& config,
                                              cont::Span<u8> out) noexcept
{
    const u16 error = (request.error != 0U) ? request.error : usage_error;
    const StunClass klass = (error == 0U) ? StunClass::Success : StunClass::Error;
    StunWriter writer(out, iana::kStunMethodBinding, klass, request.message.id());
    if (error == 0U)
    {
        static_cast<void>(writer.add_address(iana::kStunAttributeXorMappedAddress, source, true));
    }
    else
    {
        static_cast<void>(writer.add_error_code(error, stun_reason_phrase(error)));
        if (request.unknowns != 0U)
        {
            const usize listed = (request.unknowns < kStunListedUnknown) ? request.unknowns : kStunListedUnknown;
            static_cast<void>(
                writer.add_types(iana::kStunAttributeUnknownAttributes, cont::ConstSpan<u16>(request.unknown, listed)));
        }
    }
    if (!config.software.empty())
    {
        static_cast<void>(writer.add_text(iana::kStunAttributeSoftware, config.software));
    }
    // Only a request that authenticated is answered with integrity, by the algorithm it used (section 9.1.3).
    if (request.answer == StunIntegrity::Sha1)
    {
        static_cast<void>(writer.add_integrity_sha1(request.key));
    }
    else if (request.answer == StunIntegrity::Sha256)
    {
        static_cast<void>(writer.add_integrity_sha256(request.key));
    }
    if (config.fingerprint)
    {
        static_cast<void>(writer.add_fingerprint());
    }
    return writer.bytes();
}

cont::ConstSpan<u8> stun_answer_binding(cont::ConstSpan<u8> datagram, const Endpoint& source,
                                        const StunServerConfig& config, cont::Span<u8> out) noexcept
{
    StunBindingRequest request;
    if (!stun_judge_binding(datagram, config, request))
    {
        return {};
    }
    return stun_write_binding_answer(request, source, 0U, config, out);
}

bool stun_binding_address(const StunMessage& response, cont::ConstSpan<u16> understood, Endpoint& out) noexcept
{
    StunAttribute mapped;
    return response.method() == iana::kStunMethodBinding && response.klass() == StunClass::Success &&
           response.unknown_required(understood, {}) == 0U &&
           response.find(iana::kStunAttributeXorMappedAddress, mapped) &&
           stun_read_address(response, mapped, true, out);
}

// ---- The client ----

namespace
{
constexpr u16 kBothAlgorithms[] = {iana::kStunPasswordMd5, iana::kStunPasswordSha256};

[[nodiscard]] bool carries(StunIntegrity set, StunIntegrity one) noexcept
{
    return (static_cast<u8>(set) & static_cast<u8>(one)) != 0U;
}

[[nodiscard]] bool equal(cont::ConstSpan<u8> a, const u8* b, usize size) noexcept
{
    return a.size() == size && (size == 0U || std::memcmp(a.data(), b, size) == 0);
}

// An error response's well-formed ERROR-CODE, else 0.
[[nodiscard]] u16 error_of(const StunMessage& response) noexcept
{
    StunAttribute attribute;
    StunErrorCode error;
    return (response.klass() == StunClass::Error && response.find(iana::kStunAttributeErrorCode, attribute) &&
            stun_read_error_code(attribute, error))
               ? error.code
               : u16{0U};
}

// Section 9.2.5's bid-down sign: a NONCE whose cookie sets the password algorithms bit, and no PASSWORD-ALGORITHMS.
[[nodiscard]] bool bid_down(const StunMessage& response) noexcept
{
    StunAttribute nonce;
    StunAttribute list;
    u32 features = 0U;
    return response.find(iana::kStunAttributeNonce, nonce) && stun_nonce_features(nonce.value, features) &&
           (features & kStunFeaturePasswordAlgorithms) != 0U &&
           !response.find(iana::kStunAttributePasswordAlgorithms, list);
}

[[nodiscard]] bool read_text(const StunMessage& message, u16 type, cont::ConstSpan<u8>& out) noexcept
{
    StunAttribute attribute;
    return message.find(type, attribute) && stun_read_text(attribute, out) && !out.empty();
}
} // namespace

StunClient::StunClient(const StunClientConfig& config) noexcept
{
    reset(config);
}

void StunClient::reset(const StunClientConfig& config) noexcept
{
    crypto::secure_zero(cont::Span<u8>(m_key.bytes, kStunSha256Bytes));
    crypto::secure_zero(cont::Span<u8>(m_old_key.bytes, kStunSha256Bytes));
    m_key.size = 0U;
    m_old_key.size = 0U;
    m_config = config;
    if (m_config.algorithms.empty())
    {
        m_config.algorithms = kBothAlgorithms;
    }
    m_integrity = (config.mechanism == StunMechanism::ShortTerm && config.integrity != StunIntegrity::None)
                      ? config.integrity
                      : StunIntegrity::Both;
    m_generation = 0U;
    m_key_generation = 0U;
    m_algorithm = 0U;
    m_userhash = false;
    m_realm_size = 0U;
    m_nonce_size = 0U;
    m_algorithms_size = 0U;
}

StunClient::~StunClient()
{
    crypto::secure_zero(cont::Span<u8>(m_key.bytes, kStunSha256Bytes));
    crypto::secure_zero(cont::Span<u8>(m_old_key.bytes, kStunSha256Bytes));
}

StunIntegrity StunClient::integrity() const noexcept
{
    const bool keyed = m_config.mechanism == StunMechanism::ShortTerm ||
                       (m_config.mechanism == StunMechanism::LongTerm && challenged());
    return keyed ? m_integrity : StunIntegrity::None;
}

cont::ConstSpan<u8> StunClient::key(const StunAttempt& attempt) const noexcept
{
    if (m_config.mechanism == StunMechanism::ShortTerm)
    {
        return m_config.password;
    }
    return (attempt.generation >= m_key_generation) ? m_key.span() : m_old_key.span();
}

bool StunClient::seal(StunWriter& writer, StunAttempt& attempt) noexcept
{
    const StunIntegrity sent = integrity();
    if (m_config.mechanism == StunMechanism::ShortTerm)
    {
        static_cast<void>(writer.add_text(iana::kStunAttributeUsername, m_config.username));
    }
    else if (sent != StunIntegrity::None)
    {
        // Section 9.2.5: USERHASH under the nonce cookie's anonymity, REALM and NONCE copied from the challenge, and
        // its PASSWORD-ALGORITHMS echoed with the one chosen.
        if (m_userhash)
        {
            static_cast<void>(writer.add(iana::kStunAttributeUserhash, m_hash));
        }
        else
        {
            static_cast<void>(writer.add_text(iana::kStunAttributeUsername, m_config.username));
        }
        static_cast<void>(writer.add(iana::kStunAttributeRealm, cont::ConstSpan<u8>(m_realm, m_realm_size)));
        static_cast<void>(writer.add(iana::kStunAttributeNonce, cont::ConstSpan<u8>(m_nonce, m_nonce_size)));
        if (m_algorithms_size != 0U)
        {
            u8 chosen[4] = {}; // the algorithm and an empty parameter length: MD5 and SHA-256 take none
            wire_store<u16>(chosen, 0U, m_algorithm);
            const cont::ConstSpan<u8> offered(m_algorithms, m_algorithms_size);
            static_cast<void>(writer.add(iana::kStunAttributePasswordAlgorithms, offered));
            static_cast<void>(writer.add(iana::kStunAttributePasswordAlgorithm, chosen));
        }
    }
    attempt.sent = sent;
    attempt.generation = m_generation;
    if (carries(sent, StunIntegrity::Sha1))
    {
        static_cast<void>(writer.add_integrity_sha1(key(attempt)));
    }
    if (carries(sent, StunIntegrity::Sha256))
    {
        static_cast<void>(writer.add_integrity_sha256(key(attempt)));
    }
    if (m_config.fingerprint)
    {
        static_cast<void>(writer.add_fingerprint());
    }
    return writer.ok();
}

StunFailure StunClient::learn(const StunMessage& challenge) noexcept
{
    cont::ConstSpan<u8> realm;
    cont::ConstSpan<u8> nonce;
    const bool fresh_realm = read_text(challenge, iana::kStunAttributeRealm, realm);
    if (!fresh_realm)
    {
        realm = cont::ConstSpan<u8>(m_realm, m_realm_size);
    }
    if (realm.empty() || !read_text(challenge, iana::kStunAttributeNonce, nonce))
    {
        return StunFailure::Unusable; // a 438 may leave REALM out; a 401 must carry both (section 9.2.4)
    }
    // The first algorithm of the server's list this client supports (section 9.2.5), or SHA-256 wherever it stands in
    // the list when the usage asks (sha256_first); without a list, MD5.
    StunAttribute list;
    u16 algorithm = 0U;
    const bool listed = challenge.find(iana::kStunAttributePasswordAlgorithms, list);
    if (listed)
    {
        if (list.value.empty() || list.value.size() > kStunMaxReadText)
        {
            return StunFailure::Unusable;
        }
        usize at = 0U;
        StunPasswordAlgorithm entry;
        bool malformed = false;
        const auto settled = [this, &algorithm]() noexcept
        {
            return algorithm == iana::kStunPasswordSha256 || (algorithm != 0U && !m_config.sha256_first);
        };
        while (!settled() && stun_next_password_algorithm(list.value, at, entry, malformed))
        {
            for (const u16 supported : m_config.algorithms)
            {
                if (entry.algorithm == supported && entry.parameters.empty() && supported != 0U &&
                    (algorithm == 0U || supported == iana::kStunPasswordSha256))
                {
                    algorithm = supported;
                }
            }
        }
        if (malformed)
        {
            return StunFailure::Unusable;
        }
        if (algorithm == 0U)
        {
            return StunFailure::NoAlgorithm;
        }
    }
    u32 features = 0U;
    const bool anonymous = stun_nonce_features(nonce, features) && (features & kStunFeatureUsernameAnonymity) != 0U;
    StunKey key;
    u8 hash[kStunUserhashBytes] = {};
    const u16 hashed = listed ? algorithm : iana::kStunPasswordMd5;
    if (stun_long_term_key(hashed, m_config.username, realm, m_config.password, key) != StunTextError::None ||
        (anonymous && stun_userhash(m_config.username, realm, hash) != StunTextError::None))
    {
        crypto::secure_zero(cont::Span<u8>(key.bytes, kStunSha256Bytes));
        return StunFailure::Unusable;
    }
    ++m_generation;
    if (!equal(key.span(), m_key.bytes, m_key.size))
    {
        m_old_key = m_key;
        m_key = key;
        m_key_generation = m_generation;
    }
    crypto::secure_zero(cont::Span<u8>(key.bytes, kStunSha256Bytes));
    if (fresh_realm)
    {
        std::memcpy(m_realm, realm.data(), realm.size());
        m_realm_size = realm.size();
    }
    std::memcpy(m_nonce, nonce.data(), nonce.size());
    m_nonce_size = nonce.size();
    m_algorithm = algorithm;
    m_algorithms_size = listed ? list.value.size() : 0U;
    if (listed)
    {
        std::memcpy(m_algorithms, list.value.data(), list.value.size());
        m_integrity = StunIntegrity::Sha256; // section 9.2.5: every later request MESSAGE-INTEGRITY-SHA256 only
    }
    m_userhash = anonymous;
    if (anonymous)
    {
        std::memcpy(m_hash, hash, kStunUserhashBytes);
    }
    return StunFailure::None;
}

StunFailure StunClient::challenge(StunAttempt& attempt, const StunMessage& response, bool stale) noexcept
{
    // Section 6.3.4 before the mechanism's processing, then section 9.2.5's bid-down check before any retry.
    if (response.unknown_required(m_config.understood, {}) != 0U)
    {
        return StunFailure::UnknownAttributes;
    }
    if (bid_down(response))
    {
        return StunFailure::BidDown;
    }
    const bool credentialed = attempt.sent != StunIntegrity::None;
    if (stale && !credentialed)
    {
        return StunFailure::Rejected; // a 438 answers a nonce, and this request carried none
    }
    if (attempt.challenges >= StunAttempt::kMaxChallenges)
    {
        return StunFailure::Challenges;
    }
    ++attempt.challenges;
    // Credentials learnt after this request was sealed are newer than its challenge: retry with them.
    if (attempt.generation != m_generation)
    {
        return StunFailure::None;
    }
    cont::ConstSpan<u8> value;
    if (stale && read_text(response, iana::kStunAttributeNonce, value) && equal(value, m_nonce, m_nonce_size))
    {
        return StunFailure::StaleNonce;
    }
    // A 401 to credentials sent is retried only when they change: this client has one username and password, so
    // only a new realm changes them (section 9.2.5).
    if (!stale && credentialed)
    {
        if (!read_text(response, iana::kStunAttributeRealm, value))
        {
            return StunFailure::Unusable;
        }
        if (equal(value, m_realm, m_realm_size))
        {
            return StunFailure::Refused;
        }
    }
    return learn(response);
}

StunReply StunClient::on_response(StunAttempt& attempt, StunTransaction& transaction, const StunMessage& response,
                                  u64 now_ns) noexcept
{
    StunReply reply;
    // Without FINGERPRINT where the usage requires it, the datagram is not taken as STUN (section 7).
    if (!transaction.matches(response) || (m_config.fingerprint && !response.fingerprinted()))
    {
        return reply;
    }
    const u16 error = error_of(response);
    const bool long_term = m_config.mechanism == StunMechanism::LongTerm;
    if (long_term && (error == iana::kStunErrorUnauthenticated || error == iana::kStunErrorStaleNonce))
    {
        reply.rtt_ns = transaction.on_answer(now_ns);
        reply.error = error;
        reply.failure = challenge(attempt, response, error == iana::kStunErrorStaleNonce);
        reply.kind = (reply.failure == StunFailure::None) ? StunReplyKind::Retry : StunReplyKind::Failed;
        return reply;
    }
    reply.kind = StunReplyKind::Discarded;
    // Section 9.2.5: a 400 without integrity is as if never received (the transaction may still time out).
    if (long_term && error == iana::kStunErrorBadRequest && response.integrity() == StunIntegrity::None)
    {
        return reply;
    }
    // Integrity (sections 9.1.4 and 9.2.5): a response to a request that carried one must carry what the request
    // did (one algorithm sent, the same back) and verify; the bid-down sign is an integrity failure too (decision
    // S80.9). Either is discarded: retransmissions go on, and the transaction ends IntegrityViolated.
    if (attempt.sent != StunIntegrity::None)
    {
        const StunIntegrity received = response.integrity();
        bool valid = received != StunIntegrity::None &&
                     (attempt.sent == StunIntegrity::Both || received == attempt.sent) &&
                     !(long_term && bid_down(response));
        constexpr StunIntegrity each[] = {StunIntegrity::Sha1, StunIntegrity::Sha256};
        for (const StunIntegrity which : each)
        {
            if (valid && carries(received, which))
            {
                valid = response.verify(which, key(attempt), m_config.min_sha256) == StunVerdict::Valid;
            }
        }
        if (!valid)
        {
            transaction.on_discarded();
            return reply;
        }
        // Sections 9.1.5 and 9.2.3.2: later requests carry only what the server answered with.
        if (attempt.sent == StunIntegrity::Both && attempt.generation == m_generation)
        {
            m_integrity = carries(received, StunIntegrity::Sha256) ? StunIntegrity::Sha256 : StunIntegrity::Sha1;
        }
    }
    else if (long_term && (bid_down(response) || response.klass() == StunClass::Success))
    {
        // Under the long-term mechanism a request goes without credentials only to learn the realm and nonce (section
        // 9.2.3.1): a success to it is unauthenticated, whoever sent it (a TURN server authenticates every request,
        // RFC 8656 section 5), so it is discarded as an integrity failure, never taken as an allocation.
        transaction.on_discarded();
        return reply;
    }
    reply.rtt_ns = transaction.on_answer(now_ns);
    reply.error = error;
    reply.kind = StunReplyKind::Failed;
    if (response.unknown_required(m_config.understood, {}) != 0U)
    {
        reply.failure = StunFailure::UnknownAttributes;
    }
    else if (response.klass() == StunClass::Success)
    {
        reply.kind = StunReplyKind::Accepted;
    }
    else if (error == 0U)
    {
        reply.failure = StunFailure::NoErrorCode;
    }
    else if (error >= 500U && error <= 599U)
    {
        // Section 6.3.4: a 5xx may be resent, at most four times.
        const bool again = attempt.server_errors < StunAttempt::kMaxServerErrors;
        attempt.server_errors += again ? 1U : 0U;
        reply.kind = again ? StunReplyKind::Retry : StunReplyKind::Failed;
        reply.failure = again ? StunFailure::None : StunFailure::ServerErrors;
    }
    else
    {
        reply.failure = StunFailure::Rejected;
    }
    return reply;
}

// ---- The long-term credential mechanism's server ----

namespace
{
constexpr u16 kServerAlgorithms[] = {iana::kStunPasswordSha256, iana::kStunPasswordMd5};
constexpr usize kNonceTagBytes = 14U;
constexpr usize kNonceBodyBytes = 4U + kNonceTagBytes; // 24 base64 characters, no padding
constexpr usize kNonceExpiryText = 8U;                 // the characters that carry the expiry (6 bytes)

[[nodiscard]] u64 whole_seconds(u64 ns) noexcept
{
    return ns / kNanosPerSecond;
}

[[nodiscard]] bool offered(cont::ConstSpan<u8> list, u16 algorithm) noexcept
{
    for (usize at = 0U; at + 4U <= list.size(); at += 4U)
    {
        if (wire_load<u16>(list, at) == algorithm)
        {
            return true;
        }
    }
    return false;
}

// PASSWORD-ALGORITHM's one entry: an algorithm without parameters, the whole value.
[[nodiscard]] u16 chosen_algorithm(cont::ConstSpan<u8> value) noexcept
{
    usize at = 0U;
    StunPasswordAlgorithm entry;
    bool malformed = false;
    if (!stun_next_password_algorithm(value, at, entry, malformed) || malformed || at != value.size() ||
        !entry.parameters.empty())
    {
        return 0U;
    }
    return entry.algorithm;
}
} // namespace

StunLongTermServer::StunLongTermServer(const StunLongTermConfig& config) noexcept : m_config(config)
{
    const cont::ConstSpan<u16> algorithms =
        config.algorithms.empty() ? cont::ConstSpan<u16>(kServerAlgorithms) : config.algorithms;
    bool valid = config.users != nullptr && !config.realm.empty() &&
                 stun_opaque_check(config.realm) == StunTextError::None &&
                 characters(config.realm) <= kStunMaxCharacters && config.nonce_lifetime_ns >= kNanosPerSecond &&
                 config.nonce_lifetime_ns <= kStunMaxNonceLifetimeNs && algorithms.size() <= 2U;
    for (usize index = 0U; valid && index < algorithms.size(); ++index)
    {
        const u16 algorithm = algorithms[index];
        valid = (algorithm == iana::kStunPasswordMd5 || algorithm == iana::kStunPasswordSha256) &&
                !offered(cont::ConstSpan<u8>(m_algorithms, m_algorithms_size), algorithm);
        if (valid)
        {
            wire_store<u16>(m_algorithms, m_algorithms_size, algorithm); // with an empty parameter length
            m_algorithms_size += 4U;
        }
    }
    m_features = kStunFeaturePasswordAlgorithms | (config.anonymity ? kStunFeatureUsernameAnonymity : 0U);
    m_ready = valid && crypto::random_bytes(m_secret) == crypto::CryptoError::None;
}

StunLongTermServer::~StunLongTermServer()
{
    crypto::secure_zero(m_secret);
}

void StunLongTermServer::make_nonce(u32 expiry, const Endpoint& source,
                                    cont::Span<u8, kStunServerNonceBytes> out) const noexcept
{
    u8 body[kNonceBodyBytes] = {};
    wire_store<u32>(body, 0U, expiry);
    u8 port[2] = {};
    wire_store<u16>(port, 0U, source.port);
    const IpAddress address = source.address.mapped();
    const cont::ConstSpan<u8> parts[] = {cont::ConstSpan<u8>(body, 4U), address.view(), port};
    u8 tag[kStunSha256Bytes] = {};
    static_cast<void>(crypto::kdf_mac(crypto::AlgorithmId::HkdfSha256, m_secret, parts, tag));
    std::memcpy(body + 4U, tag, kNonceTagBytes);
    stun_write_nonce_cookie(m_features, out.first<kStunNonceCookieBytes>());
    base64_encode(body, kNonceBodyBytes, out.data() + kStunNonceCookieBytes);
}

bool StunLongTermServer::nonce_valid(cont::ConstSpan<u8> nonce, const Endpoint& source, u64 now_ns) const noexcept
{
    if (nonce.size() != kStunServerNonceBytes)
    {
        return false;
    }
    u64 bits = 0U; // the first six bytes of the body: the expiry and two bytes of the tag
    for (usize index = 0U; index < kNonceExpiryText; ++index)
    {
        const u32 value = base64_value(nonce[kStunNonceCookieBytes + index]);
        if (value == 64U)
        {
            return false;
        }
        bits = (bits << 6U) | value;
    }
    const u64 expiry = bits >> 16U;
    const u64 now = whole_seconds(now_ns);
    const u64 lifetime = whole_seconds(m_config.nonce_lifetime_ns + kNanosPerSecond - 1U);
    if (expiry <= now || expiry > now + lifetime)
    {
        return false;
    }
    u8 expected[kStunServerNonceBytes] = {};
    make_nonce(static_cast<u32>(expiry), source, expected);
    return crypto::constant_time_equal(expected, nonce);
}

void StunLongTermServer::judge(const StunMessage& request, const Endpoint& source, u64 now_ns,
                               StunLongTermVerdict& out) const noexcept
{
    out = StunLongTermVerdict{};
    const StunIntegrity integrity = request.integrity();
    if (!m_ready || integrity == StunIntegrity::None)
    {
        out.error = iana::kStunErrorUnauthenticated;
        return;
    }
    StunAttribute username;
    StunAttribute userhash;
    cont::ConstSpan<u8> name;
    cont::ConstSpan<u8> realm;
    cont::ConstSpan<u8> nonce;
    const bool named = request.find(iana::kStunAttributeUsername, username) && stun_read_text(username, name);
    const bool hashed = request.find(iana::kStunAttributeUserhash, userhash);
    if ((!named && !hashed) || !read_text(request, iana::kStunAttributeRealm, realm) ||
        !read_text(request, iana::kStunAttributeNonce, nonce))
    {
        out.error = iana::kStunErrorBadRequest;
        return;
    }
    // The password algorithms, under a nonce cookie that promised them: both attributes, the list as this server sent
    // it, and the chosen one in it; neither is MD5 without a list.
    u16 algorithm = iana::kStunPasswordMd5;
    bool listed = false;
    u32 features = 0U;
    if (stun_nonce_features(nonce, features) && (features & kStunFeaturePasswordAlgorithms) != 0U)
    {
        StunAttribute list;
        StunAttribute one;
        const bool has_list = request.find(iana::kStunAttributePasswordAlgorithms, list);
        const bool has_one = request.find(iana::kStunAttributePasswordAlgorithm, one);
        if (has_list || has_one)
        {
            algorithm = has_one ? chosen_algorithm(one.value) : u16{0U};
            if (!has_list || !equal(list.value, m_algorithms, m_algorithms_size) ||
                !offered(cont::ConstSpan<u8>(m_algorithms, m_algorithms_size), algorithm))
            {
                out.error = iana::kStunErrorBadRequest;
                return;
            }
            listed = true;
        }
    }
    // The user: an unknown one, another realm, USERHASH where anonymity is not offered, or an algorithm this server
    // does not offer (a legacy request's MD5 included) is not a valid user here.
    StunKey key;
    u32 user = 0U;
    const bool by_hash = hashed && m_config.anonymity;
    bool known = equal(realm, m_config.realm.data(), m_config.realm.size()) &&
                 offered(cont::ConstSpan<u8>(m_algorithms, m_algorithms_size), algorithm);
    if (known && by_hash)
    {
        known = userhash.value.size() == kStunUserhashBytes &&
                m_config.users->key_by_userhash(userhash.value, algorithm, key, user);
    }
    else if (known)
    {
        known = named && m_config.users->key(name, algorithm, key, user);
    }
    const StunIntegrity used = carries(integrity, StunIntegrity::Sha256) ? StunIntegrity::Sha256 : StunIntegrity::Sha1;
    if (!known || request.verify(used, key.span()) != StunVerdict::Valid)
    {
        crypto::secure_zero(cont::Span<u8>(key.bytes, kStunSha256Bytes));
        out.error = iana::kStunErrorUnauthenticated;
        return;
    }
    if (!nonce_valid(nonce, source, now_ns))
    {
        crypto::secure_zero(cont::Span<u8>(key.bytes, kStunSha256Bytes));
        out.error = iana::kStunErrorStaleNonce;
        return;
    }
    out.answer = listed ? StunIntegrity::Sha256 : StunIntegrity::Sha1;
    out.key = key;
    out.user = user;
    crypto::secure_zero(cont::Span<u8>(key.bytes, kStunSha256Bytes));
}

bool StunLongTermServer::challenge(StunWriter& writer, const Endpoint& source, u64 now_ns) const noexcept
{
    const u64 expiry = whole_seconds(now_ns) + whole_seconds(m_config.nonce_lifetime_ns + kNanosPerSecond - 1U);
    u8 fresh[kStunServerNonceBytes] = {};
    make_nonce(static_cast<u32>(expiry), source, fresh);
    return m_ready && writer.add_text(iana::kStunAttributeRealm, m_config.realm) &&
           writer.add(iana::kStunAttributeNonce, fresh) &&
           writer.add(iana::kStunAttributePasswordAlgorithms, cont::ConstSpan<u8>(m_algorithms, m_algorithms_size));
}

bool StunLongTermServer::seal(StunWriter& writer, const StunLongTermVerdict& verdict) const noexcept
{
    if (verdict.answer == StunIntegrity::Sha256)
    {
        return writer.add_integrity_sha256(verdict.key.span());
    }
    return verdict.answer == StunIntegrity::Sha1 && writer.add_integrity_sha1(verdict.key.span());
}

} // namespace crd::net
