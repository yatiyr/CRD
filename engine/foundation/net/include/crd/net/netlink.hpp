#pragma once

// crd-net -- the address messages of Linux's route netlink (NET-REACH; contract:
// docs/design/network-foundation.md#ice-gathering; rtnetlink(7) and netlink(7), the layouts of <linux/netlink.h> and
// <linux/rtnetlink.h>). The one reader of them: host_addresses reads an RTM_GETADDR dump through it, and the
// interface monitor reads RTM_NEWADDR and RTM_DELADDR notifications. Bytes in, records out, on every platform (the
// layouts are fixed, in host byte order), so crafted messages are tested everywhere; the kernel's own are read only on
// Linux and Android.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>

namespace crd::net
{
namespace cont = crd::containers;

// One address message: an ifaddrmsg and the attributes the reader keeps.
struct NetlinkAddress
{
    bool added = true; // RTM_NEWADDR; false: RTM_DELADDR
    u8 family = 0U;    // AF_INET or AF_INET6 of the kernel
    u8 prefix_length = 0U;
    u8 scope = 0U;
    u32 index = 0U;         // the interface's index
    u32 flags = 0U;         // IFA_F_*: IFA_FLAGS' 32 bits where present, else ifaddrmsg's 8
    u8 address[16] = {};    // IFA_LOCAL where present (a point-to-point link's own end), else IFA_ADDRESS
    u8 address_length = 0U; // 4 or 16; 0 when the message named no address of its family's length
};

enum class NetlinkWalk : u8
{
    More,        // every message of the datagram was read; the dump continues in the next one
    Done,        // NLMSG_DONE, or an NLMSG_ERROR acknowledging with 0: the dump ended
    Interrupted, // the kernel marked a message NLM_F_DUMP_INTR: addresses changed during the dump, which must restart
    Failed,      // a malformed message, an NLMSG_ERROR with an error, or NLMSG_OVERRUN: nothing of the dump holds
};

// Reads one datagram of route netlink messages, those of `sequence` (0 for the kernel's notifications) and no other:
// each RTM_NEWADDR and RTM_DELADDR into `out` from `count` on (those past its size are read and left out), every other
// type skipped. A message whose length leaves its header or the datagram, an address message shorter than its
// ifaddrmsg, or an attribute that leaves its message fails the walk.
[[nodiscard]] NetlinkWalk netlink_addresses(cont::ConstSpan<u8> datagram, u32 sequence, cont::Span<NetlinkAddress> out,
                                            usize& count) noexcept;

} // namespace crd::net
