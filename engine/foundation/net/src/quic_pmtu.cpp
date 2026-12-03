// crd-net -- QUIC's datagram packetization layer PMTU discovery (NET-PATH; docs/design/network-foundation.md#pmtu).
#include <crd/net/quic_pmtu.hpp>

namespace crd::net
{
namespace
{
[[nodiscard]] constexpr u32 clamp_floor(u32 bytes) noexcept
{
    return (bytes < kQuicPmtuFloor) ? kQuicPmtuFloor : bytes;
}

[[nodiscard]] constexpr u32 min_u32(u32 a, u32 b) noexcept
{
    return (a < b) ? a : b;
}

[[nodiscard]] constexpr u64 add_saturating(u64 a, u64 b) noexcept
{
    return (a > kNeverNs - b) ? kNeverNs : a + b;
}

[[nodiscard]] constexpr u16 size16(u32 bytes) noexcept
{
    return static_cast<u16>(min_u32(bytes, 0xFFFFU));
}

[[nodiscard]] constexpr u16 add16(u16 a, u16 b) noexcept
{
    return size16(u32{a} + u32{b});
}
} // namespace

void QuicPathMtu::start(u32 base, u32 ceiling, bool discovery) noexcept
{
    *this = QuicPathMtu{};
    m_ceiling = clamp_floor(ceiling);
    m_base = min_u32(clamp_floor(base), m_ceiling);
    m_high = m_ceiling;
    if (!discovery || m_ceiling == kQuicPmtuFloor)
    {
        m_size = m_base;
        m_low = m_base;
        return;
    }
    m_state = (m_base > kQuicPmtuFloor) ? QuicPmtuState::Base : QuicPmtuState::Searching;
    m_optimistic = true;
}

void QuicPathMtu::limit(u32 ceiling) noexcept
{
    const u32 bound = clamp_floor(ceiling);
    if (bound >= m_ceiling)
    {
        return;
    }
    m_ceiling = bound;
    m_base = min_u32(m_base, bound);
    // Suspicions, and a silence, of sizes the path no longer uses are moot.
    if (bound < m_size)
    {
        m_suspect_count = 0U;
        heard();
    }
    m_size = min_u32(m_size, bound);
    m_low = min_u32(m_low, bound);
    m_high = min_u32(m_high, bound);
    if (m_state == QuicPmtuState::Disabled)
    {
        return;
    }
    if (bound == kQuicPmtuFloor)
    {
        m_state = QuicPmtuState::Disabled; // nothing above the floor is left to find
        return;
    }
    if ((m_state == QuicPmtuState::Base || m_state == QuicPmtuState::Error) && m_low >= m_base)
    {
        // The base fell to a size already proved (the floor, at least): a failed base fails no more.
        m_state = QuicPmtuState::Searching;
    }
    if (m_trying > bound)
    {
        m_trying = 0U; // a probe in flight above the ceiling settles as a stale one
        m_failures = 0U;
    }
    if (m_state == QuicPmtuState::Searching && m_low >= m_high)
    {
        m_state = QuicPmtuState::SearchComplete;
    }
}

bool QuicPathMtu::raise_due(u64 now_ns) const noexcept
{
    const bool waiting =
        m_state == QuicPmtuState::Error || (m_state == QuicPmtuState::SearchComplete && m_size < m_ceiling);
    return waiting && now_ns >= m_raise_ns;
}

u32 QuicPathMtu::probe(u64 now_ns, bool busy) noexcept
{
    if (busy && raise_due(now_ns))
    {
        // Section 5.2: the raise timer probes again, from the ceiling.
        m_state = (m_state == QuicPmtuState::Error) ? QuicPmtuState::Base : QuicPmtuState::Searching;
        m_high = m_ceiling;
        m_optimistic = true;
        m_failures = 0U;
    }
    if (m_flight != 0U)
    {
        return 0U;
    }
    if (m_state == QuicPmtuState::Base)
    {
        m_trying = m_base;
        return m_trying;
    }
    if (m_state != QuicPmtuState::Searching)
    {
        return 0U;
    }
    if (m_failures == 0U || m_trying <= m_low || m_trying > m_high)
    {
        // A size an acknowledgement or a ceiling settled meanwhile is probed no more.
        m_failures = 0U;
        // Upper middle: always above the largest acknowledged, so every probe narrows the gap.
        m_trying = m_optimistic ? m_high : m_low + ((m_high - m_low + 1U) / 2U);
    }
    return m_trying;
}

void QuicPathMtu::on_probe_sent(u32 bytes) noexcept
{
    m_trying = bytes;
    m_flight = bytes;
    ++m_counters.probes_sent;
}

void QuicPathMtu::on_probe_acked(u32 bytes, u64 now_ns) noexcept
{
    ++m_counters.probes_acked;
    heard();
    m_flight = (bytes == m_flight) ? 0U : m_flight;
    m_failures = (bytes == m_trying) ? u8{0U} : m_failures;
    if (m_state == QuicPmtuState::Disabled || bytes > m_ceiling)
    {
        return; // a probe sent before the ceiling fell proves nothing the connection may use
    }
    if (bytes > m_low)
    {
        m_low = bytes;
        m_size = bytes;
    }
    if (bytes >= m_high)
    {
        m_high = bytes;
        m_optimistic = false;
    }
    if (m_state == QuicPmtuState::Base || m_state == QuicPmtuState::Error)
    {
        if (m_low < m_base)
        {
            return; // a stale probe below the base
        }
        m_state = QuicPmtuState::Searching; // up to the bound the start, the raise or a black hole set
    }
    if (m_state == QuicPmtuState::Searching)
    {
        search(now_ns);
    }
}

void QuicPathMtu::on_probe_lost(u32 bytes, u64 now_ns) noexcept
{
    ++m_counters.probes_lost;
    m_flight = (bytes == m_flight) ? 0U : m_flight;
    if (bytes != m_trying)
    {
        return; // a stale probe: its size was settled already
    }
    if (++m_failures < kQuicPmtuMaxProbes)
    {
        return; // probed again
    }
    m_failures = 0U;
    m_optimistic = false;
    if (m_state == QuicPmtuState::Base)
    {
        m_state = QuicPmtuState::Error;
        m_raise_ns = add_saturating(now_ns, kQuicPmtuRaiseNs);
        return;
    }
    if (m_state != QuicPmtuState::Searching)
    {
        return;
    }
    m_high = (bytes > m_low) ? bytes - 1U : m_low;
    search(now_ns);
}

void QuicPathMtu::on_acked(u64 sent_ns, u32 bytes) noexcept
{
    heard();
    if (bytes <= kQuicPmtuFloor)
    {
        return;
    }
    if (sent_ns + 1U > m_large_after_ns)
    {
        m_large_after_ns = sent_ns + 1U;
        m_large_after_bytes = size16(bytes);
    }
    // A packet as large as a suspect detection's smallest loss, acknowledged and sent after its losses: the path
    // carries that size, so they were congestion.
    u32 kept = 0U;
    for (u32 index = 0U; index < m_suspect_count; ++index)
    {
        if (m_suspect_sent_ns[index] > sent_ns || bytes < m_suspect_bytes[index])
        {
            m_suspect_sent_ns[kept] = m_suspect_sent_ns[index];
            m_suspect_bytes[kept] = m_suspect_bytes[index];
            m_suspect_losses[kept] = m_suspect_losses[index];
            ++kept;
        }
    }
    m_suspect_count = static_cast<u8>(kept);
}

void QuicPathMtu::on_sent(u32 bytes, u64 now_ns, u64 probe_period_ns) noexcept
{
    if (bytes <= kQuicPmtuFloor)
    {
        m_large_run = 0U;
        if (m_silent)
        {
            heard(); // its canary left: the next a probe timeout after the next large packet, unless one is heard
        }
        return;
    }
    m_large_run = static_cast<u8>(min_u32(u32{m_large_run} + 1U, kQuicPmtuCanaryAfter));
    if (m_unheard_ns == kNeverNs || now_ns < m_unheard_ns)
    {
        m_unheard_ns = now_ns; // RFC 6298 section 5.1: the first packet the path owes an acknowledgement for
        return;
    }
    if (!m_silent && raised() && now_ns - m_unheard_ns > probe_period_ns)
    {
        m_silent = true;
        ++m_counters.silences;
    }
}

void QuicPathMtu::heard() noexcept
{
    m_unheard_ns = kNeverNs;
    m_silent = false;
}

void QuicPathMtu::on_lost(u64 sent_ns, u32 bytes) noexcept
{
    if (bytes <= kQuicPmtuFloor)
    {
        m_burst_small = true;
        return;
    }
    m_burst_sent_ns = (sent_ns < m_burst_sent_ns) ? sent_ns : m_burst_sent_ns;
    m_burst_bytes = (size16(bytes) < m_burst_bytes) ? size16(bytes) : m_burst_bytes;
    m_burst_losses = add16(m_burst_losses, 1U);
}

bool QuicPathMtu::end_detection(u64 now_ns, u64 rtt_ns) noexcept
{
    const u64 sent_ns = m_burst_sent_ns;
    const u16 bytes = m_burst_bytes;
    const bool small = m_burst_small;
    const u16 losses = m_burst_losses;
    m_burst_sent_ns = kNeverNs;
    m_burst_bytes = 0xFFFFU;
    m_burst_small = false;
    m_burst_losses = 0U;
    const bool carried = sent_ns < m_large_after_ns && bytes <= m_large_after_bytes;
    if (sent_ns == kNeverNs || small || !raised() || carried)
    {
        return false;
    }
    // Held full, the newest joins the newest: the oldest kept begin the span, and the joined pair is cleared as its
    // older losses are, so a late acknowledgement of those (a spurious loss) leaves none of its count behind.
    const bool full = m_suspect_count == kQuicPmtuBlackHoleDetections;
    const u32 slot = full ? m_suspect_count - 1U : m_suspect_count++;
    const bool join = full && m_suspect_sent_ns[slot] < sent_ns;
    m_suspect_sent_ns[slot] = join ? m_suspect_sent_ns[slot] : sent_ns;
    m_suspect_bytes[slot] = (full && m_suspect_bytes[slot] < bytes) ? m_suspect_bytes[slot] : bytes;
    m_suspect_losses[slot] = full ? add16(m_suspect_losses[slot], losses) : losses;
    u64 first_ns = sent_ns;
    u32 held = 0U;
    for (u32 index = 0U; index < m_suspect_count; ++index)
    {
        first_ns = (m_suspect_sent_ns[index] < first_ns) ? m_suspect_sent_ns[index] : first_ns;
        held += m_suspect_losses[index];
    }
    // A reordering overtakes only what left within the delay it shed, which the round trip they had includes; a path
    // that stopped carrying large packets loses them for longer than that, and more of them than random loss takes.
    if (m_suspect_count < kQuicPmtuBlackHoleDetections || sent_ns - first_ns < rtt_ns ||
        held < kQuicPmtuBlackHoleLosses)
    {
        return false;
    }
    // RFC 8899 section 4.3: back to the floor, then the base and a search below the size that stopped.
    ++m_counters.black_holes;
    const u32 failed = m_size;
    m_suspect_count = 0U;
    heard();
    m_size = kQuicPmtuFloor;
    m_low = kQuicPmtuFloor;
    m_high = failed - 1U;
    m_trying = 0U; // a probe in flight settles as a stale one
    m_failures = 0U;
    m_optimistic = false;
    m_state = (m_base > kQuicPmtuFloor) ? QuicPmtuState::Base : QuicPmtuState::Searching;
    if (m_state == QuicPmtuState::Searching)
    {
        search(now_ns);
    }
    return true;
}

bool QuicPathMtu::on_too_big(u32 quoted, u32 limit, u64 now_ns) noexcept
{
    // RFC 9000 section 14.2.1 ignores a limit under QUIC's floor; RFC 8899 section 4.6.2 one under the base, and one
    // at or above the size of the datagram it quotes.
    if (m_state == QuicPmtuState::Disabled || limit < m_base || limit >= quoted)
    {
        ++m_counters.hints_ignored;
        return false;
    }
    ++m_counters.hints;
    m_flight = (m_flight > limit) ? 0U : m_flight; // gone: the next probe need not wait for its loss
    if (m_trying > limit)
    {
        m_trying = 0U;
        m_failures = 0U;
    }
    if (limit < m_size)
    {
        // The path shrank under the size in use: back to the floor, then the base and a search up to the limit.
        m_size = kQuicPmtuFloor;
        m_low = kQuicPmtuFloor;
        m_suspect_count = 0U;
        heard();
        m_state = (m_base > kQuicPmtuFloor) ? QuicPmtuState::Base : QuicPmtuState::Searching;
    }
    if (limit < m_high)
    {
        m_high = limit;
        m_optimistic = true; // the next probe tries the limit itself
    }
    if (m_state == QuicPmtuState::Searching)
    {
        search(now_ns);
    }
    return true;
}

void QuicPathMtu::search(u64 now_ns) noexcept
{
    m_state = QuicPmtuState::Searching;
    if (m_low >= m_high)
    {
        complete(now_ns);
    }
}

void QuicPathMtu::complete(u64 now_ns) noexcept
{
    m_state = QuicPmtuState::SearchComplete;
    m_high = m_low;
    m_raise_ns = add_saturating(now_ns, kQuicPmtuRaiseNs);
}

} // namespace crd::net
