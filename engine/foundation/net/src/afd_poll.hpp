#pragma once

// crd-net -- AFD's poll on Windows, shared by the host's ready set (ready_set.cpp) and one stream socket's
// wait (stream_socket.cpp) (4.2a; docs/design/network-foundation.md#stream-host). Private to crd-net's sources.
//
// The request WSAPoll() itself makes of the socket driver, made one socket at a time as libuv, mio and wepoll make
// it: a poll pending on a \Device\Afd handle completes (on the handle's port, or by setting the request's event) once
// its socket is ready, and reports what is ready at once. It names its socket and registers nothing, so several polls
// on one socket stand side by side (none here is exclusive). Windows documents neither the device nor the request:
// any refusal keeps WSAPoll().

#include "native_socket.hpp"

#include <crd/net/stream_socket.hpp>

#if CRD_OS_WINDOWS
#include <crd/core/environment.hpp>

#include <cstring>
#include <winternl.h>

namespace crd::net
{

// Where a stream host keeps its ready set (CRD_NET_STREAM_QUEUE): the best the host has (unset), the poll set ("0"), or
// AFD's poll even where the host has socket notifications ("afd"); each forced choice is a CTest arm and an operator's
// way back to it. The poll set's choice also keeps one socket's wait in WSAPoll().
enum class StreamQueue : u8
{
    Best,
    PollSet,
    Afd,
};

[[nodiscard]] inline StreamQueue stream_queue() noexcept
{
    char value[4] = {};
    if (read_environment("CRD_NET_STREAM_QUEUE", value, sizeof(value)) != EnvironmentRead::Set)
    {
        return StreamQueue::Best;
    }
    if (std::strcmp(value, "0") == 0)
    {
        return StreamQueue::PollSet;
    }
    return (std::strcmp(value, "afd") == 0) ? StreamQueue::Afd : StreamQueue::Best;
}

// IOCTL_AFD_POLL (FSCTL_AFD_BASE 0x12, function 9, METHOD_BUFFERED) and the events it takes and reports.
inline constexpr ULONG kAfdPoll = 0x00012024U;
inline constexpr ULONG kAfdReceive = 0x0001U;
inline constexpr ULONG kAfdSend = 0x0004U;
inline constexpr ULONG kAfdDisconnect = 0x0008U;
inline constexpr ULONG kAfdAbort = 0x0010U;
inline constexpr ULONG kAfdAccept = 0x0080U;
inline constexpr ULONG kAfdConnectFail = 0x0100U;
// What a reader asks for: bytes, a connection, or the peer's end (as epoll's EPOLLRDHUP, never asked without a read).
inline constexpr ULONG kAfdReading = kAfdReceive | kAfdAccept | kAfdDisconnect;
// What is reported whatever the interests: an error (a reset, a failed connection).
inline constexpr ULONG kAfdFailed = kAfdAbort | kAfdConnectFail;

struct AfdPollHandle
{
    HANDLE handle;
    ULONG events;
    LONG status;
};

struct AfdPollInfo
{
    LARGE_INTEGER timeout;
    ULONG count;
    BOOLEAN exclusive;
    AfdPollHandle handles[1];
};

static_assert(sizeof(AfdPollHandle) == sizeof(HANDLE) + 8U && sizeof(AfdPollInfo) == 32U, "AFD's poll layout");

using NtCreateFileFunction = LONG(NTAPI*)(HANDLE*, ACCESS_MASK, OBJECT_ATTRIBUTES*, IO_STATUS_BLOCK*, LARGE_INTEGER*,
                                          ULONG, ULONG, ULONG, ULONG, void*, ULONG);
using NtDeviceIoControlFileFunction = LONG(NTAPI*)(HANDLE, HANDLE, PIO_APC_ROUTINE, void*, IO_STATUS_BLOCK*, ULONG,
                                                   void*, ULONG, void*, ULONG);

struct AfdCalls
{
    NtCreateFileFunction create = nullptr;
    NtDeviceIoControlFileFunction control = nullptr;
};

// ntdll's two calls AFD's poll needs, resolved once; null where the host lacks one.
[[nodiscard]] inline const AfdCalls& afd_calls() noexcept
{
    static const AfdCalls kResolved = []() noexcept
    {
        AfdCalls calls;
        const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
        if (ntdll != nullptr)
        {
            // NOLINTNEXTLINE(clang-diagnostic-cast-function-type-strict) GetProcAddress returns a generic FARPROC
            calls.create = reinterpret_cast<NtCreateFileFunction>(::GetProcAddress(ntdll, "NtCreateFile"));
            // NOLINTNEXTLINE(clang-diagnostic-cast-function-type-strict) GetProcAddress returns a generic FARPROC
            calls.control =
                reinterpret_cast<NtDeviceIoControlFileFunction>(::GetProcAddress(ntdll, "NtDeviceIoControlFile"));
        }
        return calls;
    }();
    return kResolved;
}

// A new \Device\Afd handle, opened for asynchronous requests; null where the host refused.
[[nodiscard]] inline HANDLE open_afd_device() noexcept
{
    const AfdCalls& calls = afd_calls();
    if (calls.create == nullptr || calls.control == nullptr)
    {
        return nullptr;
    }
    wchar_t name[] = L"\\Device\\Afd\\Cerid";
    UNICODE_STRING path{};
    path.Length = static_cast<USHORT>(sizeof(name) - sizeof(wchar_t));
    path.MaximumLength = static_cast<USHORT>(sizeof(name));
    path.Buffer = name;
    OBJECT_ATTRIBUTES attributes{};
    attributes.Length = sizeof(attributes);
    attributes.ObjectName = &path;
    IO_STATUS_BLOCK opened{};
    HANDLE afd = nullptr;
    if (calls.create(&afd, SYNCHRONIZE, &attributes, &opened, nullptr, 0U, FILE_SHARE_READ | FILE_SHARE_WRITE,
                     FILE_OPEN, 0U, nullptr, 0U) < 0)
    {
        return nullptr;
    }
    return afd;
}

// The base provider's socket under `handle`, which AFD's poll names (a layered provider may answer only the second
// request); null where neither names one.
[[nodiscard]] inline HANDLE base_socket(u64 handle) noexcept
{
    constexpr DWORD requests[] = {SIO_BASE_HANDLE, SIO_BSP_HANDLE_POLL};
    for (const DWORD request : requests)
    {
        SOCKET base = INVALID_SOCKET;
        DWORD bytes = 0U;
        if (::WSAIoctl(native(handle), request, nullptr, 0U, &base, sizeof(base), &bytes, nullptr, nullptr) == 0 &&
            base != INVALID_SOCKET)
        {
            // A socket is a kernel handle.
            // NOLINTNEXTLINE(performance-no-int-to-ptr)
            return reinterpret_cast<HANDLE>(base);
        }
    }
    return nullptr;
}

// A poll of `base` for `interests` (kStreamReadable, kStreamWritable), whatever the time.
[[nodiscard]] inline AfdPollInfo afd_request(HANDLE base, u8 interests) noexcept
{
    AfdPollInfo info{};
    info.timeout.QuadPart = LLONG_MAX;
    info.count = 1U;
    info.handles[0].handle = base;
    info.handles[0].events = (((interests & kStreamReadable) != 0U) ? kAfdReading : 0U) |
                             (((interests & kStreamWritable) != 0U) ? kAfdSend : 0U) | kAfdFailed;
    return info;
}

// What a completed poll's `events` report within `interests`: all of them for an error, which the next call names; the
// peer's end as readable, which the next read reports.
[[nodiscard]] inline u8 afd_readiness(ULONG events, u8 interests) noexcept
{
    if ((events & kAfdFailed) != 0U)
    {
        return interests;
    }
    return static_cast<u8>(((((events & kAfdReading) != 0U) ? kStreamReadable : 0U) |
                            (((events & kAfdSend) != 0U) ? kStreamWritable : 0U)) &
                           interests);
}

} // namespace crd::net
#endif
