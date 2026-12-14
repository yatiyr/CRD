// crd-net -- the io_uring receive under Linux's UDP sockets (NET-PATH; docs/design/network-foundation.md#sockets):
// taken exactly where the host runs it, lent and copied slots, a ring that runs out of buffers, the threads that arm,
// wait on and close it, and on Linux the ICMP reports its lent slots hold ([.netns], router_namespace_fixture.hpp).
// Every other real-socket case runs over the ring too, and again without it (the crd-net-udp-recvmmsg CTest).

#include <crd/core/environment.hpp>
#include <crd/net/udp.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

// NOLINTBEGIN(cppcoreguidelines-macro-usage): selects the io_uring probe and board, as crd-net selects the ring
#if CRD_OS_LINUX && !CRD_OS_ANDROID && __has_include(<linux/io_uring.h>)
#include <linux/io_uring.h>
#if defined(IORING_RECV_MULTISHOT)
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <unistd.h>
#define CRD_TEST_RING 1
#endif
#endif
#ifndef CRD_TEST_RING
#define CRD_TEST_RING 0
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)
#if CRD_OS_LINUX
#include "router_namespace_fixture.hpp"
#endif

namespace
{
using crd::u32;
using crd::u64;
using crd::u8;
using crd::usize;
using crd::containers::ConstSpan;
using crd::containers::Span;
using crd::net::BatchResult;
using crd::net::Ecn;
using crd::net::Endpoint;
using crd::net::IpAddress;
using crd::net::OutgoingDatagram;
using crd::net::ReceivedDatagram;
using crd::net::RingRefusal;
using crd::net::SocketFeatures;
using crd::net::SocketError;
using crd::net::SocketSet;
using crd::net::UdpOptions;
using crd::net::UdpSocket;

constexpr u64 kPatience = 2'000'000'000U;
constexpr Ecn kCodepoints[4] = {Ecn::NotEct, Ecn::Ect0, Ecn::Ect1, Ecn::Ce};

// CRD_NET_UDP_RING=0 in the environment.
bool rings_turned_off()
{
    char value[4] = {};
    return crd::read_environment("CRD_NET_UDP_RING", value, sizeof(value)) == crd::EnvironmentRead::Set &&
           std::strcmp(value, "0") == 0;
}

// Whether this host runs io_uring's multishot recvmsg for this process, read apart from crd-net: Linux 6.0 or later
// that sets a ring up here, and no CRD_NET_UDP_RING=0 in the environment.
bool host_runs_ring()
{
#if CRD_TEST_RING
    if (rings_turned_off())
    {
        return false;
    }
    utsname name{};
    if (::uname(&name) != 0 || std::strtoul(name.release, nullptr, 10) < 6U)
    {
        return false;
    }
    io_uring_params params{};
    const long ring = ::syscall(__NR_io_uring_setup, 4U, &params);
    if (ring < 0)
    {
        return false;
    }
    ::close(static_cast<int>(ring));
    return true;
#else
    return false;
#endif
}

UdpSocket open_with(const UdpOptions& base)
{
    UdpOptions options = base;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    options.receive_buffer_bytes = 1U << 21U;
    options.send_buffer_bytes = 1U << 21U;
    SocketError error = SocketError::Failed;
    UdpSocket socket = UdpSocket::open(options, error);
    REQUIRE(error == SocketError::None);
    return socket;
}

// A ring socket, or a skip on a host without one.
UdpSocket open_ring(const UdpOptions& options = UdpOptions{})
{
    UdpSocket socket = open_with(options);
    if (!socket.features().lent_receive)
    {
        SKIP("the host runs no io_uring receive");
    }
    return socket;
}

void pattern(Span<u8> bytes, u32 index)
{
    for (usize at = 0U; at < bytes.size(); ++at)
    {
        bytes[at] = static_cast<u8>((index * 31U) + (at * 7U));
    }
    for (usize at = 0U; at < 4U && at < bytes.size(); ++at)
    {
        bytes[at] = static_cast<u8>(index >> (8U * at));
    }
}

bool same_pattern(ConstSpan<u8> bytes, u32 index)
{
    u8 want[2048];
    if (bytes.size() > sizeof(want))
    {
        return false;
    }
    pattern(Span<u8>(want, bytes.size()), index);
    return std::memcmp(bytes.data(), want, bytes.size()) == 0;
}

u32 index_of(ConstSpan<u8> bytes)
{
    u32 index = 0U;
    for (usize at = 0U; at < 4U && at < bytes.size(); ++at)
    {
        index |= u32{bytes[at]} << (8U * at);
    }
    return index;
}

// Datagram i is 4 + i * 13 % 1400 bytes of pattern i, marked codepoint i % 4.
constexpr usize kBurst = 100U;
usize size_of(u32 index)
{
    return 4U + ((index * 13U) % 1400U);
}

// Sends datagrams `first` to `first + count`: true when every one left. No assertion runs here, nor in take_lent, so a
// thread of its own may call either.
bool send_burst(UdpSocket& from, const Endpoint& to, usize count = kBurst, u32 first = 0U)
{
    thread_local u8 bytes[kBurst][1404];
    thread_local OutgoingDatagram burst[kBurst];
    if (count > kBurst)
    {
        return false;
    }
    for (u32 index = 0U; index < count; ++index)
    {
        const u32 number = first + index;
        pattern(Span<u8>(bytes[index], size_of(number)), number);
        burst[index] = OutgoingDatagram{ConstSpan<u8>(bytes[index], size_of(number)), to, kCodepoints[number % 4U]};
    }
    usize sent = 0U;
    while (sent < count)
    {
        const BatchResult result = from.send(ConstSpan<OutgoingDatagram>(burst, count).subspan(sent));
        if (result.error != SocketError::None && result.error != SocketError::Busy)
        {
            return false;
        }
        sent += result.count;
    }
    return true;
}

// Receives `count` datagrams numbered from `first` through lent slots, `per_call` a receive, each checked before the
// next receive takes its buffer back: how many arrived in order and exactly as sent.
usize take_lent(UdpSocket& socket, const Endpoint& from, usize count, usize per_call, u32 first = 0U)
{
    ReceivedDatagram slots[64];
    usize got = 0U;
    while (got < count && per_call <= 64U && socket.wait_readable(kPatience))
    {
        const usize want = (count - got < per_call) ? count - got : per_call;
        const BatchResult result = socket.receive(Span<ReceivedDatagram>(slots, want));
        if (result.error != SocketError::None)
        {
            return got;
        }
        for (usize index = 0U; index < result.count; ++index)
        {
            const ReceivedDatagram& slot = slots[index];
            const u32 number = first + static_cast<u32>(got);
            const bool ecn = !socket.features().ecn_reading || slot.ecn == kCodepoints[number % 4U];
            if (slot.storage.size() != size_of(number) || slot.size != size_of(number) || slot.truncated ||
                slot.peer != from || slot.too_big != 0U || !ecn || index_of(slot.storage) != number ||
                !same_pattern(slot.storage, number))
            {
                return got;
            }
            slots[index].storage = Span<u8>(); // lent again by the next receive
            ++got;
        }
    }
    return got;
}

// What a socket reports for a count the ring cannot take: Count where the ring could run, Off where the environment
// or the build has none, and None where it asked for none (Windows takes ring_buffers only with registered_io,
// test_udp_rio.cpp).
RingRefusal count_refusal(u32 buffers)
{
    if (CRD_OS_WINDOWS != 0 || buffers == 0U)
    {
        return RingRefusal::None;
    }
    return (CRD_TEST_RING == 0 || rings_turned_off()) ? RingRefusal::Off : RingRefusal::Count;
}

// What a socket asking for a valid ring reports on a host that runs none: Off where the environment or the build has
// none, the setup or first receive the host refused where it lacks io_uring's (a kernel before 6.0, a sandbox).
bool reports_no_ring(const SocketFeatures& features)
{
    const RingRefusal step = features.ring_refusal;
    if (CRD_OS_WINDOWS != 0)
    {
        return step == RingRefusal::None;
    }
    if (CRD_TEST_RING == 0 || rings_turned_off())
    {
        return step == RingRefusal::Off;
    }
    return step == RingRefusal::Setup || step == RingRefusal::Arm;
}

// A refusal of the host's limits: memory, descriptors or a quota, at a step that asks for them.
bool resource_refusal(const SocketFeatures& features)
{
    const RingRefusal step = features.ring_refusal;
    const int code = features.ring_error;
    return (step == RingRefusal::Memory || step == RingRefusal::Setup || step == RingRefusal::Register) &&
           (code == ENOMEM || code == ENOBUFS || code == EMFILE || code == ENFILE || code == EAGAIN);
}

// The ring a socket that asked for `asked` buffers holds: all of them with no refusal, or after a resource refusal
// a power of two from 4 below them, with that first refusal named; none, with no count, where it has no ring.
bool holds_granted_ring(const SocketFeatures& features, u32 asked)
{
    const u32 granted = features.ring_buffers;
    if (!features.lent_receive)
    {
        return granted == 0U;
    }
    if (granted == asked)
    {
        return features.ring_refusal == RingRefusal::None;
    }
    return granted >= 4U && granted < asked && (granted & (granted - 1U)) == 0U && resource_refusal(features);
}

} // namespace

TEST_CASE("a UDP socket receives through io_uring exactly where the host runs it, and through recvmmsg elsewhere",
          "[net][udp][net-path]")
{
    const bool ring = host_runs_ring();
    const UdpSocket socket = open_with(UdpOptions{});
    INFO("refused at step " << static_cast<int>(socket.features().ring_refusal) << ", error "
                            << socket.features().ring_error);
    CHECK(socket.features().lent_receive == ring);
    CHECK(socket.features().receive_bytes == (ring ? crd::net::kMaxUdpPayloadV6 : 0U));
    CHECK((ring ? socket.features().ring_refusal == RingRefusal::None : reports_no_ring(socket.features())));
    CHECK(socket.features().ring_buffers == (ring ? 64U : 0U));

    // A power of two from 4 to 32768 buffers; any other count keeps recvmmsg and says so.
    for (const u32 buffers : {0U, 1U, 2U, 3U, 5U, 48U, 65536U})
    {
        INFO(buffers << " buffers");
        UdpOptions options;
        options.ring_buffers = buffers;
        const UdpSocket plain = open_with(options);
        CHECK_FALSE(plain.features().lent_receive);
        CHECK(plain.features().ring_refusal == count_refusal(buffers));
        CHECK(plain.features().ring_error == 0);
        CHECK(plain.features().ring_buffers == 0U);
    }
    // A valid count lends where the host runs the ring, with fewer buffers where the host's limits refuse it that
    // many (the largest asks for 32768 buffers of a whole datagram each), naming the first refusal; nothing else
    // stops it.
    for (const u32 buffers : {4U, 8U, 1024U, 32768U})
    {
        UdpOptions options;
        options.ring_buffers = buffers;
        const UdpSocket opened = open_with(options);
        const SocketFeatures features = opened.features();
        INFO(buffers << " buffers, refused at step " << static_cast<int>(features.ring_refusal) << ", error "
                     << features.ring_error << ", granted " << features.ring_buffers);
        CHECK(holds_granted_ring(features, buffers));
        if (ring)
        {
            CHECK((features.lent_receive || resource_refusal(features)));
        }
        else
        {
            CHECK_FALSE(features.lent_receive);
            CHECK(reports_no_ring(features));
        }
    }
    // A coalescing socket reads its trains through recvmmsg, having asked for no ring, unless it asks for the ring;
    // then each buffer holds a whole train.
    UdpOptions trains;
    trains.coalesce_receive = true;
    const UdpSocket plain_trains = open_with(trains);
    if (plain_trains.features().coalesced_receive)
    {
        CHECK_FALSE(plain_trains.features().lent_receive);
        CHECK(plain_trains.features().ring_refusal == RingRefusal::None);
        CHECK(plain_trains.features().ring_buffers == 0U);
        CHECK(plain_trains.features().receive_bytes == 0U);
    }
    trains.ring_trains = true;
    const UdpSocket coalescing = open_with(trains);
    CHECK(coalescing.features().lent_receive == (ring && coalescing.features().coalesced_receive));
    if (coalescing.features().lent_receive)
    {
        CHECK(coalescing.features().receive_bytes == crd::net::kMaxTrainBytes);
        CHECK(coalescing.features().ring_buffers == 64U);
    }
}

#if CRD_TEST_RING
namespace
{
// A soft limit of this process lowered for one scope and given back after, whatever the scope throws.
class LoweredLimit
{
public:
    LoweredLimit(int resource, rlim_t soft) : m_resource(resource)
    {
        REQUIRE(::getrlimit(resource, &m_saved) == 0);
        rlimit lowered = m_saved;
        lowered.rlim_cur = soft;
        m_lowered = ::setrlimit(resource, &lowered) == 0;
    }
    ~LoweredLimit()
    {
        static_cast<void>(::setrlimit(m_resource, &m_saved));
    }
    LoweredLimit(const LoweredLimit&) = delete;
    LoweredLimit& operator=(const LoweredLimit&) = delete;
    LoweredLimit(LoweredLimit&&) = delete;
    LoweredLimit& operator=(LoweredLimit&&) = delete;

    [[nodiscard]] bool lowered() const noexcept
    {
        return m_lowered;
    }

private:
    int m_resource;
    rlimit m_saved{};
    bool m_lowered = false;
};

// Answers io_uring_setup with EPERM on the calling thread alone, as a container's seccomp profile (Docker's default
// among them) does, every other call allowed: true where the filter holds. It ends with the thread.
bool refuse_ring_setup()
{
    sock_filter program[] = {
        {BPF_LD | BPF_W | BPF_ABS, 0U, 0U, static_cast<u32>(offsetof(seccomp_data, nr))},
        {BPF_JMP | BPF_JEQ | BPF_K, 0U, 1U, static_cast<u32>(__NR_io_uring_setup)},
        {BPF_RET | BPF_K, 0U, 0U, SECCOMP_RET_ERRNO | (static_cast<u32>(EPERM) & SECCOMP_RET_DATA)},
        {BPF_RET | BPF_K, 0U, 0U, SECCOMP_RET_ALLOW},
    };
    const sock_fprog filter{static_cast<unsigned short>(sizeof(program) / sizeof(program[0])), program};
    return ::prctl(PR_SET_NO_NEW_PRIVS, 1UL, 0UL, 0UL, 0UL) == 0 &&
           ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) == 0;
}

// Opens a socket asking for a ring of `buffers` buffers of a whole datagram, with nothing around the open that
// allocates or opens a descriptor, so a lowered limit refuses the ring alone.
UdpSocket open_bare(SocketError& error, u32 buffers = 64U)
{
    UdpOptions options;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    options.ring_buffers = buffers;
    return UdpSocket::open(options, error);
}

// The refused socket still receives into the slot's own storage: copied from its smaller ring, or through recvmmsg.
void receives_one(UdpSocket& socket)
{
    UdpSocket sender = open_with(UdpOptions{});
    REQUIRE(send_burst(sender, socket.local_endpoint(), 1U));
    u8 storage[2048];
    ReceivedDatagram slot;
    slot.storage = Span<u8>(storage, sizeof(storage));
    REQUIRE(socket.wait_readable(kPatience));
    const BatchResult result = socket.receive(Span<ReceivedDatagram>(&slot, 1U));
    CHECK(result.error == SocketError::None);
    CHECK(result.count == 1U);
    CHECK(slot.size == size_of(0U));
    CHECK(same_pattern(ConstSpan<u8>(storage, slot.size), 0U));
}
} // namespace

TEST_CASE("a ring the host refuses names the step and its errno, and the socket receives on fewer buffers or none",
          "[net][udp][net-path]")
{
    if (!host_runs_ring())
    {
        SKIP("the host runs no io_uring receive");
    }
    SECTION("a sandbox refuses io_uring_setup: Setup, EPERM")
    {
        SocketError error = SocketError::Failed;
        UdpSocket socket;
        bool filtered = false;
        std::thread sandboxed(
            [&]
            {
                filtered = refuse_ring_setup();
                socket = filtered ? open_bare(error) : UdpSocket{};
            });
        sandboxed.join();
        REQUIRE(filtered);
        REQUIRE(error == SocketError::None);
        CHECK_FALSE(socket.features().lent_receive);
        CHECK(socket.features().ring_refusal == RingRefusal::Setup);
        CHECK(socket.features().ring_error == EPERM);
        CHECK(socket.features().ring_buffers == 0U); // a policy refuses any count: no smaller ring is asked for
        CHECK_FALSE(resource_refusal(socket.features()));
        receives_one(socket);
    }
    // The largest ring asks for 32768 buffers of a whole datagram's pages each, over 2 GiB, and the fewest for four,
    // about 370 KiB with the ring's own pages; the address space left past the process's size takes some or none.
    const auto open_with_room = [](rlim_t room, SocketError& error)
    {
        char line[128] = {};
        std::FILE* const statm = std::fopen("/proc/self/statm", "r");
        REQUIRE(statm != nullptr);
        const bool read = std::fgets(line, sizeof(line), statm) != nullptr;
        std::fclose(statm);
        REQUIRE(read);
        char* end = nullptr;
        errno = 0;
        const unsigned long long pages = std::strtoull(line, &end, 10); // the first field: the whole size in pages
        REQUIRE((errno == 0 && end != line && pages != 0U));
        const rlim_t size = static_cast<rlim_t>(pages) * static_cast<rlim_t>(::sysconf(_SC_PAGESIZE));
        UdpSocket socket;
        bool lowered = false;
        {
            const LoweredLimit limit(RLIMIT_AS, size + room);
            lowered = limit.lowered();
            socket = lowered ? open_bare(error, 32768U) : UdpSocket{};
        }
        REQUIRE(lowered);
        return socket;
    };
    SECTION("the buffers' pages pass the address space left: Memory, ENOMEM, and half the buffers until they fit")
    {
        // 256 MiB holds a ring of 2048 buffers at most and leaves the sanitizers' runtimes their room.
        SocketError error = SocketError::Failed;
        UdpSocket socket = open_with_room(256U << 20U, error);
        REQUIRE(error == SocketError::None);
        const u32 granted = socket.features().ring_buffers;
        INFO("granted " << granted);
        CHECK(socket.features().lent_receive);
        CHECK(holds_granted_ring(socket.features(), 32768U));
        CHECK(granted <= 2048U);
        CHECK(socket.features().ring_refusal == RingRefusal::Memory);
        CHECK(socket.features().ring_error == ENOMEM);
        receives_one(socket);
    }
    SECTION("not even the fewest buffers fit: the first refusal, Memory and ENOMEM, and recvmmsg")
    {
        SocketError error = SocketError::Failed;
        UdpSocket socket = open_with_room(192U << 10U, error);
        REQUIRE(error == SocketError::None);
        CHECK_FALSE(socket.features().lent_receive);
        CHECK(socket.features().ring_buffers == 0U);
        CHECK(socket.features().ring_refusal == RingRefusal::Memory);
        CHECK(socket.features().ring_error == ENOMEM);
        CHECK(resource_refusal(socket.features()));
        receives_one(socket);
    }
    // Each limit given back, the same open lends again.
    SocketError error = SocketError::Failed;
    const UdpSocket again = open_bare(error);
    REQUIRE(error == SocketError::None);
    CHECK(again.features().lent_receive);
    CHECK(again.features().ring_refusal == RingRefusal::None);
    CHECK(again.features().ring_buffers == 64U);
}
#endif

TEST_CASE("a ring socket lends its own buffers to empty slots, each holding its datagram until the next receive",
          "[net][udp][net-path]")
{
    UdpSocket receiver = open_ring();
    UdpSocket sender = open_with(UdpOptions{});
    REQUIRE(send_burst(sender, receiver.local_endpoint()));
    CHECK(take_lent(receiver, sender.local_endpoint(), kBurst, 64U) == kBurst);
    CHECK_FALSE(receiver.wait_readable(0U));

    // Lent and copied slots in one receive: a slot bringing 100 bytes of storage takes a copy cut to it.
    REQUIRE(send_burst(sender, receiver.local_endpoint(), 8U));
    static u8 storage[4][100];
    ReceivedDatagram slots[8];
    for (usize index = 0U; index < 4U; ++index)
    {
        slots[2U * index].storage = Span<u8>(storage[index], sizeof(storage[index]));
    }
    usize got = 0U;
    while (got < 8U && receiver.wait_readable(kPatience))
    {
        const BatchResult result = receiver.receive(Span<ReceivedDatagram>(slots, 8U).subspan(got));
        REQUIRE(result.error == SocketError::None);
        got += result.count;
    }
    REQUIRE(got == 8U);
    for (u32 index = 0U; index < 8U; ++index)
    {
        INFO("datagram " << index);
        const bool copied = (index % 2U) == 0U;
        const bool cut = copied && size_of(index) > 100U;
        const usize size = cut ? 100U : size_of(index);
        CHECK(slots[index].size == size);
        CHECK(slots[index].truncated == cut);
        CHECK((slots[index].storage.data() == storage[index / 2U]) == copied);
        CHECK(index_of(slots[index].storage) == index);
        CHECK(same_pattern(ConstSpan<u8>(slots[index].storage.data(), size), index));
    }

    // The largest IPv4 datagram arrives whole, lent or copied, and a slot shorter than it takes it cut.
    static u8 large[crd::net::kMaxUdpPayloadV4];
    for (usize at = 0U; at < sizeof(large); ++at)
    {
        large[at] = static_cast<u8>((at * 131U) >> 3U);
    }
    const OutgoingDatagram three[] = {{ConstSpan<u8>(large, sizeof(large)), receiver.local_endpoint()},
                                      {ConstSpan<u8>(large, sizeof(large)), receiver.local_endpoint()},
                                      {ConstSpan<u8>(large, sizeof(large)), receiver.local_endpoint()}};
    REQUIRE(sender.send(three).count == 3U);
    static u8 whole[crd::net::kMaxUdpPayloadV4];
    static u8 short_slot[1500];
    ReceivedDatagram big[3];
    big[1].storage = Span<u8>(whole, sizeof(whole));
    big[2].storage = Span<u8>(short_slot, sizeof(short_slot));
    got = 0U;
    while (got < 3U && receiver.wait_readable(kPatience))
    {
        got += receiver.receive(Span<ReceivedDatagram>(big, 3U).subspan(got)).count;
    }
    REQUIRE(got == 3U);
    for (usize index = 0U; index < 3U; ++index)
    {
        INFO("slot " << index);
        const usize size = (index == 2U) ? sizeof(short_slot) : sizeof(large);
        CHECK(big[index].size == size);
        CHECK(big[index].truncated == (index == 2U));
        CHECK(std::memcmp(big[index].storage.data(), large, size) == 0);
    }
}

TEST_CASE("a ring of four buffers receives a burst whole and in order however few or many slots each receive brings",
          "[net][udp][net-path]")
{
    UdpOptions options;
    options.ring_buffers = 4U;
    UdpSocket receiver = open_ring(options);
    UdpSocket sender = open_with(UdpOptions{});
    for (const usize per_call : {usize{1U}, usize{3U}, usize{4U}, usize{16U}, usize{64U}})
    {
        INFO(per_call << " slots a receive");
        REQUIRE(send_burst(sender, receiver.local_endpoint()));
        CHECK(take_lent(receiver, sender.local_endpoint(), kBurst, per_call) == kBurst);
        CHECK_FALSE(receiver.wait_readable(0U));
    }
}

TEST_CASE("a ring thread that made no call while datagrams arrived reads them all at once, by a wait or a receive",
          "[net][udp][net-path]")
{
    // The host posts a ring's completions on the reading thread's next kernel transition, never by interrupting it:
    // the receive, and a wait that does not block, run what it flagged waiting.
    UdpSocket receiver = open_ring();
    UdpSocket sender = open_with(UdpOptions{});
    REQUIRE(send_burst(sender, receiver.local_endpoint(), 1U));
    REQUIRE(take_lent(receiver, sender.local_endpoint(), 1U, 1U) == 1U); // this thread now holds the receive
    constexpr usize arrivals = 32U;
    u32 first = 1U;
    for (const bool wait_first : {false, true})
    {
        INFO((wait_first ? "a wait" : "a receive") << " first");
        std::atomic<int> sent{0};
        std::thread peer(
            [&]
            {
                const bool whole = send_burst(sender, receiver.local_endpoint(), arrivals, first);
                sent.store(whole ? 1 : 2, std::memory_order_release);
            });
        while (sent.load(std::memory_order_acquire) == 0)
        {
            // No call: this thread stays in user mode while the datagrams arrive.
        }
        const bool readable = !wait_first || receiver.wait_readable(0U);
        ReceivedDatagram slots[64];
        const BatchResult result = receiver.receive(Span<ReceivedDatagram>(slots, 64U));
        peer.join();
        REQUIRE(sent.load() == 1);
        CHECK(readable);
        CHECK(result.error == SocketError::None);
        CHECK(result.count == arrivals);
        for (usize index = 0U; index < result.count; ++index)
        {
            const u32 number = first + static_cast<u32>(index);
            CHECK(index_of(slots[index].storage) == number);
            CHECK(same_pattern(slots[index].storage, number));
        }
        first += arrivals;
    }
}

TEST_CASE("a ring socket opened on one thread is read on another, after the first ends, and by threads in turn",
          "[net][udp][net-path]")
{
    UdpSocket sender = open_with(UdpOptions{});
    {
        // Opened here and read by a loop's own thread, which takes the receive over while this one stays blocked.
        UdpSocket receiver = open_ring();
        usize got = 0U;
        std::thread loop([&] { got = take_lent(receiver, sender.local_endpoint(), kBurst, 32U); });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        REQUIRE(send_burst(sender, receiver.local_endpoint()));
        loop.join();
        CHECK(got == kBurst);
    }
    {
        // The thread that opened it has ended, and its receive with it.
        UdpSocket receiver;
        UdpOptions options;
        options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
        SocketError error = SocketError::Failed;
        std::thread opener([&] { receiver = UdpSocket::open(options, error); });
        opener.join();
        REQUIRE(error == SocketError::None);
        REQUIRE(receiver.features().lent_receive);
        REQUIRE(send_burst(sender, receiver.local_endpoint()));
        CHECK(take_lent(receiver, sender.local_endpoint(), kBurst, 32U) == kBurst);
    }
    {
        // A job's executor: each receive on a thread of its own, every one ending before the next begins.
        UdpSocket receiver = open_ring();
        for (u32 turn = 0U; turn < 16U; ++turn)
        {
            REQUIRE(send_burst(sender, receiver.local_endpoint(), 5U, turn * 5U));
            usize got = 0U;
            std::thread job([&] { got = take_lent(receiver, sender.local_endpoint(), 5U, 2U, turn * 5U); });
            job.join();
            CHECK(got == 5U);
        }
        CHECK_FALSE(receiver.wait_readable(0U));
    }
}

TEST_CASE("a ring socket's wait sleeps through the end the host posts once the thread that armed its receive ends",
          "[net][udp][net-path]")
{
    // The host cancels a receive when the thread that armed it ends, and posts that end to the ring, a while after the
    // thread is gone (CI's linux-gcc-asan met it once in the case above): a wait reads it and keeps waiting, so it
    // says readable only for what receive() returns.
    UdpSocket sender = open_with(UdpOptions{});
    UdpSocket receiver = open_ring();
    REQUIRE(send_burst(sender, receiver.local_endpoint(), 1U));
    usize got = 0U;
    std::thread job([&] { got = take_lent(receiver, sender.local_endpoint(), 1U, 1U); });
    job.join();
    REQUIRE(got == 1U);
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the end is posted by now
    CHECK_FALSE(receiver.wait_readable(0U));
    CHECK_FALSE(receiver.wait_readable(20'000'000U));
    ReceivedDatagram slot;
    CHECK(receiver.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 0U);

    // And when the end lands during a wait: the wait reads it and sleeps on for the time left.
    REQUIRE(send_burst(sender, receiver.local_endpoint(), 1U, 1U));
    std::atomic<bool> taken{false};
    std::thread lingering(
        [&]
        {
            got = take_lent(receiver, sender.local_endpoint(), 1U, 1U, 1U); // its receive is armed from here on
            taken.store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        });
    while (!taken.load())
    {
        std::this_thread::yield();
    }
    const auto began = std::chrono::steady_clock::now();
    CHECK_FALSE(receiver.wait_readable(400'000'000U));
    CHECK(std::chrono::steady_clock::now() - began >= std::chrono::milliseconds(350));
    lingering.join();
    CHECK(got == 1U);

    // This thread's wait armed the receive again: a datagram that arrives now wakes it.
    std::thread late(
        [&]
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            static_cast<void>(send_burst(sender, receiver.local_endpoint(), 1U, 2U));
        });
    CHECK(receiver.wait_readable(kPatience));
    late.join();
    CHECK(take_lent(receiver, sender.local_endpoint(), 1U, 1U, 2U) == 1U);
}

TEST_CASE("a set of two ring sockets sleeps through the end the host posts once the thread that armed a receive ends",
          "[net][udp][net-path]")
{
    // The set's own wait (two sockets, one host wait) reads such ends as the socket's wait does, before it sleeps
    // (settle) and after a wake (waited).
    UdpSocket sender = open_with(UdpOptions{});
    UdpSocket first = open_ring();
    UdpSocket second = open_ring();
    crd::net::DatagramSocket* both[] = {&first, &second};
    const SocketSet set{ConstSpan<crd::net::DatagramSocket*>(both, 2U)};
    for (const bool during : {false, true})
    {
        INFO((during ? "during" : "before") << " the wait");
        const u32 number = during ? 1U : 0U;
        REQUIRE(send_burst(sender, first.local_endpoint(), 1U, number));
        std::atomic<bool> taken{false};
        usize got = 0U;
        std::thread job(
            [&]
            {
                got = take_lent(first, sender.local_endpoint(), 1U, 1U, number); // its receive armed from here on
                taken.store(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(during ? 100 : 0));
            });
        while (!taken.load())
        {
            std::this_thread::yield();
        }
        if (!during)
        {
            job.join();
            std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the end is posted by now
        }
        const auto began = std::chrono::steady_clock::now();
        CHECK_FALSE(set.wait_readable(400'000'000U));
        CHECK(std::chrono::steady_clock::now() - began >= std::chrono::milliseconds(350));
        if (during)
        {
            job.join();
        }
        CHECK(got == 1U);
    }
    std::thread late(
        [&]
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            static_cast<void>(send_burst(sender, first.local_endpoint(), 1U, 2U));
        });
    CHECK(set.wait_readable(kPatience));
    late.join();
    CHECK(take_lent(first, sender.local_endpoint(), 1U, 1U, 2U) == 1U);
}

TEST_CASE("a ring socket's wait wakes for a datagram that arrives after a receive, alone and in a set of two",
          "[net][udp][net-path]")
{
    UdpSocket first = open_ring();
    UdpSocket second = open_ring();
    UdpSocket sender = open_with(UdpOptions{});
    ReceivedDatagram slot;
    CHECK(first.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 0U);
    bool left = false;
    std::thread late(
        [&]
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            left = send_burst(sender, first.local_endpoint(), 1U);
        });
    CHECK(first.wait_readable(kPatience));
    late.join();
    REQUIRE(left);
    CHECK(take_lent(first, sender.local_endpoint(), 1U, 1U) == 1U);

    crd::net::DatagramSocket* both[] = {&first, &second};
    const SocketSet set{ConstSpan<crd::net::DatagramSocket*>(both, 2U)};
    CHECK(second.receive(Span<ReceivedDatagram>(&slot, 1U)).count == 0U);
    CHECK_FALSE(set.wait_readable(20'000'000U));
    std::thread later(
        [&]
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            left = send_burst(sender, second.local_endpoint(), 1U, 1U);
        });
    CHECK(set.wait_readable(kPatience));
    later.join();
    REQUIRE(left);
    CHECK(take_lent(second, sender.local_endpoint(), 1U, 1U, 1U) == 1U);
    CHECK_FALSE(set.wait_readable(0U));
}

#if CRD_ENABLE_ASSERTS && CRD_OS_LINUX
TEST_CASE("a ring receive the host ends with a real error wakes a wait and reaches receive after what came before it",
          "[net][udp][net-path]")
{
    // A wait and the end of a receive read the ring's ends that carry nothing (settle) and stop at the first datagram
    // or error, which stays for receive(). The seam's receive is one the host refuses (EINVAL), as no host here ends
    // one of itself.
    UdpSocket sender = open_with(UdpOptions{});
    UdpSocket receiver = open_ring();
    UdpSocket other = open_ring();
    crd::net::DatagramSocket* both[] = {&receiver, &other};
    const SocketSet set{ConstSpan<crd::net::DatagramSocket*>(both, 2U)};
    ReceivedDatagram slot;
    u32 number = 0U;
    for (const bool in_set : {false, true})
    {
        INFO("the wait of " << (in_set ? "a set of two" : "the socket"));
        REQUIRE(receiver.test_refuse_receive());
        for (int look = 0; look < 2; ++look) // a wait that says readable leaves the error where it was
        {
            CHECK((in_set ? set.wait_readable(kPatience) : receiver.wait_readable(kPatience)));
        }
        const BatchResult ended = receiver.receive(Span<ReceivedDatagram>(&slot, 1U));
        CHECK(ended.count == 0U);
        CHECK(ended.error == SocketError::Failed);
        CHECK_FALSE((in_set ? set.wait_readable(0U) : receiver.wait_readable(0U)));
        REQUIRE(send_burst(sender, receiver.local_endpoint(), 1U, number));
        CHECK(take_lent(receiver, sender.local_endpoint(), 1U, 1U, number) == 1U); // armed again by that receive
        ++number;
    }

    // Behind a datagram: a receive that fills its one slot with it leaves the error for the next.
    REQUIRE(send_burst(sender, receiver.local_endpoint(), 1U, number));
    REQUIRE(receiver.wait_readable(kPatience));
    REQUIRE(receiver.test_refuse_receive());
    CHECK(take_lent(receiver, sender.local_endpoint(), 1U, 1U, number) == 1U);
    const BatchResult after = receiver.receive(Span<ReceivedDatagram>(&slot, 1U));
    CHECK(after.count == 0U);
    CHECK(after.error == SocketError::Failed);
    ++number;
    REQUIRE(send_burst(sender, receiver.local_endpoint(), 1U, number));
    CHECK(take_lent(receiver, sender.local_endpoint(), 1U, 1U, number) == 1U);
}
#endif

TEST_CASE("a ring socket moves, and closes from another thread while the thread that armed it waits",
          "[net][udp][net-path]")
{
    UdpSocket sender = open_with(UdpOptions{});
    UdpSocket opened = open_ring();
    const Endpoint was = opened.local_endpoint();
    UdpSocket moved(static_cast<UdpSocket&&>(opened));
    CHECK(moved.features().lent_receive);
    REQUIRE(send_burst(sender, was));
    CHECK(take_lent(moved, sender.local_endpoint(), 10U, 4U) == 10U);
    // Ninety datagrams still wait, some of them in the ring's buffers, as another thread closes it.
    std::atomic<bool> closed{false};
    std::thread closer(
        [&]
        {
            moved.close();
            closed.store(true);
        });
    closer.join();
    CHECK(closed.load());
    CHECK_FALSE(moved.is_open());
    // The port is free again, and a ring opens on it.
    UdpOptions again;
    again.bind = was;
    SocketError error = SocketError::Failed;
    const UdpSocket reopened = UdpSocket::open(again, error);
    CHECK(error == SocketError::None);
    CHECK(reopened.features().lent_receive);
}

#if CRD_OS_LINUX
TEST_CASE("a report stays signalled on a ring socket between two waits when a send took the socket's error",
          "[.netns]")
{
    // The router's Packet Too Big queues a report and sets the socket's error. This thread spins in user mode, with no
    // call, while it arrives, so the host runs none of the ring's work; the next send then takes the error before the
    // receive can end on it, and only the watch tells of the report. A wait that reads the watch's completion leaves
    // the report signalled for the next wait until a receive takes it.
    using crd::net::testing::RouterPath;
    RouterPath& path = RouterPath::get();
    UdpSocket near = path.open(RouterPath::Near, false);
    UdpSocket far = path.open(RouterPath::Far, false);
    if (!near.features().lent_receive)
    {
        SKIP("the host runs no io_uring receive");
    }
    static u8 payload[1400];
    pattern(Span<u8>(payload, sizeof(payload)), 11U);
    const OutgoingDatagram large[] = {{ConstSpan<u8>(payload, sizeof(payload)), far.local_endpoint()}};
    const OutgoingDatagram small[] = {{ConstSpan<u8>(payload, 64U), far.local_endpoint()}};
    REQUIRE(near.send(large).count == 1U);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (std::chrono::steady_clock::now() < until)
    {
        // No call: the clock is read in user mode.
    }
    REQUIRE(near.send(small).count == 1U);
    CHECK(near.wait_readable(kPatience));
    CHECK(near.wait_readable(0U));
    ReceivedDatagram slot;
    usize got = 0U;
    while (got == 0U && near.wait_readable(kPatience))
    {
        got = near.receive(Span<ReceivedDatagram>(&slot, 1U)).count;
    }
    REQUIRE(got == 1U);
    CHECK(slot.too_big == RouterPath::kHopMtu - 28U);
    CHECK_FALSE(near.wait_readable(100'000'000U));
}

TEST_CASE("a lent slot takes a router's Packet Too Big report in a buffer of the socket's own", "[.netns]")
{
    using crd::net::testing::RouterPath;
    RouterPath& path = RouterPath::get();
    UdpSocket near = path.open(RouterPath::Near, false);
    UdpSocket far = path.open(RouterPath::Far, false);
    if (!near.features().lent_receive)
    {
        SKIP("the host runs no io_uring receive");
    }
    static u8 payload[1400];
    pattern(Span<u8>(payload, sizeof(payload)), 11U);
    const OutgoingDatagram large[] = {{ConstSpan<u8>(payload, sizeof(payload)), far.local_endpoint()}};
    for (u32 round = 0U; round < 3U; ++round)
    {
        INFO("report " << round);
        REQUIRE(near.send(large).count == 1U);
        // Both of the report's signals (the watch's POLLERR and the receive's end with its error) have come by now:
        // the first wait reads them, and the report stays signalled for the next wait until a receive takes it.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        ReceivedDatagram slot;
        usize got = 0U;
        while (got == 0U && near.wait_readable(kPatience))
        {
            CHECK(near.wait_readable(0U));
            got = near.receive(Span<ReceivedDatagram>(&slot, 1U)).count;
        }
        REQUIRE(got == 1U);
        CHECK(slot.too_big == RouterPath::kHopMtu - 28U);
        CHECK(slot.peer == far.local_endpoint());
        CHECK(slot.size == 520U); // what the router quotes in 576 bytes of IPv4 (RFC 1812)
        CHECK_FALSE(slot.truncated);
        CHECK(same_pattern(ConstSpan<u8>(slot.storage.data(), slot.size), 11U));
    }
    CHECK_FALSE(near.wait_readable(100'000'000U));
}
#endif

#if CRD_TEST_RING
#include <ctime>
#include <cstdio>

namespace
{
// The receiving thread's CPU time, in nanoseconds.
u64 thread_cpu_ns()
{
    timespec now{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return (static_cast<u64>(now.tv_sec) * 1'000'000'000U) + static_cast<u64>(now.tv_nsec);
}

// The datagrams a receive slot holds: a train's whole ones and its shorter last, or one.
u64 datagrams_in(const ReceivedDatagram& slot)
{
    return (slot.segment == 0U) ? 1U : (slot.size + slot.segment - 1U) / slot.segment;
}

// The host's count of UDP datagrams its sockets dropped for a full receive buffer (/proc/net/snmp's RcvbufErrors,
// IPv4), or 0 where it does not read.
u64 receive_buffer_drops()
{
    std::FILE* const file = std::fopen("/proc/net/snmp", "r");
    if (file == nullptr)
    {
        return 0U;
    }
    char names[1024];
    char values[1024];
    u64 drops = 0U;
    while (std::fgets(names, sizeof(names), file) != nullptr && std::fgets(values, sizeof(values), file) != nullptr)
    {
        if (std::strncmp(names, "Udp:", 4U) != 0)
        {
            continue;
        }
        char* name_at = nullptr;
        char* value_at = nullptr;
        const char* const spaces = " \n";
        char* name = ::strtok_r(names, spaces, &name_at);
        char* value = ::strtok_r(values, spaces, &value_at);
        while (name != nullptr && value != nullptr)
        {
            if (std::strcmp(name, "RcvbufErrors") == 0)
            {
                drops = std::strtoull(value, nullptr, 10);
            }
            name = ::strtok_r(nullptr, spaces, &name_at);
            value = ::strtok_r(nullptr, spaces, &value_at);
        }
        break;
    }
    std::fclose(file);
    return drops;
}

// A sender thread blasts `count` datagrams of 1200 bytes, 32 a call (one train where the host segments); this thread
// receives them 32 slots a call, lent from a ring of `buffers` (0: recvmmsg into storage of its own), each slot a
// datagram or, coalescing, a train. Printed: the buffers the host granted, the receiver's CPU per datagram that
// arrived, the host's drops for a full receive buffer, the wall to the last datagram (not the closing wait), the
// receive calls and waits the receiver made, the messages each side's host carried the datagrams in, and the receive
// buffer granted. The socket asks the host's most (the default), which Linux caps at twice its rmem_max (425,984 bytes
// on WSL2), so the board races the receiver's drain against that queue.
void board_round(u32 buffers, bool trains, u32 count)
{
    const bool ring = buffers != 0U;
    UdpOptions options;
    options.ring_buffers = buffers;
    options.coalesce_receive = trains;
    options.ring_trains = ring;
    options.bind = Endpoint{IpAddress::v4_loopback(), 0U};
    SocketError error = SocketError::Failed;
    UdpSocket receiver = UdpSocket::open(options, error);
    REQUIRE(receiver.features().lent_receive == ring);
    if (trains && !receiver.features().coalesced_receive)
    {
        return; // a host without UDP_GRO has no train arm
    }
    UdpSocket sender = open_with(UdpOptions{});
    static u8 storage[32][crd::net::kMaxTrainBytes];
    ReceivedDatagram slots[32];
    std::atomic<bool> done{false};
    const u64 drops_before = receive_buffer_drops();
    std::thread blaster(
        [&]
        {
            static u8 payload[1200];
            OutgoingDatagram burst[32];
            for (OutgoingDatagram& datagram : burst)
            {
                datagram = OutgoingDatagram{ConstSpan<u8>(payload, sizeof(payload)), receiver.local_endpoint()};
            }
            for (u32 sent = 0U; sent < count;)
            {
                sent += static_cast<u32>(sender.send(burst).count);
            }
            done.store(true);
        });
    const auto start = std::chrono::steady_clock::now();
    auto last = start;
    const u64 cpu_start = thread_cpu_ns();
    u64 cpu_last = cpu_start;
    u64 received = 0U;
    u64 messages = 0U;
    u64 calls = 0U;
    u64 waits = 0U;
    const usize room = trains ? crd::net::kMaxTrainBytes : 1200U;
    while (received < count)
    {
        ++waits;
        if (!receiver.wait_readable(200'000'000U) && done.load())
        {
            break;
        }
        for (usize index = 0U; index < 32U; ++index)
        {
            slots[index].storage = ring ? Span<u8>() : Span<u8>(storage[index], room);
        }
        const usize got = receiver.receive(slots).count;
        ++calls;
        messages += got;
        for (usize index = 0U; index < got; ++index)
        {
            received += datagrams_in(slots[index]);
        }
        if (got != 0U)
        {
            last = std::chrono::steady_clock::now();
            cpu_last = thread_cpu_ns();
        }
    }
    const double wall = std::chrono::duration<double>(last - start).count();
    blaster.join();
    const u64 drops = receive_buffer_drops() - drops_before;
    const u64 cpu = cpu_last - cpu_start;
    const crd::net::OffloadCounters& sent = sender.offload_counters();
    const u64 taken = sender.sends_taken();
    const u64 sent_messages = taken - sent.train_datagrams_sent + sent.trains_sent;
    std::printf("%-8s %4u %-6s received %7llu of %u (host dropped %6llu) in %.3f s, receiver %.0f ns CPU a datagram, "
                "%.1f datagrams a received message, %.1f a sent one, %llu receives, %llu waits, %u bytes buffered\n",
                ring ? "io_uring" : "recvmmsg", receiver.features().ring_buffers, trains ? "GRO" : "single",
                static_cast<unsigned long long>(received), count, static_cast<unsigned long long>(drops), wall,
                (received != 0U) ? static_cast<double>(cpu) / static_cast<double>(received) : 0.0,
                (messages != 0U) ? static_cast<double>(received) / static_cast<double>(messages) : 0.0,
                (sent_messages != 0U) ? static_cast<double>(taken) / static_cast<double>(sent_messages) : 0.0,
                static_cast<unsigned long long>(calls), static_cast<unsigned long long>(waits),
                receiver.features().receive_buffer_bytes);
}
} // namespace

TEST_CASE("board: the receiver's CPU a datagram through io_uring and recvmmsg with and without coalescing",
          "[.udp-board]")
{
    if (!host_runs_ring())
    {
        SKIP("the host runs no io_uring receive");
    }
    for (u32 round = 0U; round < 3U; ++round)
    {
        for (const u32 buffers : {64U, 256U, 0U})
        {
            board_round(buffers, false, 400000U);
        }
        for (const u32 buffers : {8U, 64U, 256U, 0U})
        {
            board_round(buffers, true, 400000U);
        }
    }
}
#endif
