#pragma once

// crd-net -- QUIC byte streams and flow control (4.2a; contract: docs/design/network-foundation.md#quic-streams).
// Sources: RFC 9000 sections 2.2, 4.1, 4.2, 4.5, 7.5, 13.3, 19.6 and 19.8, and RFC 9002 section 5.
//
//   receiving   QuicReceiveBuffer reassembles one stream's or one level's CRYPTO data by offset into the caller's
//               storage, a window of its capacity from the first byte not yet read, with one bit per byte past the
//               contiguous end saying what arrived (data in order sets none): memory is fixed and exact whatever
//               the peer's frames overlap, leave out or repeat.
//               Data past the window, a final size contradicted (section 4.5) and different bytes at an offset
//               already held (section 2.2) are refused, changing nothing.
//   sending     QuicSendBuffer holds what the application wrote until the peer acknowledged it, with one bit per byte
//               for data acknowledged past the acknowledged end (acknowledgements in order set none) and one for
//               lost data: lost data goes again first, lowest offset first, then data
//               never sent within the flow-control limit, and the FIN rides with the last byte (or alone).
//   credit      QuicSendCredit is the limit a peer's MAX_DATA or MAX_STREAM_DATA granted, which only rises, and the
//               DATA_BLOCKED or STREAM_DATA_BLOCKED owed once per limit; QuicReceiveWindow is the limit this side
//               grants, checked on every frame (FLOW_CONTROL_ERROR), updated once half the window was read and
//               doubled up to its maximum when updates come within two round trips (the window keeps pace with the
//               path's bandwidth-delay product), at its maximum and that pace updated each eighth read, the latest
//               value resent when a frame carrying it is lost (13.3).
//   storage     the buffers allocate nothing: each buffer's capacity is a multiple of kQuicStreamChunk, and its
//               bitmaps are quic_stream_bitmap_words(capacity) words each, all the caller's. grow() moves what a
//               buffer holds into larger storage the caller gives, and release() gives the storage up once the buffer
//               holds nothing, keeping its offsets: a buffer without storage (released, or never given any) takes
//               only what needs no room. QuicBufferStore and quic_hold() take that storage from an allocator, one
//               block per buffer doubled as its data needs: a stream's and a CRYPTO level's buffers start small.
//   threads     each object belongs to its connection's thread.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
namespace cont = crd::containers;

inline constexpr usize kQuicStreamChunk = 64U; // a buffer's capacity is a multiple of this: one bitmap word

// The bitmap words a buffer of `capacity` bytes needs: one array for QuicReceiveBuffer, two for QuicSendBuffer.
[[nodiscard]] constexpr usize quic_stream_bitmap_words(usize capacity) noexcept
{
    return capacity / kQuicStreamChunk;
}

// What QuicReceiveBuffer::insert did with a frame's data.
enum class QuicReceiveResult : u8
{
    Accepted,     // stored; data already held or already read is accepted and changes nothing
    BeyondWindow, // ends past the window: FLOW_CONTROL_ERROR for a stream, CRYPTO_BUFFER_EXCEEDED for CRYPTO data
    FinalSize,    // FINAL_SIZE_ERROR (section 4.5)
    Changed,      // other bytes at an offset already held: PROTOCOL_VIOLATION (section 2.2)
};

// One stream's received data, or one encryption level's CRYPTO data, put back in order.
class QuicReceiveBuffer
{
public:
    // Uses `bytes` (a non-zero multiple of kQuicStreamChunk) and `bits` (quic_stream_bitmap_words(bytes.size())
    // words) and forgets everything; false, leaving the buffer without storage, for other sizes.
    bool init(cont::Span<u8> bytes, cont::Span<u64> bits) noexcept;

    // The data of a STREAM or CRYPTO frame at `offset`, `fin` for a STREAM frame with FIN; a RESET_STREAM's final
    // size is insert(final_size, {}, true). Data below read_offset() is not compared, and only data needs room: a
    // FIN or final size alone may lie past the window. A refusal changes nothing.
    [[nodiscard]] QuicReceiveResult insert(u64 offset, cont::ConstSpan<u8> data, bool fin) noexcept;

    // Moves everything held into `bytes` and `bits`, sized as init() takes them and at least as large, and uses them
    // from now on (the old storage is the caller's again, and spans readable() gave are stale); false, changing
    // nothing, for other sizes.
    bool grow(cont::Span<u8> bytes, cont::Span<u64> bits) noexcept;
    // Gives the storage up (the caller's again) once every byte that arrived was read, keeping the offsets: grow()
    // gives it storage again. False, changing nothing, while data is held.
    [[nodiscard]] bool release() noexcept;

    // The bytes from read_offset() that have arrived without a gap, up to the end of the storage: after consume(),
    // a second call gives the rest when they wrap.
    [[nodiscard]] cont::ConstSpan<u8> readable() const noexcept;

    // Copies up to `out.size()` of the bytes that arrived without a gap, from `skip` bytes past read_offset(), across the
    // wrap readable() stops at, and returns how many. Nothing is given up.
    [[nodiscard]] usize copy_contiguous(usize skip, cont::Span<u8> out) const noexcept;

    // Gives up the next `count` bytes that arrived without a gap (at most contiguous_end() - read_offset()), which
    // frees their room.
    void consume(u64 count) noexcept;

    [[nodiscard]] usize capacity() const noexcept { return m_bytes.size(); }
    [[nodiscard]] u64   read_offset() const noexcept { return m_read; }
    [[nodiscard]] u64   contiguous_end() const noexcept { return m_contiguous; }
    // The largest offset plus length received: what flow control counts (section 4.5).
    [[nodiscard]] u64   received_end() const noexcept { return m_received; }
    [[nodiscard]] bool  final_known() const noexcept { return m_final_known; }
    [[nodiscard]] u64   final_size() const noexcept { return m_final; }
    // Every byte up to the final size has been read.
    [[nodiscard]] bool  complete() const noexcept { return m_final_known && m_read == m_final; }

private:
    cont::Span<u8>  m_bytes;
    cont::Span<u64> m_bits;
    u64             m_read       = 0U;
    u64             m_contiguous = 0U;
    u64             m_marked     = 0U; // no bit is set at or above it: data in order sets none
    u64             m_received   = 0U;
    u64             m_final      = 0U;
    bool            m_final_known = false;
};

// A run of a stream's data to send: [offset, offset + length), with the FIN when `fin`. Nothing to send is a
// zero-length chunk without FIN.
struct QuicSendChunk
{
    u64   offset = 0U;
    usize length = 0U;
    bool  fin    = false;

    [[nodiscard]] bool empty() const noexcept { return length == 0U && !fin; }
    // This chunk cut to at most `bytes`, 1 or more: QuicSendBuffer::next() at that bound, whose answer at a smaller
    // bound is the first bytes of its answer at a larger one. A cut chunk ends below the final size: no FIN.
    [[nodiscard]] QuicSendChunk first(usize bytes) const noexcept
    {
        return (length <= bytes) ? *this : QuicSendChunk{offset, bytes, false};
    }
};

// One stream's data to send, or one encryption level's CRYPTO data, held until the peer acknowledged it.
class QuicSendBuffer
{
public:
    // Uses `bytes` (a non-zero multiple of kQuicStreamChunk), `acked` and `lost` (quic_stream_bitmap_words(
    // bytes.size()) words each) and forgets everything; false, leaving the buffer without storage, for other sizes.
    bool init(cont::Span<u8> bytes, cont::Span<u64> acked, cont::Span<u64> lost) noexcept;

    // Appends as much of `data` as there is room for and returns the bytes taken: none after finish().
    [[nodiscard]] usize write(cont::ConstSpan<u8> data) noexcept;
    // Moves everything held into `bytes`, `acked` and `lost`, sized as init() takes them and at least as large, and
    // uses them from now on (the old storage is the caller's again); false, changing nothing, for other sizes.
    bool grow(cont::Span<u8> bytes, cont::Span<u64> acked, cont::Span<u64> lost) noexcept;
    // Gives the storage up (the caller's again) once everything written was acknowledged, keeping the offsets: grow()
    // gives it storage again. False, changing nothing, while data is owed.
    [[nodiscard]] bool release() noexcept;
    // The stream ends after what was written (a FIN to send).
    void finish() noexcept;
    // Only the first `reliable` bytes (at most written_end()) are still owed, and no FIN: what lies above is never sent
    // again and acknowledgements of it mean nothing. all_acked() then speaks of those bytes alone. May be repeated
    // with a smaller size.
    void truncate(u64 reliable) noexcept;

    // The next data to send, at most `max_bytes` of it: the lowest lost data first, then data never sent, which stays
    // below `fresh_limit` (the stream's flow-control limit; kQuicMaxVarint for CRYPTO data). A chunk never wraps the
    // storage, and the FIN rides on a chunk ending at the final size, or alone when only it is owed. A smaller
    // `max_bytes`, 1 or more, gives this answer's first bytes (QuicSendChunk::first).
    [[nodiscard]] QuicSendChunk next(usize max_bytes, u64 fresh_limit) const noexcept;
    // The bytes of a chunk next() gave.
    [[nodiscard]] cont::ConstSpan<u8> bytes_of(const QuicSendChunk& chunk) const noexcept;
    // The chunk went into a packet.
    void on_sent(const QuicSendChunk& chunk) noexcept;

    // A packet carrying [offset, offset + length), with the FIN when `fin`, was acknowledged or declared lost. Only
    // data that was sent and not yet acknowledged changes; a loss after an acknowledgement of the same bytes (a
    // spurious one, or another copy) changes nothing.
    void on_acked(u64 offset, usize length, bool fin) noexcept;
    void on_lost(u64 offset, usize length, bool fin) noexcept;

    [[nodiscard]] usize capacity() const noexcept { return m_bytes.size(); }
    // The room write() has: the capacity less the bytes written and not yet acknowledged without a gap.
    [[nodiscard]] usize room() const noexcept;
    [[nodiscard]] u64   written_end() const noexcept { return m_written; }
    // The end of the data ever sent: what flow control counts.
    [[nodiscard]] u64   sent_end() const noexcept { return m_sent; }
    // Everything below it is acknowledged.
    [[nodiscard]] u64   acked_end() const noexcept { return m_acked; }
    [[nodiscard]] u64   lost_bytes() const noexcept { return m_lost_bytes; }
    [[nodiscard]] bool  finished() const noexcept { return m_finished; }
    // Lost data, data never sent or a FIN is waiting (data may still wait on flow control).
    [[nodiscard]] bool  pending() const noexcept;
    // Every byte and the FIN were acknowledged.
    [[nodiscard]] bool  all_acked() const noexcept { return m_fin_acked && m_acked == m_written; }

private:
    [[nodiscard]] bool fin_owed() const noexcept { return m_finished && !m_fin_acked && (!m_fin_sent || m_fin_lost); }

    cont::Span<u8>  m_bytes;
    cont::Span<u64> m_acked_bits;
    cont::Span<u64> m_lost_bits;
    u64             m_written    = 0U;
    u64             m_sent       = 0U;
    u64             m_acked      = 0U;
    u64             m_acked_marked = 0U; // no acknowledged bit is set at or above it: in-order acks set none
    u64             m_lost_bytes = 0U;
    mutable u64 m_lost_low = 0U; // no lost byte lies below it: next() and a resend move it up to what remains
    bool            m_finished   = false;
    bool            m_fin_sent   = false;
    bool            m_fin_lost   = false;
    bool            m_fin_acked  = false;
};

// One buffer's storage from an allocator: a block of its bitmaps, then its `bytes`; no block for a buffer without
// storage.
struct QuicBufferStore
{
    u64* block = nullptr;
    u32 bytes = 0U;
};

// The bytes a store holds for a buffer with `maps` bitmaps (1 receiving, 2 sending).
[[nodiscard]] constexpr usize quic_store_bytes(const QuicBufferStore& store, usize maps) noexcept
{
    return (store.block != nullptr) ? usize{store.bytes} + (quic_stream_bitmap_words(store.bytes) * 8U * maps) : 0U;
}

// A block for a buffer of `bytes` (a multiple of kQuicStreamChunk) with `maps` bitmaps, or null when the allocator
// refuses it.
[[nodiscard]] u64* quic_buffer_block(memory::IAllocator& allocator, usize bytes, usize maps) noexcept;

// Room in `buffer` for the data to `end` when that is at most `limit` bytes past its read offset (data ending further
// is left for the buffer to refuse, and takes nothing): lacking the room, the buffer moves into a new block of
// `store`'s, its capacity doubled until it fits (from `first` bytes, a multiple of kQuicStreamChunk, without
// storage) and at most `limit`, and the old block goes back. `taken` counts the blocks taken. False, changing nothing,
// when the allocator refuses.
[[nodiscard]] bool quic_hold(memory::IAllocator& allocator, QuicReceiveBuffer& buffer, QuicBufferStore& store, u64 end,
                             u32 limit, u32& taken, u32 first = static_cast<u32>(kQuicStreamChunk)) noexcept;
// The same for `more` bytes to write past what `buffer` still owes, at most `limit` in all.
[[nodiscard]] bool quic_hold(memory::IAllocator& allocator, QuicSendBuffer& buffer, QuicBufferStore& store, u64 more,
                             u32 limit, u32& taken, u32 first = static_cast<u32>(kQuicStreamChunk)) noexcept;

// The flow-control limit a peer granted this side: a stream's (initial_max_stream_data_* then MAX_STREAM_DATA) or
// the connection's (initial_max_data then MAX_DATA).
class QuicSendCredit
{
public:
    void reset(u64 limit) noexcept;

    // A MAX_DATA or MAX_STREAM_DATA value: a smaller one than the limit changes nothing (section 4.1).
    void raise(u64 limit) noexcept;
    [[nodiscard]] u64 limit() const noexcept { return m_limit; }
    // The credit left once `used` bytes (QuicSendBuffer::sent_end, or the connection's sum) were sent.
    [[nodiscard]] u64 available(u64 used) const noexcept { return (used < m_limit) ? m_limit - used : 0U; }

    // A DATA_BLOCKED or STREAM_DATA_BLOCKED naming limit() is owed: data `waiting` and the limit reached by `used`,
    // once per limit (section 4.1).
    [[nodiscard]] bool blocked_owed(u64 used, bool waiting) const noexcept;
    void               on_blocked_sent() noexcept;
    // A packet carrying a blocked frame naming `limit` was lost: owed again while that is still the limit.
    void               on_blocked_lost(u64 limit) noexcept;

private:
    u64  m_limit        = 0U;
    u64  m_blocked_at   = 0U;
    bool m_blocked_sent = false;
};

// The flow-control limit this side grants a peer: a stream's or the connection's (sections 4.1 and 4.2).
class QuicReceiveWindow
{
public:
    // Grants `window` bytes, tuned up to `max_window` (at least `window`; a stream's receive buffer holds it).
    void reset(u64 window, u64 max_window) noexcept;

    // The peer's data reached `end` (a stream's QuicReceiveBuffer::received_end, or the connection's sum of them):
    // false past the limit, FLOW_CONTROL_ERROR.
    [[nodiscard]] bool on_received(u64 end) noexcept;
    // The application has read up to `consumed` (a stream's read_offset, or the connection's sum; a reset stream
    // counts as read to its final size).
    void on_consumed(u64 consumed) noexcept;
    // The peer said it is blocked at `limit` (DATA_BLOCKED or STREAM_DATA_BLOCKED): an update is owed if it would raise
    // the limit. A limit under the latest was named before the update that raised it arrived, which is on its way or,
    // lost, owed again by its loss: under the window's maximum that one owes nothing, so it neither resends an update
    // nor doubles the window. At the maximum the window cannot tune, and the peer is starved while that update
    // travels: the read since it is owed at once (a fixed window's rate rests on it: 51% of the window a round trip
    // without, 90% with).
    void on_peer_blocked(u64 limit) noexcept;

    // An update (MAX_DATA or MAX_STREAM_DATA) is owed: half the window read since the latest (an eighth at its
    // maximum while read at the pace that would double it), the peer blocked, or the latest update lost.
    [[nodiscard]] bool update_owed() const noexcept;
    // Settles the owed update and returns its limit, the consumed bytes plus the window; when the last update was
    // taken less than two `rtt_ns` (the smoothed RTT) before `now_ns` (half a round trip after an eighth step), the
    // window doubles first, up to its maximum.
    // An update owed only because the latest was lost returns that limit unchanged and tunes nothing.
    [[nodiscard]] u64  take_update(u64 now_ns, u64 rtt_ns) noexcept;
    // A packet carrying an update of `limit` was lost: owed again while that is still the latest (section 13.3).
    void               on_update_lost(u64 limit) noexcept;

    // An update is owed each 1/step() of the window read: 2, or 8 at the maximum while read at the doubling pace.
    [[nodiscard]] u64 step() const noexcept;
    [[nodiscard]] u64 limit() const noexcept { return m_limit; }
    [[nodiscard]] u64 window() const noexcept { return m_window; }
    [[nodiscard]] u64 received() const noexcept { return m_received; }
    [[nodiscard]] u64 consumed() const noexcept { return m_consumed; }

private:
    [[nodiscard]] bool raise_owed() const noexcept; // an update that raises the limit is owed

    u64  m_window     = 0U;
    u64  m_max_window = 0U;
    u64  m_limit      = 0U;
    u64  m_received   = 0U;
    u64  m_consumed   = 0U;
    u64  m_updated_ns = 0U;
    bool m_updated    = false; // an update was taken (m_updated_ns is its time)
    bool m_paced      = false; // and it came at the pace that doubles a window (take_update)
    bool m_blocked    = false;
    bool m_lost       = false;
};

} // namespace crd::net
