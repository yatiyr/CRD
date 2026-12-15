#pragma once

// crd-net -- a QUIC connection: the TLS handshake carried to confirmation, recovery, the connection's frames and its
// close (4.2a; contract: docs/design/network-foundation.md#quic-connection). Sources: RFC 9000 sections 2 to 4, 5.1,
// 7, 8, 10 (10.3's stateless reset), 12, 13, 14, 17.2, 19 and 21.4, RFC 9001 sections 4 to 6 and 9.2, RFC 9002
// sections 6, 6.4 and 7 and appendix A, RFC 9221 sections 3 to 5, RFC 9287, RFC 9368 sections 2 to 4 and RFC 9369
// sections 4 and 5; for paths RFC 9000 sections 8.2 and 9.
//
//   sans-I/O   receive() takes one datagram from the peer with its arrival time, send() writes the next datagram into
//              the caller's room (called until it returns 0 after every receive() and on_timeout()), and
//              next_timer_ns() names when on_timeout() is due. Nothing reads a clock or a socket.
//   handshake  each level's CRYPTO data goes through S38's buffers into crypto::QuicHandshake and back; every key it
//              has ready is installed after each provide(); the peer's transport parameters are read and checked as
//              they arrive (section 7.3's connection IDs, RFC 9368's version_information); the server confirms on
//              completion and sends HANDSHAKE_DONE until acknowledged, the client confirms on reading it; Initial and
//              Handshake keys and their recovery spaces are discarded at RFC 9001 section 4.9's moments.
//   versions   compatible version negotiation (RFC 9368 section 2.3, RFC 9369 section 4.1): a server reads its
//              client's version_information while the TLS stack reads the ClientHello, before anything is sent, and
//              runs the connection in the first of its versions that the client lists and its first flight converts
//              to: its parameters name it and its CRYPTO frames, Handshake and 1-RTT packets go in it, while the
//              client's Initial packets still open in the original version until the Initial keys go. A client
//              learns the switch from the first server Initial in another version it offered that opens; a server
//              CRYPTO frame in the original version settles the original. Other versions' long headers are then
//              dropped, and tickets and tokens belong to the version the connection runs (RFC 9369 section 5).
//   0-RTT      a client whose ticket allows early data (RFC 9001 section 4.6) sends its streams and datagrams in 0-RTT
//              packets of the original version under the parameters it remembers (RFC 9000 section 7.4.1), until its
//              server's parameters arrive; acceptance with a lowered limit closes with PROTOCOL_VIOLATION, a
//              rejection discards the 0-RTT packets' recovery state (RFC 9002 section 6.4) and resets every stream
//              and the queued datagrams (RFC 9001 section 4.6.2), which handshake().early_data() reports. A server
//              names its early data context (the parameters a client remembers and the application's part), opens
//              0-RTT packets only once it accepted, marks what they carried as replayable (QuicStreamRead::
//              early_bytes, QuicDatagrams::oldest_early) and discards the 0-RTT keys three PTOs after its first 1-RTT
//              packet (section 4.9.3). Packets whose keys may still come are held in a bounded ring and read once
//              they come (section 4.1.4): a server's 0-RTT packets before its ClientHello is complete, Handshake and
//              1-RTT packets ahead of the flight that installs their keys; a server opens no 1-RTT packet before its
//              handshake completes (section 5.7).
//   sending    one datagram coalesces an Initial, a Handshake and a 1-RTT packet, each with its owed ACK; a datagram
//              carrying a client's Initial, a server's ack-eliciting Initial or a PATH_RESPONSE reaches 1200 bytes; a
//              server sends at most three times what it received before the client's address is proven (section
//              8.1); the QUIC bit is greased toward a peer that sent grease_quic_bit and 1-RTT packet numbers are
//              skipped from entropy (section 21.4), so an acknowledgement of one closes with PROTOCOL_VIOLATION.
//   congestion 0-RTT and 1-RTT data go while the congestion controller's window has room for a whole datagram and
//              the pacer's release time has come (RFC 9002 sections 7 and 7.7; congestion.hpp); ACK-only packets,
//              probes and the handshake's CRYPTO data are not held (data_allowed()). Data held back tells the
//              controller its window is used (section 7.8), and a pacer's release time is a timer of next_timer_ns().
//              While the controller's bandwidth probe wants bytes the application has not given (probe_bytes(), GCC),
//              each 1-RTT packet is ack-eliciting and fills its datagram, inside the window and the pacer as any.
//              The policy is the configuration's, swappable live. A link that hands over on a timetable (handover.hpp,
//              LEO satellites) has its schedule: a packet sent where a handover may take it gives its controller no
//              loss or delay signal (StarQUIC's window freeze).
//   path MTU   datagrams take the path's size (quic_pmtu.hpp: RFC 8899, RFC 9000 section 14.3): 1200 bytes, or the
//              configured base, until the handshake is confirmed, then PMTU probes (one 1-RTT packet of PING and
//              PADDING, alone in its datagram and inside the window) search up to max_datagram_bytes and the peer's
//              max_udp_payload_size. A black hole falls back to 1200 bytes; datagrams keep to 1200 bytes while a probe
//              timeout is pending. The controller, the DATAGRAM size and the window's unit follow the size found;
//              probe losses are no congestion signal (section 14.4).
//   ecn        datagrams carry the controller's codepoint (ECT(1) for a scalable one) while the path is tested and once
//              proved to carry ECN (quic_ecn.hpp: RFC 9000 section 13.4); on a validated path each ACK frame's
//              marked packets and CE rise go to the controller (RFC 9002 section 7.1), and a path that turns out to
//              carry no ECN is reported to it once. Received codepoints are counted per space
//              and reported in ACK frames (QuicAckTracker). The host stamps marking() on each datagram it sends.
//   frames     every frame type is dispatched: stream and flow-control frames go to the QuicStreamSet (streams()),
//              DATAGRAM frames to QuicDatagrams (datagrams()); 1-RTT packets carry the connection's own frames, then
//              datagrams, then the stream set's. An ACK only carried along follows waiting datagrams.
//              The peer's connection IDs are held up to this side's active_connection_id_limit with retirement.
//   paths      every datagram arrives on a QuicPath and send() names the path of the one it wrote (sent_path(),
//              quic_path.hpp; design S75). A PATH_CHALLENGE is answered on its own path. A server follows its client:
//              once confirmed, the highest-numbered non-probing packet from another path moves its datagrams there
//              (a NAT rebinding or the client's migration), with an unused peer connection ID when the client changed
//              its own (section 9.5); the new path is validated and held to three times what arrived on it until
//              then, and the path before it is challenged too (section 9.3.3), or abandoned if never validated
//              (section 9.3.2). Datagrams to the new path keep to 1200 bytes until it is validated; then, unless
//              only the port changed, the path MTU search, ECN validation, congestion control, the RTT estimate and
//              the pacer start again, nothing sent before reaching the new estimate (section 9.4). A validation that
//              fails reverts to the last validated path, or closes silently without one (section 9.3.2). A validated
//              path left behind stays known, so the client may return without another validation, until a new path
//              needs its slot; its connection ID is then retired. A client takes datagrams from its server's address
//              alone (section 9).
//   addresses  draft-ietf-quic-address-discovery-01 behind parameters.address_discovery (design S77): an end that
//              offers reports to a peer that asks for them sends each path one OBSERVED_ADDRESS, the address the
//              peer's datagrams come from there, in the first 1-RTT packet on it (the handshake's path, a rebinding's,
//              a migration's), again there only when it is lost; off the active path it rides with a path frame
//              alone. Reports taken (only when asked for: PROTOCOL_VIOLATION otherwise) are kept per path, the newest
//              sequence winning (observed_address()).
//   multipath  RFC 10069 behind parameters.has_initial_max_path_id (design S78): negotiated when both ends offer it
//              (multipath()), with connection IDs of non-zero length both ways (PROTOCOL_VIOLATION otherwise). Each
//              path ID's IDs go in PATH_NEW_CONNECTION_ID and PATH_RETIRE_CONNECTION_ID frames (section 3.2): an ID
//              space opens for each path ID up to this side's limit (initial_max_path_id, at most kQuicMaxPaths - 1),
//              and IDs are issued in those up to the peer's (section 3.2.1). A server opens a path ID's number space
//              in a path slot of its own at the first packet sent to one of that path ID's IDs that authenticates,
//              validates the 4-tuple it came from and sends no data there before (section 3.1); every packet of a
//              path ID is read, acknowledged in PATH_ACK frames (placed by the path choice) and answered in its slot.
//              The peer's frames are read under this side's limit: a path ID above it is PROTOCOL_VIOLATION
//              (section 4), as is a PATH_ACK of a path ID whose number space never opened; one whose state is gone is
//              ignored. The peer's MAX_PATH_ID
//              raises its limit; this side's (local_max_path_id()) rises by one as each path ID closes, the closed
//              one's ID space opening the next and a MAX_PATH_ID owed (sections 3.2.1 and 4.6), so that 1 +
//              initial_max_path_id path IDs stay open for good. PATH_STATUS keeps the newest status
//              (peer_path_status()) and sends this side's (set_path_status()); the two BLOCKED frames are checked and
//              inform. Data goes by the path choice (QuicPathChoice), never on a peer's backup path while one of its
//              others is usable. Any path ID, 0 included, is
//              abandoned by either end (abandon_path(), the peer's PATH_ABANDON, or its validation failing): both ends
//              send PATH_ABANDON, its slot sends nothing more and its ID space retires the peer's IDs, its stragglers
//              are read and acknowledged on other paths, and its slot and ID space close three PTOs later (section 3.4;
//              QuicPathAbandon). Once path ID 0 is abandoned the lowest path slot still sending leads (path(), the
//              close); the peer's PATH_ABANDON of the last path still sending closes the connection, and a last path
//              whose validation fails ends it silently. Without negotiation every one is an unknown frame:
//              FRAME_ENCODING_ERROR.
//   acks       draft-ietf-quic-ack-frequency-14 behind ack_frequency (off by default; design S79): this side sends
//              min_ack_delay and acknowledges as the peer's newest ACK_FREQUENCY frame asks (its threshold, delay and
//              reordering; QuicAckRule), and at once for a packet with an IMMEDIATE_ACK frame. A Requested Max Ack
//              Delay below this side's min_ack_delay or at 2^14 ms is PROTOCOL_VIOLATION; either frame in a 0-RTT
//              packet is too, and without ack_frequency either is an unknown frame: FRAME_ENCODING_ERROR. Asking
//              (sections 7 to 9), to a peer that sent min_ack_delay: an ACK_FREQUENCY frame (quic_ack_request, from the
//              tightest sending path; a real-time controller's path, congestion_real_time, wants the peer's own RFC
//              9000 rule: an ACK every second packet, at once on reordering, within its max_ack_delay) rides a packet
//              carrying data whenever the request changed and a smoothed RTT passed since the last, again when the
//              newest is lost and once a migration is confirmed; until the newest is acknowledged, the probe timeout,
//              RTT samples and persistent congestion take the largest delay asked and not yet superseded. Once it
//              asked, IMMEDIATE_ACK replaces a probe's PING (section 7), goes in a PMTU probe (8.3), in the first
//              eliciting packet sent with nothing in flight or after a move to another path (8.1.1, 8.4), and in the
//              last packet of data when nothing more is queued (8.1.1).
//   IDs        both ends' IDs are held in QuicCids (quic_connection_ids.hpp), one sequence space per path ID; this
//              side's come from the host (QuicConnectionIds), which routes them and derives their stateless reset
//              tokens from its QuicResetKey: after confirmation the peer is kept at its
//              active_connection_id_limit (at most kQuicMaxLocalConnectionIds) with NEW_CONNECTION_ID frames resent
//              until acknowledged, a retired ID is handed back and replaced, and rotate_connection_ids() retires them
//              all with Retire Prior To. A datagram whose first packet does not open and that ends in the token of a
//              peer's ID this side used is a stateless reset: the connection drains (section 10.3.1).
//   close      an error closes with CONNECTION_CLOSE at the levels the peer may read (section 10.2.3), CRYPTO_ERROR
//              at an alert's level; closing resends it at a falling rate for three PTOs, a peer's close drains for
//              three PTOs, and the idle timeout (section 10.1) closes silently.
//   keyed      open_keyed() starts the raw UDP path (docs/design/network-foundation.md#raw-path) instead of a TLS
//              handshake: 1-RTT keys and each end's sequence 0 ID come from a secret the session already holds, the
//              transport parameters travel in CRYPTO frames of 1-RTT packets (a two-byte length, then the same
//              encoding, grease and version_information as over TLS), and a server stays under the 3x limit until its
//              client acknowledges one of its packets. Everything after is this connection's ordinary 1-RTT life.
//   memory     every table comes from the injected allocator. The streams' and the CRYPTO levels' buffers take
//              storage from it as their data needs and give it back as S38 says (buffer_allocations()); a level's
//              goes back once it holds nothing, and at once when its keys are discarded (RFC 9001 section 4.9). The
//              sent-packet storages and the frame ledger grow with the flight and shrink once it is over; the
//              held-packet ring is taken only while a packet waits for its keys (table_bytes()). The Initial,
//              Handshake and Early levels' keys are one block, taken at the start and freed with the last of them.
//              Each path slot's controller storage is its policy's size (congestion_bytes()), taken at construction
//              with a handover learner only where the connection learns (QuicPathControl::reserve). A client's
//              Initial token (its configuration's, then a Retry's) and the NEW_TOKEN token take storage of their
//              size; the Initial token goes with the Initial keys.
//   threads    a connection belongs to its loop's thread.

#include <crd/containers/span.hpp>
#include <crd/core/platform.hpp>
#include <crd/core/types.hpp>
#include <crd/crypto/provider.hpp>
#include <crd/crypto/tls.hpp>
#include <crd/net/congestion.hpp>
#include <crd/net/connection_table.hpp>
#include <crd/net/ecn.hpp>
#include <crd/net/handover.hpp>
#include <crd/net/quic_connection_ids.hpp>
#include <crd/net/quic_datagram.hpp>
#include <crd/net/quic_ecn.hpp>
#include <crd/net/quic_packet.hpp>
#include <crd/net/quic_path.hpp>
#include <crd/net/quic_path_control.hpp>
#include <crd/net/quic_pmtu.hpp>
#include <crd/net/quic_recovery.hpp>
#include <crd/net/quic_stream.hpp>
#include <crd/net/quic_stream_set.hpp>
#include <crd/net/quic_transport_parameters.hpp>

namespace crd::memory
{
class IAllocator;
} // namespace crd::memory

namespace crd::net
{
inline constexpr usize kQuicMaxReasonBytes = 64U; // of a CONNECTION_CLOSE reason phrase kept or sent
inline constexpr u32 kQuicMaxHeldPackets = 64U; // QuicConnectionConfig::held_packets at most
inline constexpr u32 kQuicMaxSentPackets = 1U << 16U; // QuicConnectionConfig::sent_packets at most, and its default
inline constexpr u32 kQuicMaxSentFrames = 8U * kQuicMaxSentPackets; // sent_frames at most, and its default
// BBR's defaults instead, temporary (2026-12-02): without this bound its Startup overshoots a shallow bottleneck's
// queue (2 BDP plus extra_acked) and drops over 1% of datagrams on the 2.5 MB/s interop rows. They go once Cerid's
// BBR drops under 1% behind both the Cerid and the ngtcp2 client on those rows, 5 of 5 runs.
inline constexpr u32 kQuicBbrSentPackets = 128U;
inline constexpr u32 kQuicBbrSentFrames = 1024U;
// A token a connection carries: a client's from Retry or NEW_TOKEN, this build's or another server's (RFC 9000 sets
// no bound; the Initial still holds 1200 bytes with the longest connection IDs and its CRYPTO data).
inline constexpr usize kQuicMaxCarriedTokenBytes = 256U;
// This side pads every datagram to kQuicResetPadding bytes more than its connection ID length, so that a peer's
// stateless reset answering it can look like a packet (RFC 9000 section 10.3).
inline constexpr usize kQuicResetPadding = 22U;

inline constexpr usize kQuicMinKeyedIdBytes = 8U; // a keyed connection's IDs at least (64 bits from the session secret)

// What opens a connection keyed by its session's secret (open_keyed()).
struct QuicKeyedStart
{
    // kQuicKeyedSecretBytes for this connection alone: the session's TLS exporter under a label and context of its own,
    // or a launcher's fresh random bytes given to both ends. open_keyed() zeroes them, whatever it answers.
    cont::Span<u8> secret;
    crypto::AlgorithmId aead = crypto::AlgorithmId::Aes128Gcm; // one of the three TLS 1.3 AEADs, the same at both ends
    usize local_id_bytes = 8U;                                 // this side's IDs (8 to 20): what its ingress routes
    usize peer_id_bytes = 8U;                                  // the other side's (8 to 20)
    // When set, an `aead` the policy refuses at `unix_seconds` in `policy_scope` is refused, as a TLS handshake refuses
    // it (S20); null where the secret came from a session whose handshake already ran under the policy.
    const crypto::PolicyStore* policy = nullptr;
    crypto::PolicyScope policy_scope = crypto::PolicyScope::Everywhere;
    u64 unix_seconds = 0U;
};

// Which open path carries the next data (S78's scheduling; RFC 10069 section 5.5 leaves it to the implementation).
// Under either choice a peer's backup path carries none while one of its other paths is usable (section 3.3), and a
// path with a probe timeout pending none while another has fewer (section 5.7). Path frames and probes go on their
// own path whatever the choice, a redundant datagram (QuicDatagramSend) once on every path that carries data, each
// copy inside its own path's window and pacer, and a pinned one on its own path alone, inside that path's window and
// pacer even while it yields its data or is a backup path. The choice places acknowledgements too (sections 5.4 and
// 5.5): see each value.
enum class QuicPathChoice : u8
{
    // The path with the lowest smoothed RTT whose window and pacer let a datagram go now, the next one while they
    // hold it: latency first, every path's capacity used. Every path's PATH_ACKs ride the shortest usable path,
    // kept until another is an eighth shorter: the peer's estimate of each path is then its delay toward this side
    // plus one return, so the peer's own choice ranks paths by their delay its way, and a path left without data
    // sends nothing.
    LowestRtt,
    Turns, // each path as its own window and pacer allow, in turn, and acknowledged on itself: each RTT its own
};

// How long a path left without data keeps its RTT unmeasured while another carries data (S78's scheduling;
// QuicConnectionConfig::path_refresh_ns): then two PINGs measure it again, so that the path choice ranks paths by
// what they are now.
inline constexpr u64 kQuicPathRefreshNs = 1000000000U;

// The min_ack_delay a connection sends, in microseconds (draft-ietf-quic-ack-frequency-14 section 3): RFC 9002's
// timer granularity, the shortest wait every host's loop keeps.
inline constexpr u64 kQuicMinAckDelayUs = kQuicGranularityNs / 1000U;

// Skipped 1-RTT packet numbers against optimistic acknowledgement (RFC 9000 section 21.4). A peer can move the sending
// rate once a round, so a skip is checked about once a congestion window, as quiche does: the next skip is the packet
// at kQuicSkipFloorPackets plus a uniform draw from half to twice the window in packets after the last. The window term
// stops at kQuicSkipWindowPackets, so a window an optimistic peer inflated, or a large path's, still meets a skip every
// few thousand packets. Each skip is a gap a receiver may acknowledge at once (draft-ietf-quic-ack-frequency-14 section
// 6.2) and a range the ACK frames carry until one of them is acknowledged: one in 64 cost the loopback board 1 to 5%.
inline constexpr u64 kQuicSkipFloorPackets = 20U;    // twice RFC 9002 section 7.2's ten initial packets
inline constexpr u64 kQuicSkipWindowPackets = 1024U; // the window term's bound, in full-sized packets

// The packets from one skip to the next (the next is that many packets on): kQuicSkipFloorPackets + window / 2 + `draw`
// modulo (window * 3 / 2 + 1), with the window `window_packets` bounded by kQuicSkipWindowPackets.
[[nodiscard]] u64 quic_skip_distance(u64 window_packets, u64 draw) noexcept;

struct QuicConnectionConfig
{
    crypto::QuicSide side = crypto::QuicSide::Client;
    crypto::QuicVersion version = crypto::QuicVersion::V1; // the version this connection runs
    // Of `side`'s role, with an application protocol. Null: the connection can only be opened keyed (open_keyed()), and
    // nothing of a handshake may be configured (tickets, token, early_context, versions, after_version_negotiation).
    const crypto::TlsContext* tls = nullptr;
    crypto::TlsTicketStore* tickets = nullptr;
    // Where this side's further connection IDs come from (null: sequence 0 alone, and no stateless reset token).
    QuicConnectionIds* ids = nullptr;
    // This side's parameters. max_receive_timestamps_per_ack (at most kQuicMaxReceiveTimestamps) is the NET-STD flag
    // of draft-ietf-quic-receive-ts-04: 0 (the default) neither asks for receive timestamps nor reports them; above 0
    // the connection asks for that many per ACK frame in receive_timestamps_exponent's unit, takes them as its
    // congestion controller's receive times, and reports its own when the peer asks too. address_discovery (Off by
    // default) is the NET-STD flag of draft-ietf-quic-address-discovery-01 ("addresses" above). has_initial_max_path_id
    // offers RFC 10069 ("multipath" above) with initial_max_path_id at most kQuicMaxPaths - 1. The connection
    // fills the connection IDs and a server's stateless_reset_token, version_information, grease_quic_bit, the stream
    // and flow-control parameters (from `streams`) and max_datagram_frame_size (from `datagrams`), so those stay 0
    // here; active_connection_id_limit is at most kQuicMaxPeerConnectionIds.
    QuicTransportParameters parameters;
    QuicStreamLimits streams;     // what this side's streams hold (all zero: no streams)
    QuicDatagramLimits datagrams; // what this side's datagrams hold (all zero: none either way)
    // The versions this side accepts in its preference (version_information's list, containing `version`); empty
    // for `version` alone. A client's first flight converts to the others compatible with `version`, so its server
    // may switch to one of them; a server switches to the first of them its client lists (RFC 9368 section 2.3).
    cont::ConstSpan<u32> versions;
    // A client whose connection follows a Version Negotiation packet (RFC 9368 section 4).
    bool after_version_negotiation = false;
    // A client's NEW_TOKEN token from an earlier connection to this server that ran in `version` (at most
    // kQuicMaxCarriedTokenBytes; RFC 9369 section 5), carried in its Initial packets to prove its address (section
    // 8.1.3) until a Retry gives it another.
    cont::ConstSpan<u8> token;
    // A server whose TLS context accepts early data: the application's part of its early data context, at most
    // kQuicMaxEarlyContextBytes (its protocol's settings and its message schema's digest, encoded the same way on
    // every connection). The connection puts the parameters a client remembers before it (write_quic_early_parameters),
    // so a ticket's 0-RTT is accepted only while both are unchanged (RFC 9000 section 7.4.1). Refused elsewhere.
    cont::ConstSpan<u8> early_context;
    // Packets held while the keys that open them may still come (RFC 9001 section 4.1.4), each of at most
    // max_datagram_bytes; at most kQuicMaxHeldPackets, 0 for none.
    u32 held_packets = 8U;
    bool grease_quic_bit = true; // send grease_quic_bit and accept a cleared QUIC bit (RFC 9287)
    // Send min_ack_delay (kQuicMinAckDelayUs, or max_ack_delay when that is shorter) and acknowledge as the peer's
    // ACK_FREQUENCY and IMMEDIATE_ACK frames ask, and ask a peer that sent min_ack_delay in turn
    // (draft-ietf-quic-ack-frequency-14, design S79); without it those frames are of no known type
    // (FRAME_ENCODING_ERROR). Off by default until the default's own evidence is in (design S79): with the parameter
    // sent and nothing asked, picoquic acknowledges every second packet and Cerid's Prague client took its L4S step for
    // a classic AQM in 3 of 9 relay runs; asking, 0 of 9, as without the parameter.
    bool ack_frequency = false;
    // Per packet number space: the packets the connection holds in flight at most, 0 for the controller's default
    // (quic_sent_limits()). The storage grows with the flight and shrinks once idle, so the ceiling costs only what a
    // flight uses. The default is 65536 packets (about 93 MB of full datagrams), so the congestion window and the
    // peer's credit bound the flight (measured to about 11,700 packets, one stream's 16 MiB buffer); 128, the earlier
    // default, held a 20 ms path to about 9 MiB/s whatever its rate (2026-12-02). BBR's is kQuicBbrSentPackets.
    u32 sent_packets = 0U;
    // The frames of those packets settled on acknowledgement or loss (CRYPTO, stream and credit frames, ...): eight
    // per packet, so a packet carrying several streams' frames still fits; a full ledger holds frames back. 0 for the
    // controller's default: kQuicMaxSentFrames, BBR's kQuicBbrSentFrames.
    u32 sent_frames = 0U;
    // The CRYPTO data each level holds at most in each direction: a multiple of kQuicStreamChunk, at least 4096 (RFC
    // 9000 section 7.5). Its buffers take storage as the data needs it and give it back once they hold nothing, and a
    // discarded level's at once.
    u32 crypto_bytes = 16384U;
    // What this side sends at most: the ceiling of the path MTU search, and each held packet's slot.
    u32 max_datagram_bytes = kQuicDefaultMaxDatagram;
    // What the path is known to carry (kQuicIpv6BaseDatagram on an IPv6 path, which QuicHost sets), 1200 to
    // max_datagram_bytes; the search starts above it.
    u32 base_datagram_bytes = kQuicPmtuFloor;
    // Probe for larger datagrams (quic_pmtu.hpp); without it datagrams keep base_datagram_bytes. QuicHost clears it
    // on a socket that cannot forbid fragmentation, through which probes would prove nothing.
    bool path_mtu_discovery = true;
    // What each path's socket allows of these three sizes as the path starts (QuicHost's relayed sockets, S92); none
    // for every path taking them. Outlives the connection.
    const QuicPathLimits* path_limits = nullptr;
    u32 padding_block = 0U; // packets pad to the next multiple of this (NET.3's padded_size()); 0 pads none
    u64 initial_rtt_ns = kQuicInitialRttNs;
    CongestionPolicy congestion; // the controller and pacing (congestion_policy_valid), swappable by set_congestion()
    QuicPathChoice path_choice = QuicPathChoice::LowestRtt; // which path carries data; live: set_path_choice()
    // A data path (not the peer's backup while another is usable, RFC 10069 section 3.3) that has sent no
    // ack-eliciting packet for this long when another path sends STREAM or DATAGRAM frames, with nothing of its own in
    // flight and no probe timeout pending, sends two PINGs in two packets (section 5.9: an idle path probed before it
    // is switched to); the second draws an immediate acknowledgement (RFC 9000 section 13.2.2), whose sample, free of
    // ACK delay, renews the estimate: its RTT stays current for the path choice, and a path gone dark meanwhile is
    // found by its probe timeout before data goes there. Only this side's data starts one, so an end that only
    // acknowledges sends none, and a connection without data idles out as it would without them. 0 for none, else at
    // least kQuicGranularityNs; live: set_path_refresh().
    u64 path_refresh_ns = kQuicPathRefreshNs;
    // The scheduled handovers of the link this connection's path crosses (handover.hpp; handover_schedule_valid): a
    // packet sent where one may take it is a covered packet. Its loss is no congestion signal (no reduction, no loss
    // rate, no persistent congestion, no black hole for the path MTU search) and its RTT and receive time no delay
    // signal, while loss detection, retransmission and the RTT estimate stay as they are; no PMTU probe leaves while
    // one is covered. The schedule describes the link the congestion state was built on: a move that restarts that
    // state (RFC 9000 section 9.4) clears it. Live: set_handover().
    HandoverSchedule handover;
    // A link whose handovers come every period with these guards at a phase this side learns (handover.hpp,
    // handover_learning_valid; none learns nothing): while the learner holds a lock, `handover` is the schedule it
    // built, and none otherwise. An authored schedule is the stronger knowledge: a configuration naming both is
    // refused, and set_handover() ends learning. Losses and RTT samples reach the learner whether a schedule covers
    // them or not; a move that restarts the path's state starts it over. Live: set_handover_learning().
    HandoverLearning handover_learning;
    // Datagrams are marked while ECN validation allows (RFC 9000 section 13.4.2), with the controller's codepoint
    // (congestion_codepoint(): ECT(1) for Prague and a scalable SCReAM, ECT(0) for the rest). A host whose socket
    // cannot mark clears it.
    bool ecn = true;
    u64 key_update_interval = 0U; // 1-RTT packets one key seals before an update starts (0: the AEAD's limit alone)
    // The path the connection opens on (QuicHost sets the peer's address): a port of 0 takes the path of the first
    // packet that opens.
    QuicPath path;
    // A server's preferred address (RFC 9000 section 9.6): parameters.has_preferred_address with its IPv4 or IPv6
    // address and port (or both; the connection ID and token left empty), reached through the host's socket
    // `preferred_socket`. The connection issues the parameter's ID as sequence 1 from `ids` (refusing to start
    // without them) and sends none when it opened on that socket. It answers there at once, but moves its datagrams
    // there only once it validated the client's path there and the client's highest-numbered non-probing packet
    // arrived on it; from then on what reaches its other sockets is dropped (section 9.6.2). A server's datagrams
    // reaching any socket but its active path's and, until it moved, the preferred one are dropped: its address
    // changes in no other way (section 9).
    u32 preferred_socket = 0U;
    // A client validates its server's preferred address of its active path's family from its active socket once the
    // handshake is confirmed, and moves there once validated (section 9.6.1); again from a socket it migrates to
    // first (section 9.6.3), as a move to it migrate() asked for does without this.
    bool follow_preferred_address = true;
    // kPrfKeyBytes seeding the connection's entropy (grease, skipped numbers) for a deterministic run (tests,
    // NET-SIM); empty draws a fresh key from the provider.
    cont::ConstSpan<u8> entropy_seed;
};

// The sent-packet storage and frame ledger a connection holds in flight at most.
struct QuicSentLimits
{
    u32 packets = 0U;
    u32 frames = 0U;
};

// `config`'s sent_packets and sent_frames, each 0 taking its default for the controller config.congestion names.
// The connection reads them again on set_congestion().
[[nodiscard]] QuicSentLimits quic_sent_limits(const QuicConnectionConfig& config) noexcept;

// A server's view of the client Initial that opens the connection (from the Ingress's decision).
struct QuicAccept
{
    cont::ConstSpan<u8> local_cid;     // the ID this server issues (sequence 0): the Ingress table's key
    cont::ConstSpan<u8> client_dcid;   // the Initial's Destination Connection ID: its keys
    cont::ConstSpan<u8> client_scid;   // the Initial's Source Connection ID
    cont::ConstSpan<u8> original_dcid; // the client's first Destination Connection ID (a Retry token's claim)
    bool retried = false;              // client_dcid is this server's Retry's Source Connection ID
    bool validated = false;            // a token proved the client's address
};

enum class QuicConnectionState : u8
{
    Idle,        // before connect() or accept()
    Handshaking, // the TLS handshake runs
    Established, // the handshake completed (confirmed() tells whether it is confirmed)
    Closing,     // this side closed: CONNECTION_CLOSE is resent for three PTOs
    Draining,    // the peer closed: nothing is sent for three PTOs
    Closed,      // done: the connection may be destroyed
};

// One end's preference for one path ID, in its PATH_STATUS_AVAILABLE and PATH_STATUS_BACKUP frames (RFC 10069
// section 3.3): the peer's as received, or this side's as sent.
enum class QuicPathStatus : u8
{
    Unknown,   // no frame: the sender decides alone
    Available, // send on it by the sender's own logic
    Backup,    // send on it only when no available path is usable
};

// QuicConnection::set_path_status's answer: Set, or why nothing changed.
enum class QuicPathStatusChange : u8
{
    Set,            // the status is this side's for the path ID; a frame goes on any path when it changed
    NotEstablished, // the connection is still handshaking, or closing
    NoMultipath,    // multipath is not negotiated
    NotOpen,        // the path ID is above either side's limit, closed, or being abandoned
};

// A client's request to probe or move to a path of its own (RFC 9000 sections 9.1, 9.2 and 9.5).
enum class QuicMigration : u8
{
    Started,        // the path is known and validating (or proven already); migrate() moved datagrams there
    NotClient,      // a server follows its client and never moves itself (section 9)
    NotConfirmed,   // the handshake is not confirmed (section 9), or the connection is closing
    Disabled,       // the server sent disable_active_migration, and the path's peer is its handshake address (section
                    // 18.2: a preferred address, and every path once the client moved there, stay open)
    OtherServer,    // the path's peer is neither the server's address nor, until the client moved there, its
                    // preferred address (section 9.6), or the active path names no address (port 0)
    ActivePath,     // the path is the active one already
    NoConnectionId, // no peer connection ID unused on any other path is left for a new local address (section 9.5);
                    // add_path(): no unused path ID holds connection IDs both ways
    NoMultipath,    // add_path(): multipath is not negotiated, or this side's initial_max_path_id is 0
    NoPathId,       // add_path(): every path ID under both sides' limits is used, or every path slot is taken
    NoConnection,   // the client host has no such connection (QuicClient: a stale handle)
    NoSocket,       // the client host's socket set has no such socket, or it is a closed free slot (QuicClient)
    Abandoned,      // probe_path() and migrate(): path ID 0, whose 4-tuples they move, is abandoned (RFC 10069 3.4)
};

// QuicConnection::abandon_path's answer: Abandoned, or why nothing changed.
enum class QuicAbandon : u8
{
    Abandoned,      // PATH_ABANDON goes on another path, and the path ID's slot sends nothing more
    NotEstablished, // the connection is still handshaking, or closing
    NoMultipath,    // multipath is not negotiated
    LastPath,       // the only path still sending, which only closing the connection ends here (section 3.4)
    NotOpen,        // the path ID is above either side's limit, closed, or being abandoned already
    BadError,       // the error code is above 2^62 - 1
};

// A path ID being abandoned (RFC 10069 section 3.4), from either end's PATH_ABANDON until its state closes: its slot
// (if one held it) sends nothing more, its packets in flight went back to the other paths' queues, and what still
// arrives there is read and acknowledged in PATH_ACK frames on other paths (section 3.4.3). Its slot and ID space
// close three PTOs after this side's frame is acknowledged and the peer's arrived; a peer that acknowledged it and
// never answers holds nothing past those three PTOs either.
struct QuicPathAbandon
{
    u64 path_id = 0U;
    u64 error_code = 0U;        // this side's PATH_ABANDON's (NO_ERROR when it answers the peer's)
    u64 peer_error_code = 0U;   // the peer's, once answered
    u64 deadline_ns = kNeverNs; // when its state closes, set once this side's frame is acknowledged
    bool used = false;
    bool owed = false;     // this side's frame waits for a packet, again when lost
    bool acked = false;    // ... and was acknowledged
    bool answered = false; // the peer's frame arrived
};

// Why a connection closed.
struct QuicCloseInfo
{
    bool application = false;     // an application error code (CONNECTION_CLOSE 0x1d)
    bool local = false;           // this side closed
    bool idle = false;            // the idle timeout ended it, without a frame
    bool stateless_reset = false; // the peer's stateless reset ended it (RFC 9000 section 10.3.1)
    bool path_lost = false;       // the active path failed validation with no validated one left: closed silently
    // A client's Version Negotiation packet listed none of the versions it runs: `retry_version` is the first of its
    // preference the packet offered (0 for none), for a new connection with after_version_negotiation set.
    bool version_negotiation = false;
    u32 retry_version = 0U;
    u64 error_code = 0U; // a QuicTransportError's value, or the application's
    u64 frame_type = 0U;
};

struct QuicConnectionCounters
{
    u64 datagrams_received = 0U;
    u64 bytes_received = 0U; // every byte of every datagram, opened or not
    u64 datagrams_sent = 0U;
    u64 bytes_sent = 0U;
    u64 packets_opened = 0U;
    u64 packets_dropped = 0U; // packets that did not open, duplicates and packets of another connection
    u64 packets_held = 0U;    // packets held until their keys came (RFC 9001 section 4.1.4)
    u64 ecn_signals = 0U;     // rises of the peer's CE counts taken as congestion (RFC 9002 section 7.1)
    u64 path_probes = 0U;     // PMTU probe datagrams sent
    u64 probe_fills = 0U;     // 1-RTT packets padded to their datagram for the controller's bandwidth probe
    u64 receive_timestamps = 0U; // acknowledged packets the peer's timestamped ACK and PATH_ACK frames timed
    u64 timestamps_refused = 0U; // of those frames, the ones refused as implausible (S73, section 7.3)
    u64 migrations = 0U;         // moves of the datagrams to another path, following the peer or reverting
    u64 path_validations = 0U;   // paths a PATH_RESPONSE validated
    u64 paths_opened = 0U;       // path IDs whose number space opened in a slot of their own (RFC 10069)
    u64 path_failures = 0U;      // validations abandoned on their timeout
    u64 path_evictions = 0U;     // packets declared lost for a path frame's entry in a full storage (make_path_room)
    u64 paths_abandoned = 0U;    // path IDs abandoned by either end (RFC 10069 section 3.4)
    u64 paths_closed = 0U;       // abandoned path IDs whose slot and ID space closed
    u64 paths_blocked = 0U;      // PATHS_BLOCKED and PATH_CIDS_BLOCKED frames taken (RFC 10069 section 4.7)
    u64 pto_resends = 0U;        // frames a probe timeout of a dark path sent again on a live one (section 5.7)
    u64 path_refreshes = 0U;     // idle paths' RTTs measured again while another path carried data (path_refresh_ns)
    u64 ack_path_moves = 0U;     // moves of the PATH_ACKs to another shortest path (QuicPathChoice::LowestRtt)
    u64 foreign_datagrams = 0U;  // datagrams from a path this side takes nothing from (a client's unknown server)
    u64 handover_losses = 0U;    // losses of packets a scheduled handover may have taken, kept from congestion control
    u64 handover_locks = 0U;     // learned schedules put in force where none was
    u64 address_observations = 0U; // OBSERVED_ADDRESS reports taken (each newer than its path's last)
    u64 acks_sent = 0U;            // ACK and PATH_ACK frames sent
    u64 ack_requests = 0U;         // ACK_FREQUENCY frames sent (S79)
    u64 immediate_acks = 0U;       // IMMEDIATE_ACK frames sent (S79)
    u64 acks_received = 0U;        // ACK and PATH_ACK frames of a live path taken to the recovery
    u64 ack_frequencies = 0U;      // ACK_FREQUENCY frames taken, each newer than the last (S79)
};

// (MSVC C4324 as for QuicPacketProtection, which it holds inline.)
#if CRD_COMPILER_MSVC
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
class QuicConnection
{
public:
    QuicConnection(memory::IAllocator& allocator, const QuicConnectionConfig& config) noexcept;
    ~QuicConnection() noexcept;
    QuicConnection(const QuicConnection&) = delete;
    QuicConnection& operator=(const QuicConnection&) = delete;
    QuicConnection(QuicConnection&&) = delete;
    QuicConnection& operator=(QuicConnection&&) = delete;

    // False when the configuration is out of range (no TLS context, stream credit or a datagram size in the
    // parameters, stream or datagram limits out of range, a version list without `version`, sizes out of bounds, a seed
    // of another length) or the allocator or the provider refused.
    [[nodiscard]] bool ready() const noexcept { return m_recovery != nullptr; }

    // A client's start: it issues `local_cid` (0 to 20 bytes) and sends its first Initial to `initial_dcid` (8 to 20
    // bytes, from entropy, RFC 9000 section 7.2). A server's: the client Initial `accept` describes, which the
    // caller then passes to receive(). False, changing nothing, when not Idle, for the other side, for connection
    // IDs out of range or when the handshake refuses its configuration.
    [[nodiscard]] bool connect(cont::ConstSpan<u8> local_cid, cont::ConstSpan<u8> initial_dcid, u64 now_ns) noexcept;
    [[nodiscard]] bool accept(const QuicAccept& accept, u64 now_ns) noexcept;
    // Starts the raw UDP path on `start` (a connection built without a TLS context): Established and confirmed at once,
    // this side's parameters waiting for send(), the peer's arriving as its first packet. False, changing nothing but
    // the zeroed secret, when not Idle, for a connection built with a TLS context, or for a secret, AEAD or ID length
    // out of range or an AEAD the policy refuses.
    [[nodiscard]] bool open_keyed(const QuicKeyedStart& start, u64 now_ns) noexcept;

    // One datagram from the peer, arrived on `path` at `now_ns` with `ecn`; its bytes are decrypted in place. Without
    // a path it arrived on the active one.
    void receive(const QuicPath& path, cont::Span<u8> datagram, Ecn ecn, u64 now_ns) noexcept;
    void receive(cont::Span<u8> datagram, Ecn ecn, u64 now_ns) noexcept;
    // Writes the next datagram into `out` (at least kQuicMinInitialDatagram bytes) and returns its size; 0 when
    // nothing is to be sent now. A path whose socket is in `held_sockets` (bit i for socket i: the host's queue holds
    // it back) gets nothing and changes nothing; held_back() then says something waits for it.
    [[nodiscard]] usize send(cont::Span<u8> out, u64 now_ns, u32 held_sockets = 0U) noexcept;
    // Whether the last send() left a datagram unwritten for a path whose socket was held back.
    [[nodiscard]] bool held_back() const noexcept { return m_held_back; }
    // The codepoint the datagram the last send() wrote is sent with, and the path it goes on.
    [[nodiscard]] Ecn marking() const noexcept { return m_marking; }
    [[nodiscard]] const QuicPath& sent_path() const noexcept { return tuples(send_slot()).path(m_send_path); }
    // Whether the datagram the last send() wrote is a path MTU probe (a relayed path sends it apart, S92 decision 2).
    [[nodiscard]] bool sent_probe() const noexcept { return m_sent_probe; }
    // The path datagrams go on, and every 4-tuple path slot `slot` knows (each path ID has its own: RFC 10069
    // section 3.1.2). Without a slot, the leading one's: the handshake's until path ID 0 is abandoned, then the
    // lowest slot still sending.
    [[nodiscard]] const QuicPath& path() const noexcept { return paths().path(paths().active()); }
    [[nodiscard]] const QuicPaths& paths() const noexcept { return tuples(lead_slot()); }
    [[nodiscard]] const QuicPaths& paths(usize slot) const noexcept { return tuples(slot); }
    // How long a path validation runs before it is abandoned (RFC 9000 section 8.2.4), from the leading path's probe
    // period. The peer's check of a path this side left (section 9.3.3) runs as long by its own period, so an
    // application retiring that path's ICE pair keeps it this long after the move to answer it (S83 decision 6).
    [[nodiscard]] u64 validation_timeout_ns() const noexcept;
    // Whether datagrams moved to the server's preferred address (a client) or socket (a server): section 9.6.
    [[nodiscard]] bool on_preferred_address() const noexcept { return m_on_preferred; }
    // The address the peer last reported seeing this side's datagrams come from on the active path (OBSERVED_ADDRESS,
    // draft-ietf-quic-address-discovery-01), port 0 before any report; paths().observed() holds every path's. Reports
    // arrive only when parameters.address_discovery asks for them, and a peer may lie (section 6.1): a caller trusts
    // one only as far as other peers' reports agree.
    [[nodiscard]] const Endpoint& observed_address() const noexcept { return paths().observed(paths().active()); }
    // When on_timeout() is next due: kNeverNs for no timer.
    [[nodiscard]] u64 next_timer_ns() const noexcept;
    void on_timeout(u64 now_ns) noexcept;

    // Closes with an application error (sent as APPLICATION_ERROR without a reason in Initial and Handshake
    // packets, section 10.2.3) and up to kQuicMaxReasonBytes of `reason`. Nothing happens once closing.
    void close(u64 application_error, cont::ConstSpan<u8> reason, u64 now_ns) noexcept;
    // Owes one ack-eliciting 1-RTT packet: a keep-alive before the idle timeout (section 10.1.2).
    void ping() noexcept { m_ping_owed = true; }
    // A client's own paths: `path` is a socket of its own to the server's address. probe_path() validates it,
    // datagrams staying where they are (section 9.1); migrate() moves them there now, validating it unless proven
    // (section 9.2), and congestion control, the RTT estimate, the pacer, ECN validation and the path MTU search start
    // again for it (section 9.4). Each path sends to a peer connection ID no other path uses (section 9.5) and carries
    // no amplification limit (the server's address is proven); one that fails validation is forgotten, and a failed
    // active path reverts to the last validated one (section 9.3.2). A path to the server's preferred address is
    // validated before datagrams move there (section 9.6.2): migrate() moves at once only when it is proven, and
    // otherwise once validated, from whatever socket the client is on by then; on that move every path to the
    // server's other address but the one moved from is forgotten, and that one once the server follows. Anything but
    // Started changes nothing.
    [[nodiscard]] QuicMigration probe_path(const QuicPath& path, u64 now_ns) noexcept;
    [[nodiscard]] QuicMigration migrate(const QuicPath& path, u64 now_ns) noexcept;
    // A client opens a further path on `path` (RFC 10069 section 3.1), to the server's address or its preferred one
    // with probe_path()'s checks (disable_active_migration forbids the handshake address alone, section 2.2): the
    // smallest unused path ID under both sides' limits that holds connection IDs both ways, in a free path slot.
    // Its PATH_CHALLENGE goes at once; data goes there only once the server answered it, never after the validation
    // failed. `path_id` names the path ID on Started, 0 otherwise. NoPathId under the server's limit sends it a
    // PATHS_BLOCKED, and NoConnectionId with no ID of the server's for the smallest unused path ID a
    // PATH_CIDS_BLOCKED (sections 3.2.1 and 4.7). Anything but Started changes nothing else.
    [[nodiscard]] QuicMigration add_path(const QuicPath& path, u64 now_ns, u64& path_id) noexcept;
    // Abandons path ID `path_id` (RFC 10069 section 3.4), open in a slot or not yet used, with `error_code` in its
    // PATH_ABANDON frame (NO_ERROR or one of section 4.2.1's): the frame goes on another path, the peer's IDs for it
    // are retired at once, and its slot sends nothing more (abandon_of()). Path ID 0 too, once another path sends:
    // the lowest slot still sending then leads. A host's caller wakes the connection. Anything but Abandoned changes
    // nothing.
    [[nodiscard]] QuicAbandon abandon_path(u64 path_id, u64 error_code, u64 now_ns) noexcept;
    // Issues a fresh set of connection IDs whose NEW_CONNECTION_ID frames retire every earlier one (Retire Prior To,
    // section 5.1.2); the earlier IDs stay routed until the peer retires them. False, changing nothing, before
    // confirmation, without a host, with zero-length IDs, while an earlier rotation waits for retirements, or when
    // the host routes no new ID.
    [[nodiscard]] bool rotate_connection_ids() noexcept;
    // Whether `datagram`, which reached this connection's peer address and opened nothing, is the peer's stateless
    // reset: it ends in the token of a peer's ID this side used and has not retired, compared in constant time. The
    // connection then drains (section 10.3.1). receive() checks its own datagrams; the host calls this for a datagram
    // from the peer's address that routes to no connection.
    bool stateless_reset(cont::ConstSpan<u8> datagram, u64 now_ns) noexcept;
    // The host's report (an ICMP Packet Too Big message, RFC 8899 section 4.6) that a datagram sent to this
    // connection's peer address met a hop carrying `limit` bytes of UDP payload, `quote` the start of that datagram.
    // True when `quote` is one of this connection's unacknowledged 1-RTT packets (section 4.6.1): the peer's
    // connection ID in use, then the four protected bytes the packet was sent with, which no one off the path can
    // know. The search then takes the hint or finds it inconsistent (QuicPathMtu::on_too_big); any other report
    // changes nothing.
    // `from` names where the report arrived: only one on the active path, quoting a packet sent there since the path
    // state last started (QuicRecovery::on_path), moves the search, so a report about a path left behind never
    // shrinks the new one. The form without a path is the active one.
    bool path_too_big(const QuicPath& from, cont::ConstSpan<u8> quote, u32 limit, u64 now_ns) noexcept;
    bool path_too_big(cont::ConstSpan<u8> quote, u32 limit, u64 now_ns) noexcept;

    [[nodiscard]] QuicConnectionState state() const noexcept { return m_state; }
    [[nodiscard]] bool confirmed() const noexcept { return m_confirmed; }
    // A client accepted its server's Retry; a server's connection follows its own Retry.
    [[nodiscard]] bool retried() const noexcept { return m_retried; }
    // The version the connection runs: the configured one until a compatible switch (final once a server has read
    // its client's parameters, and once a client has read its server's first packet in another version or CRYPTO
    // data in this one).
    [[nodiscard]] crypto::QuicVersion version() const noexcept { return m_protection.version(); }
    // The active path's address is validated.
    [[nodiscard]] bool address_validated() const noexcept { return paths().validated(paths().active()); }
    [[nodiscard]] const QuicCloseInfo& close_info() const noexcept { return m_close; }
    // The reason phrase sent or received (truncated to kQuicMaxReasonBytes).
    [[nodiscard]] cont::ConstSpan<u8> close_reason() const noexcept
    {
        return cont::ConstSpan<u8>(m_reason, m_reason_bytes);
    }
    [[nodiscard]] const QuicConnectionCounters& counters() const noexcept { return m_counters; }
    // The TLS handshake: early_data() tells a client whether its server accepted 0-RTT (Rejected: every stream was
    // reset and the queued datagrams dropped, so the application opens and sends them again) and a server whether
    // it accepted; a server's application checks capability tokens of early data against it (verify_early).
    [[nodiscard]] const crypto::QuicHandshake& handshake() const noexcept { return m_handshake; }
    // The connection's streams: opened, written, read and polled by the application, their frames sent by send().
    [[nodiscard]] QuicStreamSet& streams() noexcept { return m_streams; }
    [[nodiscard]] const QuicStreamSet& streams() const noexcept { return m_streams; }
    // What the connection has taken from its allocator after construction: its streams' buffers (QuicStreamSet::
    // buffer_allocations), its CRYPTO levels', a Retry's and NEW_TOKEN's token, its growing tables' (table_bytes),
    // its handshake levels' keys (QuicPacketProtection::allocations) and the controllers' and learners' storage a live
    // set_congestion() or set_handover_learning() took (QuicPathControl::allocations). Nothing else allocates then.
    [[nodiscard]] u32 buffer_allocations() const noexcept;
    // The bytes the stream and CRYPTO buffers hold now, their bitmaps included.
    [[nodiscard]] usize buffer_bytes() const noexcept;
    // The bytes the growing tables hold now: each packet number space's sent-packet storage, the frame ledger and the
    // held-packet ring.
    [[nodiscard]] usize table_bytes() const noexcept;
    // The connection's datagrams: queued, read and polled by the application, their frames sent by send().
    [[nodiscard]] QuicDatagrams& datagrams() noexcept { return m_datagrams; }
    [[nodiscard]] const QuicDatagrams& datagrams() const noexcept { return m_datagrams; }
    [[nodiscard]] const QuicPacketProtection& protection() const noexcept { return m_protection; }
    [[nodiscard]] const QuicRecovery& recovery() const noexcept { return *m_recovery; }
    // The leading path's sending state (quic_path_control.hpp, the handshake's until path ID 0 is abandoned): its
    // controller, sampler, ECN validation and path MTU search, whose size() is what its datagrams take now.
    [[nodiscard]] const QuicPathControl& path_control() const noexcept
    {
        const QuicPathControl* const lead = m_controls[lead_slot()];
        return (lead != nullptr) ? *lead : m_first_control;
    }
    // Path slot `slot`'s sending state, null for a slot that sends nothing (one per open path ID, RFC 10069).
    [[nodiscard]] const QuicPathControl* path_control(usize slot) const noexcept
    {
        return (slot < kQuicMaxPaths) ? m_controls[slot] : nullptr;
    }
    // The paths' coupled controllers (CongestionPolicy::coupled, RFC 6356).
    [[nodiscard]] const CongestionCoupling& coupling() const noexcept { return m_coupling; }
    [[nodiscard]] const CongestionController& congestion() const noexcept { return path_control().congestion(); }
    [[nodiscard]] const DeliveryRateSampler& delivery() const noexcept { return path_control().delivery(); }
    [[nodiscard]] const QuicEcnValidator& ecn() const noexcept { return path_control().ecn(); }
    [[nodiscard]] const QuicPathMtu& path_mtu() const noexcept { return path_control().path_mtu(); }
    // Replaces the congestion policy live on every path: each new controller starts from its path's window, slow start
    // threshold and recovery period. A larger controller takes storage for every path slot first. A defaulted
    // sent_packets or sent_frames takes the new controller's default (quic_sent_limits()); under a lower one, data
    // waits until the flight is below it. False, changing nothing, for a policy congestion_policy_valid() refuses or
    // storage the allocator refused.
    [[nodiscard]] bool set_congestion(const CongestionPolicy& policy) noexcept;
    // Replaces the leading path's handover schedule live (QuicConnectionConfig::handover), for packets sent from
    // now; none clears it. False, changing nothing, for a schedule handover_schedule_valid() refuses.
    [[nodiscard]] bool set_handover(const HandoverSchedule& schedule) noexcept;
    [[nodiscard]] const HandoverSchedule& handover() const noexcept { return path_control().handover(); }
    // Learns the handover phase of `learning`'s link from now (QuicConnectionConfig::handover_learning), clearing the
    // schedule in force; none ends learning and clears it. False, changing nothing, for one handover_learning_valid()
    // refuses or a learner the allocator refused (the first time the path learns).
    [[nodiscard]] bool set_handover_learning(const HandoverLearning& learning) noexcept;
    [[nodiscard]] const HandoverLearning& handover_learning() const noexcept
    {
        return path_control().handover_learning();
    }
    // Whether handover() is a schedule learned rather than authored (none is neither).
    [[nodiscard]] bool handover_learned() const noexcept
    {
        return handover_learning().period_ns != 0U && handover().period_ns != 0U;
    }
    // The peer's parameters, valid once peer_parameters_known().
    [[nodiscard]] bool peer_parameters_known() const noexcept { return m_peer_known; }
    [[nodiscard]] const QuicTransportParameters& peer_parameters() const noexcept { return m_peer; }
    // Whether both ends offered initial_max_path_id, once the peer's parameters are known (RFC 10069 section 2).
    [[nodiscard]] bool multipath() const noexcept { return m_multipath; }
    // The largest path ID the peer accepts (its initial_max_path_id, raised by MAX_PATH_ID), once multipath().
    [[nodiscard]] u64 peer_max_path_id() const noexcept { return m_peer_max_path_id; }
    // The largest path ID this side accepts: its initial_max_path_id, raised by one for each path ID that closes.
    [[nodiscard]] u64 local_max_path_id() const noexcept { return m_local_max_path_id; }
    // The peer's preference for `path_id`, its newest PATH_STATUS frame's (section 3.3): Unknown before one.
    [[nodiscard]] QuicPathStatus peer_path_status(u64 path_id = 0U) const noexcept;
    // Tells the peer this side's preference for `path_id` (RFC 10069 sections 3.3 and 4.3), open in a slot or not yet
    // used: a PATH_STATUS_BACKUP or PATH_STATUS_AVAILABLE frame on any path, numbered after the last for that path ID
    // and sent again when lost while it is the newest. A status already in force sends nothing; it is forgotten with
    // the path ID. Anything but Set changes nothing. The peer weighs it; this side's own sending follows the peer's.
    [[nodiscard]] QuicPathStatusChange set_path_status(u64 path_id, bool backup) noexcept;
    // This side's newest status for `path_id`: Unknown before set_path_status().
    [[nodiscard]] QuicPathStatus path_status(u64 path_id = 0U) const noexcept;
    // Replaces the path choice live (QuicConnectionConfig::path_choice), from the next datagram. False, changing
    // nothing, for a value outside QuicPathChoice.
    [[nodiscard]] bool set_path_choice(QuicPathChoice choice) noexcept;
    [[nodiscard]] QuicPathChoice path_choice() const noexcept { return m_config.path_choice; }
    // Replaces QuicConnectionConfig::path_refresh_ns live, for the refreshes owed from the next data sent. False,
    // changing nothing, below kQuicGranularityNs but for 0.
    [[nodiscard]] bool set_path_refresh(u64 refresh_ns) noexcept;
    [[nodiscard]] u64 path_refresh_ns() const noexcept { return m_config.path_refresh_ns; }
    // `path_id`'s abandonment while its state is kept (section 3.4); null for a path ID not abandoned or closed.
    [[nodiscard]] const QuicPathAbandon* abandon_of(u64 path_id) const noexcept;
    // The Destination Connection ID this side sends to on path slot `slot`, and the peer's IDs held for `path_id`
    // (path ID 0's sequence 0 first among them; 0 for a path ID whose ID space is not open).
    [[nodiscard]] cont::ConstSpan<u8> peer_cid(usize slot = 0U) const noexcept;
    [[nodiscard]] usize peer_cid_count(u64 path_id = 0U) const noexcept { return m_cids.peer_count(path_id); }
    // This side's IDs for `path_id` still routed (path ID 0's sequence 0 included until retired).
    [[nodiscard]] usize local_cid_count(u64 path_id = 0U) const noexcept { return m_cids.local_count(path_id); }
    // A client: the latest NEW_TOKEN token its server sent (empty for none), for its next connection there in
    // version(). A server: the token it sends.
    [[nodiscard]] cont::ConstSpan<u8> new_token() const noexcept
    {
        return cont::ConstSpan<u8>(m_new_token, m_new_token_bytes);
    }
    // A server's NEW_TOKEN token for its client's next connection (crypto::QuicTokenKeys::mint_new_token for
    // version(), which is final once peer_parameters_known(): RFC 9369 section 5), sent once the handshake is
    // confirmed and again until acknowledged (section 8.1.3). False, changing nothing, on a client, before
    // peer_parameters_known(), once closing, for an empty token or one over kQuicMaxCarriedTokenBytes, or when it
    // has one, unless that one is for another path than the validated path() (a client that moved: section 9.3).
    [[nodiscard]] bool give_new_token(cont::ConstSpan<u8> token) noexcept;
    // The packet number a space sends next, and whether `number` was skipped there (tests and NET-DEBUG); the
    // Application space's of path slot `slot`.
    [[nodiscard]] u64 next_packet_number(QuicSpace space, usize slot = 0U) const noexcept;
    [[nodiscard]] bool skipped(QuicSpace space, u64 number, usize slot = 0U) const noexcept;
    // The largest Ack-Eliciting Threshold the peer may hold as the ACK_FREQUENCY frames asked so far leave it
    // (draft-ietf-quic-ack-frequency-14 section 7): the newest acknowledged frame's, or the largest of every newer
    // one's; 1 until this side asked (RFC 9000 section 13.2.2's ACK every second packet).
    [[nodiscard]] u64 peer_ack_threshold() const noexcept;

private:
    enum class Settle : u8
    {
        Acked,
        Lost,
        Discarded,
    };

    // What a packet write_packet writes carries.
    enum class Carry : u8
    {
        Frames, // what the space owes
        Close,  // CONNECTION_CLOSE
        Probe,  // a PMTU probe: PING, padded to the whole room
        Path,   // the path frames owed on m_send_path, not the active path: a probing packet (section 9.1)
    };

    // A server's answer to its client's transport parameters (RFC 9368 section 2.3), asked by the TLS stack.
    class HelloAnswer final : public crypto::QuicHelloAnswer
    {
    public:
        explicit HelloAnswer(QuicConnection& connection) noexcept : m_connection(connection) {}
        [[nodiscard]] usize answer(cont::ConstSpan<u8> client, crypto::QuicVersion& version,
                                   cont::Span<u8> out) noexcept override;

    private:
        QuicConnection& m_connection;
    };

    // Recovery's per-packet events, settling the frames each packet carried.
    class Events final : public QuicRecoveryEvents
    {
    public:
        explicit Events(QuicConnection& connection) noexcept : m_connection(connection) {}
        void on_acked(QuicSpace space, const QuicSentPacket& packet) noexcept override;
        void on_lost(QuicSpace space, const QuicSentPacket& packet) noexcept override;
        void on_discarded(QuicSpace space, const QuicSentPacket& packet) noexcept override;
        void on_spurious(QuicSpace space, const QuicSentPacket& packet, u64 lost_ns) noexcept override;

    private:
        QuicConnection& m_connection;
    };

    // One level's CRYPTO data and the storage its buffers took.
    struct Level
    {
        QuicReceiveBuffer in;
        QuicSendBuffer out;
        QuicBufferStore in_store;
        QuicBufferStore out_store;
    };

    // A frame a sent packet carried that is settled when the packet is acknowledged, lost or discarded. Records are
    // numbered in sending order and held in a ring from the oldest's slot, so a packet's records are consecutive and
    // its QuicSentPacket::token (the first one's number, modulo 2^31) still names them after the ledger moves; a
    // packet is its space, its path slot (each path's numbers start at 0) and its number.
    struct SentFrame
    {
        u64 packet = 0U;
        QuicStreamRecord frame; // CRYPTO: value and length; RETIRE_CONNECTION_ID: value; a stream set's frame
        u8 space = 0U;
        u8 path = 0U;
        u8 kind = 0U; // 0 for a settled record
    };

    // One packet number space this side sends in: Initial, Handshake, or a path slot's Application space (RFC 10069
    // section 2: one per path ID), indexed by number_space().
    struct Numbering
    {
        u64 next = 0U;
        u64 skipped = kQuicNoPacket; // the latest number skipped
        u64 skip_in = 0U;            // 1-RTT packets until the next skip (quic_skip_distance); 0: drawn at the next
        u8 probes = 0U;              // probe packets the space owes
        u8 refresh = 0U;             // PINGs a path slot's space owes to measure its RTT (owe_refreshes())
        u32 ack_only = 0U;           // ACK-only packets sent since the last ack-eliciting one
        u64 eliciting_ns = 0U;       // when the space's last ack-eliciting packet left
        // The slot's own acknowledgement that nothing owes (it reports only non-eliciting packets) rides no packet
        // before this: one smoothed RTT after the last packet that carried it (write_frames' put_ack).
        u64 ack_ride_ns = 0U;
    };
    static constexpr usize kNumberSpaces = kQuicSpaces - 1U + kQuicMaxPaths;
    [[nodiscard]] static constexpr usize number_space(QuicSpace space, usize slot) noexcept
    {
        return quic_space_index(space) + ((space == QuicSpace::Application) ? slot : 0U);
    }

    // What write_frames put into a packet.
    struct Written
    {
        u64 carried_ack = kQuicNoPacket;
        u32 token = ~u32{0};
        bool eliciting = false;
        bool path_response = false;
        bool path_challenge = false; // its data is m_challenge
        bool fill = false; // the packet fills its datagram for a bandwidth probe
        bool data = false; // a STREAM or DATAGRAM frame: what the path choice places
        bool steers = false;        // a frame that is not probing (section 9.1): the packet moves its peer to its path
        bool carried_other = false; // another slot's acknowledgement of more than PINGs (m_beyond_ping)
        bool immediate = false;     // an IMMEDIATE_ACK frame
    };

    // A packet held until its keys come; its bytes are a max_datagram_bytes slot of m_held_bytes. The ring is taken
    // when a packet first needs it and given back once it holds none (read_held).
    struct Held
    {
        u32 bytes = 0U;
        QuicPacketType type = QuicPacketType::OneRtt;
        Ecn ecn = Ecn::NotEct;
    };

    [[nodiscard]] bool start(u64 now_ns) noexcept;
    [[nodiscard]] bool start_keyed(const QuicKeyedStart& start, u64 now_ns) noexcept;
    // This side's parameters from the configuration and its IDs, and the packet protection's settings.
    void fill_local_parameters() noexcept;
    // A keyed connection's CRYPTO data: the peer's hello once whole; anything more is a protocol violation.
    [[nodiscard]] bool read_keyed_hello(Level& level, u64 now_ns) noexcept;
    // This side's parameters encoded into `out` with fresh grease: their size, 0 when they do not fit.
    [[nodiscard]] usize encode_parameters(cont::Span<u8> out) noexcept;
    // Whether a long header's version is one this connection reads now (RFC 9369 section 4.1).
    [[nodiscard]] bool version_routed(const QuicHeader& header) const noexcept;
    [[nodiscard]] u64 entropy() noexcept;
    // The connection's PRF at one input: entropy() takes the next counter value, a packet keeps its own.
    [[nodiscard]] u64 entropy_at(u64 input) const noexcept;
    // The next bit for a packet's QUIC bit (RFC 9287 section 3.1), in bit 0, from a stream of PRF outputs of its own
    // (inputs with the top bit set), each spent a bit a packet.
    [[nodiscard]] u64 grease_draw() noexcept;

    // Receiving.
    // Whether the packet opened.
    [[nodiscard]] bool receive_packet(const QuicHeader& header, cont::Span<u8> packet, usize datagram_bytes, Ecn ecn,
                                      u64 now_ns) noexcept;
    // Paths (S75): each path slot's 4-tuples apart, with its path ID's connection IDs (`slot` below; RFC 10069
    // section 3.1.2). The client's own moves and the preferred address are the handshake slot's (section 2.2).
    // A server follows its client to other paths once confirmed.
    [[nodiscard]] bool follows_peer() const noexcept;
    // The path slot of a datagram: its first packet's, by its ID's path ID (0 for a long header or an ID not this
    // side's); kQuicNoPath for a path ID open in no slot.
    [[nodiscard]] usize datagram_slot(cont::ConstSpan<u8> datagram) const noexcept;
    // A server's path ID whose number space never opened, named by `datagram`'s first packet: a free path slot opened
    // for it tentatively (the protection's number space and the 4-tuples, from `from`), kQuicNoPath for none. The
    // first packet that authenticates there commits it (commit_path); undo_path() forgets it otherwise.
    [[nodiscard]] usize begin_path(cont::ConstSpan<u8> datagram, const QuicPath& from, u64 now_ns) noexcept;
    // A path slot no path ID holds in the protection or the recovery (slot 0 once path ID 0 closed); kQuicNoPath for
    // none.
    [[nodiscard]] usize free_slot() const noexcept;
    // Slot `slot`'s path control, open or not: null for a further slot of a connection without them.
    [[nodiscard]] QuicPathControl* control_at(usize slot) noexcept;
    [[nodiscard]] u32 control_allocations() const noexcept;
    // Opens `path_id`'s number space in free slot `slot` and its 4-tuples on `from`, a client's own one trusted (no
    // amplification limit: the server's address is what it proves). False, changing nothing, when the protection
    // refuses it.
    [[nodiscard]] bool claim_slot(usize slot, u64 path_id, const QuicPath& from, u64 now_ns) noexcept;
    // A claimed slot's recovery and sending state open (the pool's: nothing is allocated), its 4-tuple validated
    // before data goes there (RFC 10069 section 3.1).
    void commit_path(usize slot, u64 now_ns) noexcept;
    // Whether `slot`'s 4-tuple `index` carries data: the handshake slot's always (RFC 9000's migration rules hold
    // there), any other slot's once validated (RFC 10069 section 3.1): a server's by its client's answer, which lifts
    // the amplification limit, a client's by its server's answer to its own expanded challenge.
    [[nodiscard]] bool carries_data(usize slot, usize index) const noexcept;
    void undo_path(usize slot) noexcept;
    // Opens an ID space for each path ID up to this side's limit once multipath is negotiated (section 3.2.1).
    void open_id_spaces() noexcept;
    // A packet from m_candidate, a path not known, opened: the path joins, with the peer ID it is answered on.
    void admit_path(usize slot, usize datagram_bytes, u64 now_ns) noexcept;
    // A path joins (the least recently used one given up when the table is full).
    [[nodiscard]] usize take_path(usize slot, const QuicPath& path, u64 now_ns) noexcept;
    // Each path but the active one that has no peer ID to send to takes an unused one; with none left, every path
    // left behind on the least recently used other ID is forgotten and that ID retired, for the peer's replacement.
    void address_paths(usize slot, u64 now_ns) noexcept;
    // A peer ID's sequence no path but `index` sends to and none has sent to; kNoSequence for none.
    [[nodiscard]] u64 unused_peer_sequence(usize slot, usize index) const noexcept;
    // probe_path()'s checks, then open_path(); `index` names the path on Started.
    [[nodiscard]] QuicMigration open_own_path(const QuicPath& path, u64 now_ns, usize& index) noexcept;
    // A client's own path: its slot and a peer ID unused elsewhere, validating unless proven (NoConnectionId or
    // Started); with `wait_for_id` one without an unused ID opens to wait for the peer's next.
    [[nodiscard]] QuicMigration open_path(const QuicPath& path, u64 now_ns, usize& index,
                                          bool wait_for_id = false) noexcept;
    // The server's preferred address of `peer`'s family, in `peer`'s form (IPv4-mapped too); port 0 for none.
    [[nodiscard]] Endpoint preferred_for(const Endpoint& peer) const noexcept;
    // Whether `peer` is the preferred address, which the client has not moved to and which is not its server's
    // address already, from an active path that names one.
    [[nodiscard]] bool toward_preferred(const Endpoint& peer) const noexcept;
    // A client validates the preferred address from its active socket, to move there once validated (section 9.6.1).
    void follow_preferred(u64 now_ns) noexcept;
    // Datagrams go on `index`, at the preferred address: a server forgets its other sockets' paths, a client every
    // path to the server's other address but the one it moved from (sections 9.6.2 and 9.6.3).
    void take_preferred(usize index, u64 now_ns) noexcept;
    // Every ID of this side's the peer has not acknowledged goes again: from a new path, the one announced on the
    // path left behind may never arrive.
    void reannounce_local_ids() noexcept;
    // An opened Application packet of m_receive_path: the migration it may be (section 9.3).
    void follow_packet(usize slot, u64 number, bool probing, u64 now_ns) noexcept;
    // A server follows its peer to `index`: datagrams move there, it validates unless validated, and the path left
    // is checked when validated or forgotten when not (sections 9.3.2 and 9.3.3).
    void follow_peer(usize slot, usize index, u64 now_ns) noexcept;
    // The move to `slot`'s waiting path, once a peer ID reached it (section 9.5), unless the slot stopped.
    void follow_waiting(usize slot, u64 now_ns) noexcept;
    // Datagrams go on `index` from now on: the peer moved there, or a failed validation reverts there.
    void move_to(usize slot, usize index, u64 now_ns) noexcept;
    // A client proven on its active path, and followed there by its server, forgets the fallback it moved from.
    void leave_fallback(usize slot, u64 now_ns) noexcept;
    // Once the active path is validated, the path MTU search, ECN validation, congestion control, the RTT estimate
    // and the pacer start again unless only the port changed since the path they were built on (section 9.4).
    void follow_congestion(usize slot, u64 now_ns) noexcept;
    void on_validated(usize slot, usize index, u64 now_ns) noexcept;
    // The paths whose validation timed out: the handshake slot's reverted from (a server keeps that one), forgotten,
    // or the connection closes (sections 8.2.4, 9.3.2); any other slot's forgotten, and its active one's failure
    // abandons its path ID (RFC 10069 section 3.1: "the endpoint MUST explicitly close the path").
    void expire_paths(u64 now_ns) noexcept;
    // Abandoning a path ID (RFC 10069 section 3.4), this side's decision or its answer to the peer's (`error_code`
    // NO_ERROR then): the peer's IDs for it retired, this side's PATH_ABANDON owed, and its slot, if one holds it,
    // stopped (QuicRecovery::stop_path: its packets in flight go back to the queues, its control ends). Null for a
    // path ID whose ID space is not open or is abandoned already.
    QuicPathAbandon* begin_abandon(u64 path_id, u64 error_code, u64 now_ns) noexcept;
    [[nodiscard]] bool peer_abandon(const QuicFrame& frame, u64 now_ns) noexcept;
    // The entry of `path_id` (kQuicMaxPaths for none), and the entry itself (null for none).
    [[nodiscard]] usize abandon_index(u64 path_id) const noexcept;
    [[nodiscard]] QuicPathAbandon* find_abandon(u64 path_id) noexcept;
    // When an abandoned path ID's state may close: three of the largest probe period of the paths still sending and
    // of its own path's (without backoff), from now.
    [[nodiscard]] u64 retention_end_ns(u64 path_id, u64 now_ns) const noexcept;
    // The abandoned path IDs whose retention ended: their slots, ID spaces and peer statuses close.
    void close_abandoned(u64 now_ns) noexcept;
    // Whether slot `slot` is open but stopped (its path ID abandoned): its PATH_ACK rides another slot's packets
    // (section 3.4.3).
    [[nodiscard]] bool stopped(usize slot) const noexcept
    {
        return m_recovery->path_open(slot) && !m_recovery->path_sending(slot);
    }
    // Acknowledgements under QuicPathChoice::LowestRtt (sections 5.4 and 5.5). Whether `slot` can carry other slots'
    // PATH_ACKs: refreshable() (a data path still sending, not backup_held(), no probe timeout pending) and able to
    // acknowledge now. choose_ack_slot() keeps m_ack_slot, the shortest such slot, until another ranks an eighth
    // shorter, so the peer's estimates stay stable. ack_rider() is m_ack_slot while it can carry them, else
    // kQuicNoPath: one answer for every slot, asked once by a walk over the slots. ack_carrier() is the slot whose
    // packets carry slot `of`'s own acknowledgement: the rider, else `of`. carried_ack_ns() is the earliest deadline
    // among the acknowledgements `slot` carries: its own unless they ride another slot, those riding it, and every
    // stopped slot's.
    [[nodiscard]] bool carries_acks(usize slot) const noexcept;
    void choose_ack_slot() noexcept;
    [[nodiscard]] usize ack_rider() const noexcept;
    [[nodiscard]] static constexpr usize ack_carrier(usize rider, usize of) noexcept
    {
        return (rider != kQuicNoPath) ? rider : of;
    }
    [[nodiscard]] u64 carried_ack_ns(usize slot) const noexcept;
    // Forgets a path that is not the active one, retiring its peer ID unless another path sends to it; the path of
    // the packet being read is forgotten once that packet chose its path (decided()).
    void drop_path(usize slot, usize index, u64 now_ns) noexcept;
    // The packet being read chose its path: the drop its frames asked of that path happens now, unless the packet
    // moved the connection there or validates it.
    void decided(u64 now_ns) noexcept;
    // The peer ID a path sends to (its sequence), whether the peer's ID of a sequence is held, and whether a path has
    // the room and an ID to send its path frames now: a full storage holds none back (make_path_room()).
    [[nodiscard]] u64 path_sequence(usize slot, usize index) const noexcept;
    [[nodiscard]] bool peer_held(usize slot, u64 sequence) const noexcept
    {
        return m_cids.peer(m_protection.path_id(slot), sequence) != nullptr;
    }
    [[nodiscard]] bool path_sendable(usize slot, usize index) const noexcept;
    // Slot `slot`'s entry for a packet of path frames in a full storage (QuicRecovery::evict): only congestion control
    // delays a PATH_RESPONSE (RFC 9000 section 8.2.2), and a challenge held back fails its validation's deadline
    // (section 8.2.4), which can end the connection. Nothing while the storage has room.
    void make_path_room(usize slot, u64 now_ns) noexcept;
    // Whether path `index`'s socket is one of `held_sockets`.
    [[nodiscard]] bool path_held(usize slot, usize index, u32 held_sockets) const noexcept;
    // Starts validating `slot`'s path `index` unless it is underway: at once when address_proven(), else at the
    // paced start of validation_turn().
    void validate_path(usize slot, usize index, u64 now_ns, u64 timeout_ns) noexcept;
    // Whether `path`'s address is validated on the 4-tuples of any open path ID.
    [[nodiscard]] bool address_proven(const QuicPath& path) const noexcept;
    // When a validation of an address not validated may start, from `now_ns`, taking the earliest free turn until
    // that start plus `timeout_ns` (RFC 10069 section 7.2).
    [[nodiscard]] u64 validation_turn(u64 now_ns, u64 timeout_ns) noexcept;
    [[nodiscard]] u64 path_timer_ns() const noexcept;
    [[nodiscard]] bool on_frame(const QuicFrame& frame, QuicSpace space, u64 now_ns) noexcept;
    [[nodiscard]] bool crypto_frame(const QuicFrame& frame, QuicSpace space, u64 now_ns) noexcept;
    [[nodiscard]] bool advance_handshake(u64 now_ns) noexcept;
    [[nodiscard]] bool read_peer_parameters(cont::ConstSpan<u8> encoded, u64 now_ns) noexcept;
    // The peer's grants to this side's streams and datagrams: a client's remembered ones for 0-RTT, then its server's.
    void apply_peer_limits(const QuicTransportParameters& peer) noexcept;
    // The peer's max_udp_payload_size, capped: every path's search ceiling.
    [[nodiscard]] u32 peer_ceiling() const noexcept;
    // A client's server parameters from the ticket's connection, which the handshake keeps while it lives: false
    // when they do not parse.
    [[nodiscard]] bool read_remembered(QuicTransportParameters& out) const noexcept;
    // A client: starts 0-RTT on the parameters its ticket remembers. Both: acts on the server's 0-RTT decision.
    [[nodiscard]] bool begin_early() noexcept;
    [[nodiscard]] bool settle_early(u64 now_ns) noexcept;
    void reject_early(u64 now_ns) noexcept;
    void hold(QuicPacketType type, cont::ConstSpan<u8> packet, Ecn ecn) noexcept;
    // Reads the held packets whose keys came, until none more opens; drops those whose keys went. An empty ring goes
    // back to the allocator.
    void read_held(u64 now_ns) noexcept;
    void release_held() noexcept;
    // Replaces a kept token (`kept`, `kept_bytes`) with a copy of `token` in storage of exactly its size, none for an
    // empty one; false, the kept one as it was, when the allocator refuses.
    [[nodiscard]] bool keep_token(u8*& kept, usize& kept_bytes, cont::ConstSpan<u8> token) noexcept;
    [[nodiscard]] bool new_connection_id(const QuicFrame& frame, u64 now_ns) noexcept;
    [[nodiscard]] bool retire_local(u64 path_id, u64 sequence, u64 now_ns) noexcept;
    // An ACK frame, or a PATH_ACK frame of path ID 0's, which acknowledges the same space (RFC 10069 section 2.3).
    [[nodiscard]] bool ack_frame(const QuicFrame& frame, QuicSpace space, u64 now_ns) noexcept;
    // One of RFC 10069's frames (section 4).
    [[nodiscard]] bool multipath_frame(const QuicFrame& frame, QuicSpace space, u64 now_ns) noexcept;
    // An ACK_FREQUENCY or IMMEDIATE_ACK frame (draft-ietf-quic-ack-frequency-14 sections 3 to 5).
    [[nodiscard]] bool ack_frequency_frame(const QuicFrame& frame, u64 now_ns) noexcept;
    // Whether this side asks the peer for its acknowledgement frequency: ack_frequency on and the peer's min_ack_delay
    // read (draft-ietf-quic-ack-frequency-14 section 3).
    [[nodiscard]] bool asks_acks() const noexcept;
    // The request this side wants from its tightest sending path now (quic_ack_request, or peer_ack_rule() for a
    // real-time controller's path).
    [[nodiscard]] QuicAckFrequency wanted_ack_request() const noexcept;
    // RFC 9000's acknowledgement as the peer's transport parameters set it: an ACK every second packet, at once on
    // reordering, within its max_ack_delay; what it holds until asked.
    [[nodiscard]] QuicAckFrequency peer_ack_rule() const noexcept;
    // The peer's max_ack_delay as the frames asked so far leave it (section 7): the newest acknowledged frame's
    // delay, or the larger of every newer one's; the transport parameter until this side asked.
    [[nodiscard]] u64 peer_ack_delay_ns() const noexcept;
    // Gives the recovery peer_ack_delay_ns() for its probe timeout, RTT samples and persistent congestion.
    void apply_peer_ack_delay(u64 now_ns) noexcept;
    // Issues IDs until the peer holds its active_connection_id_limit of this side's (after confirmation).
    void issue_local_ids() noexcept;
    // Hands every ID held back to the host and closes the connection.
    void finish() noexcept;
    // A stateless reset by `tail`, a datagram's last kQuicResetTokenBytes.
    [[nodiscard]] bool reset_by(cont::ConstSpan<u8> tail, u64 now_ns) noexcept;
    void version_negotiation(const QuicHeader& header, cont::ConstSpan<u8> packet) noexcept;
    // A client's Retry: true when it was accepted and the Initial goes again with its token (section 17.2.5.2).
    [[nodiscard]] bool retry(const QuicHeader& header, cont::ConstSpan<u8> packet, u64 now_ns) noexcept;
    void discard_space(QuicSpace space, u64 now_ns) noexcept;
    void confirm(u64 now_ns) noexcept;

    // Sending.
    // The packet type `space` sends now: a client's 0-RTT for the Application space before it has 1-RTT keys.
    [[nodiscard]] QuicPacketType send_type(QuicSpace space) const noexcept;
    // Whether `space` has anything to send in the datagram being written; `data_waiting` is what gate_data() found
    // for the Application space's data, so that answer is not sought twice for a datagram.
    [[nodiscard]] bool has_content(QuicSpace space, u64 now_ns, bool data_waiting) const noexcept;
    // Whether `space` holds data to send that only congestion control holds back.
    [[nodiscard]] bool has_data(QuicSpace space, u64 now_ns) const noexcept;
    // Whether `space` may carry data now: its storage has room and, in the Application space, congestion control lets
    // data go (m_data_open).
    [[nodiscard]] bool data_allowed(QuicSpace space) const noexcept;
    // Whether `space` of slot `slot` takes a data packet: the recovery's room for one and, in a storage a lower
    // ceiling set live left larger (set_congestion()), fewer entries held (QuicRecovery::held()) than
    // m_sent_limits.packets, as a storage of that ceiling would answer.
    [[nodiscard]] bool storage_room(QuicSpace space, usize slot) const noexcept;
    // Whether this slot's Application data waits on its sent-packet storage or the frame ledger, not on the window or
    // the pacer (CongestionHold::Storage): the window is then not what limits the flight (RFC 9002 section 7.8).
    [[nodiscard]] bool storage_holds(usize slot, u64 now_ns) const noexcept;
    // The pacer holds this slot's data (`any`; its own work alone while it yields) with room in the window. When the
    // flight and all that waits, stream data and datagrams (each at most `datagram` bytes), stay under half the window,
    // the data or the peer's credit leaves the window unused, not the pacer (QuicPathControl::on_paced_dry).
    void pacer_held(QuicPathControl& path, u64 in_flight, usize datagram, bool any) const noexcept;
    // Whether the Application space may carry this slot's own work while it yields its data (m_own_open): copies of
    // redundant datagrams another path sent and the datagrams and stream data pinned here, inside its own window and
    // pacer, as data.
    [[nodiscard]] bool own_allowed(QuicSpace space) const noexcept;
    // Whether such work waits (own_ready), and the stream set's route for the slot writing (`any` while its data is
    // open).
    [[nodiscard]] bool own_ready(u64 now_ns) const noexcept;
    [[nodiscard]] QuicStreamRoute stream_route(bool any) const noexcept;
    // The path slots carrying data now, a bit each: data paths neither held dark nor held for backup. A redundant
    // datagram goes once on each.
    [[nodiscard]] u32 copy_paths() const noexcept;
    // Opens or holds 0-RTT and 1-RTT data for the datagram of up to `datagram` bytes send() writes at `now_ns`
    // (m_data_open): it goes while probing, or when the window has room for all of it, the pacer's release time has
    // come and no other path takes the data first (yields_data(), with send()'s `out_bytes` and `held_sockets`). Such
    // data held back while some waits tells the controller, and a window with room arms the pacer; a window left to
    // another path's data is the application's limit. A bandwidth probe wanting bytes counts as data waiting
    // (m_probe_fill). Returns whether the Application space's data waits (has_data()) when it opens it.
    [[nodiscard]] bool gate_data(usize datagram, usize out_bytes, u64 now_ns, u32 held_sockets) noexcept;
    // The largest datagram path slot `slot` sends into `out_bytes`: its datagram size and the peer's
    // max_udp_payload_size, the floor while a probe timeout is pending or its active 4-tuple is unconfirmed.
    [[nodiscard]] usize datagram_limit(usize slot, usize out_bytes) const noexcept;
    // Whether path slot `slot` sends, and its active 4-tuple carries data.
    [[nodiscard]] bool data_path(usize slot) const noexcept;
    // Whether the peer marked `slot`'s path ID backup, and whether it then carries no data: another path that the
    // peer did not mark is usable, a data path with no probe timeout pending (section 3.3).
    [[nodiscard]] bool peer_backup(usize slot) const noexcept;
    // m_peer_backups from m_peer_statuses, after each change of it.
    void count_peer_backups() noexcept;
    [[nodiscard]] bool backup_held(usize slot) const noexcept;
    // Whether `slot` may send the PINGs that measure its RTT again (QuicConnectionConfig::path_refresh_ns): a data
    // path still sending, not backup_held(), with no probe timeout pending; and whether it owes one now.
    [[nodiscard]] bool refreshable(usize slot) const noexcept;
    [[nodiscard]] bool refresh_owed(usize slot) const noexcept;
    // Data left on slot `from` at `now_ns`: every other refreshable slot with nothing in flight whose last
    // ack-eliciting packet is path_refresh_ns old owes kRefreshPackets PINGs.
    void owe_refreshes(usize from, u64 now_ns) noexcept;
    // An ACK frame ended the `timeouts` probe timeouts of `slot` with a sample whose acknowledgement was `held`
    // (QuicAckOutcome::rtt_held): a path back from the dark. A refreshable one beside a live path owes kRefreshPackets
    // PINGs at once, whatever its idle time, and renews its estimate from its next sample (QuicRecovery::renew_rtt).
    void owe_return_refresh(usize slot, u32 timeouts, bool held) noexcept;
    // Whether slot `a` goes before slot `b` under QuicPathChoice::LowestRtt: the lower smoothed RTT, then the lower
    // slot.
    [[nodiscard]] bool ranks_before(usize a, usize b) const noexcept;
    // Whether `slot` leaves its data to another path: it is backup_held(), or, by the lowest RTT, a slot that ranks
    // before it would send data in a datagram of send()'s at `now_ns` (a usable data path not held for backup, with
    // room in its window and ledger for a whole datagram, its pacer released, its socket not held and amplification
    // credit left), so that the slot never yields to one that then sends nothing. Data a better path's window or
    // pacer holds goes on the next one: sparse data rides the lowest RTT, a backlog every path's capacity.
    [[nodiscard]] bool yields_data(usize slot, usize out_bytes, u64 now_ns, u32 held_sockets) const noexcept;
    // Whether a local PATH_STATUS frame waits.
    [[nodiscard]] bool status_owed() const noexcept;
    // Whether write_frames() owes a connection frame of its own on send_slot() in a 1-RTT packet: HANDSHAKE_DONE,
    // NEW_TOKEN, MAX_PATH_ID, PATH_STATUS, PATHS_BLOCKED, PATH_ABANDON, PATH_CIDS_BLOCKED, a retirement or an ID.
    [[nodiscard]] bool control_owed() const noexcept;
    // The slot being written and the slots carrying data, for the datagrams: `copies_only` while it yields its data.
    [[nodiscard]] QuicDatagramPaths datagram_paths(bool copies_only) const noexcept;
    // Whether a datagram can go now for `paths`: one waits, and it has a ledger record free when its acknowledgement
    // or loss is passed on.
    [[nodiscard]] bool datagram_ready(u64 now_ns, const QuicDatagramPaths& paths) const noexcept;
    // Writes what datagram_ready() allows into `frames` from `used`, recording each one passed on; returns `used`.
    usize write_datagrams(cont::Span<u8> frames, usize used, u64 packet, u64 now_ns, Written& written) noexcept;
    // The same for the stream set's frames on stream_route(m_data_open).
    usize write_streams(cont::Span<u8> frames, usize used, u64 packet, u64 now_ns, Written& written) noexcept;
    // The same for this side's ACK_FREQUENCY and IMMEDIATE_ACK frames (design S79), in a 1-RTT packet that carries
    // data or probes.
    usize write_ack_asks(cont::Span<u8> frames, usize used, u64 packet, u64 now_ns, Written& written) noexcept;
    // One IMMEDIATE_ACK frame at `used`, at most one a packet: whether it fit.
    bool put_immediate_ack(cont::Span<u8> frames, usize& used, Written& written) noexcept;
    // Whether the peer's acknowledgements return to `slot` unasked after `packet`: a writer waits for room its send
    // buffer frees as data is acknowledged, more packets than peer_ack_threshold() are in flight there, and that many
    // packets followed the last that resent stream data (its ACK frees the buffer's front).
    [[nodiscard]] bool clocked_by_acks(usize slot, u64 packet) const noexcept;
    // `pad`: the datagram reaches 1200 bytes (section 14.1), by this packet when it is the `last` or when what it
    // leaves is too small for another.
    [[nodiscard]] usize write_packet(QuicSpace space, cont::Span<u8> room, usize datagram_used, bool pad, bool last,
                                     Carry carry, u64 now_ns) noexcept;
    // The path frames owed on a path other than the active one and not on a held socket, a probing datagram written
    // into `out`: its size, 0 for none.
    [[nodiscard]] usize send_path_frames(cont::Span<u8> out, u64 now_ns, u32 held_sockets) noexcept;
    // The PMTU probe due now, written alone into `out`: its size, 0 when none goes (none due, a probe timeout or an
    // owed ACK pending, or the window, the pacer or the amplification limit holding it; a pacer arms its timer).
    [[nodiscard]] usize send_path_probe(cont::Span<u8> out, u64 now_ns) noexcept;
    // The sending state of path slot `slot` (open in the recovery), and the slot of the datagram being written, then
    // of the last one (send() gives the open slots turns, S78's scheduling).
    [[nodiscard]] QuicPathControl& control(usize slot) noexcept { return *m_controls[slot]; }
    // The slot whose number space is path ID `path_id`'s (QuicPacketProtection::path_id); kQuicNoPath for none.
    [[nodiscard]] usize slot_of(u64 path_id) const noexcept;
    [[nodiscard]] usize send_slot() const noexcept { return m_send_slot; }
    // The leading slot: the lowest one still sending whose active 4-tuple carries data (the handshake's while path ID
    // 0 sends), else the lowest one still sending (0 when none does), which carries the close and reads datagrams no
    // slot claims; and how many slots still send.
    [[nodiscard]] usize lead_slot() const noexcept;
    [[nodiscard]] usize sending_slots() const noexcept;
    // send()'s datagram on send_slot(): the leading slot's close while Closing, else its owed frames and data.
    [[nodiscard]] usize send_on_slot(cont::Span<u8> out, u64 now_ns, u32 held_sockets) noexcept;
    // Path slot `slot`'s 4-tuples.
    [[nodiscard]] QuicPaths& tuples(usize slot) noexcept { return m_tuples[slot]->paths; }
    [[nodiscard]] const QuicPaths& tuples(usize slot) const noexcept { return m_tuples[slot]->paths; }
    // The datagram frames' room follows the smallest datagram of the open paths, any of which may carry one.
    void follow_datagram_size() noexcept;
    void count(const QuicPathSignals& signals) noexcept;
    [[nodiscard]] usize write_frames(QuicSpace space, bool early, cont::Span<u8> frames, u64 packet, u64 now_ns,
                                     Written& written) noexcept;
    [[nodiscard]] usize write_close(QuicSpace space, cont::Span<u8> frames) const noexcept;
    // m_send_path's PATH_RESPONSE when owed, then a PATH_CHALLENGE when due (one a packet, section 8.2.1). Neither is
    // sent again when lost: a response answers one challenge, and a challenge's timer sends another. Then the path's
    // OBSERVED_ADDRESS when due, recorded so that a lost one is owed there again (`packet` names the record).
    [[nodiscard]] usize write_path_frames(cont::Span<u8> frames, u64 packet, u64 now_ns, Written& written) noexcept;
    // The local connection IDs owed, while frames and the ledger have room: NEW_CONNECTION_ID frames, or their PATH_
    // forms with multipath (RFC 10069 section 3.2), both probing (RFC 9000 section 9.1), each recorded in `packet`.
    [[nodiscard]] usize write_owed_ids(cont::Span<u8> frames, u64 packet, Written& written) noexcept;
    // Whether path `index` is to carry an OBSERVED_ADDRESS now: this side offered reports, its peer asked for them,
    // the path owes one and is bound, and the ledger has room for its record.
    [[nodiscard]] bool observation_due(usize index) const noexcept;
    // A peer's OBSERVED_ADDRESS on the path of the packet being read.
    [[nodiscard]] bool observed_address_frame(const QuicFrame& frame, u64 now_ns) noexcept;
    [[nodiscard]] usize send_closing(cont::Span<u8> out, u64 now_ns) noexcept;
    // Appends a record of a frame `written` holds to the ledger, naming it the packet's first when it is.
    [[nodiscard]] bool record(QuicSpace space, u64 packet, u8 kind, const QuicStreamRecord& frame,
                              Written& written) noexcept;
    void settle(QuicSpace space, const QuicSentPacket& packet, Settle how) noexcept;
    // One record's frame acknowledged, lost or discarded, the record then settled.
    void settle_frame(SentFrame& frame, Settle how) noexcept;
    // Frees the settled records at the ledger's head.
    void free_settled_frames() noexcept;
    // RFC 10069 section 5.7: a probe timeout on `slot` while another path is live sends the frames of its packets in
    // flight again as if lost (on the live paths, held_dark()), the packets left to recovery and the controller.
    void release_frames(usize slot) noexcept;

    // ---- Growing tables ----
    // A packet number space's sent-packet storage starts at kFirstSentEntries and grows with the flight: after each
    // packet recorded it keeps room for kSentHeadroom more (the reserve, two probes and the next packet), up to
    // m_sent_limits.packets plus the reserve, so the recovery answers as the full storage would. A storage past that (a
    // policy with a lower ceiling set live) takes data only while it holds fewer. A refusal keeps the smaller storage,
    // which only holds packets back sooner. Every slot's first storage is taken at construction, so no packet of the
    // peer's makes the connection allocate; a discarded space's goes back at once and a closed slot's returns to the
    // first size. The ledger grows likewise when a record finds it full under m_sent_limits.frames; refused, the packet
    // being written cannot keep its frames and the connection closes with INTERNAL_ERROR. Once nothing ack-eliciting is
    // in flight, three PTOs after the last one sent, a grown storage or ledger shrinks to its first size when that
    // holds what it keeps (its entries and room, its records), and to twice that when it does not.

    // `space` of slot `slot` takes a storage of `size` entries (none for 0), the entries it holds moved over. False,
    // changing nothing, on a refusal or a pair the recovery does not hold.
    [[nodiscard]] bool resize_sent(QuicSpace space, usize slot, usize size) noexcept;
    // After a packet of `space` was recorded on slot `slot`.
    void grow_sent(QuicSpace space, usize slot) noexcept;
    // A closed slot's storage returns to the first size.
    void reset_sent(usize slot) noexcept;
    [[nodiscard]] bool resize_ledger(u32 size) noexcept;
    // The slot of the record `at` past the oldest (fewer than the ledger's size).
    [[nodiscard]] u32 frame_slot(u64 at) const noexcept;
    // When grown tables and the stream buffers no open stream holds go back: three PTOs after the last ack-eliciting
    // packet either way; kNeverNs while no table grew and no stream closed holding buffers since the last trim, or
    // while ack-eliciting packets are in flight.
    [[nodiscard]] u64 trim_ns() const noexcept;
    void trim_tables(u64 now_ns) noexcept;
    // Whether another slot sends, carries data on its active 4-tuple and has fewer than `timeouts` probe timeouts
    // pending (1: none, a live path).
    [[nodiscard]] bool fresher_path(usize slot, u32 timeouts) const noexcept;
    // Whether `slot` has a probe timeout pending while another path has fewer: it then carries no data, only its
    // probes, acknowledgements and path frames, so a path gone dark holds nothing back (section 5.7).
    [[nodiscard]] bool held_dark(usize slot) const noexcept;
    // Moves the handshake's output into the levels' CRYPTO buffers: INTERNAL_ERROR when a level owing nothing is
    // refused the storage for it.
    void pull_crypto(u64 now_ns) noexcept;
    // Gives back a level's storage once its buffers hold nothing; all of it, whatever they hold, when `discarded`.
    void release_crypto(Level& level, bool discarded) noexcept;
    // What path slot `slot`'s active 4-tuple may still carry under its amplification limit (RFC 10069 section 7.2).
    [[nodiscard]] usize amplification_credit(usize slot = 0U) const noexcept;
    // Whether `slot` is the handshake's: slot 0 while it holds path ID 0, which only it carries (with the Initial and
    // Handshake spaces, the amplification guard, the preferred address and RFC 9000's migration). Once path ID 0
    // closes, slot 0 is reclaimed for later path IDs like any other (RFC 10069 sections 3.2.1 and 3.4).
    [[nodiscard]] bool handshake_slot(usize slot) const noexcept { return slot == 0U && !m_zero_closed; }
    // Path ID 0 still sends: what migrate(), probe_path() and the preferred address move.
    [[nodiscard]] bool zero_sending() const noexcept { return handshake_slot(0U) && m_controls[0] != nullptr; }
    // The server's address path ID 0 sends to (its handshake address, or the preferred one once it moved there, RFC
    // 9000 section 9.6), kept when that path ID closes: the paths add_path() opens go there.
    [[nodiscard]] const Endpoint& server_address() const noexcept;
    // The handshake slot's active 4-tuple is validated: the amplification guard of RFC 9002 section 6.2.2.1.
    [[nodiscard]] bool handshake_validated() const noexcept
    {
        return m_zero_closed || tuples(0U).validated(tuples(0U).active());
    }
    // Whether send() can write the ACK `space` of slot `slot` owes (its active 4-tuple's amplification limit
    // included): a timer nothing serves is never reported due.
    [[nodiscard]] bool can_acknowledge(QuicSpace space, usize slot = 0U) const noexcept;
    // Whether slot `slot` holds a peer ID of its path ID to send to: a slot other than the handshake's, opened before
    // the peer's ID for it arrived, waits for one, answering nothing until then (RFC 10069 section 3.1).
    [[nodiscard]] bool addressed(usize slot) const noexcept;

    // Closing and timers.
    void fail(QuicTransportError error, u64 frame_type, u64 now_ns) noexcept;
    void fail_code(u64 error, u64 frame_type, crypto::QuicLevel level, u64 now_ns) noexcept;
    void enter(QuicConnectionState state, u64 now_ns) noexcept;
    void restart_idle(u64 now_ns) noexcept;
    [[nodiscard]] u64 three_ptos() const noexcept;

    memory::IAllocator& m_allocator;
    // Its spans are copied below and cleared; its parameters become this side's own, filled when it starts.
    QuicConnectionConfig m_config;
    // Each packet number space's sent-packet storage (number_space()), lent to the recovery while the space is one.
    struct SentStore
    {
        QuicSentEntry* entries = nullptr;
        usize size = 0U;
    };
    SentStore m_sent[kNumberSpaces];
    QuicSentLimits m_sent_limits; // quic_sent_limits() of m_config, read again by set_congestion()
    SentFrame* m_frames = nullptr;
    u32 m_frame_size = 0U;     // the ledger's records
    u64 m_frame_head = 0U;     // the oldest record's number
    u32 m_frame_at = 0U;       // and its slot
    u32 m_frame_count = 0U;
    bool m_tables_grown = false;   // a storage or the ledger grew since the last trim
    u64 m_received_eliciting_ns = 0U; // when the last ack-eliciting packet arrived
    u64 m_ack_frequency_next = 0U;    // the least ACK_FREQUENCY Sequence Number not yet processed
    // What this side asked the peer for (draft-ietf-quic-ack-frequency-14 section 7, design S79).
    struct AckAsk
    {
        QuicAckFrequency sent;    // the newest request sent, the peer's own defaults before any
        u64 next = 0U;            // the next Sequence Number: 0 while nothing was asked
        u64 acked_next = 0U;      // one past the largest Sequence Number acknowledged
        u64 acked_delay_ns = 0U;  // the delay that frame asked for: the peer's max_ack_delay before any
        u64 flight_delay_ns = 0U; // the largest delay asked in a frame above it, 0 for none
        u64 acked_threshold = 0U; // the same for the Ack-Eliciting Threshold: 1 before any
        u64 flight_threshold = 0U;
        u64 sent_ns = 0U;         // when the newest went
        bool owed = false;        // the newest was lost, or a migration was confirmed: ask at once
        bool immediate = false;   // an IMMEDIATE_ACK is owed by a move to another path (section 8.4)
        u64 repaired[kQuicMaxPaths] = {}; // each path slot's packet number that last resent stream data, plus 1
    };
    AckAsk m_ack_ask;
    bool m_ledger_refused = false; // a record was refused the ledger's growth: write_packet closes
    QuicRecovery* m_recovery = nullptr;
    // Each open path slot's sending state: slot 0's is m_first_control (path ID 0's, then a reclaimed slot's), the
    // others' are allocated with their slot.
    // Their coupled controllers share m_coupling (RFC 6356), declared first so that it outlives them.
    CongestionCoupling m_coupling;
    QuicPathControl m_first_control;
    QuicPathControl* m_controls[kQuicMaxPaths] = {&m_first_control};
    u32 m_datagram_bytes = kQuicPmtuFloor; // the smallest open path's size, which the datagrams last took
    QuicPeerReceiveTimes m_peer_times;     // the receive times of the ACK frame being processed
    Ecn m_marking = Ecn::NotEct;      // the codepoint of the datagram being written, then of the last one
    bool m_data_open = true;          // congestion control lets data go in the datagram being written
    bool m_own_open = false;          // the slot yields its data, and its window and pacer let its own work go
    bool m_probe_fill = false;        // the controller's bandwidth probe wants bytes: 1-RTT packets fill the datagram
    u64 m_event_ns = 0U;              // the time recovery's events happen at (they carry none)
    QuicStreamSet m_streams;
    QuicDatagrams m_datagrams;
    Events m_events;
    HelloAnswer m_hello;
    u32 m_crypto_allocations = 0U; // the CRYPTO levels' blocks taken
    u32 m_token_allocations = 0U;  // the tokens' storage taken after construction
    Level m_levels[kQuicSpaces];
    crypto::QuicHandshake m_handshake;
    QuicPacketProtection m_protection;
    crypto::PrfKey m_entropy;
    u64 m_entropy_counter = 0U;
    u64 m_grease_bits = 0U;  // the grease stream's current output
    u64 m_grease_draws = 0U; // the bits taken from that stream
    u32 m_versions[kQuicMaxAvailableVersions] = {};
    usize m_version_count = 0U;
    u8* m_token = nullptr; // a client's Initial token (its configuration's, then a Retry's) until Initial is gone
    usize m_token_bytes = 0U;
    u8* m_early_context = nullptr; // a server's with early data: kQuicEarlyParameterBytes, then the application's part
    usize m_early_context_bytes = 0U;
    u8* m_held_bytes = nullptr;
    Held* m_held = nullptr;
    u32 m_held_count = 0U;
    u32 m_table_allocations = 0U; // the held ring's, sent-packet storages' and ledger's taken after construction
    u32 m_control_reserved = 0U;  // the path controls' blocks taken at construction

    QuicConnectionState m_state = QuicConnectionState::Idle;
    QuicTransportParameters m_peer;
    bool m_peer_known = false;
    bool m_multipath = false;    // both ends offered initial_max_path_id (RFC 10069 section 2)
    u64 m_peer_max_path_id = 0U; // the largest path ID the peer accepts
    u64 m_local_max_path_id = 0U;      // the largest path ID this side accepts
    bool m_max_path_id_owed = false;   // a MAX_PATH_ID at this side's limit (RFC 10069 section 4.6)
    bool m_paths_blocked_owed = false; // a client's PATHS_BLOCKED at the peer's limit (RFC 10069 section 4.7)
    bool m_peer_backups = false;       // an entry of m_peer_statuses below is Backup (else no slot is the peer's)
    u64 m_cids_blocked = 0U;           // a client's PATH_CIDS_BLOCKED owed for this path ID (0: none)
    // The newest PATH_STATUS frame per path ID (section 4.3): the peer's, for any path ID under this side's limit,
    // open or not yet, and this side's, for those also under the peer's (`owed` while it waits to be sent). An entry
    // whose status is Unknown is free.
    struct PathStatusEntry
    {
        u64 path_id = 0U;
        u64 sequence = 0U;
        QuicPathStatus status = QuicPathStatus::Unknown;
        bool owed = false;
    };
    // `path_id`'s entry in `table`, else a free one (null: none free).
    [[nodiscard]] static PathStatusEntry* status_entry(PathStatusEntry (&table)[kQuicMaxPaths], u64 path_id) noexcept;
    PathStatusEntry m_peer_statuses[kQuicMaxPaths];
    PathStatusEntry m_local_statuses[kQuicMaxPaths];
    // The path IDs being abandoned: at most one per ID space open, so kQuicMaxPaths. An entry is free unless used.
    QuicPathAbandon m_abandons[kQuicMaxPaths];
    u64 m_early_udp_payload = 0U;         // a client's 0-RTT: the max_udp_payload_size its ticket remembers
    bool m_early_sending = false;         // a client sends 0-RTT under read_remembered() until its server decides
    bool m_early_settled = false;         // a server decided on 0-RTT
    bool m_packet_early = false;          // the packet being read is a 0-RTT packet
    u64 m_early_key_ns = kNeverNs;        // when a server's 0-RTT keys go (RFC 9001 section 4.9.3)
    QuicConnectionId m_local_cid;
    QuicConnectionId m_initial_dcid;  // a client's first Destination Connection ID; a server's client_dcid
    QuicConnectionId m_original_dcid; // what original_destination_connection_id names
    QuicConnectionId m_peer_scid;     // the Source Connection ID of the peer's long headers
    bool m_peer_scid_known = false;
    bool m_retried = false;
    bool m_keyed = false;           // opened by open_keyed()
    bool m_version_settled = false; // a client's: its server's version is known
    u32 m_packet_version = 0U;      // the long header version of the packet being read (0 for a short header)
    QuicCids m_cids;                // both ends' connection IDs, path ID 0's until multipath opens others
    QuicCidRef m_packet_local;      // this side's ID the packet being read was sent to (none: not found())
    usize m_receive_slot = 0U;      // the path slot of the 1-RTT packet being read: its ID's path ID's (0 otherwise)
    u8* m_new_token = nullptr; // new_token()'s
    usize m_new_token_bytes = 0U;
    QuicPath m_new_token_path; // the path whose address the token is for
    u64 m_new_token_generation = 0U;
    bool m_new_token_owed = false; // a server's, until acknowledged
    bool m_new_token_acked = false;

    Numbering m_numbers[kNumberSpaces];
    bool m_space_gone[kQuicSpaces] = {};
    bool m_handshake_keys = false;
    bool m_handshake_done_owed = false;
    bool m_handshake_done_acked = false;
    // A path slot's 4-tuples and how they were chosen (S75 per path ID, RFC 10069 section 3.1.2): slot 0's are
    // m_first_paths (path ID 0's, then those of the later path IDs slot 0 is reclaimed for), the others' in m_slots.
    struct Tuples
    {
        QuicPaths paths;
        u64 largest_non_probing = kQuicNoPacket; // the Application packet that last chose the path (section 9.3)
        bool peer_followed = true; // a client's server sends on its active path: the latest move is followed
        u64 left_until_ns = kNeverNs; // a client keeps the path it left, answering checks there, until then
        usize waiting = kQuicNoPath; // where that packet came from, a move waiting for a peer ID (section 9.5)
    };
    Tuples m_first_paths;
    Tuples* m_tuples[kQuicMaxPaths] = {&m_first_paths};
    bool m_zero_closed = false; // path ID 0 closed (close_abandoned): slot 0 is no longer the handshake's
    Endpoint m_zero_server;     // server_address() once path ID 0 closed
    // Path slots 1 to kQuicMaxPaths - 1 (RFC 10069), allocated at construction when this side's limit is above 0, so
    // opening a path allocates nothing: each one's recovery (its first sent-packet storage in m_sent) and sending
    // state, its 4-tuples, and one ID space, which serves whichever path ID it holds (its own slot's or another's).
    struct PathSlot
    {
        QuicPathRecovery recovery;
        QuicPathControl control;
        Tuples tuples;
        QuicCidSpace ids;
    };
    static constexpr usize kFurtherSlots = kQuicMaxPaths - 1U;
    PathSlot* m_slots = nullptr;
    usize m_tentative_slot = kQuicNoPath; // begin_path()'s, until commit_path() or undo_path()
    QuicPath m_candidate;      // the path of a datagram being read from no known path
    usize m_receive_path = 0U; // the 4-tuple of the datagram being read, in m_receive_slot's (kQuicNoPath: m_candidate)
    // From a packet's admission to the choice of its path (follow_packet()) its path is not forgotten: the drop asked
    // for meanwhile waits in m_drop_after. A packet that fails the connection leaves both: a closing one moves no path.
    bool m_deciding = false;
    usize m_drop_after = kQuicNoPath;
    usize m_send_slot = 0U;    // the path slot of the datagram being written, then of the last one
    usize m_send_path = 0U;    // the 4-tuple of the datagram being written, then of the last one, in send_slot()'s
    usize m_ack_slot = kQuicNoPath; // the slot carrying the PATH_ACKs (choose_ack_slot())
    u8 m_beyond_ping = 0U; // a bit per slot whose owed acknowledgement covers an ack-eliciting frame other than PING
    // The path datagrams move to once validated (section 9.6.2): a client's to the preferred address, a server's
    // where its client's highest-numbered non-probing packet reached the preferred socket. kQuicNoPath for none.
    usize m_deferred_move = kQuicNoPath;
    // Validations of addresses not validated hold one of these turns each until their deadline, however they end
    // (RFC 10069 section 7.2): at most kQuicMaxPaths run at once over every path ID, and a further one waits.
    u64 m_turn_ends_ns[kQuicMaxPaths] = {};
    bool m_on_preferred = false;
    u8 m_challenge[kQuicPathDataBytes] = {};   // the PATH_CHALLENGE data of the packet being written
    u64 m_observation_next = 0U;               // the next OBSERVED_ADDRESS sequence (rising on every path)
    bool m_ping_owed = false;
    // A bit per slot on whose active path a challenge came: that slot's next packet is not probing (section 9.3.3).
    u8 m_answer_owed = 0U;
    bool m_confirmed = false;
    bool m_held_back = false; // the last send() skipped a path whose socket was held back
    bool m_sent_probe = false; // the last send() wrote a path MTU probe
    bool m_peer_greases = false;
    bool m_sent_since_receive = false;

    u64 m_idle_ns = 0U; // the negotiated idle timeout, 0 for none
    u64 m_idle_deadline_ns = kNeverNs;
    u64 m_close_deadline_ns = kNeverNs;
    u64 m_previous_key_ns = kNeverNs; // when the previous 1-RTT receive key goes
    u64 m_close_owed_after = 1U;      // datagrams received in Closing before the close goes again
    u64 m_close_received = 0U;
    bool m_close_owed = false;
    crypto::QuicLevel m_close_level = crypto::QuicLevel::Initial; // the highest level the close is sent at
    QuicCloseInfo m_close;
    u8 m_reason[kQuicMaxReasonBytes] = {};
    usize m_reason_bytes = 0U;

    QuicConnectionCounters m_counters;
};
#if CRD_COMPILER_MSVC
#pragma warning(pop)
#endif

} // namespace crd::net
