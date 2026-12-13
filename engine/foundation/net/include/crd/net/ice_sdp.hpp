#pragma once

// ICE's SDP attributes (NET-REACH; docs/design/network-foundation.md#ice-sdp): the text a signalling channel carries
// between Cerid's agent and any other (libjuice, libnice, browsers). RFC 8839 section 5.1's "candidate" and section
// 5.4's "ice-ufrag" and "ice-pwd", and RFC 8840 section 8.1's "end-of-candidates", each as one SDP attribute line
// ("a=" and the attribute; RFC 8840 section 9.2) or as the attribute alone (as WebRTC's RTCIceCandidate carries a
// candidate). Sans I/O and allocation-free: what the reader returns points into the text it read.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/ice.hpp>

namespace crd::net
{

// What one attribute line is.
enum class IceSdpKind : u8
{
    Candidate,       // a candidate the agent may pair: `candidate`, `component` and `related` hold it
    Ignored,         // a well-formed candidate the agent must leave out (section 5.1): a transport other than UDP (RFC
                     // 6544's TCP), a type it does not know, an address that is a name (FQDN) and not an IP address,
                     // or the unspecified address, which no packet reaches
    EndOfCandidates, // "end-of-candidates": the peer trickles no more (RFC 8838 section 13)
    Ufrag,           // "ice-ufrag": `credential` holds 4 to 256 ice-chars
    Password,        // "ice-pwd": `credential` holds 22 to 256 ice-chars
    Unknown,         // another attribute, well-formed or not: never ICE's to judge
    Malformed,       // one of the above whose text breaks its grammar or range
};

// The longest address the writer puts down: eight four-digit groups, with no zone (a zone is this host's numbering).
inline constexpr usize kIceMaxAddressText = 39U;
// The longest attribute write_ice_candidate() writes: "candidate:" and the foundation, " 256 UDP 2147483647 ", the
// address and " 65535", " typ relay", then " raddr " with an address and " rport 65535".
inline constexpr usize kIceMaxCandidateText =
    10U + kIceMaxFoundation + 20U + kIceMaxAddressText + 6U + 10U + 7U + kIceMaxAddressText + 12U;

struct IceSdpAttribute
{
    IceSdpKind kind = IceSdpKind::Malformed;
    IceCandidate candidate; // Candidate: its type, transport address, priority (1 to 2^31 - 1) and foundation
    u32 component = 0U;     // Candidate: 1 to 256 (the agent pairs component 1 alone; decision S81.1)
    Endpoint related;       // Candidate: "raddr" and "rport" where the peer gave them, else the unspecified address
    cont::ConstSpan<u8> credential; // Ufrag and Password: the value, within the text read
};

// Reads one attribute: an optional "a=", then the attribute; a line ending (CRLF or LF) after it is allowed. The
// grammar's literals are case-insensitive (RFC 5234 section 2.3: Chrome writes "udp"), "end-of-candidates" excepted
// (RFC 8840's %s); extensions after the type are name and value pairs, read and left (section 5.1: an agent ignores
// those it does not understand).
[[nodiscard]] IceSdpAttribute read_ice_attribute(cont::ConstSpan<u8> text) noexcept;

// Writes `candidate` of `component` as "candidate:" foundation, component, "UDP", priority, address, port and type
// (no "a=": an SDP line puts it before), with "raddr" and "rport" for every type but a host candidate, which section
// 5.1 requires: `related` (a reflexive candidate's base, a relayed one's mapped address) or, with nullptr, the
// unspecified address of the candidate's family and port 9, section 5.1's privacy form, which a concealed base takes.
// Returns its length; zero when `out` is shorter (kIceMaxCandidateText always suffices) or the candidate is none the
// reader would take back (no foundation, priority 0 or past 2^31 - 1, component outside 1 to 256, no address).
[[nodiscard]] usize write_ice_candidate(const IceCandidate& candidate, u32 component, const Endpoint* related,
                                        cont::Span<char> out) noexcept;

} // namespace crd::net
