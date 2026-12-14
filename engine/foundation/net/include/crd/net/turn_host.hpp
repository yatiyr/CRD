#pragma once

// crd-net -- TURN's server on the host's sockets (NET-REACH; contract: docs/design/network-foundation.md#turn-host):
// S85's sans-I/O TurnServer behind listener sockets and one relayed socket per relayed address, every one a slot of a
// DatagramPoller, so a turn costs what is readable however many allocations stand: the host's UdpPoller, or one the
// caller injects (NET-SIM's virtual sockets, a test's), listener i in slot i and the relayed sockets in the slots
// after.
//
//   ports     a relayed address binds a port in first_port to last_port (RFC 8656 section 7.2: 49152 to 65535 by
//             default, never below 1024) as RFC 6056's Algorithm 2 chooses it: drawn from the CSPRNG, and drawn
//             again while the host holds or refuses it, at most port_draws times before the Allocate meets 508;
//             EVEN-PORT draws even ports only, and its R bit binds N + 1 beside N, both or neither.
//   relaying  a listener's datagram goes to TurnServer::on_client, a relayed socket's to on_peer, and every ICMP
//             error about a relayed datagram (where the socket reads them: Linux) to on_icmp. What the server sends is
//             staged per socket and sent once a socket changes or the stage fills, so a turn of peer datagrams leaves a
//             listener in batches; the stage holds two of the host's longest trains, so a train read whole leaves
//             whole. A datagram the host cannot take now is dropped and counted, as the path would.
//   trains    with coalesce_receive, every socket takes UDP GRO (URO on Windows) where the host has it, and its trains
//             are read into train_slots slots of kMaxTrainBytes and split in place, each datagram handed on as its own
//             (IoLoop's way): a client's or a peer's segmented sends reach the server whole, where a socket that takes
//             none makes the kernel segment them on the sender's time. What the server sends leaves segmented where
//             consecutive datagrams to one peer make a train (UdpOptions::segment_send).
//   DF        RFC 8656 section 14: a relayed socket sends with DF set for a Send indication carrying DONT-FRAGMENT
//             (IPv4 to IPv4, as the server decides: section 13 ignores it elsewhere) and with fragmentation allowed
//             otherwise, the incoming DF taken as 0 (section 14's alternate: a socket reports no DF); listeners send
//             with fragmentation allowed. A host whose relayed socket cannot switch it
//             (DatagramSocket::forbid_fragments, asked of one opened at construction) serves without DONT-FRAGMENT,
//             answering it 420 (TurnServerConfig::dont_fragment). A switch a socket refuses later drops the datagram
//             that asked DF, never sent fragmentable, and sends one that did not with DF still set.
//   executor  poll() is one bounded turn that never blocks; wait() waits until a socket is readable or a time; run()
//             turns on a thread of its own until stopped. The host starts no thread.
//   memory    the poller's slots, the free relayed slots, the receive slots and the send stage come from the injected
//             allocator at construction, beside the server's own; a turn allocates nothing.
//   threads   one thread at a time.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/turn.hpp>
#include <crd/net/udp_poller.hpp>

#include <atomic>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{

inline constexpr u32 kTurnMaxListeners = 8U;

struct TurnHostConfig
{
    // The server's; its ipv4, ipv6 and dont_fragment are the host's to set from the addresses below and the relays.
    TurnServerConfig server;
    cont::ConstSpan<Endpoint> listeners; // 1 to kTurnMaxListeners addresses the server answers on (port 0: any)
    bool dual_stack = true;              // an IPv6 listener of the unspecified address also hears IPv4
    // The address each family's relayed sockets bind, unspecified for a family not relayed, and the one a client is
    // told (unspecified: the bound one), for a server behind a one-to-one NAT.
    IpAddress relay_v4;
    IpAddress relay_v6;
    IpAddress advertised_v4;
    IpAddress advertised_v6;
    u16 first_port = 49152U; // the relayed ports, 1024 to 65535
    u16 last_port = 65535U;
    u32 port_draws = 64U;      // draws a relayed address makes at most, 1 to 65536
    u32 relays = 0U;           // relayed sockets at once; 0 for every allocation dual and every reservation held
    u32 batch = 32U;           // datagrams per receive; batches_per_poll of them a readable socket's turn
    u32 batches_per_poll = 4U; // per readable socket a turn
    u32 slot_bytes = static_cast<u32>(kMaxUdpPayloadV6); // the largest datagram read whole, 1280 and up
    bool coalesce_receive = true; // sockets join each sender's datagrams into trains where the host can
    u32 train_slots = 4U;         // trains per receive of a coalescing socket, kMaxTrainBytes each: 1 to 64
    u64 max_wait_ns = 100000000U; // the longest run() waits without a turn
};

struct TurnHostCounters
{
    u64 polls = 0U;
    u64 received = 0U;  // datagrams read from listeners and relayed sockets
    u64 truncated = 0U; // of them, longer than slot_bytes: dropped
    u64 trains = 0U;    // the trains coalescing sockets joined, each of their datagrams in `received`
    u64 receive_errors = 0U;
    u64 sent = 0U;           // datagrams the host took
    u64 send_dropped = 0U;   // datagrams the host refused or could not take now, or that asked DF it refused
    u64 relays_opened = 0U;  // relayed sockets bound
    u64 port_taken = 0U;     // draws that met a port the host held or kept from applications
    u64 relays_refused = 0U; // relayed addresses not opened: no slot, no port within port_draws, or the host refused
    u64 df_switches = 0U;    // relayed sockets switched between DF and fragmentation
};

class TurnServerHost final : private TurnRelays, private TurnServerOutput
{
public:
    // `clock` outlives the host.
    TurnServerHost(memory::IAllocator& allocator, const TransportClock& clock, const TurnHostConfig& config) noexcept;
    // On `poller`'s sockets, which outlives the host and holds the listeners' and the relays' slots: the host opens
    // and closes them, and every one is closed again when it ends.
    TurnServerHost(memory::IAllocator& allocator, const TransportClock& clock, const TurnHostConfig& config,
                   DatagramPoller& poller) noexcept;
    ~TurnServerHost() override;
    TurnServerHost(const TurnServerHost&) = delete;
    TurnServerHost& operator=(const TurnServerHost&) = delete;
    TurnServerHost(TurnServerHost&&) = delete;
    TurnServerHost& operator=(TurnServerHost&&) = delete;

    // False for a configuration out of its bounds, a listener the host would not bind, or storage it refused.
    [[nodiscard]] bool ready() const noexcept { return m_server != nullptr; }
    // The bound address of listener `index` (its port when 0 was asked for).
    [[nodiscard]] Endpoint listener(u32 index) const noexcept;

    // One turn (see the file comment); the monotonic time it next needs to run.
    [[nodiscard]] u64 poll() noexcept;
    // Waits until the monotonic time `until_ns` (at most max_wait_ns) or a readable socket, for the next poll().
    void wait(u64 until_ns) noexcept;
    // Turns until `stop` is set, waiting between turns.
    void run(const std::atomic<bool>& stop) noexcept;

    [[nodiscard]] const TurnServer& server() const noexcept { return *m_server; }
    [[nodiscard]] const TurnHostCounters& counters() const noexcept { return m_counters; }
    // Relayed sockets open now, and whether the relays may switch DF (TurnServerConfig::dont_fragment).
    [[nodiscard]] u32 relays_open() const noexcept { return m_relays_open; }
    [[nodiscard]] bool switches_df() const noexcept { return m_switches_df; }

private:
    // TurnRelays.
    [[nodiscard]] bool open(AddressFamily family, TurnPorts ports, TurnRelay& out, TurnRelay& pair) noexcept override;
    void close(u32 relay) noexcept override;
    // TurnServerOutput.
    void to_client(u16 listener, const Endpoint& client, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept override;
    void to_peer(u32 relay, const Endpoint& peer, cont::ConstSpan<u8> bytes, Ecn ecn,
                 bool dont_fragment) noexcept override;

    // Opens the listeners and the server on m_poller (a UdpPoller of its own when `own`); nothing kept when any
    // refused.
    void start(bool own) noexcept;
    // Whether a relayed socket switches between DF and fragmentation: one opened on a free slot and asked both ways.
    [[nodiscard]] bool probe_df() noexcept;
    // A relayed socket of `family` on `port` into a free slot; the slot, or kTurnNoRelay with `taken` set when the
    // host held the port.
    [[nodiscard]] u32 bind_relay(AddressFamily family, u16 port, bool& taken) noexcept;
    // The ports `ports` may take: `count` of them from `base`, `step` apart (even ones for Even and EvenPair, with room
    // for N + 1 under EvenPair); false when the range holds none.
    [[nodiscard]] bool port_range(TurnPorts ports, u32& base, u32& step, u32& count) const noexcept;
    // Reads what slot `slot`, open as `socket`, holds this turn and hands it to the server.
    void serve(DatagramSocket& socket, u32 slot, u64 now_ns) noexcept;
    // One datagram read on `slot` (a slot's, or one of a train's) to the server.
    void hand(u32 slot, const ReceivedDatagram& datagram, u64 now_ns) noexcept;
    // Stages a datagram for `slot`, sending what is staged first when the stage is another socket's or full.
    void stage(u32 slot, const Endpoint& peer, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept;
    void flush() noexcept;
    void release() noexcept;

    memory::IAllocator& m_allocator;
    const TransportClock& m_clock;
    TurnHostConfig m_config;
    u32 m_listeners = 0U;
    Endpoint m_bound[kTurnMaxListeners];
    u32 m_relays = 0U; // relayed slots, after the listeners'
    DatagramPoller* m_poller = nullptr;
    UdpPoller* m_own_poller = nullptr; // the host's UDP, when no poller was injected
    u32 m_listeners_open = 0U;
    TurnServer* m_server = nullptr;
    u32* m_free = nullptr; // the free relayed slots, a stack
    u32 m_free_count = 0U;
    u32 m_relays_open = 0U;
    u8* m_forbids = nullptr; // per relayed slot: 1 while it sends with DF
    bool m_switches_df = false;
    ReceivedDatagram* m_received = nullptr; // `batch` slots of slot_bytes
    u8* m_receive_bytes = nullptr;
    ReceivedDatagram* m_trains = nullptr; // with coalesce_receive, `train_slots` slots of kMaxTrainBytes
    u8* m_train_bytes = nullptr;
    OutgoingDatagram* m_staged = nullptr; // datagrams for one socket, their bytes end to end in m_stage_bytes
    u8* m_stage_bytes = nullptr;
    u32 m_staged_count = 0U;
    usize m_staged_bytes = 0U;
    u32 m_staged_slot = 0U;
    u32* m_readable = nullptr; // slots wait() found readable, served by the next poll()
    u32 m_readable_count = 0U;
    u64 m_next_timer_ns = 0U;
    TurnHostCounters m_counters;
};

} // namespace crd::net
