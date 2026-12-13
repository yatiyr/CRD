// crd-net -- what one QUIC path controls of its sending (NET-PATH; contract:
// docs/design/network-foundation.md#multipath).
#include <crd/hesap/net/handover_phase.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/memory/construct.hpp>
#include <crd/net/quic_path_control.hpp>

namespace crd::net
{
namespace
{
using HandoverLearner = hesap::net::HandoverPhaseLearner;

// Starts `learner` on `learning` (handover_learning_valid, so it takes it), or stops it for none.
void learn(HandoverLearner& learner, const HandoverLearning& learning) noexcept
{
    if (learning.period_ns == 0U || !learner.start(learning.period_ns))
    {
        learner.stop();
    }
}

[[nodiscard]] CongestionPacket congestion_packet(QuicSpace space, const QuicSentPacket& packet,
                                                 u64 received_ns = kNeverNs) noexcept
{
    CongestionPacket out;
    out.bytes = packet.bytes;
    out.number = packet.number;
    out.sent_ns = packet.sent_ns;
    out.train = packet.train;
    out.received_ns = received_ns;
    out.space = space;
    out.delivery = packet.delivery;
    return out;
}

// The sampler's order of packets that left at one time: a coalesced datagram's later packet is in a later space.
[[nodiscard]] constexpr u64 delivery_order(QuicSpace space, u64 number) noexcept
{
    return (u64{quic_space_index(space)} << 62U) | number;
}
} // namespace

QuicPathControl::QuicPathControl() noexcept = default;

QuicPathControl::~QuicPathControl() noexcept
{
    stop();
    free_storage(m_storage, m_storage_bytes);
    unreserve();
    if (m_learner != nullptr)
    {
        memory::destroy_array(*m_allocator, m_learner, 1U);
    }
}

u8* QuicPathControl::take_storage(usize bytes) noexcept
{
    u8* const storage = static_cast<u8*>(m_allocator->try_allocate(bytes, kCongestionAlign));
    m_allocations += (storage != nullptr) ? 1U : 0U;
    return storage;
}

void QuicPathControl::free_storage(u8*& storage, usize& bytes) noexcept
{
    if (storage != nullptr)
    {
        m_allocator->deallocate(storage);
    }
    storage = nullptr;
    bytes = 0U;
}

bool QuicPathControl::reserve(memory::IAllocator& allocator, const CongestionPolicy& policy,
                              const HandoverLearning& learning) noexcept
{
    const usize bytes = congestion_bytes(policy);
    if (bytes == 0U)
    {
        return false;
    }
    m_allocator = &allocator;
    if (m_storage_bytes < bytes && m_controller == nullptr)
    {
        u8* const storage = take_storage(bytes);
        if (storage == nullptr)
        {
            return false;
        }
        free_storage(m_storage, m_storage_bytes);
        m_storage = storage;
        m_storage_bytes = bytes;
    }
    else if (m_storage_bytes < bytes && m_spare_bytes < bytes)
    {
        u8* const spare = take_storage(bytes);
        if (spare == nullptr)
        {
            return false;
        }
        unreserve();
        m_spare = spare;
        m_spare_bytes = bytes;
    }
    if (learning.period_ns != 0U && m_learner == nullptr)
    {
        m_learner = memory::try_construct_array<HandoverLearner>(allocator, 1U);
        m_allocations += (m_learner != nullptr) ? 1U : 0U;
        return m_learner != nullptr;
    }
    return true;
}

void QuicPathControl::unreserve() noexcept
{
    free_storage(m_spare, m_spare_bytes);
}

usize QuicPathControl::held_bytes() const noexcept
{
    return m_storage_bytes + m_spare_bytes + ((m_learner != nullptr) ? sizeof(HandoverLearner) : 0U);
}

bool QuicPathControl::start(const QuicPathControlConfig& config, const QuicPath& path, u64 entropy,
                            CongestionCoupling* coupling) noexcept
{
    if (!congestion_policy_valid(config.congestion) || config.max_datagram_bytes < kQuicMinInitialDatagram ||
        config.base_datagram_bytes < kQuicPmtuFloor || config.base_datagram_bytes > config.max_datagram_bytes ||
        m_storage_bytes < congestion_bytes(config.congestion) ||
        (config.handover_learning.period_ns != 0U && m_learner == nullptr))
    {
        return false;
    }
    m_config = config;
    m_coupling = coupling;
    m_path = path;
    m_ceiling = 0U;
    m_handover = config.handover;
    m_learning = config.handover_learning;
    if (m_learner != nullptr)
    {
        learn(*m_learner, m_learning);
        m_learner_revision = m_learner->revision();
    }
    m_pmtu.start(config.base_datagram_bytes, config.max_datagram_bytes, config.path_mtu_discovery);
    m_datagram_bytes = m_pmtu.size();
    m_ecn.start(codepoint());
    build(entropy);
    return true;
}

Ecn QuicPathControl::codepoint() const noexcept
{
    return m_config.ecn ? congestion_codepoint(m_config.congestion) : Ecn::NotEct;
}

void QuicPathControl::stop() noexcept
{
    if (m_controller != nullptr)
    {
        m_controller->~CongestionController();
        m_controller = nullptr;
    }
    m_pace_timer_ns = kNeverNs;
}

void QuicPathControl::build(u64 entropy) noexcept
{
    if (m_controller != nullptr)
    {
        m_controller->~CongestionController();
    }
    m_delivery.reset();
    m_pacer = Pacer{};
    m_pace_timer_ns = kNeverNs;
    m_dry_flight = ~u64{0};
    m_acked_ns = kNeverNs;
    m_held = false;
    m_dry_held = false;
    m_turn_half = false;
    m_turn_coarse = false;
    // The policy and the size were checked (start).
    m_controller = make_congestion(m_config.congestion, m_datagram_bytes, nullptr,
                                   cont::Span<u8>(m_storage, m_storage_bytes), m_delivery, entropy, m_coupling);
    m_ecn_unavailable = false;
    follow_ecn();
}

void QuicPathControl::restart(const QuicPath& path, const QuicPathSizes& sizes, u64 entropy) noexcept
{
    m_path = path;
    m_handover = HandoverSchedule{}; // the schedule was the old link's, and so was what the learner learned
    if (m_learner != nullptr && m_learner->learning())
    {
        m_learner->restart();
        m_learner_revision = m_learner->revision();
    }
    m_config.max_datagram_bytes = sizes.max_datagram_bytes;
    m_config.path_mtu_discovery = sizes.path_mtu_discovery;
    const u32 base =
        (sizes.base_datagram_bytes < sizes.max_datagram_bytes) ? sizes.base_datagram_bytes : sizes.max_datagram_bytes;
    m_pmtu.start(base, m_config.max_datagram_bytes, m_config.path_mtu_discovery);
    if (m_ceiling != 0U)
    {
        m_pmtu.limit(m_ceiling);
    }
    m_datagram_bytes = m_pmtu.size();
    m_ecn.restart(codepoint());
    build(entropy);
}

void QuicPathControl::reset(u64 now_ns) noexcept
{
    m_delivery.reset();
    m_controller->reset(now_ns); // RFC 9002 section 6.3: congestion control starts over with recovery
    m_pacer = Pacer{};
    m_dry_flight = ~u64{0};
    m_acked_ns = kNeverNs;
    m_held = false;
    m_dry_held = false;
    m_turn_half = false;
    m_turn_coarse = false;
}

bool QuicPathControl::set_congestion(const CongestionPolicy& policy, u64 entropy) noexcept
{
    if (!reserve(*m_allocator, policy, HandoverLearning{}))
    {
        return false;
    }
    const CongestionState held = m_controller->state();
    m_controller->~CongestionController(); // first: it leaves the coupling the new one joins
    if (m_storage_bytes < congestion_bytes(policy))
    {
        free_storage(m_storage, m_storage_bytes);
        m_storage = m_spare;
        m_storage_bytes = m_spare_bytes;
        m_spare = nullptr;
        m_spare_bytes = 0U;
    }
    unreserve();
    m_controller = make_congestion(policy, m_datagram_bytes, &held, cont::Span<u8>(m_storage, m_storage_bytes),
                                   m_delivery, entropy, m_coupling);
    m_config.congestion = policy;
    m_ecn.set_codepoint(congestion_codepoint(policy));
    m_ecn_unavailable = false;
    follow_ecn();
    return true;
}

void QuicPathControl::limit(u32 ceiling) noexcept
{
    m_ceiling = ceiling;
    m_pmtu.limit(ceiling);
    apply_size();
}

bool QuicPathControl::set_handover(const HandoverSchedule& schedule) noexcept
{
    if (!handover_schedule_valid(schedule))
    {
        return false;
    }
    m_handover = schedule;
    m_learning = HandoverLearning{}; // an authored schedule ends learning
    if (m_learner != nullptr)
    {
        m_learner->stop();
        m_learner_revision = m_learner->revision();
    }
    return true;
}

bool QuicPathControl::set_handover_learning(const HandoverLearning& learning) noexcept
{
    if (!handover_learning_valid(learning) || m_allocator == nullptr ||
        !reserve(*m_allocator, m_config.congestion, learning))
    {
        return false;
    }
    m_learning = learning;
    m_handover = HandoverSchedule{};
    if (m_learner != nullptr)
    {
        learn(*m_learner, learning);
        m_learner_revision = m_learner->revision();
    }
    return true;
}

bool QuicPathControl::follow_learner() noexcept
{
    if (m_learner == nullptr || !m_learner->learning() || m_learner->revision() == m_learner_revision)
    {
        return false;
    }
    m_learner_revision = m_learner->revision();
    const hesap::net::HandoverPhase& phase = m_learner->phase();
    HandoverSchedule schedule;
    if (phase.locked)
    {
        schedule = HandoverSchedule{m_learning.period_ns, phase.phase_ns, m_learning.before_ns, m_learning.after_ns};
    }
    const bool locked = phase.locked && m_handover.period_ns == 0U;
    m_handover = schedule;
    return locked;
}

Ecn QuicPathControl::marking(u64 now_ns, u64 testing_ns) noexcept
{
    const Ecn marking = m_ecn.marking(now_ns, testing_ns);
    follow_ecn();
    return marking;
}

u64 QuicPathControl::release_ns(u64 now_ns, const QuicRtt& rtt) const noexcept
{
    const CongestionPace pace = m_controller->pace(rtt);
    return m_pacer.release_ns(now_ns, pace.rate, flight_burst(pace.burst), pace.quantum);
}

u64 QuicPathControl::burst(const QuicRtt& rtt) const noexcept
{
    return flight_burst(m_controller->burst(rtt));
}

u64 QuicPathControl::flight_burst(u64 controller) const noexcept
{
    if (m_config.congestion.version < 8U || (m_turn_half && (m_turn_coarse || !m_dry_held)))
    {
        return controller;
    }
    return congestion_flight_burst(controller, congestion_initial_window(m_config.congestion, m_datagram_bytes),
                                   m_dry_flight);
}

void QuicPathControl::arm_pace(u64 release_ns) noexcept
{
    m_pace_timer_ns = (release_ns < m_pace_timer_ns) ? release_ns : m_pace_timer_ns;
}

DeliveryStamp QuicPathControl::stamp(u64 bytes, u64 in_flight, u64 now_ns) noexcept
{
    return m_delivery.on_sent(bytes, in_flight, now_ns);
}

void QuicPathControl::on_sent(QuicSpace space, const QuicSentPacket& packet, bool controlled, u64 in_flight,
                              const QuicRtt& rtt, u64 probe_period_ns, u64 now_ns) noexcept
{
    m_ecn.on_sent(space, packet.ecn, now_ns);
    if (space == QuicSpace::Application && packet.ack_eliciting && !packet.path_probe && !packet.off_path)
    {
        m_pmtu.on_sent(packet.bytes, now_ns, probe_period_ns);
    }
    if (controlled)
    {
        m_controller->on_sent(congestion_packet(space, packet), in_flight, now_ns);
        m_dry_flight = (in_flight > m_dry_flight) ? in_flight : m_dry_flight;
        // A flight after idle (from nothing in flight, nothing acknowledged for a smoothed RTT, or a send quantum on a
        // longer path) is a new one: what held the flight before says nothing of its data, as a handshake's says
        // nothing of the first data's. A host turning every 50 us over 40 us idled 400 us between two writes, under a
        // quantum, and its second write met the first one's dry tail (285 MB/s of 10 Gbit/s); on the loopback board's
        // fixed 64 KiB windows, whose flights credit drains and refills within a round trip, the round trip's idle
        // lifts the bound twice a GiB, the quantum's never.
        const u64 idle_ns = (rtt.smoothed_ns < kCongestionSendQuantumNs) ? rtt.smoothed_ns : kCongestionSendQuantumNs;
        if (in_flight <= packet.bytes && (m_acked_ns == kNeverNs || now_ns - m_acked_ns >= idle_ns))
        {
            m_held = false;
            m_dry_held = false;
        }
        const CongestionPace pace = m_controller->pace(rtt);
        m_pacer.on_sent(packet.bytes, now_ns, pace.rate, flight_burst(pace.burst));
    }
}

void QuicPathControl::on_too_big(u32 quoted, u32 limit, u64 now_ns) noexcept
{
    static_cast<void>(m_pmtu.on_too_big(quoted, limit, now_ns));
    apply_size();
}

void QuicPathControl::on_acked(QuicSpace space, const QuicSentPacket& packet, u64 received_ns, u64 now_ns) noexcept
{
    if (packet.path_probe)
    {
        m_pmtu.on_probe_acked(packet.bytes, now_ns);
    }
    else if (space == QuicSpace::Application)
    {
        m_pmtu.on_acked(packet.sent_ns, packet.bytes);
    }
    if (packet.in_flight)
    {
        // A packet a scheduled handover may have delayed carries no queue's delay, nor the bottleneck's spacing.
        const u64 received = (space == QuicSpace::Application && !packet.handover) ? received_ns : kNeverNs;
        m_delivery.on_acked(packet.delivery, packet.bytes, packet.sent_ns, delivery_order(space, packet.number), now_ns,
                            received);
        m_controller->on_acked(congestion_packet(space, packet, received), now_ns);
        m_acked_ns = now_ns;
    }
}

QuicPathSignals QuicPathControl::on_lost(QuicSpace space, const QuicSentPacket& packet, u64 now_ns) noexcept
{
    QuicPathSignals signals;
    m_ecn.on_gone(packet.ecn);
    if (packet.path_probe)
    {
        // RFC 9000 section 14.4: a lost probe is no congestion signal.
        m_pmtu.on_probe_lost(packet.bytes, now_ns);
        return signals;
    }
    if (packet.in_flight)
    {
        // Covered or not: a learned schedule must keep seeing what the handovers do.
        if (m_learner != nullptr)
        {
            m_learner->on_loss(packet.sent_ns);
            signals.handover_lock = follow_learner();
        }
    }
    if (packet.handover)
    {
        // Lost where a scheduled handover may have taken it: no congestion, and no black hole (StarQUIC section 3.2).
        signals.handover_loss = true;
        return signals;
    }
    if (space == QuicSpace::Application)
    {
        m_pmtu.on_lost(packet.sent_ns, packet.bytes);
    }
    if (packet.in_flight)
    {
        m_delivery.on_lost(packet.bytes);
        m_controller->on_lost(congestion_packet(space, packet), now_ns);
    }
    return signals;
}

void QuicPathControl::on_spurious(QuicSpace space, const QuicSentPacket& packet, u64 lost_ns, u64 now_ns) noexcept
{
    if (packet.in_flight)
    {
        // Its data was delivered after all (draft-ietf-ccwg-bbr-07 section 2.2's C.delivered).
        m_delivery.on_acked(packet.delivery, packet.bytes, packet.sent_ns, delivery_order(space, packet.number),
                            now_ns);
    }
    if (packet.path_probe)
    {
        // Its loss reduced nothing; its arrival proves its size.
        m_pmtu.on_probe_acked(packet.bytes, now_ns);
        return;
    }
    if (space == QuicSpace::Application)
    {
        m_pmtu.on_acked(packet.sent_ns, packet.bytes); // a large packet arrived: no black hole behind it
    }
    // A handover's loss reduced nothing, so its arrival undoes nothing.
    if (packet.in_flight && !packet.handover)
    {
        m_controller->on_spurious(congestion_packet(space, packet), lost_ns, now_ns);
    }
}

QuicPathSignals QuicPathControl::on_ack_end(QuicSpace space, const QuicAck& ack, const QuicAckOutcome& outcome,
                                            const QuicRtt& rtt, u64 in_flight, u64 now_ns) noexcept
{
    QuicPathSignals signals;
    m_delivery.on_ack_end(rtt.min_ns);
    const u64 ce = m_ecn.on_ack(space, ack, outcome);
    const u64 marked = outcome.ect0_packets + outcome.ect1_packets;
    if (m_ecn.state() == QuicEcnState::Capable && (marked != 0U || ce != 0U))
    {
        // RFC 9002 appendix B.7: before the frame's growth, so its packets grow nothing of the period.
        m_controller->on_ecn(marked, ce, outcome.newest_sent_ns, now_ns);
    }
    signals.ecn_signal = ce != 0U;
    follow_ecn();
    if (outcome.rtt_sampled)
    {
        // The sample is the newest packet's: the learner keys it by that packet's send time.
        if (m_learner != nullptr)
        {
            m_learner->on_rtt(outcome.newest_sent_ns, rtt.adjusted_ns);
            signals.handover_lock = follow_learner();
        }
    }
    // An RTT a scheduled handover may have lengthened is the estimate's, never a delay signal.
    m_controller->on_ack_end(rtt, outcome.rtt_sampled && !outcome.rtt_handover, in_flight, now_ns);
    // A host polled once a turn reads each burst's acknowledgements a whole number of turns after it, and two turns (a
    // turn of half the minimum RTT or more) make a round of two bursts: half its flight is one, and a flight-burst
    // bound kept from a flight that ran dry never rises (60 Hz over 2 ms sent the initial window a frame, 7% of
    // 100 Mbit/s; 500 us over 100 us 23% of 1 Gbit/s). The bursts the bound keeps apart are a turn apart already. A
    // host turning finer than a send quantum keeps the bound once a flight the window or the pacer held ran dry: the
    // loopback board's ends wake on each other's datagrams, and a fixed 64 KiB window sent whole was read in one wake
    // and acknowledged once (505 against 693 MiB a wall second). A third of the minimum RTT took a 1 ms host's bound
    // off a path its window fits, which then lost packets. From version 11 a turn is coarse as the controller's burst
    // reads it (congestion_turn_coarse): a 500 us host over 100 us whose recovery left a dry flight of two 41 KB bursts
    // kept that bound, 82 MB/s of 1 Gbit/s, once its controller burst a turn's bytes (2026-12-04).
    const u64 turn_ns = m_controller->state().host_turn_ns;
    m_turn_half = turn_ns != 0U && 2U * turn_ns >= rtt.min_ns;
    m_turn_coarse =
        congestion_turn_coarse(m_config.congestion, turn_ns, m_controller->pacing_rate(rtt), m_datagram_bytes);
    end_detection(outcome.lost, rtt, now_ns);
    return signals;
}

void QuicPathControl::end_detection(const QuicLoss& lost, const QuicRtt& rtt, u64 now_ns) noexcept
{
    if (lost.persistent_congestion)
    {
        m_controller->on_persistent_congestion(now_ns);
    }
    const u64 round_trip = (rtt.latest_ns > rtt.smoothed_ns) ? rtt.latest_ns : rtt.smoothed_ns;
    static_cast<void>(m_pmtu.end_detection(now_ns, round_trip));
    apply_size();
}

void QuicPathControl::follow_ecn() noexcept
{
    const QuicEcnState state = m_ecn.state();
    if (!m_ecn_unavailable && (state == QuicEcnState::Off || state == QuicEcnState::Failed))
    {
        m_ecn_unavailable = true;
        m_controller->on_ecn_unavailable();
    }
}

void QuicPathControl::apply_size() noexcept
{
    const u32 bytes = m_pmtu.size();
    if (bytes == m_datagram_bytes)
    {
        return;
    }
    m_datagram_bytes = bytes;
    m_controller->set_max_datagram(bytes);
}
} // namespace crd::net
