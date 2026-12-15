// crd-net stream host board (NET-REACH, design S87): the stream host's readiness under load. One process runs a server
// thread and a client thread over the loopback's TCP, so its CPU time is both ends' and nothing else's.
//
// Usage: crd-stream-board --host poller|qmux --connections N --exchanges N --bytes N
//
//   poller  N connections between two TcpPollers: the client writes `bytes` on each, the server echoes what it reads,
//           and the client writes again once the whole message came back, `exchanges` times a connection. A turn of
//           either end is a wait, a read and a write a connection, so the ready set's path is most of its cost.
//   qmux    the same over N QmuxHost connections (QMux over TLS 1.3, X25519 and AES-128-GCM, the server's Ed25519 key
//           pinned), one bidirectional stream each: the product path over the same poller.
//
// Prints one line once every exchange is done, or names the failure on standard error and exits 1:
//   stream-board host=H connections=N bytes=B exchanges=E cpu_ns=C wall_ns=W per_cpu_s=X per_wall_s=Y
// timed from the client's first message (every connection made, every handshake done) to its last echo; CPU is the
// process's, both threads, and a rate 0 where the span read none. scripts/ab-board.py interleaves builds of it.

#include <crd/containers/span.hpp>
#include <crd/containers/string_view.hpp>
#include <crd/core/platform.hpp>
#include <crd/core/types.hpp>
#include <crd/crypto/provider.hpp>
#include <crd/crypto/tls.hpp>
#include <crd/memory/allocator.hpp>
#include <crd/net/ingress.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/qmux.hpp>
#include <crd/net/qmux_host.hpp>
#include <crd/net/stream_poller.hpp>
#include <crd/net/stream_socket.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#if CRD_OS_WINDOWS
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace
{
using namespace crd;
using namespace crd::crypto;
using namespace crd::net;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::containers::StringView;

constexpr u32 kMaxConnections = 1024U;
constexpr usize kMaxBytes = 16384U;
constexpr usize kReports = 256U;
constexpr u64 kWaitNs = 1'000'000U;
constexpr u64 kRunNs = 120'000'000'000U;
constexpr StringView kServerName = "cerid.test";
constexpr StringView kProtocols[] = {"cerid-board"};
constexpr AlgorithmId kSignatures[] = {AlgorithmId::Ed25519};
constexpr AlgorithmId kGroups[] = {AlgorithmId::X25519};
constexpr AlgorithmId kAeads[] = {AlgorithmId::Aes128Gcm};
constexpr u8 kSeed[32] = {0x5B, 0x0A, 0x7D};
constexpr u8 kFill[kMaxBytes] = {};

struct Options
{
    bool qmux = false;
    u64 connections = 0U;
    u64 exchanges = 0U;
    u64 bytes = 0U;
};

// The process's user and system time, every thread's.
u64 process_cpu_ns() noexcept
{
#if CRD_OS_WINDOWS
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (::GetProcessTimes(::GetCurrentProcess(), &created, &exited, &kernel, &user) == 0)
    {
        return 0U;
    }
    const u64 ticks = ((u64{kernel.dwHighDateTime} << 32U) | kernel.dwLowDateTime) +
                      ((u64{user.dwHighDateTime} << 32U) | user.dwLowDateTime);
    return ticks * 100U;
#else
    rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage) != 0)
    {
        return 0U;
    }
    const u64 seconds = static_cast<u64>(usage.ru_utime.tv_sec) + static_cast<u64>(usage.ru_stime.tv_sec);
    const u64 micros = static_cast<u64>(usage.ru_utime.tv_usec) + static_cast<u64>(usage.ru_stime.tv_usec);
    return seconds * 1'000'000'000U + micros * 1'000U;
#endif
}

// What both threads share: the port, the client's verdict and the timed span.
struct Shared
{
    std::atomic<u32> port{0U};
    std::atomic<bool> stop{false};
    std::atomic<bool> failed{false};
    u64 cpu_ns = 0U;
    u64 wall_ns = 0U;
};

void fail(Shared& shared, const char* what) noexcept
{
    std::fprintf(stderr, "crd-stream-board: %s\n", what);
    shared.failed.store(true);
    shared.stop.store(true);
}

// The timed span, begun once every connection stands and ended at the last echo.
class Timed
{
public:
    explicit Timed(const HostClock& clock) noexcept : m_clock(clock) {}
    void begin() noexcept
    {
        m_wall = m_clock.monotonic_ns();
        m_cpu = process_cpu_ns();
    }
    void end(Shared& shared) const noexcept
    {
        shared.cpu_ns = process_cpu_ns() - m_cpu;
        shared.wall_ns = m_clock.monotonic_ns() - m_wall;
    }

private:
    const HostClock& m_clock;
    u64 m_wall = 0U;
    u64 m_cpu = 0U;
};

// ---- poller ---------------------------------------------------------------------------------------------------------

// A server connection's echo still owed to its socket.
struct Owed
{
    u8 bytes[kMaxBytes];
    usize size = 0U;
};

// Writes what `owed` holds, keeping what the socket did not take; false when the socket failed.
bool flush(StreamSocket& socket, Owed& owed) noexcept
{
    if (owed.size == 0U)
    {
        return true;
    }
    const StreamResult result = socket.write(ConstSpan<u8>(owed.bytes, owed.size));
    if (result.error != SocketError::None && result.error != SocketError::Busy)
    {
        return false;
    }
    std::memmove(owed.bytes, owed.bytes + result.bytes, owed.size - result.bytes);
    owed.size -= result.bytes;
    return true;
}

void poller_server(memory::IAllocator& allocator, const Options& options, Shared& shared) noexcept
{
    TcpListenOptions listen;
    listen.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    SocketError error = SocketError::None;
    TcpListener listener = TcpListener::open(listen, error);
    const u32 slots = static_cast<u32>(options.connections);
    TcpPoller poller(allocator, slots, &listener);
    static Owed owed[kMaxConnections];
    StreamSocket* sockets[kMaxConnections] = {};
    if (error != SocketError::None || !poller.ready())
    {
        fail(shared, "the server's poller could not be made");
        return;
    }
    shared.port.store(listener.local_endpoint().port);
    u32 accepted = 0U;
    while (!shared.stop.load(std::memory_order_relaxed))
    {
        StreamReady reports[kReports];
        const usize count = poller.wait(Span<StreamReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            const u32 token = reports[at].token;
            if (token == kStreamListener)
            {
                while (accepted < slots && (sockets[accepted] = poller.accept(accepted, error)) != nullptr)
                {
                    ++accepted;
                }
                continue;
            }
            StreamSocket& socket = *sockets[token];
            Owed& out = owed[token];
            if ((reports[at].ready & kStreamReadable) != 0U && out.size < kMaxBytes)
            {
                const StreamResult read = socket.read(Span<u8>(out.bytes + out.size, kMaxBytes - out.size));
                if (read.ended || (read.error != SocketError::None && read.error != SocketError::Busy))
                {
                    poller.close(token, false);
                    continue;
                }
                out.size += read.bytes;
            }
            if (!flush(socket, out))
            {
                poller.close(token, true);
                continue;
            }
            poller.interest(token, out.size != 0U ? kStreamWritable : kStreamReadable);
        }
    }
}

void poller_client(memory::IAllocator& allocator, const Options& options, const HostClock& clock,
                   Shared& shared) noexcept
{
    const u32 slots = static_cast<u32>(options.connections);
    TcpPoller poller(allocator, slots, nullptr);
    StreamSocket* sockets[kMaxConnections] = {};
    u64 echoed[kMaxConnections] = {};
    u64 exchanges[kMaxConnections] = {};
    const Endpoint server{IpAddress::v4_loopback(), static_cast<u16>(shared.port.load())};
    for (u32 slot = 0U; slot < slots && poller.ready(); ++slot)
    {
        SocketError error = SocketError::None;
        sockets[slot] = poller.connect(slot, server, IpAddress{}, error);
        if (sockets[slot] == nullptr)
        {
            fail(shared, "a connection could not start");
            return;
        }
    }
    if (!poller.ready())
    {
        fail(shared, "the client's poller could not be made");
        return;
    }
    const ConstSpan<u8> message(kFill, static_cast<usize>(options.bytes));
    const auto send = [&](u32 slot) noexcept
    {
        // A message the socket takes only in part is a failure: the board's are a few KiB, far under its buffer.
        const StreamResult wrote = sockets[slot]->write(message);
        return wrote.error == SocketError::None && wrote.bytes == message.size();
    };
    Timed span(clock);
    u32 made = 0U;
    u32 done = 0U;
    const u64 deadline = clock.monotonic_ns() + kRunNs;
    while (done < slots && !shared.stop.load(std::memory_order_relaxed) && clock.monotonic_ns() < deadline)
    {
        StreamReady reports[kReports];
        const usize count = poller.wait(Span<StreamReady>(reports, kReports), kWaitNs);
        for (usize at = 0U; at < count; ++at)
        {
            const u32 slot = reports[at].token;
            if (made < slots && (reports[at].ready & kStreamWritable) != 0U && echoed[slot] == 0U &&
                exchanges[slot] == 0U)
            {
                if (poller.connected(slot) != SocketError::None)
                {
                    fail(shared, "a connection failed");
                    return;
                }
                poller.interest(slot, kStreamReadable);
                if (++made == slots)
                {
                    span.begin();
                    for (u32 each = 0U; each < slots; ++each)
                    {
                        if (!send(each))
                        {
                            fail(shared, "a message was not taken whole");
                            return;
                        }
                    }
                }
                continue;
            }
            if ((reports[at].ready & kStreamReadable) == 0U)
            {
                continue;
            }
            u8 bytes[kMaxBytes];
            const StreamResult read = sockets[slot]->read(Span<u8>(bytes, kMaxBytes));
            if (read.ended || (read.error != SocketError::None && read.error != SocketError::Busy))
            {
                fail(shared, "the server ended a connection");
                return;
            }
            echoed[slot] += read.bytes;
            if (echoed[slot] < options.bytes)
            {
                continue;
            }
            echoed[slot] = 0U;
            if (++exchanges[slot] == options.exchanges)
            {
                ++done;
            }
            else if (!send(slot))
            {
                fail(shared, "a message was not taken whole");
                return;
            }
        }
    }
    if (done < slots)
    {
        fail(shared, "the run outlasted its deadline");
        return;
    }
    span.end(shared);
    for (u32 slot = 0U; slot < slots; ++slot)
    {
        poller.close(slot, false);
    }
    shared.stop.store(true);
}

// ---- qmux -----------------------------------------------------------------------------------------------------------

// One connection's exchange: a client's stream 0, its echo counted; a server's, what it read still to be echoed.
struct Exchange
{
    QuicHandle handle;
    bool opened = false;
    u64 echoed = 0U;
    u64 exchanges = 0U;
    u64 owed = 0U;
};

class Board final : public QmuxHostEvents
{
public:
    Board(const Options& options, bool client, const HostClock& clock, Shared& shared) noexcept
        : m_options(options), m_client(client), m_span(clock), m_shared(shared)
    {
    }

    void on_accept(QuicHandle, QmuxConnection&, const Endpoint&) noexcept override {}

    void on_service(QuicHandle handle, QmuxConnection& connection, u64) noexcept override
    {
        Exchange& work = m_work[handle.slot];
        work.handle = handle;
        if (connection.state() != QmuxState::Established || !connection.peer_parameters_known())
        {
            return;
        }
        QuicStreamSet& set = connection.streams();
        if (m_client)
        {
            serve_client(work, set);
        }
        else
        {
            serve_server(work, set);
        }
        QuicStreamEvent event;
        while (set.poll(event))
        {
        }
    }

    void on_closed(QuicHandle, const QmuxConnection&, SocketError) noexcept override
    {
        if (!m_shared.stop.load(std::memory_order_relaxed) && !m_closing)
        {
            fail(m_shared, "a connection closed before its exchanges ended");
        }
    }

    // The client's: every connection established, every exchange done.
    [[nodiscard]] bool done() const noexcept { return m_done == m_options.connections; }
    void closing() noexcept { m_closing = true; }
    void end() const noexcept { m_span.end(m_shared); }

    // A client's: wakes every connection once all stand, the timed span's start.
    void start_when_ready(QmuxHost& host) noexcept
    {
        if (m_started || m_ready < m_options.connections)
        {
            return;
        }
        m_started = true;
        m_span.begin();
        for (u32 slot = 0U; slot < m_options.connections; ++slot)
        {
            host.wake(m_work[slot].handle);
        }
    }

private:
    void serve_client(Exchange& work, QuicStreamSet& set) noexcept
    {
        if (!work.opened)
        {
            work.opened = set.open(true, m_stream) == QuicStreamError::None;
            m_ready += work.opened ? 1U : 0U;
            return;
        }
        if (!m_started)
        {
            return;
        }
        if (work.exchanges == 0U && work.echoed == 0U && work.owed == 0U)
        {
            work.owed = m_options.bytes; // the first message
        }
        for (QuicStreamRead piece = set.peek(m_stream); !piece.data.empty(); piece = set.peek(m_stream))
        {
            if (set.consume(m_stream, piece.data.size()) != QuicStreamError::None)
            {
                fail(m_shared, "a client's read was refused");
                return;
            }
            work.echoed += piece.data.size();
        }
        if (work.echoed >= m_options.bytes && work.exchanges < m_options.exchanges)
        {
            work.echoed -= m_options.bytes;
            ++work.exchanges;
            m_done += work.exchanges == m_options.exchanges ? 1U : 0U;
            work.owed += work.exchanges < m_options.exchanges ? m_options.bytes : 0U;
        }
        write_owed(work, set);
    }

    void serve_server(Exchange& work, QuicStreamSet& set) noexcept
    {
        for (QuicStreamRead piece = set.peek(m_stream); !piece.data.empty(); piece = set.peek(m_stream))
        {
            if (set.consume(m_stream, piece.data.size()) != QuicStreamError::None)
            {
                fail(m_shared, "a server's read was refused");
                return;
            }
            work.owed += piece.data.size();
        }
        write_owed(work, set);
    }

    void write_owed(Exchange& work, QuicStreamSet& set) noexcept
    {
        while (work.owed != 0U)
        {
            const usize want = work.owed < kMaxBytes ? static_cast<usize>(work.owed) : kMaxBytes;
            usize taken = 0U;
            if (set.write(m_stream, ConstSpan<u8>(kFill, want), false, taken) != QuicStreamError::None || taken == 0U)
            {
                return; // the stream's buffer is full: its credit serves the connection again
            }
            work.owed -= taken;
        }
    }

    Options m_options;
    bool m_client = false;
    Timed m_span;
    Shared& m_shared;
    Exchange m_work[kMaxConnections] = {};
    u64 m_stream = 0U; // the client's first bidirectional stream, at both ends
    u64 m_ready = 0U;
    u64 m_done = 0U;
    bool m_started = false;
    bool m_closing = false;
};

QmuxConfig qmux_config(const TlsContext* context) noexcept
{
    QmuxConfig config;
    config.tls = context;
    config.streams.peer_bidi = 1U;
    config.streams.local_bidi = 1U;
    config.streams.peer_uni = 1U;
    config.streams.local_uni = 1U;
    config.streams.receive_bytes = 65536U;
    config.streams.send_bytes = 65536U;
    config.streams.stream_window = 65536U;
    config.streams.connection_window = 1U << 20U;
    config.streams.connection_max_window = 1U << 22U;
    return config;
}

void qmux_server(memory::IAllocator& allocator, const Options& options, const TlsContext& context,
                 const HostClock& clock, Shared& shared) noexcept
{
    TcpListenOptions listen;
    listen.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    SocketError error = SocketError::None;
    TcpListener listener = TcpListener::open(listen, error);
    const u32 slots = static_cast<u32>(options.connections);
    TcpPoller poller(allocator, slots + 1U, &listener);
    HandshakeBuckets buckets(allocator, HandshakeRules{});
    static Board board(options, false, clock, shared);
    QmuxHostConfig config;
    config.connection = qmux_config(&context);
    config.connections = slots;
    QmuxHost host(allocator, poller, clock, &buckets, board, config);
    if (error != SocketError::None || !poller.ready() || !host.ready())
    {
        fail(shared, "the server's host could not be made");
        return;
    }
    shared.port.store(listener.local_endpoint().port);
    while (!shared.stop.load(std::memory_order_relaxed))
    {
        static_cast<void>(host.poll(kWaitNs));
    }
    board.closing();
    const QmuxHostCounters& counters = host.counters();
    if (counters.refused_full + counters.refused_rate + counters.refused_start != 0U)
    {
        fail(shared, "the server refused a connection");
    }
}

void qmux_client(memory::IAllocator& allocator, const Options& options, const TlsContext& context,
                 const HostClock& clock, Shared& shared) noexcept
{
    const u32 slots = static_cast<u32>(options.connections);
    TcpPoller poller(allocator, slots, nullptr);
    static Board board(options, true, clock, shared);
    QmuxHostConfig config;
    config.connection = qmux_config(nullptr);
    config.connections = slots;
    QmuxHost host(allocator, poller, clock, nullptr, board, config);
    if (!poller.ready() || !host.ready())
    {
        fail(shared, "the client's host could not be made");
        return;
    }
    QmuxConnect request;
    request.server = Endpoint{IpAddress::v4_loopback(), static_cast<u16>(shared.port.load())};
    request.tls = &context;
    for (u32 slot = 0U; slot < slots; ++slot)
    {
        SocketError error = SocketError::None;
        if (!host.connect(request, clock.monotonic_ns(), error).valid())
        {
            fail(shared, "a connection could not start");
            return;
        }
    }
    const u64 deadline = clock.monotonic_ns() + kRunNs;
    while (!board.done() && !shared.stop.load(std::memory_order_relaxed) && clock.monotonic_ns() < deadline)
    {
        static_cast<void>(host.poll(kWaitNs));
        board.start_when_ready(host);
    }
    if (!board.done())
    {
        fail(shared, "the run outlasted its deadline");
        return;
    }
    board.end();
    board.closing();
    shared.stop.store(true);
}

bool tls_context(bool client, TlsCredential& credential, TlsContext& context) noexcept
{
    SigningKey key;
    if (key.from_seed(AlgorithmId::Ed25519, ConstSpan<u8>(kSeed, sizeof(kSeed))) != CryptoError::None ||
        credential.init(key, kServerName) != TlsError::None)
    {
        return false;
    }
    static KeyId pin;
    pin = credential.key_id();
    TlsConfig tls;
    tls.role = client ? TlsRole::Client : TlsRole::Server;
    tls.groups = ConstSpan<AlgorithmId>(kGroups, 1U);
    tls.aeads = ConstSpan<AlgorithmId>(kAeads, 1U);
    tls.server_name = kServerName;
    tls.application_protocols = ConstSpan<StringView>(kProtocols);
    if (client)
    {
        tls.signatures = kSignatures;
        tls.pinned = ConstSpan<KeyId>(&pin, 1U);
    }
    else
    {
        tls.credential = &credential;
    }
    return context.init(tls) == TlsError::None;
}

bool parse(int argc, char** argv, Options& options) noexcept
{
    if (argc % 2 == 0)
    {
        return false;
    }
    for (int at = 1; at + 1 < argc; at += 2)
    {
        const char* const name = argv[at];
        const char* const value = argv[at + 1];
        char* end = nullptr;
        const u64 number = std::strtoull(value, &end, 10);
        const bool numeric = end != value && *end == '\0';
        if (std::strcmp(name, "--host") == 0)
        {
            options.qmux = std::strcmp(value, "qmux") == 0;
            if (!options.qmux && std::strcmp(value, "poller") != 0)
            {
                return false;
            }
        }
        else if (std::strcmp(name, "--connections") == 0 && numeric)
        {
            options.connections = number;
        }
        else if (std::strcmp(name, "--exchanges") == 0 && numeric)
        {
            options.exchanges = number;
        }
        else if (std::strcmp(name, "--bytes") == 0 && numeric)
        {
            options.bytes = number;
        }
        else
        {
            return false;
        }
    }
    return options.connections != 0U && options.connections <= kMaxConnections && options.exchanges != 0U &&
           options.bytes != 0U && options.bytes <= kMaxBytes;
}
} // namespace

int main(int argc, char** argv)
{
    Options options;
    if (!parse(argc, argv, options))
    {
        std::fputs("usage: crd-stream-board --host poller|qmux --connections N --exchanges N --bytes N\n", stderr);
        return 2;
    }
    memory::IAllocator& allocator = *memory::default_allocator();
    const HostClock clock;
    Shared shared;
    static TlsCredential server_credential;
    static TlsCredential client_credential;
    static TlsContext server_context;
    static TlsContext client_context;
    if (options.qmux && (!tls_context(false, server_credential, server_context) ||
                         !tls_context(true, client_credential, client_context)))
    {
        std::fputs("crd-stream-board: the TLS contexts could not be made\n", stderr);
        return 1;
    }
    std::thread server(
        [&]
        {
            if (options.qmux)
            {
                qmux_server(allocator, options, server_context, clock, shared);
            }
            else
            {
                poller_server(allocator, options, shared);
            }
        });
    while (shared.port.load() == 0U && !shared.failed.load())
    {
        std::this_thread::yield();
    }
    if (!shared.failed.load())
    {
        if (options.qmux)
        {
            qmux_client(allocator, options, client_context, clock, shared);
        }
        else
        {
            poller_client(allocator, options, clock, shared);
        }
    }
    shared.stop.store(true);
    server.join();
    if (shared.failed.load())
    {
        return 1;
    }
    // A span shorter than the host's CPU clock (Windows counts it in ticks of 15.6 ms) reads no CPU: no rate then.
    const double total = static_cast<double>(options.connections * options.exchanges);
    const double cpu_s = static_cast<double>(shared.cpu_ns) / 1e9;
    const double wall_s = static_cast<double>(shared.wall_ns) / 1e9;
    std::printf("stream-board host=%s connections=%llu bytes=%llu exchanges=%.0f cpu_ns=%llu wall_ns=%llu "
                "per_cpu_s=%.1f per_wall_s=%.1f\n",
                options.qmux ? "qmux" : "poller", static_cast<unsigned long long>(options.connections),
                static_cast<unsigned long long>(options.bytes), total, static_cast<unsigned long long>(shared.cpu_ns),
                static_cast<unsigned long long>(shared.wall_ns), cpu_s > 0.0 ? total / cpu_s : 0.0,
                wall_s > 0.0 ? total / wall_s : 0.0);
    return 0;
}
