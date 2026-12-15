#pragma once

// A SocketPoller of scripted sockets (NET-REACH; docs/design/network-foundation.md#turn-host), NET-SIM's stand-in
// under TurnServerHost's cases and crd-fuzz-net-turn-host: no kernel, and every refusal a host makes on the script's
// say (a port taken or kept, a socket the host will not open, a send it cannot take now or refuses for good, a receive
// that fails, a datagram longer than its slot, a DF switch refused), and trains joined as UDP GRO joins them where the
// script offers coalescing. Its stream listeners and connections are scripted too: connections waiting and accepts the
// host refuses, reads cut anywhere, the peer's end and its reset, and writes taken in part, left Busy, taking nothing
// or refused for good. What a connection's socket takes is split back into TURN's messages (turn_frame), each one
// whole and padded with zeros, for the caller to drain. It keeps SocketPoller's contract: readiness is level-triggered,
// each ready socket is reported once a wait, a stream for its interests (the peer's end, read or not, while it asks to
// read, as a host's socket keeps reporting it) and an error as every interest it holds. What the host does against
// that contract (a slot opened twice or closed while free, a read or a send on a closed socket, a call on a stream
// after a write refused for good, a message cut or never whole on a stream, a FIN the peer's end did not prompt, room
// asked for with no write blocked) is counted in `faults`, `misframed`, `unprompted_fins` and `writes_unblocked`, and
// a stream or listener the last two waits reported unchanged and still unchanged is named by spinning(). No test
// framework: the fuzz target takes it too.

#include <crd/containers/fixed_array.hpp>
#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/socket_poller.hpp>
#include <crd/net/turn.hpp>

#include <algorithm>
#include <cstring>

namespace crd::net::testing
{

inline constexpr usize kScriptedBytes = 2048U; // the longest datagram a scripted socket holds
inline constexpr u32 kScriptedSlots = 16U;
inline constexpr usize kScriptedQueue = 8U; // datagrams waiting on one socket at once
inline constexpr usize kScriptedSent = 256U;
inline constexpr u32 kScriptedStreams = 4U;            // stream slots
inline constexpr u32 kScriptedListeners = 2U;          // stream listeners
inline constexpr usize kScriptedStreamBytes = 4096U;   // bytes waiting for the host to read, and its longest message
inline constexpr usize kScriptedMessages = 128U;       // messages the streams took, waiting for the caller
inline constexpr usize kScriptedUnlimited = ~usize{0}; // a stream's write room without a bound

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

// A whole message a stream's socket took, padding and all.
struct ScriptedMessage
{
    u32 slot = 0U;
    Endpoint peer;
    u8 bytes[kScriptedStreamBytes] = {};
    usize size = 0U;
};

class ScriptedStream final : public StreamSocket
{
public:
    [[nodiscard]] Endpoint local_endpoint() const noexcept override { return local; }
    [[nodiscard]] Endpoint peer_endpoint() const noexcept override { return peer; }
    [[nodiscard]] StreamResult read(cont::Span<u8> out) noexcept override;
    [[nodiscard]] StreamResult write(cont::ConstSpan<u8> bytes) noexcept override;
    // The host never half-closes, and waits through the poller alone.
    [[nodiscard]] SocketError shutdown_send() noexcept override;
    [[nodiscard]] u8 wait(u8 /*interests*/, u64 /*timeout_ns*/) noexcept override;

    // Whether the next wait reports it, and as what: bytes or the peer's end while it asks to read, room while it asks
    // to write, and an error as every interest it holds (SocketPoller's rule on every host); nothing while paused.
    [[nodiscard]] bool reported() const noexcept { return open && ready() != 0U; }
    [[nodiscard]] u8 ready() const noexcept
    {
        if (error != SocketError::None)
        {
            return interests;
        }
        const bool readable = inbound_size != 0U || ended;
        return static_cast<u8>((((interests & kStreamReadable) != 0U && readable) ? kStreamReadable : 0U) |
                               (((interests & kStreamWritable) != 0U && room != 0U) ? kStreamWritable : 0U));
    }
    // Queues the peer's bytes for the host to read, as many as fit and none after its end; how many did.
    usize deliver(cont::ConstSpan<u8> bytes) noexcept
    {
        if (ended)
        {
            return 0U;
        }
        const usize fit =
            (bytes.size() < kScriptedStreamBytes - inbound_size) ? bytes.size() : kScriptedStreamBytes - inbound_size;
        if (fit != 0U)
        {
            std::memcpy(inbound + inbound_size, bytes.data(), fit);
        }
        inbound_size += fit;
        return fit;
    }

    Endpoint local;
    Endpoint peer;
    bool open = false;
    u8 interests = 0U;
    u8 inbound[kScriptedStreamBytes] = {};
    usize inbound_size = 0U;
    usize read_limit = 0U;                 // the most bytes a read moves; 0 for any
    bool ended = false;                    // the peer's FIN follows its bytes
    bool ends_with_bytes = false;          // the read that takes its last bytes reports the end too
    bool end_read = false;                 // a read reported it
    SocketError error = SocketError::None; // a reset: every read and write reports it from now on
    usize room = kScriptedUnlimited;       // bytes writes take before they meet Busy
    bool takes_nothing = false;            // a write without room takes nothing and reports no error (Busy otherwise)
    bool refuse_write = false;             // the next write is refused for good (Failed)
    bool refused = false;                  // a write was: any later call on it is a fault
    bool short_write = false;              // the last write took less than it was handed: the host's write is blocked
    u8 frame[kScriptedStreamBytes] = {};   // what was taken of the message under way
    usize frame_size = 0U;
    u64 generation = 0U; // connections this slot held
    u64 written = 0U;    // bytes its writes took
    ScriptedPoller* owner = nullptr;

    // What a report of it rests on: the same state reported again, the host having had a turn between, is a spin.
    struct State
    {
        u64 generation = 0U;
        u64 written = 0U;
        usize inbound_size = 0U;
        usize room = 0U;
        SocketError error = SocketError::None;
        u8 interests = 0U;
        bool ended = false;
        bool end_read = false;
        bool refused = false;
        bool operator==(const State&) const = default;
    };
    [[nodiscard]] State state() const noexcept
    {
        return State{generation, written, inbound_size, room, error, interests, ended, end_read, refused};
    }
    State last_reported;    // as the last wait that reported it saw it
    u64 reported_wait = 0U; // that wait (ScriptedPoller::waits), 0 for none since it was accepted
    bool repeated = false;  // the wait before it reported it too, just so

private:
    // Takes the whole messages off the front of `frame`, each to the owner's `messages`.
    void split() noexcept;
};

// A stream listener: the connections waiting for it, and what the next accepts meet before them.
struct ScriptedListener
{
    [[nodiscard]] bool reported() const noexcept
    {
        return open && (interests & kStreamReadable) != 0U && (!waiting.empty() || !errors.empty());
    }

    Endpoint local;
    bool open = false;
    u8 interests = 0U;
    cont::FixedArray<Endpoint, 8> waiting;   // the peers of connections waiting, oldest first
    cont::FixedArray<SocketError, 4> errors; // the host's refusals (a descriptor short) for the next accepts
    u64 taken = 0U;                          // accepts that took a connection or a refusal

    // What a report of it rests on, as ScriptedStream's.
    struct State
    {
        usize waiting = 0U;
        usize errors = 0U;
        u64 taken = 0U;
        u8 interests = 0U;
        bool operator==(const State&) const = default;
    };
    [[nodiscard]] State state() const noexcept { return State{waiting.size(), errors.size(), taken, interests}; }
    State last_reported;
    u64 reported_wait = 0U;
    bool repeated = false;
};

// Told of each close the host asks for, before its stream ends: what a caller checks at that moment.
class ScriptedCloseWatch
{
public:
    virtual ~ScriptedCloseWatch() = default;
    virtual void closing(u32 slot, bool reset) noexcept = 0;
};

class ScriptedPoller final : public SocketPoller
{
public:
    using SocketPoller::wait;

    // Slots from `first_relay` on are relays': their opens, refusals and sends are counted apart.
    explicit ScriptedPoller(u32 first_relay_ = 1U) noexcept : first_relay(first_relay_)
    {
        for (ScriptedSocket& socket : sockets)
        {
            socket.owner = this;
        }
        for (ScriptedStream& stream : streams)
        {
            stream.owner = this;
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

    [[nodiscard]] bool listen(u32 index, const TcpListenOptions& options, Endpoint& bound,
                              SocketError& error) noexcept override
    {
        if (index >= kScriptedListeners || listeners[index].open)
        {
            ++faults;
            error = SocketError::Failed;
            return false;
        }
        ScriptedListener& listener = listeners[index];
        listener.local = options.bind;
        listener.local.port = (options.bind.port != 0U) ? options.bind.port : static_cast<u16>(40000U + index);
        listener.open = true;
        listener.interests = kStreamReadable;
        listener.waiting.clear();
        listener.errors.clear();
        listener.reported_wait = 0U;
        bound = listener.local;
        error = SocketError::None;
        return true;
    }

    void unlisten(u32 index) noexcept override
    {
        if (index >= kScriptedListeners || !listeners[index].open)
        {
            ++faults;
            return;
        }
        listeners[index].open = false;
    }

    [[nodiscard]] StreamSocket* accept(u32 listener, u32 slot, SocketError& error) noexcept override
    {
        if (listener >= kScriptedListeners || !listeners[listener].open || slot >= kScriptedStreams ||
            streams[slot].open)
        {
            ++faults;
            error = SocketError::Failed;
            return nullptr;
        }
        ScriptedListener& from = listeners[listener];
        if (!from.errors.empty())
        {
            error = from.errors[0];
            for (usize index = 1U; index < from.errors.size(); ++index)
            {
                from.errors[index - 1U] = from.errors[index];
            }
            from.errors.pop_back();
            ++from.taken;
            ++accept_errors;
            return nullptr;
        }
        if (from.waiting.empty())
        {
            error = SocketError::Busy;
            return nullptr;
        }
        ScriptedStream& stream = streams[slot];
        stream.local = from.local;
        stream.peer = from.waiting[0];
        for (usize index = 1U; index < from.waiting.size(); ++index)
        {
            from.waiting[index - 1U] = from.waiting[index];
        }
        from.waiting.pop_back();
        ++from.taken;
        stream.open = true;
        stream.interests = kStreamReadable;
        stream.inbound_size = 0U;
        stream.read_limit = 0U;
        stream.ended = false;
        stream.end_read = false;
        stream.ends_with_bytes = false;
        stream.error = SocketError::None;
        stream.room = kScriptedUnlimited;
        stream.takes_nothing = false;
        stream.refuse_write = false;
        stream.refused = false;
        stream.short_write = false;
        stream.frame_size = 0U;
        stream.reported_wait = 0U;
        ++stream.generation;
        ++accepts[slot];
        error = SocketError::None;
        return &stream;
    }

    // A report of `socket` (a stream or a listener) by the wait now ending.
    template <typename Socket> void seen(Socket& socket) noexcept
    {
        socket.repeated = socket.reported_wait + 1U == waits && socket.state() == socket.last_reported;
        socket.reported_wait = waits;
        socket.last_reported = socket.state();
    }
    template <typename Socket> [[nodiscard]] bool spins(const Socket& socket) const noexcept
    {
        return socket.reported() && socket.reported_wait == waits && socket.repeated &&
               socket.state() == socket.last_reported;
    }

    void interest(SocketKind kind, u32 index, u8 interests) noexcept override
    {
        if (kind == SocketKind::Stream && index < kScriptedStreams && streams[index].open)
        {
            // SocketPoller's contract: room is asked for only while a write is blocked.
            writes_unblocked += ((interests & kStreamWritable) != 0U && !streams[index].short_write) ? 1U : 0U;
            streams[index].interests = interests;
            return;
        }
        if (kind == SocketKind::Listener && index < kScriptedListeners && listeners[index].open)
        {
            listeners[index].interests = interests;
            return;
        }
        ++faults;
    }

    void close_stream(u32 slot, bool reset) noexcept override
    {
        if (slot >= kScriptedStreams || !streams[slot].open)
        {
            ++faults;
            return;
        }
        if (close_watch != nullptr)
        {
            close_watch->closing(slot, reset);
        }
        ScriptedStream& stream = streams[slot];
        if (!reset)
        {
            // A FIN ends the stream where a message ends, and only once the peer's end was read or the host goes.
            misframed += (stream.frame_size != 0U) ? 1U : 0U;
            unprompted_fins += (!stream.end_read && !releasing) ? 1U : 0U;
        }
        (reset ? resets[slot] : fins[slot]) += 1U;
        stream.open = false;
        stream.inbound_size = 0U;
    }

    [[nodiscard]] usize wait(cont::Span<SocketReady> out, u64 /*timeout_ns*/) noexcept override
    {
        usize count = 0U;
        for (u32 slot = 0U; slot < kScriptedSlots && count < out.size(); ++slot)
        {
            if (sockets[slot].readable())
            {
                out[count++] = SocketReady{slot, kStreamReadable, SocketKind::Datagram};
            }
        }
        ++waits;
        for (u32 slot = 0U; slot < kScriptedStreams && count < out.size(); ++slot)
        {
            ScriptedStream& stream = streams[slot];
            if (stream.reported())
            {
                out[count++] = SocketReady{slot, stream.ready(), SocketKind::Stream};
                seen(stream);
            }
        }
        for (u32 index = 0U; index < kScriptedListeners && count < out.size(); ++index)
        {
            ScriptedListener& listener = listeners[index];
            if (listener.reported())
            {
                out[count++] = SocketReady{index, kStreamReadable, SocketKind::Listener};
                seen(listener);
            }
        }
        return count;
    }

    // The streams and listeners the last two waits reported just as they are now: a host that sleeps with one, its
    // turn after the first report having changed nothing, wakes at once, again and again, until its peer changes it
    // (a spin).
    [[nodiscard]] u32 spinning() const noexcept
    {
        u32 found = 0U;
        for (const ScriptedStream& stream : streams)
        {
            found += spins(stream) ? 1U : 0U;
        }
        for (const ScriptedListener& listener : listeners)
        {
            found += spins(listener) ? 1U : 0U;
        }
        return found;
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

    ScriptedStream streams[kScriptedStreams];
    ScriptedListener listeners[kScriptedListeners];
    u64 waits = 0U;                                                // joint waits so far
    cont::FixedArray<ScriptedMessage, kScriptedMessages> messages; // what the streams took, the caller's to drain
    bool releasing = false; // the host is going: a FIN needs no peer's end before it
    ScriptedCloseWatch* close_watch = nullptr;
    u64 accepts[kScriptedStreams] = {};
    u64 fins[kScriptedStreams] = {};   // connections closed with a FIN
    u64 resets[kScriptedStreams] = {}; // and with a reset
    u64 accept_errors = 0U;            // accepts refused for a reason of the host's
    u64 stream_taken = 0U;             // bytes the streams took
    u64 messages_lost = 0U;            // whole messages `messages` had no room for (the caller drains it too late)
    u64 misframed = 0U;                // a message cut by a FIN, Invalid, unpadded or longer than kScriptedStreamBytes
    u64 unprompted_fins = 0U;          // a FIN before the peer's end was read, the host not going
    u64 writes_unblocked = 0U;         // a stream asked to report room while its last write had taken all it was handed
};

inline StreamResult ScriptedStream::read(cont::Span<u8> out) noexcept
{
    StreamResult result;
    if (!open || refused)
    {
        ++owner->faults;
        result.error = SocketError::Closed;
        return result;
    }
    if (error != SocketError::None)
    {
        result.error = error;
        return result;
    }
    usize count = (out.size() < inbound_size) ? out.size() : inbound_size;
    count = (read_limit != 0U && read_limit < count) ? read_limit : count;
    if (count == 0U)
    {
        if (ended && !out.empty())
        {
            end_read = true;
            result.ended = true;
        }
        else if (!out.empty())
        {
            result.error = SocketError::Busy;
        }
        return result;
    }
    std::memcpy(out.data(), inbound, count);
    std::memmove(inbound, inbound + count, inbound_size - count);
    inbound_size -= count;
    result.bytes = count;
    if (inbound_size == 0U && ended && ends_with_bytes)
    {
        end_read = true;
        result.ended = true; // StreamResult allows it: a stream that knows its end with its last bytes
    }
    return result;
}

inline StreamResult ScriptedStream::write(cont::ConstSpan<u8> bytes) noexcept
{
    StreamResult result;
    if (!open || refused)
    {
        ++owner->faults;
        result.error = SocketError::Closed;
        return result;
    }
    if (error != SocketError::None)
    {
        result.error = error;
        return result;
    }
    if (refuse_write)
    {
        refuse_write = false;
        refused = true;
        result.error = SocketError::Failed;
        return result;
    }
    const usize count = (bytes.size() < room) ? bytes.size() : room;
    short_write = count < bytes.size();
    if (count == 0U)
    {
        result.error = (takes_nothing || bytes.empty()) ? SocketError::None : SocketError::Busy;
        return result;
    }
    room -= (room != kScriptedUnlimited) ? count : 0U;
    written += count;
    owner->stream_taken += count;
    usize at = 0U;
    while (at < count)
    {
        const usize space = kScriptedStreamBytes - frame_size;
        if (space == 0U)
        {
            ++owner->misframed; // longer than any message the host writes
            frame_size = 0U;
            continue;
        }
        const usize part = (count - at < space) ? count - at : space;
        std::memcpy(frame + frame_size, bytes.data() + at, part);
        frame_size += part;
        at += part;
        split();
    }
    result.bytes = count;
    return result;
}

inline SocketError ScriptedStream::shutdown_send() noexcept
{
    ++owner->faults;
    return SocketError::None;
}

inline u8 ScriptedStream::wait(u8 /*interests*/, u64 /*timeout_ns*/) noexcept
{
    ++owner->faults;
    return 0U;
}

inline void ScriptedStream::split() noexcept
{
    while (frame_size != 0U)
    {
        const TurnFrame next = turn_frame(cont::ConstSpan<u8>(frame, frame_size));
        if (next.kind == TurnFrameKind::Invalid)
        {
            ++owner->misframed;
            frame_size = 0U;
            return;
        }
        if (next.kind == TurnFrameKind::Partial)
        {
            return;
        }
        // ChannelData's padding (section 12.5) is zeros; a STUN message has none.
        const usize length =
            (next.kind == TurnFrameKind::ChannelData) ? 4U + ((usize{frame[2]} << 8U) | frame[3]) : next.bytes;
        for (usize index = length; index < next.bytes; ++index)
        {
            owner->misframed += (frame[index] != 0U) ? 1U : 0U;
        }
        if (owner->messages.full())
        {
            ++owner->messages_lost;
        }
        else
        {
            ScriptedMessage& message = owner->messages.emplace_back();
            message.slot = static_cast<u32>(this - owner->streams);
            message.peer = peer;
            std::memcpy(message.bytes, frame, next.bytes);
            message.size = next.bytes;
        }
        std::memmove(frame, frame + next.bytes, frame_size - next.bytes);
        frame_size -= next.bytes;
    }
}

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
