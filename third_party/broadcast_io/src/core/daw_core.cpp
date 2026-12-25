#include "daw_core.hpp"

#include <chrono>
#include <cstdlib>
#include <new>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#include <psapi.h>
#include <xmmintrin.h>
#include <pmmintrin.h>
#else
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <sys/resource.h>
#endif

namespace daw {

#if defined(_WIN32)
int64_t mono_ns() {
    static const int64_t freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return static_cast<int64_t>(f.QuadPart); }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    const int64_t q = c.QuadPart / freq, r = c.QuadPart % freq;
    return q * 1000000000LL + r * 1000000000LL / freq;
}

void precise_wait_until(int64_t deadline_ns, int64_t spin_ns) {
    thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const int64_t sleep_to = deadline_ns - spin_ns;
    int64_t now = mono_ns();
    if (sleep_to - now > 200000 && timer != nullptr) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>((sleep_to - now) / 100);
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
    }
    while (mono_ns() < deadline_ns) YieldProcessor();
}

void promote_audio_thread(uint32_t, uint32_t) {
    DWORD idx = 0;
    (void)AvSetMmThreadCharacteristicsW(L"Pro Audio", &idx);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
}

void enable_ftz() { _mm_setcsr(_mm_getcsr() | 0x8040u); }

ProcSample proc_sample() {
    ProcSample s;
    FILETIME c, e, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        const uint64_t kk = (static_cast<uint64_t>(k.dwHighDateTime) << 32) | k.dwLowDateTime;
        const uint64_t uu = (static_cast<uint64_t>(u.dwHighDateTime) << 32) | u.dwLowDateTime;
        s.cpu_ns = (kk + uu) * 100u;
    }
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) s.rss_bytes = pmc.WorkingSetSize;
    s.wall_ns = mono_ns();
    return s;
}
#else
int64_t mono_ns() {
    static const mach_timebase_info_data_t tb = [] { mach_timebase_info_data_t t; mach_timebase_info(&t); return t; }();
    const uint64_t t = mach_absolute_time();
    return static_cast<int64_t>(t / tb.denom * tb.numer + t % tb.denom * tb.numer / tb.denom);
}

void precise_wait_until(int64_t deadline_ns, int64_t spin_ns) {
    static const mach_timebase_info_data_t tb = [] { mach_timebase_info_data_t t; mach_timebase_info(&t); return t; }();
    const int64_t sleep_to = deadline_ns - spin_ns;
    const int64_t now = mono_ns();
    if (sleep_to > now) {
        const uint64_t ticks = mach_absolute_time() + static_cast<uint64_t>(sleep_to - now) * tb.denom / tb.numer;
        mach_wait_until(ticks);
    }
    while (mono_ns() < deadline_ns) {
#if defined(__aarch64__)
        __asm__ __volatile__("yield");
#endif
    }
}

void promote_audio_thread(uint32_t period_frames, uint32_t sample_rate) {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    const double ns_per_tick = static_cast<double>(tb.numer) / tb.denom;
    const double period_ns = 1e9 * period_frames / (sample_rate != 0u ? sample_rate : 48000u);
    thread_time_constraint_policy_data_t p;
    p.period = static_cast<uint32_t>(period_ns / ns_per_tick);
    p.computation = static_cast<uint32_t>(period_ns * 0.5 / ns_per_tick);
    p.constraint = static_cast<uint32_t>(period_ns * 0.9 / ns_per_tick);
    p.preemptible = 1;
    (void)thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&p),
                            THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}

void enable_ftz() {
#if defined(__aarch64__)
    uint64_t fpcr;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    fpcr |= (1ull << 24);
    __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#elif defined(__x86_64__)
    unsigned csr;
    __asm__ __volatile__("stmxcsr %0" : "=m"(csr));
    csr |= 0x8040u;
    __asm__ __volatile__("ldmxcsr %0" : : "m"(csr));
#endif
}

ProcSample proc_sample() {
    ProcSample s;
    struct rusage ru {};
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        s.cpu_ns = static_cast<uint64_t>(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000000000ull +
                   static_cast<uint64_t>(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1000ull;
    task_vm_info_data_t vi{};
    mach_msg_type_number_t cnt = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vi), &cnt) == KERN_SUCCESS) s.rss_bytes = vi.phys_footprint;
    s.wall_ns = mono_ns();
    return s;
}
#endif

double proc_cpu_pct(const ProcSample &a, const ProcSample &b) {
    const int64_t w = b.wall_ns - a.wall_ns;
    if (w <= 0) return 0.0;
    return 100.0 * static_cast<double>(b.cpu_ns - a.cpu_ns) / static_cast<double>(w);
}

/* ---- allocation probe ---- */
namespace {
thread_local bool t_marked = false;
}
std::atomic<uint64_t> &AllocProbe::count() { static std::atomic<uint64_t> c{0u}; return c; }
std::atomic<bool> &AllocProbe::armed() { static std::atomic<bool> a{false}; return a; }
void AllocProbe::mark_current_thread(bool on) { t_marked = on; }
bool AllocProbe::current_thread_marked() { return t_marked; }

} /* namespace daw */
