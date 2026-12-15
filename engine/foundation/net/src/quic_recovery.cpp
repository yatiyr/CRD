// crd-net -- QUIC acknowledgements and loss recovery (4.2a; contract: docs/design/network-foundation.md#quic-recovery).
#include <crd/net/quic_recovery.hpp>

#include <crd/core/wide_multiply.hpp>

namespace crd::net
{
void QuicRecoveryEvents::on_spurious(QuicSpace /*space*/, const QuicSentPacket& /*packet*/, u64 /*lost_ns*/) noexcept
{
}

namespace
{
// QuicSentEntry::state.
constexpr u8 kOutstanding  = 1U;
constexpr u8 kAckedPending = 2U; // acknowledged by the ACK frame being processed, its event not yet sent
constexpr u8 kAcked        = 3U;
constexpr u8 kLost         = 4U; // by the packet threshold alone
constexpr u8 kLostByTime   = 5U; // the time threshold held too

constexpr u64 kMaxU64 = ~u64{0};
// An RTT or ACK delay past 2^60 ns (36 years) counts as that, so the estimator's sums cannot wrap.
constexpr u64 kMaxRttNs = u64{1} << 60U;
constexpr u64 kNanosPerMicro = 1000U;

[[nodiscard]] constexpr u64 min_u64(u64 a, u64 b) noexcept
{
    return (a < b) ? a : b;
}

[[nodiscard]] constexpr u64 max_u64(u64 a, u64 b) noexcept
{
    return (a > b) ? a : b;
}

[[nodiscard]] constexpr u64 add_sat(u64 a, u64 b) noexcept
{
    return (a > kMaxU64 - b) ? kMaxU64 : a + b;
}

[[nodiscard]] constexpr u64 shl_sat(u64 value, u64 shift) noexcept
{
    if (value == 0U)
    {
        return 0U;
    }
    return (shift >= 64U || value > (kMaxU64 >> shift)) ? kMaxU64 : value << shift;
}

// a * b, saturated. The divisor is `b`, which most calls pass as a constant, so the overflow test is a compare on every
// compiler: GCC rewrote the other form so too; one that does not divided once a datagram (persistent congestion).
[[nodiscard]] constexpr u64 mul_sat(u64 a, u64 b) noexcept
{
    return (b != 0U && a > kMaxU64 / b) ? kMaxU64 : a * b;
}
static_assert(mul_sat(0U, kMaxU64) == 0U && mul_sat(kMaxU64, 0U) == 0U && mul_sat(kMaxU64, 1U) == kMaxU64);
static_assert(mul_sat(kMaxU64 / 7U, 7U) == kMaxU64 - 1U); // the largest product that fits: exact, not saturated
static_assert(mul_sat(kMaxU64 / 7U + 1U, 7U) == kMaxU64 && mul_sat(7U, kMaxU64 / 7U + 1U) == kMaxU64); // would wrap
static_assert(mul_sat(u64{1} << 32U, u64{1} << 32U) == kMaxU64);

[[nodiscard]] constexpr bool lost(u8 state) noexcept
{
    return state == kLost || state == kLostByTime;
}

[[nodiscard]] constexpr bool settled(u8 state) noexcept
{
    return state == kAcked || lost(state);
}

// An outstanding ACK-only packet whose entry another packet may take: no skipped number before it, whose record the
// entry is (QuicSentEntry::unsent_from).
[[nodiscard]] bool spare_entry(const QuicSentEntry& slot) noexcept
{
    return slot.state == kOutstanding && !slot.packet.ack_eliciting && !slot.packet.in_flight &&
           slot.unsent_from == slot.packet.number;
}

[[nodiscard]] constexpr bool acknowledged(u8 state) noexcept
{
    return state == kAcked || state == kAckedPending;
}

// An entry's acknowledgement settles: from here on the walks jump it (QuicSentEntry::jump).
void settle_acked(QuicSentEntry& slot) noexcept
{
    slot.state = kAcked;
    slot.jump = 1U;
}

[[nodiscard]] constexpr bool after_gap(const QuicSentEntry& slot) noexcept
{
    return slot.unsent_from < slot.packet.number;
}
} // namespace

// ---- Asking for acknowledgements (draft-ietf-quic-ack-frequency-14 sections 8 and 9) ----

QuicAckFrequency quic_ack_request(u64 window_packets, u64 queued_packets, u64 smoothed_rtt_ns, u64 packet_threshold,
                                  u64 min_ack_delay_us) noexcept
{
    u64 packets = 2U;
    while (packets < kQuicAckRequestPackets && packets * 2U <= window_packets / 4U && packets * 2U <= queued_packets)
    {
        packets *= 2U;
    }
    const u64 delay_us = smoothed_rtt_ns / 4U / kNanosPerMicro;
    return QuicAckFrequency{
        .threshold = packets - 1U,
        .max_ack_delay_us = max_u64(min_u64(delay_us, kQuicDefaultMaxAckDelay * 1000U), max_u64(min_ack_delay_us, 1U)),
        .reordering = packet_threshold,
    };
}

u64 quic_queued_packets(u64 window_packets, u64 smoothed_rtt_ns, u64 min_rtt_ns) noexcept
{
    if (min_rtt_ns >= smoothed_rtt_ns)
    {
        return 0U;
    }
    return multiply_divide(window_packets, smoothed_rtt_ns - min_rtt_ns, smoothed_rtt_ns);
}

bool quic_ack_request_changed(const QuicAckFrequency& sent, const QuicAckFrequency& wanted) noexcept
{
    return sent.threshold != wanted.threshold || sent.reordering != wanted.reordering ||
           wanted.max_ack_delay_us * 2U < sent.max_ack_delay_us || wanted.max_ack_delay_us > sent.max_ack_delay_us * 2U;
}

// ---- QuicReceiveTimestampLog ----

void QuicReceiveTimestampLog::configure(u64 per_ack, u64 exponent) noexcept
{
    m_per_ack = static_cast<usize>(min_u64(per_ack, kQuicMaxReceiveTimestamps));
    m_exponent = min_u64(exponent, kQuicMaxReceiveTimestampsExponent);
}

void QuicReceiveTimestampLog::record(QuicReceiveRecords& records, u64 number, u64 received_ns) noexcept
{
    if (m_per_ack == 0U)
    {
        return;
    }
    if (m_basis_ns == kNeverNs)
    {
        m_basis_ns = (received_ns == 0U) ? 0U : received_ns - 1U; // below every time reported (section 6.1)
    }
    records.m_entries[records.m_next] = QuicReceiveRecords::Entry{number, received_ns};
    records.m_next = (records.m_next + 1U == kQuicMaxReceiveTimestamps) ? 0U : records.m_next + 1U;
    records.m_count += (records.m_count < kQuicMaxReceiveTimestamps) ? 1U : 0U;
}

usize QuicReceiveTimestampLog::take(QuicReceiveRecords& records, cont::ConstSpan<QuicAckRange> ranges,
                                    cont::Span<QuicReceiveTimestamp> out) const noexcept
{
    // The records newest first; each is inserted by its time, the later first (section 4.1: times descend), so out
    // holds the latest received times however the packets were processed.
    const usize cap = (m_per_ack < out.size()) ? m_per_ack : out.size();
    usize kept = 0U;
    usize at = records.m_next;
    for (usize left = records.m_count; left > 0U; --left)
    {
        at = (at == 0U) ? kQuicMaxReceiveTimestamps - 1U : at - 1U;
        const QuicReceiveRecords::Entry& entry = records.m_entries[at];
        bool acknowledged = false;
        for (const QuicAckRange& range : ranges)
        {
            acknowledged = acknowledged || (entry.number >= range.smallest && entry.number <= range.largest);
        }
        if (!acknowledged || entry.received_ns <= m_basis_ns)
        {
            continue;
        }
        // Below 2^64 / 1000 microseconds, so never past section 6.1's 2^62 - 1 however it decodes.
        const u64 time = ((entry.received_ns - m_basis_ns) / kNanosPerMicro) >> m_exponent;
        usize slot = kept;
        while (slot > 0U && out[slot - 1U].time < time)
        {
            --slot;
        }
        if (slot >= cap)
        {
            continue; // no later than every time kept, and they fill the frame
        }
        kept += (kept < cap) ? 1U : 0U;
        for (usize move = kept - 1U; move > slot; --move)
        {
            out[move] = out[move - 1U];
        }
        out[slot] = QuicReceiveTimestamp{entry.number, time};
    }
    records.m_count = 0U;
    return kept;
}

// ---- QuicAckTracker ----

void QuicAckTracker::reset(QuicSpace space) noexcept
{
    *this   = QuicAckTracker{};
    m_space = space;
}

bool QuicAckTracker::insert(u64 number) noexcept
{
    usize at = m_count;
    for (usize i = 0U; i < m_count; ++i)
    {
        QuicAckRange& range = m_ranges[i];
        if (number == range.largest + 1U)
        {
            range.largest = number;
            if (i > 0U && m_ranges[i - 1U].smallest == number + 1U)
            {
                m_ranges[i - 1U].smallest = range.smallest;
                for (usize j = i; j + 1U < m_count; ++j)
                {
                    m_ranges[j] = m_ranges[j + 1U];
                }
                --m_count;
            }
            return false;
        }
        if (number + 1U == range.smallest)
        {
            range.smallest = number;
            if (i + 1U < m_count && m_ranges[i + 1U].largest + 1U == number)
            {
                range.smallest = m_ranges[i + 1U].smallest;
                for (usize j = i + 1U; j + 1U < m_count; ++j)
                {
                    m_ranges[j] = m_ranges[j + 1U];
                }
                --m_count;
            }
            return false;
        }
        if (number > range.largest)
        {
            at = i;
            break;
        }
    }
    if (m_count == kQuicAckRanges)
    {
        if (at == m_count)
        {
            m_floor = max_u64(m_floor, number + 1U);
            return false; // older than every range held: left out, as the smallest range is when the ranges are full
        }
        --m_count;
        m_floor = max_u64(m_floor, m_ranges[m_count].largest + 1U);
    }
    for (usize j = m_count; j > at; --j)
    {
        m_ranges[j] = m_ranges[j - 1U];
    }
    m_ranges[at] = QuicAckRange{number, number};
    ++m_count;
    return true;
}

bool QuicAckTracker::on_received(u64 number, bool ack_eliciting, Ecn ecn, u64 received_ns, const QuicAckRule& rule,
                                 bool awaited) noexcept
{
    for (usize i = 0U; i < m_count; ++i)
    {
        if (number >= m_ranges[i].smallest && number <= m_ranges[i].largest)
        {
            return false;
        }
    }
    if (m_count == 0U || number > m_ranges[0].largest)
    {
        m_largest_ns = received_ns;
    }
    const bool opened = insert(number);

    if (ecn != Ecn::NotEct)
    {
        m_ecn_seen = true;
        if (ecn == Ecn::Ect0)
        {
            ++m_ecn.ect0;
        }
        else if (ecn == Ecn::Ect1)
        {
            ++m_ecn.ect1;
        }
        else
        {
            ++m_ecn.ce;
        }
    }
    const bool ce = ecn == Ecn::Ce;
    const bool ce_began = ce && !m_previous_ce;
    m_previous_ce = ce;
    if (!ack_eliciting)
    {
        return true;
    }

    // RFC 9000 acknowledges every CE mark at once; past a threshold of 1 only a run's first (section 6.3).
    bool immediate = m_space != QuicSpace::Application || (ce && (rule.threshold <= 1U || ce_began));
    m_awaited_unreported = m_awaited_unreported || awaited;
    bool reordered = m_largest_eliciting != kQuicNoPacket && number < m_largest_eliciting; // out of order
    if (!reordered)
    {
        if (rule.reordering == 1U)
        {
            // A gap between the largest ack-eliciting packet and this one: the range holding it starts above the
            // floor (or it was left out of full ranges).
            const u64 floor = (m_largest_eliciting == kQuicNoPacket) ? 0U : m_largest_eliciting + 1U;
            reordered = true;
            for (usize i = 0U; i < m_count; ++i)
            {
                if (number >= m_ranges[i].smallest && number <= m_ranges[i].largest)
                {
                    reordered = m_ranges[i].smallest > floor;
                    break;
                }
            }
        }
        m_largest_eliciting = number;
    }
    if (rule.reordering != 1U)
    {
        reordered = rule.reordering != 0U && past_reordering(number, rule.reordering);
    }
    ++m_unacked_eliciting;
    const bool idle =
        m_written_ns != kNeverNs && received_ns > m_written_ns && received_ns - m_written_ns > rule.idle_ns;
    // Every packet is acknowledged at least once (section 6): with the ranges full, the next range opened drops the
    // smallest, so one that fills them owes the ACK at once. RFC 9000's rule owes it at once for any new range already.
    const bool full = opened && m_count == kQuicAckRanges;
    immediate = immediate || reordered || idle || full || m_unacked_eliciting > rule.threshold;
    const u64 due = immediate ? received_ns : add_sat(received_ns, rule.max_ack_delay_ns);
    m_deadline_ns = min_u64(m_deadline_ns, due);
    return true;
}

bool QuicAckTracker::past_reordering(u64 number, u64 threshold) const noexcept
{
    // Largest Reported Missing is the last frame's Largest Acknowledged less the threshold: a packet at or below it may
    // be declared lost already, and only a packet missing above it is unreported.
    u64 missing = m_floor;
    if (m_largest_reported != kQuicNoPacket && m_largest_reported >= threshold)
    {
        const u64 reported_missing = m_largest_reported - threshold;
        if (number <= reported_missing)
        {
            return true;
        }
        missing = max_u64(missing, reported_missing + 1U);
    }
    // The smallest unreported missing packet: the first number from there up that no range holds.
    for (usize i = m_count; i > 0U; --i)
    {
        const QuicAckRange& range = m_ranges[i - 1U];
        if (missing < range.smallest)
        {
            break;
        }
        missing = max_u64(missing, range.largest + 1U);
    }
    return missing < m_largest_eliciting && m_largest_eliciting - missing >= threshold;
}

void QuicAckTracker::expedite(u64 now_ns) noexcept
{
    if (m_unacked_eliciting != 0U)
    {
        m_deadline_ns = min_u64(m_deadline_ns, now_ns);
    }
}

QuicAckWrite QuicAckTracker::write(cont::Span<u8> out, u64 now_ns, u64 exponent, const QuicReceiveTimestampLog* log,
                                   QuicReceiveRecords* records, u64 path_id) noexcept
{
    const bool path_form = path_id != kQuicAckFrame;
    const u64 delay_us = (now_ns > m_largest_ns) ? (now_ns - m_largest_ns) / kNanosPerMicro : 0U;
    const u64 delay    = (exponent >= 64U) ? 0U : (delay_us >> exponent);
    const EcnCounts* const ecn = m_ecn_seen ? &m_ecn : nullptr;
    for (usize count = m_count; count > 0U; --count)
    {
        const cont::ConstSpan<QuicAckRange> ranges(m_ranges, count);
        usize bytes = path_form ? quic_path_ack_bytes(path_id, ranges, delay, ecn) : quic_ack_bytes(ranges, delay, ecn);
        if (bytes != 0U && bytes <= out.size())
        {
            // The ranges first; the timestamps take the room they leave, the oldest given up first.
            QuicReceiveTimestamp stamps[kQuicMaxReceiveTimestamps];
            usize reported = 0U;
            if (log != nullptr && records != nullptr && log->enabled())
            {
                reported =
                    log->take(*records, ranges, cont::Span<QuicReceiveTimestamp>(stamps, kQuicMaxReceiveTimestamps));
            }
            for (; reported > 0U; --reported)
            {
                const cont::ConstSpan<QuicReceiveTimestamp> some(stamps, reported);
                const usize with = path_form ? quic_path_ack_bytes(path_id, ranges, delay, ecn, some)
                                             : quic_ack_bytes(ranges, delay, ecn, some);
                if (with != 0U && with <= out.size())
                {
                    bytes = with;
                    break;
                }
            }
            const cont::ConstSpan<QuicReceiveTimestamp> reports(stamps, reported);
            const usize wrote = path_form ? write_quic_path_ack(path_id, ranges, delay, ecn, out, reports)
                                          : write_quic_ack(ranges, delay, ecn, out, reports);
            if (wrote != bytes)
            {
                return {};
            }
            m_unacked_eliciting = 0U;
            m_deadline_ns       = kNeverNs;
            m_largest_reported = m_ranges[0].largest;
            m_written_ns = now_ns;
            return QuicAckWrite{bytes, m_ranges[0].largest};
        }
    }
    return {};
}

void QuicAckTracker::on_ack_acknowledged(u64 largest) noexcept
{
    m_awaited_unreported =
        m_awaited_unreported && (m_largest_eliciting == kQuicNoPacket || largest < m_largest_eliciting);
    if (m_count == 0U || m_ranges[0].largest == 0U)
    {
        return;
    }
    const u64 cut = min_u64(largest, m_ranges[0].largest - 1U);
    while (m_count > 0U && m_ranges[m_count - 1U].largest <= cut)
    {
        --m_count;
    }
    if (m_count > 0U && m_ranges[m_count - 1U].smallest <= cut)
    {
        m_ranges[m_count - 1U].smallest = cut + 1U;
    }
    m_floor = max_u64(m_floor, cut + 1U);
}

// ---- QuicRtt ----

u64 QuicRtt::probe_base_ns() const noexcept
{
    return smoothed_ns + max_u64(4U * variance_ns, kQuicGranularityNs);
}

void QuicRtt::sample(u64 latest, u64 ack_delay_ns, bool confirmed, u64 max_ack_delay_ns, u64 now_ns,
                     bool renew) noexcept
{
    latest_ns = min_u64(latest, kMaxRttNs);
    if (!sampled())
    {
        min_ns          = latest_ns;
        adjusted_ns     = latest_ns;
        smoothed_ns     = latest_ns;
        variance_ns     = latest_ns / 2U;
        first_sample_ns = now_ns;
        return;
    }
    min_ns = min_u64(min_ns, latest_ns);
    u64 delay = min_u64(ack_delay_ns, kMaxRttNs);
    if (confirmed)
    {
        delay = min_u64(delay, max_ack_delay_ns);
    }
    // The delay is taken off only while the sample stays at or above min_rtt (section 5.3).
    const u64 adjusted = (latest_ns - min_ns >= delay) ? latest_ns - delay : latest_ns;
    adjusted_ns = adjusted;
    if (renew)
    {
        smoothed_ns = adjusted;
        variance_ns = adjusted / 2U;
        return;
    }
    const u64 deviation = (smoothed_ns > adjusted) ? smoothed_ns - adjusted : adjusted - smoothed_ns;
    variance_ns = (3U * variance_ns + deviation) / 4U;
    smoothed_ns = (7U * smoothed_ns + adjusted) / 8U;
}

// ---- QuicRecovery ----

// The path slot fits the padding before the tag: per-packet storage stays as it was.
static_assert(sizeof(QuicSentPacket) == (6U * sizeof(u64)) + sizeof(DeliveryStamp));

QuicRecovery::QuicRecovery(const QuicRecoveryConfig& config, cont::Span<QuicSentEntry> initial,
                           cont::Span<QuicSentEntry> handshake, cont::Span<QuicSentEntry> application) noexcept
    : m_side(config.side),
      m_ack_rule{.max_ack_delay_ns = config.local_max_ack_delay_ns},
      m_local_ack_delay_exponent(min_u64(config.local_ack_delay_exponent, kQuicMaxAckDelayExponent)),
      m_initial_rtt_ns(min_u64(config.initial_rtt_ns, kMaxRttNs)),
      m_reserved_entries(config.reserved_entries)
{
    m_spaces[quic_space_index(QuicSpace::Initial)].entries   = initial;
    m_spaces[quic_space_index(QuicSpace::Handshake)].entries = handshake;
    m_spaces[quic_space_index(QuicSpace::Initial)].received.reset(QuicSpace::Initial);
    m_spaces[quic_space_index(QuicSpace::Handshake)].received.reset(QuicSpace::Handshake);
    static_cast<void>(open_path(0U, m_first, application));
}

const QuicRecovery::Path& QuicRecovery::view(usize path) const noexcept
{
    static const Path kOutOfRange{};
    return path_open(path) ? *m_paths[path] : kOutOfRange;
}

bool QuicRecovery::usable(QuicSpace space, usize path) const noexcept
{
    return (space == QuicSpace::Application) ? path_open(path) : path == 0U;
}

bool QuicRecovery::stopped(QuicSpace space, usize path) const noexcept
{
    return space == QuicSpace::Application && path_open(path) && !m_paths[path]->sending;
}

QuicRecovery::Space& QuicRecovery::space_of(QuicSpace space, usize path) noexcept
{
    return (space == QuicSpace::Application) ? m_paths[path]->application : m_spaces[quic_space_index(space)];
}

const QuicRecovery::Space& QuicRecovery::space_of(QuicSpace space, usize path) const noexcept
{
    if (space == QuicSpace::Application)
    {
        return view(path).application;
    }
    return (path == 0U) ? m_spaces[quic_space_index(space)] : view(kQuicNoPath).application;
}

QuicRecovery::Path& QuicRecovery::owner(QuicSpace space, usize path) noexcept
{
    return *m_paths[(space == QuicSpace::Application) ? path : 0U];
}

const QuicRecovery::Path& QuicRecovery::owner(QuicSpace space, usize path) const noexcept
{
    return view((space == QuicSpace::Application || path == 0U) ? path : kQuicNoPath);
}

void QuicRecovery::reset_estimate(Path& path) const noexcept
{
    path.rtt = QuicRtt{};
    path.rtt.smoothed_ns = m_initial_rtt_ns;
    path.rtt.variance_ns = m_initial_rtt_ns / 2U;
    path.packet_threshold = kQuicPacketThreshold;
    path.reorder_steps = 0U;
    path.reorder_persist = 0U;
    path.pto_count = 0U;
    path.carried_ns = 0U;
    path.renew_from = kQuicNoPacket;
}

bool QuicRecovery::open_path(usize path, QuicPathRecovery& state, cont::Span<QuicSentEntry> storage) noexcept
{
    if (path >= kQuicMaxPaths || m_paths[path] != nullptr || storage.empty())
    {
        return false;
    }
    Path& slot = state.m_state;
    for (const Path* held : m_paths)
    {
        if (held == &slot)
        {
            return false;
        }
    }
    slot = Path{};
    reset_estimate(slot);
    slot.application.entries = storage;
    slot.application.received.reset(QuicSpace::Application);
    m_paths[path] = &slot;
    return true;
}

bool QuicRecovery::close_path(usize path, u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    usize open = 0U;
    for (const Path* each : m_paths)
    {
        open += (each != nullptr) ? 1U : 0U;
    }
    if (!path_open(path) || open == 1U || (path == 0U && !handshake_gone()))
    {
        return false;
    }
    // The slot's counts end with it: its packets are reported once it is closed, so on_path() is false for them.
    Space& space = m_paths[path]->application;
    m_paths[path] = nullptr;
    for (usize i = 0U; i < space.count; ++i)
    {
        QuicSentEntry& sent = entry(space, i);
        if (sent.state == kOutstanding)
        {
            sent.state   = kLost;
            sent.lost_ns = now_ns;
            events.on_lost(QuicSpace::Application, sent.packet);
        }
    }
    for (Path* each : m_paths)
    {
        if (each != nullptr && each->min_via == path)
        {
            each->min_via = kQuicNoPath;
        }
    }
    arm(now_ns);
    return true;
}

bool QuicRecovery::handshake_gone() const noexcept
{
    return m_confirmed && m_spaces[quic_space_index(QuicSpace::Initial)].discarded &&
           m_spaces[quic_space_index(QuicSpace::Handshake)].discarded;
}

bool QuicRecovery::stop_path(usize path, u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    usize sending = 0U;
    for (usize each = 0U; each < kQuicMaxPaths; ++each)
    {
        sending += path_sending(each) ? 1U : 0U;
    }
    if (!path_sending(path) || sending == 1U || (path == 0U && !handshake_gone()))
    {
        return false;
    }
    // The floor passes every packet sent there, so on_path() is false for the ones reported lost below.
    Path& stopped = *m_paths[path];
    Space& space = stopped.application;
    stopped.sending = false;
    stopped.floor = space.next_number;
    stopped.bytes_in_flight = 0U;
    stopped.pto_count = 0U;
    space.eliciting_in_flight = 0U;
    space.spares = 0U;
    space.loss_time_ns = kNeverNs;
    for (usize i = 0U; i < space.count; ++i)
    {
        QuicSentEntry& sent = entry(space, i);
        if (sent.state == kOutstanding)
        {
            sent.state   = kLost;
            sent.lost_ns = now_ns;
            events.on_lost(QuicSpace::Application, sent.packet);
        }
    }
    arm(now_ns);
    return true;
}

bool QuicRecovery::on_path(QuicSpace space, const QuicSentPacket& packet) const noexcept
{
    if (packet.off_path || !path_open(packet.path))
    {
        return false;
    }
    return space != QuicSpace::Application || packet.number >= m_paths[packet.path]->floor;
}

void QuicRecovery::restart_path(u64 now_ns, usize path) noexcept
{
    if (!path_open(path))
    {
        return;
    }
    Path& slot = *m_paths[path];
    const Space& space = slot.application;
    for (usize i = 0U; i < space.count; ++i)
    {
        const QuicSentEntry& sent = entry(space, i);
        if (sent.state == kOutstanding && sent.packet.in_flight && on_path(QuicSpace::Application, sent.packet))
        {
            slot.bytes_in_flight -= sent.packet.bytes;
        }
    }
    slot.floor = space.next_number;
    reset_estimate(slot);
    arm(now_ns);
}

QuicSentEntry& QuicRecovery::entry(Space& space, usize index) noexcept
{
    usize at = space.head + index;
    if (at >= space.entries.size())
    {
        at -= space.entries.size();
    }
    return space.entries[at];
}

const QuicSentEntry& QuicRecovery::entry(const Space& space, usize index) noexcept
{
    usize at = space.head + index;
    if (at >= space.entries.size())
    {
        at -= space.entries.size();
    }
    return space.entries[at];
}

usize QuicRecovery::lower_bound(const Space& space, u64 number) noexcept
{
    usize low  = 0U;
    usize high = space.count;
    while (low < high)
    {
        const usize mid = low + (high - low) / 2U;
        if (entry(space, mid).packet.number < number)
        {
            low = mid + 1U;
        }
        else
        {
            high = mid;
        }
    }
    return low;
}

usize QuicRecovery::live(Space& space, usize index) noexcept
{
    while (index < space.count)
    {
        QuicSentEntry& slot = entry(space, index);
        ++m_visited;
        if (slot.state != kAcked)
        {
            return index;
        }
        const usize next = index + slot.jump;
        if (next < space.count && entry(space, next).state == kAcked)
        {
            slot.jump += entry(space, next).jump; // only acknowledged entries lie between, and they stay so
        }
        index += slot.jump;
    }
    return space.count;
}

bool QuicRecovery::acknowledges_unsent(const Space& space, const QuicAck& ack) noexcept
{
    // A number at or past the next was never sent, nor was one an entry's skipped run holds (from its unsent_from up
    // to its own number). The entries above a range's smallest number, up to the first above the range, hold those
    // that could meet it: every one below that first entry meets it by any run, which their gaps count, and that
    // first one by a run reaching into the range.
    QuicAckRanges walk(ack);
    QuicAckRange  range;
    while (walk.next(range))
    {
        if (range.largest >= space.next_number)
        {
            return true;
        }
        const usize first = lower_bound(space, range.smallest + 1U);
        const usize last = lower_bound(space, range.largest + 1U);
        if (first < last)
        {
            const QuicSentEntry& low = entry(space, first);
            if (entry(space, last - 1U).gaps - low.gaps + (after_gap(low) ? 1U : 0U) != 0U)
            {
                return true;
            }
        }
        if (last < space.count)
        {
            const QuicSentEntry& held = entry(space, last);
            if (after_gap(held) && held.unsent_from <= range.largest)
            {
                return true;
            }
        }
    }
    return false;
}

void QuicRecovery::settle(QuicSpace id, Space& space, QuicSentEntry& slot) noexcept
{
    space.spares -= spare_entry(slot) ? 1U : 0U;
    if (slot.packet.in_flight)
    {
        owner(id, slot.packet.path).bytes_in_flight -= on_path(id, slot.packet) ? slot.packet.bytes : 0U;
        if (slot.packet.ack_eliciting)
        {
            --space.eliciting_in_flight;
        }
    }
}

bool QuicRecovery::held_lost(QuicSpace id, usize path, const QuicSentEntry& slot, u64 now_ns) const noexcept
{
    return lost(slot.state) && now_ns - slot.lost_ns <= probe_period_ns(id, path); // times only rise
}

void QuicRecovery::compact(QuicSpace id, usize path, u64 now_ns, bool room) noexcept
{
    Space& space = space_of(id, path);
    while (space.count > 0U && settled(entry(space, 0U).state) &&
           ((room && space.count >= space.entries.size()) || !held_lost(id, path, entry(space, 0U), now_ns)))
    {
        space.head = (space.head + 1U == space.entries.size()) ? 0U : space.head + 1U;
        --space.count;
    }
    if (space.count == 0U)
    {
        space.head = 0U;
    }
}

bool QuicRecovery::peer_validated() const noexcept
{
    return m_side == crypto::QuicSide::Server || m_confirmed || m_handshake_acked;
}

bool QuicRecovery::any_eliciting_in_flight() const noexcept
{
    usize eliciting = 0U;
    for (const Space& space : m_spaces)
    {
        eliciting += space.eliciting_in_flight;
    }
    for (const Path* path : m_paths)
    {
        eliciting += (path != nullptr) ? path->application.eliciting_in_flight : 0U;
    }
    return eliciting != 0U;
}

u64 QuicRecovery::decoded_ack_delay_ns(QuicSpace id, u64 raw) const noexcept
{
    if (id == QuicSpace::Initial)
    {
        return 0U; // an Initial ACK is never delayed on purpose (RFC 9002 section 5.3)
    }
    const u64 exponent = (id == QuicSpace::Application) ? m_peer_ack_delay_exponent : kQuicDefaultAckDelayExponent;
    return mul_sat(shl_sat(raw, exponent), kNanosPerMicro);
}

u64 QuicRecovery::probe_period_ns(QuicSpace space, usize path) const noexcept
{
    const Path& estimate = owner(space, path);
    const u64 base = shl_sat(estimate.rtt.probe_base_ns(), estimate.pto_count);
    return (space == QuicSpace::Application) ? add_sat(base, shl_sat(m_peer_max_ack_delay_ns, estimate.pto_count))
                                             : base;
}

u64 QuicRecovery::largest_probe_period_ns() const noexcept
{
    u64 largest = 0U;
    for (usize path = 0U; path < kQuicMaxPaths; ++path)
    {
        largest = path_sending(path) ? max_u64(largest, probe_period_ns(QuicSpace::Application, path)) : largest;
    }
    return largest;
}

u64 QuicRecovery::loss_delay_ns(usize path) const noexcept
{
    const Path& estimate = view(path);
    const u64 rtt    = max_u64(estimate.rtt.latest_ns, estimate.rtt.smoothed_ns);
    const u64 window = min_u64(mul_sat(estimate.reorder_steps, estimate.rtt.min_ns / 4U), estimate.rtt.smoothed_ns);
    return max_u64(add_sat(rtt * kQuicTimeThresholdNumerator / kQuicTimeThresholdDivisor, window),
                   kQuicGranularityNs);
}

u64 QuicRecovery::persistent_congestion_ns(usize path) const noexcept
{
    return mul_sat(add_sat(view(path).rtt.probe_base_ns(), m_peer_max_ack_delay_ns),
                   kQuicPersistentCongestionThreshold);
}

bool QuicRecovery::earliest_loss(u64& time_ns, QuicSpace& id, usize& path) const noexcept
{
    time_ns = kNeverNs;
    for (usize i = 0U; i < 2U; ++i)
    {
        if (m_spaces[i].loss_time_ns < time_ns)
        {
            time_ns = m_spaces[i].loss_time_ns;
            id      = static_cast<QuicSpace>(i);
            path    = 0U;
        }
    }
    for (usize i = 0U; i < kQuicMaxPaths; ++i)
    {
        if (m_paths[i] != nullptr && m_paths[i]->application.loss_time_ns < time_ns)
        {
            time_ns = m_paths[i]->application.loss_time_ns;
            id      = QuicSpace::Application;
            path    = i;
        }
    }
    return time_ns != kNeverNs;
}

u64 QuicRecovery::pto_time(QuicSpace& id, usize& path) const noexcept
{
    // Only a space with ack-eliciting packets in flight has a timeout: its period is computed for no other (a bulk
    // sender's arm, once a packet, asked six periods for the one that counts).
    path = 0U;
    u64 time = kNeverNs;
    for (usize i = 0U; i < 2U; ++i)
    {
        if (m_spaces[i].eliciting_in_flight == 0U)
        {
            continue;
        }
        const QuicSpace candidate = static_cast<QuicSpace>(i);
        const u64 at = add_sat(m_spaces[i].last_eliciting_ns, probe_period_ns(candidate));
        if (at < time)
        {
            time = at;
            id   = candidate;
        }
    }
    // The Application spaces' timeouts wait for confirmation (section 6.2.1).
    for (usize i = 0U; i < kQuicMaxPaths && m_confirmed; ++i)
    {
        const Space& space = view(i).application;
        if (space.eliciting_in_flight == 0U)
        {
            continue;
        }
        const u64 at = add_sat(space.last_eliciting_ns, probe_period_ns(QuicSpace::Application, i));
        if (at < time)
        {
            time = at;
            id   = QuicSpace::Application;
            path = i;
        }
    }
    return time;
}

void QuicRecovery::arm(u64 now_ns) noexcept
{
    u64       time = kNeverNs;
    QuicSpace id   = QuicSpace::Initial;
    usize     path = 0U;
    if (earliest_loss(time, id, path))
    {
        m_timer_ns = time;
        return;
    }
    if (m_side == crypto::QuicSide::Server && m_amplification_blocked)
    {
        m_timer_ns = kNeverNs; // a datagram from the client unblocks it
        return;
    }
    if (any_eliciting_in_flight())
    {
        m_timer_ns = pto_time(id, path);
    }
    else if (peer_validated())
    {
        m_timer_ns = kNeverNs;
    }
    else
    {
        // Section 6.2.2.1: a client not yet sure the server validated its address arms the anti-deadlock probe.
        id = m_handshake_keys ? QuicSpace::Handshake : QuicSpace::Initial;
        m_timer_ns = add_sat(now_ns, probe_period_ns(id));
    }
}

void QuicRecovery::set_peer_parameters(u64 max_ack_delay_ns, u64 ack_delay_exponent, u64 now_ns) noexcept
{
    m_peer_max_ack_delay_ns   = max_ack_delay_ns;
    m_peer_ack_delay_exponent = min_u64(ack_delay_exponent, kQuicMaxAckDelayExponent);
    arm(now_ns);
}

void QuicRecovery::confirm_handshake(u64 now_ns) noexcept
{
    m_confirmed = true;
    arm(now_ns);
}

void QuicRecovery::set_handshake_keys(u64 now_ns) noexcept
{
    m_handshake_keys = true;
    arm(now_ns);
}

void QuicRecovery::set_amplification_blocked(bool blocked, u64 now_ns) noexcept
{
    m_amplification_blocked = blocked;
    arm(now_ns);
}

bool QuicRecovery::discard(QuicSpace id, u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    if (id == QuicSpace::Application)
    {
        return false;
    }
    Space& space = m_spaces[quic_space_index(id)];
    if (space.discarded)
    {
        return true;
    }
    drop_outstanding(id, 0U, events);
    space.discarded = true;
    space.received.reset(id);
    if (m_paths[0] != nullptr)
    {
        m_paths[0]->pto_count = 0U;
    }
    arm(now_ns);
    return true;
}

void QuicRecovery::retry(u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    if (m_paths[0] == nullptr)
    {
        return; // no Retry comes once slot 0 can close: the handshake is confirmed by then
    }
    // Only the first flight measures the path: after a probe the Retry may answer a later packet.
    Path& first = *m_paths[0];
    const Space& initial = m_spaces[quic_space_index(QuicSpace::Initial)];
    const u64 first_ns = (initial.count != 0U && first.pto_count == 0U) ? entry(initial, 0U).packet.sent_ns : now_ns;
    drop_outstanding(QuicSpace::Initial, 0U, events);
    drop_outstanding(QuicSpace::Handshake, 0U, events);
    for (usize path = 0U; path < kQuicMaxPaths; ++path)
    {
        if (path_open(path))
        {
            drop_outstanding(QuicSpace::Application, path, events);
        }
    }
    if (!first.rtt.sampled() && now_ns > first_ns)
    {
        first.rtt.smoothed_ns = min_u64(now_ns - first_ns, kMaxRttNs);
        first.rtt.variance_ns = first.rtt.smoothed_ns / 2U;
    }
    first.pto_count = 0U;
    arm(now_ns);
}

void QuicRecovery::reject_early(u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    if (m_paths[0] != nullptr)
    {
        drop_outstanding(QuicSpace::Application, 0U, events);
        m_paths[0]->pto_count = 0U;
    }
    arm(now_ns);
}

void QuicRecovery::drop_outstanding(QuicSpace id, usize path, QuicRecoveryEvents& events) noexcept
{
    Space& space = space_of(id, path);
    for (usize i = 0U; i < space.count; ++i)
    {
        QuicSentEntry& slot = entry(space, i);
        if (slot.state == kOutstanding)
        {
            settle(id, space, slot);
            slot.state = kLost;
            events.on_discarded(id, slot.packet);
        }
    }
    space.head = 0U;
    space.count = 0U;
    space.loss_time_ns = kNeverNs;
    space.last_eliciting_ns = 0U;
}

bool QuicRecovery::can_send(QuicSpace id, usize path) const noexcept
{
    if (!usable(id, path) || stopped(id, path))
    {
        return false;
    }
    const Space& space = space_of(id, path);
    return !space.discarded &&
           (space.count < space.entries.size() || settled(space.entries[space.head].state) || space.spares != 0U);
}

bool QuicRecovery::can_send_data(QuicSpace id, usize path) const noexcept
{
    if (!usable(id, path) || stopped(id, path))
    {
        return false;
    }
    const Space& space = space_of(id, path);
    return !space.discarded &&
           (space.count + m_reserved_entries < space.entries.size() || settled(space.entries[space.head].state) ||
            space.count - space.spares + m_reserved_entries < space.entries.size());
}

bool QuicRecovery::can_evict(QuicSpace id, usize path) const noexcept
{
    return usable(id, path) && !stopped(id, path) && !space_of(id, path).discarded;
}

QuicLoss QuicRecovery::evict(QuicSpace id, usize path, u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    if (can_send(id, path) || !can_evict(id, path))
    {
        return QuicLoss{};
    }
    const QuicLoss loss = make_room(id, path, 1U, now_ns, events);
    arm(now_ns);
    return loss;
}

QuicRecoveryError QuicRecovery::on_sent(QuicSpace id, const QuicSentPacket& packet, QuicRecoveryEvents& events) noexcept
{
    const usize path = packet.path;
    if (!usable(id, path) || stopped(id, path))
    {
        return QuicRecoveryError::NoPath;
    }
    Space& space = space_of(id, path);
    if (space.discarded)
    {
        return QuicRecoveryError::Discarded;
    }
    if (packet.number < space.next_number || packet.number > crypto::kQuicMaxPacketNumber)
    {
        return QuicRecoveryError::BadNumber;
    }
    if (space.count >= space.entries.size())
    {
        compact(id, path, packet.sent_ns, true); // a lost packet held for a late acknowledgement gives up its slot
    }
    if (space.count >= space.entries.size())
    {
        // The oldest ACK-only packet's entry, the ones before it moving up one so the numbers stay in order.
        usize given = 0U;
        while (given < space.count && !spare_entry(entry(space, given)))
        {
            ++given;
        }
        if (given == space.count)
        {
            return QuicRecoveryError::Full;
        }
        const QuicSentPacket gone = entry(space, given).packet;
        for (usize i = given; i > 0U; --i)
        {
            entry(space, i) = entry(space, i - 1U);
        }
        space.head = (space.head + 1U == space.entries.size()) ? 0U : space.head + 1U;
        --space.count;
        --space.spares;
        events.on_discarded(id, gone);
    }
    QuicSentEntry& slot = entry(space, space.count);
    slot.packet         = packet;
    slot.unsent_from = space.next_number;
    space.gaps += after_gap(slot) ? 1U : 0U;
    slot.gaps = space.gaps;
    slot.packet.in_flight = packet.in_flight || packet.ack_eliciting; // an ack-eliciting packet is in flight
    slot.state          = kOutstanding;
    ++space.count;
    space.spares += spare_entry(slot) ? 1U : 0U;
    space.next_number = packet.number + 1U;
    if (slot.packet.in_flight)
    {
        owner(id, path).bytes_in_flight += on_path(id, slot.packet) ? packet.bytes : 0U;
        if (packet.ack_eliciting)
        {
            ++space.eliciting_in_flight;
            space.last_eliciting_ns = packet.sent_ns;
        }
        arm(packet.sent_ns);
    }
    return QuicRecoveryError::None;
}

QuicAckWrite QuicRecovery::write_ack(QuicSpace id, cont::Span<u8> out, u64 now_ns, usize path, u64 path_id) noexcept
{
    if (!usable(id, path))
    {
        return {};
    }
    Space& space = space_of(id, path);
    if (space.discarded)
    {
        return {};
    }
    if (id != QuicSpace::Application)
    {
        return space.received.write(out, now_ns, kQuicDefaultAckDelayExponent);
    }
    return space.received.write(out, now_ns, m_local_ack_delay_exponent, &m_receive_log, &m_paths[path]->receive_times,
                                path_id);
}

void QuicRecovery::on_ack_acknowledged(usize path, u64 largest) noexcept
{
    if (path_open(path))
    {
        m_paths[path]->application.received.on_ack_acknowledged(largest);
    }
}

bool QuicRecovery::on_received(QuicSpace id, u64 number, bool ack_eliciting, Ecn ecn, u64 received_ns, usize path,
                               bool awaited) noexcept
{
    if (!usable(id, path))
    {
        return false;
    }
    Space& space = space_of(id, path);
    if (space.discarded)
    {
        return false;
    }
    QuicAckRule rule = m_ack_rule;
    rule.idle_ns = m_ack_asked ? owner(id, path).rtt.smoothed_ns : kNeverNs; // section 6.1, once a peer asked
    if (!space.received.on_received(number, ack_eliciting, ecn, received_ns, rule, awaited))
    {
        return false;
    }
    if (id == QuicSpace::Application)
    {
        m_receive_log.record(m_paths[path]->receive_times, number, received_ns);
    }
    return true;
}

QuicLoss QuicRecovery::detect_lost(QuicSpace id, usize path, u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    Space&   space = space_of(id, path);
    Path&    estimate = owner(id, path);
    QuicLoss loss;
    space.loss_time_ns = kNeverNs;
    if (space.largest_acked == kQuicNoPacket)
    {
        return loss;
    }
    const u64 loss_delay = loss_delay_ns(path);
    const u64 congestion = persistent_congestion_ns(path);

    // A run of lost ack-eliciting packets sent after the first RTT sample with no acknowledged packet between
    // establishes persistent congestion when its send times span more than the duration (section 7.6.2).
    u64 run_first = kNeverNs;
    u64 run_last  = 0U;
    const auto close_run = [&]()
    {
        if (run_first != kNeverNs && run_last - run_first > congestion)
        {
            loss.persistent_congestion = true;
        }
        run_first = kNeverNs;
    };
    usize next = 0U; // the entry after the last one looked at: one further on means an acknowledged stretch between
    for (usize i = live(space, 0U); i < space.count; i = live(space, i + 1U))
    {
        if (i != next)
        {
            close_run();
        }
        next = i + 1U;
        QuicSentEntry&        slot   = entry(space, i);
        const QuicSentPacket& packet = slot.packet;
        if (packet.number > space.largest_acked)
        {
            break;
        }
        if (acknowledged(slot.state))
        {
            close_run();
            continue;
        }
        if (slot.state != kOutstanding)
        {
            continue;
        }
        const bool by_time   = now_ns >= packet.sent_ns && now_ns - packet.sent_ns >= loss_delay;
        const bool by_number = space.largest_acked - packet.number >= estimate.packet_threshold;
        if (!by_time && !by_number)
        {
            space.loss_time_ns = min_u64(space.loss_time_ns, add_sat(packet.sent_ns, loss_delay));
            continue;
        }
        settle(id, space, slot);
        slot.state   = by_time ? kLostByTime : kLost;
        slot.lost_ns = now_ns;
        ++loss.packets;
        const bool counted = on_path(id, packet);
        if (packet.in_flight && counted)
        {
            loss.bytes += packet.bytes;
        }
        loss.newest_sent_ns = max_u64(loss.newest_sent_ns, packet.sent_ns);
        // A lost PMTU probe says nothing of congestion (RFC 9000 section 14.4), nor does a packet a scheduled handover
        // may have taken (handover.hpp): neither starts nor ends a run.
        if (packet.ack_eliciting && !packet.path_probe && !packet.handover && counted && estimate.rtt.sampled() &&
            packet.sent_ns >= estimate.rtt.first_sample_ns)
        {
            run_first = min_u64(run_first, packet.sent_ns);
            run_last  = max_u64(run_last, packet.sent_ns);
        }
        events.on_lost(id, packet);
    }
    close_run();
    // RFC 8985 section 6.2, step 4: the raised thresholds persist for 16 loss detections with no spurious loss.
    if (loss.packets != 0U && estimate.reorder_persist != 0U)
    {
        --estimate.reorder_persist;
        if (estimate.reorder_persist == 0U)
        {
            estimate.packet_threshold = kQuicPacketThreshold;
            estimate.reorder_steps    = 0U;
        }
    }
    return loss;
}

usize QuicRecovery::room(const Space& space) noexcept
{
    usize settled_run = 0U;
    while (settled_run < space.count && settled(entry(space, settled_run).state))
    {
        const QuicSentEntry& slot = entry(space, settled_run);
        settled_run += (slot.state == kAcked) ? static_cast<usize>(slot.jump) : 1U;
    }
    return space.entries.size() - space.count + space.spares + settled_run;
}

QuicLoss QuicRecovery::make_room(QuicSpace id, usize path, usize entries, u64 now_ns,
                                 QuicRecoveryEvents& events) noexcept
{
    Space&   space = space_of(id, path);
    QuicLoss loss;
    for (usize i = 0U; i < space.count && room(space) < entries; ++i)
    {
        QuicSentEntry& slot = entry(space, i);
        if (slot.state != kOutstanding)
        {
            continue;
        }
        settle(id, space, slot);
        slot.state   = kLost;
        slot.lost_ns = now_ns;
        ++loss.packets;
        loss.bytes += (slot.packet.in_flight && on_path(id, slot.packet)) ? slot.packet.bytes : 0U;
        loss.newest_sent_ns = max_u64(loss.newest_sent_ns, slot.packet.sent_ns);
        events.on_lost(id, slot.packet);
    }
    return loss;
}

QuicAckOutcome QuicRecovery::on_ack(QuicSpace id, const QuicAck& ack, u64 now_ns, QuicRecoveryEvents& events,
                                    usize path, usize via) noexcept
{
    QuicAckOutcome out;
    if (!usable(id, path) || stopped(id, path))
    {
        out.error = QuicRecoveryError::NoPath;
        return out;
    }
    Space& space = space_of(id, path);
    if (space.discarded)
    {
        out.error = QuicRecoveryError::Discarded;
        return out;
    }
    if (!path_open(via))
    {
        out.error = QuicRecoveryError::NoPath;
        return out;
    }
    if (acknowledges_unsent(space, ack))
    {
        out.error = QuicRecoveryError::AckOfUnsent;
        return out;
    }
    if (id == QuicSpace::Handshake)
    {
        m_handshake_acked = true;
    }
    Path& estimate = owner(id, path);
    const u64 prior_largest = space.largest_acked;
    out.advanced = prior_largest == kQuicNoPacket || ack.largest > prior_largest;
    space.largest_acked =
        (space.largest_acked == kQuicNoPacket) ? ack.largest : max_u64(space.largest_acked, ack.largest);

    // Mark what this frame newly acknowledges; the events follow the losses (appendix A.7). A packet held after it
    // was declared lost is acknowledged without an event and measures the reordering (section 6.1).
    u64  largest_newly = kQuicNoPacket;
    u64  largest_sent  = 0U;
    bool largest_on_path = false; // the largest newly acknowledged was sent where the estimate follows
    bool largest_handover = false;
    bool largest_refresh = false;
    u64  reordering    = 0U;
    u64  carried       = kQuicNoPacket; // the largest of the ACK frames those packets carried
    bool by_time       = false;
    bool eliciting     = false;
    u64  carried_ns    = 0U; // the newest sending of an ack-eliciting packet of the path
    {
        QuicAckRanges walk(ack);
        QuicAckRange  range;
        while (walk.next(range))
        {
            const usize end = lower_bound(space, range.largest + 1U);
            for (usize i = live(space, lower_bound(space, range.smallest)); i < end; i = live(space, i + 1U))
            {
                QuicSentEntry& slot = entry(space, i);
                const bool counted = on_path(id, slot.packet);
                if (held_lost(id, path, slot, now_ns))
                {
                    reordering = max_u64(reordering, prior_largest - slot.packet.number + 1U);
                    by_time    = by_time || slot.state == kLostByTime;
                    ++out.spurious_packets;
                    out.spurious_bytes += (slot.packet.in_flight && counted) ? slot.packet.bytes : 0U;
                    events.on_spurious(id, slot.packet, slot.lost_ns);
                    settle_acked(slot); // after the event: its jump takes the loss time's storage
                }
                else if (slot.state == kOutstanding)
                {
                    settle(id, space, slot);
                    slot.state = kAckedPending;
                    ++out.acked_packets;
                    if (slot.packet.in_flight && counted)
                    {
                        out.acked_bytes += slot.packet.bytes;
                    }
                }
                else
                {
                    continue;
                }
                eliciting = eliciting || slot.packet.ack_eliciting;
                carried_ns =
                    (counted && slot.packet.ack_eliciting) ? max_u64(carried_ns, slot.packet.sent_ns) : carried_ns;
                out.ect0_packets += (counted && slot.packet.ecn == Ecn::Ect0) ? 1U : 0U;
                out.ect1_packets += (counted && slot.packet.ecn == Ecn::Ect1) ? 1U : 0U;
                if (largest_newly == kQuicNoPacket || slot.packet.number > largest_newly)
                {
                    largest_newly = slot.packet.number;
                    largest_sent  = slot.packet.sent_ns;
                    largest_on_path = counted;
                    largest_handover = slot.packet.handover;
                    largest_refresh = slot.packet.refresh;
                }
                if (slot.packet.carried_ack != kQuicNoPacket &&
                    (carried == kQuicNoPacket || slot.packet.carried_ack > carried))
                {
                    carried = slot.packet.carried_ack;
                }
            }
        }
    }
    if (out.acked_packets == 0U && out.spurious_packets == 0U)
    {
        return out;
    }
    out.newest_sent_ns = largest_sent;
    if (out.spurious_packets != 0U)
    {
        // RFC 8985 section 6.2, step 4, before this frame's detection: the packet threshold to the reordering seen,
        // the time threshold's window one step a round trip for a loss the time threshold declared.
        estimate.packet_threshold =
            min_u64(max_u64(estimate.packet_threshold, reordering), kQuicMaxPacketThreshold);
        if (by_time && space.largest_acked >= space.reorder_round && estimate.reorder_steps < kQuicMaxReorderSteps)
        {
            ++estimate.reorder_steps;
            space.reorder_round = space.next_number;
        }
        estimate.reorder_persist = kQuicReorderPersist;
    }
    if (largest_newly == ack.largest && eliciting && largest_on_path)
    {
        // RFC 10069 section 5.4: a sample through another path than the minimum's starts the minimum again.
        if (estimate.rtt.sampled() && estimate.min_via != via)
        {
            estimate.rtt.min_ns = kMaxRttNs;
        }
        const u64 latest = (now_ns > largest_sent) ? now_ns - largest_sent : 0U;
        // A refresh's sample, or the first of a packet sent since renew_rtt(), starts the estimate again.
        const bool renew = largest_refresh || (id == QuicSpace::Application && ack.largest >= estimate.renew_from);
        estimate.renew_from = renew ? kQuicNoPacket : estimate.renew_from;
        estimate.rtt.sample(latest, decoded_ack_delay_ns(id, ack.delay), m_confirmed, m_peer_max_ack_delay_ns, now_ns,
                            renew);
        estimate.min_via = via;
        out.rtt_sampled = true;
        out.rtt_handover = largest_handover;
        out.rtt_held = m_confirmed && id == QuicSpace::Application &&
                       decoded_ack_delay_ns(id, ack.delay) > m_peer_max_ack_delay_ns;
    }
    out.lost = detect_lost(id, path, now_ns, events);

    QuicAckRanges walk(ack);
    QuicAckRange  range;
    while (walk.next(range))
    {
        const usize end = lower_bound(space, range.largest + 1U);
        for (usize i = live(space, lower_bound(space, range.smallest)); i < end; i = live(space, i + 1U))
        {
            QuicSentEntry& slot = entry(space, i);
            if (slot.state != kAckedPending)
            {
                continue;
            }
            settle_acked(slot);
            events.on_acked(id, slot.packet);
        }
    }
    if (carried != kQuicNoPacket)
    {
        space.received.on_ack_acknowledged(carried);
    }
    compact(id, path, now_ns, false);
    // An ack-eliciting packet's acknowledgement is due within the peer's max_ack_delay, so it shows the path carried
    // lately; an ACK-only packet's may wait any time (RFC 9000 section 13.2.1), and one sent before the path went
    // dark, reported after its probe timeout, would take it for carrying again. RFC 9002 section 6.2.1 resets the
    // backoff on any acknowledgement; this resets it on an ack-eliciting packet's, spurious losses' included.
    if (peer_validated() && eliciting)
    {
        estimate.pto_count = 0U;
    }
    estimate.carried_ns = max_u64(estimate.carried_ns, carried_ns);
    arm(now_ns);
    return out;
}

u64 QuicRecovery::next_timer_ns() const noexcept
{
    u64 time = m_timer_ns;
    for (const Space& space : m_spaces)
    {
        if (!space.discarded)
        {
            time = min_u64(time, space.received.ack_deadline_ns());
        }
    }
    for (const Path* path : m_paths)
    {
        if (path != nullptr)
        {
            time = min_u64(time, path->application.received.ack_deadline_ns());
        }
    }
    return time;
}

void QuicRecovery::renew_rtt(usize path) noexcept
{
    if (path_open(path))
    {
        m_paths[path]->renew_from = m_paths[path]->application.next_number;
    }
}

QuicTimeout QuicRecovery::on_timeout(u64 now_ns, QuicRecoveryEvents& events) noexcept
{
    QuicTimeout out;
    if (m_timer_ns == kNeverNs || now_ns < m_timer_ns)
    {
        return out;
    }
    u64       time = kNeverNs;
    QuicSpace id   = QuicSpace::Initial;
    usize     path = 0U;
    if (earliest_loss(time, id, path))
    {
        out.kind  = QuicTimeoutKind::Loss;
        out.space = id;
        out.path  = path;
        out.lost  = detect_lost(id, path, now_ns, events);
        compact(id, path, now_ns, false);
        arm(now_ns);
        return out;
    }
    if (!any_eliciting_in_flight())
    {
        out.kind   = QuicTimeoutKind::AntiDeadlock;
        out.space  = m_handshake_keys ? QuicSpace::Handshake : QuicSpace::Initial;
        out.probes = 1U;
    }
    else
    {
        (void)pto_time(id, path);
        out.kind   = QuicTimeoutKind::Probe;
        out.space  = id;
        out.path   = path;
        out.probes = 2U;
        // One that fired late counts as on time, so its backoff runs from now and not from a deadline long past.
        Space&    probed = space_of(id, path);
        const u64 period = probe_period_ns(id, path);
        probed.last_eliciting_ns = max_u64(probed.last_eliciting_ns, (now_ns > period) ? now_ns - period : 0U);
    }
    // The probes must leave (section 6.2.4: a sender MUST send one): a storage full of packets that nothing
    // acknowledges, as behind a path that drops every one of them, would hold them back for good. Its oldest are
    // declared lost instead, and their entries go to the probes.
    out.lost = make_room(out.space, out.path, out.probes, now_ns, events);
    Path& estimate = owner(out.space, out.path);
    if (estimate.pto_count < 64U)
    {
        ++estimate.pto_count; // the backoff saturates long before: an idle timeout ends the connection
    }
    arm(now_ns);
    return out;
}

u64 QuicRecovery::largest_acked(QuicSpace space, usize path) const noexcept
{
    return space_of(space, path).largest_acked;
}

usize QuicRecovery::stored(QuicSpace space, usize path) const noexcept
{
    return usable(space, path) ? space_of(space, path).count : 0U;
}

usize QuicRecovery::storage_size(QuicSpace space, usize path) const noexcept
{
    return usable(space, path) ? space_of(space, path).entries.size() : 0U;
}

usize QuicRecovery::held(QuicSpace space, usize path) const noexcept
{
    if (!usable(space, path))
    {
        return 0U;
    }
    const Space& held_space = space_of(space, path);
    return held_space.entries.size() - room(held_space);
}

bool QuicRecovery::discarded(QuicSpace space) const noexcept
{
    return space != QuicSpace::Application && m_spaces[quic_space_index(space)].discarded;
}

bool QuicRecovery::swap_storage(QuicSpace id, cont::Span<QuicSentEntry>& storage, usize path) noexcept
{
    if (!usable(id, path))
    {
        return false;
    }
    Space& space = space_of(id, path);
    if (storage.size() < space.count || (storage.empty() && !space.discarded))
    {
        return false;
    }
    for (usize i = 0U; i < space.count; ++i)
    {
        storage[i] = entry(space, i);
    }
    const cont::Span<QuicSentEntry> held = space.entries;
    space.entries = storage;
    space.head = 0U;
    storage = held;
    return true;
}

const QuicSentPacket* QuicRecovery::unacknowledged(QuicSpace space, u32 tag, usize path) const noexcept
{
    const Space& held = space_of(space, path);
    for (usize index = held.count; tag != 0U && index > 0U; --index)
    {
        const QuicSentEntry& slot = entry(held, index - 1U);
        if ((slot.state == kOutstanding || lost(slot.state)) && slot.packet.tag == tag)
        {
            return &slot.packet;
        }
    }
    return nullptr;
}

u64 QuicRecovery::unacknowledged_sent_ns(QuicSpace space, u64 number, usize path) const noexcept
{
    const Space& held = space_of(space, path);
    const usize at = lower_bound(held, number);
    if (at == held.count)
    {
        return kNeverNs;
    }
    const QuicSentEntry& slot = entry(held, at);
    return (slot.packet.number == number && (slot.state == kOutstanding || lost(slot.state))) ? slot.packet.sent_ns
                                                                                              : kNeverNs;
}

void QuicRecovery::set_ack_rule(u64 threshold, u64 max_ack_delay_ns, u64 reordering) noexcept
{
    m_ack_rule.threshold = threshold;
    m_ack_rule.max_ack_delay_ns = max_ack_delay_ns;
    m_ack_rule.reordering = reordering;
    m_ack_asked = true;
}

void QuicRecovery::expedite_ack(QuicSpace space, u64 now_ns, usize path) noexcept
{
    if (usable(space, path))
    {
        space_of(space, path).received.expedite(now_ns);
    }
}

u64 QuicRecovery::ack_deadline_ns(QuicSpace space, usize path) const noexcept
{
    const Space& held = space_of(space, path);
    return held.discarded ? kNeverNs : held.received.ack_deadline_ns();
}

const QuicAckTracker& QuicRecovery::received(QuicSpace space, usize path) const noexcept
{
    return space_of(space, path).received;
}

// ---- QuicPeerReceiveTimes ----

usize QuicPeerReceiveTimes::read(const QuicAck& ack, u64 exponent, const QuicRecovery& recovery, u64 now_ns,
                                 usize path) noexcept
{
    m_count = 0U;
    m_path = path;
    m_refused = false;
    // A time in nanoseconds stays below 2^62, so a one-way delay (received less sent) fits a signed difference.
    const u64 unit = kNanosPerMicro << min_u64(exponent, kQuicMaxReceiveTimestampsExponent);
    const u64 max_units = (u64{1} << 62U) / unit;
    i64 least = 0;
    u64 latest_ns = 0U;
    u64 oldest_ns = now_ns;
    QuicAckTimestamps walk(ack);
    QuicReceiveTimestamp stamp;
    while (m_count < kQuicMaxReceiveTimestamps && walk.next(stamp))
    {
        const u64 sent_ns = recovery.unacknowledged_sent_ns(QuicSpace::Application, stamp.number, path);
        if (sent_ns == kNeverNs || sent_ns > now_ns)
        {
            continue; // acknowledged before, never sent or no longer held: nothing to time
        }
        if (stamp.time > max_units)
        {
            m_count = 0U;
            m_refused = true;
            return 0U;
        }
        const u64 received_ns = stamp.time * unit;
        usize at = m_count;
        while (at > 0U && m_entries[at - 1U].number > stamp.number)
        {
            --at;
        }
        if (at > 0U && m_entries[at - 1U].number == stamp.number)
        {
            continue; // reported twice: the first report stands
        }
        for (usize move = m_count; move > at; --move)
        {
            m_entries[move] = m_entries[move - 1U];
        }
        m_entries[at] = Entry{stamp.number, received_ns};
        const i64 one_way = static_cast<i64>(received_ns) - static_cast<i64>(sent_ns);
        least = (m_count == 0U || one_way < least) ? one_way : least;
        latest_ns = (received_ns > latest_ns) ? received_ns : latest_ns;
        oldest_ns = min_u64(oldest_ns, sent_ns);
        ++m_count;
    }
    // Section 7.3: a packet arrives after its sending and before this frame, the first to acknowledge it, so two
    // packets' receive times lie at most the span from the earlier one's sending to now apart. Over every pair that is
    // one bound: the latest receive time less the least one-way delay is at most now. Allowed: one reported unit (the
    // times are truncated) and 1/1024 of the frame's span for the two clocks' rates.
    const u64 allowance = unit + ((now_ns - oldest_ns) >> 10U);
    if (m_count != 0U && static_cast<i64>(latest_ns) - least > static_cast<i64>(now_ns + allowance))
    {
        m_count = 0U; // implausible
        m_refused = true;
    }
    return m_count;
}

u64 QuicPeerReceiveTimes::find(u64 number, usize path) const noexcept
{
    if (path != m_path)
    {
        return kNeverNs; // another path ID's number space
    }
    usize low = 0U;
    usize high = m_count;
    while (low < high)
    {
        const usize mid = low + ((high - low) / 2U);
        if (m_entries[mid].number < number)
        {
            low = mid + 1U;
        }
        else
        {
            high = mid;
        }
    }
    return (low < m_count && m_entries[low].number == number) ? m_entries[low].received_ns : kNeverNs;
}

} // namespace crd::net
