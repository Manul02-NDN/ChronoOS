/*
 * BroadcastDAW core: constants, 24-bit sample conversions, monotonic clock, precise waits, real-time thread
 * promotion, denormal guard, a lock-free single-producer / single-consumer sample ring and atomic meters.
 * Own code on OS APIs only (mach / pthread on macOS, QPC / waitable timers / MMCSS on Windows).
 */
#ifndef DAW_CORE_HPP
#define DAW_CORE_HPP

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace daw {

constexpr uint32_t kMaxTracks = 256u;   /* tracks of a session */
constexpr uint32_t kMaxIo = 256u;       /* hardware inputs / outputs considered, CrossLink In / Out channels */
constexpr uint32_t kMaxBlock = 4096u;   /* largest IO block the engine processes in one call */
constexpr int32_t kS24Max = 8388607;
constexpr int32_t kS24Min = -8388608;
constexpr float kS24Scale = 8388608.0f;             /* full scale of a 24-bit sample */
constexpr float kS24Inv = 1.0f / 8388608.0f;

/* 24-bit-in-int32 <-> float: exact for every 24-bit value (float has a 24-bit significand) */
inline float s24_to_f(int32_t v) { return static_cast<float>(v) * kS24Inv; }
inline int32_t f_to_s24(float f) {
    const float s = f * kS24Scale;
    if (!(s > -8388608.5f)) return kS24Min; /* also NaN */
    if (s >= 8388607.0f) return kS24Max;
    return static_cast<int32_t>(std::lrintf(s));
}
inline float db_to_gain(float db) { return db <= -120.0f ? 0.0f : std::pow(10.0f, db * 0.05f); }
inline float gain_to_db(float g) { return g <= 1e-6f ? -120.0f : 20.0f * std::log10(g); }

/* ---- time ---- */
int64_t mono_ns();
/* sleeps until (deadline - spin_ns), then spins to the deadline */
void precise_wait_until(int64_t deadline_ns, int64_t spin_ns = 150000);
/* real-time priority for audio threads (macOS: time-constraint policy, Windows: MMCSS "Pro Audio") */
void promote_audio_thread(uint32_t period_frames, uint32_t sample_rate);
/* flush denormals to zero on the calling thread (ARM64 FPCR.FZ / x86 MXCSR FTZ+DAZ) */
void enable_ftz();

/* process CPU (% of one core) and resident memory, sampled by a caller-side delta */
struct ProcSample { uint64_t cpu_ns = 0; int64_t wall_ns = 0; uint64_t rss_bytes = 0; };
ProcSample proc_sample();
double proc_cpu_pct(const ProcSample &a, const ProcSample &b);

/* ---- allocation probe for tests: counts heap allocations made on a marked thread ---- */
struct AllocProbe {
    static std::atomic<uint64_t> &count();
    static std::atomic<bool> &armed();
    static void mark_current_thread(bool on); /* the RT callback marks itself while processing */
    static bool current_thread_marked();
};

/* ---- lock-free SPSC ring of int32 samples (one channel), power-of-two capacity ---- */
class SampleRing {
public:
    void init(uint32_t capacity_pow2) {
        cap_ = capacity_pow2;
        buf_.reset(new int32_t[cap_]());
        w_.store(0u);
        r_.store(0u);
    }
    bool ready() const { return cap_ != 0u; }
    uint32_t capacity() const { return cap_; }
    uint64_t available() const { return w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire); }
    uint64_t space() const { return cap_ - available(); }
    /* producer */
    uint32_t write(const int32_t *src, uint32_t n) {
        const uint64_t w = w_.load(std::memory_order_relaxed);
        const uint64_t room = cap_ - (w - r_.load(std::memory_order_acquire));
        const uint32_t k = static_cast<uint32_t>(n < room ? n : room);
        const uint32_t m = cap_ - 1u;
        for (uint32_t i = 0u; i < k; ++i) buf_[(w + i) & m] = src[i];
        w_.store(w + k, std::memory_order_release);
        return k;
    }
    /* consumer: missing samples are zero; returns the samples really read */
    uint32_t read(int32_t *dst, uint32_t n) {
        const uint64_t r = r_.load(std::memory_order_relaxed);
        const uint64_t av = w_.load(std::memory_order_acquire) - r;
        const uint32_t k = static_cast<uint32_t>(n < av ? n : av);
        const uint32_t m = cap_ - 1u;
        for (uint32_t i = 0u; i < k; ++i) dst[i] = buf_[(r + i) & m];
        for (uint32_t i = k; i < n; ++i) dst[i] = 0;
        r_.store(r + k, std::memory_order_release);
        return k;
    }
    /* consumer-side reset (both sides idle) */
    void clear() { r_.store(w_.load(std::memory_order_acquire), std::memory_order_release); }

private:
    std::unique_ptr<int32_t[]> buf_;
    uint32_t cap_ = 0u;
    alignas(64) std::atomic<uint64_t> w_{0u};
    alignas(64) std::atomic<uint64_t> r_{0u};
};

/* peak / RMS of a block, published lock-free (written by the audio thread, read by the UI at 60 FPS) */
struct AtomicMeter {
    std::atomic<float> peak{0.0f};   /* linear, max since the last UI read */
    std::atomic<float> rms{0.0f};    /* linear, last block */
    std::atomic<uint32_t> clips{0u};
    void publish(float pk, float rm, bool clip) {
        float cur = peak.load(std::memory_order_relaxed);
        while (pk > cur && !peak.compare_exchange_weak(cur, pk, std::memory_order_relaxed)) {}
        rms.store(rm, std::memory_order_relaxed);
        if (clip) clips.fetch_add(1u, std::memory_order_relaxed);
    }
    float take_peak() { return peak.exchange(0.0f, std::memory_order_relaxed); }
};

} /* namespace daw */
#endif
