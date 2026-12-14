#pragma once
// crd-net -- what one QUIC path controls of its sending (NET-PATH; contract:
// docs/design/network-foundation.md#multipath).
//
// QuicPathControl is the sending state RFC 10069 section 5 keeps per path, one for each path slot (S78):
//   congestion  the controller (congestion.hpp) with its delivery rate sampler and pacer: the window, the pacing
//               rate and when the next datagram may go (RFC 9002 section 7; S66).
//   ECN         validation and the codepoint (quic_ecn.hpp; S67): a path that fails it is no longer marked, and its
//               controller hears once that the path carries no ECN.
//   path MTU    the search (quic_pmtu.hpp; S68): the controller's datagram size follows what it finds.
//   handover    the link's schedule and its learner (handover.hpp; S76): a covered packet's loss is no congestion
//               signal, no PMTU probe leaves while one is covered, and a learner keeps seeing every loss and sample.
// The recovery's events reach the control of the slot their packet was sent on (QuicSentPacket::path), so one path's
// losses, marks, black holes and handovers never reach another path's controller, sampler or search.
//
//   paths       built for a validated path (its 4-tuple, path()); a move to another address starts it over and the
//               schedule, which was the old link's, ends, while a new port alone keeps it (RFC 9000 section 9.4).
//   ownership   the controller is built in the control's storage and reads its sampler, so a control is never copied
//               or moved; slot 0's lives in the connection, the others are allocated with their slot.
//   allocation  reserve() takes what is built, sized to it: the controller's storage (congestion_bytes(), so a CUBIC
//               or BBR path holds about a quarter of the slot GCC needs) and a learner only for a path that learns,
//               kept until the control ends. start() and restart() allocate nothing; set_congestion() to a larger
//               controller and set_handover_learning() on a control without a learner take storage themselves.
//   threads     a connection's, on its loop's thread.
//   time        the caller's clock, in nanoseconds.

#include <crd/core/types.hpp>
#include <crd/net/congestion.hpp>
#include <crd/net/delivery_rate.hpp>
#include <crd/net/ecn.hpp>
#include <crd/net/handover.hpp>
#include <crd/net/quic_ecn.hpp>
#include <crd/net/quic_path.hpp>
#include <crd/net/quic_pmtu.hpp>
#include <crd/net/quic_recovery.hpp>

namespace crd::hesap::net
{
class HandoverPhaseLearner;
} // namespace crd::hesap::net

namespace crd::memory
{
class IAllocator;
} // namespace crd::memory

namespace crd::net
{
// What a path starts from: the connection's configuration (QuicConnectionConfig names each field), which the caller
// checked (congestion_policy_valid, the sizes, at most one of the schedule and the learning).
struct QuicPathControlConfig
{
    CongestionPolicy congestion;
    u32 base_datagram_bytes = kQuicPmtuFloor;
    u32 max_datagram_bytes = kQuicDefaultMaxDatagram;
    bool path_mtu_discovery = true;
    bool ecn = true;
    HandoverSchedule handover;
    HandoverLearning handover_learning;
};

// The sizes a path starts with: what it is known to carry, the most it may carry and whether it searches between.
struct QuicPathSizes
{
    u32 base_datagram_bytes = kQuicPmtuFloor;
    u32 max_datagram_bytes = kQuicDefaultMaxDatagram;
    bool path_mtu_discovery = true;
};

// What a path's socket allows of the sizes the connection would take on it (QuicHost: a relayed socket's datagrams
// carry ChannelData's header to their TURN server and keep their base unless that server took DONT-FRAGMENT, S92),
// asked as each path starts, so a move between a direct and a relayed socket takes the sizes of the socket it moves
// to. Called on the connection's thread.
class QuicPathLimits
{
public:
    virtual ~QuicPathLimits() = default;
    // The sizes `path` starts with, from `own`, those the connection takes on a path of its peer's family: never
    // larger, the base never above the most, the most never under kQuicMinInitialDatagram.
    [[nodiscard]] virtual QuicPathSizes limit(const QuicPath& path, const QuicPathSizes& own) const noexcept = 0;

protected:
    QuicPathLimits() = default;
    QuicPathLimits(const QuicPathLimits&) = default;
    QuicPathLimits(QuicPathLimits&&) noexcept = default;
    QuicPathLimits& operator=(const QuicPathLimits&) = default;
    QuicPathLimits& operator=(QuicPathLimits&&) noexcept = default;
};

// What an event did that the connection counts (QuicConnectionCounters).
struct QuicPathSignals
{
    bool handover_loss = false; // a loss a scheduled handover may have caused, kept from congestion control
    bool handover_lock = false; // the learner put a schedule in force where none was
    bool ecn_signal = false;    // a rise of the peer's CE counts taken as congestion
};

static_assert(kCongestionCouplingMembers >= kQuicMaxPaths, "a coupling holds one controller of every path slot");

class QuicPathControl
{
public:
    QuicPathControl() noexcept;
    ~QuicPathControl() noexcept;
    QuicPathControl(const QuicPathControl&) = delete;
    QuicPathControl& operator=(const QuicPathControl&) = delete;
    QuicPathControl(QuicPathControl&&) = delete;
    QuicPathControl& operator=(QuicPathControl&&) = delete;

    // Makes start() with `policy` and `learning`, and set_congestion() with `policy`, allocate nothing: takes the
    // controller's storage when the control holds less than congestion_bytes(policy) (a started control's new
    // storage waits beside its controller for set_congestion(), or unreserve()), and a learner when `learning` learns
    // and the control holds none. False on a refusal (what it took before that stays) or a policy
    // congestion_policy_valid() refuses. Every call names the allocator of the first.
    [[nodiscard]] bool reserve(memory::IAllocator& allocator, const CongestionPolicy& policy,
                               const HandoverLearning& learning) noexcept;
    // Gives back storage reserve() took for a started control that no set_congestion() used.
    void unreserve() noexcept;
    // The blocks the control has taken from its allocator.
    [[nodiscard]] u32 allocations() const noexcept { return m_allocations; }
    // The bytes it holds: its controller's storage, any waiting for set_congestion() and its learner.
    [[nodiscard]] usize held_bytes() const noexcept;

    // Builds the path's state for `path` from `config`, discarding any it held: false, building nothing, for a
    // policy or a size make_congestion() refuses, or storage reserve() did not take for `config`. `entropy` seeds the
    // controller's randomised probing. A coupled
    // policy's controllers join `coupling` when given: the connection's, which outlives the control and which at most
    // kQuicMaxPaths controls share, so a join never finds it full.
    [[nodiscard]] bool start(const QuicPathControlConfig& config, const QuicPath& path, u64 entropy,
                             CongestionCoupling* coupling = nullptr) noexcept;
    [[nodiscard]] bool started() const noexcept { return m_controller != nullptr; }
    // The path sends no more (its path ID abandoned): the controller ends, leaving its coupling, and nothing but
    // start() may be called until it starts again.
    void stop() noexcept;

    // The 4-tuple the state was built on. bind() names another and keeps the state: a peer port not yet known, or a
    // NAT rebinding (only the port changed, RFC 9000 section 9.4).
    [[nodiscard]] const QuicPath& path() const noexcept { return m_path; }
    void bind(const QuicPath& path) noexcept { m_path = path; }
    // A validated move to another address: every part starts over (the search with `sizes`, the peer's ceiling
    // kept), learning starts again and the schedule, which was the old link's, ends.
    void restart(const QuicPath& path, const QuicPathSizes& sizes, u64 entropy) noexcept;
    // Recovery started over (a Retry, RFC 9002 section 6.3): congestion control, the sampler and the pacer too.
    void reset(u64 now_ns) noexcept;

    [[nodiscard]] const CongestionController& congestion() const noexcept { return *m_controller; }
    [[nodiscard]] const DeliveryRateSampler& delivery() const noexcept { return m_delivery; }
    [[nodiscard]] const QuicEcnValidator& ecn() const noexcept { return m_ecn; }
    [[nodiscard]] const QuicPathMtu& path_mtu() const noexcept { return m_pmtu; }
    // What datagrams on the path take now, which the controller was told.
    [[nodiscard]] u32 datagram_bytes() const noexcept { return m_datagram_bytes; }

    // Replaces the policy live: the new controller starts from the current window, slow start threshold and recovery
    // period, and ECN validation takes its codepoint. A larger controller takes new storage (reserve()'s when it
    // waits) and the old storage goes back. False, changing nothing, for one congestion_policy_valid() refuses or
    // storage the allocator refused.
    [[nodiscard]] bool set_congestion(const CongestionPolicy& policy, u64 entropy) noexcept;
    // The peer's max_udp_payload_size, capped: the search's ceiling, kept across a move.
    void limit(u32 ceiling) noexcept;

    // The schedule in force, authored or learned; set_handover() ends learning and set_handover_learning() clears
    // the schedule, taking a learner the first time one learns. False, changing nothing, for one
    // handover_schedule_valid() or handover_learning_valid() refuses, or a learner the allocator refused.
    [[nodiscard]] bool set_handover(const HandoverSchedule& schedule) noexcept;
    [[nodiscard]] bool set_handover_learning(const HandoverLearning& learning) noexcept;
    [[nodiscard]] const HandoverSchedule& handover() const noexcept { return m_handover; }
    [[nodiscard]] const HandoverLearning& handover_learning() const noexcept { return m_learning; }
    [[nodiscard]] bool covered(u64 now_ns) const noexcept { return handover_covers(m_handover, now_ns); }

    // Sending. The codepoint the next datagram is marked with (RFC 9000 section 13.4.2), `testing_ns` the recovery's
    // persistent congestion period.
    [[nodiscard]] Ecn marking(u64 now_ns, u64 testing_ns) noexcept;
    // When the pacer lets a packet go at the controller's rate for `rtt`.
    [[nodiscard]] u64 release_ns(u64 now_ns, const QuicRtt& rtt) const noexcept;
    // The pacer's burst: the controller's, under a policy of version 8 or later at most half the flight that last ran
    // out of data or any larger one since (congestion_flight_burst), except on a host whose turn, at the last ACK
    // frame's end, was half the minimum RTT or more and either coarse (congestion_turn_coarse) or the flight that ran
    // dry was the one before the window or the pacer first held the path since it started or last idled (nothing in
    // flight, nothing acknowledged for a smoothed RTT or a send quantum, the shorter: a handshake's, or the write's
    // before an idle).
    [[nodiscard]] u64 burst(const QuicRtt& rtt) const noexcept;
    // The pacer's timer: the earliest release a held datagram waits for (kNeverNs for none).
    [[nodiscard]] u64 pace_timer_ns() const noexcept { return m_pace_timer_ns; }
    void arm_pace(u64 release_ns) noexcept;
    void disarm_pace() noexcept { m_pace_timer_ns = kNeverNs; }
    // Data waits and `hold` holds it back (RFC 9002 section 7.8).
    void on_limited(CongestionHold hold, u64 now_ns) noexcept
    {
        m_held = m_held || hold != CongestionHold::Storage;
        m_controller->on_limited(hold, now_ns);
    }
    // Nothing waits while the window and the pacer would let it go: rate samples show the application's rate, the
    // controller learns the data ran out (a window that flight uses under half of grows no more for a while), and
    // the flight of `in_flight` bytes bounds the burst.
    void on_app_limited(u64 in_flight) noexcept
    {
        m_delivery.on_app_limited(in_flight);
        m_controller->on_app_limited(in_flight);
        m_dry_flight = in_flight;
        m_dry_held = m_held;
    }
    // The pacer holds data back, yet what is in flight and all that waits, `reach` bytes, is under half the window:
    // without the pacer the flight would still not use the window (RFC 9002 section 7.8), so the controller learns
    // the data ran out. Rate samples stay pacing limited and the burst keeps its bound.
    void on_paced_dry(u64 reach) noexcept { m_controller->on_app_limited(reach); }
    // A packet of `bytes` in flight leaving with `in_flight` bytes in flight after it: its delivery stamp.
    [[nodiscard]] DeliveryStamp stamp(u64 bytes, u64 in_flight, u64 now_ns) noexcept;
    // Bytes of the train a packet in flight leaving at `now_ns` joins (Pacer::train).
    [[nodiscard]] u64 train(u64 now_ns) const noexcept { return m_pacer.train(now_ns); }
    // `packet` left (recovery recorded it): `controlled` when it is in flight on this path, which the controller and
    // the pacer then count, with `in_flight` bytes in flight, `rtt` the path's estimate and `probe_period_ns` its
    // Application probe timeout.
    void on_sent(QuicSpace space, const QuicSentPacket& packet, bool controlled, u64 in_flight, const QuicRtt& rtt,
                 u64 probe_period_ns, u64 now_ns) noexcept;
    // The PMTU probe due now (0 for none; `busy`: data waits) and the one that left.
    [[nodiscard]] u32 probe(u64 now_ns, bool busy) noexcept { return m_pmtu.probe(now_ns, busy); }
    void on_probe_sent(u32 bytes) noexcept { m_pmtu.on_probe_sent(bytes); }
    // An ICMP Packet Too Big quoting a packet of `quoted` bytes sent on this path (RFC 8899 section 4.6).
    void on_too_big(u32 quoted, u32 limit, u64 now_ns) noexcept;

    // The recovery's events of this path's packets (QuicRecoveryEvents, after QuicRecovery::on_path()); `received_ns`
    // is when the peer reports it received the packet (kNeverNs for unknown).
    void on_acked(QuicSpace space, const QuicSentPacket& packet, u64 received_ns, u64 now_ns) noexcept;
    [[nodiscard]] QuicPathSignals on_lost(QuicSpace space, const QuicSentPacket& packet, u64 now_ns) noexcept;
    void on_spurious(QuicSpace space, const QuicSentPacket& packet, u64 lost_ns, u64 now_ns) noexcept;
    void on_discarded(const QuicSentPacket& packet) noexcept { m_ecn.on_gone(packet.ecn); }
    // An ACK frame of this path: on_ack_begin() before the recovery reads it, on_ack_end() after, with its outcome,
    // the path's estimate and bytes in flight, which ends with end_detection().
    void on_ack_begin() noexcept { m_delivery.on_ack_begin(); }
    [[nodiscard]] QuicPathSignals on_ack_end(QuicSpace space, const QuicAck& ack, const QuicAckOutcome& outcome,
                                             const QuicRtt& rtt, u64 in_flight, u64 now_ns) noexcept;
    // A loss detection of this path (an ACK frame's or a timeout's) declared `lost`, with the path's estimate:
    // persistent congestion reaches the controller, then black hole detection runs and the size found reaches the
    // controller.
    void end_detection(const QuicLoss& lost, const QuicRtt& rtt, u64 now_ns) noexcept;

private:
    // burst() from the controller's `controller` bytes.
    [[nodiscard]] u64 flight_burst(u64 controller) const noexcept;
    // Storage of `bytes` for a controller: null on a refusal.
    [[nodiscard]] u8* take_storage(usize bytes) noexcept;
    void free_storage(u8*& storage, usize& bytes) noexcept;
    [[nodiscard]] Ecn codepoint() const noexcept;
    void build(u64 entropy) noexcept;
    void follow_ecn() noexcept;
    // Puts the learner's estimate in force when it changed: true when it locked where no schedule was.
    [[nodiscard]] bool follow_learner() noexcept;
    void apply_size() noexcept;

    QuicPathControlConfig m_config;
    QuicPath m_path;
    memory::IAllocator* m_allocator = nullptr;    // reserve()'s
    CongestionController* m_controller = nullptr; // built in m_storage
    u8* m_storage = nullptr;
    usize m_storage_bytes = 0U;
    u8* m_spare = nullptr; // reserve()'s for a started control, until set_congestion() or unreserve()
    usize m_spare_bytes = 0U;
    u32 m_allocations = 0U;
    CongestionCoupling* m_coupling = nullptr;
    DeliveryRateSampler m_delivery; // every controller's delivery rate samples, stamped on each packet in flight
    Pacer m_pacer;
    u64 m_pace_timer_ns = kNeverNs;
    u64 m_dry_flight = ~u64{0}; // the flight that last ran out of data, raised by larger ones since; none before
    u64 m_acked_ns = kNeverNs;  // when a packet in flight was last acknowledged
    bool m_held = false;        // the window or the pacer held this path's sending since it started, reset or idled
    bool m_dry_held = false;    // m_dry_flight ran out of data after such a hold, not before (a handshake's)
    bool m_turn_half = false;   // a host turn of half the minimum RTT or more, read at each ACK frame's end
    bool m_turn_coarse = false; // and that turn coarse (congestion_turn_coarse)
    QuicEcnValidator m_ecn;
    QuicPathMtu m_pmtu;
    u32 m_ceiling = 0U; // the peer's, 0 until known
    u32 m_datagram_bytes = kQuicPmtuFloor;
    bool m_ecn_unavailable = false; // the controller heard that the path carries no ECN
    HandoverSchedule m_handover;
    HandoverLearning m_learning;
    hesap::net::HandoverPhaseLearner* m_learner = nullptr; // crd-hesap-net's (handover_phase.hpp); kept once taken
    u32 m_learner_revision = 0U; // the learner's estimate in force
};
} // namespace crd::net
