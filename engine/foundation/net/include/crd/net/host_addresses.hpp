#pragma once

// crd-net -- the host's IP addresses (NET-REACH; contract: docs/design/network-foundation.md#ice-gathering). What ICE
// gathers host candidates from (RFC 8445 section 5.1.1.1): every unicast address of every interface that is up, with
// what the gathering rules and RFC 8421's ordering need to know of it. The one reader of the host's interfaces (D1).

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/endpoint.hpp>

namespace crd::net
{

// The interface's kind, for RFC 8421 section 3's ordering by expected reliability and cost.
enum class HostLink : u8
{
    Wired,
    Wireless,
    Cellular,
    Tunnel,  // a VPN, PPP or IP-in-IP interface
    Virtual, // a software interface with no hardware under it: a bridge, a veth, a hypervisor's host adapter
    Loopback,
    Unknown,
};

struct HostAddress
{
    IpAddress address; // as configured (an IPv4-mapped one stays mapped); a link-local IPv6 one carries its scope
    u32 interface_index = 0U;
    u8 prefix_length = 0U; // the on-link prefix: RFC 7721's "same network prefix"
    HostLink link = HostLink::Unknown;
    bool temporary = false; // an RFC 8981 temporary address (Linux IFA_F_TEMPORARY, Apple IN6_IFF_TEMPORARY,
                            // Windows IpSuffixOriginRandom)
    // A stable address of a kind RFC 7721's table 1 finds prevents location tracking, as the host reports it: an RFC
    // 7217 stable, semantically opaque one (Linux IFA_F_STABLE_PRIVACY), Apple's secured one (IN6_IFF_SECURED, a
    // cryptographically generated identifier) or a DHCPv6 lease (Windows IpSuffixOriginDhcp). Unreported, an address
    // counts as one that allows tracking (IEEE-identifier, static or constant identifiers).
    bool stable_privacy = false;
    bool deprecated = false; // its preferred lifetime ended (RFC 4862 section 5.5.4): not for new communication
    bool unusable = false;   // tentative, duplicate or detached: duplicate address detection has not passed
};

// The unicast addresses of the host's interfaces that are up: their count, of which the first out.size() are written,
// or -1 when the host's interfaces could not be read.
[[nodiscard]] isize host_addresses(cont::Span<HostAddress> out) noexcept;

} // namespace crd::net
