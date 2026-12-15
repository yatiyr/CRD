#pragma once

// crd-net tests: the host's own fine wait, beside which a wait finer than a millisecond is judged. A fine-wait case
// times the host's bare timer of the kind crd-net's waits sleep on, so a cost of that timer is the host's and only
// the wait's own work is the wait's (POSIX: nanosleep() through std::this_thread::sleep_for; Windows: the case's own
// high-resolution waitable timer, not the one crd-net keeps; macOS: an EVFILT_TIMER of NOTE_NSECONDS | NOTE_CRITICAL
// on the case's own kqueue), interleaved with the waits it checks. A millisecond holds wherever that timer kept one;
// where the host's timer itself took longer (a hosted runner with stress tests beside the case), the wait is held to
// the timer's own time plus what the wait does beside it.

#include <crd/core/platform.hpp>
#include <crd/core/types.hpp>

#include <chrono>

#if CRD_OS_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <ctime>
#if CRD_OS_MAC
#include <sys/event.h>
#include <unistd.h>
#else
#include <thread>
#endif
#endif

namespace crd::net::testing
{
using FineSpan = std::chrono::steady_clock::duration;

// A fine wait's work beside the host's timer: crd-net's look over what it waits on and its own timer's setting.
constexpr FineSpan kFineWaitMargin = std::chrono::microseconds(250);

// The bound a fine wait's order statistic is held to, given the same statistic of the host timer's interleaved waits
// for the same `fine_ns` (zero: no timer). The wait takes the timer's own time and its work; on a busy host the two
// statistics, each of waits the scheduler delays at random, differ by up to the timer's lateness past `fine_ns` again
// (48 busy threads on 32: 918 us apart where the timer was 1,072 us late), which the bound allows once more. It is
// never more than a millisecond unless the timer itself took one: a wait ended on a whole millisecond's timeout, which
// a raised timer resolution ends just under a millisecond, fails it wherever the host's timer keeps its time.
[[nodiscard]] inline FineSpan fine_wait_bound(FineSpan host, u64 fine_ns) noexcept
{
    const FineSpan millisecond = std::chrono::milliseconds(1);
    const FineSpan fine = std::chrono::nanoseconds(fine_ns);
    const FineSpan late = (host > fine) ? host - fine : FineSpan::zero();
    const FineSpan relative = host + late + kFineWaitMargin;
    if (host == FineSpan::zero())
    {
        return millisecond;
    }
    return (host >= millisecond || relative < millisecond) ? relative : millisecond;
}

// The calling thread's CPU time, in nanoseconds: a wait that spins spends its time here, one that sleeps none of it.
// Windows counts it at its timer tick (15.625 ms unless a process raised the resolution).
[[nodiscard]] inline u64 thread_cpu_ns() noexcept
{
#if CRD_OS_WINDOWS
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (::GetThreadTimes(::GetCurrentThread(), &created, &exited, &kernel, &user) == FALSE)
    {
        return 0U;
    }
    const auto ticks = [](const FILETIME& time) // 100 ns units
    {
        return (static_cast<u64>(time.dwHighDateTime) << 32U) | static_cast<u64>(time.dwLowDateTime);
    };
    return (ticks(kernel) + ticks(user)) * 100U;
#else
    timespec now{};
    ::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return (static_cast<u64>(now.tv_sec) * 1'000'000'000U) + static_cast<u64>(now.tv_nsec);
#endif
}

// The host's bare timer.
class HostTimer
{
public:
    HostTimer() noexcept = default;
    HostTimer(const HostTimer&) = delete;
    HostTimer& operator=(const HostTimer&) = delete;
#if CRD_OS_WINDOWS
    ~HostTimer()
    {
        if (m_timer != nullptr)
        {
            ::CloseHandle(m_timer);
        }
    }
#elif CRD_OS_MAC
    ~HostTimer()
    {
        if (m_queue >= 0)
        {
            ::close(m_queue);
        }
    }
#else
    ~HostTimer() = default;
#endif

    // Waits `ns` on the timer: how long that took on steady_clock, or zero where the host has no fine timer (the
    // millisecond bound then stands alone).
    [[nodiscard]] FineSpan wait(u64 ns) noexcept
    {
        const auto start = std::chrono::steady_clock::now();
#if CRD_OS_WINDOWS
        LARGE_INTEGER due{}; // relative, in 100 ns units
        due.QuadPart = -static_cast<LONGLONG>((ns + 99U) / 100U);
        if (m_timer == nullptr || ::SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE) == FALSE ||
            ::WaitForSingleObject(m_timer, INFINITE) != WAIT_OBJECT_0)
        {
            return FineSpan::zero();
        }
#elif CRD_OS_MAC
        struct kevent timer{};
        timer.filter = static_cast<i16>(EVFILT_TIMER);
        timer.flags = static_cast<u16>(EV_ADD | EV_ONESHOT);
        timer.fflags = static_cast<u32>(NOTE_NSECONDS | NOTE_CRITICAL);
        timer.data = static_cast<intptr_t>(ns);
        struct kevent fired{};
        if (m_queue < 0 || ::kevent(m_queue, &timer, 1, &fired, 1, nullptr) != 1 || (fired.flags & EV_ERROR) != 0)
        {
            return FineSpan::zero();
        }
#else
        std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
#endif
        return std::chrono::steady_clock::now() - start;
    }

private:
#if CRD_OS_WINDOWS
    // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (0x2), which SDKs before 10.0.17134 do not name.
    HANDLE m_timer = ::CreateWaitableTimerExW(nullptr, nullptr, 0x00000002U, TIMER_MODIFY_STATE | SYNCHRONIZE);
#elif CRD_OS_MAC
    int m_queue = ::kqueue();
#endif
};
} // namespace crd::net::testing
