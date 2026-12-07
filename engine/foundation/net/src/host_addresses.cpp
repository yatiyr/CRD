// crd-net -- the host's IP addresses (NET-REACH; docs/design/network-foundation.md#ice-gathering). Windows reads
// GetAdaptersAddresses; Linux, Android and Apple read getifaddrs and add what it leaves out: the IPv6 address flags
// (Linux and Android from a netlink RTM_GETADDR dump, which apps may send unbound; Apple from SIOCGIFAFLAG_IN6) and the
// interface's kind (Linux from sysfs, Apple from the link entry's type and its media).

#include "native_socket.hpp"

#include <crd/net/host_addresses.hpp>

#if CRD_OS_WINDOWS
#include <iphlpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/ioctl.h>
#if CRD_OS_LINUX
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <linux/if_arp.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/stat.h>
#endif
#if CRD_OS_MAC
#include <cstddef>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/if_var.h>
#if __has_include(<netinet6/in6_var.h>)
#include <netinet6/in6_var.h>
#define CRD_NET_IN6_FLAGS 1
#else
#define CRD_NET_IN6_FLAGS 0
#endif
#endif
#endif

namespace crd::net
{

namespace
{

// Writes `address` at the count's place when it fits; the count always moves.
void put(cont::Span<HostAddress> out, usize& count, const HostAddress& address) noexcept
{
    if (count < out.size())
    {
        out[count] = address;
    }
    ++count;
}

[[nodiscard]] bool read_address(const sockaddr* native, IpAddress& out) noexcept
{
    if (native == nullptr)
    {
        return false;
    }
    if (native->sa_family == AF_INET)
    {
        sockaddr_in in{};
        std::memcpy(&in, native, sizeof(in));
        u8 bytes[4];
        std::memcpy(bytes, &in.sin_addr, 4U);
        out = IpAddress::v4(bytes[0], bytes[1], bytes[2], bytes[3]);
        return true;
    }
    if (native->sa_family == AF_INET6)
    {
        sockaddr_in6 in6{};
        std::memcpy(&in6, native, sizeof(in6));
        u8 bytes[16];
        std::memcpy(bytes, &in6.sin6_addr, 16U);
        u32 scope = static_cast<u32>(in6.sin6_scope_id);
#if CRD_OS_MAC
        // The BSD kernels embed a link-local address's scope in its second 16 bits (RFC 4007's KAME form).
        if (bytes[0] == 0xFEU && (bytes[1] & 0xC0U) == 0x80U && (bytes[2] != 0U || bytes[3] != 0U))
        {
            scope = (scope != 0U) ? scope : ((static_cast<u32>(bytes[2]) << 8U) | bytes[3]);
            bytes[2] = 0U;
            bytes[3] = 0U;
        }
#endif
        const bool link_local = bytes[0] == 0xFEU && (bytes[1] & 0xC0U) == 0x80U;
        out = IpAddress::v6(bytes, link_local ? scope : 0U);
        return true;
    }
    return false;
}

#if !CRD_OS_WINDOWS

// The prefix length of a netmask of `family`, read by the address's family: the BSD kernels give a netmask no family
// and a length that stops after its last nonzero byte.
[[nodiscard]] u8 prefix_of(const sockaddr* mask, AddressFamily family) noexcept
{
    if (mask == nullptr)
    {
        return 0U;
    }
    const bool v4 = family == AddressFamily::V4;
    const usize offset = v4 ? offsetof(sockaddr_in, sin_addr) : offsetof(sockaddr_in6, sin6_addr);
    usize available = v4 ? 4U : 16U;
#if CRD_OS_MAC
    const usize length = mask->sa_len;
    available = (length > offset) ? ((length - offset < available) ? length - offset : available) : 0U;
#endif
    u8 bytes[16] = {};
    std::memcpy(bytes, reinterpret_cast<const u8*>(mask) + offset, available);
    u32 bits = 0U;
    for (usize index = 0U; index < available && bytes[index] != 0U; ++index)
    {
        for (u8 bit = 0x80U; bit != 0U && (bytes[index] & bit) != 0U; bit = static_cast<u8>(bit >> 1U))
        {
            ++bits;
        }
        if (bytes[index] != 0xFFU)
        {
            break;
        }
    }
    return static_cast<u8>(bits);
}

#endif

#if CRD_OS_LINUX

struct Ipv6Flags
{
    u8 address[16] = {};
    u32 index = 0U;
    u32 flags = 0U;
};

constexpr usize kMaxIpv6Flags = 128U;

// The IFA_F_* flags of the host's IPv6 addresses from one RTM_GETADDR dump: their count, or 0 when it failed (every
// address then reads as preferred).
[[nodiscard]] usize read_ipv6_flags(Ipv6Flags (&table)[kMaxIpv6Flags]) noexcept
{
    const int handle = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (handle < 0)
    {
        return 0U;
    }
    struct
    {
        nlmsghdr header;
        ifaddrmsg message;
    } request{};
    request.header.nlmsg_len = sizeof(request);
    request.header.nlmsg_type = RTM_GETADDR;
    request.header.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    request.header.nlmsg_seq = 1U;
    request.message.ifa_family = AF_INET6;
    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    usize count = 0U;
    bool done = ::sendto(handle, &request, sizeof(request), 0, reinterpret_cast<const sockaddr*>(&kernel),
                         sizeof(kernel)) != static_cast<ssize_t>(sizeof(request));
    alignas(nlmsghdr) u8 buffer[16384];
    while (!done)
    {
        const ssize_t received = ::recv(handle, buffer, sizeof(buffer), 0);
        if (received <= 0)
        {
            if (received < 0 && errno == EINTR)
            {
                continue;
            }
            break;
        }
        // NLMSG_OK and NLMSG_NEXT compare the unsigned nlmsg_len with a signed length (Clang's -Wsign-compare).
        const usize total = static_cast<usize>(received);
        for (usize offset = 0U; offset + sizeof(nlmsghdr) <= total;)
        {
            const auto* header = reinterpret_cast<const nlmsghdr*>(buffer + offset);
            if (header->nlmsg_len < sizeof(nlmsghdr) || header->nlmsg_len > total - offset)
            {
                break;
            }
            offset += NLMSG_ALIGN(header->nlmsg_len);
            if (header->nlmsg_seq != request.header.nlmsg_seq)
            {
                continue;
            }
            if (header->nlmsg_type == NLMSG_DONE || header->nlmsg_type == NLMSG_ERROR)
            {
                done = true;
                break;
            }
            if (header->nlmsg_type != RTM_NEWADDR)
            {
                continue;
            }
            const auto* message = static_cast<const ifaddrmsg*>(NLMSG_DATA(header));
            Ipv6Flags entry;
            entry.index = message->ifa_index;
            entry.flags = message->ifa_flags;
            bool addressed = false;
            int length = static_cast<int>(IFA_PAYLOAD(header));
            for (const rtattr* attribute = IFA_RTA(message); RTA_OK(attribute, length);
                 attribute = RTA_NEXT(attribute, length))
            {
                if (attribute->rta_type == IFA_ADDRESS && RTA_PAYLOAD(attribute) == 16U)
                {
                    std::memcpy(entry.address, RTA_DATA(attribute), 16U);
                    addressed = true;
                }
                else if (attribute->rta_type == IFA_FLAGS && RTA_PAYLOAD(attribute) == 4U)
                {
                    std::memcpy(&entry.flags, RTA_DATA(attribute), 4U); // the full 32 bits past ifa_flags' 8
                }
            }
            if (addressed && message->ifa_family == AF_INET6 && count < kMaxIpv6Flags)
            {
                table[count++] = entry;
            }
        }
    }
    ::close(handle);
    return count;
}

[[nodiscard]] bool sys_exists(const char* name, const char* leaf) noexcept
{
    char path[96];
    std::snprintf(path, sizeof(path), "/sys/class/net/%s/%s", name, leaf);
    struct stat status{};
    return ::stat(path, &status) == 0;
}

// A small sysfs file of interface `name` into `out` (NUL-terminated): false when it cannot be read.
[[nodiscard]] bool sys_read(const char* name, const char* leaf, char* out, usize capacity) noexcept
{
    char path[96];
    std::snprintf(path, sizeof(path), "/sys/class/net/%s/%s", name, leaf);
    const int handle = ::open(path, O_RDONLY | O_CLOEXEC);
    if (handle < 0)
    {
        return false;
    }
    const ssize_t size = ::read(handle, out, capacity - 1U);
    ::close(handle);
    out[(size > 0) ? size : 0] = '\0';
    return size > 0;
}

// The kind of interface `name` from sysfs (its ARPHRD type, a wireless or cellular device, hardware under it); Unknown
// where sysfs is closed (an Android app).
[[nodiscard]] HostLink link_of(const char* name, unsigned flags) noexcept
{
    if ((flags & IFF_LOOPBACK) != 0U)
    {
        return HostLink::Loopback;
    }
    char text[512];
    if (!sys_read(name, "type", text, sizeof(text)))
    {
        return ((flags & IFF_POINTOPOINT) != 0U) ? HostLink::Tunnel : HostLink::Unknown;
    }
    const long type = std::strtol(text, nullptr, 10);
    switch (type)
    {
        case ARPHRD_ETHER:
            if (sys_exists(name, "wireless") || sys_exists(name, "phy80211"))
            {
                return HostLink::Wireless;
            }
            if (sys_read(name, "uevent", text, sizeof(text)) && std::strstr(text, "DEVTYPE=wwan") != nullptr)
            {
                return HostLink::Cellular;
            }
            return sys_exists(name, "device") ? HostLink::Wired : HostLink::Virtual;
        case ARPHRD_IEEE80211:
        case ARPHRD_IEEE80211_PRISM:
        case ARPHRD_IEEE80211_RADIOTAP:
            return HostLink::Wireless;
#ifdef ARPHRD_RAWIP
        case ARPHRD_RAWIP: // a modem's raw IP interface (Linux 4.14)
            return HostLink::Cellular;
#endif
        case ARPHRD_PPP:
        case ARPHRD_TUNNEL:
        case ARPHRD_TUNNEL6:
        case ARPHRD_SIT:
        case ARPHRD_IPGRE:
        case ARPHRD_NONE:
            return HostLink::Tunnel;
        case ARPHRD_LOOPBACK:
            return HostLink::Loopback;
        default:
            return HostLink::Unknown;
    }
}

#endif

#if CRD_OS_MAC

// The kind of interface `name` from its link entry's type and, for an Ethernet-typed one, its media (Wi-Fi reports
// IFT_ETHER with IEEE 802.11 media).
[[nodiscard]] HostLink link_of(const ifaddrs* list, const char* name, unsigned flags, int probe) noexcept
{
    if ((flags & IFF_LOOPBACK) != 0U)
    {
        return HostLink::Loopback;
    }
    u32 type = 0U;
    for (const ifaddrs* entry = list; entry != nullptr; entry = entry->ifa_next)
    {
        if (entry->ifa_addr != nullptr && entry->ifa_addr->sa_family == AF_LINK && entry->ifa_data != nullptr &&
            std::strcmp(entry->ifa_name, name) == 0)
        {
            type = static_cast<const if_data*>(entry->ifa_data)->ifi_type;
            break;
        }
    }
    switch (type)
    {
        case IFT_ETHER:
        {
            ifmediareq media{};
            std::strncpy(media.ifm_name, name, sizeof(media.ifm_name) - 1U);
            const bool wireless =
                probe >= 0 && ::ioctl(probe, SIOCGIFMEDIA, &media) == 0 && IFM_TYPE(media.ifm_current) == IFM_IEEE80211;
            return wireless ? HostLink::Wireless : HostLink::Wired;
        }
#ifdef IFT_CELLULAR
        case IFT_CELLULAR:
            return HostLink::Cellular;
#endif
        case IFT_BRIDGE:
            return HostLink::Virtual;
        case IFT_LOOP:
            return HostLink::Loopback;
        case IFT_PPP:
        case IFT_GIF:
        case IFT_STF:
        case IFT_OTHER: // utun, the VPN interfaces
            return HostLink::Tunnel;
        default:
            return ((flags & IFF_POINTOPOINT) != 0U) ? HostLink::Tunnel : HostLink::Unknown;
    }
}

#endif

} // namespace

#if CRD_OS_WINDOWS

namespace
{

[[nodiscard]] HostLink link_of(const IP_ADAPTER_ADDRESSES& adapter) noexcept
{
    switch (adapter.IfType)
    {
        case IF_TYPE_SOFTWARE_LOOPBACK:
            return HostLink::Loopback;
        case IF_TYPE_IEEE80211:
            return HostLink::Wireless;
        case IF_TYPE_WWANPP:
        case IF_TYPE_WWANPP2:
            return HostLink::Cellular;
        case IF_TYPE_TUNNEL:
        case IF_TYPE_PPP:
            return HostLink::Tunnel;
        case IF_TYPE_PROP_VIRTUAL:
            return HostLink::Virtual;
        case IF_TYPE_ETHERNET_CSMACD:
        {
            // A hypervisor's or a VPN's Ethernet adapter has no hardware under it.
            MIB_IF_ROW2 row{};
            row.InterfaceLuid = adapter.Luid;
            const bool hardware = ::GetIfEntry2(&row) != NO_ERROR || row.InterfaceAndOperStatusFlags.HardwareInterface;
            return hardware ? HostLink::Wired : HostLink::Virtual;
        }
        default:
            return HostLink::Unknown;
    }
}

} // namespace

isize host_addresses(cont::Span<HostAddress> out) noexcept
{
    constexpr ULONG flags =
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG size = 16U * 1024U; // the documented starting size; the call says how much more it needs
    for (u32 attempt = 0U; attempt < 4U; ++attempt)
    {
        void* pages = ::VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (pages == nullptr)
        {
            return -1;
        }
        ULONG needed = size;
        auto* adapters = static_cast<IP_ADAPTER_ADDRESSES*>(pages);
        const ULONG result = ::GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, adapters, &needed);
        if (result == ERROR_BUFFER_OVERFLOW)
        {
            ::VirtualFree(pages, 0U, MEM_RELEASE);
            size = needed + 4096U; // room for an adapter that arrives between the calls
            continue;
        }
        usize count = 0U;
        for (const IP_ADAPTER_ADDRESSES* adapter = (result == NO_ERROR) ? adapters : nullptr; adapter != nullptr;
             adapter = adapter->Next)
        {
            if (adapter->OperStatus != IfOperStatusUp)
            {
                continue;
            }
            const HostLink link = link_of(*adapter);
            for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress; unicast != nullptr;
                 unicast = unicast->Next)
            {
                HostAddress address;
                if (!read_address(unicast->Address.lpSockaddr, address.address))
                {
                    continue;
                }
                const bool v6 = address.address.family == AddressFamily::V6;
                address.interface_index = v6 ? adapter->Ipv6IfIndex : adapter->IfIndex;
                address.prefix_length = unicast->OnLinkPrefixLength;
                address.link = link;
                address.temporary = v6 && unicast->SuffixOrigin == IpSuffixOriginRandom;
                address.stable_privacy = v6 && unicast->SuffixOrigin == IpSuffixOriginDhcp;
                address.deprecated = unicast->DadState == IpDadStateDeprecated;
                address.unusable = unicast->DadState != IpDadStatePreferred && !address.deprecated;
                put(out, count, address);
            }
        }
        ::VirtualFree(pages, 0U, MEM_RELEASE);
        if (result != NO_ERROR && result != ERROR_NO_DATA)
        {
            return -1;
        }
        return static_cast<isize>(count);
    }
    return -1;
}

#else

isize host_addresses(cont::Span<HostAddress> out) noexcept
{
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0)
    {
        return -1;
    }
#if CRD_OS_LINUX
    Ipv6Flags flags[kMaxIpv6Flags];
    const usize flag_count = read_ipv6_flags(flags);
#else
    const int probe = ::socket(AF_INET6, SOCK_DGRAM, 0); // the ioctls' handle
#endif
    usize count = 0U;
    for (const ifaddrs* entry = list; entry != nullptr; entry = entry->ifa_next)
    {
        HostAddress address;
        const unsigned up = IFF_UP | IFF_RUNNING;
        if ((entry->ifa_flags & up) != up || !read_address(entry->ifa_addr, address.address))
        {
            continue;
        }
        address.interface_index = ::if_nametoindex(entry->ifa_name);
        address.prefix_length = prefix_of(entry->ifa_netmask, address.address.family);
        [[maybe_unused]] const bool v6 = address.address.family == AddressFamily::V6;
#if CRD_OS_LINUX
        address.link = link_of(entry->ifa_name, entry->ifa_flags);
        for (usize index = 0U; v6 && index < flag_count; ++index)
        {
            if (flags[index].index == address.interface_index &&
                std::memcmp(flags[index].address, address.address.bytes, 16U) == 0)
            {
                const u32 bits = flags[index].flags;
                address.temporary = (bits & IFA_F_TEMPORARY) != 0U;
#ifdef IFA_F_STABLE_PRIVACY
                address.stable_privacy = (bits & IFA_F_STABLE_PRIVACY) != 0U; // Linux 3.19
#endif
                address.deprecated = (bits & IFA_F_DEPRECATED) != 0U;
                address.unusable = (bits & (IFA_F_TENTATIVE | IFA_F_DADFAILED)) != 0U;
            }
        }
#else
        address.link = link_of(list, entry->ifa_name, entry->ifa_flags, probe);
#if CRD_NET_IN6_FLAGS
        in6_ifreq request{};
        if (v6 && probe >= 0)
        {
            std::strncpy(request.ifr_name, entry->ifa_name, sizeof(request.ifr_name) - 1U);
            std::memcpy(&request.ifr_ifru.ifru_addr, entry->ifa_addr, sizeof(sockaddr_in6));
        }
        if (v6 && probe >= 0 && ::ioctl(probe, SIOCGIFAFLAG_IN6, &request) == 0)
        {
            const auto bits = static_cast<u32>(request.ifr_ifru.ifru_flags6);
            address.temporary = (bits & IN6_IFF_TEMPORARY) != 0U;
#ifdef IN6_IFF_SECURED
            address.stable_privacy = (bits & IN6_IFF_SECURED) != 0U;
#endif
            address.deprecated = (bits & IN6_IFF_DEPRECATED) != 0U;
            address.unusable = (bits & (IN6_IFF_TENTATIVE | IN6_IFF_DUPLICATED | IN6_IFF_DETACHED)) != 0U;
        }
#endif
#endif
        put(out, count, address);
    }
#if CRD_OS_MAC
    if (probe >= 0)
    {
        ::close(probe);
    }
#endif
    ::freeifaddrs(list);
    return static_cast<isize>(count);
}

#endif

} // namespace crd::net
