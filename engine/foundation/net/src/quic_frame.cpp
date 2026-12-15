// crd-net -- QUIC frames (4.2a; docs/design/network-foundation.md#quic-frames).

#include <crd/net/quic_frame.hpp>
#include <crd/net/register_ids.hpp>

#include <algorithm>

namespace crd::net
{
namespace
{
constexpr u64 kTypePadding            = 0x00U;
constexpr u64 kTypePing               = 0x01U;
constexpr u64 kTypeAck                = 0x02U;
constexpr u64 kTypeAckEcn             = 0x03U;
constexpr u64 kTypeAckTimes = iana::unverified::kQuicFrameAckReceiveTimestamps;
constexpr u64 kTypeAckTimesEcn = iana::unverified::kQuicFrameAckReceiveTimestampsEcn;
constexpr u64 kTypeResetStream        = 0x04U;
constexpr u64 kTypeResetStreamAt      = iana::kQuicFrameResetStreamAt;
constexpr u64 kTypeStopSending        = 0x05U;
constexpr u64 kTypeCrypto             = 0x06U;
constexpr u64 kTypeNewToken           = 0x07U;
constexpr u64 kTypeStreamLast         = 0x0FU;
constexpr u64 kTypeMaxData            = 0x10U;
constexpr u64 kTypeMaxStreamData      = 0x11U;
constexpr u64 kTypeMaxStreamsBidi     = 0x12U;
constexpr u64 kTypeMaxStreamsUni      = 0x13U;
constexpr u64 kTypeDataBlocked        = 0x14U;
constexpr u64 kTypeStreamDataBlocked  = 0x15U;
constexpr u64 kTypeStreamsBlockedBidi = 0x16U;
constexpr u64 kTypeStreamsBlockedUni  = 0x17U;
constexpr u64 kTypeNewConnectionId    = 0x18U;
constexpr u64 kTypeRetireConnectionId = 0x19U;
constexpr u64 kTypePathChallenge      = 0x1AU;
constexpr u64 kTypePathResponse       = 0x1BU;
constexpr u64 kTypeCloseTransport     = 0x1CU;
constexpr u64 kTypeCloseApplication   = 0x1DU;
constexpr u64 kTypeHandshakeDone      = 0x1EU;
constexpr u64 kTypeDatagram           = 0x30U; // RFC 9221: data to the end of the packet
constexpr u64 kTypeDatagramLength     = 0x31U; // RFC 9221: with a Length field
constexpr u64 kTypeObservedV4 = iana::unverified::kQuicFrameObservedAddressV4;
constexpr u64 kTypeObservedV6 = iana::unverified::kQuicFrameObservedAddressV6;
constexpr u64 kTypePathAck = iana::kQuicFramePathAck; // RFC 10069 section 4
constexpr u64 kTypePathAckEcn = iana::kQuicFramePathAckEcn;
constexpr u64 kTypePathAckTimes = iana::unverified::kQuicFramePathAckReceiveTimestamps; // receive-ts-04 section 5
constexpr u64 kTypePathAckTimesEcn = iana::unverified::kQuicFramePathAckReceiveTimestampsEcn;
constexpr u64 kTypePathAbandon = iana::kQuicFramePathAbandon;
constexpr u64 kTypePathBackup = iana::kQuicFramePathStatusBackup;
constexpr u64 kTypePathAvailable = iana::kQuicFramePathStatusAvailable;
constexpr u64 kTypePathNewConnectionId = iana::kQuicFramePathNewConnectionId;
constexpr u64 kTypePathRetireConnectionId = iana::kQuicFramePathRetireConnectionId;
constexpr u64 kTypeMaxPathId = iana::kQuicFrameMaxPathId;
constexpr u64 kTypePathsBlocked = iana::kQuicFramePathsBlocked;
constexpr u64 kTypePathCidsBlocked = iana::kQuicFramePathCidsBlocked;
constexpr u64 kTypeAckFrequency = iana::kQuicFrameAckFrequency; // draft-ietf-quic-ack-frequency-14 sections 4 and 5
constexpr u64 kTypeImmediateAck = iana::kQuicFrameImmediateAck;

static_assert(static_cast<u64>(QuicTransportError::ApplicationAbandonPath) == iana::kQuicErrorApplicationAbandonPath &&
              static_cast<u64>(QuicTransportError::PathResourceLimitReached) ==
                  iana::kQuicErrorPathResourceLimitReached &&
              static_cast<u64>(QuicTransportError::PathUnstableOrPoor) == iana::kQuicErrorPathUnstableOrPoor &&
              static_cast<u64>(QuicTransportError::NoCidAvailableForPath) == iana::kQuicErrorNoCidAvailableForPath,
              "RFC 10069's error codes are the standards register's");
constexpr usize kIpv4Bytes = 4U;
constexpr usize kIpv6Bytes = 16U;
constexpr u64 kMaxPort = 0xFFFFU;

// Takes a varint length field and that many bytes.
bool take_length_bytes(cont::WireReader& in, cont::ConstSpan<u8>& out) noexcept
{
    u64 length = 0U;
    if (!take_quic_varint(in, length) || length > in.rest().size())
    {
        return false;
    }
    return in.take_bytes(static_cast<usize>(length), out);
}

// Adds the varint bytes of `value` to `total`; false above kQuicMaxVarint.
bool add_varint(usize& total, u64 value) noexcept
{
    const usize bytes = quic_varint_bytes(value);
    total += bytes;
    return bytes != 0U;
}

// Whether `offset` + `length` stays within the largest stream or CRYPTO offset (sections 19.6 and 19.8).
bool end_fits(u64 offset, u64 length) noexcept
{
    return offset <= kQuicMaxVarint && length <= kQuicMaxVarint - offset;
}

QuicTransportError read_ack(cont::WireReader& in, bool ecn, QuicAck& ack) noexcept
{
    if (!take_quic_varint(in, ack.largest) || !take_quic_varint(in, ack.delay) ||
        !take_quic_varint(in, ack.range_count) || !take_quic_varint(in, ack.first_range))
    {
        return QuicTransportError::FrameEncodingError;
    }
    if (ack.first_range > ack.largest)
    {
        return QuicTransportError::FrameEncodingError; // section 19.3.1: a negative smallest
    }
    // Every further range takes at least two bytes, so a count past what remains is refused before any walk.
    if (ack.range_count > in.rest().size() / 2U)
    {
        return QuicTransportError::FrameEncodingError;
    }
    const usize ranges_start = in.consumed();
    const cont::ConstSpan<u8> rest = in.rest();
    u64 smallest = ack.largest - ack.first_range;
    for (u64 index = 0U; index < ack.range_count; ++index)
    {
        u64 gap = 0U;
        u64 length = 0U;
        if (!take_quic_varint(in, gap) || !take_quic_varint(in, length))
        {
            return QuicTransportError::FrameEncodingError;
        }
        // The next range's largest is smallest - gap - 2, and its smallest that minus length: both non-negative.
        if (smallest < 2U || gap > smallest - 2U)
        {
            return QuicTransportError::FrameEncodingError;
        }
        const u64 largest = smallest - gap - 2U;
        if (length > largest)
        {
            return QuicTransportError::FrameEncodingError;
        }
        smallest = largest - length;
    }
    ack.ranges = rest.first(in.consumed() - ranges_start);
    ack.ecn = ecn;
    if (ecn && (!take_quic_varint(in, ack.ect0) || !take_quic_varint(in, ack.ect1) || !take_quic_varint(in, ack.ce)))
    {
        return QuicTransportError::FrameEncodingError;
    }
    return QuicTransportError::NoError;
}

// ACK_RECEIVE_TIMESTAMPS's Receive Timestamps (draft-ietf-quic-receive-ts-04 section 4.1) after its ACK fields: a
// range's packet numbers below 0 or above the largest acknowledged, and a time below the basis (the basis is less
// than every time reported, section 6.1), are malformed. Each range holds its Additional Timestamp Delta Count and
// one Timestamp Delta more.
QuicTransportError read_timestamps(cont::WireReader& in, QuicAck& ack) noexcept
{
    ack.timestamps = true;
    // A range takes at least three bytes, so no count past what remains is walked.
    if (!take_quic_varint(in, ack.timestamp_range_count) || ack.timestamp_range_count > in.rest().size() / 3U)
    {
        return QuicTransportError::FrameEncodingError;
    }
    const usize start = in.consumed();
    const cont::ConstSpan<u8> rest = in.rest();
    u64 time = 0U;
    bool first = true;
    for (u64 range = 0U; range < ack.timestamp_range_count; ++range)
    {
        u64 below = 0U;
        u64 additional = 0U;
        if (!take_quic_varint(in, below) || !take_quic_varint(in, additional) || below > ack.largest ||
            additional >= in.rest().size() || additional > ack.largest - below)
        {
            return QuicTransportError::FrameEncodingError;
        }
        const u64 count = additional + 1U;
        for (u64 index = 0U; index < count; ++index)
        {
            u64 delta = 0U;
            if (!take_quic_varint(in, delta) || (!first && delta > time))
            {
                return QuicTransportError::FrameEncodingError;
            }
            time = first ? delta : time - delta;
            first = false;
        }
        ack.timestamp_count += count;
    }
    ack.timestamp_ranges = rest.first(in.consumed() - start);
    return QuicTransportError::NoError;
}

QuicTransportError read_stream(cont::WireReader& in, u64 type, QuicFrame& frame) noexcept
{
    const u8 bits = static_cast<u8>(type - kQuicStreamTypeBase);
    frame.kind = QuicFrameKind::Stream;
    frame.fin = (bits & kQuicStreamBitFin) != 0U;
    frame.to_end = (bits & kQuicStreamBitLength) == 0U;
    if (!take_quic_varint(in, frame.stream_id))
    {
        return QuicTransportError::FrameEncodingError;
    }
    if ((bits & kQuicStreamBitOffset) != 0U && !take_quic_varint(in, frame.offset))
    {
        return QuicTransportError::FrameEncodingError;
    }
    if (frame.to_end)
    {
        const bool taken = in.take_bytes(in.rest().size(), frame.data);
        static_cast<void>(taken); // the rest is always there
    }
    else if (!take_length_bytes(in, frame.data))
    {
        return QuicTransportError::FrameEncodingError;
    }
    return end_fits(frame.offset, frame.data.size()) ? QuicTransportError::NoError
                                                     : QuicTransportError::FrameEncodingError;
}

// NEW_CONNECTION_ID's fields (section 19.15), which PATH_NEW_CONNECTION_ID's follow (RFC 10069 section 4.4).
QuicTransportError read_new_connection_id(cont::WireReader& in, QuicFrame& frame) noexcept
{
    u8 length = 0U;
    if (!take_quic_varint(in, frame.sequence) || !take_quic_varint(in, frame.retire_prior_to) || !in.take_u8(length) ||
        length == 0U || length > crypto::kQuicMaxConnectionIdBytes || !in.take_bytes(length, frame.data) ||
        !in.take_bytes(kQuicResetTokenBytes, frame.reset_token))
    {
        return QuicTransportError::FrameEncodingError;
    }
    // Section 19.15: a Retire Prior To above the Sequence Number.
    return (frame.retire_prior_to <= frame.sequence) ? QuicTransportError::NoError
                                                     : QuicTransportError::FrameEncodingError;
}

QuicTransportError read_close(cont::WireReader& in, bool application, QuicFrame& frame) noexcept
{
    frame.kind = QuicFrameKind::ConnectionClose;
    frame.application = application;
    if (!take_quic_varint(in, frame.error_code) || (!application && !take_quic_varint(in, frame.frame_type)) ||
        !take_length_bytes(in, frame.data))
    {
        return QuicTransportError::FrameEncodingError;
    }
    return QuicTransportError::NoError;
}

// RFC 10069 section 4: a frame's path ID, or Maximum Path Identifier, above kQuicMaxPathId is above every limit an
// end may announce, PROTOCOL_VIOLATION; a malformed field before it FRAME_ENCODING_ERROR.
QuicTransportError path_bound(QuicTransportError read, u64 value) noexcept
{
    if (read != QuicTransportError::NoError)
    {
        return read;
    }
    return (value <= kQuicMaxPathId) ? QuicTransportError::NoError : QuicTransportError::ProtocolViolation;
}

// A multipath frame of a path ID and the varint `second` after it.
QuicTransportError read_path_pair(cont::WireReader& in, QuicFrameKind kind, u64& second, QuicFrame& frame) noexcept
{
    frame.kind = kind;
    const bool read = take_quic_varint(in, frame.path_id) && take_quic_varint(in, second);
    return path_bound(read ? QuicTransportError::NoError : QuicTransportError::FrameEncodingError, frame.path_id);
}

QuicTransportError read_multipath(cont::WireReader& in, u64 type, QuicFrame& frame) noexcept
{
    switch (type)
    {
    case kTypePathAck:
    case kTypePathAckEcn:
    case kTypePathAckTimes:
    case kTypePathAckTimesEcn:
    {
        frame.kind = QuicFrameKind::PathAck;
        if (!take_quic_varint(in, frame.path_id))
        {
            return QuicTransportError::FrameEncodingError;
        }
        QuicTransportError error = read_ack(in, type == kTypePathAckEcn || type == kTypePathAckTimesEcn, frame.ack);
        if (error == QuicTransportError::NoError && (type == kTypePathAckTimes || type == kTypePathAckTimesEcn))
        {
            error = read_timestamps(in, frame.ack);
        }
        return path_bound(error, frame.path_id);
    }
    case kTypePathAbandon:
        return read_path_pair(in, QuicFrameKind::PathAbandon, frame.error_code, frame);
    case kTypePathBackup:
    case kTypePathAvailable:
        frame.backup = type == kTypePathBackup;
        return read_path_pair(in, QuicFrameKind::PathStatus, frame.sequence, frame);
    case kTypePathNewConnectionId:
        frame.kind = QuicFrameKind::PathNewConnectionId;
        if (!take_quic_varint(in, frame.path_id))
        {
            return QuicTransportError::FrameEncodingError;
        }
        return path_bound(read_new_connection_id(in, frame), frame.path_id);
    case kTypePathRetireConnectionId:
        return read_path_pair(in, QuicFrameKind::PathRetireConnectionId, frame.sequence, frame);
    case kTypeMaxPathId:
    case kTypePathsBlocked:
    {
        frame.kind = (type == kTypeMaxPathId) ? QuicFrameKind::MaxPathId : QuicFrameKind::PathsBlocked;
        const bool read = take_quic_varint(in, frame.value);
        return path_bound(read ? QuicTransportError::NoError : QuicTransportError::FrameEncodingError, frame.value);
    }
    case kTypePathCidsBlocked:
        return read_path_pair(in, QuicFrameKind::PathCidsBlocked, frame.sequence, frame);
    default:
        return QuicTransportError::FrameEncodingError; // section 12.4: an unknown frame type
    }
}

// A frame of one varint field (`field`) and the kind it is.
QuicTransportError read_one(cont::WireReader& in, QuicFrameKind kind, u64& field, QuicFrame& frame) noexcept
{
    frame.kind = kind;
    return take_quic_varint(in, field) ? QuicTransportError::NoError : QuicTransportError::FrameEncodingError;
}

// A frame of a stream ID and one more varint field.
QuicTransportError read_two(cont::WireReader& in, QuicFrameKind kind, u64& second, QuicFrame& frame) noexcept
{
    frame.kind = kind;
    return (take_quic_varint(in, frame.stream_id) && take_quic_varint(in, second))
               ? QuicTransportError::NoError
               : QuicTransportError::FrameEncodingError;
}

QuicTransportError read_streams_limit(cont::WireReader& in, QuicFrameKind kind, bool bidirectional,
                                      QuicFrame& frame) noexcept
{
    frame.kind = kind;
    frame.bidirectional = bidirectional;
    if (!take_quic_varint(in, frame.value) || frame.value > kQuicMaxStreams)
    {
        return QuicTransportError::FrameEncodingError; // sections 19.11 and 19.14
    }
    return QuicTransportError::NoError;
}

QuicTransportError read_body(cont::WireReader& in, u64 type, QuicFrame& frame) noexcept
{
    if (type >= kQuicStreamTypeBase && type <= kTypeStreamLast)
    {
        return read_stream(in, type, frame);
    }
    switch (type)
    {
    case kTypePing:
        frame.kind = QuicFrameKind::Ping;
        return QuicTransportError::NoError;
    case kTypeAck:
    case kTypeAckEcn:
        frame.kind = QuicFrameKind::Ack;
        return read_ack(in, type == kTypeAckEcn, frame.ack);
    case kTypeAckTimes:
    case kTypeAckTimesEcn:
    {
        frame.kind = QuicFrameKind::Ack;
        const QuicTransportError error = read_ack(in, type == kTypeAckTimesEcn, frame.ack);
        return (error != QuicTransportError::NoError) ? error : read_timestamps(in, frame.ack);
    }
    case kTypeResetStream:
        frame.kind = QuicFrameKind::ResetStream;
        return (take_quic_varint(in, frame.stream_id) && take_quic_varint(in, frame.error_code) &&
                take_quic_varint(in, frame.value))
                   ? QuicTransportError::NoError
                   : QuicTransportError::FrameEncodingError;
    case kTypeResetStreamAt:
        frame.kind = QuicFrameKind::ResetStreamAt;
        // The Reliable Size must not pass the Final Size (draft-ietf-quic-reliable-stream-reset section 4).
        return (take_quic_varint(in, frame.stream_id) && take_quic_varint(in, frame.error_code) &&
                take_quic_varint(in, frame.value) && take_quic_varint(in, frame.offset) && frame.offset <= frame.value)
                   ? QuicTransportError::NoError
                   : QuicTransportError::FrameEncodingError;
    case kTypeStopSending:
        return read_two(in, QuicFrameKind::StopSending, frame.error_code, frame);
    case kTypeCrypto:
        frame.kind = QuicFrameKind::Crypto;
        if (!take_quic_varint(in, frame.offset) || !take_length_bytes(in, frame.data))
        {
            return QuicTransportError::FrameEncodingError;
        }
        return end_fits(frame.offset, frame.data.size()) ? QuicTransportError::NoError
                                                         : QuicTransportError::FrameEncodingError;
    case kTypeNewToken:
        frame.kind = QuicFrameKind::NewToken;
        return (take_length_bytes(in, frame.data) && !frame.data.empty()) ? QuicTransportError::NoError
                                                                         : QuicTransportError::FrameEncodingError;
    case kTypeMaxData:
        return read_one(in, QuicFrameKind::MaxData, frame.value, frame);
    case kTypeMaxStreamData:
        return read_two(in, QuicFrameKind::MaxStreamData, frame.value, frame);
    case kTypeMaxStreamsBidi:
    case kTypeMaxStreamsUni:
        return read_streams_limit(in, QuicFrameKind::MaxStreams, type == kTypeMaxStreamsBidi, frame);
    case kTypeDataBlocked:
        return read_one(in, QuicFrameKind::DataBlocked, frame.value, frame);
    case kTypeStreamDataBlocked:
        return read_two(in, QuicFrameKind::StreamDataBlocked, frame.value, frame);
    case kTypeStreamsBlockedBidi:
    case kTypeStreamsBlockedUni:
        return read_streams_limit(in, QuicFrameKind::StreamsBlocked, type == kTypeStreamsBlockedBidi, frame);
    case kTypeNewConnectionId:
        frame.kind = QuicFrameKind::NewConnectionId;
        return read_new_connection_id(in, frame);
    case kTypeRetireConnectionId:
        return read_one(in, QuicFrameKind::RetireConnectionId, frame.sequence, frame);
    case kTypePathChallenge:
    case kTypePathResponse:
        frame.kind = (type == kTypePathChallenge) ? QuicFrameKind::PathChallenge : QuicFrameKind::PathResponse;
        return in.take_bytes(kQuicPathDataBytes, frame.data) ? QuicTransportError::NoError
                                                             : QuicTransportError::FrameEncodingError;
    case kTypeCloseTransport:
    case kTypeCloseApplication:
        return read_close(in, type == kTypeCloseApplication, frame);
    case kTypeHandshakeDone:
        frame.kind = QuicFrameKind::HandshakeDone;
        return QuicTransportError::NoError;
    case kTypeAckFrequency:
        frame.kind = QuicFrameKind::AckFrequency;
        return (take_quic_varint(in, frame.sequence) && take_quic_varint(in, frame.frequency.threshold) &&
                take_quic_varint(in, frame.frequency.max_ack_delay_us) &&
                take_quic_varint(in, frame.frequency.reordering))
                   ? QuicTransportError::NoError
                   : QuicTransportError::FrameEncodingError;
    case kTypeImmediateAck:
        frame.kind = QuicFrameKind::ImmediateAck;
        return QuicTransportError::NoError;
    case kTypeDatagram:
        frame.kind = QuicFrameKind::Datagram;
        frame.to_end = true;
        return in.take_bytes(in.rest().size(), frame.data) ? QuicTransportError::NoError
                                                          : QuicTransportError::FrameEncodingError;
    case kTypeDatagramLength:
        frame.kind = QuicFrameKind::Datagram;
        return take_length_bytes(in, frame.data) ? QuicTransportError::NoError
                                                 : QuicTransportError::FrameEncodingError;
    case kTypeObservedV4:
    case kTypeObservedV6:
    {
        // The type's least significant bit names the family (draft-ietf-quic-address-discovery-01 section 4.1).
        frame.kind = QuicFrameKind::ObservedAddress;
        u16 port = 0U;
        const bool read = take_quic_varint(in, frame.sequence) &&
                          in.take_bytes((type == kTypeObservedV4) ? kIpv4Bytes : kIpv6Bytes, frame.data) &&
                          in.take_u16(port);
        frame.value = port;
        return read ? QuicTransportError::NoError : QuicTransportError::FrameEncodingError;
    }
    default:
        return read_multipath(in, type, frame);
    }
}

// The wire type `frame` is written with.
u64 wire_type(const QuicFrame& frame) noexcept
{
    switch (frame.kind)
    {
    case QuicFrameKind::Padding:
        return kTypePadding;
    case QuicFrameKind::Ping:
        return kTypePing;
    case QuicFrameKind::Ack:
        return kTypeAck;
    case QuicFrameKind::ResetStream:
        return kTypeResetStream;
    case QuicFrameKind::ResetStreamAt:
        return kTypeResetStreamAt;
    case QuicFrameKind::StopSending:
        return kTypeStopSending;
    case QuicFrameKind::Crypto:
        return kTypeCrypto;
    case QuicFrameKind::NewToken:
        return kTypeNewToken;
    case QuicFrameKind::Stream:
        return kQuicStreamTypeBase | (frame.offset != 0U ? kQuicStreamBitOffset : 0U) |
               (frame.to_end ? 0U : kQuicStreamBitLength) | (frame.fin ? kQuicStreamBitFin : 0U);
    case QuicFrameKind::MaxData:
        return kTypeMaxData;
    case QuicFrameKind::MaxStreamData:
        return kTypeMaxStreamData;
    case QuicFrameKind::MaxStreams:
        return frame.bidirectional ? kTypeMaxStreamsBidi : kTypeMaxStreamsUni;
    case QuicFrameKind::DataBlocked:
        return kTypeDataBlocked;
    case QuicFrameKind::StreamDataBlocked:
        return kTypeStreamDataBlocked;
    case QuicFrameKind::StreamsBlocked:
        return frame.bidirectional ? kTypeStreamsBlockedBidi : kTypeStreamsBlockedUni;
    case QuicFrameKind::NewConnectionId:
        return kTypeNewConnectionId;
    case QuicFrameKind::RetireConnectionId:
        return kTypeRetireConnectionId;
    case QuicFrameKind::PathChallenge:
        return kTypePathChallenge;
    case QuicFrameKind::PathResponse:
        return kTypePathResponse;
    case QuicFrameKind::ConnectionClose:
        return frame.application ? kTypeCloseApplication : kTypeCloseTransport;
    case QuicFrameKind::HandshakeDone:
        return kTypeHandshakeDone;
    case QuicFrameKind::Datagram:
        return frame.to_end ? kTypeDatagram : kTypeDatagramLength;
    case QuicFrameKind::ObservedAddress:
        return (frame.data.size() == kIpv4Bytes) ? kTypeObservedV4 : kTypeObservedV6;
    case QuicFrameKind::PathAck:
        return kTypePathAck;
    case QuicFrameKind::PathAbandon:
        return kTypePathAbandon;
    case QuicFrameKind::PathStatus:
        return frame.backup ? kTypePathBackup : kTypePathAvailable;
    case QuicFrameKind::PathNewConnectionId:
        return kTypePathNewConnectionId;
    case QuicFrameKind::PathRetireConnectionId:
        return kTypePathRetireConnectionId;
    case QuicFrameKind::MaxPathId:
        return kTypeMaxPathId;
    case QuicFrameKind::PathsBlocked:
        return kTypePathsBlocked;
    case QuicFrameKind::PathCidsBlocked:
        return kTypePathCidsBlocked;
    case QuicFrameKind::AckFrequency:
        return kTypeAckFrequency;
    case QuicFrameKind::ImmediateAck:
        return kTypeImmediateAck;
    }
    return kTypePadding;
}

// Adds the bytes of `frame`'s body after its type to `total`; false for a body write_quic_frame refuses.
bool add_body(const QuicFrame& frame, usize& total) noexcept
{
    const usize data = frame.data.size();
    switch (frame.kind)
    {
    case QuicFrameKind::Padding:
    case QuicFrameKind::Ack:
    case QuicFrameKind::PathAck:
        return false; // PADDING is sized by quic_frame_bytes itself; ACK frames are write_quic_ack's, PATH_ACK
                      // frames write_quic_path_ack's
    case QuicFrameKind::Ping:
    case QuicFrameKind::HandshakeDone:
    case QuicFrameKind::ImmediateAck:
        return true;
    case QuicFrameKind::AckFrequency:
        return add_varint(total, frame.sequence) && add_varint(total, frame.frequency.threshold) &&
               add_varint(total, frame.frequency.max_ack_delay_us) && add_varint(total, frame.frequency.reordering);
    case QuicFrameKind::ResetStream:
        return add_varint(total, frame.stream_id) && add_varint(total, frame.error_code) &&
               add_varint(total, frame.value);
    case QuicFrameKind::ResetStreamAt:
        return frame.offset <= frame.value && add_varint(total, frame.stream_id) &&
               add_varint(total, frame.error_code) && add_varint(total, frame.value) && add_varint(total, frame.offset);
    case QuicFrameKind::StopSending:
        return add_varint(total, frame.stream_id) && add_varint(total, frame.error_code);
    case QuicFrameKind::Crypto:
        total += data;
        return end_fits(frame.offset, data) && add_varint(total, frame.offset) && add_varint(total, data);
    case QuicFrameKind::NewToken:
        total += data;
        return data != 0U && add_varint(total, data);
    case QuicFrameKind::Stream:
        total += data;
        return end_fits(frame.offset, data) && add_varint(total, frame.stream_id) &&
               (frame.offset == 0U || add_varint(total, frame.offset)) && (frame.to_end || add_varint(total, data));
    case QuicFrameKind::MaxData:
    case QuicFrameKind::DataBlocked:
        return add_varint(total, frame.value);
    case QuicFrameKind::MaxStreamData:
    case QuicFrameKind::StreamDataBlocked:
        return add_varint(total, frame.stream_id) && add_varint(total, frame.value);
    case QuicFrameKind::MaxStreams:
    case QuicFrameKind::StreamsBlocked:
        return frame.value <= kQuicMaxStreams && add_varint(total, frame.value);
    case QuicFrameKind::NewConnectionId:
    case QuicFrameKind::PathNewConnectionId:
        total += 1U + data + kQuicResetTokenBytes;
        return data != 0U && data <= crypto::kQuicMaxConnectionIdBytes &&
               frame.reset_token.size() == kQuicResetTokenBytes && frame.retire_prior_to <= frame.sequence &&
               add_varint(total, frame.sequence) && add_varint(total, frame.retire_prior_to) &&
               (frame.kind == QuicFrameKind::NewConnectionId ||
                (frame.path_id <= kQuicMaxPathId && add_varint(total, frame.path_id)));
    case QuicFrameKind::RetireConnectionId:
        return add_varint(total, frame.sequence);
    case QuicFrameKind::PathChallenge:
    case QuicFrameKind::PathResponse:
        total += data;
        return data == kQuicPathDataBytes;
    case QuicFrameKind::ConnectionClose:
        total += data;
        return add_varint(total, frame.error_code) && (frame.application || add_varint(total, frame.frame_type)) &&
               add_varint(total, data);
    case QuicFrameKind::Datagram:
        total += data;
        return frame.to_end || add_varint(total, data);
    case QuicFrameKind::ObservedAddress:
        total += data + sizeof(u16);
        return (data == kIpv4Bytes || data == kIpv6Bytes) && frame.value <= kMaxPort &&
               add_varint(total, frame.sequence);
    case QuicFrameKind::PathAbandon:
        return frame.path_id <= kQuicMaxPathId && add_varint(total, frame.path_id) &&
               add_varint(total, frame.error_code);
    case QuicFrameKind::PathStatus:
    case QuicFrameKind::PathRetireConnectionId:
    case QuicFrameKind::PathCidsBlocked:
        return frame.path_id <= kQuicMaxPathId && add_varint(total, frame.path_id) &&
               add_varint(total, frame.sequence);
    case QuicFrameKind::MaxPathId:
    case QuicFrameKind::PathsBlocked:
        return frame.value <= kQuicMaxPathId && add_varint(total, frame.value);
    }
    return false;
}

void write_body(const QuicFrame& frame, cont::WireWriter& out) noexcept
{
    switch (frame.kind)
    {
    case QuicFrameKind::Padding:
    case QuicFrameKind::Ack:
    case QuicFrameKind::PathAck:
    case QuicFrameKind::Ping:
    case QuicFrameKind::HandshakeDone:
    case QuicFrameKind::ImmediateAck:
        break;
    case QuicFrameKind::AckFrequency:
        put_quic_varint(out, frame.sequence);
        put_quic_varint(out, frame.frequency.threshold);
        put_quic_varint(out, frame.frequency.max_ack_delay_us);
        put_quic_varint(out, frame.frequency.reordering);
        break;
    case QuicFrameKind::ResetStream:
        put_quic_varint(out, frame.stream_id);
        put_quic_varint(out, frame.error_code);
        put_quic_varint(out, frame.value);
        break;
    case QuicFrameKind::ResetStreamAt:
        put_quic_varint(out, frame.stream_id);
        put_quic_varint(out, frame.error_code);
        put_quic_varint(out, frame.value);
        put_quic_varint(out, frame.offset);
        break;
    case QuicFrameKind::StopSending:
        put_quic_varint(out, frame.stream_id);
        put_quic_varint(out, frame.error_code);
        break;
    case QuicFrameKind::Crypto:
        put_quic_varint(out, frame.offset);
        put_quic_varint(out, frame.data.size());
        out.put_bytes(frame.data);
        break;
    case QuicFrameKind::NewToken:
        put_quic_varint(out, frame.data.size());
        out.put_bytes(frame.data);
        break;
    case QuicFrameKind::Stream:
        put_quic_varint(out, frame.stream_id);
        if (frame.offset != 0U)
        {
            put_quic_varint(out, frame.offset);
        }
        if (!frame.to_end)
        {
            put_quic_varint(out, frame.data.size());
        }
        out.put_bytes(frame.data);
        break;
    case QuicFrameKind::MaxData:
    case QuicFrameKind::DataBlocked:
    case QuicFrameKind::MaxStreams:
    case QuicFrameKind::StreamsBlocked:
        put_quic_varint(out, frame.value);
        break;
    case QuicFrameKind::MaxStreamData:
    case QuicFrameKind::StreamDataBlocked:
        put_quic_varint(out, frame.stream_id);
        put_quic_varint(out, frame.value);
        break;
    case QuicFrameKind::NewConnectionId:
    case QuicFrameKind::PathNewConnectionId:
        if (frame.kind == QuicFrameKind::PathNewConnectionId)
        {
            put_quic_varint(out, frame.path_id);
        }
        put_quic_varint(out, frame.sequence);
        put_quic_varint(out, frame.retire_prior_to);
        out.put_u8(static_cast<u8>(frame.data.size()));
        out.put_bytes(frame.data);
        out.put_bytes(frame.reset_token);
        break;
    case QuicFrameKind::RetireConnectionId:
        put_quic_varint(out, frame.sequence);
        break;
    case QuicFrameKind::PathChallenge:
    case QuicFrameKind::PathResponse:
        out.put_bytes(frame.data);
        break;
    case QuicFrameKind::ConnectionClose:
        put_quic_varint(out, frame.error_code);
        if (!frame.application)
        {
            put_quic_varint(out, frame.frame_type);
        }
        put_quic_varint(out, frame.data.size());
        out.put_bytes(frame.data);
        break;
    case QuicFrameKind::Datagram:
        if (!frame.to_end)
        {
            put_quic_varint(out, frame.data.size());
        }
        out.put_bytes(frame.data);
        break;
    case QuicFrameKind::ObservedAddress:
        put_quic_varint(out, frame.sequence);
        out.put_bytes(frame.data);
        out.put_u16(static_cast<u16>(frame.value));
        break;
    case QuicFrameKind::PathAbandon:
        put_quic_varint(out, frame.path_id);
        put_quic_varint(out, frame.error_code);
        break;
    case QuicFrameKind::PathStatus:
    case QuicFrameKind::PathRetireConnectionId:
    case QuicFrameKind::PathCidsBlocked:
        put_quic_varint(out, frame.path_id);
        put_quic_varint(out, frame.sequence);
        break;
    case QuicFrameKind::MaxPathId:
    case QuicFrameKind::PathsBlocked:
        put_quic_varint(out, frame.value);
        break;
    }
}

// Whether `ranges` are in the order write_quic_ack takes: largest first, disjoint and not adjacent.
bool ack_ranges_valid(cont::ConstSpan<QuicAckRange> ranges) noexcept
{
    if (ranges.empty())
    {
        return false;
    }
    for (usize index = 0U; index < ranges.size(); ++index)
    {
        const QuicAckRange& range = ranges[index];
        if (range.smallest > range.largest || range.largest > kQuicMaxVarint)
        {
            return false;
        }
        if (index != 0U && (ranges[index - 1U].smallest < 2U || range.largest > ranges[index - 1U].smallest - 2U))
        {
            return false;
        }
    }
    return true;
}

// Whether `number` lies in one of `ranges` (largest first).
bool acknowledged(cont::ConstSpan<QuicAckRange> ranges, u64 number) noexcept
{
    return std::ranges::any_of(ranges, [number](const QuicAckRange& range)
                               { return number >= range.smallest && number <= range.largest; });
}

// Whether `timestamps` are in an ACK_RECEIVE_TIMESTAMPS frame's order for `ranges`: times not rising, each packet
// acknowledged by the frame.
bool timestamps_valid(cont::ConstSpan<QuicAckRange> ranges, cont::ConstSpan<QuicReceiveTimestamp> timestamps) noexcept
{
    for (usize index = 0U; index < timestamps.size(); ++index)
    {
        const QuicReceiveTimestamp& stamp = timestamps[index];
        if (stamp.time > kQuicMaxVarint || !acknowledged(ranges, stamp.number) ||
            (index != 0U && stamp.time > timestamps[index - 1U].time))
        {
            return false;
        }
    }
    return true;
}

// The timestamps of the Timestamp Range starting at `first`: a run of packet numbers each one below the last.
usize range_length(cont::ConstSpan<QuicReceiveTimestamp> timestamps, usize first) noexcept
{
    usize end = first + 1U;
    while (end < timestamps.size() && timestamps[end - 1U].number != 0U &&
           timestamps[end].number == timestamps[end - 1U].number - 1U)
    {
        ++end;
    }
    return end - first;
}

// The Receive Timestamps of valid `timestamps` below `largest`: their bytes added to `total`, and written to `out`
// when it is given. Every value is a varint: numbers are at most `largest`, and times at most kQuicMaxVarint and not
// rising.
void emit_timestamps(u64 largest, cont::ConstSpan<QuicReceiveTimestamp> timestamps, usize& total,
                     cont::WireWriter* out) noexcept
{
    const auto put = [&total, out](u64 value) noexcept
    {
        total += quic_varint_bytes(value);
        if (out != nullptr)
        {
            put_quic_varint(*out, value);
        }
    };
    u64 range_count = 0U;
    for (usize index = 0U; index < timestamps.size(); index += range_length(timestamps, index))
    {
        ++range_count;
    }
    put(range_count);
    for (usize index = 0U; index < timestamps.size();)
    {
        const usize length = range_length(timestamps, index);
        put(largest - timestamps[index].number);
        put(length - 1U); // the Additional Timestamp Delta Count
        for (usize at = index; at < index + length; ++at)
        {
            put((at == 0U) ? timestamps[at].time : timestamps[at - 1U].time - timestamps[at].time);
        }
        index += length;
    }
}

// The wire type of an ACK or a PATH_ACK frame, with ECN counts or not and timestamps or not.
u64 ack_type(const EcnCounts* ecn, cont::ConstSpan<QuicReceiveTimestamp> timestamps) noexcept
{
    if (timestamps.empty())
    {
        return (ecn != nullptr) ? kTypeAckEcn : kTypeAck;
    }
    return (ecn != nullptr) ? kTypeAckTimesEcn : kTypeAckTimes;
}

u64 path_ack_type(const EcnCounts* ecn, cont::ConstSpan<QuicReceiveTimestamp> timestamps) noexcept
{
    if (timestamps.empty())
    {
        return (ecn != nullptr) ? kTypePathAckEcn : kTypePathAck;
    }
    return (ecn != nullptr) ? kTypePathAckTimesEcn : kTypePathAckTimes;
}

// A frame of the ACK family: its wire type, the path ID PATH_ACK writes after it (none for ACK), and its fields.
struct AckFrame
{
    u64 type = kTypeAck;
    const u64* path = nullptr;
    cont::ConstSpan<QuicAckRange> ranges;
    u64 delay = 0U;
    const EcnCounts* ecn = nullptr;
    cont::ConstSpan<QuicReceiveTimestamp> timestamps;
};

// The frame's bytes; 0 for ranges or timestamps out of order, a value above kQuicMaxVarint or a path above
// kQuicMaxPathId.
usize ack_bytes(const AckFrame& frame) noexcept
{
    const cont::ConstSpan<QuicAckRange> ranges = frame.ranges;
    if (!ack_ranges_valid(ranges) || !timestamps_valid(ranges, frame.timestamps) ||
        (frame.path != nullptr && *frame.path > kQuicMaxPathId))
    {
        return 0U;
    }
    usize total = quic_varint_bytes(frame.type);
    if ((frame.path != nullptr && !add_varint(total, *frame.path)) || !add_varint(total, ranges[0].largest) ||
        !add_varint(total, frame.delay) || !add_varint(total, ranges.size() - 1U) ||
        !add_varint(total, ranges[0].largest - ranges[0].smallest))
    {
        return 0U;
    }
    for (usize index = 1U; index < ranges.size(); ++index)
    {
        // Both values are below kQuicMaxVarint: ack_ranges_valid bounded every range.
        static_cast<void>(add_varint(total, ranges[index - 1U].smallest - ranges[index].largest - 2U));
        static_cast<void>(add_varint(total, ranges[index].largest - ranges[index].smallest));
    }
    const EcnCounts* ecn = frame.ecn;
    if (ecn != nullptr &&
        (!add_varint(total, ecn->ect0) || !add_varint(total, ecn->ect1) || !add_varint(total, ecn->ce)))
    {
        return 0U;
    }
    if (!frame.timestamps.empty())
    {
        emit_timestamps(ranges[0].largest, frame.timestamps, total, nullptr);
    }
    return total;
}

// Writes the frame at the start of `out` and returns its bytes; 0, writing nothing, when refused or too large.
usize write_ack(const AckFrame& frame, cont::Span<u8> out) noexcept
{
    const usize bytes = ack_bytes(frame);
    if (bytes == 0U || bytes > out.size())
    {
        return 0U;
    }
    const cont::ConstSpan<QuicAckRange> ranges = frame.ranges;
    cont::WireWriter writer(out.first(bytes));
    put_quic_varint(writer, frame.type);
    if (frame.path != nullptr)
    {
        put_quic_varint(writer, *frame.path);
    }
    put_quic_varint(writer, ranges[0].largest);
    put_quic_varint(writer, frame.delay);
    put_quic_varint(writer, ranges.size() - 1U);
    put_quic_varint(writer, ranges[0].largest - ranges[0].smallest);
    for (usize index = 1U; index < ranges.size(); ++index)
    {
        put_quic_varint(writer, ranges[index - 1U].smallest - ranges[index].largest - 2U);
        put_quic_varint(writer, ranges[index].largest - ranges[index].smallest);
    }
    if (frame.ecn != nullptr)
    {
        put_quic_varint(writer, frame.ecn->ect0);
        put_quic_varint(writer, frame.ecn->ect1);
        put_quic_varint(writer, frame.ecn->ce);
    }
    if (!frame.timestamps.empty())
    {
        usize total = 0U;
        emit_timestamps(ranges[0].largest, frame.timestamps, total, &writer);
    }
    return bytes;
}
} // namespace

bool quic_frame_ack_eliciting(QuicFrameKind kind) noexcept
{
    return kind != QuicFrameKind::Ack && kind != QuicFrameKind::PathAck && kind != QuicFrameKind::Padding &&
           kind != QuicFrameKind::ConnectionClose;
}

bool quic_frame_congestion_controlled(QuicFrameKind kind) noexcept
{
    return kind != QuicFrameKind::Ack && kind != QuicFrameKind::PathAck;
}

bool quic_frame_probing(QuicFrameKind kind) noexcept
{
    return kind == QuicFrameKind::Padding || kind == QuicFrameKind::NewConnectionId ||
           kind == QuicFrameKind::PathChallenge || kind == QuicFrameKind::PathResponse ||
           kind == QuicFrameKind::ObservedAddress || kind == QuicFrameKind::PathNewConnectionId;
}

bool quic_frame_multipath(QuicFrameKind kind) noexcept
{
    return kind >= QuicFrameKind::PathAck && kind <= QuicFrameKind::PathCidsBlocked;
}

bool quic_frame_ack_frequency(QuicFrameKind kind) noexcept
{
    return kind == QuicFrameKind::AckFrequency || kind == QuicFrameKind::ImmediateAck;
}

bool quic_frame_allowed(QuicFrameKind kind, bool application_close, QuicPacketType packet, bool from_server) noexcept
{
    switch (packet)
    {
    case QuicPacketType::Initial:
    case QuicPacketType::Handshake:
        return kind == QuicFrameKind::Padding || kind == QuicFrameKind::Ping || kind == QuicFrameKind::Ack ||
               kind == QuicFrameKind::Crypto || (kind == QuicFrameKind::ConnectionClose && !application_close);
    case QuicPacketType::ZeroRtt:
        return !from_server && kind != QuicFrameKind::Ack && kind != QuicFrameKind::Crypto &&
               kind != QuicFrameKind::NewToken && kind != QuicFrameKind::PathResponse &&
               kind != QuicFrameKind::HandshakeDone && !quic_frame_multipath(kind) &&
               !quic_frame_ack_frequency(kind);
    case QuicPacketType::OneRtt:
        return from_server || (kind != QuicFrameKind::NewToken && kind != QuicFrameKind::HandshakeDone);
    case QuicPacketType::Retry:
    case QuicPacketType::VersionNegotiation:
    case QuicPacketType::OtherVersion:
        return false;
    }
    return false;
}

QuicTransportError read_quic_frame(cont::WireReader& in, QuicFrame& out) noexcept
{
    cont::WireReader reader = in;
    const usize start = reader.consumed();
    u64 type = 0U;
    if (!take_quic_varint(reader, type))
    {
        return QuicTransportError::FrameEncodingError;
    }
    if (reader.consumed() - start != quic_varint_bytes(type))
    {
        return QuicTransportError::ProtocolViolation; // section 12.4: a type in a longer encoding than its shortest
    }
    QuicFrame frame;
    if (type == kTypePadding)
    {
        // A run of PADDING bytes is one frame: a padded packet is read in one step, not one per byte.
        const cont::ConstSpan<u8> rest = reader.rest();
        usize run = 0U;
        while (run < rest.size() && rest[run] == 0U)
        {
            ++run;
        }
        cont::ConstSpan<u8> zeros;
        const bool taken = reader.take_bytes(run, zeros);
        static_cast<void>(taken); // the run lies within the rest
        frame.kind = QuicFrameKind::Padding;
        frame.data = in.rest().first(1U + run);
    }
    else
    {
        const QuicTransportError error = read_body(reader, type, frame);
        if (error != QuicTransportError::NoError)
        {
            return error;
        }
    }
    in = reader;
    out = frame;
    return QuicTransportError::NoError;
}

QuicAckRanges::QuicAckRanges(const QuicAck& ack) noexcept
    : m_in(ack.ranges), m_largest(ack.largest), m_smallest(ack.largest - ack.first_range), m_left(ack.range_count)
{
}

bool QuicAckRanges::next(QuicAckRange& out) noexcept
{
    if (m_first)
    {
        m_first = false;
        out = QuicAckRange{m_smallest, m_largest};
        return true;
    }
    if (m_left == 0U)
    {
        return false;
    }
    u64 gap = 0U;
    u64 length = 0U;
    if (!take_quic_varint(m_in, gap) || !take_quic_varint(m_in, length))
    {
        m_left = 0U; // not reached for an ACK read_quic_frame accepted
        return false;
    }
    --m_left;
    const u64 largest = m_smallest - gap - 2U;
    m_smallest = largest - length;
    out = QuicAckRange{m_smallest, largest};
    return true;
}

QuicAckTimestamps::QuicAckTimestamps(const QuicAck& ack) noexcept
    : m_in(ack.timestamp_ranges), m_largest(ack.largest), m_ranges_left(ack.timestamp_range_count)
{
}

bool QuicAckTimestamps::next(QuicReceiveTimestamp& out) noexcept
{
    if (m_left == 0U)
    {
        u64 below = 0U;
        u64 additional = 0U;
        if (m_ranges_left == 0U || !take_quic_varint(m_in, below) || !take_quic_varint(m_in, additional))
        {
            m_ranges_left = 0U; // the last range, or not reached for a frame read_quic_frame accepted
            return false;
        }
        --m_ranges_left;
        m_number = m_largest - below;
        m_left = additional + 1U; // a varint, so no wrap
    }
    u64 delta = 0U;
    if (!take_quic_varint(m_in, delta))
    {
        m_ranges_left = 0U;
        m_left = 0U;
        return false;
    }
    m_time = m_first ? delta : m_time - delta;
    m_first = false;
    out = QuicReceiveTimestamp{m_number, m_time};
    --m_left;
    if (m_left != 0U)
    {
        --m_number; // read_quic_frame checked the range reaches no number below 0
    }
    return true;
}

usize quic_frame_bytes(const QuicFrame& frame) noexcept
{
    if (frame.kind == QuicFrameKind::Padding)
    {
        return frame.data.size();
    }
    usize total = quic_varint_bytes(wire_type(frame));
    return add_body(frame, total) ? total : 0U;
}

usize write_quic_frame(const QuicFrame& frame, cont::Span<u8> out) noexcept
{
    if (frame.kind == QuicFrameKind::Padding)
    {
        const usize bytes = frame.data.size();
        if (bytes == 0U || bytes > out.size())
        {
            return 0U;
        }
        for (usize index = 0U; index < bytes; ++index)
        {
            out[index] = 0U;
        }
        return bytes;
    }
    // quic_frame_bytes() with the type found once for its size and its encoding.
    const u64 type = wire_type(frame);
    usize bytes = quic_varint_bytes(type);
    if (!add_body(frame, bytes) || bytes > out.size())
    {
        return 0U;
    }
    cont::WireWriter writer(out.first(bytes));
    put_quic_varint(writer, type);
    write_body(frame, writer);
    return bytes;
}

usize quic_ack_bytes(cont::ConstSpan<QuicAckRange> ranges, u64 delay, const EcnCounts* ecn,
                     cont::ConstSpan<QuicReceiveTimestamp> timestamps) noexcept
{
    return ack_bytes(AckFrame{ack_type(ecn, timestamps), nullptr, ranges, delay, ecn, timestamps});
}

usize write_quic_ack(cont::ConstSpan<QuicAckRange> ranges, u64 delay, const EcnCounts* ecn, cont::Span<u8> out,
                     cont::ConstSpan<QuicReceiveTimestamp> timestamps) noexcept
{
    return write_ack(AckFrame{ack_type(ecn, timestamps), nullptr, ranges, delay, ecn, timestamps}, out);
}

usize quic_path_ack_bytes(u64 path, cont::ConstSpan<QuicAckRange> ranges, u64 delay, const EcnCounts* ecn,
                          cont::ConstSpan<QuicReceiveTimestamp> timestamps) noexcept
{
    return ack_bytes(AckFrame{path_ack_type(ecn, timestamps), &path, ranges, delay, ecn, timestamps});
}

usize write_quic_path_ack(u64 path, cont::ConstSpan<QuicAckRange> ranges, u64 delay, const EcnCounts* ecn,
                          cont::Span<u8> out, cont::ConstSpan<QuicReceiveTimestamp> timestamps) noexcept
{
    return write_ack(AckFrame{path_ack_type(ecn, timestamps), &path, ranges, delay, ecn, timestamps}, out);
}

} // namespace crd::net
