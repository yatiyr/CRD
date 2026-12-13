// ICE's SDP attributes: RFC 8839 sections 5.1 to 5.4, RFC 8840 sections 8.1 and 9.2 (ice_sdp.hpp).
#include <crd/net/ice_sdp.hpp>

#include <algorithm>
#include <cstring>
#include <string_view>

namespace crd::net
{
namespace
{

constexpr u64 kMaxPriority = 0x7FFFFFFFU; // section 5.1: 1 to 2^31 - 1
constexpr u32 kMaxComponent = 256U;
constexpr usize kMaxTokens = 64U; // a candidate's fields with 28 extension pairs: past it a line is no peer's
constexpr std::string_view kTokenMarks = "-.!%*_+`'~"; // RFC 3261 section 25.1's token, beside alphanumerics
// Section 5.1's candidate-types by IceCandidateType.
constexpr std::string_view kTypeNames[] = {"host", "srflx", "prflx", "relay"};
constexpr usize kTypeCount = sizeof(kTypeNames) / sizeof(kTypeNames[0]);
static_assert(static_cast<usize>(IceCandidateType::Relayed) + 1U == kTypeCount);

// One field of a candidate line: the bytes between single spaces.
using Field = cont::ConstSpan<u8>;

[[nodiscard]] u8 lower(u8 c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? static_cast<u8>(c - 'A' + 'a') : c;
}

// RFC 5234 section 2.3: a quoted string matches in any case.
[[nodiscard]] bool literal(Field field, std::string_view text) noexcept
{
    if (field.size() != text.size())
    {
        return false;
    }
    for (usize index = 0U; index < field.size(); ++index)
    {
        if (lower(field[index]) != static_cast<u8>(text[index]))
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool exact(Field field, std::string_view text) noexcept
{
    return field.size() == text.size() && (text.empty() || std::memcmp(field.data(), text.data(), text.size()) == 0);
}

[[nodiscard]] bool token_char(u8 c) noexcept
{
    const bool alphanumeric = (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'z');
    return alphanumeric || kTokenMarks.find(static_cast<char>(c)) != std::string_view::npos;
}

// RFC 3261 section 25.1's token: one or more of its characters.
[[nodiscard]] bool token(Field field) noexcept
{
    return !field.empty() && std::ranges::all_of(field, token_char);
}

// VCHAR (%x21-7E); an extension's value may be empty, which a line split on single spaces cannot tell from none.
[[nodiscard]] bool visible(Field field) noexcept
{
    return std::ranges::all_of(field, [](u8 c) { return c >= 0x21U && c <= 0x7EU; });
}

// 1 to `digits` DIGITs, at most `most`.
[[nodiscard]] bool number(Field field, usize digits, u64 most, u64& out) noexcept
{
    if (field.empty() || field.size() > digits)
    {
        return false;
    }
    u64 value = 0U;
    for (const u8 c : field)
    {
        if (c < '0' || c > '9')
        {
            return false;
        }
        value = (value * 10U) + (c - '0');
    }
    out = value;
    return value <= most;
}

enum class Address : u8
{
    Ip,
    Name, // an FQDN (or another unicast form RFC 4566 allows): section 5.1 has the agent ignore the candidate
    Bad,
};

// RFC 4566's connection-address: a colon makes it IPv6 (section 5.1); a zone is the sender's own numbering, so
// never read from a peer.
[[nodiscard]] Address address(Field field, IpAddress& out) noexcept
{
    const std::string_view text(reinterpret_cast<const char*>(field.data()), field.size());
    if (text.find('%') != std::string_view::npos)
    {
        return Address::Bad;
    }
    if (parse_address(text, out))
    {
        return Address::Ip;
    }
    return (text.find(':') == std::string_view::npos && token(field)) ? Address::Name : Address::Bad;
}

// Splits `text` on single spaces into `fields`; false on an empty field (two spaces, or one at either end) or too
// many.
[[nodiscard]] bool split(Field text, Field (&fields)[kMaxTokens], usize& count) noexcept
{
    count = 0U;
    usize start = 0U;
    for (usize index = 0U; index <= text.size(); ++index)
    {
        if (index < text.size() && text[index] != ' ')
        {
            continue;
        }
        if (index == start || count == kMaxTokens)
        {
            return false;
        }
        fields[count++] = text.subspan(start, index - start);
        start = index + 1U;
    }
    return true;
}

[[nodiscard]] IceSdpKind candidate_type(Field field, IceCandidateType& out) noexcept
{
    for (usize type = 0U; type < kTypeCount; ++type)
    {
        if (literal(field, kTypeNames[type]))
        {
            out = static_cast<IceCandidateType>(type);
            return IceSdpKind::Candidate;
        }
    }
    return token(field) ? IceSdpKind::Ignored : IceSdpKind::Malformed;
}

// The value after "candidate:".
[[nodiscard]] IceSdpAttribute read_candidate(Field value) noexcept
{
    IceSdpAttribute attribute;
    Field fields[kMaxTokens];
    usize count = 0U;
    if (!split(value, fields, count) || count < 8U || !literal(fields[6], "typ"))
    {
        return attribute;
    }
    u64 component = 0U;
    u64 priority = 0U;
    u64 port = 0U;
    IceSdpKind kind = IceSdpKind::Candidate;
    // The grammar first, field by field; then what makes a well-formed candidate one the agent leaves out.
    if (!attribute.candidate.foundation.assign(fields[0]) || !number(fields[1], 3U, kMaxComponent, component) ||
        component == 0U || !token(fields[2]) || !number(fields[3], 10U, kMaxPriority, priority) || priority == 0U ||
        !number(fields[5], 5U, 65535U, port))
    {
        return attribute;
    }
    attribute.candidate.address.port = static_cast<u16>(port);
    IpAddress at_address;
    const Address at = address(fields[4], at_address);
    attribute.candidate.address.address = (at == Address::Ip) ? at_address : IpAddress{};
    const bool reachable = at == Address::Ip && !at_address.is_unspecified();
    kind = (!reachable || !literal(fields[2], "udp")) ? IceSdpKind::Ignored : kind;
    const IceSdpKind type = candidate_type(fields[7], attribute.candidate.type);
    if (at == Address::Bad || type == IceSdpKind::Malformed)
    {
        return attribute;
    }
    kind = (type == IceSdpKind::Ignored) ? type : kind;
    usize next = 8U;
    if (next + 1U < count && literal(fields[next], "raddr"))
    {
        // Diagnostic alone (section 5.1): a name there leaves `related` unspecified.
        IpAddress related;
        const Address kind_of = address(fields[next + 1U], related);
        if (kind_of == Address::Bad)
        {
            return attribute;
        }
        attribute.related.address = (kind_of == Address::Ip) ? related : IpAddress{};
        next += 2U;
    }
    if (next + 1U < count && literal(fields[next], "rport"))
    {
        if (!number(fields[next + 1U], 5U, 65535U, port))
        {
            return attribute;
        }
        attribute.related.port = static_cast<u16>(port);
        next += 2U;
    }
    // Extensions: name and value pairs, ignored (section 5.1).
    if ((count - next) % 2U != 0U)
    {
        return attribute;
    }
    for (; next < count; next += 2U)
    {
        if (!token(fields[next]) || !visible(fields[next + 1U]))
        {
            return attribute;
        }
    }
    attribute.kind = kind;
    attribute.component = static_cast<u32>(component);
    attribute.candidate.priority = static_cast<u32>(priority);
    return attribute;
}

[[nodiscard]] IceSdpAttribute read_credential(Field value, IceSdpKind kind, usize least) noexcept
{
    IceSdpAttribute attribute;
    if (value.size() >= least && value.size() <= kIceMaxCredential && ice_chars(value))
    {
        attribute.kind = kind;
        attribute.credential = value;
    }
    return attribute;
}

// Section 5.2's remote candidates: component, address and port, a triple per component, each component once; the
// agent's one component (decision S81.1) must be there.
[[nodiscard]] IceSdpAttribute read_remote_candidates(Field value) noexcept
{
    IceSdpAttribute attribute;
    Field fields[kMaxTokens];
    usize count = 0U;
    if (!split(value, fields, count) || count % 3U != 0U)
    {
        return attribute;
    }
    u64 components[kMaxTokens / 3U] = {};
    bool first = false;
    bool usable = false;
    for (usize at = 0U; at < count; at += 3U)
    {
        u64 component = 0U;
        u64 port = 0U;
        IpAddress ip;
        const Address kind = address(fields[at + 1U], ip);
        if (!number(fields[at], 3U, kMaxComponent, component) || component == 0U || kind == Address::Bad ||
            !number(fields[at + 2U], 5U, 65535U, port) ||
            std::ranges::find(components, components + (at / 3U), component) != components + (at / 3U))
        {
            return attribute;
        }
        components[at / 3U] = component;
        if (component == 1U)
        {
            first = true;
            usable = kind == Address::Ip && !ip.is_unspecified();
            attribute.chosen = Endpoint{usable ? ip : IpAddress{}, static_cast<u16>(port)};
        }
    }
    if (first)
    {
        attribute.kind = usable ? IceSdpKind::RemoteCandidates : IceSdpKind::Ignored;
    }
    return attribute;
}

// Appends `text` at `at`; false when `out` has no room for it.
[[nodiscard]] bool put(cont::Span<char> out, usize& at, std::string_view text) noexcept
{
    if (out.size() - at < text.size())
    {
        return false;
    }
    std::memcpy(out.data() + at, text.data(), text.size());
    at += text.size();
    return true;
}

[[nodiscard]] bool put_number(cont::Span<char> out, usize& at, u64 value) noexcept
{
    char digits[20];
    usize size = 0U;
    do
    {
        digits[sizeof(digits) - 1U - size++] = static_cast<char>('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U);
    return put(out, at, std::string_view(digits + sizeof(digits) - size, size));
}

[[nodiscard]] bool put_address(cont::Span<char> out, usize& at, IpAddress address) noexcept
{
    address.scope = 0U; // a zone is this host's numbering, never the peer's (the reader refuses one)
    char text[kMaxAddressText];
    const usize size = format_address(address, text);
    return size != 0U && put(out, at, std::string_view(text, size));
}

} // namespace

IceSdpAttribute read_ice_attribute(cont::ConstSpan<u8> text) noexcept
{
    if (!text.empty() && text.back() == '\n')
    {
        text = text.first(text.size() - 1U);
        text = (!text.empty() && text.back() == '\r') ? text.first(text.size() - 1U) : text;
    }
    if (text.size() >= 2U && text[0] == 'a' && text[1] == '=')
    {
        text = text.subspan(2U);
    }
    IceSdpAttribute attribute;
    if (exact(text, "end-of-candidates"))
    {
        attribute.kind = IceSdpKind::EndOfCandidates;
        return attribute;
    }
    usize colon = 0U;
    while (colon < text.size() && text[colon] != ':')
    {
        ++colon;
    }
    const Field name = text.first(colon);
    const Field value = (colon < text.size()) ? text.subspan(colon + 1U) : Field{};
    const bool valued = colon < text.size();
    if (literal(name, "candidate"))
    {
        return valued ? read_candidate(value) : attribute;
    }
    if (literal(name, "ice-ufrag"))
    {
        return valued ? read_credential(value, IceSdpKind::Ufrag, kIceMinUfrag) : attribute;
    }
    if (literal(name, "ice-pwd"))
    {
        return valued ? read_credential(value, IceSdpKind::Password, kIceMinPassword) : attribute;
    }
    if (literal(name, "remote-candidates"))
    {
        return valued ? read_remote_candidates(value) : attribute;
    }
    if (literal(name, "ice-lite"))
    {
        attribute.kind = valued ? IceSdpKind::Malformed : IceSdpKind::Lite;
        return attribute;
    }
    // "end-of-candidates" with a value, where none may be, is malformed.
    attribute.kind = (valued && exact(name, "end-of-candidates")) ? IceSdpKind::Malformed : IceSdpKind::Unknown;
    return attribute;
}

usize write_ice_candidate(const IceCandidate& candidate, u32 component, const Endpoint* related,
                          cont::Span<char> out) noexcept
{
    const auto type = static_cast<usize>(candidate.type);
    if (candidate.foundation.size == 0U || candidate.priority == 0U || candidate.priority > kMaxPriority ||
        component == 0U || component > kMaxComponent || candidate.address.address.is_unspecified() ||
        type >= kTypeCount)
    {
        return 0U;
    }
    const cont::ConstSpan<u8> foundation = candidate.foundation.span();
    usize at = 0U;
    bool fits = put(out, at, "candidate:") &&
                put(out, at, std::string_view(reinterpret_cast<const char*>(foundation.data()), foundation.size())) &&
                put(out, at, " ") && put_number(out, at, component) && put(out, at, " UDP ") &&
                put_number(out, at, candidate.priority) && put(out, at, " ") &&
                put_address(out, at, candidate.address.address) && put(out, at, " ") &&
                put_number(out, at, candidate.address.port) && put(out, at, " typ ") && put(out, at, kTypeNames[type]);
    if (fits && candidate.type != IceCandidateType::Host)
    {
        // Section 5.1's privacy form where the related address is kept back.
        const bool v6 = candidate.address.address.family == AddressFamily::V6;
        const Endpoint concealed{v6 ? IpAddress::v6_any() : IpAddress::v4_any(), 9U};
        const Endpoint& shown = (related != nullptr) ? *related : concealed;
        fits = put(out, at, " raddr ") && put_address(out, at, shown.address) && put(out, at, " rport ") &&
               put_number(out, at, shown.port);
    }
    return fits ? at : 0U;
}

usize write_ice_remote_candidates(const Endpoint& chosen, cont::Span<char> out) noexcept
{
    if (chosen.address.is_unspecified())
    {
        return 0U;
    }
    usize at = 0U;
    const bool fits = put(out, at, "remote-candidates:1 ") && put_address(out, at, chosen.address) &&
                      put(out, at, " ") && put_number(out, at, chosen.port);
    return fits ? at : 0U;
}

} // namespace crd::net
