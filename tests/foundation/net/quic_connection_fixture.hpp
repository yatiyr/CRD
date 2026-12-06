#pragma once

// What the QUIC connection and server tests share (4.2a; docs/design/network-foundation.md#quic-connection): the
// server identity and the TLS contexts that trust it, connection configurations with deterministic entropy, and the
// seeded generator of the hostile paths.

#include <crd/containers/string_view.hpp>
#include <crd/crypto/provider.hpp>
#include <crd/crypto/quic.hpp>
#include <crd/crypto/replay.hpp>
#include <crd/crypto/tls.hpp>
#include <crd/net/endpoint.hpp>
#include <crd/net/ingress.hpp>
#include <crd/net/quic_connection.hpp>
#include <crd/net/quic_header.hpp>

#include "../crypto/pinned_wall_clock.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cstring>

namespace crd::net::testing
{
namespace cont = crd::containers;

inline constexpr crypto::AlgorithmId kGroups[] = {crypto::AlgorithmId::X25519Mlkem768, crypto::AlgorithmId::X25519};
inline constexpr crypto::AlgorithmId kSignatures[] = {crypto::AlgorithmId::Ed25519};
inline constexpr crypto::AlgorithmId kAeads[] = {crypto::AlgorithmId::Aes128Gcm, crypto::AlgorithmId::Chacha20Poly1305};
inline constexpr cont::StringView kProtocols[] = {"cerid-game/1"};
inline constexpr const char* kServerName = "game.cerid.test";
inline constexpr crypto::QuicVersion kVersions[] = {crypto::QuicVersion::V1, crypto::QuicVersion::V2};
inline constexpr u64 kStartNs = 1000000000U;
inline constexpr u64 kMs = 1000000U;
inline constexpr usize kDatagram = 1500U;
inline constexpr u64 kUnix = 1793577600U; // 2026-11-02T00:00:00Z: the fleet clock tokens carry
inline constexpr u8 kTokenKey[crypto::kQuicTokenKeyBytes] = {
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F,
    0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F};
inline const Endpoint kClientPeer{IpAddress::v4(192, 0, 2, 9), 4433U};

inline constexpr u8 kTicketKey[crypto::kTlsTicketKeyBytes] = {
    0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
    0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF};

// A server key and the client and server contexts that trust it; `wrong_pin` makes the client pin another key. With
// an `early` replay filter both ends configure early data (0-RTT) under one ticket key, and `plain` is a server of
// the same fleet that takes none.
struct Identity
{
    crypto::SigningKey key;
    crypto::SigningKey other;
    crypto::TlsCredential credential;
    crypto::TlsContext client;
    crypto::TlsContext server;
    crypto::TlsContext plain;

    using Groups = cont::ConstSpan<crypto::AlgorithmId>;

    // Each end's key exchange groups, preferred first: a client shares its first alone, so a server preferring
    // another draws a HelloRetryRequest (RFC 8446 section 4.1.4).
    explicit Identity(bool wrong_pin = false, crypto::ReplayFilter* early = nullptr,
                      Groups client_groups = Groups(kGroups), Groups server_groups = Groups(kGroups))
    {
        u8 seed[32];
        for (usize i = 0U; i < sizeof(seed); ++i)
        {
            seed[i] = static_cast<u8>(i + 1U);
        }
        REQUIRE(key.from_seed(crypto::AlgorithmId::Ed25519, cont::ConstSpan<u8>(seed, sizeof(seed))) ==
                crypto::CryptoError::None);
        seed[0] = 0xEEU;
        REQUIRE(other.from_seed(crypto::AlgorithmId::Ed25519, cont::ConstSpan<u8>(seed, sizeof(seed))) ==
                crypto::CryptoError::None);
        REQUIRE(credential.init(key, kServerName) == crypto::TlsError::None);
        crypto::TlsCredential stranger;
        REQUIRE(stranger.init(other, kServerName) == crypto::TlsError::None);
        const crypto::KeyId pin = wrong_pin ? stranger.key_id() : credential.key_id();

        crypto::TlsConfig client_config;
        client_config.role = crypto::TlsRole::Client;
        client_config.groups = client_groups;
        client_config.signatures = kSignatures;
        client_config.aeads = kAeads;
        client_config.pinned = cont::ConstSpan<crypto::KeyId>(&pin, 1U);
        client_config.server_name = kServerName;
        client_config.application_protocols = kProtocols;
        client_config.early_data = early != nullptr;
        REQUIRE(client.init(client_config) == crypto::TlsError::None);

        crypto::TlsConfig server_config;
        server_config.role = crypto::TlsRole::Server;
        server_config.groups = server_groups;
        server_config.aeads = kAeads;
        server_config.credential = &credential;
        server_config.server_name = kServerName;
        server_config.application_protocols = kProtocols;
        if (early != nullptr)
        {
            server_config.ticket_key = cont::ConstSpan<u8>(kTicketKey);
            REQUIRE(plain.init(server_config) == crypto::TlsError::None);
            server_config.early_data = true;
            server_config.early_data_filter = early;
        }
        REQUIRE(server.init(server_config) == crypto::TlsError::None);
    }
};

inline constexpr u8 kSeeds[4][crypto::kPrfKeyBytes] = {{0x01}, {0x02}, {0x03}, {0x04}};

// Whether a connection asks for its acknowledgement frequency by default (QuicConnectionConfig::ack_frequency). The
// harnesses follow it, so the suite measures the engine's default and turning it on is one line; a case whose claim
// rests on RFC 9000's ACK every second packet sets the option off itself and says why.
inline constexpr bool kAsksByDefault = QuicConnectionConfig{}.ack_frequency;

inline QuicConnectionConfig config_for(crypto::QuicSide side, const Identity& identity, crypto::QuicVersion version,
                                       usize seed = 0U)
{
    QuicConnectionConfig config;
    config.side = side;
    config.version = version;
    config.tls = (side == crypto::QuicSide::Client) ? &identity.client : &identity.server;
    config.parameters.max_idle_timeout = 30000U;
    config.entropy_seed = cont::ConstSpan<u8>(kSeeds[seed % 4U], crypto::kPrfKeyBytes);
    return config;
}

// splitmix64: the seeded paths' impairments.
struct Rng
{
    u64 state = 0U;

    u64 next()
    {
        u64 z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31U);
    }
    bool chance(u32 permille) { return (next() % 1000U) < permille; }
};

// What a path does to a datagram's ECN codepoint (RFC 9000 section 13.4.2's faulty paths).
enum class EcnPath : u8
{
    Carry,      // as sent
    Bleach,     // cleared to Not-ECT
    Remark,     // each ECT re-marked as the other: ECT(0) as ECT(1), ECT(1) as ECT(0)
    DropMarked, // a datagram with any codepoint is dropped
};

// A path's impairments, each datagram decided by the seeded generator.
struct Path
{
    u32 loss = 0U;      // permille
    u32 duplicate = 0U; // permille
    u64 delay_ns = 10U * kMs;
    u64 jitter_ns = 0U; // a uniform extra delay, which reorders
    EcnPath ecn = EcnPath::Carry;
    u32 ce = 0U; // permille of datagrams with a codepoint marked CE, as a congested router's queue does
    usize mtu = 0U; // the largest datagram the path carries: a link that drops larger ones unreported (0: any)
    // Nonzero: the hop dropping a datagram over `mtu` answers with a Packet Too Big message quoting this many of its
    // first bytes and naming `too_big_limit` (0: `mtu`), handed to the sender at once.
    usize too_big_quote = 0U;
    u32 too_big_limit = 0U;
    // A bottleneck: datagrams leave one after another at `rate` bytes per second (0: at once), and one that finds
    // `buffer` bytes already queued is dropped (0: an unbounded queue), as a drop-tail router does.
    u64 rate = 0U;
    usize buffer = 0U;
    // With a rate: an ECT(1) datagram that finds more than `ce_queue` bytes queued is marked CE, the L4S queue's step
    // of a DualQ AQM (RFC 9332 section 2.4, 1 ms); classic traffic keeps the drop-tail queue. 0 marks none.
    usize ce_queue = 0U;
    // A hop that goes down on a timetable, as a LEO terminal's link does at each handover: every `outage_period_ns`
    // from `outage_first_ns` it loses, for `outage_ns`, each datagram crossing it, `outage_after_ns` after the datagram
    // leaves the bottleneck (or is sent, without one). 0 periods: never down.
    u64 outage_first_ns = 0U;
    u64 outage_period_ns = 0U;
    u64 outage_ns = 0U;
    u64 outage_after_ns = 0U;

    [[nodiscard]] bool down_at(u64 departs_ns) const
    {
        const u64 at = departs_ns + outage_after_ns;
        return outage_period_ns != 0U && at >= outage_first_ns && (at - outage_first_ns) % outage_period_ns < outage_ns;
    }
};

// A client's ticket store holding one ticket, handed out once.
class Tickets final : public crypto::TlsTicketStore
{
public:
    void keep(const crypto::TlsBinding& binding, cont::ConstSpan<u8> ticket) noexcept override
    {
        if (ticket.size() <= sizeof(m_ticket))
        {
            m_binding = binding;
            std::memcpy(m_ticket, ticket.data(), ticket.size());
            m_bytes = ticket.size();
        }
    }

    cont::ConstSpan<u8> take(const crypto::TlsBinding& binding) noexcept override
    {
        if (m_bytes == 0U || !(m_binding == binding))
        {
            return {};
        }
        std::memcpy(m_handed, m_ticket, m_bytes);
        const usize bytes = m_bytes;
        m_bytes = 0U;
        return cont::ConstSpan<u8>(m_handed, bytes);
    }

    [[nodiscard]] bool holds() const { return m_bytes != 0U; }

private:
    crypto::TlsBinding m_binding;
    u8 m_ticket[4096] = {};
    u8 m_handed[4096] = {};
    usize m_bytes = 0U;
};

// The window a ticket can be presented in: what the early data replay filter covers.
inline constexpr u64 kTicketPeriod = crypto::kTlsDefaultTicketLifetime + crypto::kTlsMaxTicketAgeSkew;

// A replay filter ready before the contexts that hold it are built, on the pinned wall clock for as long as it lives:
// the tickets its servers issue and their clients offer then age on one clock that a host step cannot move.
struct ReadyFilter
{
    crypto::test::PinnedWallClock clock; // first: the filter and every ticket read it
    crypto::ReplayFilter filter;

    ReadyFilter()
    {
        REQUIRE(filter.init(1024U, kTicketPeriod, crypto::test::kPinnedUnixSeconds) == crypto::CryptoError::None);
    }
};

using cont::ConstSpan;
using cont::Span;
using crypto::CryptoError;
using crypto::QuicTokenKeys;
using crypto::QuicTokenPeer;

// The IDs a pair of test connections runs the handshake with: the server's, and the client's length.
inline constexpr u8 kNetServerCid[16] = {0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57,
                                         0x58, 0x59, 0x5A, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F};
inline constexpr usize kNetClientCidBytes = 8U;

// Decides per datagram whether the path drops it beyond the random loss: `from` 0 is the client.
class Filter
{
public:
    virtual ~Filter() = default;
    // Every datagram end `from` sends, before the network decides its fate; then drop() for one the network carries.
    virtual void sent(usize /*from*/, ConstSpan<u8> /*datagram*/) {}
    // End `end` took a datagram or served its timers: what it holds in flight may have fallen.
    virtual void took(usize /*end*/) {}
    virtual bool drop(usize from, ConstSpan<u8> datagram) = 0;

protected:
    Filter() = default;
    Filter(const Filter&) = default;
    Filter(Filter&&) noexcept = default;
    Filter& operator=(const Filter&) = default;
    Filter& operator=(Filter&&) noexcept = default;
};

// Counts the datagrams end `from` put in flight past its congestion window with no probe timeout pending, which RFC
// 9002 section 7 refuses (and its section 7.3.2 packet, which this engine does not send): a datagram that raised the
// bytes in flight by its own size since the end last sent, took a datagram or served its timers. Every event also goes
// to `inner`, which decides drops.
class OverWindow final : public Filter
{
public:
    OverWindow(const QuicConnection& end, usize from, Filter* inner = nullptr)
        : m_end(end), m_from(from), m_inner(inner), m_flight(end.recovery().bytes_in_flight())
    {
    }

    void sent(usize from, ConstSpan<u8> datagram) override
    {
        if (m_inner != nullptr)
        {
            m_inner->sent(from, datagram);
        }
        if (from != m_from)
        {
            return;
        }
        const u64 flight = m_end.recovery().bytes_in_flight();
        if (flight >= m_flight + datagram.size() && flight > m_end.congestion().window() &&
            m_end.recovery().pto_count() == 0U)
        {
            ++past;
        }
        m_flight = flight;
    }
    void took(usize end) override
    {
        if (m_inner != nullptr)
        {
            m_inner->took(end);
        }
        m_flight = (end == m_from) ? m_end.recovery().bytes_in_flight() : m_flight;
    }
    bool drop(usize from, ConstSpan<u8> datagram) override
    {
        return m_inner != nullptr && m_inner->drop(from, datagram);
    }

    u64 past = 0U;

private:
    const QuicConnection& m_end;
    usize m_from = 0U;
    Filter* m_inner = nullptr;
    u64 m_flight = 0U;
};

// Takes out the earliest of `count` flights due by `now` (the first sent, `order`, at a tie) into `out`, the last
// flight moving into its place; false when none is due. A link delivers in arrival order and a host reads its socket's
// queue in that order. Taken in array order, a turn's arrivals after the first one moved came reversed, and a packet
// with a 1-byte packet number read after 128 later ones decodes outside its window (RFC 9000 appendix A.3) and fails to
// open: a loss no link made, a 60 Hz frame's sender's 16,192-byte train lesson (2026-12-05).
template <typename Flight> [[nodiscard]] bool take_due(Flight* flights, usize& count, u64 now, Flight& out)
{
    usize first = count;
    for (usize index = 0U; index < count; ++index)
    {
        const Flight& flight = flights[index];
        if (flight.at <= now && (first == count || flight.at < flights[first].at ||
                                 (flight.at == flights[first].at && flight.order < flights[first].order)))
        {
            first = index;
        }
    }
    if (first == count)
    {
        return false;
    }
    out = flights[first];
    flights[first] = flights[--count];
    return true;
}

// A client and a server joined by two impaired paths on a virtual clock. The server accepts the first client datagram.
class Net
{
public:
    // Datagrams in transit at once: a 10 Mbit/s path's 50 ms round trip into a buffer of 16 times it holds 900.
    static constexpr usize kFlights = 4096U;

    Net(QuicConnection& client, QuicConnection& server)
    {
        m_ends[0] = &client;
        m_ends[1] = &server;
    }

    Path path[2];
    Rng rng;
    Filter* filter = nullptr;
    u64 now = kStartNs;
    usize sent[2] = {};
    usize dropped[2] = {};
    usize overflowed[2] = {}; // of those, dropped by a full bottleneck queue
    usize outaged[2] = {};    // and by a hop down (Path::down_at)
    // The outages that took one or more of them, each counted once.
    usize outages_taking[2] = {};
    usize too_big[2] = {}; // Packet Too Big messages each end was handed, and those it matched
    usize too_big_matched[2] = {};
    usize marked[2] = {};                       // datagrams each end sent with a codepoint
    usize congested[2] = {};                    // of those, marked CE on the path
    u64 max_queued[2] = {};                     // the most bytes a bottleneck held when a datagram arrived
    bool client_initials_padded = true;         // every client datagram whose first packet is an Initial had 1200 bytes
    usize smallest[2] = {~usize{0}, ~usize{0}}; // each end's smallest datagram
    usize largest[2] = {};                      // and its largest
    // max_queued as data datagrams (QUIC's minimum Initial size or larger) found it, since an acknowledgement samples
    // the queue just behind a full datagram; how many arrived, and with a CE step (Path::ce_queue), how many found
    // more than the step queued.
    u64 max_data_queued[2] = {};
    usize data_queued[2] = {};
    usize data_past_step[2] = {};
    bool amplification_kept = true; // the server never sent more than three times what it received unvalidated
    // A server behind an ingress: the first client datagrams are classified there, Retry and Version Negotiation
    // answered, and an admitted Initial accepted with what the ingress proved (a Retry token's original ID). `tokens`
    // mints the NEW_TOKEN token the server sends, for the version it runs once it has read the client's parameters.
    Ingress* ingress = nullptr;
    const QuicTokenKeys* tokens = nullptr;
    usize answers = 0U; // the ingress's answers sent toward the client
    // Paths (design S75): with `paths` set the server takes each client datagram as arriving from `client_at` when it
    // left, and a server datagram reaches the client only when sent to `client_at`. The client sees its server at one
    // address. Its sockets 1 to 3 (QuicPath::socket) are at `socket_at` (port 0: none). A server datagram to
    // `also_at[s]` reaches socket s too: an address whose NAT mapping still stands (port 0 for none). A datagram to or
    // from a socket of `down` (a bit each) is lost, its network gone, and one to a socket of `down_in` too (a path
    // that carries one way).
    bool paths = false;
    Endpoint client_at{IpAddress::v4(198, 51, 100, 7), 50000U};
    Endpoint also_at[4];
    Endpoint socket_at[3];
    // An extra delay each way for datagrams from or to the client's socket 0 to 3: paths of different RTTs (S78).
    u64 socket_delay_ns[4] = {};
    // Beside `path`'s, losses and copies (per mille) and a uniform extra delay of those datagrams alone: one path ID's
    // link hostile while the others stay clean (S78).
    u32 socket_loss[4] = {};
    u32 socket_duplicate[4] = {};
    u64 socket_jitter_ns[4] = {};
    // Each end's sockets whose send would block (send()'s held_sockets, a bit per QuicPath::socket).
    u32 held[2] = {};
    u32 down = 0U;
    u32 down_in = 0U;
    // The server's sockets (its paths' QuicPath::socket): a client datagram to `server_at[1]` reaches its socket 1 (a
    // preferred address, RFC 9000 section 9.6), any other its socket 0; a server datagram from socket s reaches the
    // client from `server_at[s]` (port 0: from the address the client's active path names). What goes to or from a
    // socket of `server_down` (a bit each) is lost.
    Endpoint server_at[2];
    u32 server_down = 0U;
    usize misdirected = 0U; // server datagrams sent to an address that no longer reaches the client
    u8 minted[kQuicMaxCarriedTokenBytes] = {};
    usize minted_bytes = 0U;

    QuicConnection& end(usize index) { return *m_ends[index]; }

    // Every datagram both ends have to send now goes on its path.
    void flush()
    {
        for (usize from = 0U; from < 2U; ++from)
        {
            for (usize guard = 0U; guard < 256U; ++guard)
            {
                u8 out[kDatagram];
                const usize size = m_ends[from]->send(Span<u8>(out, sizeof(out)), now, held[from]);
                if (size == 0U)
                {
                    break;
                }
                ++sent[from];
                check(from, ConstSpan<u8>(out, size));
                if (filter != nullptr)
                {
                    filter->sent(from, ConstSpan<u8>(out, size));
                }
                u32 socket = 0U;
                u32 server_socket = 0U;
                if (paths)
                {
                    socket = (from == 0U) ? m_ends[0]->sent_path().socket : socket_of(m_ends[1]->sent_path().peer);
                    const bool preferred = server_at[1].port != 0U && m_ends[0]->sent_path().peer == server_at[1];
                    server_socket = (from == 0U) ? static_cast<u32>(preferred) : m_ends[1]->sent_path().socket;
                }
                if (socket == kNoSocket)
                {
                    ++misdirected;
                    ++dropped[1];
                    continue;
                }
                const u32 gone = (from == 1U) ? (down | down_in) : down;
                if ((socket < 32U && (gone & (1U << socket)) != 0U) ||
                    (server_socket < 32U && (server_down & (1U << server_socket)) != 0U))
                {
                    ++dropped[from];
                    continue;
                }
                Ecn ecn = m_ends[from]->marking();
                marked[from] += (ecn != Ecn::NotEct) ? 1U : 0U;
                const bool oversize = path[from].mtu != 0U && size > path[from].mtu;
                if (oversize && path[from].too_big_quote != 0U)
                {
                    const usize quoted = (size < path[from].too_big_quote) ? size : path[from].too_big_quote;
                    const u32 limit =
                        (path[from].too_big_limit != 0U) ? path[from].too_big_limit : static_cast<u32>(path[from].mtu);
                    ++too_big[from];
                    const bool matched = m_ends[from]->path_too_big(ConstSpan<u8>(out, quoted), limit, now);
                    too_big_matched[from] += matched ? 1U : 0U;
                }
                const bool lost = oversize || rng.chance(path[from].loss) ||
                                  (socket < 4U && socket_loss[socket] != 0U && rng.chance(socket_loss[socket])) ||
                                  (filter != nullptr && filter->drop(from, ConstSpan<u8>(out, size))) ||
                                  (path[from].ecn == EcnPath::DropMarked && ecn != Ecn::NotEct);
                if (lost)
                {
                    ++dropped[from];
                    continue;
                }
                ecn = on_path(from, ecn);
                enqueue(from, ConstSpan<u8>(out, size), ecn, socket, server_socket);
                if (rng.chance(path[from].duplicate) ||
                    (socket < 4U && socket_duplicate[socket] != 0U && rng.chance(socket_duplicate[socket])))
                {
                    enqueue(from, ConstSpan<u8>(out, size), ecn, socket, server_socket);
                }
            }
        }
    }

    // Sends, then names the next arrival or timer.
    u64 next_event()
    {
        flush();
        u64 next = kNeverNs;
        for (usize index = 0U; index < m_count; ++index)
        {
            next = (m_flights[index].at < next) ? m_flights[index].at : next;
        }
        for (QuicConnection* const end : m_ends)
        {
            // An end that held something back waits for its socket, served again a millisecond on as QuicHost's
            // send_retry_ns serves it.
            const u64 timer = (end->held_back() && end->next_timer_ns() <= now) ? now + kMs : end->next_timer_ns();
            next = (timer < next) ? timer : next;
        }
        return next;
    }

    // Moves time to `at` and runs every arrival and timer due. A timer that stays due while nothing arrives now is a
    // connection that would spin its loop: the run fails.
    void run_at(u64 at)
    {
        bool arrives = false;
        for (usize index = 0U; index < m_count; ++index)
        {
            arrives = arrives || m_flights[index].at <= now;
        }
        m_stalled = (at <= now && !arrives) ? m_stalled + 1U : 0U;
        REQUIRE(m_stalled < 64U);
        now = (at > now) ? at : now;
        Flight flight;
        while (take_due(m_flights, m_count, now, flight))
        {
            deliver(flight);
        }
        for (usize index = 0U; index < 2U; ++index)
        {
            if (m_ends[index]->next_timer_ns() <= now)
            {
                m_ends[index]->on_timeout(now);
                if (filter != nullptr)
                {
                    filter->took(index);
                }
            }
        }
    }

    // One event; false when nothing is left to happen.
    bool step()
    {
        const u64 next = next_event();
        if (next == kNeverNs)
        {
            return false;
        }
        run_at(next);
        return true;
    }

    // Runs every event up to `until` and stops the clock there.
    void advance(u64 until)
    {
        for (u64 next = next_event(); next <= until; next = next_event())
        {
            run_at(next);
        }
        now = (until > now) ? until : now;
    }

    template <typename Done> bool run_until(Done done, u64 limit_ns = 120000U * kMs)
    {
        const u64 until = now + limit_ns;
        flush();
        while (!done())
        {
            if (now > until || !step())
            {
                return done();
            }
        }
        return true;
    }

    [[nodiscard]] usize in_flight() const { return m_count; }

private:
    struct Flight
    {
        u8 bytes[kDatagram] = {};
        usize size = 0U;
        u64 at = 0U;
        usize to = 0U;
        Ecn ecn = Ecn::NotEct;
        Endpoint from; // a client datagram's source address as the server sees it
        u32 socket = 0U; // the client's socket it left or reaches
        u32 server_socket = 0U; // and the server's
        u64 order = 0U;         // flights enqueued before it (take_due)
    };

    static constexpr u32 kNoSocket = ~u32{0};

    // The client's socket a server datagram to `to` reaches; kNoSocket for none.
    [[nodiscard]] u32 socket_of(const Endpoint& to) const
    {
        for (u32 socket = 0U; socket < 4U; ++socket)
        {
            const Endpoint& at = (socket == 0U) ? client_at : socket_at[socket - 1U];
            if ((at.port != 0U && to == at) || (also_at[socket].port != 0U && to == also_at[socket]))
            {
                return socket;
            }
        }
        return kNoSocket;
    }

    // The codepoint a datagram arrives with. The generator is drawn only on a CE-marking path, so other paths' runs
    // stay what they were.
    Ecn on_path(usize from, Ecn ecn)
    {
        if (ecn == Ecn::NotEct)
        {
            return ecn;
        }
        if (path[from].ecn == EcnPath::Bleach)
        {
            return Ecn::NotEct;
        }
        if (path[from].ecn == EcnPath::Remark && ecn == Ecn::Ect0)
        {
            ecn = Ecn::Ect1;
        }
        else if (path[from].ecn == EcnPath::Remark && ecn == Ecn::Ect1)
        {
            ecn = Ecn::Ect0;
        }
        if (path[from].ce != 0U && rng.chance(path[from].ce))
        {
            ++congested[from];
            return Ecn::Ce;
        }
        return ecn;
    }

    void check(usize from, ConstSpan<u8> datagram)
    {
        smallest[from] = (datagram.size() < smallest[from]) ? datagram.size() : smallest[from];
        largest[from] = (datagram.size() > largest[from]) ? datagram.size() : largest[from];
        QuicHeader header;
        const usize short_bytes = (from == 0U) ? sizeof(kNetServerCid) : kNetClientCidBytes;
        if (from == 0U && parse_quic_header(datagram, short_bytes, header) == QuicHeaderError::None &&
            header.type == QuicPacketType::Initial && datagram.size() < kQuicMinInitialDatagram)
        {
            client_initials_padded = false;
        }
        const QuicConnection& server = *m_ends[1];
        if (from == 1U && !server.address_validated() &&
            server.counters().bytes_sent > 3U * server.counters().bytes_received)
        {
            amplification_kept = false;
        }
    }

    void enqueue(usize from, ConstSpan<u8> datagram, Ecn ecn = Ecn::NotEct, u32 socket = 0U, u32 server_socket = 0U)
    {
        u64 departs = now;
        if (path[from].rate != 0U)
        {
            const u64 free = (m_link_free[from] > now) ? m_link_free[from] : now;
            const u64 queued = (free - now) * path[from].rate / (1000U * kMs);
            if (path[from].buffer != 0U && queued + datagram.size() > path[from].buffer)
            {
                ++dropped[from];
                ++overflowed[from];
                return;
            }
            m_link_free[from] = free + datagram.size() * 1000U * kMs / path[from].rate;
            departs = m_link_free[from];
            max_queued[from] = (queued > max_queued[from]) ? queued : max_queued[from];
            if (datagram.size() >= kQuicMinInitialDatagram)
            {
                max_data_queued[from] = (queued > max_data_queued[from]) ? queued : max_data_queued[from];
                ++data_queued[from];
                data_past_step[from] += (path[from].ce_queue != 0U && queued > path[from].ce_queue) ? 1U : 0U;
            }
            if (path[from].ce_queue != 0U && queued > path[from].ce_queue && ecn == Ecn::Ect1)
            {
                ecn = Ecn::Ce;
                ++congested[from];
            }
        }
        if (path[from].down_at(departs))
        {
            ++dropped[from];
            ++outaged[from];
            // A direction's datagrams leave its bottleneck in order, so each outage is counted by the first it takes.
            const Path& hop = path[from];
            const u64 outage = (departs + hop.outage_after_ns - hop.outage_first_ns) / hop.outage_period_ns + 1U;
            outages_taking[from] += (outage != m_last_outage[from]) ? 1U : 0U;
            m_last_outage[from] = outage;
            return;
        }
        REQUIRE(m_count < kFlights);
        Flight& flight = m_flights[m_count++];
        std::memcpy(flight.bytes, datagram.data(), datagram.size());
        flight.size = datagram.size();
        flight.order = m_enqueued++;
        u64 jitter = (path[from].jitter_ns == 0U) ? 0U : rng.next() % path[from].jitter_ns;
        jitter += (socket < 4U && socket_jitter_ns[socket] != 0U) ? rng.next() % socket_jitter_ns[socket] : 0U;
        flight.at = departs + path[from].delay_ns + jitter + ((socket < 4U) ? socket_delay_ns[socket] : 0U);
        flight.to = 1U - from;
        flight.ecn = ecn;
        flight.socket = socket;
        flight.server_socket = server_socket;
        flight.from = Endpoint{};
        if (from == 0U)
        {
            flight.from = (socket == 0U) ? client_at : socket_at[socket - 1U];
        }
    }

    // The ingress's verdict on a datagram for the idle server: true when the server accepted it.
    bool admit(const Flight& flight)
    {
        const IngressDecision decision =
            ingress->classify(ConstSpan<u8>(flight.bytes, flight.size), false, kClientPeer, now, kUnix);
        if (decision.action == IngressAction::Retry || decision.action == IngressAction::NegotiateVersion ||
            decision.action == IngressAction::InvalidToken)
        {
            u8 answer[kQuicMaxStatelessAnswerBytes];
            const usize size = ingress->answer(decision, kClientPeer, kUnix, Span<u8>(answer));
            REQUIRE(size != 0U);
            ++answers;
            enqueue(1U, ConstSpan<u8>(answer, size));
            return false;
        }
        if (decision.action != IngressAction::Admit)
        {
            return false;
        }
        QuicAccept accept;
        accept.local_cid = ConstSpan<u8>(kNetServerCid, sizeof(kNetServerCid));
        accept.client_dcid = decision.header.dcid;
        accept.client_scid = decision.header.scid;
        accept.retried = decision.claims.original_dcid_bytes != 0U;
        accept.original_dcid = accept.retried ? decision.claims.original_dcid_view() : decision.header.dcid;
        accept.validated = decision.validated;
        REQUIRE(m_ends[1]->accept(accept, now));
        return true;
    }

    void deliver(Flight& flight)
    {
        QuicConnection& to = *m_ends[flight.to];
        if (flight.to == 1U && to.state() == QuicConnectionState::Idle && ingress != nullptr && !admit(flight))
        {
            return;
        }
        if (flight.to == 1U && to.state() == QuicConnectionState::Idle)
        {
            QuicHeader header;
            REQUIRE(parse_quic_header(ConstSpan<u8>(flight.bytes, flight.size), sizeof(kNetServerCid), header) ==
                    QuicHeaderError::None);
            QuicAccept accept;
            accept.local_cid = ConstSpan<u8>(kNetServerCid, sizeof(kNetServerCid));
            accept.client_dcid = header.dcid;
            accept.client_scid = header.scid;
            accept.original_dcid = header.dcid;
            REQUIRE(to.accept(accept, now));
        }
        if (flight.to == 1U && paths)
        {
            to.receive(QuicPath{flight.server_socket, flight.from}, Span<u8>(flight.bytes, flight.size), flight.ecn,
                       now);
        }
        else if (paths)
        {
            REQUIRE(flight.server_socket < 2U);
            const Endpoint& server = server_at[flight.server_socket];
            const Endpoint& peer = (server.port != 0U) ? server : to.path().peer;
            to.receive(QuicPath{flight.socket, peer}, Span<u8>(flight.bytes, flight.size), flight.ecn, now);
        }
        else
        {
            to.receive(Span<u8>(flight.bytes, flight.size), flight.ecn, now);
        }
        if (filter != nullptr)
        {
            filter->took(flight.to);
        }
        if (flight.to == 1U && tokens != nullptr && minted_bytes == 0U && to.peer_parameters_known())
        {
            CHECK_FALSE(to.give_new_token({}));
            REQUIRE(tokens->mint_new_token(to.version(), QuicTokenPeer{kClientPeer.address.view(), 0U}, kUnix,
                                           Span<u8>(minted, sizeof(minted)), minted_bytes) == CryptoError::None);
            REQUIRE(to.give_new_token(ConstSpan<u8>(minted, minted_bytes)));
            CHECK_FALSE(to.give_new_token(ConstSpan<u8>(minted, minted_bytes)));
        }
    }

    QuicConnection* m_ends[2] = {};
    u64 m_link_free[2] = {}; // when each direction's bottleneck finishes what it holds
    // The last outage that took a datagram, numbered from 1 (0: none yet).
    u64 m_last_outage[2] = {};
    Flight m_flights[kFlights];
    usize m_count = 0U;
    u64 m_enqueued = 0U; // flights enqueued so far
    usize m_stalled = 0U;
};

} // namespace crd::net::testing
