// crd-net -- ICE's SDP attributes (NET-REACH; contract: docs/design/network-foundation.md#ice-sdp): the candidate,
// credential and end-of-candidates lines of RFC 8839 and RFC 8840 as Chrome, libnice and libjuice write them, every
// field's grammar and range, the writer's forms and its round trip into the reader and the agent.

#include <crd/containers/string.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_sdp.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <memory>
#include <string_view>

namespace
{
using crd::u16;
using crd::u32;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::String;
using namespace crd::net;

ConstSpan<u8> text(std::string_view value)
{
    return ConstSpan<u8>(reinterpret_cast<const u8*>(value.data()), value.size());
}

IceSdpAttribute read(std::string_view line)
{
    return read_ice_attribute(text(line));
}

IceSdpKind kind(std::string_view line)
{
    return read(line).kind;
}

Endpoint endpoint(const char* value)
{
    Endpoint out;
    REQUIRE(parse_endpoint(value, out));
    return out;
}

// A written candidate's text, held by value.
struct Written
{
    char bytes[kIceMaxCandidateText] = {};
    usize size = 0U;

    [[nodiscard]] std::string_view view() const { return std::string_view(bytes, size); }
};

Written written(const IceCandidate& candidate, u32 component, const Endpoint* related)
{
    Written out;
    out.size = write_ice_candidate(candidate, component, related, out.bytes);
    return out;
}

// `prefix` and `count` copies of `fill`.
String repeated(std::string_view prefix, usize count, char fill)
{
    String out(prefix);
    out += std::string_view(String(count, fill));
    return out;
}

IceCandidate candidate(IceCandidateType type, const char* address, u32 priority, std::string_view foundation)
{
    IceCandidate out;
    out.type = type;
    out.address = endpoint(address);
    out.priority = priority;
    REQUIRE(out.foundation.assign(text(foundation)));
    return out;
}

} // namespace

TEST_CASE("ICE SDP: candidates as Chrome, libnice and libjuice write them", "[net][ice][ice-sdp][net-reach]")
{
    // Chrome: lower-case transport, a server-reflexive candidate with its base, and extensions it alone knows.
    const IceSdpAttribute chrome = read("candidate:842163049 1 udp 1677729535 203.0.113.7 50123 typ srflx raddr "
                                        "192.168.1.5 rport 50124 generation 0 ufrag sOx2 network-cost 999");
    REQUIRE(chrome.kind == IceSdpKind::Candidate);
    CHECK(chrome.candidate.type == IceCandidateType::ServerReflexive);
    CHECK(chrome.candidate.address == endpoint("203.0.113.7:50123"));
    CHECK(chrome.candidate.priority == 1677729535U);
    CHECK(chrome.candidate.foundation.span().size() == 9U);
    CHECK(std::memcmp(chrome.candidate.foundation.span().data(), "842163049", 9U) == 0);
    CHECK(chrome.component == 1U);
    CHECK(chrome.related == endpoint("192.168.1.5:50124"));
    // libnice: an SDP line with "a=", an IPv6 host candidate and its CRLF.
    const IceSdpAttribute nice = read("a=candidate:1 1 UDP 2013266431 2001:db8::7 41620 typ host\r\n");
    REQUIRE(nice.kind == IceSdpKind::Candidate);
    CHECK(nice.candidate.type == IceCandidateType::Host);
    CHECK(nice.candidate.address == endpoint("[2001:db8::7]:41620"));
    CHECK(nice.related == Endpoint{});
    // libjuice: a relayed candidate on a lone LF, component 2 (read; the agent pairs component 1 alone).
    const IceSdpAttribute juice =
        read("a=candidate:3 2 UDP 16777215 198.51.100.9 3478 typ relay raddr 203.0.113.7 rport 50123\n");
    REQUIRE(juice.kind == IceSdpKind::Candidate);
    CHECK(juice.candidate.type == IceCandidateType::Relayed);
    CHECK(juice.component == 2U);
    CHECK(read("candidate:4 1 UDP 1862270975 203.0.113.8 9 typ prflx raddr 0.0.0.0 rport 9").candidate.type ==
          IceCandidateType::PeerReflexive);
    // ABNF's literals match in any case (RFC 5234 section 2.3).
    CHECK(kind("CANDIDATE:1 1 uDp 1 192.0.2.1 1 TYP HoSt RADDR 192.0.2.2 RPORT 2") == IceSdpKind::Candidate);
    // The ranges' edges: component 1 and 256, priority 1 and 2^31 - 1, ports 0 and 65535, a 32-character foundation.
    CHECK(kind("candidate:a 256 UDP 2147483647 192.0.2.1 65535 typ host") == IceSdpKind::Candidate);
    CHECK(kind("candidate:abcdefghijklmnopqrstuvwxyz+/0123 1 UDP 1 192.0.2.1 0 typ host") == IceSdpKind::Candidate);
}

TEST_CASE("ICE SDP: candidates the agent leaves out", "[net][ice][ice-sdp][net-reach]")
{
    // Section 5.1: a name (here mDNS's, which browsers write to hide a host address) is ignored, never resolved.
    CHECK(kind("candidate:1 1 udp 2113937151 1f4712db-ea17-4bcf-a596-105139dfd8bf.local 54400 typ host generation "
               "0") == IceSdpKind::Ignored);
    // A transport other than UDP (RFC 6544's TCP), and a type this agent does not know.
    CHECK(kind("candidate:2 1 TCP 1518280447 192.0.2.1 9 typ host tcptype active") == IceSdpKind::Ignored);
    CHECK(kind("candidate:1 1 UDP 100 192.0.2.1 9 typ unheard-of") == IceSdpKind::Ignored);
    // The unspecified address, which no packet reaches.
    CHECK(kind("candidate:1 1 UDP 100 0.0.0.0 9 typ host") == IceSdpKind::Ignored);
    CHECK(kind("candidate:1 1 UDP 100 :: 9 typ host") == IceSdpKind::Ignored);
    // Ignored only once the whole line is well-formed.
    CHECK(kind("candidate:2 1 TCP 0 192.0.2.1 9 typ host") == IceSdpKind::Malformed);
    CHECK(kind("candidate:1 1 UDP 100 name.example 9 typ host extra") == IceSdpKind::Malformed);
    // A name in raddr is diagnostic alone: the candidate stands, its related address unspecified.
    const IceSdpAttribute named = read("candidate:1 1 UDP 100 192.0.2.1 9 typ srflx raddr x.local rport 5");
    CHECK(named.kind == IceSdpKind::Candidate);
    CHECK(named.related == endpoint("0.0.0.0:5"));
}

TEST_CASE("ICE SDP: every field's grammar and range", "[net][ice][ice-sdp][net-reach]")
{
    const char* const malformed[] = {
        "candidate:",                                                      // no fields
        "candidate:1 1 UDP 100 192.0.2.1 9 typ",                           // no type
        "candidate:1 1 UDP 100 192.0.2.1 9 kind host",                     // no "typ"
        "candidate:1 0 UDP 100 192.0.2.1 9 typ host",                      // component 0
        "candidate:1 257 UDP 100 192.0.2.1 9 typ host",                    // component 257
        "candidate:1 0001 UDP 100 192.0.2.1 9 typ host",                   // four digits
        "candidate:1 1 UDP 0 192.0.2.1 9 typ host",                        // priority 0
        "candidate:1 1 UDP 2147483648 192.0.2.1 9 typ host",               // priority 2^31
        "candidate:1 1 UDP 99999999999 192.0.2.1 9 typ host",              // eleven digits
        "candidate:1 1 UDP -1 192.0.2.1 9 typ host",                       // a sign
        "candidate:1 1 UDP 100 192.0.2.1 65536 typ host",                  // port 65536
        "candidate:1 1 UDP 100 192.0.2.1 port typ host",                   // not a number
        "candidate:abcdefghijklmnopqrstuvwxyz+/01234 1 UDP 1 192.0.2.1 0 typ host", // 33 ice-chars
        "candidate:a-b 1 UDP 100 192.0.2.1 9 typ host",                    // not an ice-char
        "candidate: 1 UDP 100 192.0.2.1 9 typ host",                       // no foundation
        "candidate:1  1 UDP 100 192.0.2.1 9 typ host",                     // two spaces
        "candidate:1 1 UDP 100 192.0.2.1 9 typ host ",                     // a trailing space
        "candidate:1 1 U/P 100 192.0.2.1 9 typ host",                      // a transport that is no token
        "candidate:1 1 UDP 100 200a0b:12f0::1 5000 typ host",              // RFC 8840 section 4.4's own example
        "candidate:1 1 UDP 100 fe80::1%3 9 typ host",                      // a zone, the sender's numbering
        "candidate:1 1 UDP 100 192.0.2.1 9 typ ho/st",                     // a type that is no token
        "candidate:1 1 UDP 100 192.0.2.1 9 typ srflx raddr",               // raddr without its address
        "candidate:1 1 UDP 100 192.0.2.1 9 typ srflx raddr 1::2::3 rport 9", // a bad related address
        "candidate:1 1 UDP 100 192.0.2.1 9 typ srflx rport 70000",         // a bad related port
        "candidate:1 1 UDP 100 192.0.2.1 9 typ host generation",           // an extension without its value
        "candidate:1 1 UDP 100 192.0.2.1 9 typ host gen/eration 0",        // a name that is no token
        "candidate:1 1 UDP 100 192.0.2.1 9 typ host generation \x7F",      // a value that is no VCHAR
        "candidate:1 1 UDP 100 192.0.2.1 9 typ host\r",                    // CR without LF
        "candidate",                                                       // no colon
        "a=ice-ufrag",                                                     // no colon
    };
    for (const char* const line : malformed)
    {
        CAPTURE(line);
        CHECK(kind(line) == IceSdpKind::Malformed);
    }
    // Too many fields to be any peer's: 64 at most.
    String longest("candidate:1 1 UDP 100 192.0.2.1 9 typ host");
    for (int pair = 0; pair < 28; ++pair)
    {
        longest += " x 1";
    }
    CHECK(kind(longest) == IceSdpKind::Candidate);
    longest += " x 1";
    CHECK(kind(longest) == IceSdpKind::Malformed);
}

TEST_CASE("ICE SDP: credentials, end-of-candidates and other attributes", "[net][ice][ice-sdp][net-reach]")
{
    const IceSdpAttribute ufrag = read("a=ice-ufrag:F7gI\r\n");
    REQUIRE(ufrag.kind == IceSdpKind::Ufrag);
    CHECK(std::string_view(reinterpret_cast<const char*>(ufrag.credential.data()), ufrag.credential.size()) ==
          "F7gI");
    const IceSdpAttribute password = read("ice-pwd:x9cml/YzichV2+XlhiMu8g");
    REQUIRE(password.kind == IceSdpKind::Password);
    CHECK(password.credential.size() == 22U);
    // Section 5.4's lengths: 4 to 256 for a fragment, 22 to 256 for a password, ice-chars alone.
    CHECK(kind("ice-ufrag:abc") == IceSdpKind::Malformed);
    CHECK(kind(repeated("ice-ufrag:", 256U, 'u')) == IceSdpKind::Ufrag);
    CHECK(kind(repeated("ice-ufrag:", 257U, 'u')) == IceSdpKind::Malformed);
    CHECK(kind("ice-ufrag:ab-cd") == IceSdpKind::Malformed);
    CHECK(kind(repeated("ice-pwd:", 21U, 'p')) == IceSdpKind::Malformed);
    CHECK(kind(repeated("ice-pwd:", 256U, 'p')) == IceSdpKind::Password);
    CHECK(kind("ice-pwd:") == IceSdpKind::Malformed);
    // RFC 8840 section 9.2: "a" and "end-of-candidates" in this case alone.
    CHECK(kind("a=end-of-candidates\r\n") == IceSdpKind::EndOfCandidates);
    CHECK(kind("end-of-candidates") == IceSdpKind::EndOfCandidates);
    CHECK(kind("end-of-candidates:now") == IceSdpKind::Malformed);
    CHECK(kind("a=End-Of-Candidates") == IceSdpKind::Unknown);
    CHECK(kind("A=candidate:1 1 UDP 100 192.0.2.1 9 typ host") == IceSdpKind::Unknown);
    // Every other attribute is not ICE's to judge.
    CHECK(kind("a=ice-options:trickle") == IceSdpKind::Unknown);
    CHECK(kind("a=group:BUNDLE 0") == IceSdpKind::Unknown);
    CHECK(kind("") == IceSdpKind::Unknown);
    CHECK(kind("candidates:1") == IceSdpKind::Unknown);
}

TEST_CASE("ICE SDP: the writer's forms, refusals and round trip", "[net][ice][ice-sdp][net-reach]")
{
    const IceCandidate host = candidate(IceCandidateType::Host, "192.0.2.1:5000", 2130706431U, "1");
    CHECK(written(host, 1U, nullptr).view() == "candidate:1 1 UDP 2130706431 192.0.2.1 5000 typ host");
    const Endpoint base = endpoint("192.168.1.5:5000");
    // A host candidate never has raddr.
    CHECK(written(host, 1U, &base).view() == "candidate:1 1 UDP 2130706431 192.0.2.1 5000 typ host");
    const IceCandidate reflexive =
        candidate(IceCandidateType::ServerReflexive, "203.0.113.7:50123", 1694498815U, "f+/2");
    CHECK(written(reflexive, 1U, &base).view() ==
          "candidate:f+/2 1 UDP 1694498815 203.0.113.7 50123 typ srflx raddr 192.168.1.5 rport 5000");
    // Section 5.1's privacy form where the base is concealed, in the candidate's family.
    CHECK(written(reflexive, 1U, nullptr).view() ==
          "candidate:f+/2 1 UDP 1694498815 203.0.113.7 50123 typ srflx raddr 0.0.0.0 rport 9");
    const IceCandidate relayed = candidate(IceCandidateType::Relayed, "[2001:db8::9]:3478", 16777215U, "r");
    CHECK(written(relayed, 1U, nullptr).view() ==
          "candidate:r 1 UDP 16777215 2001:db8::9 3478 typ relay raddr :: rport 9");
    // RFC 5952's text, and a zone left out: the reader takes none.
    IceCandidate scoped = candidate(IceCandidateType::PeerReflexive, "[FE80:0:0:0:0:0:0:1%7]:9", 1U, "p");
    CHECK(written(scoped, 256U, &base).view() ==
          "candidate:p 256 UDP 1 fe80::1 9 typ prflx raddr 192.168.1.5 rport 5000");
    // Refusals: what the reader would not take back.
    IceCandidate refused = host;
    refused.priority = 0U;
    CHECK(written(refused, 1U, nullptr).view().empty());
    refused.priority = 0x80000000U;
    CHECK(written(refused, 1U, nullptr).view().empty());
    CHECK(written(host, 0U, nullptr).view().empty());
    CHECK(written(host, 257U, nullptr).view().empty());
    refused = host;
    refused.foundation = IceFoundation{};
    CHECK(written(refused, 1U, nullptr).view().empty());
    refused = host;
    refused.address = endpoint("0.0.0.0:5000");
    CHECK(written(refused, 1U, nullptr).view().empty());
    refused = host;
    refused.type = static_cast<IceCandidateType>(4U);
    CHECK(written(refused, 1U, nullptr).view().empty());
    // The longest text is kIceMaxCandidateText, zones left out; one byte short of a text writes nothing.
    IceCandidate longest = candidate(IceCandidateType::Relayed, "[ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff]:65535",
                                     2147483647U, "abcdefghijklmnopqrstuvwxyz+/0123");
    const Endpoint wide = endpoint("[ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff%4294967295]:65535");
    const Written longest_text = written(longest, 256U, &wide);
    CHECK(longest_text.size == kIceMaxCandidateText);
    for (usize size = 0U; size < longest_text.size; ++size)
    {
        char small[kIceMaxCandidateText];
        CAPTURE(size);
        CHECK(write_ice_candidate(longest, 256U, &wide, crd::containers::Span<char>(small, size)) == 0U);
    }
    // Every form reads back as written.
    for (const IceCandidate& each : {host, reflexive, relayed, scoped, longest})
    {
        for (const Endpoint* related : {static_cast<const Endpoint*>(nullptr), &base})
        {
            const Written line = written(each, 7U, related);
            CAPTURE(line.view());
            const IceSdpAttribute again = read(line.view());
            REQUIRE(again.kind == IceSdpKind::Candidate);
            CHECK(again.candidate.type == each.type);
            CHECK(again.candidate.address.address.family == each.address.address.family);
            CHECK(std::memcmp(again.candidate.address.address.bytes, each.address.address.bytes, 16U) == 0);
            CHECK(again.candidate.address.port == each.address.port);
            CHECK(again.candidate.priority == each.priority);
            CHECK(again.candidate.foundation == each.foundation);
            CHECK(again.component == 7U);
            const Endpoint* const back = (each.type == IceCandidateType::Host) ? nullptr : &again.related;
            CHECK(written(again.candidate, 7U, back).view() == line.view());
        }
    }
}

TEST_CASE("ICE SDP: a candidate read from text pairs in the agent", "[net][ice][ice-sdp][net-reach]")
{
    u8 seed[crd::crypto::kPrfKeyBytes] = {81U};
    IceConfig config;
    config.entropy_seed = seed;
    auto agent = std::make_unique<IceAgent>(config);
    const IceSdpAttribute ufrag = read("a=ice-ufrag:peer");
    const IceSdpAttribute password = read("a=ice-pwd:PeerPasswordOf22Chars+/");
    REQUIRE(agent->set_remote_credentials(ufrag.credential, password.credential));
    IceGathered gathered;
    gathered.address = endpoint("203.0.113.10:5000");
    gathered.base = gathered.address;
    IceCandidate local;
    REQUIRE(agent->add_local(gathered, local));
    // The agent's own candidate, written and read back, is one a peer's agent takes.
    const IceSdpAttribute own = read(written(local, 1U, nullptr).view());
    REQUIRE(own.kind == IceSdpKind::Candidate);
    CHECK(own.candidate.foundation == local.foundation);
    const IceSdpAttribute remote = read("a=candidate:1 1 UDP 2130706431 198.51.100.20 6000 typ host");
    REQUIRE(remote.kind == IceSdpKind::Candidate);
    REQUIRE(agent->add_remote(remote.candidate, remote.component));
    CHECK(agent->remote_count() == 1U);
    u8 storage[512];
    const IceTransmit first = agent->poll(0U, storage);
    CHECK(!first.bytes.empty());
    CHECK(first.from == gathered.address);
    CHECK(first.to == endpoint("198.51.100.20:6000"));
    CHECK(read("a=end-of-candidates").kind == IceSdpKind::EndOfCandidates);
}

TEST_CASE("ICE SDP: ice-lite and remote-candidates (RFC 8839 sections 5.2 and 5.3)", "[net][ice][ice-sdp][net-reach]")
{
    // "ice-lite": a session-level flag, its name case-insensitive, no value.
    CHECK(kind("a=ice-lite\r\n") == IceSdpKind::Lite);
    CHECK(kind("ICE-Lite") == IceSdpKind::Lite);
    CHECK(kind("ice-lite:") == IceSdpKind::Malformed);
    CHECK(kind("ice-lite:yes") == IceSdpKind::Malformed);
    CHECK(kind("ice-lites") == IceSdpKind::Unknown);
    CHECK(read("a=ice-lite").credential.empty());

    // "remote-candidates": component 1's address and port is the selection; other components are read and left.
    IceSdpAttribute attribute = read("a=remote-candidates:1 192.0.2.3 45664\r\n");
    REQUIRE(attribute.kind == IceSdpKind::RemoteCandidates);
    CHECK(attribute.chosen == endpoint("192.0.2.3:45664"));
    attribute = read("remote-candidates:2 192.0.2.3 45665 1 2001:db8::3 45664");
    REQUIRE(attribute.kind == IceSdpKind::RemoteCandidates);
    CHECK(attribute.chosen == endpoint("[2001:db8::3]:45664"));
    CHECK(kind("REMOTE-CANDIDATES:1 192.0.2.3 45664") == IceSdpKind::RemoteCandidates);
    CHECK(read("remote-candidates:001 192.0.2.3 45664").chosen == endpoint("192.0.2.3:45664"));
    // A name or the unspecified address as component 1's names no candidate of the agent.
    CHECK(kind("remote-candidates:1 host.example 45664") == IceSdpKind::Ignored);
    CHECK(kind("remote-candidates:1 0.0.0.0 9") == IceSdpKind::Ignored);
    CHECK(kind("remote-candidates:1 :: 9") == IceSdpKind::Ignored);
    // One rule broken each.
    const char* const malformed[] = {
        "remote-candidates",                                  // no value
        "remote-candidates:",                                 // an empty value
        "remote-candidates:2 192.0.2.3 45665",                // RFC 8839's RTCP line alone: no component 1
        "remote-candidates:1 192.0.2.3",                      // a triple short
        "remote-candidates:1 192.0.2.3 45664 2",              // a field over
        "remote-candidates:1 192.0.2.3 45664 1 192.0.2.4 1",  // component 1 twice
        "remote-candidates:0 192.0.2.3 45664",                // component 0
        "remote-candidates:257 192.0.2.3 45664",              // past 256
        "remote-candidates:1000 192.0.2.3 45664",             // four digits
        "remote-candidates:1 192.0.2.3 65536",                // port past 65535
        "remote-candidates:1 192.0.2.3 045664",               // six digits
        "remote-candidates:1 fe80::1%eth0 45664",             // a zone
        "remote-candidates:1 2001:db8::zz 45664",             // no address
        "remote-candidates:1  192.0.2.3 45664",               // two spaces
        "remote-candidates:1 192.0.2.3 45664 ",               // a trailing space
        "remote-candidates:x 192.0.2.3 45664",                // no number
    };
    for (const char* line : malformed)
    {
        INFO(line);
        CHECK(kind(line) == IceSdpKind::Malformed);
    }

    // The writer: component 1 alone, an RFC 5952 address with no zone, every truncation refused, the round trip.
    for (const char* address : {"192.0.2.3:45664", "[2001:db8::3]:9", "[fe80::1]:65535"})
    {
        INFO(address);
        Endpoint chosen = endpoint(address);
        chosen.address.scope = 7U;
        char line[kIceMaxRemoteCandidatesText];
        const usize size = write_ice_remote_candidates(chosen, line);
        REQUIRE(size != 0U);
        for (usize shorter = 0U; shorter < size; ++shorter)
        {
            CHECK(write_ice_remote_candidates(chosen, crd::containers::Span<char>(line, shorter)) == 0U);
        }
        const usize again = write_ice_remote_candidates(chosen, line);
        const IceSdpAttribute back = read(std::string_view(line, again));
        REQUIRE(back.kind == IceSdpKind::RemoteCandidates);
        chosen.address.scope = 0U;
        CHECK(back.chosen == chosen);
    }
    char line[kIceMaxRemoteCandidatesText];
    CHECK(write_ice_remote_candidates(endpoint("192.0.2.3:45664"), line) == 35U);
    CHECK(std::string_view(line, 35U) == "remote-candidates:1 192.0.2.3 45664");
    CHECK(write_ice_remote_candidates(Endpoint{}, line) == 0U);
    Endpoint widest = endpoint("[1111:2222:3333:4444:5555:6666:7777:8888]:65535");
    CHECK(write_ice_remote_candidates(widest, line) == kIceMaxRemoteCandidatesText);
}
