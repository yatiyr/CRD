// crd-fuzz-net-quic-stream-set: a QUIC connection's streams in crd-net (4.2a;
// docs/design/network-foundation.md#quic-stream-set) under the bounded fuzz harness (REPO.DEV.9;
// docs/design/test-instruments.md).
//
// Input: limits for the two ends (stream slots, windows), then operations, each an operation byte and the parameter
// bytes it reads (0 past the end), on a client's and a server's stream sets: opens, writes with and without a FIN,
// reads, resets (reliable ones too), STOP_SENDING, urgencies and polls by either application; path slots opened and
// stopped and streams pinned to their path IDs and unpinned (S78); packets taken from either end into a bounded
// flight, for a path slot that carries data or only what is pinned to it, delivered in any order and any number of
// times, acknowledged or declared lost; and any frame bytes injected into either end as if from its peer.
//
// Oracles. has_frame() is exact on every route: next_frame() gives a frame exactly when it said so, so a connection
// never spins on work it cannot do; has_unsent() holds wherever data is ready or a STREAM frame comes, and
// writer_waiting() on a stream's route after a write that took less than it was given. A stream's data
// goes only on the route its pin allows (its own slot; any slot carrying data once unpinned or its path stopped), and a
// route carrying no data gets nothing else; pin() refuses exactly the path IDs open in no slot, and a stream is pinned
// exactly as the model says. Every frame given fits its room, is what write_quic_frame writes and reads back. Frames an
// end wrote never make its peer close (unless that peer was given injected frames), every byte read is the byte its
// writer wrote at that offset, the receiver never counts more than the sender sent, open streams stay within the slots,
// and nothing allocates after init(). A stream's send limit changes only in its writer's write() or send_room(), by one
// doubling at most, up to send_max_bytes (send_bytes without one), and neither its bytes owed nor the room it reports
// pass it.
#include <crd/containers/wire_bytes.hpp>
#include <crd/fuzz/harness.hpp>
#include <crd/net/quic_stream_set.hpp>

#include <new>

namespace
{
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::containers::WireReader;
using crd::crypto::QuicSide;
using namespace crd::net;

constexpr usize kRoom = 1200U;
constexpr usize kRecords = 48U;
constexpr usize kFlight = 16U;
constexpr u64 kIds = 64U; // per type: the stream indices the oracle follows
constexpr u64 kRttNs = 20000000U;

struct Input
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool more() const { return at < size; }
    u8 byte() { return (at < size) ? data[at++] : u8{0}; }
};

u8 pattern(usize writer, u64 id, u64 offset)
{
    return static_cast<u8>((offset * 29U) + (id * 13U) + (writer * 101U) + (offset >> 9U));
}

struct Packet
{
    u8 bytes[kRoom] = {};
    usize size = 0U;
    QuicStreamRecord records[kRecords];
    usize count = 0U;
    usize from = 0U;
};

constexpr u8 kNoPin = static_cast<u8>(kQuicNoPath);

struct World
{
    World()
    {
        for (auto& side : pins)
        {
            for (auto& type : side)
            {
                for (u8& pin : type)
                {
                    pin = kNoPin;
                }
            }
        }
    }

    crd::fuzz::BudgetAllocator allocator;
    QuicStreamSet end[2];
    Packet flight[kFlight];
    usize in_flight = 0U;
    u64 written[2][4][kIds] = {}; // per writer, type and index: the bytes written
    u64 read[2][4][kIds] = {};    // per reader
    bool tainted[2] = {};         // given injected frames: may close
    bool closed[2] = {};
    u32 slots[2] = {};
    u64 now = 1000000000U;
    u8 pins[2][4][kIds] = {};            // per end, type and index: the path slot pinned to, kNoPin for none
    u64 path_ids[2][kQuicMaxPaths] = {}; // per end: each open slot's path ID
    u8 open[2] = {1U, 1U};               // per end: the open slots, a bit each (slot 0 holds path ID 0 from init())
    u32 send_limits[2][4][kIds] = {};    // per end, type and index: the send limit last seen, 0 for none
    u32 send_max[2] = {};                // per end: the send limit's ceiling
};

// The open slot holding `path_id` at `side`, kQuicNoPath for none.
usize slot_of(const World& w, usize side, u64 path_id)
{
    for (usize slot = 0U; slot < kQuicMaxPaths; ++slot)
    {
        if ((w.open[side] & (1U << slot)) != 0U && w.path_ids[side][slot] == path_id)
        {
            return slot;
        }
    }
    return kQuicNoPath;
}

// A stream ID of either initiator and kind among the indices the oracle follows.
u64 id_of(u8 pick)
{
    return (u64{static_cast<u8>(pick >> 2U) % kIds} << 2U) | (pick & 3U);
}

void take(World& w, usize from, usize room, const QuicStreamRoute& route)
{
    if (w.closed[from] || w.in_flight == kFlight)
    {
        return;
    }
    QuicStreamSet& set = w.end[from];
    const bool has = set.has_frame(route);
    const bool unsent = set.has_unsent(route);
    CRD_FUZZ_REQUIRE(set.ready_bytes(route, 1U) == 0U || unsent);
    Packet& packet = w.flight[w.in_flight];
    packet = Packet{};
    packet.from = from;
    QuicFrame frame;
    QuicStreamRecord record;
    bool first = true;
    while (packet.count < kRecords && set.next_frame(room - packet.size, w.now, kRttNs, frame, record, route))
    {
        first = false;
        // The route: a stream's data on its pinned slot or, unpinned, on a slot carrying data; nothing else there.
        CRD_FUZZ_REQUIRE(route.any || frame.kind == QuicFrameKind::Stream);
        CRD_FUZZ_REQUIRE(frame.kind != QuicFrameKind::Stream || unsent);
        if (frame.kind == QuicFrameKind::Stream && (frame.stream_id >> 2U) < kIds)
        {
            const u8 pin = w.pins[from][frame.stream_id & 3U][frame.stream_id >> 2U];
            CRD_FUZZ_REQUIRE((pin == kNoPin) ? route.any : pin == route.slot);
        }
        const usize bytes = write_quic_frame(frame, Span<u8>(packet.bytes + packet.size, room - packet.size));
        CRD_FUZZ_REQUIRE(bytes != 0U && bytes == quic_frame_bytes(frame));
        WireReader back(ConstSpan<u8>(packet.bytes + packet.size, bytes));
        QuicFrame reread;
        CRD_FUZZ_REQUIRE(read_quic_frame(back, reread) == QuicTransportError::NoError && back.done());
        CRD_FUZZ_REQUIRE(reread.kind == frame.kind && reread.stream_id == frame.stream_id);
        packet.size += bytes;
        packet.records[packet.count++] = record;
    }
    // With a whole packet's room, has_frame() promised exactly what came.
    CRD_FUZZ_REQUIRE(room < kRoom || has == !first);
    if (packet.count != 0U)
    {
        ++w.in_flight;
    }
}

void deliver(World& w, usize index)
{
    const Packet& packet = w.flight[index];
    const usize to = 1U - packet.from;
    if (w.closed[to])
    {
        return;
    }
    WireReader in(ConstSpan<u8>(packet.bytes, packet.size));
    while (!in.done())
    {
        QuicFrame frame;
        CRD_FUZZ_REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
        if (w.end[to].on_frame(frame) != QuicTransportError::NoError)
        {
            CRD_FUZZ_REQUIRE(w.tainted[to] || w.tainted[packet.from]);
            w.closed[to] = true;
            return;
        }
    }
}

void settle(World& w, Input& in, bool acked)
{
    if (w.in_flight == 0U)
    {
        return;
    }
    const usize index = in.byte() % w.in_flight;
    const Packet& packet = w.flight[index];
    if (!w.closed[packet.from])
    {
        for (usize at = 0U; at < packet.count; ++at)
        {
            if (acked)
            {
                w.end[packet.from].on_acked(packet.records[at]);
            }
            else
            {
                w.end[packet.from].on_lost(packet.records[at]);
            }
        }
    }
    w.flight[index] = w.flight[--w.in_flight];
}

// The set holds stream `id` of `side` pinned exactly as the model says (a stream it no longer holds is pinned nowhere).
void check_pin(const World& w, usize side, u64 id)
{
    const u8 pin = w.pins[side][id & 3U][id >> 2U];
    u64 path_id = 0U;
    const bool pinned = w.end[side].pinned(id, path_id);
    CRD_FUZZ_REQUIRE(!pinned || (pin != kNoPin && w.path_ids[side][pin] == path_id));
    CRD_FUZZ_REQUIRE(pinned || pin == kNoPin || w.end[side].send_state(id) == QuicSendState::None);
}

// Path slots and pins (S78): 0x1F opens a closed slot under a path ID no open slot holds, 0x2F stops an open one
// (unpinning its streams), 0x3F pins a stream to a path ID and 0x4F unpins one; bit 7 picks the end.
void path_op(World& w, Input& in, usize side, u8 op)
{
    QuicStreamSet& set = w.end[side];
    const u8 kind = static_cast<u8>((op >> 4U) & 7U);
    if (kind == 1U || kind == 2U)
    {
        const usize slot = in.byte() % kQuicMaxPaths;
        const u64 path_id = in.byte() % 8U;
        const bool open = (w.open[side] & (1U << slot)) != 0U;
        if (kind == 1U && !open && slot_of(w, side, path_id) == kQuicNoPath)
        {
            set.open_path(slot, path_id);
            w.path_ids[side][slot] = path_id;
            w.open[side] = static_cast<u8>(w.open[side] | (1U << slot));
        }
        else if (kind == 2U && open)
        {
            set.stop_path(slot);
            w.open[side] = static_cast<u8>(w.open[side] & ~(1U << slot));
            for (auto& type : w.pins[side])
            {
                for (u8& pin : type)
                {
                    pin = (pin == slot) ? kNoPin : pin;
                }
            }
            for (u64 id = 0U; id < 4U * kIds; ++id)
            {
                check_pin(w, side, id);
            }
        }
        return;
    }
    const u64 id = id_of(in.byte());
    u8& pin = w.pins[side][id & 3U][id >> 2U];
    if (kind == 3U)
    {
        const u64 path_id = in.byte() % 8U;
        const usize slot = slot_of(w, side, path_id);
        const QuicStreamError error = set.pin(id, path_id);
        CRD_FUZZ_REQUIRE(error != QuicStreamError::NoPath || slot == kQuicNoPath);
        CRD_FUZZ_REQUIRE(error != QuicStreamError::None || slot != kQuicNoPath);
        CRD_FUZZ_REQUIRE(error == QuicStreamError::None || error == QuicStreamError::NoPath ||
                         error == QuicStreamError::Unknown || error == QuicStreamError::Ended);
        pin = (error == QuicStreamError::None) ? static_cast<u8>(slot) : pin;
    }
    else if (kind == 4U && set.unpin(id) == QuicStreamError::None)
    {
        pin = kNoPin;
    }
    check_pin(w, side, id);
}

// A write, after asking for room first when `ask`: the stream written.
u64 write(World& w, Input& in, usize side, bool ask)
{
    const u64 id = id_of(in.byte());
    const usize length = in.byte() * 4U;
    const bool fin = (in.byte() & 1U) != 0U;
    u64& offset = w.written[side][id & 3U][id >> 2U];
    u8 chunk[1024];
    for (usize at = 0U; at < length; ++at)
    {
        chunk[at] = pattern(side, id, offset + at);
    }
    if (ask)
    {
        const usize room = w.end[side].send_room(id, length);
        CRD_FUZZ_REQUIRE(room <= w.end[side].send_limit(id));
    }
    usize taken = 0U;
    const QuicStreamError error = w.end[side].write(id, ConstSpan<u8>(chunk, length), fin, taken);
    CRD_FUZZ_REQUIRE(error == QuicStreamError::None || taken == 0U);
    CRD_FUZZ_REQUIRE(taken <= length);
    if (error == QuicStreamError::None && taken < length)
    {
        // Refused room, the writer waits on its stream's route until an acknowledgement frees some.
        QuicStreamRoute route;
        u64 path_id = 0U;
        if (w.end[side].pinned(id, path_id))
        {
            route.slot = slot_of(w, side, path_id);
            route.any = false;
        }
        CRD_FUZZ_REQUIRE(w.end[side].writer_waiting(route));
    }
    offset += taken;
    return id;
}

void read(World& w, Input& in, usize side)
{
    const u64 id = id_of(in.byte());
    const QuicStreamRead peek = w.end[side].peek(id);
    const usize want = (peek.data.size() == 0U) ? 0U : in.byte() % (peek.data.size() + 1U);
    u64& offset = w.read[side][id & 3U][id >> 2U];
    if (!w.tainted[side])
    {
        for (usize at = 0U; at < want; ++at)
        {
            CRD_FUZZ_REQUIRE(peek.data[at] == pattern(1U - side, id, offset + at));
        }
    }
    const QuicStreamError error = w.end[side].consume(id, want);
    CRD_FUZZ_REQUIRE(error != QuicStreamError::Invalid);
    if (error == QuicStreamError::None)
    {
        offset += want;
    }
}

void inject(World& w, Input& in, usize side)
{
    // Up to 40 bytes as a frame from the peer: whatever read_quic_frame accepts goes to the end.
    u8 bytes[40];
    const usize size = in.byte() % (sizeof(bytes) + 1U);
    for (usize at = 0U; at < size; ++at)
    {
        bytes[at] = in.byte();
    }
    WireReader reader(ConstSpan<u8>(bytes, size));
    QuicFrame frame;
    if (read_quic_frame(reader, frame) != QuicTransportError::NoError)
    {
        return;
    }
    switch (frame.kind)
    {
        case QuicFrameKind::Stream:
        case QuicFrameKind::ResetStream:
        case QuicFrameKind::ResetStreamAt:
        case QuicFrameKind::StopSending:
        case QuicFrameKind::MaxData:
        case QuicFrameKind::MaxStreamData:
        case QuicFrameKind::MaxStreams:
        case QuicFrameKind::DataBlocked:
        case QuicFrameKind::StreamDataBlocked:
        case QuicFrameKind::StreamsBlocked:
            break;
        default:
            return;
    }
    w.tainted[side] = true;
    if (!w.closed[side] && w.end[side].on_frame(frame) != QuicTransportError::NoError)
    {
        w.closed[side] = true;
    }
}

QuicStreamLimits limits_from(Input& in)
{
    QuicStreamLimits l;
    l.peer_bidi = in.byte() % 4U;
    const u8 uni = in.byte();
    l.peer_uni = uni % 3U;
    l.reset_stream_at = (uni & 0x80U) != 0U;
    l.local_bidi = in.byte() % 4U;
    l.local_uni = in.byte() % 3U;
    l.receive_bytes = 64U * (1U + (in.byte() % 8U));
    // Its bits 3 and 4: the send limit tuned to 2, 4 or 8 times send_bytes, or not at all.
    const u8 send = in.byte();
    l.send_bytes = 64U * (1U + (send % 8U));
    const u32 tune = (send >> 3U) % 4U;
    l.send_max_bytes = (tune == 0U) ? 0U : l.send_bytes << tune;
    l.first_bytes = 64U; // the buffers start at one chunk and grow under every operation
    l.stream_window = 1U + (in.byte() % l.receive_bytes);
    l.connection_window = 64U * in.byte();
    l.connection_max_window = l.connection_window * (1U + (in.byte() % 4U));
    return l;
}

// Every stream `side` sends on, up to the grants: its send limit as the oracle says. `written` names the stream whose
// writer just wrote (side and ID), or none (side 2).
void check_send_limits(World& w, usize side, usize written_side, u64 written_id)
{
    const QuicStreamSet& set = w.end[side];
    for (u64 type = 0U; type < 4U; ++type)
    {
        const bool local = (type & 1U) == side;
        const bool bidirectional = (type & 2U) == 0U; // bit 1: unidirectional
        if (!local && !bidirectional)
        {
            continue; // the peer's unidirectional streams send nothing here
        }
        const u64 grant = local ? set.peer_limit(bidirectional) : set.granted(bidirectional);
        for (u64 index = 0U; index < kIds && index < grant; ++index)
        {
            const u64 id = (index << 2U) | type;
            u32& seen = w.send_limits[side][type][index];
            const u32 limit = set.send_limit(id);
            if (limit == 0U)
            {
                seen = 0U;
                continue;
            }
            CRD_FUZZ_REQUIRE(limit <= w.send_max[side] && set.send_owed(id) <= limit);
            if (seen != 0U && limit != seen)
            {
                CRD_FUZZ_REQUIRE(side == written_side && id == written_id &&
                                 limit == ((seen > w.send_max[side] / 2U) ? w.send_max[side] : seen * 2U));
            }
            seen = limit;
        }
    }
}

void check(World& w, usize written_side = 2U, u64 written_id = 0U)
{
    for (usize side = 0U; side < 2U; ++side)
    {
        check_send_limits(w, side, written_side, written_id);
        CRD_FUZZ_REQUIRE(w.end[side].open_streams() <= w.slots[side]);
        if (!w.tainted[0] && !w.tainted[1])
        {
            CRD_FUZZ_REQUIRE(w.end[1U - side].connection_window().received() <= w.end[side].connection_sent());
        }
    }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size > crd::fuzz::kMaxInputBytes)
    {
        return 0;
    }
    alignas(World) static unsigned char storage[sizeof(World)];
    static World* held = nullptr;
    if (held != nullptr)
    {
        held->~World();
    }
    held = new (storage) World;
    World& w = *held;
    Input in{data, size};
    const QuicStreamLimits client = limits_from(in);
    const QuicStreamLimits server = limits_from(in);
    CRD_FUZZ_REQUIRE(QuicStreamSet::limits_valid(client) && QuicStreamSet::limits_valid(server));
    CRD_FUZZ_REQUIRE(w.end[0].init(w.allocator, client, QuicSide::Client));
    CRD_FUZZ_REQUIRE(w.end[1].init(w.allocator, server, QuicSide::Server));
    w.slots[0] = client.peer_bidi + client.peer_uni + client.local_bidi + client.local_uni;
    w.slots[1] = server.peer_bidi + server.peer_uni + server.local_bidi + server.local_uni;
    w.send_max[0] = (client.send_max_bytes != 0U) ? client.send_max_bytes : client.send_bytes;
    w.send_max[1] = (server.send_max_bytes != 0U) ? server.send_max_bytes : server.send_bytes;
    QuicTransportParameters parameters[2];
    w.end[0].fill_parameters(parameters[0]);
    w.end[1].fill_parameters(parameters[1]);
    w.end[0].set_peer_parameters(parameters[1]);
    w.end[1].set_peer_parameters(parameters[0]);
    // Nothing allocates after init but the slots' buffers (QuicStreamSet's memory contract).
    const auto others = [&]
    {
        return w.allocator.live_bytes() - w.end[0].buffer_bytes() - w.end[1].buffer_bytes();
    };
    const usize live = others();
    while (in.more())
    {
        const u8 op = in.byte();
        const usize side = (op >> 7U) & 1U;
        QuicStreamSet& set = w.end[side];
        u64 id = 0U;
        usize written = 2U; // a write's side, with `id` its stream
        QuicStreamEvent event;
        switch (op & 0x0FU)
        {
            case 0U:
            case 1U:
                if (set.open((op & 1U) == 0U, id) == QuicStreamError::None)
                {
                    CRD_FUZZ_REQUIRE(set.send_state(id) == QuicSendState::Ready);
                }
                break;
            case 2U:
            case 3U:
                id = write(w, in, side, (op & 1U) != 0U);
                written = side;
                break;
            case 4U:
                read(w, in, side);
                break;
            case 5U:
            {
                const u64 target = id_of(in.byte());
                const u64 error = in.byte();
                static_cast<void>(set.reset(target, error, ((op & 0x10U) != 0U) ? u64{in.byte()} * 4U : 0U));
                break;
            }
            case 6U:
                static_cast<void>(set.stop_sending(id_of(in.byte()), in.byte()));
                break;
            case 7U:
                static_cast<void>(set.set_urgency(id_of(in.byte()), in.byte() % 9U));
                break;
            case 8U:
                while (set.poll(event))
                {
                    CRD_FUZZ_REQUIRE(event.events != 0U);
                }
                break;
            case 9U:
            case 10U:
            {
                // Bits 4 and 5 the path slot writing, bit 6 a slot that carries only what is pinned to it.
                QuicStreamRoute route;
                route.slot = (op >> 4U) & 3U;
                route.any = (op & 0x40U) == 0U;
                take(w, side, (op & 1U) != 0U ? kRoom : 8U + (in.byte() * 4U) % kRoom, route);
                break;
            }
            case 11U:
                if (w.in_flight != 0U)
                {
                    deliver(w, in.byte() % w.in_flight);
                }
                break;
            case 12U:
                settle(w, in, true);
                break;
            case 13U:
                settle(w, in, false);
                break;
            case 14U:
                inject(w, in, side);
                break;
            default:
                if ((op & 0x70U) == 0U || (op & 0x70U) > 0x40U)
                {
                    w.now += u64{in.byte()} * 1000000U;
                }
                else
                {
                    path_op(w, in, side, op);
                }
                break;
        }
        check(w, written, id);
        CRD_FUZZ_REQUIRE(others() == live);
    }
    return 0;
}

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    // Limits (both ends: 3 bidirectional and 2 unidirectional slots each way, 256-byte buffers, a 128-byte window,
    // a 512-byte connection window), then: the client opens two streams and writes, packets cross, are acknowledged
    // and lost, the server reads and echoes, resets and STOP_SENDING, and an injected frame.
    const u8 limits[] = {3U, 2U, 3U, 2U, 3U, 3U, 127U, 8U, 1U, 3U, 2U, 3U, 2U, 3U, 3U, 127U, 8U, 1U};
    const u8 exchange[] = {0x00U, 0x00U, 0x02U, 0x00U, 0x40U, 0x00U, 0x02U, 0x04U, 0x40U, 0x01U, 0x0AU, 0x0BU,
                           0x00U, 0x0CU, 0x00U, 0x8AU, 0x0BU, 0x00U, 0x0CU, 0x00U, 0x84U, 0x00U, 0xFFU, 0x84U,
                           0x04U, 0xFFU, 0x82U, 0x00U, 0x20U, 0x01U, 0x8AU, 0x0BU, 0x00U, 0x0DU, 0x00U, 0x0AU,
                           0x0BU, 0x00U, 0x0CU, 0x00U, 0x88U, 0x08U, 0x0FU, 0x20U, 0x0AU, 0x0BU, 0x00U, 0x0CU,
                           0x00U, 0x85U, 0x04U, 0x09U, 0x86U, 0x00U, 0x07U, 0x8AU, 0x0BU, 0x00U, 0x0CU, 0x00U};
    u8 seed[sizeof(limits) + sizeof(exchange)];
    for (usize at = 0U; at < sizeof(limits); ++at)
    {
        seed[at] = limits[at];
    }
    for (usize at = 0U; at < sizeof(exchange); ++at)
    {
        seed[sizeof(limits) + at] = exchange[at];
    }
    sink.add("exchange", seed, sizeof(seed));
    // Frames from a hostile peer: a STREAM frame past the grant, a RESET_STREAM and a MAX_STREAMS.
    const u8 hostile[] = {3U,    2U,    3U,    2U,    3U,    3U,    127U,  8U,    1U,    3U,
                          2U,    3U,    2U,    3U,    3U,    127U,  8U,    1U,    0x8EU, 0x04U,
                          0x0AU, 0x40U, 0x01U, 0x8EU, 0x04U, 0x04U, 0x00U, 0x05U, 0x02U, 0x0EU,
                          0x02U, 0x12U, 0x05U, 0x0EU, 0x05U, 0x08U, 0x04U, 0x10U, 0x01U, 0x00U};
    sink.add("hostile", hostile, sizeof(hostile));
    // Many small packets, every one lost once, with credit frames among them.
    u8 losses[sizeof(limits) + 96U];
    for (usize at = 0U; at < sizeof(limits); ++at)
    {
        losses[at] = limits[at];
    }
    const u8 round[] = {0x00U, 0x02U, 0x00U, 0x80U, 0x01U, 0x09U, 0x40U, 0x0DU, 0x00U, 0x0AU, 0x0BU, 0x00U};
    for (usize at = 0U; at < 96U; ++at)
    {
        losses[sizeof(limits) + at] = round[at % sizeof(round)];
    }
    sink.add("losses", losses, sizeof(losses));
    // Reliable resets: both ends advertise them; the client writes, resets keeping some bytes, loses the data and the
    // frame, lowers the size, and the server reads what is left.
    u8 reliable[sizeof(limits) + 34U];
    for (usize at = 0U; at < sizeof(limits); ++at)
    {
        reliable[at] = limits[at];
    }
    reliable[1] = 0x82U;
    reliable[10] = 0x82U;
    const u8 resets[] = {0x00U, 0x02U, 0x00U, 0xF0U, 0x01U, 0x09U, 0x15U, 0x00U, 0x07U, 0x10U, 0x0DU, 0x00U,
                         0x0AU, 0x0BU, 0x00U, 0x0DU, 0x00U, 0x15U, 0x00U, 0x07U, 0x08U, 0x0AU, 0x0BU, 0x00U,
                         0x0CU, 0x00U, 0x84U, 0x00U, 0xFFU, 0x88U, 0x0AU, 0x0BU, 0x00U, 0x84U};
    for (usize at = 0U; at < sizeof(resets); ++at)
    {
        reliable[sizeof(limits) + at] = resets[at];
    }
    sink.add("reliable-resets", reliable, sizeof(reliable));
    // Pins: the client opens slot 1 under path ID 5, pins its first stream there and writes two streams; slot 0 and
    // then slot 1 (only what is pinned) take packets, slot 1's is lost and resent there; slot 1 stops and the pinned
    // stream's data goes on slot 0.
    u8 pins[sizeof(limits) + 36U];
    for (usize at = 0U; at < sizeof(limits); ++at)
    {
        pins[at] = limits[at];
    }
    const u8 pinned[] = {0x00U, 0x00U, 0x1FU, 0x01U, 0x05U, 0x3FU, 0x00U, 0x05U, 0x02U, 0x00U, 0x40U, 0x00U,
                         0x02U, 0x04U, 0x40U, 0x00U, 0x09U, 0x59U, 0x0BU, 0x00U, 0x0BU, 0x01U, 0x0DU, 0x01U,
                         0x59U, 0x2FU, 0x01U, 0x00U, 0x09U, 0x0BU, 0x00U, 0x0CU, 0x00U, 0x89U, 0x0BU, 0x00U};
    for (usize at = 0U; at < sizeof(pinned); ++at)
    {
        pins[sizeof(limits) + at] = pinned[at];
    }
    sink.add("pins", pins, sizeof(pins));
    // A tuned send buffer: the client's 256 bytes tune up to 2048 (its send byte's bits 3 and 4), the server's window
    // takes 256. The client writes 512, all it took goes in one packet while the writer waits, and its room request
    // doubles the limit; a write and another packet follow.
    u8 tuned[sizeof(limits) + 14U];
    for (usize at = 0U; at < sizeof(limits); ++at)
    {
        tuned[at] = limits[at];
    }
    tuned[5] = 27U;
    tuned[13] = 7U;
    tuned[15] = 255U;
    const u8 tuning[] = {0x00U, 0x02U, 0x00U, 0x80U, 0x00U, 0x09U, 0x03U,
                         0x00U, 0x80U, 0x00U, 0x09U, 0x0BU, 0x00U, 0x08U};
    for (usize at = 0U; at < sizeof(tuning); ++at)
    {
        tuned[sizeof(limits) + at] = tuning[at];
    }
    sink.add("tuned-send-buffer", tuned, sizeof(tuned));
}
