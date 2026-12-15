// crd-fuzz-net-turn-stream: one TURN client's connection to its server over TCP (NET-REACH;
// docs/design/network-foundation.md#turn-client, S86 decision 8) under the bounded fuzz harness (REPO.DEV.9;
// docs/design/test-instruments.md). A TurnStream over the test's pipes, its server end the program's: requests,
// indications and ChannelData sent at any size, the server's bytes (whole messages of any size, oversize ones, cut
// ones, raw bytes) in any split, the server's reads, stalls, its end and resets, failed writes and connects, closes and
// reopenings.
//
// Input: a configuration byte, then operations, each an operation byte (its low four bits the operation, its high
// ones flags) and what it reads.
//
// Oracles. What next() hands on is exactly the server's messages up to receive_bytes, in order, those longer read past,
// and the connection ends Invalid exactly where the server's bytes begin no message; at the server's end nothing
// whole is left unhanded. What the server reads is a prefix of the messages send() took, each padded to four with
// zeros, and all of them once the pipe has room. send() takes or refuses by its rule: a request when it fits, anything
// else when it leaves the requests' room; a request it cannot take ends the connection Refused. Interests are readable
// exactly while the receive side reads and writable exactly while a write is blocked; no ready slot is served twice
// without progress. Nothing is allocated after construction, and everything comes back.
#include "../stream_pipe_fixture.hpp"

#include <crd/fuzz/harness.hpp>
#include <crd/net/turn_stream.hpp>

#include <cstring>
#include <new>

namespace
{
using crd::u16;
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using namespace crd::net;
using namespace crd::net::testing;

const Endpoint kClient{IpAddress::v4(198U, 51U, 100U, 7U), 40000U};
const Endpoint kServer{IpAddress::v4(192U, 0U, 2U, 1U), 3478U};
constexpr usize kWireBytes = 256U * 1024U;
constexpr usize kMessageBytes = 20000U;

struct Input
{
    const u8* data;
    usize size;
    usize at = 0U;

    [[nodiscard]] bool done() const { return at >= size; }
    u8 byte() { return (at < size) ? data[at++] : u8{0U}; }
    u16 half()
    {
        const u16 high = byte(); // sequenced: the operands of | are not
        return static_cast<u16>((high << 8U) | byte());
    }
    // The next `count` bytes into `out`, which keeps what it held past the input's end (zeros, as byte() reads it).
    void take(u8* out, usize count)
    {
        const usize taken = (count < size - at) ? count : size - at;
        if (taken != 0U)
        {
            std::memcpy(out, data + at, taken);
            at += taken;
        }
    }
};

// A STUN message of `bytes` (20 and up, a whole of fours) of `type`, an optional attribute filling it.
usize stun(u8* out, usize bytes, u16 type, u8 id)
{
    std::memset(out, 0, bytes);
    out[0] = static_cast<u8>(type >> 8U);
    out[1] = static_cast<u8>(type);
    out[2] = static_cast<u8>((bytes - 20U) >> 8U);
    out[3] = static_cast<u8>(bytes - 20U);
    out[4] = 0x21U;
    out[5] = 0x12U;
    out[6] = 0xA4U;
    out[7] = 0x42U;
    out[8] = id;
    if (bytes > 20U)
    {
        out[20] = 0x80U;
        out[21] = 0x77U;
        out[22] = static_cast<u8>((bytes - 24U) >> 8U);
        out[23] = static_cast<u8>(bytes - 24U);
        std::memset(out + 24, id, bytes - 24U);
    }
    return bytes;
}

usize channel_data(u8* out, usize data, u8 fill)
{
    out[0] = static_cast<u8>(0x40U | (fill & 0x0FU));
    out[1] = fill;
    out[2] = static_cast<u8>(data >> 8U);
    out[3] = static_cast<u8>(data);
    std::memset(out + 4, fill, data);
    return 4U + data;
}

class Run
{
public:
    explicit Run(crd::fuzz::BudgetAllocator& allocator, const TurnStreamConfig& config)
        : m_client(m_network, kClient), m_server(m_network, kServer), m_stream(allocator, config, m_client, 0U),
          m_config(config)
    {
        m_network.listener = &m_server;
        CRD_FUZZ_REQUIRE(m_stream.ready());
    }

    void open(bool fail)
    {
        m_network.connected_error = fail ? SocketError::TimedOut : SocketError::None;
        SocketError error = SocketError::None;
        const bool opened = m_stream.open(kServer, kClient.address, error);
        CRD_FUZZ_REQUIRE(m_client.last_from == kClient.address);
        if (!opened)
        {
            CRD_FUZZ_REQUIRE(m_stream.state() != TurnStreamState::Closed || m_stream.end() == TurnStreamEnd::Socket);
            return;
        }
        SocketError accepted = SocketError::None;
        StreamSocket* const socket = m_server.accept(0U, accepted);
        CRD_FUZZ_REQUIRE(socket != nullptr);
        m_socket = static_cast<PipeSocket*>(socket);
        m_link = m_client.link_of(0U);
        m_in_size = 0U;
        m_ref_at = 0U;
        m_out_size = 0U;
        m_read = 0U;
        m_server_ended = false;
        m_broken = false;
    }

    // The client sends `message` unpadded; send()'s answer checked against its rule.
    void send(ConstSpan<u8> message)
    {
        const TurnStreamState before = m_stream.state();
        const bool live = before == TurnStreamState::Connecting || before == TurnStreamState::Open;
        const usize framed = turn_stream_bytes(message.size());
        const usize free = m_config.send_bytes - m_stream.held();
        const bool asks = message[0] < 0x40U && (message[0] & 0x01U) == 0U && (message[1] & 0x10U) == 0U;
        const usize room = usize{m_config.requests} * kTurnRequestBytes;
        const bool fits = framed <= free && (asks || framed + room <= free);
        const u64 dropped = m_stream.counters().dropped;
        if (live && fits && m_out_size + framed > kWireBytes)
        {
            return; // past what the model holds
        }
        const bool took = m_stream.send(message);
        if (!live)
        {
            CRD_FUZZ_REQUIRE(!took);
            return;
        }
        if (!fits)
        {
            CRD_FUZZ_REQUIRE(!took);
            if (asks)
            {
                CRD_FUZZ_REQUIRE(m_stream.state() == TurnStreamState::Closed);
                CRD_FUZZ_REQUIRE(m_stream.end() == TurnStreamEnd::Refused);
            }
            else
            {
                CRD_FUZZ_REQUIRE(m_stream.counters().dropped == dropped + 1U);
                CRD_FUZZ_REQUIRE(m_stream.state() == before);
            }
            return;
        }
        std::memcpy(m_out + m_out_size, message.data(), message.size());
        std::memset(m_out + m_out_size + message.size(), 0, framed - message.size());
        m_out_size += framed;
        if (!took)
        {
            // Only a write the socket failed refuses a message that fits.
            CRD_FUZZ_REQUIRE(m_stream.state() == TurnStreamState::Closed);
            CRD_FUZZ_REQUIRE(m_stream.end() == TurnStreamEnd::Socket);
        }
        check_interests();
    }

    // The server writes `bytes` as far as its pipe takes them.
    void server_write(ConstSpan<u8> bytes)
    {
        if (m_socket == nullptr || m_server_ended || m_broken || m_in_size + bytes.size() > kWireBytes)
        {
            return;
        }
        const StreamResult result = m_socket->write(bytes);
        std::memcpy(m_in + m_in_size, bytes.data(), result.bytes);
        m_in_size += result.bytes;
    }

    void server_read(usize most)
    {
        if (m_socket == nullptr || m_broken)
        {
            return;
        }
        u8 buffer[4096];
        while (most != 0U)
        {
            const usize want = (most < sizeof(buffer)) ? most : sizeof(buffer);
            const StreamResult result = m_socket->read(Span<u8>(buffer, want));
            if (result.bytes == 0U)
            {
                break;
            }
            // What the server reads is what was taken, in order and padded.
            CRD_FUZZ_REQUIRE(m_read + result.bytes <= m_out_size);
            CRD_FUZZ_REQUIRE(std::memcmp(buffer, m_out + m_read, result.bytes) == 0);
            m_read += result.bytes;
            most -= result.bytes;
        }
    }

    void server_end()
    {
        if (m_socket != nullptr && !m_broken && !m_server_ended)
        {
            m_server_ended = m_socket->shutdown_send() == SocketError::None;
        }
    }

    void server_reset()
    {
        if (m_link != nullptr && m_socket != nullptr && !m_broken)
        {
            m_link->to_server.reset = true;
            m_link->to_client.reset = true;
            m_broken = true;
        }
    }

    void fail_writes()
    {
        if (m_link != nullptr && m_stream.state() == TurnStreamState::Open)
        {
            m_link->client.write_error = SocketError::Reset;
            m_broken = true;
        }
    }

    void limit(usize bytes)
    {
        if (m_link != nullptr)
        {
            m_link->to_server.limit = bytes;
            m_link->to_client.limit = bytes;
        }
    }

    void close(bool reset)
    {
        m_stream.close(reset);
        CRD_FUZZ_REQUIRE(m_stream.state() != TurnStreamState::Connecting && m_stream.state() != TurnStreamState::Open);
    }

    // Waits once and serves what is ready; true when a slot was reported.
    bool turn()
    {
        StreamReady ready[4];
        const usize count = m_client.wait(Span<StreamReady>(ready, 4U), 0U);
        bool reported = false;
        for (usize index = 0U; index < count; ++index)
        {
            if (ready[index].token != 0U)
            {
                continue;
            }
            reported = true;
            const TurnStreamState state = m_stream.state();
            const u64 progress = this->progress();
            m_stream.serve(ready[index].ready);
            drain();
            // A ready slot served with nothing to show for it (a connection being made aside) spins its owner.
            if (state == TurnStreamState::Open && m_stream.state() == TurnStreamState::Open &&
                this->progress() == progress)
            {
                ++m_idle;
                CRD_FUZZ_REQUIRE(m_idle < 2U);
            }
            else
            {
                m_idle = 0U;
            }
        }
        check_interests();
        return reported;
    }

    // Everything settles: the pipes unstalled, every byte read, every message handed on.
    void finish()
    {
        limit(kPipeBytes);
        for (u32 round = 0U; round < 4096U; ++round)
        {
            server_read(kPipeBytes);
            if (!turn() && (m_stream.state() != TurnStreamState::Open || m_stream.held() == 0U))
            {
                break;
            }
        }
        server_read(kPipeBytes);
        if (m_stream.state() == TurnStreamState::Open && !m_broken)
        {
            CRD_FUZZ_REQUIRE(m_stream.held() == 0U);
            CRD_FUZZ_REQUIRE(m_read == m_out_size);
            CRD_FUZZ_REQUIRE(!whole_left());
        }
        m_stream.close(true);
    }

private:
    [[nodiscard]] u64 progress() const
    {
        const TurnStreamCounters& counters = m_stream.counters();
        const u64 pipes = (m_link == nullptr) ? 0U : u64{m_link->to_client.size} + m_link->to_server.size;
        return counters.received + counters.oversize + m_stream.held() + pipes * 7919U;
    }

    void drain()
    {
        ConstSpan<u8> message;
        while (m_stream.next(message))
        {
            expect(message);
        }
        const TurnStreamState state = m_stream.state();
        if (state != TurnStreamState::Closed || m_socket == nullptr)
        {
            return;
        }
        // Ended exactly where the server's bytes stop making messages.
        if (m_stream.end() == TurnStreamEnd::Invalid)
        {
            CRD_FUZZ_REQUIRE(reference().kind == TurnFrameKind::Invalid);
        }
        if (m_stream.end() == TurnStreamEnd::Ended)
        {
            CRD_FUZZ_REQUIRE(m_server_ended);
            CRD_FUZZ_REQUIRE(!whole_left());
        }
        m_socket = nullptr;
        m_link = nullptr;
    }

    // The server's next message no longer than the buffer, past those longer; `at` where it begins.
    [[nodiscard]] TurnFrame reference()
    {
        for (;;)
        {
            const TurnFrame frame = turn_frame(ConstSpan<u8>(m_in + m_ref_at, m_in_size - m_ref_at));
            if (frame.kind == TurnFrameKind::Invalid || frame.bytes <= m_config.receive_bytes)
            {
                return frame;
            }
            if (m_ref_at + frame.bytes > m_in_size)
            {
                return TurnFrame{TurnFrameKind::Partial, frame.bytes};
            }
            m_ref_at += frame.bytes;
        }
    }

    void expect(ConstSpan<u8> message)
    {
        const TurnFrame frame = reference();
        CRD_FUZZ_REQUIRE(frame.kind == TurnFrameKind::Stun || frame.kind == TurnFrameKind::ChannelData);
        CRD_FUZZ_REQUIRE(frame.bytes == message.size());
        CRD_FUZZ_REQUIRE(std::memcmp(m_in + m_ref_at, message.data(), message.size()) == 0);
        m_ref_at += frame.bytes;
    }

    // Whether a whole message the client takes is still unhanded.
    [[nodiscard]] bool whole_left()
    {
        const TurnFrame frame = reference();
        return frame.kind == TurnFrameKind::Stun || frame.kind == TurnFrameKind::ChannelData;
    }

    void check_interests() const
    {
        if (m_stream.state() != TurnStreamState::Open)
        {
            return;
        }
        CRD_FUZZ_REQUIRE(m_client.interests_of(0U) == m_stream.interests());
        CRD_FUZZ_REQUIRE(((m_stream.interests() & kStreamWritable) != 0U) == (m_stream.held() != 0U));
    }

    PipeNetwork m_network;
    PipePoller m_client;
    PipePoller m_server;
    TurnStream m_stream;
    TurnStreamConfig m_config;
    PipeSocket* m_socket = nullptr;
    PipeLink* m_link = nullptr;
    u8 m_in[kWireBytes] = {}; // what the server wrote on this connection
    usize m_in_size = 0U;
    usize m_ref_at = 0U;       // the next message's place in m_in, as the client should hand it on
    u8 m_out[kWireBytes] = {}; // what send() took on this connection, padded
    usize m_out_size = 0U;
    usize m_read = 0U;
    bool m_server_ended = false;
    bool m_broken = false; // reset or failing: no oracle on what the pipes still carry
    u32 m_idle = 0U;
};

void go(Input input)
{
    crd::fuzz::BudgetAllocator allocator;
    const u8 control = input.byte();
    TurnStreamConfig config;
    config.receive_bytes = 1280U + 512U * (control & 0x07U);
    config.requests = 1U + ((control >> 3U) & 0x03U);
    config.send_bytes = static_cast<u32>(config.requests * kTurnRequestBytes) + kTurnStreamDataBytes +
                        1024U * ((control >> 5U) & 0x07U);
    alignas(Run) static unsigned char storage[sizeof(Run)];
    Run* const run = new (storage) Run(allocator, config);
    const usize allocations = allocator.allocations();
    run->open(false);
    static u8 message[kMessageBytes];
    while (!input.done())
    {
        const u8 op = input.byte();
        // The low four bits choose the operation, the high ones its flags.
        const u8 kind = static_cast<u8>((op & 0x0FU) % 12U);
        switch (kind)
        {
            case 0U: // a request, up to the largest the client writes and past it
            {
                const usize bytes = 20U + 4U * ((op & 0x80U) != 0U ? input.half() % 1500U : input.byte() % 64U);
                run->send(ConstSpan<u8>(message, stun(message, bytes, 0x0003U, input.byte())));
                break;
            }
            case 1U: // ChannelData, any length
            {
                const usize data = ((op & 0x80U) != 0U) ? input.half() % (kMessageBytes - 4U) : input.byte();
                run->send(ConstSpan<u8>(message, channel_data(message, data, input.byte())));
                break;
            }
            case 2U: // a Send or Binding indication
            {
                const usize bytes = 20U + 4U * (input.byte() % 400U);
                run->send(ConstSpan<u8>(message, stun(message, bytes, (op & 0x80U) != 0U ? 0x0016U : 0x0011U, 1U)));
                break;
            }
            case 3U: // the server's STUN message, split as the input says
            case 4U: // the server's ChannelData, split as the input says
            {
                usize size = 0U;
                if (kind == 3U)
                {
                    const usize bytes = 20U + 4U * ((op & 0x80U) != 0U ? input.half() % 4900U : input.byte());
                    size = stun(message, bytes, (op & 0x40U) != 0U ? 0x0115U : 0x0103U, input.byte());
                }
                else
                {
                    const usize data = ((op & 0x80U) != 0U) ? input.half() % (kMessageBytes - 8U) : input.byte();
                    size = turn_stream_bytes(channel_data(message, data, input.byte()));
                    std::memset(message + 4U + data, 0, size - 4U - data);
                }
                const usize cut = ((op & 0x20U) != 0U) ? input.half() % (size + 1U) : size;
                usize at = 0U;
                const usize step = 1U + input.byte() * 16U;
                while (at < cut)
                {
                    const usize chunk = (cut - at < step) ? cut - at : step;
                    run->server_write(ConstSpan<u8>(message + at, chunk));
                    at += chunk;
                    static_cast<void>(run->turn());
                }
                break;
            }
            case 5U: // raw bytes from the input
            {
                u8 raw[32] = {};
                const usize count = 1U + input.byte() % sizeof(raw);
                input.take(raw, count);
                run->server_write(ConstSpan<u8>(raw, count));
                break;
            }
            case 6U:
                static_cast<void>(run->turn());
                static_cast<void>(run->turn());
                break;
            case 7U:
                run->server_read(usize{input.byte()} * 64U);
                break;
            case 8U:
                run->limit(usize{input.byte()} * 16U);
                break;
            case 9U:
                if ((op & 0x80U) != 0U)
                {
                    run->server_reset();
                }
                else
                {
                    run->server_end();
                }
                break;
            case 10U:
                if ((op & 0x80U) != 0U)
                {
                    run->fail_writes();
                }
                else
                {
                    run->close((op & 0x40U) != 0U);
                }
                break;
            default:
                run->open((op & 0x80U) != 0U);
                break;
        }
        CRD_FUZZ_REQUIRE(allocator.allocations() == allocations);
    }
    run->finish();
    CRD_FUZZ_REQUIRE(allocator.allocations() == allocations);
    run->~Run();
    CRD_FUZZ_REQUIRE(allocator.live_bytes() == 0U);
}
} // namespace

void crd_fuzz_seeds(crd::fuzz::SeedSink& sink)
{
    struct Seed
    {
        const char* name;
        u8 bytes[40];
        usize size;
    };
    // Programs (the configuration byte first; each operation's bytes as go() reads them).
    const Seed seeds[] = {
        // A request read by the server, its answer written a byte at a time.
        {"request-answer", {0x00U, 0x00U, 0x02U, 0x01U, 0x06U, 0x07U, 0x10U, 0x03U, 0x05U, 0x01U, 0x00U, 0x06U}, 12U},
        // ChannelData of 2,000 bytes past a 1,280-byte buffer, then one that fits.
        {"oversize-channel", {0x00U, 0x84U, 0x07U, 0xD0U, 0x11U, 0x40U, 0x04U, 0x10U, 0x22U, 0x00U, 0x06U, 0x06U}, 12U},
        // A stalled socket: ChannelData of 1,501 bytes (three of padding) until dropped, a request in its room, then
        // the
        // server reads all.
        {"backpressure",
         {0x00U, 0x08U, 0x01U, 0x81U, 0x05U, 0xDDU, 0x33U, 0x81U, 0x05U, 0xDDU, 0x33U, 0x81U, 0x05U,
          0xDDU, 0x33U, 0x00U, 0x10U, 0x07U, 0x07U, 0xFFU, 0x06U, 0x08U, 0xFFU, 0x06U, 0x07U, 0xFFU},
         26U},
        // Bytes no message begins with.
        {"invalid", {0x00U, 0x05U, 0x03U, 0x80U, 0x00U, 0x00U, 0x00U, 0x06U}, 8U},
        // A message cut by the server's end; a new connection whose writes fail under a request.
        {"fin-cut-reopen",
         {0x00U, 0x23U, 0x08U, 0x05U, 0x00U, 0x1CU, 0x00U, 0x09U, 0x06U, 0x0BU, 0x00U, 0x01U, 0x09U, 0x06U, 0x8AU,
          0x00U, 0x01U, 0x02U, 0x06U},
         19U},
        // A whole answer and the server's end in one read: the answer is handed on before the end.
        {"whole-then-fin",
         {0x00U, 0x06U, 0x05U, 0x13U, 0x01U, 0x01U, 0x00U, 0x00U, 0x21U, 0x12U, 0xA4U, 0x42U, 0x01U,
          0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x09U, 0x06U},
         26U},
        // The server's reset; a connection that fails, then one that stands.
        {"reset-reconnect", {0x00U, 0x89U, 0x06U, 0x8BU, 0x06U, 0x0BU, 0x06U, 0x00U, 0x01U, 0x03U, 0x07U, 0x10U}, 12U},
    };
    for (const Seed& seed : seeds)
    {
        sink.add(seed.name, seed.bytes, seed.size);
    }
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0U || size > crd::fuzz::kMaxInputBytes)
    {
        return 0;
    }
    go(Input{data, size});
    return 0;
}
