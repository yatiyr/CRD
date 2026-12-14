#pragma once

// crd-net -- the datagrams one receive slot holds (private to crd-net's sources): IoLoop's and TurnServerHost's split
// of a coalescing socket's train (UdpOptions::coalesce_receive) into the datagrams the host joined.

#include <crd/net/udp.hpp>

namespace crd::net::detail
{
// Hands `each` every datagram `slot` holds, in place: a train's each as its own (segment 0), or the slot's one
// datagram. One longer than `slot_bytes` is cut to it and marked truncated, as a slot of that size would have made
// it, and a truncated slot's cut last datagram is truncated (a shorter datagram only ever ends a train).
template <typename Each> void split_train(const ReceivedDatagram& slot, usize slot_bytes, const Each& each) noexcept
{
    const usize segment = (slot.segment != 0U) ? slot.segment : slot.size;
    usize at = 0U;
    do
    {
        const usize size = (slot.size - at < segment) ? slot.size - at : segment;
        ReceivedDatagram one = slot;
        one.storage = slot.storage.subspan(at, size);
        one.size = (size < slot_bytes) ? size : slot_bytes;
        one.truncated = size > slot_bytes || (slot.truncated && (slot.segment == 0U || size < segment));
        one.segment = 0U;
        each(one);
        at += segment;
    } while (at < slot.size);
}
} // namespace crd::net::detail
