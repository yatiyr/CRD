// crd-net -- the address messages of Linux's route netlink (NET-REACH;
// docs/design/network-foundation.md#ice-gathering). Every field is copied out at its offset, so a datagram needs no
// alignment and no message is read past its length.

#include <crd/core/platform.hpp>
#include <crd/net/netlink.hpp>

#include <cstring>

#if CRD_OS_LINUX
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#endif

namespace crd::net
{

namespace
{

constexpr usize kHeader = 16U;       // nlmsghdr: length, type, flags, sequence, port
constexpr usize kAddressHead = 8U;   // ifaddrmsg: family, prefix length, flags, scope, index
constexpr usize kAttributeHead = 4U; // rtattr: length, type
constexpr u16 kNoop = 1U;
constexpr u16 kError = 2U;
constexpr u16 kDone = 3U;
constexpr u16 kOverrun = 4U;
constexpr u16 kNewAddress = 20U;
constexpr u16 kDeleteAddress = 21U;
constexpr u16 kDumpInterrupted = 16U;       // NLM_F_DUMP_INTR
constexpr u16 kAttributeAddress = 1U;       // IFA_ADDRESS
constexpr u16 kAttributeLocal = 2U;         // IFA_LOCAL
constexpr u16 kAttributeFlags = 8U;         // IFA_FLAGS
constexpr u16 kAttributeTypeMask = 0x3FFFU; // NLA_TYPE_MASK: the nested and byte-order bits cleared
constexpr u8 kFamilyV4 = 2U;                // AF_INET
constexpr u8 kFamilyV6 = 10U;               // Linux's AF_INET6

#if CRD_OS_LINUX
static_assert(kHeader == sizeof(nlmsghdr) && kAddressHead == sizeof(ifaddrmsg) && kAttributeHead == sizeof(rtattr));
static_assert(kNoop == NLMSG_NOOP && kError == NLMSG_ERROR && kDone == NLMSG_DONE && kOverrun == NLMSG_OVERRUN);
static_assert(kNewAddress == RTM_NEWADDR && kDeleteAddress == RTM_DELADDR && kDumpInterrupted == NLM_F_DUMP_INTR);
static_assert(kAttributeAddress == IFA_ADDRESS && kAttributeLocal == IFA_LOCAL && kAttributeFlags == IFA_FLAGS);
static_assert(kAttributeTypeMask == static_cast<u16>(NLA_TYPE_MASK) && kFamilyV4 == AF_INET && kFamilyV6 == AF_INET6);
#endif

[[nodiscard]] constexpr usize align4(usize length) noexcept
{
    return (length + 3U) & ~usize{3U};
}

[[nodiscard]] u16 read16(const u8* at) noexcept
{
    u16 value = 0U;
    std::memcpy(&value, at, sizeof(value));
    return value;
}

[[nodiscard]] u32 read32(const u8* at) noexcept
{
    u32 value = 0U;
    std::memcpy(&value, at, sizeof(value));
    return value;
}

// One RTM_NEWADDR or RTM_DELADDR message of `length` bytes: false when its ifaddrmsg or an attribute leaves it.
[[nodiscard]] bool read_address(const u8* message, usize length, bool added, NetlinkAddress& address) noexcept
{
    if (length < kHeader + kAddressHead)
    {
        return false;
    }
    address.added = added;
    address.family = message[kHeader];
    address.prefix_length = message[kHeader + 1U];
    address.flags = message[kHeader + 2U];
    address.scope = message[kHeader + 3U];
    address.index = read32(message + kHeader + 4U);
    usize wanted = 0U; // the family's address length; none for another family
    if (address.family == kFamilyV4)
    {
        wanted = 4U;
    }
    else if (address.family == kFamilyV6)
    {
        wanted = 16U;
    }
    bool local = false;
    for (usize at = kHeader + kAddressHead; at + kAttributeHead <= length;)
    {
        const usize size = read16(message + at);
        const u16 type = read16(message + at + 2U) & kAttributeTypeMask;
        if (size < kAttributeHead || size > length - at)
        {
            return false;
        }
        const usize payload = size - kAttributeHead;
        const u8* data = message + at + kAttributeHead;
        const bool own = type == kAttributeLocal;
        if ((own || (type == kAttributeAddress && !local)) && wanted != 0U && payload == wanted)
        {
            std::memcpy(address.address, data, payload);
            address.address_length = static_cast<u8>(payload);
            local = local || own;
        }
        else if (type == kAttributeFlags && payload == 4U)
        {
            address.flags = read32(data);
        }
        at += align4(size);
    }
    return true;
}

} // namespace

NetlinkWalk netlink_addresses(cont::ConstSpan<u8> datagram, u32 sequence, cont::Span<NetlinkAddress> out,
                              usize& count) noexcept
{
    const u8* bytes = datagram.data();
    const usize total = datagram.size();
    for (usize offset = 0U; offset < total;)
    {
        if (total - offset < kHeader)
        {
            return NetlinkWalk::Failed;
        }
        const u8* message = bytes + offset;
        const usize length = read32(message);
        if (length < kHeader || length > total - offset)
        {
            return NetlinkWalk::Failed;
        }
        const u16 type = read16(message + 4U);
        const u16 flags = read16(message + 6U);
        const u32 number = read32(message + 8U);
        offset += (align4(length) < total - offset) ? align4(length) : total - offset;
        if (number != sequence || type == kNoop)
        {
            continue;
        }
        if ((flags & kDumpInterrupted) != 0U)
        {
            return NetlinkWalk::Interrupted;
        }
        if (type == kDone)
        {
            return NetlinkWalk::Done;
        }
        if (type == kError)
        {
            // nlmsgerr: 0 acknowledges; a negative errno failed the request.
            return (length >= kHeader + 4U && read32(message + kHeader) == 0U) ? NetlinkWalk::Done
                                                                               : NetlinkWalk::Failed;
        }
        if (type == kOverrun)
        {
            return NetlinkWalk::Failed;
        }
        if (type != kNewAddress && type != kDeleteAddress)
        {
            continue;
        }
        NetlinkAddress address;
        if (!read_address(message, length, type == kNewAddress, address))
        {
            return NetlinkWalk::Failed;
        }
        if (count < out.size())
        {
            out[count++] = address;
        }
    }
    return NetlinkWalk::More;
}

} // namespace crd::net
