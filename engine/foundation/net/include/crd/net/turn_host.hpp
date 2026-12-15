#pragma once

// crd-net -- TURN's server on the host's sockets (NET-REACH; contract: docs/design/network-foundation.md#turn-host):
// S85's sans-I/O TurnServer behind listener sockets and one relayed socket per relayed address, every one a slot of a
// DatagramPoller, so a turn costs what is readable however many allocations stand: the host's HostPoller, or one the
// caller injects (NET-SIM's virtual sockets, a test's), listener i in slot i and the relayed sockets in the slots
// after. With TCP listeners (section 3.1) a SocketPoller holds them and their connections too, all in one wait.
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
//   streams   each TCP connection is a 5-tuple of its own: the server's listener kTurnMaxListeners + its slot, its
//             messages framed by turn_frame and handed on Not-ECT (section 15: TCP carries no ECN to relay). A
//             message longer than stream_message_bytes is read past and dropped. What the server writes a client
//             waits, padded to four, in the connection's send buffer until the socket takes it, at the turn's end or
//             when it is writable; a message is queued whole or dropped whole, and relayed data only while
//             kTurnStreamAnswerBytes stay free beside it, so an answer always has room: a connection is read only
//             while they do. A connection closes on the client's end or reset, a stream no message can be read from
//             (Invalid), a failed write, stream_setup_ns without an allocation (from its accept, or its
//             allocation's end) or stream_frame_ns inside one unfinished message, and its close ends its allocation
//             (TurnServer::on_closed). After the client's end its whole messages are still handed on, then its
//             allocation ends, nothing more is queued and what it holds is written as room comes: a FIN once its
//             socket took all of it, a reset if stream_drain_ns after the end it has not (and at the host's end if it
//             has not then). With every slot held, a connection is accepted only to be reset, and so is one whose
//             source (its address's source_ipv4_bits or source_ipv6_bits prefix, an IPv4-mapped address as IPv4) holds
//             source_setups connections that have not yet allocated: one source cannot hold every slot for
//             stream_setup_ns (threat T13). A connection counts from its accept to its first allocation or its close,
//             and again from the end of the turn its allocation ends in, or from its drain while its socket has not
//             taken all it holds, to its next allocation or its close; one whose source then holds source_setups
//             closes there, with a FIN once its socket took all it holds (its answers), else a reset: allocating and
//             releasing, or ending, on each connection in turn holds no more slots than never allocating.
//   executor  poll() is one bounded turn that never blocks; wait() waits until a socket is readable or a time; run()
//             turns on a thread of its own until stopped. The host starts no thread.
//   memory    the poller's slots, the free relayed slots, the receive slots and the send stage come from the injected
//             allocator at construction, beside the server's own; a turn allocates nothing.
//   threads   one thread at a time.

#include <crd/containers/span.hpp>
#include <crd/core/types.hpp>
#include <crd/net/io_loop.hpp>
#include <crd/net/socket_poller.hpp>
#include <crd/net/turn.hpp>

#include <atomic>

namespace crd::memory
{
class IAllocator;
}

namespace crd::net
{
class ConnectionIdTable;

inline constexpr u32 kTurnMaxListeners = 8U;
// Stream connections at once at most: connection c is the server's listener kTurnMaxListeners + c, a u16.
inline constexpr u32 kTurnMaxConnections = 0x10000U - kTurnMaxListeners;
// What a connection's send buffer keeps free for the server's answers, past relayed data: above the longest answer
// the server writes (a 401 or an Allocate's success with REALM, SOFTWARE and an error reason of kStunMaxReadText
// bytes, NONCE, PASSWORD-ALGORITHMS, three addresses, both integrity attributes and FINGERPRINT: under 2,700 bytes).
inline constexpr u32 kTurnStreamAnswerBytes = 4096U;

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
    // TURN over TCP (section 3.1): 0 to kTurnMaxListeners addresses the server also answers on as stream listeners.
    cont::ConstSpan<Endpoint> tcp_listeners;
    TcpOptions tcp_socket;              // each connection's socket buffers
    u32 connections = 256U;             // stream connections at once, 1 to kTurnMaxConnections
    u32 stream_message_bytes = 4096U;   // the longest message a connection reads, 1280 to kStunMaxBytes
    u32 stream_send_bytes = 32768U;     // what a connection holds for its socket: 2 * kTurnStreamAnswerBytes to 16 MiB
    u64 stream_setup_ns = 30000000000U; // without an allocation this long, a connection closes
    u64 stream_frame_ns = 10000000000U; // inside one unfinished message this long, a connection closes
    u64 stream_drain_ns = 10000000000U; // after its client's end, this long to answer and write all, or it is reset
    u32 source_setups = 16U;            // one source's connections not yet allocated, 1 to kTurnMaxConnections
    u32 source_ipv4_bits = 32U;         // a source: its address's prefix, 1 to 32 bits
    u32 source_ipv6_bits = 64U;         // and 1 to 128
};

struct TurnHostCounters
{
    u64 polls = 0U;
    u64 received = 0U;  // datagrams read from listeners and relayed sockets
    u64 truncated = 0U; // of them, longer than slot_bytes: dropped
    u64 trains = 0U;    // the trains coalescing sockets joined, each of their datagrams in `received`
    u64 receive_errors = 0U;
    u64 sent = 0U;            // datagrams the host took
    u64 send_dropped = 0U;    // datagrams the host refused or could not take now, or that asked DF it refused
    u64 relays_opened = 0U;   // relayed sockets bound
    u64 port_taken = 0U;      // draws that met a port the host held or kept from applications
    u64 relays_refused = 0U;  // relayed addresses not opened: no slot, no port within port_draws, or the host refused
    u64 df_switches = 0U;     // relayed sockets switched between DF and fragmentation
    u64 accepted = 0U;        // stream connections taken
    u64 stream_refused = 0U;  // connections reset as they came, every slot held
    u64 source_refused = 0U;  // connections reset as they came, their source holding source_setups not yet allocated
    u64 source_closed = 0U;   // connections closed as their allocation's end or their drain counted them, their
                              // source holding source_setups not yet allocated (each in stream_closed too)
    u64 stream_closed = 0U;   // connections ended (by the client, an error, a bound or the host)
    u64 stream_invalid = 0U;  // of them, on a stream no message can be read from
    u64 stream_timeouts = 0U; // of them, past stream_setup_ns, stream_frame_ns or stream_drain_ns
    u64 stream_received = 0U; // messages read from connections
    u64 stream_oversize = 0U; // of them, longer than stream_message_bytes: read past and dropped
    u64 stream_queued = 0U;   // messages queued for clients
    u64 stream_dropped = 0U;  // messages a connection had no room for (relayed data first, never a fitting answer)
    u64 accept_errors = 0U;   // accepts the host refused for a reason of its own, each pausing the listener a while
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
    // As above, the TCP listeners too: listener i of `poller`'s in its listener i, connections in its stream slots 0 to
    // `connections` (one more, the last, for those reset as they come), all closed again when it ends.
    TurnServerHost(memory::IAllocator& allocator, const TransportClock& clock, const TurnHostConfig& config,
                   SocketPoller& poller) noexcept;
    ~TurnServerHost() override;
    TurnServerHost(const TurnServerHost&) = delete;
    TurnServerHost& operator=(const TurnServerHost&) = delete;
    TurnServerHost(TurnServerHost&&) = delete;
    TurnServerHost& operator=(TurnServerHost&&) = delete;

    // False for a configuration out of its bounds (TCP listeners on a DatagramPoller among them), a listener the host
    // would not bind, or storage it refused.
    [[nodiscard]] bool ready() const noexcept { return m_server != nullptr; }
    // The bound address of listener `index` (its port when 0 was asked for), and of TCP listener `index`.
    [[nodiscard]] Endpoint listener(u32 index) const noexcept;
    [[nodiscard]] Endpoint tcp_listener(u32 index) const noexcept;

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
    // Stream connections open now.
    [[nodiscard]] u32 connections_open() const noexcept
    {
        return (m_connections != nullptr) ? m_config.connections - m_free_connection_count : 0U;
    }
    [[nodiscard]] bool switches_df() const noexcept { return m_switches_df; }

private:
    // A stream connection: its slot's buffers, its bounds' times.
    struct Connection
    {
        StreamSocket* socket = nullptr; // null: the slot is free
        Endpoint client;
        u8* in = nullptr;  // stream_message_bytes: what came of the messages not yet handed on
        u8* out = nullptr; // stream_send_bytes: what the socket has not taken, from out_start to out_end
        u32 in_bytes = 0U;
        u32 skip = 0U; // bytes of a message longer than `in` still to read past
        u32 out_start = 0U;
        u32 out_end = 0U;
        u64 unallocated_ns = 0U; // since when it has had no allocation
        u64 partial_ns = 0U;     // when the unfinished message's first byte came; 0 for none
        u64 served = 0U;         // the turn (TurnHostCounters::polls) it was last served in
        u64 budget = 0U;         // messages it may still hand on in that turn
        u8 interests = 0U;       // what the poller reports for it
        bool blocked = false;    // its socket took less than it held: writes wait for room
        u64 finished_ns = 0U;    // when the client's end was read
        bool finished = false;   // the client's end was read: it drains once no whole message waits
        bool allocated = false;
        bool counted = false; // one of its source's connections not yet allocated (m_sources)
        bool recount = false; // its allocation ended this turn: counted again or closed at the turn's end (settle())
        bool ending = false;  // draining or closing: its allocation ended, nothing more is queued for it
        bool listed = false;  // in m_listed (list()), kept across a slot's reuse until settle() takes it out
    };

    // TurnRelays.
    [[nodiscard]] bool open(AddressFamily family, TurnPorts ports, TurnRelay& out, TurnRelay& pair) noexcept override;
    void close(u32 relay) noexcept override;
    // TurnServerOutput.
    void to_client(u16 listener, const Endpoint& client, cont::ConstSpan<u8> bytes, Ecn ecn) noexcept override;
    void to_peer(u32 relay, const Endpoint& peer, cont::ConstSpan<u8> bytes, Ecn ecn,
                 bool dont_fragment) noexcept override;
    void on_ended(u32 user, const TurnUsage& usage) noexcept override;

    // Opens the listeners and the server on m_poller (a HostPoller of its own when `own`); nothing kept when any
    // refused.
    void start(bool own) noexcept;
    // The streams' storage and TCP listeners, once the UDP ones stand; false when any refused.
    [[nodiscard]] bool start_streams(cont::ConstSpan<Endpoint> listeners) noexcept;
    // The reports of the next wait, at most `timeout_ns` away, into m_ready.
    void fill(u64 timeout_ns) noexcept;
    // Takes the waiting connections of TCP listener `index`, batch of them at most.
    void accept(u32 index, u64 now_ns) noexcept;
    // Writes what connection `slot` holds and reads what came, as `ready` says.
    void serve_stream(u32 slot, u8 ready, u64 now_ns) noexcept;
    // Hands the whole messages `slot` holds to the server, batch * batches_per_poll at most; false for a stream no
    // message can be read from.
    [[nodiscard]] bool parse(u32 slot, u64 now_ns) noexcept;
    // Queues a message for the client of connection `slot`, or drops it whole.
    void queue(u32 slot, cont::ConstSpan<u8> bytes) noexcept;
    // Hands what connection `slot` holds to its socket, as much as it takes now; false when it refused it for good.
    [[nodiscard]] bool write(u32 slot) noexcept;
    // Whether the socket took all `slot` holds now, so a FIN can end its stream: a message cut where the socket stopped
    // taking, or whole ones it never took, go with a reset instead, so the client never reads a FIN as their end.
    [[nodiscard]] bool written(u32 slot) noexcept;
    // Whether a whole message waits in `connection` for the server.
    [[nodiscard]] static bool waiting(const Connection& connection) noexcept;
    // Whether an answer has room beside what `connection` holds for its socket: it is read only then.
    [[nodiscard]] bool room(const Connection& connection) const noexcept;
    // Asks the poller for what `slot` waits on: reads while an answer has room and the client has not ended, writes
    // while a write left bytes (those queued since are written at the turn's end, settle()).
    void want(u32 slot) noexcept;
    // The client's end with no whole message left: ends its allocation and drops the message the end cut, then
    // closes with a FIN once its socket took all it holds, or asks for room until then (stream_drain_ns bounds it),
    // counted against its source meanwhile.
    void drain(u32 slot, u64 now_ns) noexcept;
    // Its next bound's time, or none.
    void schedule(u32 slot) noexcept;
    // A connection whose time came: closed past a bound, or scheduled again.
    void expire(u32 slot, u64 now_ns) noexcept;
    // Counts a connection from `client` against its source; false when the source holds source_setups already.
    [[nodiscard]] bool count_source(const Endpoint& client) noexcept;
    // Counts connection `slot`, whose allocation ended this turn, against its source again unless it allocated since
    // or is counted; false when its source holds source_setups already.
    [[nodiscard]] bool recount(u32 slot) noexcept;
    // Takes connection `slot` off its source's count, once.
    void uncount_source(u32 slot) noexcept;
    // Ends connection `slot` and its allocation, its slot free again.
    void end(u32 slot, bool reset, u64 now_ns) noexcept;
    // Counts again the listed connections whose allocation ended (closing those past their source's cap), writes
    // what they hold and keeps listed those with whole messages they now have room for.
    void settle(u64 now_ns) noexcept;
    // Lists `slot` once: bytes to write at the turn's end, or whole messages to hand on at the next turn's start.
    void list(u32 slot) noexcept;
    // Connection `slot`'s 5-tuple, as the server's listener.
    [[nodiscard]] static u16 server_listener(u32 slot) noexcept { return static_cast<u16>(kTurnMaxListeners + slot); }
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
    SocketPoller* m_sockets = nullptr; // with TCP listeners: m_poller as a SocketPoller
    HostPoller* m_own_poller = nullptr; // the host's UDP and TCP, when no poller was injected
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
    SocketReady* m_ready = nullptr; // what wait() found ready, served by the next poll()
    u32 m_ready_count = 0U;
    u64 m_next_timer_ns = 0U;
    // The streams'.
    u32 m_tcp_listeners = 0U;
    u32 m_tcp_listening = 0U;
    Endpoint m_tcp_bound[kTurnMaxListeners];
    u64 m_paused_until_ns[kTurnMaxListeners] = {}; // a listener whose accept failed rests until then; 0: listening
    Connection* m_connections = nullptr;
    u8* m_in_bytes = nullptr;
    u8* m_out_bytes = nullptr;
    u32* m_free_connections = nullptr; // a stack
    u32 m_free_connection_count = 0U;
    u32* m_listed = nullptr; // connections written or served at the turn's end
    u32 m_listed_count = 0U;
    u32* m_due = nullptr;
    DeadlineHeap* m_stream_deadlines = nullptr;
    ConnectionIdTable* m_sources = nullptr; // a source prefix's bytes to its connections not yet allocated
    u64 m_now_ns = 0U;
    bool m_ending = false; // the server is going: its allocations' ends change no connection
    TurnHostCounters m_counters;
};

} // namespace crd::net
