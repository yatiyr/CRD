// crd-net transport budget board (NET-PATH) -- crd-net's end of quic_board.py: QuicServer and QuicClient over real UDP
// on the loopback, each against itself, the workloads every board peer runs alike (msquic_quic_board.c is msquic's)
// and crd-net's own bursts apart.
//
// Usage: crd-quic-board --role client|server --port N --seed HEX --group NAME --connections N [--parallel N]
//                       [--bytes N] [--window N] [--offload 0|1] [--hold 0|1] [--bursts N --gap MS]
//                       [--sent-packets N] [--tune 0|1] [--ack-frequency 0|1] [--receive-buffer N] [--guarded N]
//                       [--open-sockets N] [--free-slots N] [--relay-paths 0|1] [--watch 0|1]
//                       [--turn N [--relay-only 0|1] [--relay-df 0|1]] [--peer-candidate SDP]
//        crd-quic-board --role turn --port N [--coalesce 0|1]
//
//   port         a server's to bind on 127.0.0.1 (0: any, printed as `port=N`), a client's to reach; a TURN server's
//                listener, as a server's
//   seed         the 32-byte Ed25519 private key of the server's self-signed credential; a client pins its public key
//   group        the one key exchange group each end offers (interop_echo.hpp's names); the AEAD is AES-128-GCM
//   connections  a client's connections, `parallel` of them under way at once (closing ones not counted), each closed
//                with code 0 once it has done its work; a server ends once as many have closed
//   bytes        a connection's work: the client writes `bytes` bytes (0 for none) and a FIN on one bidirectional
//                stream from one prefilled buffer, the server counts and drops them and answers with its FIN alone,
//                and the client closes once that FIN arrives: no byte is generated or checked. The answer comes after
//                both ends finished the handshake, which a close right after the client's own completion would not
//                wait for (it drops the client's unsent Finished, RFC 9000 section 10.2)
//   window       each stream's first receive window and send buffer; the connection's window is 16 of them, and
//                both stream sizes tune up to it (at most kQuicMaxStreamBuffer), as msquic's stream window does
//   tune         1 (the default): the stream sizes tune as above; 0: both stay at `window` (a fixed window's row)
//   offload      1 (the default): the sockets hand the host segmented trains and take coalesced ones (GSO and GRO
//                where the host has them); 0: one datagram a call each way, as on a NIC without either
//   hold         1: a client keeps each connection open, idle, once its work is done, and closes them all once every
//                one's is, so all `connections` are live at once (the memory workload); a server needs no switch
//   bursts, gap  a client's one connection does its work `bursts` times, each on a new stream opened `gap`
//                milliseconds after the last one's answer came (the idle trim's workload; a server answers each
//                stream as it comes and needs no switch)
//   sent-packets each connection's sent-packet storage (QuicConnectionConfig::sent_packets, its frame ledger eight
//                records a packet): 0, the default, keeps the engine's for the controller (quic_sent_limits())
//   ack-frequency  1: each end sends min_ack_delay, so each asks the other for its acknowledgement frequency
//                (QuicConnectionConfig::ack_frequency, draft-ietf-quic-ack-frequency-14); 0, the default, neither
//   receive-timestamps N (1 to kQuicMaxReceiveTimestamps): each end asks for N receive timestamps an ACK frame
//                (draft-ietf-quic-receive-ts-04), so each reports them and reads the other's, and reports `timed`
//                (packets the peer's reports timed) and `timestamps_refused` (reports section 7.3 refused); 0, the
//                default, neither
//   receive-buffer the socket's receive buffer asked of the host (UdpOptions::receive_buffer_bytes): by default the
//                engine's, the most the host grants, as msquic's socket asks (INT32_MAX); 0 keeps the host's default
//   guarded      N (1 to kIceMaxSessions, one connection): each end's socket is shared with STUN (RFC 9443) and an
//                IceHost holds N ICE sessions on it, the last paired with the other end's last; the client opens its
//                connection on the selected pair once ICE completed, and each QUIC host is guarded by its IceHost
//                (QuicHost::guard_paths), so every datagram asks for RFC 7675 consent: the first past N - 1 sessions
//                that never pair, the rest the session its hint names. 0, the default: a plain socket, no ICE
//   open-sockets N (0 to kMaxSetSockets - 1, not guarded): each end's socket set holds N more open sockets after its
//                own, bound alike to the loopback and idle, so every wait of the loop is the set's wait on N + 1
//                sockets rather than the one socket's own; 0, the default: the socket alone
//   free-slots   N (0 to kMaxSetSockets - 1 - open-sockets): each end's socket set holds N closed sockets after its
//                open ones, free slots (S84 decision 7) its loop looks at once a turn and its waits leave out, shared
//                with STUN when guarded; 0, the default: none
//   watch        1 (guarded only): each end's IceHost holds a HostAddressWatch on the host's own notices (netlink,
//                the IP helper's event, a routing socket), so every wait of the loop is the set's wait on its sockets
//                and the watch's handle (IoLoop::wait); 0, the default: no watch, the sockets alone
//   relay-paths  1 (guarded only): each QUIC host takes its IceHost as its relay (QuicHost::relay_paths, S92), which
//                holds no TURN allocation, so the connection's direct datagrams take the room a relay's header would
//                and a held socket asks for the relayed sockets under it; 0, the default: no relay
//   turn         N (a guarded end with relay-paths): the end's IceHost relays through the TURN server listening on
//                127.0.0.1:N (the `turn` role's), as turn_users.hpp's first user, and every session of it uses the one
//                allocation (S89); 0, the default: no TURN server. A relaying server is relay-only: once bound it
//                prints `port=N`, gathers, prints its paired session's relayed candidate as an SDP line
//                (`a=candidate:...`, RFC 8839 section 5.1) and reads the client's from its standard input, the
//                signalling that tells the server's relay whom to permit (a TURN server relays nothing from a peer
//                without a permission, RFC 8656 section 9), then serves
//   relay-only   with turn, 1 (the default): the paired session offers no host candidate, only the relayed one the
//                server gives it, so ICE selects the relayed pair and the connection runs through the TURN server as
//                ChannelData (S92), a Send indication until its channel is bound; 0: it offers its host candidate too,
//                so ICE selects the direct pair and the connection runs there while the allocation stands
//   relay-df     with turn, 1 (the default): the allocation asks for DONT-FRAGMENT (TurnClientConfig::dont_fragment),
//                which the server takes where its host can set DF, so a relayed path searches its MTU by Send
//                indications carrying it (S92 decision 2); 0: it does not, and a relayed path stays at the size both
//                legs carry, unprobed
//   peer-candidate (a guarded client without turn): the server's candidate, an SDP candidate line a relaying server
//                printed, in place of the host candidate on 127.0.0.1:port; the client prints its own host candidate
//                as an SDP line before its ICE starts, for the server's standard input
//   role turn    S85's TURN server (TurnServerHost) on 127.0.0.1:port, relaying between loopback addresses for
//                turn_users.hpp's users, until its standard input closes; it prints `port=N` once bound, then its
//                counters: datagrams `received` (listener and relayed sockets), `sent` and `send_dropped`, those it
//                `truncated`, the `trains` its sockets joined, and the relayed sockets it opened (`relays_opened`)
//   coalesce     with role turn, 1 (the default): the server's sockets join each sender's datagrams into trains where
//                the host can (TurnHostConfig::coalesce_receive); 0: they read a datagram a slot
//
// The report, one `name=value` per line on standard output once the run has ended: `connections` that closed,
// `established` among them, `bytes_received` and `bytes_sent` on the streams, the `exchanges` done (a client's answers
// read, a server's streams answered), the `allocations` the closed connections took once their second exchange had
// ended (QuicConnection::buffer_allocations: a buffer or table retaken after an idle trim counts; the first exchange's
// turn may still write the server's session ticket, which takes its CRYPTO buffer once), the exchanges after the second
// an end began `trimmed` (its streams' buffers given back by the idle trim, so its stream takes new ones), those it
// began once the trim was `due` (idle twice three probe timeouts), the untrimmed among them (`missed`), what decided
// `due` (`probe_least_ns`, the least probe period such a burst began with, 0 for none; `idle_most_ns`, the longest
// idle before one), the congestion
// controller's `host_turn_ns`, `train_cap`, `window`, `slow_start_threshold` (kCongestionMaxWindow while slow start
// lasts) and `reductions`, and the path's `smoothed_rtt_ns`, as the connections closed (each the largest; 0 where it
// measures none), the ACK and PATH_ACK frames they sent (`acks_sent`, their sum), what every established connection
// negotiated (`group`, `cipher`, `version`; `mixed` when two differed), `peak_live`, the most connections live at once
// (a client's started, a server's accepted, and not yet closed), a client's `work_ns` (from its loop's start to its
// last connection's work done, the closing periods after it not counted), a server's Initials it `refused`, the
// socket's `receive_buffer` as the host granted it (SocketFeatures::receive_buffer_bytes), and what the socket handed
// the host and took from it: `datagrams_sent` and `send_messages`, `datagrams_received` and `receive_messages`, a
// message being one datagram or one segmented or coalesced train (one buffer the host's stack carries whole on Linux),
// and the loop's `waits` for its next event, the `wait_timeouts` among them that no datagram ended, and the time they
// asked for (`wait_asked_ns`) and took (`wait_ns`), with the open sockets of the set each waited on, summed
// (`wait_sockets`), and those that also waited on a guarded end's host address watch (`wait_handles`): an end idle
// while the other works. Why a connection ended
// unestablished goes to standard error. A guarded end adds the connections its host `guarded`, the datagrams it refused
// for want of consent (`consent_refused`), the STUN datagrams its loop handed the IceHost (`multiplexed`) and those it
// dropped as neither STUN nor QUIC (`foreign`), whether its connection is on a relayed socket
// (`relayed_path`, 1 or 0) and whether the allocation under it took DONT-FRAGMENT (`relay_df`, 1 or 0; 0 on a direct
// path), with a watch whether it took the host's notices (`watching`, 1 or 0), the reads (`watch_reads`) and the
// bases its IceHost lost (`bases_lost`), and its IceHost's relayed counters: QUIC datagrams wrapped as ChannelData
// (`relayed_wrapped`), sent as Send indications (`relayed_indicated`), sent as path MTU probes carrying DONT-FRAGMENT
// (`relayed_probes`) or dropped for want of a route (`relayed_dropped`), and a peer's QUIC unwrapped from the relay
// (`relayed_quic`). The CPU time and memory are the driver's to measure.

#include "../turn_users.hpp"
#include "interop_echo.hpp"

#include <crd/containers/span.hpp>
#include <crd/containers/string_view.hpp>
#include <crd/core/types.hpp>
#include <crd/crypto/provider.hpp>
#include <crd/crypto/quic.hpp>
#include <crd/crypto/tls.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/net/connection_table.hpp>
#include <crd/net/host_watch.hpp>
#include <crd/net/ice.hpp>
#include <crd/net/ice_host.hpp>
#include <crd/net/ice_sdp.hpp>
#include <crd/net/ingress.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/quic_client.hpp>
#include <crd/net/quic_recovery.hpp>
#include <crd/net/quic_server.hpp>
#include <crd/net/turn_host.hpp>
#include <crd/net/udp.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>

namespace
{
using namespace crd::crypto;
using namespace crd::net;
using namespace crd_net_interop;

constexpr u64 kRunNs = 300000000000U;
constexpr u64 kMaxWaitNs = 10000000U;
constexpr u64 kMaxGapMs = 10000U;    // a third of the idle timeout
constexpr u64 kIceNs = 10000000000U; // a guarded end's gathering, and a guarded client's ICE, complete within it
// Live connections at most, closing ones included: a full server refuses a new one (CONNECTION_REFUSED), and each
// closing one holds its slot for three PTOs (RFC 9000 section 10.2), about a tenth of a second at the board's rates.
constexpr u32 kSlots = 4096U;
constexpr u32 kRoutes = 8192U;
constexpr u8 kResetKey[kQuicResetKeyBytes] = {0x5E, 0x5F};
constexpr u8 kTokenKey[kQuicTokenKeyBytes] = {0x10, 0x11, 0x12};
constexpr StringView kProtocols[] = {"cerid-interop"};
constexpr StringView kServerName = "cerid.test";
constexpr AlgorithmId kSignatures[] = {AlgorithmId::Ed25519};
constexpr u32 kVersions[] = {static_cast<u32>(QuicVersion::V1)};
constexpr usize kClientCidBytes = 8U;
constexpr usize kChunkBytes = 65536U;
constexpr u8 kFill[kChunkBytes] = {};

struct Options
{
    bool client = false;
    bool turn = false;         // the TURN server's role
    bool turn_coalesce = true; // with it: its sockets join trains (TurnHostConfig::coalesce_receive)
    u64 port = 0U;
    u8 seed[32] = {};
    AlgorithmId group = AlgorithmId::X25519;
    u64 connections = 0U;
    u64 parallel = 1U;
    u64 bytes = 0U;
    u64 window = 1U << 20U;
    bool offload = true;
    bool hold = false;
    u64 bursts = 1U;
    u64 gap_ns = 0U;
    u64 sent_packets = 0U; // 0: QuicConnectionConfig's
    bool tune = true;
    bool ack_frequency = false;
    u64 receive_timestamps = 0U; // asked for an ACK frame; 0: none
    u64 receive_buffer = kMostSocketBuffer;
    u64 congestion_version = kCongestionInterfaceVersion; // an earlier one runs as a policy of that version would
    u64 guarded = 0U;                                     // ICE sessions on each end's shared socket; 0: none
    u64 open_sockets = 0U;                                // idle open sockets after the end's own in its set
    u64 free_slots = 0U;                                  // closed sockets after those
    bool relay_paths = false;                             // the guarded hosts take their IceHost as their relay
    bool watch = false;                                   // the guarded hosts' IceHosts watch the host's addresses
    u64 turn_port = 0U;                                   // a guarded end's TURN server; 0: none
    bool relay_only = true;                               // with one: the paired session offers no host candidate
    bool relay_df = true;                                 // with one: the allocation asks for DONT-FRAGMENT
    bool signalled = false;                               // a client told the server's candidate (--peer-candidate)
    IceCandidate peer;                                    // with it: that candidate
};

// One live connection's place in the work, by its slot.
struct Work
{
    QuicHandle handle;
    u64 stream = 0U;     // the stream of the exchange under way: client-initiated bidirectional, 0 first
    bool opened = false; // a client opened it, a server saw it
    bool fin_read = false;
    bool fin_sent = false;
    bool done = false; // its work is done: closing, or held open
    bool closing = false;
    u64 sent = 0U;
    u64 exchanges = 0U;
    u64 due_ns = 0U;      // a client opens the next exchange's stream from then on
    u32 allocations = 0U; // the connection's buffer_allocations() when its second exchange ended
    u64 ended_ns = 0U;    // when the last exchange ended
    bool bare = false;    // a server's streams held no buffer in a turn since then
};

class Board final : public QuicServerEvents, public QuicClientEvents
{
public:
    explicit Board(const Options& options) noexcept : m_options(options) {}

    void on_accept(QuicHandle handle, QuicConnection&, const Endpoint&) noexcept override { open(handle); }
    void on_restart(QuicHandle, QuicConnection&) noexcept override {}

    void on_service(QuicHandle handle, QuicConnection& connection, u64 now_ns) noexcept override
    {
        Work& work = m_work[handle.slot];
        if (work.closing || connection.state() != QuicConnectionState::Established)
        {
            return;
        }
        QuicStreamSet& set = connection.streams();
        if (m_options.client && !work.opened && !work.done && now_ns >= work.due_ns)
        {
            // Refused while the server's MAX_STREAMS has not come back; its arrival serves the connection again. With
            // one stream at a time, a closed stream's slot holds no buffer only once the idle trim gave it back.
            const bool kept = set.buffer_bytes() != 0U;
            work.opened = set.open(true, work.stream) == QuicStreamError::None;
            begin_burst(work, connection, !kept, now_ns);
        }
        else if (!m_options.client && !work.opened)
        {
            // The trim runs in a service of its own (its timer's), so an idle turn sees what it gave back; the turn
            // the next stream arrives in has taken that stream's buffer already.
            work.opened = set.recv_state(work.stream) != QuicRecvState::None;
            begin_burst(work, connection, work.bare, now_ns);
            work.bare = work.bare || (!work.opened && set.buffer_bytes() == 0U);
        }
        if (work.opened)
        {
            serve(work, set);
        }
        // serve() reads and writes by state; the events are taken so an ended stream's slot closes.
        QuicStreamEvent event;
        while (set.poll(event))
        {
        }
        if (!work.done && (m_options.client ? work.fin_read : work.fin_sent))
        {
            next_exchange(handle, connection, work, now_ns);
        }
        if (m_options.client && work.done && (!m_options.hold || m_released) && !work.closing)
        {
            work.closing = true;
            connection.close(0U, {}, now_ns);
        }
    }

    void on_closed(QuicHandle handle, const QuicConnection& connection) noexcept override
    {
        count(connection);
        // The controller as the connection left it: the host turn it measured and the train cap it learned.
        const CongestionState congestion = connection.congestion().state();
        m_host_turn_ns = congestion.host_turn_ns > m_host_turn_ns ? congestion.host_turn_ns : m_host_turn_ns;
        m_train_cap = congestion.train_cap > m_train_cap ? congestion.train_cap : m_train_cap;
        m_window = congestion.window > m_window ? congestion.window : m_window;
        m_threshold = congestion.slow_start_threshold > m_threshold ? congestion.slow_start_threshold : m_threshold;
        m_reductions = congestion.reductions > m_reductions ? congestion.reductions : m_reductions;
        m_acks_sent += connection.counters().acks_sent;
        m_timed += connection.counters().receive_timestamps;
        m_timestamps_refused += connection.counters().timestamps_refused;
        const u64 smoothed = connection.recovery().rtt().smoothed_ns;
        m_smoothed_rtt_ns = smoothed > m_smoothed_rtt_ns ? smoothed : m_smoothed_rtt_ns;
        Work& work = m_work[handle.slot];
        m_allocations += work.exchanges >= 2U ? connection.buffer_allocations() - work.allocations : 0U;
        finish(work);
        ++m_closed;
        m_work[handle.slot] = {};
    }

    [[nodiscard]] bool done() const noexcept { return m_closed >= m_options.connections; }
    // Whether the loop has work before its next event: a connection to start, or a holding client's to close.
    [[nodiscard]] bool pending() const noexcept { return may_start() || release_due(); }
    // A holding client's connections have all done their work and stay open.
    [[nodiscard]] bool release_due() const noexcept
    {
        return m_options.hold && !m_released && m_finished >= m_options.connections;
    }
    // Whether a client starts another connection now: `parallel` are under way at most, closing ones (which hold their
    // slots for three PTOs, RFC 9000 section 10.2) not counted.
    [[nodiscard]] bool may_start() const noexcept
    {
        return m_options.client && m_started < m_options.connections && m_started - m_finished < m_options.parallel &&
               m_started - m_closed < kSlots;
    }
    void start(QuicHandle handle) noexcept
    {
        ++m_started;
        open(handle);
    }
    // A client's loop starts at `now_ns`: its work time runs from here.
    void begin(u64 now_ns) noexcept { m_begin_ns = now_ns; }
    // When a client's next exchange is due (kNeverNs for none); take_due() hands its connection to wake once.
    [[nodiscard]] u64 due_ns() const noexcept { return m_due_ns; }
    [[nodiscard]] bool take_due(u64 now_ns, QuicHandle& handle) noexcept
    {
        if (now_ns < m_due_ns)
        {
            return false;
        }
        handle = m_due;
        m_due_ns = kNeverNs;
        return true;
    }
    // A holding client closes its connections: each is served in the host's next turn, and closes there.
    void release(QuicHost& host) noexcept
    {
        m_released = true;
        for (const Work& work : m_work)
        {
            if (work.done && !work.closing)
            {
                host.wake(work.handle);
            }
        }
    }

    void report() const noexcept
    {
        std::printf("connections=%llu\nestablished=%llu\nbytes_received=%llu\nbytes_sent=%llu\n",
                    static_cast<unsigned long long>(m_closed), static_cast<unsigned long long>(m_established),
                    static_cast<unsigned long long>(m_received), static_cast<unsigned long long>(m_sent));
        const char* const version = m_version == 1U ? "1" : "other";
        std::printf("group=%s\ncipher=%s\nversion=%s\npeak_live=%llu\n", m_mixed ? "mixed" : group_name(m_group),
                    m_mixed ? "mixed" : cipher_name(m_cipher), m_mixed ? "mixed" : version,
                    static_cast<unsigned long long>(m_peak_live));
        std::printf("exchanges=%llu\nallocations=%llu\ntrimmed=%llu\ndue=%llu\nmissed=%llu\n",
                    static_cast<unsigned long long>(m_exchanges), static_cast<unsigned long long>(m_allocations),
                    static_cast<unsigned long long>(m_trimmed), static_cast<unsigned long long>(m_trim_due),
                    static_cast<unsigned long long>(m_trim_missed));
        std::printf("probe_least_ns=%llu\nidle_most_ns=%llu\n",
                    static_cast<unsigned long long>(m_probe_least_ns == kNeverNs ? 0U : m_probe_least_ns),
                    static_cast<unsigned long long>(m_idle_most_ns));
        std::printf("host_turn_ns=%llu\ntrain_cap=%llu\nwindow=%llu\nslow_start_threshold=%llu\nreductions=%llu\n",
                    static_cast<unsigned long long>(m_host_turn_ns), static_cast<unsigned long long>(m_train_cap),
                    static_cast<unsigned long long>(m_window), static_cast<unsigned long long>(m_threshold),
                    static_cast<unsigned long long>(m_reductions));
        std::printf("smoothed_rtt_ns=%llu\nacks_sent=%llu\n", static_cast<unsigned long long>(m_smoothed_rtt_ns),
                    static_cast<unsigned long long>(m_acks_sent));
        if (m_options.receive_timestamps != 0U)
        {
            std::printf("timed=%llu\ntimestamps_refused=%llu\n", static_cast<unsigned long long>(m_timed),
                        static_cast<unsigned long long>(m_timestamps_refused));
        }
        if (m_options.client)
        {
            std::printf("work_ns=%llu\n", static_cast<unsigned long long>(m_work_ns));
        }
        std::fflush(stdout);
    }

private:
    // A closed connection whose handshake finished joins the report: a server may read the client's Finished and its
    // close in one datagram, so it never serves the connection established.
    void count(const QuicConnection& connection) noexcept
    {
        const TlsState state = connection.handshake().state();
        if (state != TlsState::Established && state != TlsState::Closed)
        {
            // Why a connection ended unestablished, on standard error for the driver's failure message.
            const QuicCloseInfo& close = connection.close_info();
            std::fprintf(stderr,
                         "unestablished: tls=%u local=%d application=%d idle=%d reset=%d code=%llu frame=%llu\n",
                         static_cast<unsigned>(state), close.local ? 1 : 0, close.application ? 1 : 0,
                         close.idle ? 1 : 0, close.stateless_reset ? 1 : 0,
                         static_cast<unsigned long long>(close.error_code),
                         static_cast<unsigned long long>(close.frame_type));
            return;
        }
        const AlgorithmId group = connection.handshake().group();
        const AlgorithmId cipher = connection.handshake().aead();
        const u32 version = static_cast<u32>(connection.version());
        if (m_established != 0U && (group != m_group || cipher != m_cipher || version != m_version))
        {
            m_mixed = true;
        }
        m_group = group;
        m_cipher = cipher;
        m_version = version;
        ++m_established;
    }

    // A connection a client started or a server accepted, live until on_closed.
    void open(QuicHandle handle) noexcept
    {
        m_work[handle.slot] = {};
        m_work[handle.slot].handle = handle;
        ++m_opened;
        const u64 live = m_opened - m_closed;
        m_peak_live = live > m_peak_live ? live : m_peak_live;
    }

    // A burst after the second (as `allocations` counts) began at this end, `trimmed` when its streams held no buffer
    // as it began. The trim was due once the end had been idle, since its exchange ended, twice its horizon (three
    // probe timeouts, which no packet moves while it is idle): its last ack-eliciting packet follows that end by at
    // most the peer's delayed acknowledgement and a round trip, which the probe timeout holds (max_ack_delay, and a
    // late one's RTT sample).
    void begin_burst(const Work& work, const QuicConnection& connection, bool trimmed, u64 now_ns) noexcept
    {
        if (!work.opened || work.exchanges < 2U)
        {
            return;
        }
        const u64 probe_ns = connection.recovery().largest_probe_period_ns();
        const u64 idle_ns = now_ns - work.ended_ns;
        const bool due = probe_ns <= idle_ns / 6U;
        m_probe_least_ns = probe_ns < m_probe_least_ns ? probe_ns : m_probe_least_ns;
        m_idle_most_ns = idle_ns > m_idle_most_ns ? idle_ns : m_idle_most_ns;
        m_trimmed += trimmed ? 1U : 0U;
        m_trim_due += due ? 1U : 0U;
        m_trim_missed += due && !trimmed ? 1U : 0U;
    }

    // Its place among the `parallel` under way is free.
    void finish(Work& work) noexcept
    {
        m_finished += work.done ? 0U : 1U;
        work.done = true;
    }

    // An exchange ended (a client's answer read, a server's stream answered): a client is done after `bursts` of them
    // or opens the next one's stream `gap` later, which the loop wakes it for; a server waits for the next stream.
    void next_exchange(QuicHandle handle, const QuicConnection& connection, Work& work, u64 now_ns) noexcept
    {
        work.allocations = work.exchanges == 1U ? connection.buffer_allocations() : work.allocations;
        ++work.exchanges;
        ++m_exchanges;
        if (m_options.client && work.exchanges >= m_options.bursts)
        {
            finish(work);
            // The work ends here: each connection's closing period (three probe timeouts, RFC 9000 section 10.2)
            // grows with the round trip the transfer left, and carries none of it.
            m_work_ns = (m_finished == m_options.connections) ? now_ns - m_begin_ns : m_work_ns;
            return;
        }
        work.stream += 4U; // the next client-initiated bidirectional stream (RFC 9000 section 2.1)
        work.opened = false;
        work.bare = false;
        work.ended_ns = now_ns;
        work.fin_read = false;
        work.fin_sent = false;
        work.sent = 0U;
        if (m_options.client)
        {
            work.due_ns = now_ns + m_options.gap_ns;
            m_due_ns = work.due_ns;
            m_due = handle;
        }
    }

    // Reads the exchange's stream to its end, counting; a client writes its bytes and FIN, a server its FIN once the
    // client's came.
    void serve(Work& work, QuicStreamSet& set) noexcept
    {
        while (!work.fin_read)
        {
            const QuicStreamRead piece = set.peek(work.stream);
            const usize size = piece.data.size();
            if ((size == 0U && !piece.fin) || set.consume(work.stream, size) != QuicStreamError::None)
            {
                break;
            }
            m_received += size;
            work.fin_read = piece.fin;
        }
        const bool may_end = m_options.client || work.fin_read;
        const u64 goal = m_options.client ? m_options.bytes : 0U;
        while (!work.fin_sent && may_end)
        {
            const u64 left = goal - work.sent;
            const usize want = left < kChunkBytes ? static_cast<usize>(left) : kChunkBytes;
            usize taken = 0U;
            if (set.write(work.stream, ConstSpan<u8>(kFill, want), want == left, taken) != QuicStreamError::None)
            {
                break;
            }
            work.sent += taken;
            m_sent += taken;
            work.fin_sent = taken == want && want == left;
            if (taken < want || want == 0U)
            {
                break;
            }
        }
    }

    Options m_options;
    Work m_work[kSlots] = {};
    u64 m_started = 0U;
    u64 m_opened = 0U;
    u64 m_peak_live = 0U;
    u64 m_finished = 0U;
    u64 m_closed = 0U;
    u64 m_established = 0U;
    u64 m_received = 0U;
    u64 m_sent = 0U;
    u64 m_exchanges = 0U;
    u64 m_allocations = 0U;
    u64 m_trimmed = 0U;
    u64 m_trim_due = 0U;    // bursts that began once the idle trim was due (begin_burst)
    u64 m_trim_missed = 0U; // among them, those that began untrimmed
    // What decided `due` (begin_burst): the least probe period a counted burst began with, the longest idle before one.
    u64 m_probe_least_ns = kNeverNs;
    u64 m_idle_most_ns = 0U;
    u64 m_host_turn_ns = 0U; // the largest among the closed connections'
    u64 m_train_cap = 0U;
    u64 m_window = 0U;
    u64 m_threshold = 0U;
    u64 m_reductions = 0U;
    u64 m_acks_sent = 0U;
    u64 m_timed = 0U;              // packets the peer's receive timestamps timed
    u64 m_timestamps_refused = 0U; // the peer's reports refused as implausible
    u64 m_smoothed_rtt_ns = 0U;
    u64 m_begin_ns = 0U; // a client's loop start (begin())
    u64 m_work_ns = 0U;  // and its time to the last connection's work done
    u64 m_due_ns = kNeverNs;
    QuicHandle m_due;
    AlgorithmId m_group{};
    AlgorithmId m_cipher{};
    u32 m_version = 0U;
    bool m_mixed = false;
    bool m_released = false; // a holding client closed its connections
};

QuicConnectionConfig connection_config(const Options& options, const TlsContext& context)
{
    QuicConnectionConfig config;
    config.side = options.client ? QuicSide::Client : QuicSide::Server;
    config.version = QuicVersion::V1;
    config.versions = ConstSpan<u32>(kVersions);
    config.tls = &context;
    config.parameters.max_idle_timeout = 30000U;
    config.streams.peer_bidi = 1U;
    config.streams.local_bidi = 1U;
    // The stream window doubles as the reader keeps up, the send buffer when it held the stream.
    u64 most = options.window;
    if (options.tune)
    {
        most = (options.window * 16U < kQuicMaxStreamBuffer) ? options.window * 16U : kQuicMaxStreamBuffer;
    }
    config.streams.receive_bytes = static_cast<u32>(most);
    config.streams.send_bytes = static_cast<u32>(options.window);
    config.streams.send_max_bytes = options.tune ? static_cast<u32>(most) : 0U;
    config.streams.stream_window = static_cast<u32>(options.window);
    config.streams.connection_window = options.window * 16U;
    config.streams.connection_max_window = options.window * 16U;
    if (options.sent_packets != 0U)
    {
        config.sent_packets = static_cast<u32>(options.sent_packets);
        config.sent_frames = static_cast<u32>(options.sent_packets * 8U); // the defaults' eight frames a packet
    }
    config.ack_frequency = options.ack_frequency;
    config.parameters.max_receive_timestamps_per_ack = options.receive_timestamps;
    config.grease_quic_bit = options.guarded == 0U; // never on a socket shared with STUN (RFC 9443 section 3)
    config.congestion.version = static_cast<u32>(options.congestion_version);
    return config;
}

// The loop's waits for its next event: how many, how many its timeout ended, the time they asked for and took, the
// open sockets of the set they waited on, summed (the set's own wait once two are open), and how many also waited on
// the multiplex handler's wait handle (a guarded end's host address watch).
struct Waits
{
    u64 count = 0U;
    u64 timeouts = 0U;
    u64 asked_ns = 0U;
    u64 taken_ns = 0U;
    u64 sockets = 0U;
    u64 handles = 0U;
};

// One wait of the loop's, as IoLoop::wait waits: on the set and on `multiplex`'s wait handles (null: none), whose
// on_wake() a ready handle calls. True when a datagram is waiting.
bool wait_turn(const SocketSet& sockets, MultiplexHandler* multiplex, u64 timeout_ns, u64& handles) noexcept
{
    u64 also[kMaxWaitAlso] = {};
    u32 others = 0U;
    if (multiplex != nullptr)
    {
        others = multiplex->wait_handles(crd::containers::Span<u64>(also, kMaxWaitAlso));
    }
    for (u32 index = 0U; index < others; ++index)
    {
        handles += (also[index] != kNoWaitHandle) ? 1U : 0U;
    }
    u32 woken = 0U;
    const bool readable = sockets.wait_readable(timeout_ns, ConstSpan<u64>(also, others), woken);
    if (woken != 0U)
    {
        multiplex->on_wake(woken);
    }
    return readable;
}

// Turns the loop until the board is done, starting a client's connections as earlier ones finish (and closing a holding
// client's once all have): a turn that freed a place starts the next connection before any wait.
template <typename Start>
int drive(const HostClock& clock, const SocketSet& sockets, IoLoop& loop, MultiplexHandler* multiplex,
          const Board& board, const Start& start, Waits& waits)
{
    const u64 deadline = clock.monotonic_ns() + kRunNs;
    while (!board.done())
    {
        if (!start(clock.monotonic_ns()))
        {
            return 1;
        }
        const u64 polled = loop.poll();
        const u64 next = polled < board.due_ns() ? polled : board.due_ns();
        const u64 now = clock.monotonic_ns();
        if (now >= deadline)
        {
            std::fputs("crd-quic-board: the run outlasted its deadline\n", stderr);
            return 1;
        }
        if (next > now && !board.pending())
        {
            const u64 asked = next - now < kMaxWaitNs ? next - now : kMaxWaitNs;
            for (u32 index = 0U; index < sockets.size(); ++index)
            {
                waits.sockets += sockets[index].is_open() ? 1U : 0U;
            }
            const bool readable = wait_turn(sockets, multiplex, asked, waits.handles);
            ++waits.count;
            waits.timeouts += readable ? 0U : 1U;
            waits.asked_ns += asked;
            waits.taken_ns += clock.monotonic_ns() - now;
        }
    }
    return 0;
}

// The loop's waits, then the socket's datagrams and messages each way: a train counts as one message of its datagrams.
void report_loop(const UdpSocket& socket, const IoLoop& loop, const Waits& waits) noexcept
{
    std::printf("waits=%llu\nwait_timeouts=%llu\nwait_asked_ns=%llu\nwait_ns=%llu\nwait_sockets=%llu\n"
                "wait_handles=%llu\n",
                static_cast<unsigned long long>(waits.count), static_cast<unsigned long long>(waits.timeouts),
                static_cast<unsigned long long>(waits.asked_ns), static_cast<unsigned long long>(waits.taken_ns),
                static_cast<unsigned long long>(waits.sockets), static_cast<unsigned long long>(waits.handles));
    const OffloadCounters& offloads = socket.offload_counters();
    const u64 sent = socket.sends_taken();
    const u64 received = loop.counters().received;
    const u64 sent_messages = sent - offloads.train_datagrams_sent + offloads.trains_sent;
    const u64 received_messages = received - offloads.train_datagrams_received + offloads.trains_received;
    std::printf("receive_buffer=%u\n", static_cast<unsigned>(socket.features().receive_buffer_bytes));
    std::printf("datagrams_sent=%llu\nsend_messages=%llu\ndatagrams_received=%llu\nreceive_messages=%llu\n",
                static_cast<unsigned long long>(sent), static_cast<unsigned long long>(sent_messages),
                static_cast<unsigned long long>(received), static_cast<unsigned long long>(received_messages));
    std::fflush(stdout);
}

bool open_socket(const Options& options, u64 port, UdpSocket& socket) noexcept
{
    UdpOptions udp;
    udp.bind = Endpoint{IpAddress::v4(127, 0, 0, 1), static_cast<crd::u16>(port)};
    udp.segment_send = options.offload;
    udp.coalesce_receive = options.offload;
    udp.receive_buffer_bytes =
        static_cast<u32>(options.receive_buffer < kMostSocketBuffer ? options.receive_buffer : kMostSocketBuffer);
    SocketError error = SocketError::Failed;
    socket = UdpSocket::open(udp, error);
    return error == SocketError::None;
}

// An end's socket set: its socket, the idle open sockets `--open-sockets` asks for, then the free slots `--free-slots`
// asks for, closed.
struct EndSockets
{
    UdpSocket socket;
    UdpSocket slots[kMaxSetSockets - 1U];

    // The end's socket on `port`, then its idle ones on any port.
    [[nodiscard]] bool open(const Options& options, u64 port) noexcept
    {
        bool opened = open_socket(options, port, socket);
        for (u64 slot = 0U; opened && slot < options.open_sockets; ++slot)
        {
            opened = open_socket(options, 0U, slots[slot]);
        }
        return opened;
    }

    [[nodiscard]] SocketSet set(const Options& options) noexcept
    {
        DatagramSocket* list[kMaxSetSockets] = {&socket};
        for (u32 slot = 1U; slot < kMaxSetSockets; ++slot)
        {
            list[slot] = &slots[slot - 1U];
        }
        return SocketSet(ConstSpan<DatagramSocket*>(list, 1U + options.open_sockets + options.free_slots));
    }
};

// A guarded end's reachability (--guarded N): an IceHost on the end's socket with N sessions, each an agent on the
// socket's host candidate, the last paired with the other end's last. Every agent's credentials come from a fixed seed
// of its end and index, so each end derives the other's paired agent, as signalling would carry it: the client takes
// the server's credentials and host candidate, the server the client's credentials, and learns its candidate from the
// checks (peer reflexive, RFC 8445 section 7.3.1.3). The other N - 1 agents have no remote candidate: they never
// pair, and a connection's first consent question walks past them (IceHost::granted). With a TURN server (--turn) the
// host relays through it, its agents' permits the host's; a relay-only paired session offers no host candidate, and
// its candidates end once the relay gathered its relayed one, which a direct server learns from its checks alike. A
// relaying server's relayed candidate and its client's host candidate are signalled (signal(), remote()): its relay
// permits only a peer its agent was told of.
class Reach final : public IceHostEvents
{
public:
    Reach(crd::memory::IAllocator& allocator, const SocketSet& sockets, const UdpSocket& socket, bool client,
          const Options& options, const TransportClock& clock)
        : m_turn(turn_entry(options)), m_watch(HostWatchConfig{.notices = options.watch}), m_watched(options.watch),
          m_host(allocator, sockets, *this, host_config(options, m_turn, m_watched ? &m_watch : nullptr, clock))
    {
        const u64 sessions = options.guarded;
        IceGathered host;
        host.address = socket.local_endpoint();
        host.base = host.address;
        const bool relay_only = options.turn_port != 0U && options.relay_only;
        for (u64 index = 0U; index < sessions; ++index)
        {
            const bool paired = index + 1U == sessions;
            m_agents[index] = agent(client, index, m_seeds[index], m_host.permits());
            const ConstSpan<IceGathered> offered =
                (paired && relay_only) ? ConstSpan<IceGathered>() : ConstSpan<IceGathered>(&host, 1U);
            m_adding_paired = paired; // its host candidate is signalled from add()
            const crd::isize added =
                m_agents[index]->ready() ? m_host.add(IceSession{m_agents[index].get(), nullptr}, offered) : -1;
            m_adding_paired = false;
            if (added < 0)
            {
                return;
            }
            m_paired_session = static_cast<u32>(added);
            // A relaying paired session's candidates end once its relayed one came (end_candidates()).
            if (!paired || options.turn_port == 0U)
            {
                m_agents[index]->end_of_local_candidates();
            }
        }
        u8 seed[kPrfKeyBytes] = {};
        const std::unique_ptr<IceAgent> peer = agent(!client, sessions - 1U, seed, nullptr);
        IceAgent& paired = *m_agents[sessions - 1U];
        m_paired = &paired;
        if (!peer->ready() || !paired.set_remote_credentials(peer->local_ufrag(), peer->local_password()))
        {
            return;
        }
        if (client)
        {
            IceGathered server;
            server.address = Endpoint{IpAddress::v4(127, 0, 0, 1), static_cast<crd::u16>(options.port)};
            server.base = server.address;
            IceCandidate candidate = options.peer;
            if (!(options.signalled || peer->add_local(server, candidate)) || !remote(candidate))
            {
                return;
            }
        }
        m_ended = options.turn_port == 0U;
        m_ready = m_host.ready() && (options.turn_port == 0U || m_host.relay() != nullptr);
    }

    [[nodiscard]] bool ready() const noexcept { return m_ready; }
    // The paired session's local candidates ended: at once without a relay, once gathered with one.
    [[nodiscard]] bool ended() const noexcept { return m_ended; }
    [[nodiscard]] IceHost& host() noexcept { return m_host; }
    [[nodiscard]] const IceHost& host() const noexcept { return m_host; }
    // The host's watch (--watch), null without one.
    [[nodiscard]] const HostAddressWatch* watch() const noexcept { return m_watched ? &m_watch : nullptr; }
    [[nodiscard]] const IceAgent& paired() const noexcept { return *m_paired; }

    // The allocation under the paired session's selected pair: its relayed base's TURN client, null for a direct one.
    [[nodiscard]] const TurnClient* allocation() const noexcept
    {
        Endpoint base;
        Endpoint remote;
        return (m_host.relay() != nullptr && m_paired->selected(base, remote)) ? m_host.relay()->client(base) : nullptr;
    }

    // Whether the paired session's selected pair is on a relayed socket (its relayed base's, never the set's).
    [[nodiscard]] bool relayed() const noexcept
    {
        Endpoint base;
        Endpoint remote;
        const crd::isize socket = m_paired->selected(base, remote) ? m_host.socket_of(base) : -1;
        return socket >= 0 && is_relayed_socket(static_cast<u32>(socket));
    }

    // The paired session's remote candidate, its only one: false when the agent refuses it.
    [[nodiscard]] bool remote(const IceCandidate& candidate) noexcept
    {
        if (!m_paired->add_remote(candidate))
        {
            return false;
        }
        m_paired->end_of_remote_candidates();
        return true;
    }

    // Prints the paired session's last signalled candidate as an SDP candidate line: false when it signalled none.
    [[nodiscard]] bool signal() const noexcept
    {
        if (m_signal_size == 0U)
        {
            return false;
        }
        std::printf("a=%.*s\n", static_cast<int>(m_signal_size), m_signal);
        std::fflush(stdout);
        return true;
    }

    // A relaying paired session's local candidates end once the host gathered them, between the loop's turns.
    void end_candidates() noexcept
    {
        if (m_gathered && !m_ended)
        {
            m_ended = true;
            m_paired->end_of_local_candidates();
        }
    }

    void on_candidate(u32 session, const IceCandidate& candidate, const Endpoint* related) noexcept override
    {
        if (m_adding_paired || session == m_paired_session)
        {
            m_signal_size = write_ice_candidate(candidate, 1U, related, crd::containers::Span<char>(m_signal));
        }
    }
    void on_gathered(u32 session) noexcept override { m_gathered = m_gathered || session == m_paired_session; }
    void on_state(u32, IceState) noexcept override {}

private:
    // The agent of `client`'s end at `index`, from its seed (written to `seed`, which outlives the agent).
    static std::unique_ptr<IceAgent> agent(bool client, u64 index, u8 (&seed)[kPrfKeyBytes], IcePermits* permits)
    {
        seed[0] = client ? 0xC1U : 0x5EU;
        seed[1] = static_cast<u8>(index);
        IceConfig config;
        config.role = client ? IceRole::Controlling : IceRole::Controlled;
        config.entropy_seed = ConstSpan<u8>(seed);
        config.permits = permits;
        return std::make_unique<IceAgent>(config);
    }

    // The TURN server's entry (--turn): its loopback listener, as turn_users.hpp's first user.
    static TurnClientConfig turn_entry(const Options& options) noexcept
    {
        TurnClientConfig entry;
        entry.server = Endpoint{IpAddress::v4(127, 0, 0, 1), static_cast<crd::u16>(options.turn_port)};
        entry.stun.mechanism = StunMechanism::LongTerm;
        entry.stun.username = crd::net::testing::text(crd::net::testing::Users::kNames[0]);
        entry.stun.password = crd::net::testing::text(crd::net::testing::Users::kPasswords[0]);
        entry.dont_fragment = options.relay_df;
        return entry;
    }

    // The host's configuration: watching the host's addresses through `watch` (null: none), and relaying through
    // `turn` when the end has a TURN server.
    static IceHostConfig host_config(const Options& options, const TurnClientConfig& turn, HostAddressWatch* watch,
                                     const TransportClock& clock) noexcept
    {
        IceHostConfig config;
        config.watch = watch;
        if (options.turn_port != 0U)
        {
            config.relay.servers = ConstSpan<TurnClientConfig>(&turn, 1U);
            config.clock = &clock;
        }
        return config;
    }

    // The seeds, the TURN entry, the watch and the agents before the host: a host outlives none of its sessions.
    u8 m_seeds[kIceMaxSessions][kPrfKeyBytes] = {};
    TurnClientConfig m_turn;
    HostAddressWatch m_watch; // asks for no notices when unwatched
    bool m_watched = false;
    std::unique_ptr<IceAgent> m_agents[kIceMaxSessions];
    IceHost m_host;
    IceAgent* m_paired = nullptr;
    u32 m_paired_session = kIceMaxSessions; // none until added
    bool m_adding_paired = false;
    char m_signal[kIceMaxCandidateText] = {};
    usize m_signal_size = 0U;
    bool m_gathered = false;
    bool m_ended = true;
    bool m_ready = false;
};

// The loop's configuration: a guarded end's sockets (no idle open one), its free slots included, are shared with STUN.
IoLoopConfig loop_config(const Options& options) noexcept
{
    IoLoopConfig config;
    config.multiplexed = (options.guarded != 0U) ? (1U << (1U + options.free_slots)) - 1U : 0U;
    return config;
}

// A guarded end's host and loop counters, after report_loop's, then its IceHost's relayed ones, whether its
// connection is on a relayed socket, and whether the allocation under that took DONT-FRAGMENT.
void report_reach(const QuicHostCounters& counters, const IoLoop& loop, const Reach& reach) noexcept
{
    const bool relayed = reach.relayed();
    std::printf("guarded=%llu\nconsent_refused=%llu\nmultiplexed=%llu\nforeign=%llu\n",
                static_cast<unsigned long long>(counters.guarded),
                static_cast<unsigned long long>(counters.consent_refused),
                static_cast<unsigned long long>(loop.counters().multiplexed),
                static_cast<unsigned long long>(loop.counters().foreign));
    const IceHostCounters& relay = reach.host().counters();
    if (const HostAddressWatch* const watch = reach.watch(); watch != nullptr)
    {
        std::printf("watching=%u\nwatch_reads=%llu\nbases_lost=%llu\n", watch->watching() ? 1U : 0U,
                    static_cast<unsigned long long>(watch->counters().reads),
                    static_cast<unsigned long long>(relay.bases_lost));
    }
    const TurnClient* const allocation = relayed ? reach.allocation() : nullptr;
    std::printf("relay_df=%u\n", (allocation != nullptr && allocation->dont_fragment()) ? 1U : 0U);
    std::printf(
        "relayed_path=%u\nrelayed_wrapped=%llu\nrelayed_indicated=%llu\nrelayed_probes=%llu\n"
        "relayed_dropped=%llu\nrelayed_quic=%llu\n",
        relayed ? 1U : 0U, static_cast<unsigned long long>(relay.relayed_wrapped),
        static_cast<unsigned long long>(relay.relayed_indicated), static_cast<unsigned long long>(relay.relayed_probes),
        static_cast<unsigned long long>(relay.relayed_dropped), static_cast<unsigned long long>(relay.relayed_quic));
}

// A guarded end's loop turns before its connections, until `done()` or kIceNs: a relaying paired session's candidates
// end once gathered. False at the deadline.
template <typename Done>
bool serve_ice(const HostClock& clock, const SocketSet& sockets, IoLoop& loop, Reach& reach, const Done& done) noexcept
{
    const u64 deadline = clock.monotonic_ns() + kIceNs;
    while (!done())
    {
        reach.end_candidates();
        const u64 next = loop.poll();
        const u64 now = clock.monotonic_ns();
        if (now >= deadline)
        {
            return false;
        }
        if (next > now)
        {
            u64 handles = 0U;
            static_cast<void>(
                wait_turn(sockets, &reach.host(), next - now < kMaxWaitNs ? next - now : kMaxWaitNs, handles));
        }
    }
    return true;
}

// A relaying server's signalling before it serves: it gathers, prints its relayed candidate, and takes the client's
// from the first line of its standard input.
bool signal_server(const HostClock& clock, const SocketSet& sockets, IoLoop& loop, Reach& reach) noexcept
{
    char line[kIceMaxCandidateText + 4U] = {}; // "a=", the attribute and a CRLF
    if (!serve_ice(clock, sockets, loop, reach, [&reach] { return reach.ended(); }) || !reach.signal() ||
        std::fgets(line, sizeof(line), stdin) == nullptr)
    {
        std::fputs("crd-quic-board: the server gathered no relayed candidate or was told no client's\n", stderr);
        return false;
    }
    const IceSdpAttribute told =
        read_ice_attribute(ConstSpan<u8>(reinterpret_cast<const u8*>(line), std::strlen(line)));
    if (told.kind != IceSdpKind::Candidate || told.component != 1U || !reach.remote(told.candidate))
    {
        std::fputs("crd-quic-board: the client's candidate was refused\n", stderr);
        return false;
    }
    return true;
}

// A guarded client's ICE before its connection: the loop serves the checks until the paired agent completes, and the
// connection then opens toward the selected pair's remote on its base's socket.
bool connect_ice(const HostClock& clock, const SocketSet& sockets, IoLoop& loop, Reach& reach,
                 QuicClientConnect& request) noexcept
{
    static_cast<void>(
        serve_ice(clock, sockets, loop, reach, [&reach] { return reach.paired().state() != IceState::Running; }));
    Endpoint base;
    Endpoint remote;
    const crd::isize socket = reach.paired().selected(base, remote) ? reach.host().socket_of(base) : -1;
    if (reach.paired().state() != IceState::Completed || socket < 0)
    {
        std::fputs("crd-quic-board: ICE did not complete\n", stderr);
        return false;
    }
    request.server = remote;
    request.socket = static_cast<u32>(socket);
    return true;
}

int run_server(crd::memory::IAllocator& allocator, const Options& options, const TlsContext& context)
{
    EndSockets end;
    UdpSocket& socket = end.socket;
    if (!end.open(options, options.port))
    {
        std::fputs("crd-quic-board: the socket could not be bound\n", stderr);
        return 1;
    }
    const SocketSet sockets = end.set(options);
    const HostClock clock;
    ConnectionIdTable routes(allocator, kRoutes);
    // One loopback client is one prefix: the gates stay far above the board's rate.
    HandshakeRules rules;
    rules.unvalidated = GateRule{1000000U, kNanosPerSecond};
    rules.per_prefix = GateRule{1000000U, kNanosPerSecond};
    HandshakeBuckets buckets(allocator, rules);
    QuicResetKey reset;
    QuicTokenKeys tokens;
    if (reset.init(ConstSpan<u8>(kResetKey)) != CryptoError::None ||
        tokens.init(ConstSpan<u8>(kTokenKey), {}) != CryptoError::None)
    {
        return 1;
    }
    Ingress ingress(IngressConfig{}, routes, buckets, &tokens, nullptr, &reset);
    static Board board(options);
    QuicServerConfig config;
    config.connection = connection_config(options, context);
    config.connections = kSlots;
    config.new_tokens = false; // as the other board peers: no token for a later connection
    const std::unique_ptr<Reach> reach =
        (options.guarded != 0U) ? std::make_unique<Reach>(allocator, sockets, socket, false, options, clock) : nullptr;
    QuicServer server(allocator, sockets, clock, ingress, routes, reset, &tokens, board, config);
    IoLoop loop(allocator, sockets, clock, ingress, server, loop_config(options), reach ? &reach->host() : nullptr);
    if (reach)
    {
        server.guard_paths(reach->host());
        if (options.relay_paths)
        {
            server.relay_paths(reach->host());
        }
    }
    if (!server.ready() || !loop.ready() || (reach && !reach->ready()))
    {
        std::fputs("crd-quic-board: the server could not be made\n", stderr);
        return 1;
    }
    std::printf("port=%u\n", static_cast<unsigned>(socket.local_endpoint().port));
    std::fflush(stdout);
    if (options.turn_port != 0U && !signal_server(clock, sockets, loop, *reach))
    {
        return 1;
    }
    Waits waits;
    const int result =
        drive(clock, sockets, loop, reach ? &reach->host() : nullptr, board, [](u64) { return true; }, waits);
    board.report();
    std::printf("refused=%llu\n", static_cast<unsigned long long>(server.counters().refused));
    report_loop(socket, loop, waits);
    if (reach)
    {
        report_reach(server.counters(), loop, *reach);
    }
    return result;
}

int run_client(crd::memory::IAllocator& allocator, const Options& options, const TlsContext& context)
{
    EndSockets end;
    UdpSocket& socket = end.socket;
    if (!end.open(options, 0U))
    {
        return 1;
    }
    const SocketSet sockets = end.set(options);
    const HostClock clock;
    ConnectionIdTable routes(allocator, kRoutes);
    QuicResetKey reset;
    if (reset.init(ConstSpan<u8>(kResetKey)) != CryptoError::None)
    {
        return 1;
    }
    IngressConfig ingress_config;
    ingress_config.local_cid_bytes = kClientCidBytes;
    Ingress ingress(ingress_config, routes);
    static Board board(options);
    QuicClientConfig config;
    config.connection = connection_config(options, context);
    config.connections = kSlots;
    const std::unique_ptr<Reach> reach =
        (options.guarded != 0U) ? std::make_unique<Reach>(allocator, sockets, socket, true, options, clock) : nullptr;
    QuicClient client(allocator, sockets, ingress, routes, reset, board, config);
    IoLoop loop(allocator, sockets, clock, ingress, client, loop_config(options), reach ? &reach->host() : nullptr);
    if (!client.ready() || !loop.ready() || (reach && !reach->ready()))
    {
        std::fputs("crd-quic-board: the client could not be made\n", stderr);
        return 1;
    }
    QuicClientConnect request;
    request.server = Endpoint{IpAddress::v4(127, 0, 0, 1), static_cast<crd::u16>(options.port)};
    if (reach)
    {
        client.guard_paths(reach->host());
        if (options.relay_paths)
        {
            client.relay_paths(reach->host());
        }
        if ((options.signalled && !reach->signal()) || !connect_ice(clock, sockets, loop, *reach, request))
        {
            return 1;
        }
    }
    const auto start = [&](u64 now_ns)
    {
        while (board.may_start())
        {
            const QuicHandle handle = client.connect(request, now_ns);
            if (!handle.valid())
            {
                std::fputs("crd-quic-board: a connection could not be started\n", stderr);
                return false;
            }
            board.start(handle);
        }
        if (board.release_due())
        {
            board.release(client);
        }
        QuicHandle due;
        if (board.take_due(now_ns, due))
        {
            client.wake(due);
        }
        return true;
    };
    Waits waits;
    board.begin(clock.monotonic_ns());
    const int result = drive(clock, sockets, loop, reach ? &reach->host() : nullptr, board, start, waits);
    board.report();
    report_loop(socket, loop, waits);
    if (reach)
    {
        report_reach(client.counters(), loop, *reach);
    }
    return result;
}

// The TURN server's role (--role turn): S85's server on the loopback, relaying between loopback addresses for
// turn_users.hpp's users, its relayed sockets as the host binds them, until its standard input closes, read on a
// thread of the process's own.
int run_turn(crd::memory::IAllocator& allocator, const Options& options)
{
    const HostClock clock;
    const Endpoint listener{IpAddress::v4(127, 0, 0, 1), static_cast<crd::u16>(options.port)};
    const IpPrefix loopback{IpAddress::v4(127U, 0U, 0U, 0U), 8U};
    TurnHostConfig config;
    config.server.auth = crd::net::testing::auth_config();
    config.server.peers.allow = ConstSpan<IpPrefix>(&loopback, 1U);
    config.listeners = ConstSpan<Endpoint>(&listener, 1U);
    config.relay_v4 = IpAddress::v4_loopback();
    config.coalesce_receive = options.turn_coalesce;
    TurnServerHost turn(allocator, clock, config);
    if (!turn.ready())
    {
        std::fputs("crd-quic-board: the TURN server could not be made\n", stderr);
        return 1;
    }
    std::printf("port=%u\n", static_cast<unsigned>(turn.listener(0U).port));
    std::fflush(stdout);
    std::atomic<bool> stop{false};
    std::thread input(
        [&stop]
        {
            while (std::fgetc(stdin) != EOF)
            {
            }
            stop.store(true);
        });
    turn.run(stop);
    input.join();
    const TurnHostCounters& counters = turn.counters();
    std::printf("received=%llu\nsent=%llu\nsend_dropped=%llu\ntruncated=%llu\ntrains=%llu\nrelays_opened=%llu\n",
                static_cast<unsigned long long>(counters.received), static_cast<unsigned long long>(counters.sent),
                static_cast<unsigned long long>(counters.send_dropped),
                static_cast<unsigned long long>(counters.truncated), static_cast<unsigned long long>(counters.trains),
                static_cast<unsigned long long>(counters.relays_opened));
    return 0;
}

int usage()
{
    std::fputs("usage: crd-quic-board --role client|server --port N --seed HEX --group NAME --connections N "
               "[--parallel N] [--bytes N] [--window N] [--offload 0|1] [--hold 0|1] [--bursts N --gap MS] "
               "[--sent-packets N] [--tune 0|1] [--ack-frequency 0|1] [--receive-timestamps N] [--receive-buffer N] "
               "[--guarded N] [--open-sockets N] [--free-slots N] [--relay-paths 0|1] [--watch 0|1] [--turn N "
               "[--relay-only 0|1] [--relay-df 0|1]] [--peer-candidate SDP]\n"
               "       crd-quic-board --role turn --port N [--coalesce 0|1]\n",
               stderr);
    return 2;
}

bool parse(int argc, char** argv, Options& options)
{
    bool role = false;
    bool seed = false;
    for (int at = 1; at + 1 < argc; at += 2)
    {
        const char* const name = argv[at];
        const char* const value = argv[at + 1];
        const u64 number = std::strtoull(value, nullptr, 10);
        if (std::strcmp(name, "--role") == 0)
        {
            options.client = std::strcmp(value, "client") == 0;
            options.turn = std::strcmp(value, "turn") == 0;
            role = options.client || options.turn || std::strcmp(value, "server") == 0;
        }
        else if (std::strcmp(name, "--seed") == 0)
        {
            seed = parse_seed(value, options.seed);
        }
        else if (std::strcmp(name, "--group") == 0)
        {
            if (!parse_group(value, options.group))
            {
                return false;
            }
        }
        else if (std::strcmp(name, "--port") == 0)
        {
            options.port = number;
        }
        else if (std::strcmp(name, "--connections") == 0)
        {
            options.connections = number;
        }
        else if (std::strcmp(name, "--parallel") == 0)
        {
            options.parallel = number;
        }
        else if (std::strcmp(name, "--bytes") == 0)
        {
            options.bytes = number;
        }
        else if (std::strcmp(name, "--window") == 0)
        {
            options.window = number;
        }
        else if (std::strcmp(name, "--sent-packets") == 0)
        {
            options.sent_packets = number;
        }
        else if (std::strcmp(name, "--offload") == 0)
        {
            options.offload = number != 0U;
        }
        else if (std::strcmp(name, "--ack-frequency") == 0)
        {
            options.ack_frequency = number != 0U;
        }
        else if (std::strcmp(name, "--receive-timestamps") == 0 && number <= kQuicMaxReceiveTimestamps)
        {
            options.receive_timestamps = number;
        }
        else if (std::strcmp(name, "--receive-buffer") == 0)
        {
            options.receive_buffer = number;
        }
        else if (std::strcmp(name, "--congestion-version") == 0)
        {
            options.congestion_version = number;
        }
        else if (std::strcmp(name, "--tune") == 0)
        {
            options.tune = number != 0U;
        }
        else if (std::strcmp(name, "--hold") == 0)
        {
            options.hold = number != 0U;
        }
        else if (std::strcmp(name, "--bursts") == 0)
        {
            options.bursts = number;
        }
        else if (std::strcmp(name, "--guarded") == 0)
        {
            options.guarded = number;
        }
        else if (std::strcmp(name, "--open-sockets") == 0)
        {
            options.open_sockets = number;
        }
        else if (std::strcmp(name, "--free-slots") == 0)
        {
            options.free_slots = number;
        }
        else if (std::strcmp(name, "--relay-paths") == 0)
        {
            options.relay_paths = number != 0U;
        }
        else if (std::strcmp(name, "--watch") == 0)
        {
            options.watch = number != 0U;
        }
        else if (std::strcmp(name, "--turn") == 0)
        {
            options.turn_port = number;
        }
        else if (std::strcmp(name, "--relay-only") == 0)
        {
            options.relay_only = number != 0U;
        }
        else if (std::strcmp(name, "--relay-df") == 0)
        {
            options.relay_df = number != 0U;
        }
        else if (std::strcmp(name, "--peer-candidate") == 0)
        {
            const IceSdpAttribute told =
                read_ice_attribute(ConstSpan<u8>(reinterpret_cast<const u8*>(value), std::strlen(value)));
            options.signalled = told.kind == IceSdpKind::Candidate && told.component == 1U;
            options.peer = told.candidate;
            if (!options.signalled)
            {
                return false;
            }
        }
        else if (std::strcmp(name, "--coalesce") == 0)
        {
            options.turn_coalesce = number != 0U;
        }
        else if (std::strcmp(name, "--gap") == 0)
        {
            options.gap_ns = number <= kMaxGapMs ? number * 1000000U : kRunNs;
        }
        else
        {
            return false;
        }
    }
    if (options.turn)
    {
        return argc % 2 == 1 && options.port <= 65535U;
    }
    CongestionPolicy congestion; // the connection's, at the version asked
    congestion.version = static_cast<u32>(options.congestion_version);
    return argc % 2 == 1 && role && seed && options.port <= 65535U && options.connections != 0U &&
           options.parallel != 0U && options.parallel <= kSlots && (!options.hold || options.connections <= kSlots) &&
           options.window >= 4096U && options.window <= kQuicMaxStreamBuffer &&
           (!options.client || options.port != 0U) && options.bursts != 0U &&
           (options.bursts == 1U || options.connections == 1U) && options.gap_ns < kRunNs &&
           options.sent_packets <= kQuicMaxSentPackets && options.guarded <= kIceMaxSessions &&
           (options.guarded == 0U || (options.connections == 1U && options.open_sockets == 0U)) &&
           ((!options.relay_paths && !options.watch) || options.guarded != 0U) && options.turn_port <= 65535U &&
           (options.turn_port == 0U || (options.relay_paths && (options.client || options.relay_only))) &&
           (!options.signalled || (options.client && options.guarded != 0U && options.turn_port == 0U)) &&
           options.open_sockets < kMaxSetSockets && options.free_slots < kMaxSetSockets - options.open_sockets &&
           options.congestion_version <= kCongestionInterfaceVersion && congestion_policy_valid(congestion);
}
} // namespace

int main(int argc, char** argv)
{
    Options options;
    if (!parse(argc, argv, options))
    {
        return usage();
    }
    if (options.turn)
    {
        return run_turn(*crd::memory::default_allocator(), options);
    }
    SigningKey key;
    TlsCredential credential;
    if (key.from_seed(AlgorithmId::Ed25519, ConstSpan<u8>(options.seed, sizeof(options.seed))) != CryptoError::None ||
        credential.init(key, kServerName) != TlsError::None)
    {
        std::fputs("crd-quic-board: the credential could not be made\n", stderr);
        return 1;
    }
    const KeyId pin = credential.key_id();
    const AlgorithmId groups[] = {options.group};
    const AlgorithmId aeads[] = {AlgorithmId::Aes128Gcm};
    TlsConfig tls;
    tls.role = options.client ? TlsRole::Client : TlsRole::Server;
    tls.groups = ConstSpan<AlgorithmId>(groups, 1U);
    tls.aeads = ConstSpan<AlgorithmId>(aeads, 1U);
    tls.server_name = kServerName;
    tls.application_protocols = ConstSpan<StringView>(kProtocols);
    if (options.client)
    {
        tls.signatures = kSignatures;
        tls.pinned = ConstSpan<KeyId>(&pin, 1U);
    }
    else
    {
        tls.credential = &credential;
    }
    TlsContext context;
    if (context.init(tls) != TlsError::None)
    {
        std::fputs("crd-quic-board: the TLS context could not be made\n", stderr);
        return 1;
    }
    crd::memory::IAllocator& allocator = *crd::memory::default_allocator();
    return options.client ? run_client(allocator, options, context) : run_server(allocator, options, context);
}
