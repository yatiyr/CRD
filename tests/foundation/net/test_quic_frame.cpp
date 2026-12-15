// crd-net -- QUIC frames (4.2a; docs/design/network-foundation.md#quic-frames): RFC 9001's appendix A payloads read
// and written byte for byte, every frame kind through a round trip in its shortest encoding, every refusal of
// sections 12.4 and 19 with nothing consumed, ACK ranges against a reference walk, ACK_RECEIVE_TIMESTAMPS
// (draft-ietf-quic-receive-ts-04) byte for byte with its section 8 examples, reordered reports round tripped and every
// bound the draft sets refused, OBSERVED_ADDRESS (draft-ietf-quic-address-discovery-01) byte for byte for both families, RFC 10069's
// multipath frames byte for byte with their path ID bounds, and the frame placement table of section 12.4 restated.

#include "ingress_fixture.hpp"
#include "quic_vectors.hpp"

#include <crd/containers/array.hpp>
#include <crd/net/quic_frame.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <random>

namespace
{
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::containers::WireReader;
using namespace crd::net;
using namespace crd::net::testing;
using namespace crd::quic_vectors;

constexpr u8 kToken[3]       = {0xA1, 0xA2, 0xA3};
constexpr u8 kData[5]        = {0x10, 0x20, 0x30, 0x40, 0x50};
constexpr u8 kId[8]          = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7};
constexpr u8 kReset[16]      = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                                0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};
constexpr u8 kPath[8]        = {0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58};
constexpr u8 kReason[4]      = {'b', 'y', 'e', '!'};
constexpr u8 kZeros[3]       = {}; // what a PADDING frame reads as
constexpr u8 kIpv4[4]        = {198, 51, 100, 7};
constexpr u8 kIpv6[16]       = {0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x12, 0x34};

bool same_frame(const QuicFrame& a, const QuicFrame& b)
{
    return a.kind == b.kind && a.stream_id == b.stream_id && a.offset == b.offset && a.value == b.value &&
           a.error_code == b.error_code && a.frame_type == b.frame_type && a.sequence == b.sequence &&
           a.retire_prior_to == b.retire_prior_to && same(a.data, b.data) && same(a.reset_token, b.reset_token) &&
           a.fin == b.fin && a.to_end == b.to_end && a.bidirectional == b.bidirectional &&
           a.application == b.application && a.path_id == b.path_id && a.backup == b.backup &&
           a.frequency.threshold == b.frequency.threshold &&
           a.frequency.max_ack_delay_us == b.frequency.max_ack_delay_us &&
           a.frequency.reordering == b.frequency.reordering;
}

// One frame of every kind write_quic_frame writes, each with its fields away from zero.
crd::containers::Array<QuicFrame> every_frame()
{
    crd::containers::Array<QuicFrame> frames;
    const auto add = [&](QuicFrameKind kind) -> QuicFrame&
    {
        QuicFrame frame;
        frame.kind = kind;
        frames.push_back(frame);
        return frames.back();
    };
    add(QuicFrameKind::Padding).data = ConstSpan<u8>(kZeros, sizeof(kZeros));
    add(QuicFrameKind::Ping);
    {
        QuicFrame& f = add(QuicFrameKind::ResetStream);
        f.stream_id = 4U;
        f.error_code = 0x1234U;
        f.value = 1U << 20U;
    }
    {
        QuicFrame& f = add(QuicFrameKind::StopSending);
        f.stream_id = 8U;
        f.error_code = 77U;
    }
    {
        QuicFrame& f = add(QuicFrameKind::Crypto);
        f.offset = 1500U;
        f.data = ConstSpan<u8>(kData, sizeof(kData));
    }
    add(QuicFrameKind::NewToken).data = ConstSpan<u8>(kToken, sizeof(kToken));
    for (u8 bits = 0U; bits < 8U; ++bits)
    {
        QuicFrame& f = add(QuicFrameKind::Stream);
        f.stream_id = 0x3FU + bits;
        f.offset = (bits & kQuicStreamBitOffset) != 0U ? 70000U : 0U;
        f.to_end = (bits & kQuicStreamBitLength) == 0U;
        f.fin = (bits & kQuicStreamBitFin) != 0U;
        f.data = ConstSpan<u8>(kData, bits % 2U == 0U ? sizeof(kData) : 0U);
    }
    add(QuicFrameKind::MaxData).value = crd::net::kQuicMaxVarint;
    {
        QuicFrame& f = add(QuicFrameKind::MaxStreamData);
        f.stream_id = 2U;
        f.value = 65536U;
    }
    for (const bool bidirectional : {true, false})
    {
        QuicFrame& limit = add(QuicFrameKind::MaxStreams);
        limit.bidirectional = bidirectional;
        limit.value = kQuicMaxStreams;
        QuicFrame& blocked = add(QuicFrameKind::StreamsBlocked);
        blocked.bidirectional = bidirectional;
        blocked.value = 100U;
    }
    add(QuicFrameKind::DataBlocked).value = 16384U;
    {
        QuicFrame& f = add(QuicFrameKind::StreamDataBlocked);
        f.stream_id = 6U;
        f.value = 1U;
    }
    {
        QuicFrame& f = add(QuicFrameKind::NewConnectionId);
        f.sequence = 9U;
        f.retire_prior_to = 9U;
        f.data = ConstSpan<u8>(kId, sizeof(kId));
        f.reset_token = ConstSpan<u8>(kReset, sizeof(kReset));
    }
    add(QuicFrameKind::RetireConnectionId).sequence = 3U;
    add(QuicFrameKind::PathChallenge).data = ConstSpan<u8>(kPath, sizeof(kPath));
    add(QuicFrameKind::PathResponse).data = ConstSpan<u8>(kPath, sizeof(kPath));
    for (const bool application : {false, true})
    {
        QuicFrame& f = add(QuicFrameKind::ConnectionClose);
        f.application = application;
        f.error_code = application ? 0x4000U : static_cast<u64>(QuicTransportError::ProtocolViolation);
        f.frame_type = application ? 0U : 0x06U;
        f.data = ConstSpan<u8>(kReason, sizeof(kReason));
    }
    add(QuicFrameKind::HandshakeDone);
    for (const bool to_end : {false, true})
    {
        QuicFrame& f = add(QuicFrameKind::Datagram);
        f.to_end = to_end;
        f.data = ConstSpan<u8>(kData, sizeof(kData));
    }
    {
        QuicFrame& f = add(QuicFrameKind::ObservedAddress);
        f.sequence = 70000U;
        f.data = ConstSpan<u8>(kIpv4, sizeof(kIpv4));
        f.value = 65535U;
    }
    {
        QuicFrame& f = add(QuicFrameKind::ObservedAddress);
        f.sequence = 1U;
        f.data = ConstSpan<u8>(kIpv6, sizeof(kIpv6));
        f.value = 443U;
    }
    {
        QuicFrame& f = add(QuicFrameKind::PathAbandon);
        f.path_id = kQuicMaxPathId;
        f.error_code = static_cast<u64>(QuicTransportError::NoCidAvailableForPath);
    }
    for (const bool backup : {false, true})
    {
        QuicFrame& f = add(QuicFrameKind::PathStatus);
        f.path_id = 5U;
        f.sequence = backup ? 70000U : 1U;
        f.backup = backup;
    }
    {
        QuicFrame& f = add(QuicFrameKind::PathNewConnectionId);
        f.path_id = 300U;
        f.sequence = 4U;
        f.retire_prior_to = 2U;
        f.data = ConstSpan<u8>(kId, sizeof(kId));
        f.reset_token = ConstSpan<u8>(kReset, sizeof(kReset));
    }
    {
        QuicFrame& f = add(QuicFrameKind::PathRetireConnectionId);
        f.path_id = 1U;
        f.sequence = 9U;
    }
    add(QuicFrameKind::MaxPathId).value = kQuicMaxPathId;
    add(QuicFrameKind::PathsBlocked).value = 16U;
    {
        QuicFrame& f = add(QuicFrameKind::PathCidsBlocked);
        f.path_id = 2U;
        f.sequence = 3U;
    }
    {
        QuicFrame& f = add(QuicFrameKind::AckFrequency);
        f.sequence = 70000U;
        f.frequency = {.threshold = 9U, .max_ack_delay_us = 40000U, .reordering = 3U};
    }
    add(QuicFrameKind::ImmediateAck);
    return frames;
}

QuicTransportError read_one(ConstSpan<u8> bytes, QuicFrame& frame, usize& consumed)
{
    WireReader in(bytes);
    const QuicTransportError error = read_quic_frame(in, frame);
    consumed = in.consumed();
    return error;
}

// ---- RFC 9001's payloads ----

TEST_CASE("QUIC frames: RFC 9001's Initial payloads read and write byte for byte", "[net][quic-frame]")
{
    u8 client[300] = {};
    const usize client_bytes = hex(kClientCryptoFrame, client);
    WireReader in(ConstSpan<u8>(client, client_bytes));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(in.done());
    CHECK(frame.kind == QuicFrameKind::Crypto);
    CHECK(frame.offset == 0U);
    CHECK(frame.data.size() == 241U);
    CHECK(frame.data.data() == client + 4U); // a view into the payload
    u8 written[300] = {};
    REQUIRE(write_quic_frame(frame, Span<u8>(written, sizeof(written))) == client_bytes);
    CHECK(same(ConstSpan<u8>(written, client_bytes), ConstSpan<u8>(client, client_bytes)));

    u8 server[120] = {};
    const usize server_bytes = hex(kServerPayload, server);
    WireReader payload(ConstSpan<u8>(server, server_bytes));
    REQUIRE(read_quic_frame(payload, frame) == QuicTransportError::NoError);
    REQUIRE(frame.kind == QuicFrameKind::Ack);
    CHECK(frame.ack.largest == 0U);
    CHECK(frame.ack.delay == 0U);
    CHECK(frame.ack.range_count == 0U);
    CHECK(frame.ack.first_range == 0U);
    CHECK_FALSE(frame.ack.ecn);
    QuicAckRanges ranges(frame.ack);
    QuicAckRange range;
    REQUIRE(ranges.next(range));
    CHECK(range.smallest == 0U);
    CHECK(range.largest == 0U);
    CHECK_FALSE(ranges.next(range));
    const QuicAckRange acked[1] = {{0U, 0U}};
    REQUIRE(write_quic_ack(ConstSpan<QuicAckRange>(acked, 1U), 0U, nullptr, Span<u8>(written, sizeof(written))) == 5U);
    CHECK(same(ConstSpan<u8>(written, 5U), ConstSpan<u8>(server, 5U)));

    REQUIRE(read_quic_frame(payload, frame) == QuicTransportError::NoError);
    CHECK(frame.kind == QuicFrameKind::Crypto);
    CHECK(frame.data.size() == 0x5AU);
    CHECK(payload.done());
}

// ---- Round trips ----

TEST_CASE("QUIC frames: every kind round trips in its shortest encoding", "[net][quic-frame]")
{
    for (const QuicFrame& frame : every_frame())
    {
        const usize bytes = quic_frame_bytes(frame);
        REQUIRE(bytes != 0U);
        u8 out[128] = {};
        REQUIRE(write_quic_frame(frame, Span<u8>(out, sizeof(out))) == bytes);
        // One byte short writes nothing.
        u8 short_out[128];
        std::memset(short_out, 0xEE, sizeof(short_out));
        CHECK(write_quic_frame(frame, Span<u8>(short_out, bytes - 1U)) == 0U);
        bool untouched = true;
        for (const u8 byte : short_out)
        {
            untouched = untouched && byte == 0xEEU;
        }
        CHECK(untouched);

        QuicFrame read;
        usize consumed = 0U;
        REQUIRE(read_one(ConstSpan<u8>(out, bytes), read, consumed) == QuicTransportError::NoError);
        CHECK(consumed == bytes);
        CHECK(same_frame(read, frame));
        CHECK(quic_frame_bytes(read) == bytes);
    }
}

TEST_CASE("QUIC frames: a run of PADDING is one frame and the next frame follows it", "[net][quic-frame]")
{
    const u8 payload[5] = {0x00, 0x00, 0x00, 0x01, 0x00};
    WireReader in(ConstSpan<u8>(payload, sizeof(payload)));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(frame.kind == QuicFrameKind::Padding);
    CHECK(frame.data.size() == 3U);
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(frame.kind == QuicFrameKind::Ping);
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(frame.data.size() == 1U);
    CHECK(in.done());

    QuicFrame padding;
    padding.kind = QuicFrameKind::Padding;
    CHECK(quic_frame_bytes(padding) == 0U); // an empty PADDING frame is refused
    u8 out[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    padding.data = ConstSpan<u8>(kData, 3U);
    REQUIRE(write_quic_frame(padding, Span<u8>(out, sizeof(out))) == 3U);
    CHECK((out[0] == 0U && out[1] == 0U && out[2] == 0U && out[3] == 0xFFU));
}

// ---- Refusals ----

TEST_CASE("QUIC frames: every truncation is FRAME_ENCODING_ERROR and consumes nothing", "[net][quic-frame]")
{
    for (const QuicFrame& frame : every_frame())
    {
        // Frames without a length end where the packet does, so no cut of theirs is malformed.
        if (frame.to_end || frame.kind == QuicFrameKind::Padding)
        {
            continue;
        }
        u8 out[128] = {};
        const usize bytes = write_quic_frame(frame, Span<u8>(out, sizeof(out)));
        REQUIRE(bytes != 0U);
        for (usize cut = 1U; cut < bytes; ++cut)
        {
            QuicFrame read;
            usize consumed = 99U;
            CHECK(read_one(ConstSpan<u8>(out, cut), read, consumed) == QuicTransportError::FrameEncodingError);
            CHECK(consumed == 0U);
        }
    }
}

TEST_CASE("QUIC frames: unknown and longer-encoded types and section 19's bounds are refused", "[net][quic-frame]")
{
    struct Case
    {
        const char*        bytes;
        QuicTransportError error;
    };
    const Case cases[] = {
        {"20", QuicTransportError::FrameEncodingError},             // past IMMEDIATE_ACK (0x1f)
        {"2f", QuicTransportError::FrameEncodingError},
        {"32", QuicTransportError::FrameEncodingError},             // past RFC 9221's DATAGRAM
        {"4001", QuicTransportError::ProtocolViolation},            // PING in two bytes
        {"800000", QuicTransportError::FrameEncodingError},         // a truncated four-byte type
        {"0200000001", QuicTransportError::FrameEncodingError},     // first range 1 above largest 0
        {"02050001040000", QuicTransportError::FrameEncodingError}, // a range after one ending at packet 1
        {"02050001010201", QuicTransportError::FrameEncodingError}, // a second range running below packet 0
        {"0600", QuicTransportError::FrameEncodingError},           // CRYPTO without a length
        {"06ffffffffffffffff0100", QuicTransportError::FrameEncodingError}, // CRYPTO past 2^62 - 1
        {"0e00ffffffffffffffff0100", QuicTransportError::FrameEncodingError}, // STREAM: offset 2^62 - 1, 1 byte
        {"0700", QuicTransportError::FrameEncodingError},                   // an empty NEW_TOKEN token
        {"12d000000000000001", QuicTransportError::FrameEncodingError},     // MAX_STREAMS 2^60 + 1
        {"17d000000000000001", QuicTransportError::FrameEncodingError},     // STREAMS_BLOCKED 2^60 + 1
        {"18010000", QuicTransportError::FrameEncodingError},               // NEW_CONNECTION_ID, empty ID
        {"180102" "08c0c1c2c3c4c5c6c7" "0102030405060708090a0b0c0d0e0f10",
         QuicTransportError::FrameEncodingError},                           // retire prior to above sequence
        {"180100" "15c0c1c2c3c4c5c6c7c0c1c2c3c4c5c6c7c0c1c2c3c4" "0102030405060708090a0b0c0d0e0f10",
         QuicTransportError::FrameEncodingError},                           // a 21-byte ID
        {"1a01020304050607", QuicTransportError::FrameEncodingError},       // 7 bytes of path data
        {"1c0a0605626f", QuicTransportError::FrameEncodingError},           // a reason past the packet
        {"3106aabbcc", QuicTransportError::FrameEncodingError},             // a DATAGRAM past the packet
        {"809f81a800", QuicTransportError::FrameEncodingError},             // past OBSERVED_ADDRESS's two types
        {"809f81a500", QuicTransportError::FrameEncodingError},             // below them
        {"c0000000009f81a600c633640701bb", QuicTransportError::ProtocolViolation}, // its type in eight bytes
        {"7e7400", QuicTransportError::FrameEncodingError},                 // between RFC 10069's types
        {"7e7d0000", QuicTransportError::FrameEncodingError},               // past them
        {"7e75c000000100000000" "00", QuicTransportError::ProtocolViolation}, // PATH_ABANDON of path 2^32
        {"7e7ac000000100000000", QuicTransportError::ProtocolViolation},      // MAX_PATH_ID 2^32
        {"7e7bc000000100000000", QuicTransportError::ProtocolViolation},      // PATHS_BLOCKED 2^32
        {"7e7cc000000100000000" "00", QuicTransportError::ProtocolViolation}, // PATH_CIDS_BLOCKED of path 2^32
        {"3ec000000100000000" "00000000", QuicTransportError::ProtocolViolation}, // PATH_ACK of path 2^32
        {"3e0100000001", QuicTransportError::FrameEncodingError},             // PATH_ACK: first range above largest
        {"7e78010102" "08c0c1c2c3c4c5c6c7" "0102030405060708090a0b0c0d0e0f10",
         QuicTransportError::FrameEncodingError},                             // retire prior to above sequence
        {"7e7801000000", QuicTransportError::FrameEncodingError},             // PATH_NEW_CONNECTION_ID, empty ID
        {"403e0100000000", QuicTransportError::ProtocolViolation},            // PATH_ACK's type in two bytes
    };
    for (const Case& test : cases)
    {
        u8 bytes[64] = {};
        crd::containers::Array<char> text;
        for (const char* c = test.bytes; *c != '\0'; ++c)
        {
            if (*c != ' ')
            {
                text.push_back(*c);
            }
        }
        text.push_back('\0');
        const usize size = hex(text.data(), bytes);
        QuicFrame frame;
        usize consumed = 99U;
        INFO(test.bytes);
        CHECK(read_one(ConstSpan<u8>(bytes, size), frame, consumed) == test.error);
        CHECK(consumed == 0U);
    }
}

TEST_CASE("QUIC frames: writers refuse what no reader would accept", "[net][quic-frame]")
{
    const auto refused = [](const QuicFrame& frame)
    {
        u8 out[64] = {0xEE};
        return quic_frame_bytes(frame) == 0U && write_quic_frame(frame, Span<u8>(out, sizeof(out))) == 0U &&
               out[0] == 0xEEU;
    };
    QuicFrame frame;
    frame.kind = QuicFrameKind::Ack;
    CHECK(refused(frame)); // ACK frames are write_quic_ack's
    frame.kind = QuicFrameKind::MaxData;
    frame.value = crd::net::kQuicMaxVarint + 1U;
    CHECK(refused(frame));
    frame.kind = QuicFrameKind::MaxStreams;
    frame.value = kQuicMaxStreams + 1U;
    CHECK(refused(frame));
    frame = QuicFrame{};
    frame.kind = QuicFrameKind::NewToken;
    CHECK(refused(frame));
    frame.kind = QuicFrameKind::Crypto;
    frame.offset = crd::net::kQuicMaxVarint;
    frame.data = ConstSpan<u8>(kData, 1U);
    CHECK(refused(frame));
    frame.kind = QuicFrameKind::Stream;
    CHECK(refused(frame));
    frame = QuicFrame{};
    frame.kind = QuicFrameKind::PathChallenge;
    frame.data = ConstSpan<u8>(kPath, 7U);
    CHECK(refused(frame));
    frame = QuicFrame{};
    frame.kind = QuicFrameKind::NewConnectionId;
    frame.data = ConstSpan<u8>(kId, sizeof(kId));
    frame.reset_token = ConstSpan<u8>(kReset, 15U);
    CHECK(refused(frame));
    frame.reset_token = ConstSpan<u8>(kReset, sizeof(kReset));
    frame.retire_prior_to = 1U;
    CHECK(refused(frame));
    frame.retire_prior_to = 0U;
    frame.data = ConstSpan<u8>{};
    CHECK(refused(frame));
    frame.kind = QuicFrameKind::ConnectionClose;
    frame.error_code = crd::net::kQuicMaxVarint + 1U;
    CHECK(refused(frame));
    // RFC 10069: PATH_ACK frames are write_quic_path_ack's, and no path ID or maximum passes 2^32 - 1.
    frame = QuicFrame{};
    frame.kind = QuicFrameKind::PathAck;
    CHECK(refused(frame));
    for (const QuicFrameKind kind : {QuicFrameKind::PathAbandon, QuicFrameKind::PathStatus,
                                     QuicFrameKind::PathRetireConnectionId, QuicFrameKind::PathCidsBlocked})
    {
        frame = QuicFrame{};
        frame.kind = kind;
        frame.path_id = kQuicMaxPathId + 1U;
        CHECK(refused(frame));
        frame.path_id = kQuicMaxPathId;
        CHECK_FALSE(refused(frame));
    }
    for (const QuicFrameKind kind : {QuicFrameKind::MaxPathId, QuicFrameKind::PathsBlocked})
    {
        frame = QuicFrame{};
        frame.kind = kind;
        frame.value = kQuicMaxPathId + 1U;
        CHECK(refused(frame));
    }
    frame = QuicFrame{};
    frame.kind = QuicFrameKind::PathNewConnectionId;
    frame.data = ConstSpan<u8>(kId, sizeof(kId));
    frame.reset_token = ConstSpan<u8>(kReset, sizeof(kReset));
    frame.path_id = kQuicMaxPathId + 1U;
    CHECK(refused(frame));
    frame.path_id = 0U;
    frame.retire_prior_to = 1U;
    CHECK(refused(frame));
    frame.retire_prior_to = 0U;
    frame.reset_token = ConstSpan<u8>(kReset, 15U);
    CHECK(refused(frame));
}

// ---- ACK ranges ----

TEST_CASE("QUIC frames: ACK ranges round trip against a reference set and refuse bad orders", "[net][quic-frame]")
{
    std::mt19937_64 random(0xA11CE5U);
    for (int round = 0; round < 2000; ++round)
    {
        // Ranges built from the top down with gaps of at least one unacknowledged packet number.
        crd::containers::Array<QuicAckRange> ranges;
        u64 top = (round % 3 == 0) ? crd::net::kQuicMaxVarint : (random() % 100000U) + 40U;
        const usize count = 1U + static_cast<usize>(random() % 12U);
        for (usize index = 0U; index < count; ++index)
        {
            const u64 length = random() % 5U;
            if (top < length)
            {
                break;
            }
            ranges.push_back(QuicAckRange{top - length, top});
            const u64 gap = 2U + random() % 7U;
            if (top - length < gap)
            {
                break;
            }
            top = top - length - gap;
        }
        const EcnCounts counts{random() % 1000U, random() % 1000U, random() % 1000U};
        const EcnCounts* ecn = (round % 2 == 0) ? &counts : nullptr;
        const u64 delay = random() % 70000U;
        const ConstSpan<QuicAckRange> view(ranges.data(), ranges.size());
        u8 out[256] = {};
        const usize bytes = write_quic_ack(view, delay, ecn, Span<u8>(out, sizeof(out)));
        REQUIRE(bytes == quic_ack_bytes(view, delay, ecn));
        REQUIRE(bytes != 0U);

        QuicFrame frame;
        usize consumed = 0U;
        REQUIRE(read_one(ConstSpan<u8>(out, bytes), frame, consumed) == QuicTransportError::NoError);
        CHECK(consumed == bytes);
        CHECK(frame.ack.largest == ranges[0].largest);
        CHECK(frame.ack.delay == delay);
        CHECK(frame.ack.ecn == (ecn != nullptr));
        if (ecn != nullptr)
        {
            CHECK((frame.ack.ect0 == counts.ect0 && frame.ack.ect1 == counts.ect1 && frame.ack.ce == counts.ce));
        }
        QuicAckRanges walk(frame.ack);
        QuicAckRange range;
        for (const QuicAckRange& expected : ranges)
        {
            REQUIRE(walk.next(range));
            CHECK((range.smallest == expected.smallest && range.largest == expected.largest));
        }
        CHECK_FALSE(walk.next(range));
    }

    const auto refused = [](std::initializer_list<QuicAckRange> list)
    {
        const crd::containers::Array<QuicAckRange> ranges(list);
        return quic_ack_bytes(ConstSpan<QuicAckRange>(ranges.data(), ranges.size()), 0U) == 0U;
    };
    CHECK(quic_ack_bytes(ConstSpan<QuicAckRange>{}, 0U) == 0U); // no range
    CHECK(refused({{5U, 4U}}));                                 // smallest above largest
    CHECK(refused({{5U, 9U}, {3U, 4U}}));                       // adjacent: 4 and 5 are one range
    CHECK(refused({{5U, 9U}, {3U, 6U}}));                       // overlapping
    CHECK(refused({{1U, 2U}, {5U, 9U}}));                       // smallest first
    CHECK(refused({{0U, crd::net::kQuicMaxVarint + 1U}}));
    CHECK_FALSE(refused({{5U, 9U}, {0U, 3U}}));
    const EcnCounts too_large{crd::net::kQuicMaxVarint + 1U, 0U, 0U};
    const QuicAckRange one[1] = {{0U, 0U}};
    CHECK(quic_ack_bytes(ConstSpan<QuicAckRange>(one, 1U), 0U, &too_large) == 0U);
    CHECK(quic_ack_bytes(ConstSpan<QuicAckRange>(one, 1U), crd::net::kQuicMaxVarint + 1U) == 0U);

    // A range count past what the frame can hold is refused before any walk.
    const u8 huge[] = {0x02, 0x05, 0x00, 0x80, 0x10, 0x00, 0x00, 0x00, 0x00};
    QuicFrame frame;
    usize consumed = 0U;
    CHECK(read_one(ConstSpan<u8>(huge, sizeof(huge)), frame, consumed) == QuicTransportError::FrameEncodingError);
}

// ---- ACK_RECEIVE_TIMESTAMPS ----

TEST_CASE("QUIC frames: ACK_RECEIVE_TIMESTAMPS reads and writes draft-ietf-quic-receive-ts-04's layout byte for byte",
          "[net][quic-frame][receive-timestamps]")
{
    // Packets 7 to 9 and 2 to 4 acknowledged; 9, 8, 4 and 3 timed, two Timestamp Ranges of one Additional Timestamp
    // Delta each. The type is a 4-byte varint.
    const QuicAckRange ranges[] = {{7U, 9U}, {2U, 4U}};
    const QuicReceiveTimestamp stamps[] = {{9U, 1000U}, {8U, 990U}, {4U, 900U}, {3U, 880U}};
    const u8 plain[] = {0x83, 0x17, 0x83, 0x07, 0x09, 0x05, 0x01, 0x02, 0x01, 0x02,        // the ACK fields
                        0x02, 0x00, 0x01, 0x43, 0xE8, 0x0A, 0x05, 0x01, 0x40, 0x5A, 0x14}; // the timestamps
    const ConstSpan<QuicAckRange> view(ranges, 2U);
    const ConstSpan<QuicReceiveTimestamp> times(stamps, 4U);
    u8 out[64] = {};
    REQUIRE(quic_ack_bytes(view, 5U, nullptr, times) == sizeof(plain));
    REQUIRE(write_quic_ack(view, 5U, nullptr, Span<u8>(out, sizeof(out)), times) == sizeof(plain));
    CHECK(std::memcmp(out, plain, sizeof(plain)) == 0);
    CHECK(write_quic_ack(view, 5U, nullptr, Span<u8>(out, sizeof(plain) - 1U), times) == 0U);

    QuicFrame frame;
    usize consumed = 0U;
    REQUIRE(read_one(ConstSpan<u8>(plain, sizeof(plain)), frame, consumed) == QuicTransportError::NoError);
    CHECK(consumed == sizeof(plain));
    CHECK(frame.kind == QuicFrameKind::Ack);
    CHECK(frame.ack.timestamps);
    CHECK_FALSE(frame.ack.ecn);
    CHECK(frame.ack.largest == 9U);
    CHECK(frame.ack.timestamp_range_count == 2U);
    CHECK(frame.ack.timestamp_count == 4U);
    QuicAckTimestamps walk(frame.ack);
    QuicReceiveTimestamp stamp;
    for (const QuicReceiveTimestamp& expected : stamps)
    {
        REQUIRE(walk.next(stamp));
        CHECK((stamp.number == expected.number && stamp.time == expected.time));
    }
    CHECK_FALSE(walk.next(stamp));

    // With ECN counts (type 0x03178308): the counts sit between the ranges and the timestamps.
    const EcnCounts counts{1U, 2U, 3U};
    const u8 marked[] = {0x83, 0x17, 0x83, 0x08, 0x09, 0x05, 0x01, 0x02, 0x01, 0x02, 0x01, 0x02,
                         0x03, 0x02, 0x00, 0x01, 0x43, 0xE8, 0x0A, 0x05, 0x01, 0x40, 0x5A, 0x14};
    REQUIRE(write_quic_ack(view, 5U, &counts, Span<u8>(out, sizeof(out)), times) == sizeof(marked));
    CHECK(std::memcmp(out, marked, sizeof(marked)) == 0);
    REQUIRE(read_one(ConstSpan<u8>(marked, sizeof(marked)), frame, consumed) == QuicTransportError::NoError);
    CHECK((frame.ack.ecn && frame.ack.ect0 == 1U && frame.ack.ect1 == 2U && frame.ack.ce == 3U));
    CHECK(frame.ack.timestamp_count == 4U);

    // Without timestamps the writer writes a plain ACK frame.
    REQUIRE(write_quic_ack(view, 5U, nullptr, Span<u8>(out, sizeof(out))) == 7U);
    CHECK(out[0] == 0x02U);

    // A frame reporting no timestamp is well formed (section 4), and a range of Additional Timestamp Delta Count 0
    // holds one timestamp. Draft -03's range with none (a count of 0) has no -04 form: read as -04, its frame is
    // malformed.
    const u8 none[] = {0x83, 0x17, 0x83, 0x07, 0x09, 0x00, 0x00, 0x00, 0x00};
    REQUIRE(read_one(ConstSpan<u8>(none, sizeof(none)), frame, consumed) == QuicTransportError::NoError);
    CHECK((frame.ack.timestamps && frame.ack.timestamp_count == 0U));
    QuicAckTimestamps nothing(frame.ack);
    CHECK_FALSE(nothing.next(stamp));
    const u8 single[] = {0x83, 0x17, 0x83, 0x07, 0x09, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x07};
    REQUIRE(read_one(ConstSpan<u8>(single, sizeof(single)), frame, consumed) == QuicTransportError::NoError);
    CHECK(frame.ack.timestamp_count == 1U);
    QuicAckTimestamps second(frame.ack);
    REQUIRE(second.next(stamp));
    CHECK((stamp.number == 9U && stamp.time == 7U));
    CHECK_FALSE(second.next(stamp));
    const u8 empty_range[] = {0x83, 0x17, 0x83, 0x07, 0x09, 0x00, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x01, 0x07};
    CHECK(read_one(ConstSpan<u8>(empty_range, sizeof(empty_range)), frame, consumed) ==
          QuicTransportError::FrameEncodingError);
}

TEST_CASE("QUIC frames: PATH_ACK_RECEIVE_TIMESTAMPS reads and writes draft-ietf-quic-receive-ts-04 section 5's layout "
          "byte for byte",
          "[net][quic-frame][receive-timestamps][multipath]")
{
    // The ACK_RECEIVE_TIMESTAMPS case's report, of path ID 2: the type 0x03178309 (a 4-byte varint), the Path
    // Identifier, then the same fields.
    const QuicAckRange ranges[] = {{7U, 9U}, {2U, 4U}};
    const QuicReceiveTimestamp stamps[] = {{9U, 1000U}, {8U, 990U}, {4U, 900U}, {3U, 880U}};
    const u8 plain[] = {0x83, 0x17, 0x83, 0x09, 0x02, 0x09, 0x05, 0x01, 0x02, 0x01, 0x02,  // the PATH_ACK fields
                        0x02, 0x00, 0x01, 0x43, 0xE8, 0x0A, 0x05, 0x01, 0x40, 0x5A, 0x14}; // the timestamps
    const ConstSpan<QuicAckRange> view(ranges, 2U);
    const ConstSpan<QuicReceiveTimestamp> times(stamps, 4U);
    u8 out[64] = {};
    REQUIRE(quic_path_ack_bytes(2U, view, 5U, nullptr, times) == sizeof(plain));
    REQUIRE(write_quic_path_ack(2U, view, 5U, nullptr, Span<u8>(out, sizeof(out)), times) == sizeof(plain));
    CHECK(std::memcmp(out, plain, sizeof(plain)) == 0);
    CHECK(write_quic_path_ack(2U, view, 5U, nullptr, Span<u8>(out, sizeof(plain) - 1U), times) == 0U);

    QuicFrame frame;
    usize consumed = 0U;
    REQUIRE(read_one(ConstSpan<u8>(plain, sizeof(plain)), frame, consumed) == QuicTransportError::NoError);
    CHECK(consumed == sizeof(plain));
    CHECK(frame.kind == QuicFrameKind::PathAck);
    CHECK(frame.path_id == 2U);
    CHECK((frame.ack.timestamps && !frame.ack.ecn && frame.ack.largest == 9U && frame.ack.range_count == 1U));
    CHECK((frame.ack.timestamp_range_count == 2U && frame.ack.timestamp_count == 4U));
    QuicAckTimestamps walk(frame.ack);
    QuicReceiveTimestamp stamp;
    for (const QuicReceiveTimestamp& expected : stamps)
    {
        REQUIRE(walk.next(stamp));
        CHECK((stamp.number == expected.number && stamp.time == expected.time));
    }
    CHECK_FALSE(walk.next(stamp));

    // With ECN counts (type 0x0317830a): the counts sit between the ranges and the timestamps.
    const EcnCounts counts{1U, 2U, 3U};
    const u8 marked[] = {0x83, 0x17, 0x83, 0x0A, 0x02, 0x09, 0x05, 0x01, 0x02, 0x01, 0x02, 0x01, 0x02,
                         0x03, 0x02, 0x00, 0x01, 0x43, 0xE8, 0x0A, 0x05, 0x01, 0x40, 0x5A, 0x14};
    REQUIRE(write_quic_path_ack(2U, view, 5U, &counts, Span<u8>(out, sizeof(out)), times) == sizeof(marked));
    CHECK(std::memcmp(out, marked, sizeof(marked)) == 0);
    REQUIRE(read_one(ConstSpan<u8>(marked, sizeof(marked)), frame, consumed) == QuicTransportError::NoError);
    CHECK((frame.kind == QuicFrameKind::PathAck && frame.path_id == 2U));
    CHECK((frame.ack.ecn && frame.ack.ect0 == 1U && frame.ack.ect1 == 2U && frame.ack.ce == 3U));
    CHECK(frame.ack.timestamp_count == 4U);

    // Without timestamps the writer writes a plain PATH_ACK frame (type 0x3e).
    REQUIRE(write_quic_path_ack(2U, view, 5U, nullptr, Span<u8>(out, sizeof(out))) == 8U);
    CHECK(out[0] == 0x3EU);

    // A path ID past 2^32 - 1 is written by no one and read as PROTOCOL_VIOLATION (RFC 10069 section 2.1); a
    // timestamp out of the frame's order is refused as for ACK_RECEIVE_TIMESTAMPS, and a malformed Receive
    // Timestamps field (a range of no timestamp's room) is FRAME_ENCODING_ERROR.
    CHECK(quic_path_ack_bytes(u64{kQuicMaxPathId} + 1U, view, 5U, nullptr, times) == 0U);
    const u8 past[] = {0x83, 0x17, 0x83, 0x09, 0xC0, 0x00, 0x00, 0x01, 0x00, 0x00,
                       0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x07};
    CHECK(read_one(ConstSpan<u8>(past, sizeof(past)), frame, consumed) == QuicTransportError::ProtocolViolation);
    const QuicReceiveTimestamp rising[] = {{9U, 900U}, {8U, 990U}};
    CHECK(quic_path_ack_bytes(2U, view, 5U, nullptr, ConstSpan<QuicReceiveTimestamp>(rising, 2U)) == 0U);
    const u8 cut[] = {0x83, 0x17, 0x83, 0x09, 0x02, 0x09, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00};
    CHECK(read_one(ConstSpan<u8>(cut, sizeof(cut)), frame, consumed) == QuicTransportError::FrameEncodingError);
}

TEST_CASE("QUIC frames: ACK_RECEIVE_TIMESTAMPS writes draft-ietf-quic-receive-ts-04's section 8 examples",
          "[net][quic-frame][receive-timestamps]")
{
    // Packets 87 to 100 sent; 87 to 91 and 96 to 100 received at table 1's times, then 92 to 95 at table 2's.
    const QuicReceiveTimestamp first_stamps[] = {{100U, 380U}, {99U, 370U}, {98U, 360U}, {97U, 355U}, {96U, 350U},
                                                 {91U, 330U},  {90U, 320U}, {89U, 310U}, {88U, 305U}, {87U, 300U}};
    const QuicAckRange first_ranges[] = {{96U, 100U}, {87U, 91U}};
    // Largest 100, ACK Delay 0, one ACK Range after the first (Gap 3, Length 4); then two Timestamp Ranges.
    const u8 first[] = {0x83, 0x17, 0x83, 0x07, 0x40, 0x64, 0x00, 0x01, 0x04, 0x03, 0x04, // the ACK fields
                        0x02, 0x00, 0x04, 0x41, 0x7C, 0x0A, 0x0A, 0x05, 0x05,                // 100 to 96
                        0x09, 0x04, 0x14, 0x0A, 0x0A, 0x05, 0x05};                           // 91 to 87
    // Every packet acknowledged; the out-of-order 95 to 92 first, as the latest received.
    const QuicReceiveTimestamp second_stamps[] = {{95U, 395U}, {94U, 394U}, {93U, 392U}, {92U, 390U}, {100U, 380U},
                                                  {99U, 370U}, {98U, 360U}, {97U, 355U}, {96U, 350U}, {91U, 330U},
                                                  {90U, 320U}, {89U, 310U}, {88U, 305U}, {87U, 300U}};
    const QuicAckRange second_ranges[] = {{87U, 100U}};
    const u8 second[] = {0x83, 0x17, 0x83, 0x07, 0x40, 0x64, 0x00, 0x00, 0x0D, // the ACK fields
                         0x03, 0x05, 0x03, 0x41, 0x8B, 0x01, 0x02, 0x02,        // 95 to 92
                         0x00, 0x04, 0x0A, 0x0A, 0x0A, 0x05, 0x05,              // 100 to 96
                         0x09, 0x04, 0x14, 0x0A, 0x0A, 0x05, 0x05};             // 91 to 87
    struct Example
    {
        ConstSpan<QuicAckRange> ranges;
        ConstSpan<QuicReceiveTimestamp> stamps;
        ConstSpan<u8> bytes;
        u64 range_count;
    };
    const Example examples[] = {
        {ConstSpan<QuicAckRange>(first_ranges, 2U), ConstSpan<QuicReceiveTimestamp>(first_stamps, 10U),
         ConstSpan<u8>(first, sizeof(first)), 2U},
        {ConstSpan<QuicAckRange>(second_ranges, 1U), ConstSpan<QuicReceiveTimestamp>(second_stamps, 14U),
         ConstSpan<u8>(second, sizeof(second)), 3U},
    };
    for (const Example& example : examples)
    {
        u8 out[64] = {};
        REQUIRE(write_quic_ack(example.ranges, 0U, nullptr, Span<u8>(out, sizeof(out)), example.stamps) ==
                example.bytes.size());
        CHECK(std::memcmp(out, example.bytes.data(), example.bytes.size()) == 0);
        QuicFrame frame;
        usize consumed = 0U;
        REQUIRE(read_one(example.bytes, frame, consumed) == QuicTransportError::NoError);
        CHECK(consumed == example.bytes.size());
        CHECK(frame.ack.timestamp_range_count == example.range_count);
        CHECK(frame.ack.timestamp_count == example.stamps.size());
        QuicAckTimestamps walk(frame.ack);
        QuicReceiveTimestamp stamp;
        for (const QuicReceiveTimestamp& expected : example.stamps)
        {
            REQUIRE(walk.next(stamp));
            CHECK((stamp.number == expected.number && stamp.time == expected.time));
        }
        CHECK_FALSE(walk.next(stamp));
    }
}

TEST_CASE("QUIC frames: ACK_RECEIVE_TIMESTAMPS round trips reordered reports and refuses what the draft forbids",
          "[net][quic-frame][receive-timestamps]")
{
    std::mt19937_64 random(0x7157U);
    for (int round = 0; round < 2000; ++round)
    {
        // One acknowledged range from 0, timed in a random arrival order: times descend in report order while the
        // packet numbers jump about, so runs of consecutive numbers make the Timestamp Ranges.
        const u64 largest = (round % 5 == 0) ? (u64{1} << 40U) + (random() % 1000U) : 40U + (random() % 200U);
        const QuicAckRange range{largest - 39U, largest};
        QuicReceiveTimestamp stamps[32];
        const usize count = 1U + static_cast<usize>(random() % 32U);
        u64 time = (round % 7 == 0) ? crd::net::kQuicMaxVarint : random() % 100000000U;
        u64 number = largest;
        for (usize index = 0U; index < count; ++index)
        {
            stamps[index] = QuicReceiveTimestamp{number, time};
            if (random() % 3U == 0U)
            {
                number = largest - (random() % 40U); // a jump
            }
            else
            {
                number = (number == range.smallest) ? largest : number - 1U;
            }
            const u64 step = random() % 3000U;
            time = (step > time) ? 0U : time - step;
        }
        const ConstSpan<QuicReceiveTimestamp> view(stamps, count);
        const EcnCounts counts{random() % 9U, random() % 9U, random() % 9U};
        const EcnCounts* ecn = (round % 2 == 0) ? &counts : nullptr;
        u8 out[512] = {};
        const usize bytes =
            write_quic_ack(ConstSpan<QuicAckRange>(&range, 1U), 3U, ecn, Span<u8>(out, sizeof(out)), view);
        REQUIRE(bytes != 0U);
        CHECK(bytes == quic_ack_bytes(ConstSpan<QuicAckRange>(&range, 1U), 3U, ecn, view));
        QuicFrame frame;
        usize consumed = 0U;
        REQUIRE(read_one(ConstSpan<u8>(out, bytes), frame, consumed) == QuicTransportError::NoError);
        CHECK(consumed == bytes);
        CHECK(frame.ack.timestamp_count == count);
        QuicAckTimestamps walk(frame.ack);
        QuicReceiveTimestamp stamp;
        for (const QuicReceiveTimestamp& expected : view)
        {
            REQUIRE(walk.next(stamp));
            CHECK((stamp.number == expected.number && stamp.time == expected.time));
        }
        CHECK_FALSE(walk.next(stamp));
        for (usize cut = 0U; cut < bytes; ++cut)
        {
            CHECK(read_one(ConstSpan<u8>(out, cut), frame, consumed) == QuicTransportError::FrameEncodingError);
            CHECK(consumed == 0U);
        }
    }

    // The writer: times that rise, a packet the frame does not acknowledge, a time past a varint.
    const QuicAckRange range{5U, 9U};
    const auto writes = [&](std::initializer_list<QuicReceiveTimestamp> list)
    {
        const crd::containers::Array<QuicReceiveTimestamp> stamps(list);
        return quic_ack_bytes(ConstSpan<QuicAckRange>(&range, 1U), 0U, nullptr,
                              ConstSpan<QuicReceiveTimestamp>(stamps.data(), stamps.size())) != 0U;
    };
    CHECK(writes({{9U, 10U}, {7U, 10U}, {8U, 4U}}));
    CHECK_FALSE(writes({{9U, 10U}, {8U, 11U}}));
    CHECK_FALSE(writes({{9U, 10U}, {4U, 9U}}));
    CHECK_FALSE(writes({{10U, 10U}}));
    CHECK_FALSE(writes({{9U, crd::net::kQuicMaxVarint + 1U}}));

    // The reader: a range above the largest acknowledged, one reaching below packet 0, a time below the basis (in a
    // range and across two), a range count and an Additional Timestamp Delta Count past what the frame holds.
    QuicFrame frame;
    usize consumed = 0U;
    const auto refused = [&](std::initializer_list<u8> list)
    {
        const crd::containers::Array<u8> bytes(list);
        return read_one(ConstSpan<u8>(bytes.data(), bytes.size()), frame, consumed) ==
                   QuicTransportError::FrameEncodingError &&
               consumed == 0U;
    };
    // Largest 2, its range 0 to 2.
    CHECK(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x01, 0x03, 0x00, 0x05}));
    CHECK(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x01, 0x00, 0x03, 0x05, 0x01, 0x01, 0x01}));
    CHECK(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x01, 0x00, 0x01, 0x05, 0x06}));
    CHECK(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x02, 0x00, 0x00, 0x05, 0x02, 0x00, 0x06}));
    CHECK(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x40, 0x10, 0x00, 0x00}));
    CHECK(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x01, 0x00, 0x01, 0x05}));
    // The same frames with their bounds met.
    CHECK_FALSE(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x01, 0x02, 0x00, 0x05}));
    CHECK_FALSE(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x01, 0x00, 0x02, 0x05, 0x01, 0x04}));
    CHECK_FALSE(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x02, 0x00, 0x00, 0x05, 0x02, 0x00, 0x05}));
    CHECK_FALSE(refused({0x83, 0x17, 0x83, 0x07, 0x02, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x05}));
}

// ---- Placement ----

TEST_CASE("QUIC frames: placement follows RFC 9000's table 3, RFC 9221 and the server-only frames",
          "[net][quic-frame]")
{
    // Restated from section 12.4 table 3 ("IH01"), RFC 9221 section 4 and sections 19.7 and 19.20.
    struct Row
    {
        QuicFrameKind kind;
        bool          application;
        const char*   packets;     // I, H, 0 and 1 in that order, '_' where not allowed
        bool          server_only; // NEW_TOKEN and HANDSHAKE_DONE
    };
    const Row rows[] = {
        {QuicFrameKind::Padding, false, "IH01", false},
        {QuicFrameKind::Ping, false, "IH01", false},
        {QuicFrameKind::Ack, false, "IH_1", false},
        {QuicFrameKind::ResetStream, false, "__01", false},
        {QuicFrameKind::ResetStreamAt, false, "__01", false},
        {QuicFrameKind::StopSending, false, "__01", false},
        {QuicFrameKind::Crypto, false, "IH_1", false},
        {QuicFrameKind::NewToken, false, "___1", true},
        {QuicFrameKind::Stream, false, "__01", false},
        {QuicFrameKind::MaxData, false, "__01", false},
        {QuicFrameKind::MaxStreamData, false, "__01", false},
        {QuicFrameKind::MaxStreams, false, "__01", false},
        {QuicFrameKind::DataBlocked, false, "__01", false},
        {QuicFrameKind::StreamDataBlocked, false, "__01", false},
        {QuicFrameKind::StreamsBlocked, false, "__01", false},
        {QuicFrameKind::NewConnectionId, false, "__01", false},
        {QuicFrameKind::RetireConnectionId, false, "__01", false},
        {QuicFrameKind::PathChallenge, false, "__01", false},
        {QuicFrameKind::PathResponse, false, "___1", false},
        {QuicFrameKind::ConnectionClose, false, "IH01", false},
        {QuicFrameKind::ConnectionClose, true, "__01", false},
        {QuicFrameKind::HandshakeDone, false, "___1", true},
        {QuicFrameKind::Datagram, false, "__01", false},
        {QuicFrameKind::ObservedAddress, false, "__01", false}, // the application space alone (the draft's 4.1)
        {QuicFrameKind::PathAck, false, "___1", false},         // RFC 10069 section 4: 1-RTT packets alone
        {QuicFrameKind::PathAbandon, false, "___1", false},
        {QuicFrameKind::PathStatus, false, "___1", false},
        {QuicFrameKind::PathNewConnectionId, false, "___1", false},
        {QuicFrameKind::PathRetireConnectionId, false, "___1", false},
        {QuicFrameKind::MaxPathId, false, "___1", false},
        {QuicFrameKind::PathsBlocked, false, "___1", false},
        {QuicFrameKind::PathCidsBlocked, false, "___1", false},
        {QuicFrameKind::AckFrequency, false, "___1", false}, // draft-ietf-quic-ack-frequency-14 section 3: not 0-RTT
        {QuicFrameKind::ImmediateAck, false, "___1", false},
    };
    const QuicPacketType packets[4] = {QuicPacketType::Initial, QuicPacketType::Handshake, QuicPacketType::ZeroRtt,
                                       QuicPacketType::OneRtt};
    for (const Row& row : rows)
    {
        for (usize index = 0U; index < 4U; ++index)
        {
            for (const bool from_server : {false, true})
            {
                bool expected = row.packets[index] != '_';
                expected = expected && !(row.server_only && !from_server);
                expected = expected && !(packets[index] == QuicPacketType::ZeroRtt && from_server);
                INFO(static_cast<int>(row.kind) << " in " << index << (from_server ? " from server" : " from client"));
                CHECK(quic_frame_allowed(row.kind, row.application, packets[index], from_server) == expected);
            }
        }
        for (const QuicPacketType none :
             {QuicPacketType::Retry, QuicPacketType::VersionNegotiation, QuicPacketType::OtherVersion})
        {
            CHECK_FALSE(quic_frame_allowed(row.kind, row.application, none, true));
        }
    }

    CHECK_FALSE(quic_frame_ack_eliciting(QuicFrameKind::Ack));
    CHECK_FALSE(quic_frame_ack_eliciting(QuicFrameKind::Padding));
    CHECK_FALSE(quic_frame_ack_eliciting(QuicFrameKind::ConnectionClose));
    CHECK(quic_frame_ack_eliciting(QuicFrameKind::Ping));
    CHECK(quic_frame_ack_eliciting(QuicFrameKind::Datagram));
    CHECK_FALSE(quic_frame_congestion_controlled(QuicFrameKind::Ack));
    CHECK(quic_frame_congestion_controlled(QuicFrameKind::Padding));
    CHECK(quic_frame_probing(QuicFrameKind::PathChallenge));
    CHECK(quic_frame_probing(QuicFrameKind::NewConnectionId));
    CHECK(quic_frame_probing(QuicFrameKind::ObservedAddress));
    CHECK(quic_frame_ack_eliciting(QuicFrameKind::ObservedAddress));
    CHECK(quic_frame_congestion_controlled(QuicFrameKind::ObservedAddress));
    CHECK_FALSE(quic_frame_probing(QuicFrameKind::Stream));
    for (const Row& row : rows)
    {
        // RFC 10069's frames, and nothing else, are its; every one but PATH_ACK elicits an acknowledgement.
        const bool multipath = row.kind >= QuicFrameKind::PathAck && row.kind <= QuicFrameKind::PathCidsBlocked;
        CHECK(quic_frame_multipath(row.kind) == multipath);
        // draft-ietf-quic-ack-frequency-14 sections 4 and 5: both of its frames elicit an acknowledgement, are
        // congestion controlled and are not probing.
        const bool frequency = row.kind == QuicFrameKind::AckFrequency || row.kind == QuicFrameKind::ImmediateAck;
        CHECK(quic_frame_ack_frequency(row.kind) == frequency);
        if (frequency)
        {
            CHECK(quic_frame_ack_eliciting(row.kind));
            CHECK(quic_frame_congestion_controlled(row.kind));
            CHECK_FALSE(quic_frame_probing(row.kind));
        }
        if (multipath)
        {
            CHECK(quic_frame_ack_eliciting(row.kind) == (row.kind != QuicFrameKind::PathAck));
            CHECK(quic_frame_congestion_controlled(row.kind) == (row.kind != QuicFrameKind::PathAck));
            CHECK(quic_frame_probing(row.kind) == (row.kind == QuicFrameKind::PathNewConnectionId));
        }
    }
}

TEST_CASE("QUIC frames: OBSERVED_ADDRESS reads and writes both families byte for byte", "[net][quic-frame]")
{
    // draft-ietf-quic-address-discovery-01 section 4.1: type 0x9f81a6 (IPv4) or 0x9f81a7 (IPv6) as a four-byte
    // varint, the sequence, the address and the port in network order.
    const u8 v4[] = {0x80U, 0x9FU, 0x81U, 0xA6U, 0x45U, 0x00U, 198U, 51U, 100U, 7U, 0x1FU, 0x90U};
    WireReader in(ConstSpan<u8>(v4, sizeof(v4)));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(in.done());
    CHECK(frame.kind == QuicFrameKind::ObservedAddress);
    CHECK(frame.sequence == 0x500U);
    CHECK(same(frame.data, ConstSpan<u8>(kIpv4, sizeof(kIpv4))));
    CHECK(frame.value == 8080U);
    u8 out[32] = {};
    REQUIRE(write_quic_frame(frame, Span<u8>(out, sizeof(out))) == sizeof(v4));
    CHECK(std::memcmp(out, v4, sizeof(v4)) == 0);

    QuicFrame six;
    six.kind = QuicFrameKind::ObservedAddress;
    six.sequence = 0U;
    six.data = ConstSpan<u8>(kIpv6, sizeof(kIpv6));
    six.value = 1U;
    REQUIRE(write_quic_frame(six, Span<u8>(out, sizeof(out))) == 4U + 1U + 16U + 2U);
    CHECK((out[0] == 0x80U && out[1] == 0x9FU && out[2] == 0x81U && out[3] == 0xA7U && out[4] == 0x00U));
    CHECK(std::memcmp(out + 5U, kIpv6, sizeof(kIpv6)) == 0);
    CHECK((out[21] == 0x00U && out[22] == 0x01U));

    // An address of neither length, or a port past 16 bits, is never written.
    QuicFrame bad = six;
    bad.data = ConstSpan<u8>(kIpv6, 5U);
    CHECK(quic_frame_bytes(bad) == 0U);
    bad = six;
    bad.value = 65536U;
    CHECK(quic_frame_bytes(bad) == 0U);
    bad = six;
    bad.sequence = crd::net::kQuicMaxVarint + 1U;
    CHECK(quic_frame_bytes(bad) == 0U);
}

TEST_CASE("QUIC frames: ACK_FREQUENCY and IMMEDIATE_ACK read and write byte for byte", "[net][quic-frame]")
{
    // draft-ietf-quic-ack-frequency-14 sections 4 and 5: type 0xaf (a two-byte varint), Sequence Number, Ack-Eliciting
    // Threshold, Requested Max Ack Delay and Reordering Threshold, each a varint; type 0x1f alone.
    const u8 wire[] = {0x40U, 0xAFU, 0x05U, 0x0AU, 0x80U, 0x00U, 0x9CU, 0x40U, 0x00U, 0x1FU};
    WireReader in(ConstSpan<u8>(wire, sizeof(wire)));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(frame.kind == QuicFrameKind::AckFrequency);
    CHECK(frame.sequence == 5U);
    CHECK(frame.frequency.threshold == 10U);
    CHECK(frame.frequency.max_ack_delay_us == 40000U);
    CHECK(frame.frequency.reordering == 0U);
    u8 out[16] = {};
    REQUIRE(write_quic_frame(frame, Span<u8>(out, sizeof(out))) == 9U);
    CHECK(std::memcmp(out, wire, 9U) == 0);
    QuicFrame immediate;
    REQUIRE(read_quic_frame(in, immediate) == QuicTransportError::NoError);
    CHECK(in.done());
    CHECK(immediate.kind == QuicFrameKind::ImmediateAck);
    REQUIRE(write_quic_frame(immediate, Span<u8>(out, sizeof(out))) == 1U);
    CHECK(out[0] == 0x1FU);

    // Every truncation of ACK_FREQUENCY is FRAME_ENCODING_ERROR and consumes nothing; a field past 2^62 - 1 is never
    // written.
    for (usize size = 2U; size < 9U; ++size)
    {
        INFO(size);
        QuicFrame cut;
        usize consumed = 0U;
        CHECK(read_one(ConstSpan<u8>(wire, size), cut, consumed) == QuicTransportError::FrameEncodingError);
        CHECK(consumed == 0U);
    }
    for (u64* field :
         {&frame.sequence, &frame.frequency.threshold, &frame.frequency.max_ack_delay_us, &frame.frequency.reordering})
    {
        const u64 kept = *field;
        *field = crd::net::kQuicMaxVarint + 1U;
        CHECK(quic_frame_bytes(frame) == 0U);
        *field = crd::net::kQuicMaxVarint;
        CHECK(quic_frame_bytes(frame) != 0U);
        *field = kept;
    }
}

TEST_CASE("QUIC frames: RFC 10069's multipath frames read and write byte for byte", "[net][quic-frame][multipath]")
{
    struct Wire
    {
        const char* bytes;
        QuicFrameKind kind;
        u64 path_id;
        u64 second; // the error code, sequence or maximum
        bool backup;
    };
    // Section 4's layouts: each type is a two-byte varint (0x3e75 to 0x3e7c), then its fields.
    const Wire wires[] = {
        {"7e75" "01" "7e76", QuicFrameKind::PathAbandon, 1U, 0x3E76U, false}, // PATH_UNSTABLE_OR_POOR
        {"7e76" "03" "05", QuicFrameKind::PathStatus, 3U, 5U, true},
        {"7e77" "03" "06", QuicFrameKind::PathStatus, 3U, 6U, false},
        {"7e79" "02" "00", QuicFrameKind::PathRetireConnectionId, 2U, 0U, false},
        {"7e7a" "c0000000ffffffff", QuicFrameKind::MaxPathId, 0U, 0xFFFFFFFFU, false},
        {"7e7b" "10", QuicFrameKind::PathsBlocked, 0U, 16U, false},
        {"7e7c" "01" "02", QuicFrameKind::PathCidsBlocked, 1U, 2U, false},
    };
    for (const Wire& wire : wires)
    {
        INFO(wire.bytes);
        crd::containers::Array<char> text;
        for (const char* c = wire.bytes; *c != '\0'; ++c)
        {
            text.push_back(*c);
        }
        text.push_back('\0');
        u8 bytes[32] = {};
        const usize size = hex(text.data(), bytes);
        QuicFrame frame;
        usize consumed = 0U;
        REQUIRE(read_one(ConstSpan<u8>(bytes, size), frame, consumed) == QuicTransportError::NoError);
        CHECK(consumed == size);
        CHECK(frame.kind == wire.kind);
        CHECK(frame.path_id == wire.path_id);
        CHECK(frame.backup == wire.backup);
        u64 second = frame.sequence;
        if (wire.kind == QuicFrameKind::PathAbandon)
        {
            second = frame.error_code;
        }
        else if (wire.kind == QuicFrameKind::MaxPathId || wire.kind == QuicFrameKind::PathsBlocked)
        {
            second = frame.value;
        }
        CHECK(second == wire.second);
        // Written back in the same, shortest, encodings (2^32 - 1 takes eight bytes).
        u8 out[32] = {};
        CHECK(write_quic_frame(frame, Span<u8>(out, sizeof(out))) == size);
        CHECK(std::memcmp(out, bytes, size) == 0);
    }

    // PATH_NEW_CONNECTION_ID: path 1, sequence 0, retire prior to 0, an 8-byte ID and its token.
    const u8 issued[] = {0x7EU, 0x78U, 0x01U, 0x00U, 0x00U, 0x08U, 0xC0U, 0xC1U, 0xC2U, 0xC3U, 0xC4U, 0xC5U, 0xC6U,
                         0xC7U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU,
                         0x0DU, 0x0EU, 0x0FU, 0x10U};
    QuicFrame frame;
    usize consumed = 0U;
    REQUIRE(read_one(ConstSpan<u8>(issued, sizeof(issued)), frame, consumed) == QuicTransportError::NoError);
    CHECK(frame.kind == QuicFrameKind::PathNewConnectionId);
    CHECK(frame.path_id == 1U);
    CHECK(same(frame.data, ConstSpan<u8>(kId, sizeof(kId))));
    CHECK(same(frame.reset_token, ConstSpan<u8>(kReset, sizeof(kReset))));
    u8 out[64] = {};
    REQUIRE(write_quic_frame(frame, Span<u8>(out, sizeof(out))) == sizeof(issued));
    CHECK(std::memcmp(out, issued, sizeof(issued)) == 0);

    // PATH_ACK of path 2 (types 0x3e and 0x3f): largest 100, delay 25, one more range, then the ECN counts.
    const QuicAckRange ranges[2] = {{90U, 100U}, {40U, 70U}};
    const EcnCounts counts{3U, 0U, 1U};
    const u8 plain[] = {0x3EU, 0x02U, 0x40U, 0x64U, 0x19U, 0x01U, 0x0AU, 0x12U, 0x1EU};
    REQUIRE(quic_path_ack_bytes(2U, ConstSpan<QuicAckRange>(ranges, 2U), 25U) == sizeof(plain));
    REQUIRE(write_quic_path_ack(2U, ConstSpan<QuicAckRange>(ranges, 2U), 25U, nullptr, Span<u8>(out, sizeof(out))) ==
            sizeof(plain));
    CHECK(std::memcmp(out, plain, sizeof(plain)) == 0);
    const usize with_ecn =
        write_quic_path_ack(2U, ConstSpan<QuicAckRange>(ranges, 2U), 25U, &counts, Span<u8>(out, sizeof(out)));
    REQUIRE(with_ecn == sizeof(plain) + 3U);
    CHECK(out[0] == 0x3FU);
    CHECK((out[9] == 3U && out[10] == 0U && out[11] == 1U));
    REQUIRE(read_one(ConstSpan<u8>(out, with_ecn), frame, consumed) == QuicTransportError::NoError);
    CHECK(consumed == with_ecn);
    CHECK(frame.kind == QuicFrameKind::PathAck);
    CHECK(frame.path_id == 2U);
    CHECK((frame.ack.largest == 100U && frame.ack.delay == 25U && frame.ack.range_count == 1U));
    CHECK((frame.ack.ecn && frame.ack.ect0 == 3U && frame.ack.ce == 1U));
    QuicAckRanges walk(frame.ack);
    QuicAckRange range;
    CHECK((walk.next(range) && range.smallest == 90U && range.largest == 100U));
    CHECK((walk.next(range) && range.smallest == 40U && range.largest == 70U));
    CHECK_FALSE(walk.next(range));
    // Every cut of it is malformed, and a path above 2^32 - 1, or ranges out of order, are never written.
    for (usize cut = 1U; cut < with_ecn; ++cut)
    {
        CHECK(read_one(ConstSpan<u8>(out, cut), frame, consumed) == QuicTransportError::FrameEncodingError);
    }
    CHECK(quic_path_ack_bytes(kQuicMaxPathId + 1U, ConstSpan<QuicAckRange>(ranges, 2U), 25U) == 0U);
    CHECK(quic_path_ack_bytes(kQuicMaxPathId, ConstSpan<QuicAckRange>(ranges, 2U), 25U) == sizeof(plain) + 7U);
    const QuicAckRange disordered[2] = {{40U, 70U}, {90U, 100U}};
    CHECK(quic_path_ack_bytes(0U, ConstSpan<QuicAckRange>(disordered, 2U), 25U) == 0U);
    u8 small[4] = {0xEEU, 0xEEU, 0xEEU, 0xEEU};
    CHECK(write_quic_path_ack(2U, ConstSpan<QuicAckRange>(ranges, 2U), 25U, nullptr, Span<u8>(small, sizeof(small))) ==
          0U);
    CHECK(small[0] == 0xEEU);
}
} // namespace

TEST_CASE("QUIC frames: RESET_STREAM_AT reads, writes and refuses a reliable size past the final size",
          "[net][4.2a][quic-frames]")
{
    // Type 0x24, stream 4, error 0x0102 in two bytes, final size 300, reliable size 7.
    const u8 wire[] = {0x24U, 0x04U, 0x41U, 0x02U, 0x41U, 0x2CU, 0x07U};
    WireReader in(ConstSpan<u8>(wire, sizeof(wire)));
    QuicFrame frame;
    REQUIRE(read_quic_frame(in, frame) == QuicTransportError::NoError);
    CHECK(in.done());
    CHECK(frame.kind == QuicFrameKind::ResetStreamAt);
    CHECK(frame.stream_id == 4U);
    CHECK(frame.error_code == 0x0102U);
    CHECK(frame.value == 300U);
    CHECK(frame.offset == 7U);
    CHECK(quic_frame_bytes(frame) == sizeof(wire));
    u8 out[sizeof(wire)] = {};
    REQUIRE(write_quic_frame(frame, Span<u8>(out, sizeof(out))) == sizeof(wire));
    CHECK(std::memcmp(out, wire, sizeof(wire)) == 0);

    frame.offset = 301U;
    CHECK(quic_frame_bytes(frame) == 0U); // never written
    const u8 past[] = {0x24U, 0x04U, 0x00U, 0x05U, 0x06U};
    WireReader bad(ConstSpan<u8>(past, sizeof(past)));
    QuicFrame refused;
    CHECK(read_quic_frame(bad, refused) == QuicTransportError::FrameEncodingError);
    const u8 equal[] = {0x24U, 0x04U, 0x00U, 0x05U, 0x05U};
    WireReader same(ConstSpan<u8>(equal, sizeof(equal)));
    CHECK(read_quic_frame(same, refused) == QuicTransportError::NoError);
}
