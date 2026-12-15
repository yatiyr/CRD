#pragma once

// A DatagramPoller of scripted sockets (NET-REACH; docs/design/network-foundation.md#turn-host), NET-SIM's stand-in
// under TurnServerHost's cases and crd-fuzz-net-turn-host: no kernel, and every refusal a host makes on the script's
// say (a port taken or kept, a socket the host will not open, a send it cannot take now or refuses for good, a receive
// that fails, a datagram longer than its slot, a DF switch refused), and trains joined as UDP GRO joins them where the
// script offers coalescing. It keeps DatagramPoller's contract: readiness is
// level-triggered and each readable slot is reported once a wait. What the host does against that contract (a slot
// opened twice or closed while free, a read or a send on a closed socket) is counted in `faults`. No test framework:
// the fuzz target takes it too.

#include <crd/containers/fixed_array.hpp>
#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/socket_poller.hpp>

#include <algorithm>
#include <cstring>

namespace crd::net::testing
{

inline constexpr usize kScriptedBytes = 2048U; // the longest datagram a scripted socket holds
inline constexpr u32 kScriptedSlots = 16U;
inline constexpr usize kScriptedQueue = 8U; // datagrams waiting on one socket at once
inline constexpr usize kScriptedSent = 256U;

// A datagram for a socket to read: a peer's, or with icmp_type set the host's report of an ICMP error a datagram sent
// to `peer` met.
struct ScriptedDatagram
{
    Endpoint peer;
    u8 bytes[kScriptedBytes] = {};
    usize size = 0U;
    Ecn ecn = Ecn::NotEct;
    u8 icmp_type = 0U;
    u8 icmp_code = 0U;
    u32 too_big = 0U;
};

// A datagram a socket took, with its DF as the socket's was then.
struct ScriptedSend
{
    u32 slot = 0U;
    Endpoint peer;
    u8 bytes[kScriptedBytes] = {};
    usize size = 0U;
    Ecn ecn = Ecn::NotEct;
    bool dont_fragment = false;
    bool kept_dont_fragment = false; // the socket's last switch, to allow fragmentation, was refused
};

class ScriptedPoller;

class ScriptedSocket final : public DatagramSocket
{
public:
    [[nodiscard]] Endpoint local_endpoint() const noexcept override { return local; }
    [[nodiscard]] bool is_open() const noexcept override { return open; }
    [[nodiscard]] BatchResult receive(cont::Span<ReceivedDatagram> slots) noexcept override;
    [[nodiscard]] BatchResult send(cont::ConstSpan<OutgoingDatagram> datagrams) noexcept override;
    [[nodiscard]] bool wait_readable(u64 /*timeout_ns*/) noexcept override { return readable(); }
    [[nodiscard]] bool forbid_fragments(bool forbid) noexcept override;
    [[nodiscard]] SocketFeatures features() const noexcept override
    {
        SocketFeatures features;
        features.coalesced_receive = coalesces;
        return features;
    }

    [[nodiscard]] bool readable() const noexcept { return open && (!inbound.empty() || fail_receive); }
    // Queues a datagram for the socket to read; false when its queue is full.
    bool deliver(const ScriptedDatagram& datagram) noexcept
    {
        if (inbound.full())
        {
            return false;
        }
        inbound.push_back(datagram);
        return true;
    }

    Endpoint local;
    bool open = false;
    bool dont_fragment = true;       // as a socket opens (SocketFeatures::dont_fragment)
    bool switches = true;            // forbid_fragments() changes DF
    bool kept_dont_fragment = false; // the last switch asked, to allow fragmentation, was refused
    u32 busy_after = ~u32{0};        // datagrams taken before every send meets Busy
    u32 refuse = 0U;                 // the next sends refused for good (Failed), one a call
    bool fail_receive = false;       // the next receive fails, reading nothing
    bool coalesces = false;          // it opened asked to coalesce where the script offers it (ScriptedPoller)
    cont::FixedArray<ScriptedDatagram, kScriptedQueue> inbound;
    ScriptedPoller* owner = nullptr;

private:
    // How many queued datagrams from `first` on one slot of `capacity` bytes takes: a coalescing socket joins a run
    // from one peer with one codepoint, each as long as the first but the last, which may be shorter, up to
    // kMaxTrainDatagrams and the slot's bytes (UDP GRO); a report, an empty datagram or one the slot cuts goes alone.
    [[nodiscard]] usize train(usize first, usize capacity) const noexcept
    {
        const ScriptedDatagram& head = inbound[first];
        usize count = 1U;
        if (!coalesces || head.icmp_type != 0U || head.size == 0U || head.size > capacity)
        {
            return count;
        }
        usize bytes = head.size;
        while (first + count < inbound.size() && count < kMaxTrainDatagrams)
        {
            const ScriptedDatagram& next = inbound[first + count];
            if (next.icmp_type != 0U || next.size == 0U || next.size > head.size || next.peer != head.peer ||
                next.ecn != head.ecn || bytes + next.size > capacity)
            {
                break;
            }
            bytes += next.size;
            ++count;
            if (next.size < head.size)
            {
                break; // a shorter datagram ends the train
            }
        }
        return count;
    }
};

class ScriptedPoller final : public DatagramPoller
{
public:
    // Slots from `first_relay` on are relays': their opens, refusals and sends are counted apart.
    explicit ScriptedPoller(u32 first_relay_ = 1U) noexcept : first_relay(first_relay_)
    {
        for (ScriptedSocket& socket : sockets)
        {
            socket.owner = this;
        }
    }

    [[nodiscard]] DatagramSocket* open(u32 slot, const UdpOptions& options, SocketError& error) noexcept override
    {
        const bool relay = slot >= first_relay;
        ++(relay ? relay_attempts : other_attempts);
        if (slot >= kScriptedSlots)
        {
            error = SocketError::Resources;
            return nullptr;
        }
        ScriptedSocket& socket = sockets[slot];
        if (socket.open)
        {
            ++faults;
            error = SocketError::Failed;
            return nullptr;
        }
        error = SocketError::None;
        if (!refusals.empty())
        {
            error = refusals[0];
            for (usize index = 1U; index < refusals.size(); ++index)
            {
                refusals[index - 1U] = refusals[index];
            }
            refusals.pop_back();
        }
        else if (options.bind.port != 0U && holds(options.bind))
        {
            error = SocketError::AddressInUse;
        }
        if (error != SocketError::None)
        {
            const bool held = error == SocketError::AddressInUse || error == SocketError::Permission;
            relay_taken += (relay && held) ? 1U : 0U;
            return nullptr;
        }
        socket.local = options.bind;
        socket.local.port = (options.bind.port != 0U) ? options.bind.port : static_cast<u16>(30000U + slot);
        socket.open = true;
        socket.dont_fragment = true;
        socket.switches = switches;
        socket.kept_dont_fragment = false;
        socket.busy_after = ~u32{0};
        socket.refuse = 0U;
        socket.fail_receive = false;
        socket.coalesces = options.coalesce_receive && coalesces;
        socket.inbound.clear();
        relays_opened += relay ? 1U : 0U;
        return &socket;
    }

    [[nodiscard]] DatagramSocket* socket(u32 slot) noexcept override
    {
        return (slot < kScriptedSlots && sockets[slot].open) ? &sockets[slot] : nullptr;
    }

    [[nodiscard]] BatchResult receive(u32 slot, cont::Span<ReceivedDatagram> slots) noexcept override
    {
        if (slot >= kScriptedSlots || !sockets[slot].open)
        {
            ++faults;
            BatchResult result;
            result.error = SocketError::Closed;
            return result;
        }
        return sockets[slot].receive(slots);
    }

    void close(u32 slot) noexcept override
    {
        if (slot >= kScriptedSlots || !sockets[slot].open)
        {
            ++faults;
            return;
        }
        sockets[slot].open = false;
        sockets[slot].inbound.clear();
        relays_closed += (slot >= first_relay) ? 1U : 0U;
    }

    [[nodiscard]] usize wait(cont::Span<u32> out, u64 /*timeout_ns*/) noexcept override
    {
        usize count = 0U;
        for (u32 slot = 0U; slot < kScriptedSlots && count < out.size(); ++slot)
        {
            if (sockets[slot].readable())
            {
                out[count++] = slot;
            }
        }
        return count;
    }

    // Whether an open socket is bound to `endpoint`.
    [[nodiscard]] bool holds(const Endpoint& endpoint) const noexcept
    {
        return std::ranges::any_of(sockets, [&](const ScriptedSocket& socket)
                                   { return socket.open && socket.local == endpoint; });
    }

    [[nodiscard]] u32 open_count(u32 from = 0U) const noexcept
    {
        u32 count = 0U;
        for (u32 slot = from; slot < kScriptedSlots; ++slot)
        {
            count += sockets[slot].open ? 1U : 0U;
        }
        return count;
    }

    ScriptedSocket sockets[kScriptedSlots];
    u32 first_relay = 1U;
    bool switches = true;   // what each socket opened from now on answers forbid_fragments()
    bool coalesces = false; // each socket opened from now on that asks to coalesce does (coalesced_receive)
    // The host's datagram slot: a datagram longer than it that a train slot holds whole is one the host must cut, and
    // counts in read_truncated as one a slot of that size cut; 0 for none.
    usize datagram_bytes = 0U;
    // The next opens' outcomes, in order, whatever their ports; once empty a port an open socket holds meets
    // AddressInUse and any other opens.
    cont::FixedArray<SocketError, 16> refusals;
    cont::FixedArray<ScriptedSend, kScriptedSent> sent; // what the sockets took, the caller's to drain

    u64 faults = 0U;
    u64 relay_attempts = 0U;
    u64 other_attempts = 0U;
    u64 relays_opened = 0U;
    u64 relays_closed = 0U;
    u64 relay_taken = 0U;    // relay opens refused with AddressInUse or Permission
    u64 read = 0U;           // datagrams and reports receive() handed the host, each of a train's counted
    u64 read_truncated = 0U; // of them, cut to their slot or longer than datagram_bytes
    u64 trains_read = 0U;    // slots that held two datagrams or more
    u64 failed_receives = 0U;
    u64 taken = 0U;         // datagrams the sockets took
    u64 refused = 0U;       // datagrams a send refused for good
    u64 busy_dropped = 0U;  // datagrams a send left untaken with Busy
    u64 df_refused = 0U;    // switches to DF a socket refused
    u64 allow_refused = 0U; // switches to fragmentation a socket refused
};

inline BatchResult ScriptedSocket::receive(cont::Span<ReceivedDatagram> slots) noexcept
{
    BatchResult result;
    if (!open)
    {
        ++owner->faults;
        result.error = SocketError::Closed;
        return result;
    }
    if (fail_receive)
    {
        fail_receive = false;
        ++owner->failed_receives;
        result.error = SocketError::Failed;
        return result;
    }
    usize taken = 0U;
    while (result.count < slots.size() && taken < inbound.size())
    {
        ReceivedDatagram& slot = slots[result.count++];
        const ScriptedDatagram& head = inbound[taken];
        const usize joined = train(taken, slot.storage.size());
        slot.truncated = head.size > slot.storage.size();
        slot.size = 0U;
        for (usize index = taken; index < taken + joined; ++index)
        {
            const ScriptedDatagram& datagram = inbound[index];
            const usize size = slot.truncated ? slot.storage.size() : datagram.size;
            if (size != 0U)
            {
                std::memcpy(slot.storage.data() + slot.size, datagram.bytes, size);
            }
            slot.size += size;
            const bool long_one = owner->datagram_bytes != 0U && datagram.size > owner->datagram_bytes;
            owner->read_truncated += (slot.truncated || long_one) ? 1U : 0U;
        }
        slot.peer = head.peer;
        slot.ecn = head.ecn;
        slot.icmp_type = head.icmp_type;
        slot.icmp_code = head.icmp_code;
        slot.too_big = head.too_big;
        slot.segment = (joined > 1U) ? static_cast<u32>(head.size) : 0U;
        owner->trains_read += (joined > 1U) ? 1U : 0U;
        owner->read += joined;
        taken += joined;
    }
    for (usize index = taken; index < inbound.size(); ++index)
    {
        inbound[index - taken] = inbound[index];
    }
    for (usize index = 0U; index < taken; ++index)
    {
        inbound.pop_back();
    }
    return result;
}

inline BatchResult ScriptedSocket::send(cont::ConstSpan<OutgoingDatagram> datagrams) noexcept
{
    BatchResult result;
    if (!open)
    {
        ++owner->faults;
        result.error = SocketError::Closed;
        return result;
    }
    for (const OutgoingDatagram& datagram : datagrams)
    {
        if (refuse != 0U)
        {
            --refuse;
            ++owner->refused;
            result.error = SocketError::Failed;
            return result;
        }
        if (busy_after == 0U || owner->sent.full() || datagram.bytes.size() > kScriptedBytes)
        {
            owner->busy_dropped += datagrams.size() - result.count;
            result.error = SocketError::Busy;
            return result;
        }
        busy_after -= (busy_after != ~u32{0}) ? 1U : 0U;
        ScriptedSend taken_one;
        taken_one.slot = static_cast<u32>(this - owner->sockets);
        taken_one.peer = datagram.peer;
        taken_one.size = datagram.bytes.size();
        if (taken_one.size != 0U)
        {
            std::memcpy(taken_one.bytes, datagram.bytes.data(), taken_one.size);
        }
        taken_one.ecn = datagram.ecn;
        taken_one.dont_fragment = dont_fragment;
        taken_one.kept_dont_fragment = kept_dont_fragment;
        owner->sent.push_back(taken_one);
        ++owner->taken;
        ++result.count;
    }
    return result;
}

inline bool ScriptedSocket::forbid_fragments(bool forbid) noexcept
{
    if (!switches)
    {
        if (forbid != dont_fragment)
        {
            ++(forbid ? owner->df_refused : owner->allow_refused);
        }
        kept_dont_fragment = kept_dont_fragment || (!forbid && dont_fragment);
        return false;
    }
    dont_fragment = forbid;
    kept_dont_fragment = false;
    return true;
}

} // namespace crd::net::testing
