#pragma once

// crd-net tests -- the stream pattern the QUIC stream tests write and check (test_quic_stream_set.cpp and
// test_quic_connection.cpp).

#include <crd/net/quic_stream_set.hpp>

#include <catch2/catch_test_macros.hpp>

namespace crd::net::testing
{
// The byte at `offset` of a stream carrying pattern `pattern_id`.
inline u8 pattern(u64 pattern_id, u64 offset)
{
    return static_cast<u8>((offset * 31U) + (pattern_id * 7U) + (offset >> 8U));
}

// Fails at the first byte of `data`, read at stream offset `offset`, that is not pattern `pattern_id`. Every byte is
// compared, as one assertion a read: an assertion a byte made the 32 MiB congestion transfers 1.1 billion of them.
// Decomposed comparisons report it, never a streamed message: the hosts' noexcept callbacks call this, and a message
// stream's inline operators may throw (clang-tidy's bugprone-exception-escape).
inline void require_pattern(containers::ConstSpan<u8> data, u64 pattern_id, u64 offset)
{
    usize at = 0U;
    while (at < data.size() && data[at] == pattern(pattern_id, offset + at))
    {
        ++at;
    }
    if (at != data.size())
    {
        // The wrong byte against the pattern's, then its stream offset against the read's end.
        CHECK(u32{data[at]} == u32{pattern(pattern_id, offset + at)});
        REQUIRE(offset + at == offset + data.size());
    }
    SUCCEED();
}

// Reads everything readable on `id`, checking the pattern from `offset` and adding the bytes 0-RTT carried to
// `early` when given; true once the FIN was read (or before).
inline bool drain(QuicStreamSet& set, u64 id, u64& offset, u64 pattern_id, u64* early = nullptr)
{
    if (set.recv_state(id) == QuicRecvState::DataRead)
    {
        return true;
    }
    for (QuicStreamRead read = set.peek(id);; read = set.peek(id))
    {
        require_pattern(read.data, pattern_id, offset);
        offset += read.data.size();
        if (early != nullptr)
        {
            *early += read.early_bytes;
        }
        REQUIRE(set.consume(id, read.data.size()) == QuicStreamError::None);
        if (read.fin)
        {
            return true;
        }
        if (read.data.empty())
        {
            return false;
        }
    }
}

// Writes the pattern from `offset` up to `until`, with the FIN there when `fin`; true once all of it was taken.
inline bool write_pattern(QuicStreamSet& set, u64 id, u64& offset, u64 until, u64 pattern_id, bool fin = true)
{
    u8 chunk[1024];
    for (;;)
    {
        const usize want = static_cast<usize>((until - offset < sizeof(chunk)) ? until - offset : sizeof(chunk));
        for (usize at = 0U; at < want; ++at)
        {
            chunk[at] = pattern(pattern_id, offset + at);
        }
        usize taken = 0U;
        const QuicStreamError error =
            set.write(id, containers::ConstSpan<u8>(chunk, want), fin && offset + want == until, taken);
        if (error == QuicStreamError::Ended)
        {
            return true; // finished before
        }
        REQUIRE(error == QuicStreamError::None);
        offset += taken;
        if (taken < want)
        {
            return false;
        }
        if (offset == until)
        {
            return true;
        }
    }
}
} // namespace crd::net::testing
