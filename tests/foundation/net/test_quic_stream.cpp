// crd-net -- QUIC byte streams and flow control (4.2a; docs/design/network-foundation.md#quic-streams): reassembly by
// offset with overlaps, gaps, duplicates and changed bytes (RFC 9000 section 2.2), the window and the final size
// (section 4.5), data held until acknowledged with lost data resent first and the FIN, the credit a peer grants and
// its blocked frames (section 4.1), the window this side grants with its updates, auto-tuning and lost updates
// (sections 4.2 and 13.3), and a stream carried end to end over a path that loses, reorders and duplicates.

#include <crd/memory/allocator.hpp>
#include <crd/net/quic_header.hpp>
#include <crd/net/quic_stream.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>

namespace
{
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::net;

constexpr u64   kMs       = 1000000U;
constexpr u64   kTotal    = 6000U; // the stream carried end to end
constexpr usize kInFlight = 64U;   // packets the path holds

template <usize Capacity> struct Receiver
{
    u8                buffer_bytes[Capacity] = {};
    u64               bits[quic_stream_bitmap_words(Capacity)] = {};
    QuicReceiveBuffer buffer;

    Receiver() { REQUIRE(buffer.init(Span<u8>(buffer_bytes, Capacity), Span<u64>(bits, sizeof(bits) / 8U))); }

    QuicReceiveResult put(u64 offset, ConstSpan<u8> data, bool fin = false)
    {
        return buffer.insert(offset, data, fin);
    }
};

template <usize Capacity> struct Sender
{
    u8             buffer_bytes[Capacity] = {};
    u64            acked[quic_stream_bitmap_words(Capacity)] = {};
    u64            lost[quic_stream_bitmap_words(Capacity)]  = {};
    QuicSendBuffer buffer;

    Sender()
    {
        REQUIRE(buffer.init(Span<u8>(buffer_bytes, Capacity), Span<u64>(acked, sizeof(acked) / 8U),
                            Span<u64>(lost, sizeof(lost) / 8U)));
    }

    QuicSendChunk send(usize max_bytes, u64 limit = kQuicMaxVarint)
    {
        const QuicSendChunk chunk = buffer.next(max_bytes, limit);
        buffer.on_sent(chunk);
        return chunk;
    }
};

// The pattern byte at stream offset `offset`.
u8 pattern(u64 offset)
{
    return static_cast<u8>((offset * 131U) ^ (offset >> 8U));
}

struct Pattern
{
    u8 bytes[8192] = {};

    explicit Pattern(u64 from = 0U)
    {
        for (usize i = 0U; i < sizeof(bytes); ++i)
        {
            bytes[i] = pattern(from + i);
        }
    }
    [[nodiscard]] ConstSpan<u8> at(usize from, usize count) const { return ConstSpan<u8>(bytes + from, count); }
};

// Reads everything readable and checks it against the pattern.
template <usize Capacity> u64 drain(Receiver<Capacity>& receiver)
{
    u64 read = 0U;
    for (ConstSpan<u8> view = receiver.buffer.readable(); !view.empty(); view = receiver.buffer.readable())
    {
        const u64 from = receiver.buffer.read_offset();
        for (usize i = 0U; i < view.size(); ++i)
        {
            REQUIRE(view[i] == pattern(from + i));
        }
        receiver.buffer.consume(view.size());
        read += view.size();
    }
    return read;
}

// A deterministic generator for the path.
struct Lcg
{
    u64 state;
    u64 next()
    {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return state >> 33U;
    }
    bool percent(u64 p) { return next() % 100U < p; }
};
} // namespace

TEST_CASE("quic receive buffer: storage is a multiple of a bitmap word", "[net][quic][stream]")
{
    u8                bytes[128] = {};
    u64               bits[2]    = {};
    QuicReceiveBuffer buffer;
    // Without storage the buffer takes only what needs no room.
    CHECK(buffer.capacity() == 0U);
    CHECK(buffer.insert(0U, {}, false) == QuicReceiveResult::Accepted);
    CHECK_FALSE(buffer.init(Span<u8>(bytes, 0U), Span<u64>(bits, 0U)));
    CHECK_FALSE(buffer.init(Span<u8>(bytes, 100U), Span<u64>(bits, 1U)));
    CHECK_FALSE(buffer.init(Span<u8>(bytes, 128U), Span<u64>(bits, 1U)));
    CHECK(buffer.insert(0U, ConstSpan<u8>(bytes, 1U), false) == QuicReceiveResult::BeyondWindow);
    CHECK(buffer.received_end() == 0U);
    CHECK(buffer.readable().empty());
    buffer.consume(1U);
    bits[0] = ~u64{0};
    REQUIRE(buffer.init(Span<u8>(bytes, 128U), Span<u64>(bits, 2U)));
    CHECK(bits[0] == 0U); // init forgets what the storage held
    CHECK(buffer.capacity() == 128U);
}

TEST_CASE("quic receive buffer: in order, out of order, gaps and duplicates", "[net][quic][stream]")
{
    const Pattern  data;
    Receiver<256U> receiver;
    QuicReceiveBuffer& buffer = receiver.buffer;

    CHECK(receiver.put(0U, data.at(0U, 10U)) == QuicReceiveResult::Accepted);
    CHECK(buffer.contiguous_end() == 10U);
    CHECK(receiver.put(20U, data.at(20U, 10U)) == QuicReceiveResult::Accepted);
    CHECK(buffer.contiguous_end() == 10U); // a gap
    CHECK(buffer.received_end() == 30U);
    CHECK(buffer.readable().size() == 10U);
    CHECK(receiver.put(5U, data.at(5U, 20U)) == QuicReceiveResult::Accepted); // overlaps both sides of the gap
    CHECK(buffer.contiguous_end() == 30U);
    CHECK(receiver.put(0U, data.at(0U, 30U)) == QuicReceiveResult::Accepted); // a duplicate
    CHECK(drain(receiver) == 30U);
    CHECK(buffer.read_offset() == 30U);
    CHECK(receiver.put(0U, data.at(0U, 40U)) == QuicReceiveResult::Accepted); // part already read
    CHECK(buffer.contiguous_end() == 40U);
    CHECK(drain(receiver) == 10U);
    CHECK(receiver.put(90U, {}) == QuicReceiveResult::Accepted); // empty data still counts its offset
    CHECK(buffer.received_end() == 90U);
    CHECK(buffer.contiguous_end() == 40U);
}

TEST_CASE("quic receive buffer: other bytes at an offset held are refused", "[net][quic][stream]")
{
    const Pattern  data;
    Receiver<256U> receiver;
    QuicReceiveBuffer& buffer = receiver.buffer;
    REQUIRE(receiver.put(10U, data.at(10U, 10U)) == QuicReceiveResult::Accepted);

    u8 changed[30] = {};
    for (usize i = 0U; i < sizeof(changed); ++i)
    {
        changed[i] = pattern(i);
    }
    changed[15] ^= 0x01U; // inside the held range
    CHECK(receiver.put(0U, ConstSpan<u8>(changed, 30U)) == QuicReceiveResult::Changed);
    // Nothing changed: the data before and after the held range was not taken either.
    CHECK(buffer.contiguous_end() == 0U);
    CHECK(buffer.received_end() == 20U);
    changed[15] ^= 0x01U;
    changed[29] ^= 0x80U; // outside: new data, accepted
    CHECK(receiver.put(0U, ConstSpan<u8>(changed, 30U)) == QuicReceiveResult::Accepted);
    CHECK(receiver.put(29U, data.at(29U, 1U)) == QuicReceiveResult::Changed);
    CHECK(buffer.contiguous_end() == 30U);
    buffer.consume(30U);
    // Read bytes are gone, so other bytes there are not compared.
    CHECK(receiver.put(29U, data.at(29U, 1U)) == QuicReceiveResult::Accepted);
}

TEST_CASE("quic receive buffer: the window and its wrap", "[net][quic][stream]")
{
    const Pattern  data;
    Receiver<128U> receiver;
    QuicReceiveBuffer& buffer = receiver.buffer;
    CHECK(receiver.put(0U, data.at(0U, 129U)) == QuicReceiveResult::BeyondWindow);
    CHECK(receiver.put(128U, {}) == QuicReceiveResult::Accepted);
    CHECK(receiver.put(128U, {}, true) == QuicReceiveResult::Accepted);
    CHECK(buffer.final_size() == 128U);

    Receiver<128U> second;
    CHECK(second.put(100U, data.at(100U, 28U)) == QuicReceiveResult::Accepted);
    CHECK(second.put(0U, data.at(0U, 100U)) == QuicReceiveResult::Accepted);
    second.buffer.consume(90U);
    CHECK(second.put(128U, data.at(128U, 91U)) == QuicReceiveResult::BeyondWindow);
    CHECK(second.put(128U, data.at(128U, 90U)) == QuicReceiveResult::Accepted); // wraps the storage
    CHECK(second.buffer.contiguous_end() == 218U);
    CHECK(second.buffer.readable().size() == 38U); // to the end of the storage
    CHECK(drain(second) == 128U);
    CHECK(second.buffer.read_offset() == 218U);

    Receiver<128U> third;
    CHECK(third.put(kQuicMaxVarint, data.at(0U, 1U)) == QuicReceiveResult::BeyondWindow);
    CHECK(third.put(kQuicMaxVarint + 1U, {}) == QuicReceiveResult::BeyondWindow);
    CHECK(third.buffer.received_end() == 0U);
}

TEST_CASE("quic receive buffer: the final size", "[net][quic][stream]")
{
    const Pattern  data;
    Receiver<256U> receiver;
    QuicReceiveBuffer& buffer = receiver.buffer;
    REQUIRE(receiver.put(0U, data.at(0U, 50U)) == QuicReceiveResult::Accepted);
    CHECK(receiver.put(0U, data.at(0U, 40U), true) == QuicReceiveResult::FinalSize); // below the data received
    CHECK(receiver.put(49U, {}, true) == QuicReceiveResult::FinalSize);               // one byte below it
    CHECK_FALSE(buffer.final_known());
    CHECK(receiver.put(60U, data.at(60U, 10U), true) == QuicReceiveResult::Accepted);
    CHECK(buffer.final_known());
    CHECK(buffer.final_size() == 70U);
    CHECK(receiver.put(60U, data.at(60U, 11U)) == QuicReceiveResult::FinalSize);      // past it
    CHECK(receiver.put(60U, data.at(60U, 9U), true) == QuicReceiveResult::FinalSize); // another one
    CHECK(receiver.put(70U, {}, true) == QuicReceiveResult::Accepted);                // the same, as a reset says it
    CHECK(receiver.put(50U, data.at(50U, 10U)) == QuicReceiveResult::Accepted);
    CHECK_FALSE(buffer.complete());
    CHECK(drain(receiver) == 70U);
    CHECK(buffer.complete());
}

TEST_CASE("quic receive buffer: data in order sets no bit, and early data's bits are gone once read",
          "[net][quic][stream]")
{
    const Pattern data;
    Receiver<64U> receiver;
    QuicReceiveBuffer& buffer = receiver.buffer;
    // An early run is joined when the gap before it fills, and a filling piece that overlaps it is compared.
    REQUIRE(receiver.put(32U, data.at(32U, 32U)) == QuicReceiveResult::Accepted);
    u8 changed[40] = {};
    for (usize i = 0U; i < sizeof(changed); ++i)
    {
        changed[i] = pattern(i);
    }
    changed[36] ^= 0x01U; // held by its bit
    CHECK(receiver.put(0U, ConstSpan<u8>(changed, 40U)) == QuicReceiveResult::Changed);
    CHECK(buffer.contiguous_end() == 0U);
    REQUIRE(receiver.put(0U, data.at(0U, 32U)) == QuicReceiveResult::Accepted);
    CHECK(buffer.contiguous_end() == 64U);
    changed[36] ^= 0x01U;
    changed[20] ^= 0x01U; // held below the contiguous end, by no bit
    CHECK(receiver.put(0U, ConstSpan<u8>(changed, 40U)) == QuicReceiveResult::Changed);
    buffer.consume(64U);

    // A wrapped offset finds the bits of the bytes read clear: 96 to 111 share the bits of 32 to 47.
    REQUIRE(receiver.put(112U, data.at(112U, 8U)) == QuicReceiveResult::Accepted);
    REQUIRE(receiver.put(64U, data.at(64U, 32U)) == QuicReceiveResult::Accepted);
    CHECK(buffer.contiguous_end() == 96U);
    REQUIRE(receiver.put(96U, data.at(96U, 16U)) == QuicReceiveResult::Accepted);
    CHECK(buffer.contiguous_end() == 120U);
    CHECK(drain(receiver) == 56U);

    // In order again: each piece moves the contiguous end and a read frees its room.
    for (u64 at = 120U; at < 120U + 640U; at += 40U)
    {
        REQUIRE(receiver.put(at, data.at(static_cast<usize>(at), 40U)) == QuicReceiveResult::Accepted);
        CHECK(buffer.contiguous_end() == at + 40U);
        CHECK(drain(receiver) == 40U);
    }
}

TEST_CASE("quic receive buffer: any order of overlapping pieces rebuilds the stream", "[net][quic][stream]")
{
    const Pattern data;
    Lcg           random{7U};
    for (int round = 0; round < 50; ++round)
    {
        Receiver<1024U> receiver;
        u64             read = 0U;
        for (int piece = 0; piece < 5000 && !receiver.buffer.complete(); ++piece)
        {
            // Pieces start up to 100 bytes before the read offset (data read already, or the stream's start) and
            // anywhere in the window.
            const u64 window_from = receiver.buffer.read_offset();
            const u64 span        = (3000U - window_from < 1024U) ? 3000U - window_from : 1024U;
            const u64 shifted     = window_from + random.next() % (span + 100U);
            const u64 offset      = (shifted > 100U) ? shifted - 100U : 0U;
            const u64   wanted = offset + random.next() % 200U;
            const u64   end    = (wanted > 3000U) ? 3000U : wanted;
            const QuicReceiveResult result = receiver.put(
                offset, data.at(static_cast<usize>(offset), static_cast<usize>(end - offset)), end == 3000U);
            const bool beyond = end > window_from && end - window_from > 1024U;
            CHECK(result == (beyond ? QuicReceiveResult::BeyondWindow : QuicReceiveResult::Accepted));
            if (random.percent(30U))
            {
                read += drain(receiver);
            }
        }
        read += drain(receiver);
        CHECK(read == 3000U);
        CHECK(receiver.buffer.complete());
    }
}

TEST_CASE("quic send buffer: storage, writing and room", "[net][quic][stream]")
{
    u8             bytes[128] = {};
    u64            acked[2]   = {};
    u64            lost[2]    = {};
    QuicSendBuffer buffer;
    CHECK(buffer.write(ConstSpan<u8>(bytes, 1U)) == 0U);
    CHECK(buffer.next(10U, kQuicMaxVarint).empty());
    CHECK_FALSE(buffer.init(Span<u8>(bytes, 128U), Span<u64>(acked, 2U), Span<u64>(lost, 1U)));
    CHECK_FALSE(buffer.init(Span<u8>(bytes, 96U), Span<u64>(acked, 1U), Span<u64>(lost, 1U)));
    // Without storage the buffer takes no data, but the FIN alone needs no room.
    buffer.finish();
    CHECK(buffer.finished());
    const QuicSendChunk fin = buffer.next(10U, kQuicMaxVarint);
    CHECK(fin.fin);
    CHECK(fin.offset == 0U);
    CHECK(fin.length == 0U);
    buffer.on_sent(fin);
    CHECK_FALSE(buffer.pending());
    buffer.on_lost(0U, 0U, true);
    CHECK(buffer.pending());
    buffer.on_acked(0U, 0U, true);
    CHECK(buffer.all_acked());

    const Pattern data;
    Sender<128U>  sender;
    CHECK(sender.buffer.write(data.at(0U, 100U)) == 100U);
    CHECK(sender.buffer.write(data.at(100U, 100U)) == 28U);
    CHECK(sender.buffer.room() == 0U);
    const QuicSendChunk chunk = sender.send(64U);
    CHECK(chunk.offset == 0U);
    CHECK(chunk.length == 64U);
    sender.buffer.on_acked(10U, 54U, false); // not from the start: no room yet
    CHECK(sender.buffer.room() == 0U);
    CHECK(sender.buffer.acked_end() == 0U);
    sender.buffer.on_acked(0U, 10U, false);
    CHECK(sender.buffer.acked_end() == 64U);
    CHECK(sender.buffer.room() == 64U);
    CHECK(sender.buffer.write(data.at(128U, 64U)) == 64U); // wraps the storage
    const QuicSendChunk rest = sender.send(1000U);
    CHECK(rest.offset == 64U);
    CHECK(rest.length == 64U); // a chunk stops at the end of the storage
    const QuicSendChunk wrapped = sender.send(1000U);
    CHECK(wrapped.offset == 128U);
    CHECK(wrapped.length == 64U);
    const ConstSpan<u8> view = sender.buffer.bytes_of(wrapped);
    REQUIRE(view.size() == 64U);
    for (usize i = 0U; i < view.size(); ++i)
    {
        CHECK(view[i] == pattern(128U + i));
    }
    CHECK(sender.buffer.bytes_of(QuicSendChunk{}).empty());
    sender.buffer.finish();
    CHECK(sender.buffer.write(data.at(0U, 1U)) == 0U);
}

TEST_CASE("quic send buffer: flow control holds fresh data, never lost data or the FIN alone", "[net][quic][stream]")
{
    const Pattern data;
    Sender<256U>  sender;
    REQUIRE(sender.buffer.write(data.at(0U, 100U)) == 100U);
    sender.buffer.finish();
    const QuicSendChunk first = sender.send(1000U, 60U);
    CHECK(first.length == 60U);
    CHECK_FALSE(first.fin);
    CHECK(sender.buffer.sent_end() == 60U);
    CHECK(sender.buffer.next(1000U, 60U).empty()); // blocked
    CHECK(sender.buffer.pending());
    sender.buffer.on_lost(0U, 60U, false);
    CHECK(sender.buffer.lost_bytes() == 60U);
    const QuicSendChunk again = sender.send(1000U, 60U); // lost data needs no new credit
    CHECK(again.offset == 0U);
    CHECK(again.length == 60U);
    CHECK(sender.buffer.lost_bytes() == 0U);
    const QuicSendChunk last = sender.send(1000U, 100U);
    CHECK(last.offset == 60U);
    CHECK(last.length == 40U);
    CHECK(last.fin); // with the last byte
    CHECK_FALSE(sender.buffer.pending());
    CHECK(sender.buffer.next(1000U, 100U).empty());
}

TEST_CASE("quic send buffer: lost data goes first, lowest first, and acknowledged copies stay acknowledged",
          "[net][quic][stream]")
{
    const Pattern data;
    Sender<512U>  sender;
    REQUIRE(sender.buffer.write(data.at(0U, 400U)) == 400U);
    for (int i = 0; i < 4; ++i)
    {
        REQUIRE(sender.send(100U).length == 100U);
    }
    sender.buffer.on_lost(300U, 100U, false);
    sender.buffer.on_lost(100U, 100U, false);
    sender.buffer.on_acked(150U, 20U, false); // another copy of part of it arrived
    CHECK(sender.buffer.lost_bytes() == 180U);
    QuicSendChunk chunk = sender.send(1000U);
    CHECK(chunk.offset == 100U);
    CHECK(chunk.length == 50U);
    chunk = sender.send(1000U);
    CHECK(chunk.offset == 170U);
    CHECK(chunk.length == 30U);
    chunk = sender.send(10U); // trimmed to the room
    CHECK(chunk.offset == 300U);
    CHECK(chunk.length == 10U);
    sender.buffer.on_acked(0U, 400U, false);
    CHECK(sender.buffer.lost_bytes() == 0U);
    CHECK(sender.buffer.acked_end() == 400U);
    sender.buffer.on_lost(0U, 400U, false); // late, spurious: changes nothing
    CHECK(sender.buffer.lost_bytes() == 0U);
    sender.buffer.on_acked(400U, 100U, false); // never sent
    CHECK(sender.buffer.acked_end() == 400U);
    CHECK_FALSE(sender.buffer.pending());
    CHECK(sender.buffer.room() == 512U);

    // A loss reported after another copy of some of its bytes was acknowledged leaves those bytes acknowledged.
    REQUIRE(sender.buffer.write(data.at(400U, 100U)) == 100U);
    REQUIRE(sender.send(100U).length == 100U);
    sender.buffer.on_acked(450U, 20U, false);
    sender.buffer.on_lost(400U, 100U, false);
    CHECK(sender.buffer.lost_bytes() == 80U);
    sender.buffer.on_acked(400U, 100U, false);
    CHECK(sender.buffer.acked_end() == 500U);
    CHECK(sender.buffer.lost_bytes() == 0U);
}

TEST_CASE("quic send buffer: resent losses are not searched again, and a loss below them still goes first",
          "[net][quic][stream]")
{
    const Pattern data;
    Sender<4096U> sender;
    REQUIRE(sender.buffer.write(data.at(0U, 4000U)) == 4000U);
    for (int i = 0; i < 40; ++i)
    {
        REQUIRE(sender.send(100U).length == 100U);
    }
    sender.buffer.on_lost(1000U, 100U, false);
    sender.buffer.on_lost(3000U, 100U, false);
    // A look that sends nothing, then a resend of part of the first loss.
    QuicSendChunk chunk = sender.buffer.next(1000U, kQuicMaxVarint);
    CHECK(chunk.offset == 1000U);
    CHECK(chunk.length == 100U);
    chunk = sender.send(50U);
    CHECK(chunk.offset == 1000U);
    CHECK(chunk.length == 50U);
    // A loss below everything resent so far goes first, then the rest of the first loss.
    sender.buffer.on_lost(200U, 100U, false);
    chunk = sender.send(1000U);
    CHECK(chunk.offset == 200U);
    CHECK(chunk.length == 100U);
    chunk = sender.send(1000U);
    CHECK(chunk.offset == 1050U);
    CHECK(chunk.length == 50U);
    // Another copy acknowledged clears the second loss's start: its remainder goes.
    sender.buffer.on_acked(3000U, 40U, false);
    chunk = sender.send(1000U);
    CHECK(chunk.offset == 3040U);
    CHECK(chunk.length == 60U);
    CHECK(sender.buffer.lost_bytes() == 0U);
    CHECK_FALSE(sender.buffer.pending());
    // A loss reported once every loss was resent is found again.
    sender.buffer.on_lost(500U, 100U, false);
    chunk = sender.send(1000U);
    CHECK(chunk.offset == 500U);
    CHECK(chunk.length == 100U);
}

TEST_CASE("quic send buffer: the next chunk at a smaller bound is the first bytes of the one at a larger bound",
          "[net][quic][stream]")
{
    // The stream set sizes a STREAM frame's header from the chunk at the whole room and sends that chunk's first
    // bytes (QuicSendChunk::first) instead of asking again: over seeded walks of writes, sends under a flow-control
    // limit, losses, acknowledgements, wraps and the FIN, every bound from 1 to a larger one agrees.
    const Pattern data;
    u64 compared = 0U;
    u64 differed = 0U;
    for (u64 seed = 1U; seed <= 64U; ++seed)
    {
        Lcg random{seed};
        Sender<256U> sender;
        u64 written = 0U;
        for (usize step = 0U; step < 400U; ++step)
        {
            const u64 op = random.next() % 8U;
            if (op <= 1U && written < 7000U && !sender.buffer.finished())
            {
                const usize count = static_cast<usize>(random.next() % 200U) + 1U;
                written += sender.buffer.write(data.at(static_cast<usize>(written), count));
            }
            else if (op == 2U && random.percent(10U))
            {
                sender.buffer.finish();
            }
            else if (op <= 4U)
            {
                static_cast<void>(sender.send(static_cast<usize>(random.next() % 120U) + 1U));
            }
            else if (sender.buffer.sent_end() > sender.buffer.acked_end())
            {
                const u64 low = sender.buffer.acked_end();
                const u64 offset = low + random.next() % (sender.buffer.sent_end() - low);
                const usize length = static_cast<usize>(random.next() % (sender.buffer.sent_end() - offset)) + 1U;
                const bool fin = sender.buffer.finished() && offset + length == written && random.percent(50U);
                if (op <= 6U)
                {
                    sender.buffer.on_lost(offset, length, fin);
                }
                else
                {
                    sender.buffer.on_acked(offset, length, fin);
                }
            }
            const usize most = static_cast<usize>(random.next() % 300U) + 1U;
            const u64 limit = random.percent(30U) ? kQuicMaxVarint : sender.buffer.sent_end() + random.next() % 200U;
            const QuicSendChunk whole = sender.buffer.next(most, limit);
            for (usize less = 1U; less <= most; ++less)
            {
                const QuicSendChunk cut = sender.buffer.next(less, limit);
                const QuicSendChunk first = whole.first(less);
                ++compared;
                differed +=
                    (cut.offset == first.offset && cut.length == first.length && cut.fin == first.fin) ? 0U : 1U;
            }
        }
    }
    INFO(compared << " bounds compared");
    CHECK(differed == 0U);
    CHECK(compared > 1000000U);
}

TEST_CASE("quic send buffer: acknowledgements in order set no bit, and early ones' bits are gone once joined",
          "[net][quic][stream]")
{
    const Pattern data;
    Sender<64U>   sender;
    REQUIRE(sender.buffer.write(data.at(0U, 64U)) == 64U);
    REQUIRE(sender.send(64U).length == 64U);
    sender.buffer.on_acked(32U, 32U, false); // early
    CHECK(sender.buffer.acked_end() == 0U);
    sender.buffer.on_acked(0U, 16U, false);
    CHECK(sender.buffer.acked_end() == 16U);
    sender.buffer.on_acked(16U, 16U, false); // joins the early run
    CHECK(sender.buffer.acked_end() == 64U);

    // A wrapped offset finds the bits of the bytes acknowledged clear: 96 to 111 share the bits of 32 to 47.
    REQUIRE(sender.buffer.write(data.at(64U, 64U)) == 64U);
    REQUIRE(sender.send(64U).length == 64U);
    sender.buffer.on_acked(112U, 8U, false);
    sender.buffer.on_acked(64U, 32U, false);
    CHECK(sender.buffer.acked_end() == 96U);
    sender.buffer.on_lost(96U, 32U, false); // 112 to 119 stay acknowledged
    CHECK(sender.buffer.lost_bytes() == 24U);
    sender.buffer.on_acked(96U, 16U, false);
    CHECK(sender.buffer.acked_end() == 120U);
    CHECK(sender.buffer.lost_bytes() == 8U);
    sender.buffer.on_acked(120U, 8U, false);
    CHECK(sender.buffer.acked_end() == 128U);
    CHECK(sender.buffer.lost_bytes() == 0U);

    // In order again, round after round of the storage.
    for (u64 at = 128U; at < 128U + 640U; at += 32U)
    {
        REQUIRE(sender.buffer.write(data.at(static_cast<usize>(at), 32U)) == 32U);
        REQUIRE(sender.send(32U).offset == at);
        sender.buffer.on_acked(at, 32U, false);
        CHECK(sender.buffer.acked_end() == at + 32U);
    }
}

TEST_CASE("quic send buffer: the FIN is sent, lost, resent alone and acknowledged", "[net][quic][stream]")
{
    const Pattern data;
    Sender<128U>  sender;
    REQUIRE(sender.buffer.write(data.at(0U, 20U)) == 20U);
    const QuicSendChunk body = sender.send(1000U);
    CHECK_FALSE(body.fin);
    sender.buffer.finish();
    CHECK(sender.buffer.write(data.at(20U, 1U)) == 0U); // nothing after the FIN, though there is room
    CHECK(sender.buffer.pending());
    const QuicSendChunk fin = sender.send(1000U, 0U); // a FIN alone takes no credit
    CHECK(fin.fin);
    CHECK(fin.length == 0U);
    CHECK(fin.offset == 20U);
    CHECK_FALSE(sender.buffer.pending());
    sender.buffer.on_acked(0U, 20U, false);
    CHECK_FALSE(sender.buffer.all_acked());
    sender.buffer.on_lost(20U, 0U, false); // the right range without the FIN
    CHECK_FALSE(sender.buffer.pending());
    sender.buffer.on_lost(20U, 0U, true);
    CHECK(sender.buffer.pending());
    const QuicSendChunk resent = sender.send(1000U);
    CHECK(resent.fin);
    CHECK(resent.offset == 20U);
    sender.buffer.on_acked(10U, 5U, true); // a FIN that is not at the final size
    CHECK_FALSE(sender.buffer.all_acked());
    sender.buffer.on_acked(20U, 0U, true);
    CHECK(sender.buffer.all_acked());
    sender.buffer.on_lost(20U, 0U, true); // after its acknowledgement
    CHECK_FALSE(sender.buffer.pending());
    CHECK(sender.buffer.all_acked());

    Sender<128U> empty;
    empty.buffer.finish();
    const QuicSendChunk only = empty.send(0U);
    CHECK(only.fin);
    CHECK(only.offset == 0U);
}

TEST_CASE("quic receive buffer: grown storage keeps what arrived and what was read, at every wrap position",
          "[net][quic][stream]")
{
    const Pattern data;
    for (u64 base = 0U; base < 128U; ++base)
    {
        for (const usize size : {usize{128}, usize{192}, usize{256}})
        {
            Receiver<128U> receiver;
            QuicReceiveBuffer& buffer = receiver.buffer;
            REQUIRE(receiver.put(0U, data.at(0U, static_cast<usize>(base))) == QuicReceiveResult::Accepted);
            REQUIRE(drain(receiver) == base);
            // Gaps at the read offset and inside the window, which ends full and wraps the storage.
            REQUIRE(receiver.put(base + 5U, data.at(static_cast<usize>(base) + 5U, 35U)) ==
                    QuicReceiveResult::Accepted);
            REQUIRE(receiver.put(base + 50U, data.at(static_cast<usize>(base) + 50U, 78U)) ==
                    QuicReceiveResult::Accepted);

            u8 bytes[256] = {};
            u64 bits[4] = {};
            CHECK_FALSE(buffer.grow(Span<u8>(bytes, 64U), Span<u64>(bits, 1U)));  // smaller
            CHECK_FALSE(buffer.grow(Span<u8>(bytes, size), Span<u64>(bits, 1U))); // bitmap not sized for it
            CHECK(buffer.capacity() == 128U);
            REQUIRE(buffer.grow(Span<u8>(bytes, size), Span<u64>(bits, quic_stream_bitmap_words(size))));
            CHECK(buffer.capacity() == size);
            CHECK(buffer.read_offset() == base);
            CHECK(buffer.contiguous_end() == base);
            CHECK(buffer.received_end() == base + 128U);
            // What arrived moved with its bits: other bytes there are still refused, the gaps still open.
            u8 changed = static_cast<u8>(pattern(base + 127U) ^ 1U);
            CHECK(receiver.put(base + 127U, ConstSpan<u8>(&changed, 1U)) == QuicReceiveResult::Changed);
            changed = static_cast<u8>(pattern(base + 5U) ^ 0x80U);
            CHECK(receiver.put(base + 5U, ConstSpan<u8>(&changed, 1U)) == QuicReceiveResult::Changed);
            const QuicReceiveResult beyond = receiver.put(base + 128U, data.at(static_cast<usize>(base) + 128U, 1U));
            CHECK(beyond == ((size > 128U) ? QuicReceiveResult::Accepted : QuicReceiveResult::BeyondWindow));
            REQUIRE(receiver.put(base + 40U, data.at(static_cast<usize>(base) + 40U, 10U)) ==
                    QuicReceiveResult::Accepted);
            CHECK(buffer.contiguous_end() == base);
            REQUIRE(receiver.put(base, data.at(static_cast<usize>(base), 5U)) == QuicReceiveResult::Accepted);
            CHECK(buffer.contiguous_end() == base + ((size > 128U) ? 129U : 128U));
            CHECK(drain(receiver) == ((size > 128U) ? 129U : 128U));
        }
    }

    // A buffer never given storage grows into its first.
    QuicReceiveBuffer bare;
    u8 bytes[128] = {};
    u64 bits[2] = {~u64{0}, ~u64{0}};
    CHECK_FALSE(bare.grow(Span<u8>(bytes, 128U), Span<u64>(bits, 1U)));
    REQUIRE(bare.grow(Span<u8>(bytes, 128U), Span<u64>(bits, 2U)));
    CHECK(bits[0] == 0U);
    CHECK(bits[1] == 0U);
    CHECK(bare.capacity() == 128U);
    CHECK(bare.insert(0U, data.at(0U, 128U), false) == QuicReceiveResult::Accepted);
    CHECK(bare.readable().size() == 128U);
}

TEST_CASE("quic receive buffer: released storage keeps the offsets, and comes back grown", "[net][quic][stream]")
{
    const Pattern data;
    Receiver<128U> receiver;
    QuicReceiveBuffer& buffer = receiver.buffer;
    REQUIRE(receiver.put(0U, data.at(0U, 40U)) == QuicReceiveResult::Accepted);
    REQUIRE(receiver.put(60U, data.at(60U, 10U)) == QuicReceiveResult::Accepted);
    CHECK_FALSE(buffer.release()); // data held
    REQUIRE(drain(receiver) == 40U);
    CHECK_FALSE(buffer.release()); // data past a gap held
    REQUIRE(receiver.put(40U, data.at(40U, 20U)) == QuicReceiveResult::Accepted);
    REQUIRE(drain(receiver) == 30U);
    REQUIRE(buffer.release());
    CHECK(buffer.capacity() == 0U);
    CHECK(buffer.read_offset() == 70U);
    CHECK(buffer.contiguous_end() == 70U);
    CHECK(buffer.received_end() == 70U);
    CHECK(buffer.readable().empty());
    // What was read is accepted again and changes nothing; new data needs storage.
    CHECK(receiver.put(0U, data.at(0U, 70U)) == QuicReceiveResult::Accepted);
    CHECK(receiver.put(65U, data.at(65U, 10U)) == QuicReceiveResult::BeyondWindow);
    CHECK(buffer.received_end() == 70U);
    u8 bytes[256] = {};
    u64 bits[4] = {};
    REQUIRE(buffer.grow(Span<u8>(bytes, 256U), Span<u64>(bits, 4U)));
    // Offsets wrap the new storage where the old one left them.
    REQUIRE(receiver.put(65U, data.at(65U, 250U)) == QuicReceiveResult::Accepted);
    CHECK(drain(receiver) == 245U);
    CHECK(buffer.read_offset() == 315U);
}

TEST_CASE("quic receive buffer: a FIN or final size alone needs no room", "[net][quic][stream]")
{
    const Pattern data;
    Receiver<128U> receiver;
    QuicReceiveBuffer& buffer = receiver.buffer;
    CHECK(receiver.put(1000U, {}, true) == QuicReceiveResult::Accepted); // a RESET_STREAM's final size
    CHECK(buffer.final_size() == 1000U);
    CHECK(receiver.put(500U, {}) == QuicReceiveResult::Accepted);
    CHECK(receiver.put(872U, data.at(872U, 128U)) == QuicReceiveResult::BeyondWindow); // data still does
    CHECK(receiver.put(0U, data.at(0U, 128U)) == QuicReceiveResult::Accepted);
    u8 bytes[1024] = {};
    u64 bits[16] = {};
    REQUIRE(buffer.grow(Span<u8>(bytes, 1024U), Span<u64>(bits, 16U)));
    CHECK(receiver.put(128U, data.at(128U, 872U)) == QuicReceiveResult::Accepted);
    CHECK(drain(receiver) == 1000U);
    CHECK(buffer.complete());
}

TEST_CASE("quic send buffer: grown storage keeps what is owed, acknowledged and lost, at every wrap position",
          "[net][quic][stream]")
{
    const Pattern data;
    for (u64 base = 0U; base < 128U; ++base)
    {
        Sender<128U> sender;    // grown into 256 bytes
        Sender<256U> reference; // the same history, never grown
        QuicSendBuffer& buffer = sender.buffer;
        const auto both = [&](auto&& step)
        {
            step(buffer);
            step(reference.buffer);
        };
        both([&](QuicSendBuffer& b) { REQUIRE(b.write(data.at(0U, static_cast<usize>(base))) == base); });
        both([&](QuicSendBuffer& b) { b.on_sent(QuicSendChunk{0U, static_cast<usize>(base), false}); });
        both([&](QuicSendBuffer& b) { b.on_acked(0U, static_cast<usize>(base), false); });
        both([&](QuicSendBuffer& b) { REQUIRE(b.write(data.at(static_cast<usize>(base), 128U)) == 128U); });
        both([&](QuicSendBuffer& b) { b.finish(); });
        both([&](QuicSendBuffer& b) { b.on_sent(QuicSendChunk{base, 100U, false}); });
        both([&](QuicSendBuffer& b) { b.on_acked(base + 10U, 20U, false); });
        both([&](QuicSendBuffer& b) { b.on_lost(base, 60U, false); }); // the acknowledged 20 stay acknowledged
        both([&](QuicSendBuffer& b) { b.on_acked(base + 70U, 5U, false); });
        CHECK(buffer.room() == 0U);

        u8 bytes[256] = {};
        u64 acked[4] = {};
        u64 lost[4] = {};
        CHECK_FALSE(buffer.grow(Span<u8>(bytes, 256U), Span<u64>(acked, 4U), Span<u64>(lost, 3U)));
        CHECK_FALSE(buffer.grow(Span<u8>(bytes, 64U), Span<u64>(acked, 1U), Span<u64>(lost, 1U)));
        REQUIRE(buffer.grow(Span<u8>(bytes, 256U), Span<u64>(acked, 4U), Span<u64>(lost, 4U)));
        CHECK(buffer.capacity() == 256U);
        CHECK(buffer.room() == reference.buffer.room());
        CHECK(buffer.acked_end() == reference.buffer.acked_end());
        CHECK(buffer.sent_end() == reference.buffer.sent_end());
        CHECK(buffer.written_end() == reference.buffer.written_end());
        CHECK(buffer.lost_bytes() == reference.buffer.lost_bytes());

        // Both send the same lost data, then the same fresh data and FIN, with the same bytes, chunk for chunk.
        for (usize guard = 0U; guard < 16U; ++guard)
        {
            const QuicSendChunk grown = buffer.next(1000U, kQuicMaxVarint);
            const QuicSendChunk kept = reference.buffer.next(1000U, kQuicMaxVarint);
            REQUIRE(grown.offset == kept.offset);
            REQUIRE(grown.length == kept.length);
            REQUIRE(grown.fin == kept.fin);
            if (grown.empty())
            {
                break;
            }
            const ConstSpan<u8> view = buffer.bytes_of(grown);
            for (usize i = 0U; i < view.size(); ++i)
            {
                REQUIRE(view[i] == pattern(grown.offset + i));
            }
            both([&](QuicSendBuffer& b) { b.on_sent(grown); });
        }
        both([&](QuicSendBuffer& b) { b.on_acked(base, 128U, true); });
        CHECK(buffer.all_acked());
        CHECK(buffer.room() == 256U);
    }
}

TEST_CASE("quic send buffer: released storage keeps the offsets, and comes back grown", "[net][quic][stream]")
{
    const Pattern data;
    Sender<128U> sender;
    QuicSendBuffer& buffer = sender.buffer;
    REQUIRE(buffer.write(data.at(0U, 100U)) == 100U);
    CHECK_FALSE(buffer.release()); // nothing sent
    const QuicSendChunk chunk = sender.send(100U);
    REQUIRE(chunk.length == 100U);
    CHECK_FALSE(buffer.release()); // sent, not acknowledged
    buffer.on_lost(0U, 50U, false);
    buffer.on_acked(50U, 50U, false);
    CHECK_FALSE(buffer.release()); // lost data owed
    const QuicSendChunk again = sender.send(100U);
    REQUIRE(again.length == 50U);
    buffer.on_acked(0U, 50U, false);
    REQUIRE(buffer.release());
    CHECK(buffer.capacity() == 0U);
    CHECK(buffer.room() == 0U);
    CHECK(buffer.written_end() == 100U);
    CHECK(buffer.acked_end() == 100U);
    CHECK_FALSE(buffer.pending());
    CHECK(buffer.write(data.at(100U, 1U)) == 0U);
    CHECK(buffer.next(1000U, kQuicMaxVarint).empty());
    buffer.on_acked(0U, 100U, false); // a late copy's acknowledgement changes nothing
    buffer.on_lost(0U, 100U, false);
    CHECK_FALSE(buffer.pending());
    u8 bytes[64] = {};
    u64 acked[1] = {~u64{0}};
    u64 lost[1] = {~u64{0}};
    REQUIRE(buffer.grow(Span<u8>(bytes, 64U), Span<u64>(acked, 1U), Span<u64>(lost, 1U)));
    CHECK(acked[0] == 0U);
    CHECK(lost[0] == 0U);
    REQUIRE(buffer.write(data.at(100U, 64U)) == 64U);
    const QuicSendChunk first = buffer.next(1000U, kQuicMaxVarint);
    CHECK(first.offset == 100U);
    CHECK(first.length == 28U); // to the end of the storage, where offset 128 wraps
    const ConstSpan<u8> view = buffer.bytes_of(first);
    for (usize i = 0U; i < view.size(); ++i)
    {
        REQUIRE(view[i] == pattern(100U + i));
    }
}

// Counts the blocks it gives and refuses after `limit` of them.
class BlockAllocator final : public crd::memory::IAllocator
{
public:
    void* allocate(usize size, usize) override
    {
        if (given >= limit)
        {
            return nullptr;
        }
        ++given;
        ++live;
        return std::malloc(size);
    }

    void deallocate(void* pointer) noexcept override
    {
        live -= (pointer != nullptr) ? 1U : 0U;
        std::free(pointer);
    }

    [[nodiscard]] bool owns(const void*) const noexcept override { return true; }

    usize given = 0U;
    usize live = 0U;
    usize limit = ~usize{0};
};

TEST_CASE("quic buffer store: buffers grow from no storage by doubling to the limit, and refusals change nothing",
          "[net][quic][stream]")
{
    const Pattern data;
    BlockAllocator allocator;
    crd::u32 taken = 0U;
    {
        QuicReceiveBuffer buffer;
        QuicBufferStore store;
        CHECK(quic_hold(allocator, buffer, store, 0U, 4096U, taken)); // nothing to hold
        CHECK(store.block == nullptr);
        REQUIRE(quic_hold(allocator, buffer, store, 10U, 4096U, taken));
        CHECK(buffer.capacity() == 64U); // one chunk
        CHECK(store.bytes == 64U);
        CHECK(quic_store_bytes(store, 1U) == 64U + 8U);
        REQUIRE(buffer.insert(0U, data.at(0U, 10U), false) == QuicReceiveResult::Accepted);
        REQUIRE(quic_hold(allocator, buffer, store, 1000U, 4096U, taken));
        CHECK(buffer.capacity() == 1024U);
        CHECK(taken == 2U);
        CHECK(allocator.live == 1U); // the old block went back
        CHECK(buffer.readable().size() == 10U);
        CHECK(quic_hold(allocator, buffer, store, 9000U, 3072U, taken)); // past the limit: the buffer refuses it
        CHECK(buffer.capacity() == 1024U);
        CHECK(taken == 2U);
        REQUIRE(quic_hold(allocator, buffer, store, 3000U, 3072U, taken));
        CHECK(buffer.capacity() == 3072U); // the limit, not a power of two
        CHECK(taken == 3U);
        allocator.limit = allocator.given;
        const QuicBufferStore before = store;
        CHECK_FALSE(quic_hold(allocator, buffer, store, 4000U, 8192U, taken));
        CHECK(store.block == before.block);
        CHECK(buffer.capacity() == 3072U);
        CHECK(taken == 3U);
        CHECK(buffer.readable().size() == 10U);
        allocator.deallocate(store.block);
    }
    allocator.limit = ~usize{0};
    {
        QuicSendBuffer buffer;
        QuicBufferStore store;
        REQUIRE(quic_hold(allocator, buffer, store, 300U, 16384U, taken));
        CHECK(buffer.capacity() == 512U);
        CHECK(quic_store_bytes(store, 2U) == 512U + 16U * 8U);
        REQUIRE(buffer.write(data.at(0U, 300U)) == 300U);
        // `more` counts past what is owed: 300 owed and 300 more need 1024.
        REQUIRE(quic_hold(allocator, buffer, store, 300U, 16384U, taken));
        CHECK(buffer.capacity() == 1024U);
        REQUIRE(buffer.write(data.at(300U, 300U)) == 300U);
        const QuicSendChunk chunk = buffer.next(2000U, kQuicMaxVarint);
        REQUIRE(chunk.length == 600U);
        for (usize i = 0U; i < chunk.length; ++i)
        {
            REQUIRE(buffer.bytes_of(chunk)[i] == pattern(i));
        }
        allocator.limit = allocator.given;
        CHECK_FALSE(quic_hold(allocator, buffer, store, 1000U, 16384U, taken));
        CHECK(buffer.capacity() == 1024U);
        allocator.deallocate(store.block);
    }
    CHECK(allocator.live == 0U);
}

TEST_CASE("quic send credit: the limit only rises and a blocked frame is owed once per limit", "[net][quic][stream]")
{
    QuicSendCredit credit;
    credit.reset(100U);
    CHECK(credit.available(40U) == 60U);
    CHECK(credit.available(140U) == 0U);
    credit.raise(80U);
    CHECK(credit.limit() == 100U);
    CHECK_FALSE(credit.blocked_owed(99U, true));
    CHECK_FALSE(credit.blocked_owed(100U, false)); // nothing waits
    CHECK(credit.blocked_owed(100U, true));
    credit.on_blocked_sent();
    CHECK_FALSE(credit.blocked_owed(100U, true));
    credit.on_blocked_lost(90U); // another limit's
    CHECK_FALSE(credit.blocked_owed(100U, true));
    credit.on_blocked_lost(100U);
    CHECK(credit.blocked_owed(100U, true));
    credit.on_blocked_sent();
    credit.raise(200U);
    CHECK_FALSE(credit.blocked_owed(150U, true));
    CHECK(credit.blocked_owed(200U, true));
    credit.on_blocked_lost(100U); // the old limit's, superseded
    credit.on_blocked_sent();
    CHECK_FALSE(credit.blocked_owed(200U, true));
}

TEST_CASE("quic receive window: limits, updates, auto-tuning and lost updates", "[net][quic][stream]")
{
    QuicReceiveWindow window;
    window.reset(1000U, 4000U);
    CHECK(window.limit() == 1000U);
    CHECK(window.on_received(1000U));
    CHECK_FALSE(window.on_received(1001U));
    CHECK(window.received() == 1000U);
    window.on_consumed(499U);
    CHECK_FALSE(window.update_owed());
    window.on_consumed(500U);
    CHECK(window.update_owed());
    CHECK(window.take_update(0U, 100U * kMs) == 1500U);
    CHECK_FALSE(window.update_owed());

    // An update within two round trips of the last doubles the window.
    window.on_consumed(1000U);
    REQUIRE(window.update_owed());
    CHECK(window.take_update(150U * kMs, 100U * kMs) == 3000U);
    CHECK(window.window() == 2000U);
    window.on_consumed(2000U);
    CHECK(window.take_update(250U * kMs, 100U * kMs) == 6000U); // up to the maximum
    CHECK(window.window() == 4000U);
    window.on_consumed(4000U);
    CHECK(window.take_update(300U * kMs, 100U * kMs) == 8000U);
    CHECK(window.window() == 4000U);
    // A slow reader keeps the window.
    window.on_consumed(6000U);
    CHECK(window.take_update(1000U * kMs, 100U * kMs) == 10000U);
    CHECK(window.window() == 4000U);

    // A lost update is owed again while it is the latest.
    window.on_update_lost(8000U);
    CHECK_FALSE(window.update_owed());
    window.on_update_lost(10000U);
    CHECK(window.update_owed());
    CHECK(window.take_update(5000U * kMs, 100U * kMs) == 10000U);
    CHECK_FALSE(window.update_owed());
    // Resent at once, within two round trips: the same limit, and the window is not tuned by it.
    window.on_update_lost(10000U);
    CHECK(window.take_update(5001U * kMs, 100U * kMs) == 10000U);
    CHECK(window.window() == 4000U);
    CHECK_FALSE(window.update_owed());

    // A blocked peer gets an update only when it would raise the limit.
    window.on_peer_blocked(10000U);
    CHECK_FALSE(window.update_owed());
    window.on_consumed(6001U);
    CHECK(window.update_owed());
    CHECK(window.take_update(9000U * kMs, 100U * kMs) == 10001U);
    // Blocked at a limit under the latest, named before that update arrived: at its maximum the window cannot tune, so
    // the peer is owed one that raises the limit, and the window stays.
    window.on_consumed(6002U);
    window.on_peer_blocked(10000U);
    CHECK(window.update_owed());
    CHECK(window.take_update(9100U * kMs, 100U * kMs) == 10002U);
    CHECK(window.window() == 4000U);
    window.on_peer_blocked(10000U);
    CHECK_FALSE(window.update_owed()); // nothing read since: no raise

    // Consumption is bounded by the limit and never goes back.
    window.on_consumed(20000U);
    CHECK(window.consumed() == 10002U);
    window.on_consumed(5U);
    CHECK(window.consumed() == 10002U);

    // At its maximum, read at the pace that would double it (an update 100 ms after the last, within two round trips),
    // an update is owed each eighth of the window read (500 of 4000), while that pace holds (an eighth within half a
    // round trip); under the maximum, or slower, each half.
    CHECK(window.step() == 8U);
    CHECK(window.take_update(9120U * kMs, 100U * kMs) == 14002U);
    window.on_consumed(10501U);
    CHECK_FALSE(window.update_owed());
    window.on_consumed(10502U);
    CHECK(window.update_owed());
    CHECK(window.take_update(9130U * kMs, 100U * kMs) == 14502U);
    CHECK(window.window() == 4000U);
    window.on_consumed(11002U);
    CHECK(window.take_update(9200U * kMs, 100U * kMs) == 15002U); // 70 ms: past half a round trip
    CHECK(window.step() == 2U);
    window.on_consumed(12001U);
    CHECK_FALSE(window.update_owed());
    window.on_consumed(13002U);
    CHECK(window.update_owed());

    // Under its maximum a stale block owes nothing and tunes nothing; one at the latest is owed its update.
    QuicReceiveWindow tuned;
    tuned.reset(1000U, 4000U);
    tuned.on_consumed(500U);
    CHECK(tuned.take_update(0U, 100U * kMs) == 1500U);
    tuned.on_consumed(600U);
    tuned.on_peer_blocked(1000U);
    CHECK_FALSE(tuned.update_owed());
    tuned.on_peer_blocked(1500U);
    CHECK(tuned.update_owed());
    CHECK(tuned.take_update(1000U * kMs, 100U * kMs) == 1600U);
    CHECK(tuned.window() == 1000U);
    tuned.on_consumed(1099U); // 499 read: an eighth, not half
    CHECK_FALSE(tuned.update_owed());
    CHECK(tuned.step() == 2U);
    tuned.on_consumed(1100U);
    CHECK(tuned.update_owed());

    QuicReceiveWindow none;
    none.reset(0U, 0U);
    none.on_peer_blocked(0U);
    CHECK_FALSE(none.update_owed());
    CHECK_FALSE(none.on_received(1U));
    QuicReceiveWindow huge;
    huge.reset(kQuicMaxVarint, kQuicMaxVarint);
    huge.on_consumed(kQuicMaxVarint);
    CHECK_FALSE(huge.update_owed()); // the limit cannot pass 2^62 - 1
}

namespace
{
// A peer paced at `rate` bytes a millisecond sends within the latest limit that reached it, 25 ms each way, and never
// says it is blocked; this end reads all that arrives at once and sends each owed update then. Returns the updates.
u64 paced_peer(QuicReceiveWindow& window, u64 rate, u64 ticks)
{
    constexpr usize one_way = 25U; // milliseconds
    u64 data[one_way] = {};        // the end sent one_way ticks ago, arriving now
    u64 updates[one_way] = {};     // the limit sent one_way ticks ago (0: none)
    u64 credit = window.limit();
    u64 sent = 0U;
    u64 count = 0U;
    for (u64 tick = 0U; tick < ticks; ++tick)
    {
        const usize slot = static_cast<usize>(tick % one_way);
        const u64 arrived = data[slot];
        credit = (updates[slot] > credit) ? updates[slot] : credit;
        sent += (credit - sent < rate) ? credit - sent : rate;
        data[slot] = sent;
        REQUIRE(window.on_received(arrived));
        window.on_consumed(arrived);
        updates[slot] = 0U;
        if (window.update_owed())
        {
            updates[slot] = window.take_update(tick * kMs, 2U * one_way * kMs);
            ++count;
        }
    }
    return count;
}
} // namespace

TEST_CASE("quic receive window: at its maximum a peer held by credit that never says it is blocked moves seven eighths "
          "of the window a round trip, with an update each eighth read",
          "[net][quic][stream]")
{
    // 64 KiB over a 50 ms round trip through a link that carries 312 KB in that time: credit, not the link, holds the
    // peer, which reads the window at the pace that would double it. Told each half window read, it moved 55% of the
    // window a round trip; each eighth, at least 85%.
    static constexpr u64 kWindow = 64U << 10U;
    static constexpr u64 kTicks = 4000U; // 80 round trips
    QuicReceiveWindow window;
    window.reset(kWindow, kWindow);
    const u64 updates = paced_peer(window, 6250U, kTicks);
    const u64 per_trip = window.consumed() / (kTicks / 50U);
    INFO("per round trip " << per_trip << ", updates " << updates);
    CHECK(per_trip * 100U >= kWindow * 85U);
    CHECK(updates * (kWindow / 8U) <= window.consumed() + kWindow); // none before an eighth was read
    CHECK(window.window() == kWindow);
}

TEST_CASE("quic stream: delivered whole over a path that loses, reorders and duplicates", "[net][quic][stream]")
{
    const Pattern data;

    struct Packet
    {
        QuicSendChunk chunk;
        u8            bytes[200] = {};
        bool          used = false;
        bool          delivered = false;
    };

    for (u64 seed = 1U; seed <= 20U; ++seed)
    {
        Lcg               random{seed};
        Sender<1024U>     sender;
        Receiver<1024U>   receiver;
        QuicSendCredit    credit;
        QuicReceiveWindow window;
        window.reset(512U, 1024U);
        credit.reset(window.limit());
        Packet packets[kInFlight];
        u64    written = 0U;
        u64    read    = 0U;
        int    steps   = 0;

        while (!(sender.buffer.all_acked() && receiver.buffer.complete()) && steps < 200000)
        {
            ++steps;
            if (written < kTotal)
            {
                const usize want = static_cast<usize>((kTotal - written < 300U) ? kTotal - written : 300U);
                written += sender.buffer.write(data.at(static_cast<usize>(written), want));
                if (written == kTotal)
                {
                    sender.buffer.finish();
                }
            }
            // Send one packet into a free slot.
            Packet& slot = packets[random.next() % kInFlight];
            if (!slot.used)
            {
                const QuicSendChunk chunk = sender.buffer.next(1U + random.next() % 200U, credit.limit());
                if (!chunk.empty())
                {
                    const ConstSpan<u8> view = sender.buffer.bytes_of(chunk);
                    for (usize i = 0U; i < view.size(); ++i)
                    {
                        slot.bytes[i] = view[i];
                    }
                    slot.chunk     = chunk;
                    slot.used      = true;
                    slot.delivered = false;
                    sender.buffer.on_sent(chunk);
                }
            }
            // Deliver, duplicate, lose or acknowledge a packet in any order.
            Packet& pick = packets[random.next() % kInFlight];
            if (pick.used)
            {
                const u64 roll = random.next() % 100U;
                if (roll < 15U)
                {
                    sender.buffer.on_lost(pick.chunk.offset, pick.chunk.length, pick.chunk.fin);
                    pick.used = false;
                }
                else if (roll < 70U)
                {
                    const QuicReceiveResult result = receiver.put(
                        pick.chunk.offset, ConstSpan<u8>(pick.bytes, pick.chunk.length), pick.chunk.fin);
                    REQUIRE(result == QuicReceiveResult::Accepted);
                    REQUIRE(window.on_received(receiver.buffer.received_end()));
                    pick.delivered = true;
                }
                else if (pick.delivered)
                {
                    sender.buffer.on_acked(pick.chunk.offset, pick.chunk.length, pick.chunk.fin);
                    pick.used = false;
                }
            }
            if (random.percent(20U))
            {
                read += drain(receiver);
                window.on_consumed(receiver.buffer.read_offset());
                if (window.update_owed())
                {
                    credit.raise(window.take_update(static_cast<u64>(steps), 10U));
                }
            }
        }
        read += drain(receiver);
        CHECK(read == kTotal);
        CHECK(receiver.buffer.complete());
        CHECK(sender.buffer.all_acked());
        CHECK(sender.buffer.sent_end() == kTotal);
    }
}
