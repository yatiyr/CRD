// crd-fuzz-net-ice-sdp: ICE's SDP attributes (NET-REACH; docs/design/network-foundation.md#ice-sdp) under the bounded
// fuzz harness (REPO.DEV.9; docs/design/test-instruments.md).
//
// Input: any bytes, read once as an attribute line; past its first 40 bytes, the same bytes also build a candidate
// for the writers (its first 40): its own, and its address as remote candidates.
//
// Oracles. A candidate read holds section 5.1's ranges (component 1 to 256, priority 1 to 2^31 - 1, 1 to 32
// ice-chars of foundation, no zone); the writer writes it back within kIceMaxCandidateText, and that text reads to the
// same candidate and writes again unchanged (one text per value). A credential lies inside the input and holds
// section 5.4's lengths and ice-chars. Remote candidates read hold component 1's IP address, no zone and not
// unspecified, and write back within kIceMaxRemoteCandidatesText to the same address. The writers write exactly what
// the reader would take back, and nothing into a buffer one byte short.
#include <crd/fuzz/harness.hpp>
#include <crd/net/ice_sdp.hpp>

#include <cstring>

namespace
{
using crd::u16;
using crd::u32;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::net;

constexpr usize kMaxText = 4096U;
constexpr usize kBuild = 40U; // bytes that build a candidate for the writer

bool same(const IceCandidate& a, const IceCandidate& b)
{
    return a.type == b.type && a.address.address.family == b.address.address.family &&
           std::memcmp(a.address.address.bytes, b.address.address.bytes, 16U) == 0 &&
           a.address.port == b.address.port && a.priority == b.priority && a.foundation == b.foundation;
}

// Writes `candidate` and requires that it reads back to the same values and writes again unchanged; a buffer one byte
// short takes nothing.
void round_trip(const IceCandidate& candidate, u32 component, const Endpoint* related)
{
    char text[kIceMaxCandidateText];
    const usize size = write_ice_candidate(candidate, component, related, text);
    CRD_FUZZ_REQUIRE(size != 0U && size <= kIceMaxCandidateText);
    char short_text[kIceMaxCandidateText];
    CRD_FUZZ_REQUIRE(write_ice_candidate(candidate, component, related, Span<char>(short_text, size - 1U)) == 0U);
    const IceSdpAttribute again = read_ice_attribute(ConstSpan<u8>(reinterpret_cast<const u8*>(text), size));
    CRD_FUZZ_REQUIRE(again.kind == IceSdpKind::Candidate);
    CRD_FUZZ_REQUIRE(same(again.candidate, candidate) && again.component == component);
    if (candidate.type != IceCandidateType::Host && related != nullptr)
    {
        CRD_FUZZ_REQUIRE(again.related.port == related->port &&
                         again.related.address.family == related->address.family &&
                         std::memcmp(again.related.address.bytes, related->address.bytes, 16U) == 0);
    }
    char twice[kIceMaxCandidateText];
    const Endpoint* const back = (candidate.type == IceCandidateType::Host) ? nullptr : &again.related;
    CRD_FUZZ_REQUIRE(write_ice_candidate(again.candidate, component, back, twice) == size);
    CRD_FUZZ_REQUIRE(std::memcmp(text, twice, size) == 0); // the concealed form reads as the address it writes
}

// Writes `chosen` as remote candidates and requires that it reads back to the same address; a buffer one byte short
// takes nothing.
void remote_trip(const Endpoint& chosen)
{
    char text[kIceMaxRemoteCandidatesText];
    const usize size = write_ice_remote_candidates(chosen, text);
    CRD_FUZZ_REQUIRE(size != 0U && size <= kIceMaxRemoteCandidatesText);
    char short_text[kIceMaxRemoteCandidatesText];
    CRD_FUZZ_REQUIRE(write_ice_remote_candidates(chosen, Span<char>(short_text, size - 1U)) == 0U);
    const IceSdpAttribute again = read_ice_attribute(ConstSpan<u8>(reinterpret_cast<const u8*>(text), size));
    CRD_FUZZ_REQUIRE(again.kind == IceSdpKind::RemoteCandidates && again.chosen.port == chosen.port);
    CRD_FUZZ_REQUIRE(again.chosen.address.family == chosen.address.family &&
                     std::memcmp(again.chosen.address.bytes, chosen.address.bytes, 16U) == 0);
}

void check_read(ConstSpan<u8> input)
{
    const IceSdpAttribute attribute = read_ice_attribute(input);
    switch (attribute.kind)
    {
    case IceSdpKind::Candidate:
    {
        const IceCandidate& candidate = attribute.candidate;
        CRD_FUZZ_REQUIRE(attribute.component >= 1U && attribute.component <= 256U);
        CRD_FUZZ_REQUIRE(candidate.priority >= 1U && candidate.priority <= 0x7FFFFFFFU);
        CRD_FUZZ_REQUIRE(candidate.foundation.size >= 1U && ice_chars(candidate.foundation.span()));
        CRD_FUZZ_REQUIRE(candidate.address.address.scope == 0U && attribute.related.address.scope == 0U);
        CRD_FUZZ_REQUIRE(!candidate.address.address.is_unspecified());
        round_trip(candidate, attribute.component, &attribute.related);
        break;
    }
    case IceSdpKind::Ufrag:
    case IceSdpKind::Password:
    {
        const ConstSpan<u8> value = attribute.credential;
        const usize least = (attribute.kind == IceSdpKind::Ufrag) ? kIceMinUfrag : kIceMinPassword;
        CRD_FUZZ_REQUIRE(value.data() >= input.data() && value.data() + value.size() <= input.data() + input.size());
        CRD_FUZZ_REQUIRE(value.size() >= least && value.size() <= kIceMaxCredential && ice_chars(value));
        break;
    }
    case IceSdpKind::RemoteCandidates:
        CRD_FUZZ_REQUIRE(attribute.credential.empty() && attribute.chosen.address.scope == 0U);
        CRD_FUZZ_REQUIRE(!attribute.chosen.address.is_unspecified());
        remote_trip(attribute.chosen);
        break;
    default:
        CRD_FUZZ_REQUIRE(attribute.credential.empty());
        break;
    }
}

// The writer over a candidate the input builds, valid or not: it writes exactly when the reader would take it back.
void check_write(const u8* data)
{
    IceCandidate candidate;
    candidate.type = static_cast<IceCandidateType>(data[0] % 5U);
    std::memcpy(&candidate.priority, data + 1, sizeof(candidate.priority));
    u16 component = 0U;
    std::memcpy(&component, data + 5, sizeof(component));
    component = static_cast<u16>(component % 300U);
    const usize foundation = data[7] % 33U; // 0 to 32 bytes, ice-chars or not
    static_cast<void>(candidate.foundation.assign(ConstSpan<u8>(data + 8, foundation)));
    candidate.address.address.family = (data[8] & 1U) != 0U ? AddressFamily::V6 : AddressFamily::V4;
    const usize width = (candidate.address.address.family == AddressFamily::V6) ? 16U : 4U;
    std::memcpy(candidate.address.address.bytes, data + 9, width);
    candidate.address.address.scope = data[25];
    std::memcpy(&candidate.address.port, data + 26, sizeof(candidate.address.port));
    Endpoint related;
    related.address.family = (data[28] & 1U) != 0U ? AddressFamily::V6 : AddressFamily::V4;
    std::memcpy(related.address.bytes, data + 29, (related.address.family == AddressFamily::V6) ? 11U : 4U);
    std::memcpy(&related.port, data + 38, sizeof(related.port));
    const bool valid = data[0] % 5U < 4U && candidate.foundation.size != 0U && candidate.priority >= 1U &&
                       candidate.priority <= 0x7FFFFFFFU && component >= 1U && component <= 256U &&
                       !candidate.address.address.is_unspecified();
    char text[kIceMaxCandidateText];
    const Endpoint* const shown = (data[28] & 2U) != 0U ? &related : nullptr;
    const usize size = write_ice_candidate(candidate, component, shown, text);
    CRD_FUZZ_REQUIRE((size != 0U) == valid);
    char remote[kIceMaxRemoteCandidatesText];
    const bool addressed = !candidate.address.address.is_unspecified();
    CRD_FUZZ_REQUIRE((write_ice_remote_candidates(candidate.address, remote) != 0U) == addressed);
    candidate.address.address.scope = 0U; // the writers leave a zone out
    if (addressed)
    {
        remote_trip(candidate.address);
    }
    if (valid)
    {
        round_trip(candidate, component, shown);
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size > kMaxText)
    {
        return 0;
    }
    check_read(ConstSpan<u8>(data, size));
    if (size >= kBuild)
    {
        check_write(data);
    }
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    const char* const lines[][2] = {
        {"chrome-srflx", "candidate:842163049 1 udp 1677729535 203.0.113.7 50123 typ srflx raddr 192.168.1.5 rport "
                         "50124 generation 0 ufrag sOx2 network-cost 999"},
        {"libnice-host-v6", "a=candidate:1 1 UDP 2013266431 2001:db8::7 41620 typ host\r\n"},
        {"libjuice-relay", "a=candidate:3 2 UDP 16777215 198.51.100.9 3478 typ relay raddr 203.0.113.7 rport 50123\n"},
        {"mdns-name", "candidate:1 1 udp 2113937151 1f4712db-ea17-4bcf-a596-105139dfd8bf.local 54400 typ host"},
        {"tcp", "candidate:2 1 TCP 1518280447 192.0.2.1 9 typ host tcptype active"},
        {"prflx-mapped", "candidate:4 1 UDP 1862270975 ::ffff:203.0.113.8 9 typ prflx raddr :: rport 9"},
        {"rfc8840-example", "a=candidate:1 1 UDP 2130706432 200a0b:12f0::1 5000 typ host"}, // not an IPv6 address
        {"ufrag", "a=ice-ufrag:F7gI\r\n"},
        {"password", "a=ice-pwd:x9cml/YzichV2+XlhiMu8g"},
        {"end", "a=end-of-candidates\r\n"},
        {"lite", "a=ice-lite\r\n"},
        {"remote-candidates", "a=remote-candidates:1 192.0.2.3 45664 2 2001:db8::3 45665\r\n"},
        {"remote-candidates-rtcp", "a=remote-candidates:2 192.0.2.3 45665"}, // RFC 8839's second line: no component 1
        {"other", "a=group:BUNDLE 0"},
    };
    for (const auto& line : lines)
    {
        sink.add_text(line[0], line[1]);
    }
    // A built candidate: relayed, priority 0x7F000010, component 7, foundation "abc+/", IPv6 (the foundation's odd
    // first byte), a shown IPv4 related address.
    u8 built[kBuild + 8U] = {3U, 0x10U, 0U, 0U, 0x7FU, 7U, 0U, 5U, 'a', 'b', 'c', '+', '/'};
    for (usize index = 13U; index < sizeof(built); ++index)
    {
        built[index] = 1U;
    }
    built[28] = 2U;
    sink.add("built-relay", built, sizeof(built));
}
