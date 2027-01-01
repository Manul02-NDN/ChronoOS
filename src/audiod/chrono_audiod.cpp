/*
 * ChronoOS Sovereign Hard-RT Audio Plane Daemon (chrono_audiod, v1.4.0-unified)
 * Copyright (c) 2026 ChronoOS Project. Clean-Room C++20 (0 GPL/LGPL userspace libraries).
 *
 * Physical 12-Core Xeon E5-2670 v3 Isolation Topology:
 *   - Core 2       (SCHED_FIFO 84) : AoIP 256x256 ULAC-256 Container v3 + RAID-6 (34,32) Duplex
 *                                    (75 us Micro-Burst Pacing, CLNK v2 :50300/:50210 Discovery & Session,
 *                                    ChronoRxMatrix -> PlayoutBuffer + timeline_lock + PI-PLL + Q24 ASRC,
 *                                    PTP-Lite, SMPTE 2022-7 Physical-NIC Enforced, 60 Hz CSPL2 256-ch HMAC-64).
 *   - Core 3       (SCHED_FIFO 82) : Remote PFL 2-ch ULAC-256 encoder -> SHM PFL ring, CIEM2 HMAC-64
 *                                    0.50 ms (24-sample) 1+1 Twin-Tail ULAC-IEM, RawMIDI + LAN MIDI2 Hub,
 *                                    and Kernel NETLINK_KOBJECT_UEVENT + 1..64 ch ALSA MMAP Duplex I/O.
 *   - Core 4       (SCHED_FIFO 92) : Hard-RT 1.000 ms (48-sample @ 48 kHz) Master Clock,
 *                                    Full 512x512 Sparse RCU Matrix (up to 4096 active routes),
 *                                    Hot-Spare A/B, Digital Split, Stage PA / 16x Stereo Aux / Discrete Cue,
 *                                    ITU-R BS.1770-4 / EBU R128 + 4x True-Peak & 60 Hz SeqLock SHM.
 *   - Cores 5..8   (SCHED_FIFO 92) : 4 parallel Zero-Latency Stage MixRack DSP workers (64 ch, 0 lookahead).
 *   - Core 10      (SCHED_OTHER)   : Async Blackbox 260-ch RF64 Poly-WAV Writer on XFS /var/rec
 *                                    (Ch 1..256 Split, Ch 257..258 Stage PA L/R, Ch 259..260 Discrete Cue L/R)
 *                                    with 30s ECC RAM Pre-Roll, Crash-Safe Journal & ENOSPC Low-Disk Guard.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alsa_mmap_hal.hpp"
#include "audio_hotplug.hpp"
#include "cfx/cfx_stage_runner.hpp"
#include "chrono/chrono_shm.h"
#include "chrono/chrono_tandem.h"
#include "chrono/chrono_version.h"
#include "chrono/system_profile.hpp"
#include "midi_io.hpp"
#include "midi_synth_rack.hpp"
#include "multitrack_player.hpp"
#include "rf64_salvage.hpp"
#include "show_scenes.hpp"
#include "iem_server.hpp"

#include "test_signals.hpp"
#include "ulac/ulac.h"
#include "ulac_asrc.hpp"
#include "ulac_fec.hpp"
#include "ulac_packet.hpp"
#include "ulac_playout.hpp"
#include "ulac_rx_matrix.hpp"
#include "ulac_udp_engine.hpp"

#include "disk/poly_wav.hpp"
#include "dsp/automix_duck.hpp"
#include "dsp/broadcast_eq.hpp"
#include "dsp/dynamics.hpp"
#include "dsp/loudness_r128.hpp"
#include "dsp/speech_clean.hpp"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <linux/futex.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#if defined(__x86_64__) || defined(_M_X64)
  #include <xmmintrin.h>
  #include <pmmintrin.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

/* ================= RT Zero-Allocation Hardware-Audited Guard ================= */
namespace daw {
int64_t mono_ns() {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + static_cast<int64_t>(ts.tv_nsec);
}
} /* namespace daw */

namespace {
thread_local bool g_in_rt_cycle = false;
std::atomic<uint32_t> g_rt_alloc_count{0};
} /* namespace */

__attribute__((noinline)) void *operator new(std::size_t sz) {
    if (g_in_rt_cycle) g_rt_alloc_count.fetch_add(1U, std::memory_order_relaxed);
    void *p = std::malloc(sz ? sz : 1U);
    if (!p) throw std::bad_alloc();
    return p;
}
__attribute__((noinline)) void *operator new[](std::size_t sz) {
    if (g_in_rt_cycle) g_rt_alloc_count.fetch_add(1U, std::memory_order_relaxed);
    void *p = std::malloc(sz ? sz : 1U);
    if (!p) throw std::bad_alloc();
    return p;
}
__attribute__((noinline)) void operator delete(void *p) noexcept { std::free(p); }
__attribute__((noinline)) void operator delete[](void *p) noexcept { std::free(p); }
__attribute__((noinline)) void operator delete(void *p, std::size_t) noexcept { std::free(p); }
__attribute__((noinline)) void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

namespace {

constexpr uint32_t kSampleRate       = 48000U;
constexpr uint32_t kBlockSamples     = 48U;   /* 1.000 ms @ 48 kHz */
constexpr uint32_t kNumChannels      = 256U;
constexpr uint32_t kStageDspCh       = 64U;
constexpr uint32_t kDspWorkers       = 4U;    /* Cores 5, 6, 7, 8 => 16 ch each */
constexpr uint32_t kRecChannels      = 260U;  /* 256 Split + Stage PA L/R (257-258) + Discrete Cue L/R (259-260) */
constexpr uint32_t kRecFrameBytes    = kRecChannels * 3U; /* 780 bytes/sample @ 24-bit */
constexpr uint32_t kRecBlockBytes    = kRecFrameBytes * kBlockSamples; /* 37,440 bytes / 1 ms */
constexpr uint32_t kPreRollMaxSec    = 30U;   /* 30s = 30,000 blocks = 1.123 GiB in 64 GiB ECC RAM */
constexpr uint32_t kPreRollBlocks    = kPreRollMaxSec * 1000U;
constexpr uint32_t kAuxBuses         = CHRONO_MAX_AUX_BUSES;
constexpr uint32_t kAuxQuickStems    = CHRONO_AUX_QUICK_STEMS;
constexpr uint32_t kSplitRingSlots   = 128U; /* 128 ms SPSC cushion: guarantees strict +48 monotonic sample_seq_64 without premature skip */
constexpr uint32_t kRecRingSlots     = 128U;  /* 128 ms async lock-free queue to Core 10 */
constexpr uint32_t kPflInSlots       = 32U;
constexpr uint16_t kDefaultSplitPort = CHRONO_PORT_SPLIT_TX_A;
constexpr uint32_t kSplitStreamId    = 0x43485233U; /* "CHR3" */
constexpr uint32_t kTxMicroBurstUs   = 75U;   /* Hardware 75 us micro-burst pacing for RTL8111H / GbE */
constexpr uint32_t kRefLoopFrames    = 200U;  /* 9600 samples / 48 = 200 frames StudioHarmonicMix */
constexpr int64_t  kLinkGapThreshNs  = 25000000LL; /* 25 ms silence -> PlayoutBuffer LINK_GAP */

std::atomic<bool> g_stop{false};
std::atomic<bool> g_shutdown_req{false};
std::atomic<bool> g_safe_quiesce{false};

void on_signal(int) { g_shutdown_req.store(true, std::memory_order_release); }
void on_safe_quiesce_signal(int) { g_safe_quiesce.store(true, std::memory_order_release); }

inline uint64_t mono_ns() noexcept {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

/* Lock-free O(1) Hard-RT Wakeup Jitter Histogram & Mailbox Publisher (0 heap alloc, 8.192s rolling window) */
struct alignas(64) RtJitterTracker {
    uint32_t warmup        = 0;
    uint32_t min_ns        = 0xFFFFFFFFU;
    uint32_t max_ns        = 0;
    uint64_t sum_ns        = 0;
    uint64_t samples       = 0;
    uint64_t total_samples = 0;
    uint32_t bins[256]{};

    inline void reset() noexcept {
        min_ns  = 0xFFFFFFFFU;
        max_ns  = 0U;
        sum_ns  = 0ULL;
        samples = 0ULL;
        std::memset(bins, 0, sizeof(bins));
    }

    inline static void clear_cell(ChronoRtJitterCell &cell, uint64_t now_ns) noexcept {
        cell.min_ns.store(0U, std::memory_order_relaxed);
        cell.avg_ns.store(0U, std::memory_order_relaxed);
        cell.p99_ns.store(0U, std::memory_order_relaxed);
        cell.max_ns.store(0U, std::memory_order_relaxed);
        cell.updated_mono_ns.store(now_ns, std::memory_order_release);
    }

    inline void record_ns(uint32_t ns) noexcept {
        if (warmup < 256U) { ++warmup; return; }
        if (ns < min_ns) min_ns = ns;
        if (ns > max_ns) max_ns = ns;
        sum_ns += ns;
        ++samples;
        ++total_samples;
        const uint32_t b = (ns / 100U < 255U) ? (ns / 100U) : 255U;
        ++bins[b];
    }

    inline void publish(ChronoRtJitterCell &cell, uint64_t now_ns) noexcept {
        if (samples == 0ULL) return;
        const uint32_t avg = static_cast<uint32_t>(sum_ns / samples);
        const uint64_t target99 = (samples * 99ULL + 99ULL) / 100ULL;
        uint64_t acc = 0;
        uint32_t p99 = max_ns;
        for (uint32_t b = 0; b < 256U; ++b) {
            acc += bins[b];
            if (acc >= target99) {
                const uint32_t est = b * 100U + 50U;
                p99 = std::min<uint32_t>(max_ns, std::max<uint32_t>(min_ns, est));
                break;
            }
        }
        cell.min_ns.store(min_ns, std::memory_order_relaxed);
        cell.avg_ns.store(avg, std::memory_order_relaxed);
        cell.p99_ns.store(p99, std::memory_order_relaxed);
        cell.max_ns.store(max_ns, std::memory_order_relaxed);
        cell.updated_mono_ns.store(now_ns, std::memory_order_relaxed);
        cell.samples.store(total_samples, std::memory_order_release);

        if (samples >= 8192ULL) {
            min_ns  = 0xFFFFFFFFU;
            max_ns  = 0U;
            sum_ns  = 0ULL;
            samples = 0ULL;
            std::memset(bins, 0, sizeof(bins));
        }
    }
};

inline void add_ns(struct timespec &ts, uint64_t ns) noexcept {
    ts.tv_nsec += static_cast<long>(ns % 1000000000ULL);
    ts.tv_sec  += static_cast<time_t>(ns / 1000000000ULL);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec  += 1;
    }
}

void pin_thread(int cpu, int sched_policy, int priority) {
#if defined(__x86_64__) || defined(_M_X64)
    /* Mandatory Hard-RT x86_64 audio invariant: enable Flush-To-Zero (FTZ) and Denormals-Are-Zero (DAZ)
     * in MXCSR on every audio worker thread so decaying IIR biquad/reverb tails never trigger 140-cycle
     * subnormal microcode traps when live channels transition from signal to 0.0f silence! */
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
#endif
    cpu_set_t cs;
    CPU_ZERO(&cs);
    CPU_SET(cpu, &cs);
    (void)::pthread_setaffinity_np(::pthread_self(), sizeof(cs), &cs);
    if (sched_policy == SCHED_FIFO || sched_policy == SCHED_RR) {
        (void)::prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
        struct sched_param sp{};
        sp.sched_priority = priority;
        (void)::pthread_setschedparam(::pthread_self(), sched_policy, &sp);
    }
}

inline void futex_wait(std::atomic<uint32_t> &v, uint32_t expected, long timeout_ns = 25000000L) noexcept {
    struct timespec ts{0, timeout_ns};
    (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&v), FUTEX_WAIT_PRIVATE, expected, &ts, nullptr, 0);
}

inline void futex_wake_all(std::atomic<uint32_t> &v) noexcept {
    (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&v), FUTEX_WAKE_PRIVATE, INT32_MAX, nullptr, nullptr, 0);
}

inline float db_to_lin(float db) noexcept {
    if (db <= -90.0f) return 0.0f;
    return std::pow(10.0f, db * 0.05f);
}

inline int16_t lin_to_dbfs_x10(float v) noexcept {
    if (v <= 1e-6f) return -1200;
    float db = 20.0f * std::log10(v);
    if (db < -120.0f) db = -120.0f;
    if (db > 6.0f)    db = 6.0f;
    return static_cast<int16_t>(std::lround(db * 10.0f));
}

inline int32_t float_to_i24(float x) noexcept {
    if (x > 0.99999988f) x = 0.99999988f;
    if (x < -1.0f)       x = -1.0f;
    return static_cast<int32_t>(std::lrintf(x * 8388607.0f));
}

inline int32_t clamp_i24_val(int64_t x) noexcept {
    if (x >  8388607LL) return  8388607;
    if (x < -8388608LL) return -8388608;
    return static_cast<int32_t>(x);
}

inline float i24_to_float(int32_t x) noexcept {
    return static_cast<float>(x) * (1.0f / 8388608.0f);
}

inline void pack_i24_le(uint8_t *dst, int32_t s) noexcept {
    uint32_t u = static_cast<uint32_t>(s);
    dst[0] = static_cast<uint8_t>(u & 0xFFU);
    dst[1] = static_cast<uint8_t>((u >> 8) & 0xFFU);
    dst[2] = static_cast<uint8_t>((u >> 16) & 0xFFU);
}

inline uint64_t fnv1a_i32(const int32_t *p, size_t n) noexcept {
    uint64_t x = 1469598103934665603ULL;
    for (size_t k = 0; k < n; ++k) {
        x ^= static_cast<uint32_t>(p[k]);
        x *= 0x100000001B3ULL;
    }
    return x;
}

inline bool hex_to_bytes32(const char *hex, uint8_t out[32]) noexcept {
    for (int i = 0; i < 32; ++i) {
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int hi = nib(hex[i * 2]);
        int lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

/* Query physical interface & MAC address for an IPv4 route destination (honest SMPTE 2022-7 check) */
bool resolve_egress_nic_mac(uint32_t dst_ip_be, char *iface_out, size_t iface_cap, char *mac_out, size_t mac_cap) noexcept {
    if (iface_cap > 0) iface_out[0] = '\0';
    if (mac_cap > 0)   mac_out[0]   = '\0';
    if (dst_ip_be == 0U) return false;

    int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    struct sockaddr_in dst{};
    dst.sin_family      = AF_INET;
    dst.sin_addr.s_addr = dst_ip_be;
    dst.sin_port        = htons(CHRONO_PORT_SPLIT_TX_A);
    struct sockaddr_in local{};
    socklen_t llen = sizeof(local);
    bool got_local = (::connect(s, reinterpret_cast<const struct sockaddr *>(&dst), sizeof(dst)) == 0) &&
                     (::getsockname(s, reinterpret_cast<struct sockaddr *>(&local), &llen) == 0);
    ::close(s);
    if (!got_local) return false;

    struct ifaddrs *ifa_head = nullptr;
    if (::getifaddrs(&ifa_head) != 0) return false;
    bool matched = false;
    for (auto *ifa = ifa_head; ifa != nullptr; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        const auto *sin = reinterpret_cast<const struct sockaddr_in *>(ifa->ifa_addr);
        if (sin->sin_addr.s_addr == local.sin_addr.s_addr) {
            std::snprintf(iface_out, iface_cap, "%s", ifa->ifa_name);
            char mpath[128];
            std::snprintf(mpath, sizeof(mpath), "/sys/class/net/%s/address", ifa->ifa_name);
            if (FILE *mf = std::fopen(mpath, "r")) {
                if (std::fgets(mac_out, static_cast<int>(mac_cap), mf)) {
                    mac_out[strcspn(mac_out, "\r\n")] = '\0';
                }
                std::fclose(mf);
            }
            matched = true;
            break;
        }
    }
    ::freeifaddrs(ifa_head);
    return matched;
}

/* Simple 2nd-order float64 ZDF HPF for TAP_POST_CLEAN (0 latency) */
struct CleanHpf {
    daw::dsp::ZdfSvf svf;
    float cur_hz = 0.0f;
    void prepare(double fs, float hz) {
        if (hz <= 10.0f) {
            cur_hz = 0.0f;
            svf.set_identity();
            return;
        }
        cur_hz = hz;
        const double g = std::tan(3.14159265358979323846 * static_cast<double>(hz) / fs);
        const double k = 1.4142135623730950488;
        svf.a1 = 1.0 / (1.0 + g * (g + k));
        svf.a2 = g * svf.a1;
        svf.a3 = g * svf.a2;
        svf.m0 = 1.0;
        svf.m1 = -k;
        svf.m2 = -1.0;
    }
    inline void process(float *x, uint32_t n) {
        if (cur_hz <= 10.0f) return;
        for (uint32_t i = 0; i < n; ++i) {
            x[i] = static_cast<float>(svf.tick(static_cast<double>(x[i])));
        }
    }
};

/* Per-channel Stage MixRack State (Zero Algorithmic Lookahead!) */
struct StageChannel {
    int16_t  preamp_db_x10      = 0;
    int16_t  ref_preamp_db_x10  = 0;
    uint8_t  polarity           = 0;
    uint8_t  phantom_48v        = 0;
    uint8_t  pad_on             = 0;
    uint8_t  tap_mode           = CHRONO_TAP_PRE_DSP;
    uint8_t  hot_spare_target_b = 0;
    uint32_t hot_spare_xfade    = 0;

    bool                  dehum_on   = false;
    bool                  dehum_60hz = false;
    float                 hpf_hz     = 0.0f;
    CleanHpf              clean_hpf;
    daw::dsp::AdaptiveDeHum dehum;

    daw::dsp::BroadcastEqParams eq_params;
    daw::dsp::BroadcastEq       eq;
    bool                        gate_on        = false;
    float                       gate_thresh_db = -45.0f;
    daw::dsp::DeBleedGate       gate;
    daw::dsp::CompParams        comp_params;
    daw::dsp::VcaOptoCompressor comp;

    int16_t fader_db_x10      = 0;
    uint8_t muted             = 0;
    float   pan_l             = 0.70710678f;
    float   pan_r             = 0.70710678f;
    uint8_t automix_group     = 0;
    float   automix_weight_db = 0.0f;

    float   peak_in           = 0.0f;
    float   rms_in            = 0.0f;
    float   peak_split        = 0.0f;
    uint8_t clip_latched      = 0;
};

/* Pre-allocated Sparse 512x512 RCU Matrix Route Entry & Plane (up to 4096 active routes, 0 RT alloc!) */
struct SparseMatrixEntry {
    uint16_t dst      = 0;   /* 0..63 Stage DSP, 64..255 Upper Out & Split, 256..511 Explicit Split TX 0..255 */
    uint16_t src      = 0;   /* 0..255 Local Stage/ALSA/Synth, 256..511 AoIP Return RX 0..255 */
    int16_t  gain_x10 = 0;   /* 0 = 0.0 dB bit-exact unity */
    float    gain_lin = 1.0f;
};

struct SparseMatrixPlane {
    uint32_t          count = 0;
    SparseMatrixEntry entries[CHRONO_MAX_SPARSE_ROUTES]{};
};

/* Lock-free SPSC Transfer Slots */
struct SplitTxBlock {
    uint64_t sample_seq;
    uint64_t capture_pts_ns;
    int32_t  pcm_planar[kNumChannels * kBlockSamples];
};

struct PflInBlock {
    uint64_t sample_seq;
    uint8_t  src_type;
    uint8_t  profile;
    uint16_t src_idx;
    int32_t  l[kBlockSamples];
    int32_t  r[kBlockSamples];
    int32_t  aux_l[kAuxBuses][kBlockSamples];
    int32_t  aux_r[kAuxBuses][kBlockSamples];
};

struct IemSubSlot {
    bool               active        = false;
    uint8_t            frame_samples = 24U;
    uint8_t            profile       = 2U;
    struct sockaddr_in dst{};
    uint64_t           last_seen_ns  = 0;
    uint32_t           seq           = 0;
    uint16_t           prev_len      = 0;
    uint8_t            prev_payload[512]{};
};

struct RecBlock {
    uint64_t sample_seq;
    uint8_t  packed_i24[kRecBlockBytes];
};

struct ClnkDiscoveredPeer {
    bool     valid    = false;
    uint8_t  rx_mode  = 0U;
    uint32_t ip_be    = 0;
    uint16_t rx_port  = CHRONO_PORT_SPLIT_TX_A;
    uint64_t seen_ns  = 0;
    char     name[32]{};
};

class ChronoAudiod {
public:
    bool init() {
        if (!attach_shm()) return false;

        /* Warm up static 4x True-Peak Kaiser-Sinc table & prepare EBU R128 meters BEFORE mlockall! */
        (void)daw::dsp::true_peak_4x_table();
        r128_pa_.prepare(kSampleRate);
        r128_cue_.prepare(kSampleRate);

        /* Pre-compute canonical 200-frame StudioHarmonicMix reference table (256 ch x 48 samples) for CLNK v2 verify_ok=1 */
        ref_loop_.resize(kRefLoopFrames);
        ref_hash_.resize(kRefLoopFrames);
        for (uint32_t f = 0; f < kRefLoopFrames; ++f) {
            ref_loop_[f] = ulac::test::generate_signal(ulac::test::SignalType::StudioHarmonicMix,
                                                       kNumChannels, kBlockSamples, 24U, f);
            ref_hash_[f] = fnv1a_i32(ref_loop_[f].data(), ref_loop_[f].size());
        }

        /* Pre-allocate ALL DSP & transport buffers BEFORE mlockall() so rt_alloc_count == 0 */
        cfx_runner_ = std::make_unique<chrono::cfx::CfxStageRunner>(kSampleRate);
        channels_ = std::make_unique<StageChannel[]>(kNumChannels);
        for (uint32_t c = 0; c < kNumChannels; ++c) {
            auto &ch = channels_[c];
            ch.clean_hpf.prepare(kSampleRate, 0.0f);
            ch.dehum.prepare(kSampleRate);
            ch.eq.prepare(kSampleRate);
            ch.gate.prepare(kSampleRate);
            ch.comp.prepare(kSampleRate);
            std::snprintf(audio_state_.channel_name[c], sizeof(audio_state_.channel_name[c]), "CH %03u", c + 1U);
            audio_state_.stage_preamp_db_x10[c]     = 0;
            audio_state_.ref_preamp_db_x10[c]       = 0;
            audio_state_.studio_trim_comp_db_x10[c] = 0;
            audio_state_.stage_fader_db_x10[c]      = 0;
            audio_state_.tap_mode[c]                = CHRONO_TAP_PRE_DSP;
            audio_state_.peak_dbfs_x10[c]           = -1200;
            audio_state_.rms_dbfs_x10[c]            = -1200;
            audio_state_.split_peak_dbfs_x10[c]     = -1200;
            audio_state_.adc_clip_alert[c]          = 0;
        }
        audio_state_.stage_pa_peak_x10[0] = -1200;
        audio_state_.quick_air_active     = 0U;
        audio_state_.quick_air_source     = 1U;
        audio_state_.quick_air_channels   = 64U;
        std::snprintf(audio_state_.quick_air_label, sizeof(audio_state_.quick_air_label), "Очікування пуску");
        audio_state_.stage_pa_peak_x10[1] = -1200;
        audio_state_.stage_pa_rms_x10[0]  = -1200;
        audio_state_.stage_pa_rms_x10[1]  = -1200;
        audio_state_.cue_bus_peak_x10[0]  = -1200;
        audio_state_.cue_bus_peak_x10[1]  = -1200;
        audio_state_.lufs_m_x10           = -1200;
        audio_state_.lufs_s_x10           = -1200;
        audio_state_.lufs_i_x10           = -1200;
        audio_state_.true_peak_dbtp_x10   = -1200;
        for (uint32_t b = 0; b < kAuxBuses; ++b) {
            aux_master_x10_[b] = 0;
            audio_state_.aux_master_gain_x10[b] = 0;
            for (uint32_t s = 0; s < kAuxQuickStems; ++s) {
                aux_send_x10_[b][s] = (s < 8U) ? -60 : -900;
                audio_state_.aux_send_gain_x10[b][s] = aux_send_x10_[b][s];
            }
            iem_bus_dsp_[b].init(kSampleRate);
            auto &bd = audio_state_.iem_bus_dsp[b];
            bd.eq_on          = 1;
            bd.comp_on        = 1;
            bd.reverb_on      = 0;
            bd.limiter_on     = 1;
            bd.low_db_x10     = 0;
            bd.mid_db_x10     = 0;
            bd.high_db_x10    = 0;
            bd.comp_thresh_x10= -140;
            bd.reverb_mix_pct = 15;
            bd.width_pct      = 100;
            bd.ceiling_db_x10 = -10;
            iem_width_pct_[b].store(100, std::memory_order_relaxed);
            sync_iem_bus_dsp_to_engine(b);
        }
        automixer_.prepare(kSampleRate);
        for (auto &g : automix_groups_) g.reset();

        /* Pre-allocate lock-free transfer rings, planar matrices & 30s RAM Pre-Roll */
        split_ring_.resize(kSplitRingSlots);
        pfl_in_ring_.resize(kPflInSlots);
        rec_ring_.resize(kRecRingSlots);
        preroll_ring_.resize(static_cast<size_t>(kPreRollBlocks) * kRecBlockBytes);
        std::memset(preroll_ring_.data(), 0, preroll_ring_.size());
        local_in_planar_.assign(kNumChannels * kBlockSamples, 0);
        upper_out_planar_.assign(kNumChannels * kBlockSamples, 0);
        rx_pop_scratch_.assign(kNumChannels * kBlockSamples, 0);
        rx_dac_out_[0].assign(kNumChannels * kBlockSamples, 0);
        rx_dac_out_[1].assign(kNumChannels * kBlockSamples, 0);

        /* Initialize 512x512 Non-Blocking Sparse RCU Matrix (0..255 Local -> 0..255 Out & 256..511 Split TX) */
        for (uint32_t d = 0; d < CHRONO_MATRIX_DIM; ++d) {
            const uint16_t def_src = static_cast<uint16_t>(d < kNumChannels ? d : (d - kNumChannels));
            matrix_src_[d]      = def_src;
            matrix_prev_src_[d] = def_src;
            matrix_gain_x10_[d] = 0;
            matrix_xfade_[d]    = 0;
        }
        extra_xp_count_ = 0;
        rebuild_sparse_matrix_rcu();

        ::mkdir("/etc/chrono/scenes", 0755);

        /* Load / bootstrap Tandem HMAC-SHA256-64 shared session key (/etc/chrono/tandem.json) */
        load_or_init_tandem_security();

        /* Crash-Safe RF64 Auto-Salvage on startup */
        {
            auto salv = chrono::audio::salvage_unclosed_rf64("/var/rec");
            if (salv.salvaged_files > 0U && bus_) {
                push_audit_event(CHRONO_EVT_WARN, "RF64_CRASH_SALVAGED",
                                 "Salvaged %u unclosed RF64 file(s): %s (%llu frames)",
                                 salv.salvaged_files, salv.last_file,
                                 static_cast<unsigned long long>(salv.salvaged_frames));
            }
        }

        /* Restore persistent non-volatile show if present & SHA-256 verified */
        chrono::audio::SceneSnapshot boot_show{};
        if (chrono::audio::load_snapshot_verified("/etc/chrono/active_show.chrshow", boot_show)) {
            apply_snapshot_immediate(boot_show, false);
            audio_state_.show_restored_on_boot = 1;
        }
        /* Restore persistent Studio Split destination (NEVER auto-enable test/pilot tones on boot!) */
        test_source_mode_.store(0U, std::memory_order_relaxed);
        audio_state_.test_source_mode = 0U;
        if (FILE *sf = std::fopen("/etc/chrono/split_dest.conf", "r")) {
            char ipbuf[64]{};
            unsigned pt = kDefaultSplitPort, en = 0U, tm = 0U;
            if (std::fscanf(sf, "%63s %u %u %u", ipbuf, &pt, &en, &tm) >= 3 && en != 0U) {
                (void)tm;
                struct in_addr ina{};
                if (::inet_pton(AF_INET, ipbuf, &ina) == 1 && ina.s_addr != 0U) {
                    split_dest_ip_be_.store(ina.s_addr, std::memory_order_relaxed);
                    split_dest_port_.store(static_cast<uint16_t>(pt), std::memory_order_relaxed);
                    split_tx_enabled_.store(true, std::memory_order_release);
                    std::snprintf(audio_state_.split_dest_ip, sizeof(audio_state_.split_dest_ip),
                                  "%.*s", static_cast<int>(sizeof(audio_state_.split_dest_ip) - 1U), ipbuf);
                    audio_state_.split_dest_port  = static_cast<uint16_t>(pt);
                    audio_state_.split_tx_enabled = 1;
                    audio_state_.hub_state        = CHRONO_HUB_LOCKED_STREAMING;
                }
            }
            std::fclose(sf);
        }

        struct utsname uts{};
        if (::uname(&uts) == 0 && uts.nodename[0] != '\0') {
            std::snprintf(hostname_, sizeof(hostname_), "%.*s",
                          static_cast<int>(sizeof(hostname_) - 1U), uts.nodename);
        } else {
            std::snprintf(hostname_, sizeof(hostname_), "chrono-os");
        }

        audio_state_.scenes_saved_mask      = chrono::audio::scan_saved_scenes_mask();
        audio_state_.matrix_active_routes   = CHRONO_MATRIX_DIM;
        audio_state_.iem_frame_samples      = 24U;
        audio_state_.iem_twin_tail_enabled  = 1;
        audio_state_.smpte_path_b_port      = CHRONO_PORT_SPLIT_TX_B;
        audio_state_.aoip_tx_pacing_us      = kTxMicroBurstUs;
        audio_state_.cspl2_enabled          = 1U;
        audio_state_.rf64_low_space_limit_mib = rf64_low_space_mib_.load(std::memory_order_relaxed);

        /* Pre-compute phase increments for test/pilot oscillators (0 std::sin in RT!) */
        for (uint32_t c = 0; c < kNumChannels; ++c) {
            double hz = 220.0 + static_cast<double>(c % 32U) * 55.0;
            double w  = 2.0 * 3.14159265358979323846 * hz / static_cast<double>(kSampleRate);
            osc_cos_[c] = std::cos(w);
            osc_sin_[c] = std::sin(w);
            osc_re_[c]  = 1.0;
            osc_im_[c]  = 0.0;
        }
        double w50 = 2.0 * 3.14159265358979323846 * 50.0 / static_cast<double>(kSampleRate);
        hum_cos_ = std::cos(w50);
        hum_sin_ = std::sin(w50);
        double w1k = 2.0 * 3.14159265358979323846 * 1000.0 / static_cast<double>(kSampleRate);
        tone1k_cos_ = std::cos(w1k);
        tone1k_sin_ = std::sin(w1k);

        /* Open Primary Direct ALSA Kernel MMAP HAL (0 LGPL) */
        int master_card = 0;
        if (alsa_.open_auto(kSampleRate, kBlockSamples, 64U)) {
            master_card = alsa_.info().card_index;
            audio_state_.alsa_clock_mode = 1;
            std::snprintf(audio_state_.alsa_card_name, sizeof(audio_state_.alsa_card_name),
                          "%s (%s)", alsa_.info().card_name.c_str(), alsa_.info().dev_path.c_str());
        } else {
            audio_state_.alsa_clock_mode = 0;
            std::snprintf(audio_state_.alsa_card_name, sizeof(audio_state_.alsa_card_name), "CLOCK_MONOTONIC");
        }
        hotplug_.init_pool(audio_state_.alsa_card_name, "PCI:card0:ALC897",
                           alsa_.is_open() ? alsa_.info().channels : 2U, master_card);
        audio_state_.rawmidi_ready  = chrono::audio::AudioHotplugManager::check_rawmidi_ready() ? 1 : 0;
        audio_state_.usb_irq_pinned = (::access("/run/chrono_usb_irq_pinned", F_OK) == 0) ? 1 : 0;
        hotplug_.publish_to_state(audio_state_);

        mt_rt_planar_.assign(kNumChannels * kBlockSamples, 0);
        mt_player_.init();
        mt_player_.publish_telemetry(audio_state_);

        /* Configure ULAC-256 v3 Packetizer + RAID-6 (34,32) + UDP Engine on port 50210 */
        ulac_config_t ucfg{};
        ucfg.num_channels  = kNumChannels;
        ucfg.frame_size    = kBlockSamples;
        ucfg.bit_depth     = 24U;
        ucfg.tile_size     = 16U;
        ucfg.qmode         = ULAC_QMODE_PROFILE;
        ucfg.profile       = ULAC_PROFILE_L0;
        ucfg.noise_shaping = ULAC_NS_NONE;
        ucfg.num_threads   = 1U;
        split_pktz_.configure(ucfg, kSplitStreamId,
                              ulac::transport::fec_media_bytes_for(ulac::transport::kChronoStdUdpBytes));
        split_fec_.reset();

        ulac::net::UdpEngineConfig ncfg{};
        ncfg.local_port       = kDefaultSplitPort;
        ncfg.dscp             = 46U;
        ncfg.socket_buf_bytes = 8 * 1024 * 1024;
        ncfg.enable_dual_path = false;
        udp_tx_.open(ncfg);

        ulac::net::UdpEngineConfig ncfg_b{};
        ncfg_b.local_port       = CHRONO_PORT_SPLIT_TX_B;
        ncfg_b.dscp             = 46U;
        ncfg_b.socket_buf_bytes = 4 * 1024 * 1024;
        udp_tx_b_.open(ncfg_b);

        ulac::net::UdpEngineConfig rxcfg_a{};
        rxcfg_a.local_port       = CHRONO_PORT_RETURN_RX_A;
        rxcfg_a.dscp             = 46U;
        rxcfg_a.socket_buf_bytes = 8 * 1024 * 1024;
        udp_rx_a_.open(rxcfg_a);

        ulac::net::UdpEngineConfig rxcfg_b{};
        rxcfg_b.local_port       = CHRONO_PORT_RETURN_RX_B;
        rxcfg_b.dscp             = 46U;
        rxcfg_b.socket_buf_bytes = 4 * 1024 * 1024;
        udp_rx_b_.open(rxcfg_b);

        /* Pre-allocate canonical libulac256 v1.9.0-unified AoIP Return RX chain (0 RT alloc!) */
        rx_matrix_.configure(kNumChannels, kBlockSamples, 24U, true, false, true, 16U, 512U,
                             ulac::transport::kFecStdSymStride, kSampleRate);
        const uint32_t target_delay = 4U * kBlockSamples; /* 4.0 ms LOCKED GbE target */
        rx_playout_.configure(kNumChannels, kBlockSamples, 24U, ULAC_BUFFER_LOCKED,
                              target_delay, 2U * kBlockSamples, 20U * kBlockSamples,
                              /*clock_sync_disabled=*/true, 2048U, kSampleRate);
        audio_state_.aoip_rx_asrc_bypass = 1U;
        rx_dedup_.reset();

        /* Open CLNK v2 Discovery UDP :50300 + LVSP Discovery :5028 sockets */
        clnk_disc_fd_ = open_nonblock_udp(CHRONO_PORT_CLNK_DISC, true);
        lvsp_disc_fd_ = open_nonblock_udp(CHRONO_PORT_LVSP_DISC, true);
        iem_fd_       = open_nonblock_udp(CHRONO_PORT_ULAC_IEM, false, true);
        manifest_fd_  = open_nonblock_udp(CHRONO_PORT_MANIFEST, false, false);

        /* Start Sovereign ChronoIEM CMON2 v2.3.0 Server (UDP :50220 Audio / :50221 Ctrl, 0.50 ms Twin-Tail) */
        cmon2_srv_.set_codec(CMON2_CODEC_PCM16);
        cmon2_srv_.set_twin_tail_enabled(true);
        cmon2_srv_.set_xor_fec_enabled(false);
        (void)cmon2_srv_.start_network(CMON2_PORT_AUDIO_DEFAULT, CMON2_PORT_CTRL_DEFAULT);

        tx_session_id_ = static_cast<uint32_t>((mono_ns() ^ 0x5A17C3E9ULL) & 0x7FFFFFFFULL);
        if (tx_session_id_ == 0U) tx_session_id_ = 1U;

        audio_state_.audiod_online           = 1;
        audio_state_.hub_state               = split_tx_enabled_.load() ? CHRONO_HUB_LOCKED_STREAMING : CHRONO_HUB_STANDBY;
        audio_state_.rec_state               = CHRONO_REC_PREROLL_ARMED;
        audio_state_.active_audio_ch         = kNumChannels;
        audio_state_.dsp_active_ch           = kStageDspCh;
        audio_state_.sample_rate             = kSampleRate;
        audio_state_.block_samples           = kBlockSamples;
        audio_state_.stage_lookahead_samples = 0;
        audio_state_.rt_alloc_count          = 0;
        audio_state_.split_dest_port         = split_dest_port_.load();
        sys_profile_                         = chrono::profile::load_system_profile("/etc/chrono/system_profile.json");
        rec_preroll_req_sec_.store(sys_profile_.rf64_preroll_sec, std::memory_order_relaxed);
        hotplug_.set_policy(static_cast<ChronoHotplugPolicy>(sys_profile_.default_auto_air_policy));
        audio_state_.rf64_preroll_sec        = sys_profile_.rf64_preroll_sec;
        audio_state_.rf64_channels           = kRecChannels;
        audio_state_.pfl_src_type            = CHRONO_PFL_SRC_STAGE_PA;
        audio_state_.pfl_profile             = ULAC_PROFILE_L2;
        audio_state_.pfl_src_idx             = 0;
        std::snprintf(audio_state_.tie_line_msg, sizeof(audio_state_.tie_line_msg),
                      "ChronoOS v" CHRONO_VERSION_FULL " Unified AoIP 512x512 Hub Ready (0 ms lookahead)");

        /* Initialize 256-Voice ECC RAM Multi-Sampler/Synth & RawMIDI + LAN MIDI2 Hub BEFORE mlockall! */
        midi_synth_.init_preallocated();
        (void)midi_io_.init(static_cast<uint32_t>((mono_ns() ^ 0x43484D31ULL) & 0xFFFFFFFFULL));
        midi_io_.set_hmac_security(tandem_key_, hmac_required_.load(std::memory_order_relaxed));
        audio_state_.rawmidi_ready = 1U;
        midi_io_.export_telemetry(audio_state_);
        midi_synth_.export_telemetry(audio_state_);

        refresh_rec_free_space();
        chrono_audio_write(bus_, audio_state_);

        /* Lock current & future RAM pages into 64 GiB ECC DRAM */
        (void)::mlockall(MCL_CURRENT | MCL_FUTURE);
        return true;
    }

    void run() {
        for (uint32_t w = 0; w < kDspWorkers; ++w) {
            dsp_threads_[w] = std::thread(&ChronoAudiod::dsp_worker_loop, this, w);
        }
        std::thread rt9_th(&ChronoAudiod::rt_core9_loop, this);
        std::thread tx_th(&ChronoAudiod::aoip_tx_loop, this);
        std::thread pfl_th(&ChronoAudiod::pfl_encode_loop, this);
        std::thread rec_th(&ChronoAudiod::rf64_disk_loop, this);
        std::thread midi_th(&ChronoAudiod::midi_io_loop, this);

        /* Run Master 1.000 ms Audio Clock Loop on Core 4 (SCHED_FIFO 92) */
        master_rt_loop();

        g_stop.store(true, std::memory_order_release);
        const uint32_t stop_ep = dsp_epoch_.fetch_add(1U, std::memory_order_release) + 1U;
        for (uint32_t w = 0; w < kDspWorkers; ++w) {
            dsp_bells_[w].epoch.store(stop_ep, std::memory_order_release);
            futex_wake_all(dsp_bells_[w].epoch);
        }
        futex_wake_all(dsp_done_flag_);
        split_notify_.fetch_add(1U, std::memory_order_release);
        futex_wake_all(split_notify_);
        pfl_notify_.fetch_add(1U, std::memory_order_release);
        futex_wake_all(pfl_notify_);
        rec_notify_.fetch_add(1U, std::memory_order_release);
        futex_wake_all(rec_notify_);

        for (uint32_t w = 0; w < kDspWorkers; ++w) {
            if (dsp_threads_[w].joinable()) dsp_threads_[w].join();
        }
        if (rt9_th.joinable())  rt9_th.join();
        if (tx_th.joinable())   tx_th.join();
        if (pfl_th.joinable())  pfl_th.join();
        if (rec_th.joinable())  rec_th.join();
        if (midi_th.joinable()) midi_th.join();
        midi_io_.close_all();
        hotplug_.close_all();
        mt_player_.shutdown();

        audio_state_.audiod_online = 0;
        audio_state_.hub_state     = CHRONO_HUB_OFFLINE;
        chrono_audio_write(bus_, audio_state_);
        cmon2_srv_.stop_network();
        if (manifest_fd_ >= 0)  ::close(manifest_fd_);
        if (iem_fd_ >= 0)       ::close(iem_fd_);
        if (clnk_disc_fd_ >= 0) ::close(clnk_disc_fd_);
        if (lvsp_disc_fd_ >= 0) ::close(lvsp_disc_fd_);
        alsa_.close();
        udp_tx_.close();
        udp_tx_b_.close();
        udp_rx_a_.close();
        udp_rx_b_.close();
    }

private:
    static int open_nonblock_udp(uint16_t port, bool allow_bcast, bool dscp_ef = false) noexcept {
        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        int one = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (allow_bcast) {
            (void)::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
        }
        if (dscp_ef) {
            int tos = 46 << 2;
            (void)::setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
        }
        struct sockaddr_in b{};
        b.sin_family      = AF_INET;
        b.sin_addr.s_addr = htonl(INADDR_ANY);
        b.sin_port        = htons(port);
        if (::bind(fd, reinterpret_cast<const struct sockaddr *>(&b), sizeof(b)) != 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    }

    void push_audit_event(uint8_t level, const char *tag, const char *fmt, ...) noexcept
        __attribute__((format(printf, 4, 5))) {
        if (!bus_) return;
        uint64_t seq = bus_->evt_write_seq.fetch_add(1ULL, std::memory_order_acq_rel) + 1ULL;
        ChronoEventEntry &e = bus_->evt_ring[(seq - 1ULL) & (CHRONO_EVT_RING_CAPACITY - 1U)];
        e.timestamp_unix_ms = static_cast<uint64_t>(std::time(nullptr)) * 1000ULL;
        e.level             = level;
        std::snprintf(e.tag, sizeof(e.tag), "%s", tag);
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(e.message, sizeof(e.message), fmt, ap);
        va_end(ap);
        e.seq.store(seq, std::memory_order_release);
    }

    void load_or_init_tandem_security() noexcept {
        bool got_key = false;
        bool req_hmac = true;
        if (FILE *tf = std::fopen("/etc/chrono/tandem.json", "r")) {
            char buf[512]{};
            size_t nr = std::fread(buf, 1, sizeof(buf) - 1U, tf);
            std::fclose(tf);
            if (nr > 0) {
                if (const char *hp = std::strstr(buf, "\"hmac_required\":")) {
                    hp += 16;
                    while (*hp == ' ') ++hp;
                    req_hmac = (*hp == '1' || *hp == 't');
                }
                if (const char *kp = std::strstr(buf, "\"key_hex\":\"")) {
                    kp += 11;
                    if (std::strlen(kp) >= 64U && hex_to_bytes32(kp, tandem_key_)) {
                        got_key = true;
                    }
                }
            }
        }
        if (!got_key) {
            /* Derive deterministic bootstrap key from /etc/chrono/rbac_hmac.key (or fallback seed) */
            char rbuf[128]{"CHRONO_TANDEM_DEFAULT_BOOTSTRAP_SEED_V140"};
            if (FILE *rf = std::fopen("/etc/chrono/rbac_hmac.key", "r")) {
                (void)std::fgets(rbuf, sizeof(rbuf), rf);
                std::fclose(rf);
            }
            chrono::tandem::detail::Sha256Mini h;
            const char *dom = "CHRONO_TANDEM_CSPL2_KEY|";
            h.update(reinterpret_cast<const uint8_t *>(dom), std::strlen(dom));
            h.update(reinterpret_cast<const uint8_t *>(rbuf), std::strlen(rbuf));
            h.finish(tandem_key_);
        }
        hmac_required_.store(req_hmac, std::memory_order_release);
        audio_state_.auth_hmac_required = req_hmac ? 1U : 0U;
        cspl2_replay_.reset();
        ciem2_replay_.reset();
        midi_io_.set_hmac_security(tandem_key_, req_hmac);
    }

    bool attach_shm() {
        for (int attempt = 0; attempt < 50; ++attempt) {
            int fd = ::shm_open(CHRONO_SHM_PATH, O_RDWR, 0660);
            if (fd >= 0) {
                struct stat st{};
                if (::fstat(fd, &st) == 0 && static_cast<size_t>(st.st_size) >= sizeof(ChronoSharedBus)) {
                    void *p = ::mmap(nullptr, sizeof(ChronoSharedBus), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                    ::close(fd);
                    if (p != MAP_FAILED) {
                        bus_ = static_cast<ChronoSharedBus *>(p);
                        if (bus_->magic == CHRONO_SHM_MAGIC && bus_->version == CHRONO_SHM_VERSION) {
                            return true;
                        }
                        ::munmap(p, sizeof(ChronoSharedBus));
                        bus_ = nullptr;
                    }
                } else {
                    ::close(fd);
                }
            }
            struct timespec ts{0, 50000000L};
            ::nanosleep(&ts, nullptr);
        }
        int fd = ::shm_open(CHRONO_SHM_PATH, O_CREAT | O_RDWR, 0660);
        if (fd < 0) return false;
        if (::ftruncate(fd, static_cast<off_t>(sizeof(ChronoSharedBus))) != 0) { ::close(fd); return false; }
        void *p = ::mmap(nullptr, sizeof(ChronoSharedBus), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        if (p == MAP_FAILED) return false;
        bus_ = new (p) ChronoSharedBus{};
        bus_->magic           = CHRONO_SHM_MAGIC;
        bus_->version         = CHRONO_SHM_VERSION;
        bus_->total_bytes     = static_cast<uint32_t>(sizeof(ChronoSharedBus));
        bus_->created_mono_ns = mono_ns();
        bus_->cmd_capacity    = CHRONO_CMD_RING_CAPACITY;
        bus_->evt_capacity    = CHRONO_EVT_RING_CAPACITY;
        for (uint32_t i = 0; i < CHRONO_CMD_RING_CAPACITY; ++i) {
            bus_->cmd_ring[i].seq.store(i, std::memory_order_relaxed);
        }
        return true;
    }

    /* Rebuild pre-allocated Sparse Active Route Table (up to 4096 active crosspoints, RCU swap, 0 heap alloc!) */
    void rebuild_sparse_matrix_rcu() noexcept {
        const uint32_t next_idx = 1U - active_matrix_plane_.load(std::memory_order_relaxed);
        SparseMatrixPlane &pl   = sparse_planes_[next_idx];
        uint32_t cnt = 0;

        /* 1. Include non-identity primary routes across all 512 destinations (0..511) */
        for (uint32_t dst = 0; dst < CHRONO_MATRIX_DIM && cnt < CHRONO_MAX_SPARSE_ROUTES; ++dst) {
            const uint16_t src   = matrix_src_[dst];
            const int16_t  g_x10 = matrix_gain_x10_[dst];
            const bool is_identity = (dst < kNumChannels && src == dst && g_x10 == 0) ||
                                     (dst >= kNumChannels && src == (dst - kNumChannels) && g_x10 == 0);
            if (!is_identity) {
                auto &e    = pl.entries[cnt++];
                e.dst      = static_cast<uint16_t>(dst);
                e.src      = src;
                e.gain_x10 = g_x10;
                e.gain_lin = (g_x10 == 0) ? 1.0f : db_to_lin(static_cast<float>(g_x10) * 0.1f);
            }
        }
        /* 2. Include additional multi-crosspoint summing routes (CHRONO_CMD_SET_MATRIX_XP) */
        for (uint32_t k = 0; k < extra_xp_count_ && cnt < CHRONO_MAX_SPARSE_ROUTES; ++k) {
            pl.entries[cnt++] = extra_xps_[k];
        }
        pl.count = cnt;
        active_matrix_plane_.store(next_idx, std::memory_order_release);
        audio_state_.matrix_active_routes = CHRONO_MATRIX_DIM + extra_xp_count_;
        audio_state_.matrix_rcu_gen++;
    }

    void set_channel_48v_pad_phase(uint32_t ch, bool p48, bool pad, bool ph) noexcept {
        if (ch >= kNumChannels) return;
        channels_[ch].phantom_48v = p48 ? 1U : 0U;
        channels_[ch].pad_on      = pad ? 1U : 0U;
        channels_[ch].polarity    = ph  ? 1U : 0U;
        const uint32_t w = ch >> 6;
        const uint64_t b = 1ULL << (ch & 63U);
        if (p48) audio_state_.phantom_48v_mask[w] |= b; else audio_state_.phantom_48v_mask[w] &= ~b;
        if (pad) audio_state_.pad_on_mask[w]      |= b; else audio_state_.pad_on_mask[w]      &= ~b;
        if (ph)  audio_state_.phase_inv_mask[w]   |= b; else audio_state_.phase_inv_mask[w]   &= ~b;
        audio_state_.manifest_revision++;
        manifest_dirty_.store(true, std::memory_order_release);
        mark_show_dirty();
    }

    void process_commands() {
        ChronoCommandSlot cmd{};
        while (chrono_cmd_dequeue(bus_, cmd)) {
            switch (cmd.opcode) {
                case CHRONO_CMD_SET_STAGE_PREAMP: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        int16_t p = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -120, 600));
                        channels_[ch].preamp_db_x10 = p;
                        bool ph = (cmd.param_u32[1] & 1U) != 0U;
                        channels_[ch].polarity = ph ? 1U : 0U;
                        const uint32_t w = ch >> 6;
                        const uint64_t b = 1ULL << (ch & 63U);
                        if (ph) audio_state_.phase_inv_mask[w] |= b; else audio_state_.phase_inv_mask[w] &= ~b;
                        audio_state_.stage_preamp_db_x10[ch]     = p;
                        audio_state_.studio_trim_comp_db_x10[ch] = static_cast<int16_t>(-(p - channels_[ch].ref_preamp_db_x10));
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                        mark_show_dirty();
                    }
                    break;
                }
                case CHRONO_CMD_SET_CHANNEL_48V_PAD: {
                    set_channel_48v_pad_phase(cmd.param_u32[0],
                                              cmd.param_u32[1] != 0U,
                                              cmd.param_u32[2] != 0U,
                                              cmd.param_u32[3] != 0U);
                    break;
                }
                case CHRONO_CMD_SET_SPLIT_TAP: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        uint8_t tm = (cmd.param_u32[1] == CHRONO_TAP_POST_CLEAN) ? CHRONO_TAP_POST_CLEAN : CHRONO_TAP_PRE_DSP;
                        channels_[ch].tap_mode = tm;
                        audio_state_.tap_mode[ch] = tm;
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                        mark_show_dirty();
                    }
                    break;
                }
                case CHRONO_CMD_SET_STAGE_FADER: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        int16_t f = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -900, 120));
                        channels_[ch].fader_db_x10 = f;
                        channels_[ch].muted        = static_cast<uint8_t>(cmd.param_u32[1] & 1U);
                        audio_state_.stage_fader_db_x10[ch] = f;
                        audio_state_.stage_muted[ch]        = channels_[ch].muted;
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                        mark_show_dirty();
                    }
                    break;
                }
                case CHRONO_CMD_SET_EQ_BAND: {
                    uint32_t ch   = cmd.param_u32[0];
                    uint32_t band = cmd.param_u32[1];
                    if (ch < kStageDspCh && band < daw::dsp::kEqBands) {
                        auto &bp = channels_[ch].eq_params.bands[band];
                        bp.freq_hz.store(std::clamp<float>(static_cast<float>(cmd.param_u32[2]), 20.0f, 20000.0f), std::memory_order_relaxed);
                        bp.type.store(static_cast<uint8_t>(cmd.param_u32[3] & 0xFFU), std::memory_order_relaxed);
                        bp.on.store(((cmd.param_u32[3] >> 8) & 1U) != 0U, std::memory_order_relaxed);
                        bp.gain_db.store(std::clamp<float>(static_cast<float>(cmd.param_i32[0]) * 0.1f, -30.0f, 30.0f), std::memory_order_relaxed);
                        float q = std::clamp<float>(static_cast<float>(cmd.param_i32[1]) * 0.01f, 0.1f, 24.0f);
                        bp.q.store(q, std::memory_order_relaxed);
                        mark_show_dirty();
                    }
                    break;
                }
                case CHRONO_CMD_SET_COMP: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kStageDspCh) {
                        auto &cp = channels_[ch].comp_params;
                        cp.on.store(cmd.param_u32[1] != 0U, std::memory_order_relaxed);
                        cp.mode.store(static_cast<uint8_t>(cmd.param_u32[2] & 1U), std::memory_order_relaxed);
                        cp.thresh_db.store(std::clamp<float>(static_cast<float>(cmd.param_i32[0]) * 0.1f, -60.0f, 0.0f), std::memory_order_relaxed);
                        cp.ratio.store(std::clamp<float>(static_cast<float>(cmd.param_i32[1]) * 0.1f, 1.0f, 20.0f), std::memory_order_relaxed);
                    }
                    break;
                }
                case CHRONO_CMD_SET_DEHUM_HPF: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        channels_[ch].dehum_on   = (cmd.param_u32[1] != 0U);
                        channels_[ch].dehum_60hz = (cmd.param_u32[2] != 0U);
                        float hz = std::clamp<float>(static_cast<float>(cmd.param_u32[3]), 0.0f, 400.0f);
                        channels_[ch].hpf_hz = hz;
                        channels_[ch].clean_hpf.prepare(kSampleRate, hz);
                    }
                    break;
                }
                case CHRONO_CMD_KILL_FEEDBACK: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kStageDspCh) {
                        float hz = (cmd.param_u32[1] >= 80U && cmd.param_u32[1] <= 16000U)
                                       ? static_cast<float>(cmd.param_u32[1]) : 1000.0f;
                        for (uint32_t s = 0; s < daw::dsp::kFbNotches; ++s) {
                            if (!channels_[ch].eq_params.fb_notches[s].active.load(std::memory_order_relaxed) || s == 3U) {
                                channels_[ch].eq_params.fb_notches[s].active.store(true, std::memory_order_relaxed);
                                channels_[ch].eq_params.fb_notches[s].freq_hz.store(hz, std::memory_order_relaxed);
                                channels_[ch].eq_params.fb_notches[s].gain_db.store(-24.0f, std::memory_order_relaxed);
                                channels_[ch].eq_params.fb_notches[s].q.store(18.0f, std::memory_order_relaxed);
                                audio_state_.feedback_notch_hz[ch][s] = static_cast<uint16_t>(hz);
                                audio_state_.manifest_revision++;
                                manifest_dirty_.store(true, std::memory_order_release);
                                break;
                            }
                        }
                    }
                    break;
                }
                case CHRONO_CMD_SET_HOT_SPARE: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        channels_[ch].hot_spare_target_b = static_cast<uint8_t>(cmd.param_u32[1] & 1U);
                        audio_state_.hot_spare_active_b[ch] = channels_[ch].hot_spare_target_b;
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                    }
                    break;
                }
                case CHRONO_CMD_SET_AUX_MASTER: {
                    uint32_t bus = cmd.param_u32[0];
                    if (bus >= 1U && bus <= kAuxBuses) {
                        int16_t g = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -900, 120));
                        aux_master_x10_[bus - 1U] = g;
                        audio_state_.aux_master_gain_x10[bus - 1U] = g;
                        mark_show_dirty();
                    }
                    break;
                }
                case CHRONO_CMD_SET_AUX_SEND: {
                    uint32_t bus = cmd.param_u32[0];
                    uint32_t ch  = cmd.param_u32[1];
                    if (bus >= 1U && bus <= kAuxBuses && ch < kAuxQuickStems) {
                        int16_t g = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -900, 120));
                        aux_send_x10_[bus - 1U][ch] = g;
                        audio_state_.aux_send_gain_x10[bus - 1U][ch] = g;
                        mark_show_dirty();
                    }
                    break;
                }
                case CHRONO_CMD_SET_PFL_CHANNEL: {
                    pfl_src_type_.store(CHRONO_PFL_SRC_CHANNEL, std::memory_order_relaxed);
                    pfl_src_idx_.store(static_cast<uint16_t>(cmd.param_u32[0] % kNumChannels), std::memory_order_relaxed);
                    break;
                }
                case CHRONO_CMD_SET_PFL_CONFIG: {
                    pfl_src_type_.store(static_cast<uint8_t>(std::min<uint32_t>(cmd.param_u32[0], 3U)), std::memory_order_relaxed);
                    pfl_src_idx_.store(static_cast<uint16_t>(cmd.param_u32[1] % kNumChannels), std::memory_order_relaxed);
                    pfl_profile_.store(static_cast<uint8_t>(std::min<uint32_t>(cmd.param_u32[2], 3U)), std::memory_order_relaxed);
                    break;
                }
                case CHRONO_CMD_SET_SPLIT_DEST: {
                    const bool en = (cmd.param_u32[2] != 0U);
                    split_manual_pin_.store(en, std::memory_order_relaxed);
                    split_dest_ip_be_.store(cmd.param_u32[0], std::memory_order_relaxed);
                    uint16_t port = (cmd.param_u32[1] > 0U && cmd.param_u32[1] <= 65535U)
                                        ? static_cast<uint16_t>(cmd.param_u32[1]) : kDefaultSplitPort;
                    split_dest_port_.store(port, std::memory_order_relaxed);
                    split_tx_enabled_.store(en, std::memory_order_release);
                    struct in_addr ina{};
                    ina.s_addr = cmd.param_u32[0];
                    char ipbuf[INET_ADDRSTRLEN]{};
                    ::inet_ntop(AF_INET, &ina, ipbuf, sizeof(ipbuf));
                    std::snprintf(audio_state_.split_dest_ip, sizeof(audio_state_.split_dest_ip),
                                  "%.*s", static_cast<int>(sizeof(audio_state_.split_dest_ip) - 1U), ipbuf);
                    audio_state_.split_dest_port  = port;
                    audio_state_.split_tx_enabled = en ? 1U : 0U;
                    audio_state_.hub_state        = en ? CHRONO_HUB_LOCKED_STREAMING : CHRONO_HUB_STANDBY;
                    split_dest_dirty_.store(true, std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_REC_TRANSPORT: {
                    uint32_t st = cmd.param_u32[0];
                    if (cmd.param_u32[1] >= 1U && cmd.param_u32[1] <= kPreRollMaxSec) {
                        rec_preroll_req_sec_.store(cmd.param_u32[1], std::memory_order_relaxed);
                    }
                    rec_cmd_state_.store(st, std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_SET_REC_LOW_MIB: {
                    uint32_t lim = std::clamp<uint32_t>(cmd.param_u32[0], 32U, 1048576U);
                    rf64_low_space_mib_.store(lim, std::memory_order_release);
                    audio_state_.rf64_low_space_limit_mib = lim;
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_SET_TEST_SOURCE: {
                    test_source_mode_.store(cmd.param_u32[0], std::memory_order_relaxed);
                    uint32_t act = (cmd.param_u32[1] >= 1U && cmd.param_u32[1] <= kNumChannels)
                                       ? cmd.param_u32[1] : kNumChannels;
                    test_active_ch_.store(act, std::memory_order_relaxed);
                    audio_state_.test_source_mode = cmd.param_u32[0];
                    audio_state_.active_audio_ch  = static_cast<uint16_t>(act);
                    /* Bump CLNK session_id so CrossLink peer re-syncs verify_ok cleanly */
                    tx_session_id_.fetch_add(1U, std::memory_order_relaxed);
                    break;
                }
                case CHRONO_CMD_RESET_R128: {
                    r128_reset_gen_.fetch_add(1U, std::memory_order_relaxed);
                    break;
                }
                case CHRONO_CMD_SET_TIE_LINE: {
                    uint32_t dir = cmd.param_u32[0];
                    uint8_t  act = (cmd.param_u32[1] != 0U) ? 1U : 0U;
                    if (dir == 1U)      audio_state_.tie_line_studio_ptt = act;
                    else if (dir == 2U) audio_state_.tie_line_stage_ptt  = act;
                    else { audio_state_.tie_line_studio_ptt = 0; audio_state_.tie_line_stage_ptt = 0; }
                    bool dim = (audio_state_.tie_line_studio_ptt || audio_state_.tie_line_stage_ptt);
                    audio_state_.cue_dim_active = dim ? 1 : 0;
                    audio_state_.cue_dim_db_x10 = dim ? -200 : 0;
                    audio_state_.manifest_revision++;
                    manifest_dirty_.store(true, std::memory_order_release);
                    break;
                }
                case CHRONO_CMD_SET_MATRIX_ROUTE: {
                    uint32_t dst = cmd.param_u32[0];
                    uint32_t src = cmd.param_u32[1];
                    if (dst < CHRONO_MATRIX_DIM && src < CHRONO_MATRIX_DIM) {
                        int16_t gx10 = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -900, 120));
                        if (matrix_src_[dst] != static_cast<uint16_t>(src) || matrix_gain_x10_[dst] != gx10) {
                            matrix_prev_src_[dst] = matrix_src_[dst];
                            matrix_src_[dst]      = static_cast<uint16_t>(src);
                            matrix_gain_x10_[dst] = gx10;
                            matrix_xfade_[dst]    = (dst < kStageDspCh) ? 240U : 0U; /* 5 ms on FOH DSP, immediate bit-exact on digital split/upper */
                            rebuild_sparse_matrix_rcu();
                            mark_show_dirty();
                        }
                    }
                    break;
                }
                case CHRONO_CMD_SET_MATRIX_XP: {
                    uint32_t src = cmd.param_u32[0];
                    uint32_t dst = cmd.param_u32[1];
                    bool     en  = (cmd.param_u32[2] != 0U);
                    int16_t  gx10= static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -900, 120));
                    if (src < CHRONO_MATRIX_DIM && dst < CHRONO_MATRIX_DIM) {
                        /* Remove existing extra entry for (src, dst) if present */
                        for (uint32_t i = 0; i < extra_xp_count_; ++i) {
                            if (extra_xps_[i].src == src && extra_xps_[i].dst == dst) {
                                extra_xps_[i] = extra_xps_[--extra_xp_count_];
                                break;
                            }
                        }
                        if (en && extra_xp_count_ < 2048U) {
                            auto &e    = extra_xps_[extra_xp_count_++];
                            e.dst      = static_cast<uint16_t>(dst);
                            e.src      = static_cast<uint16_t>(src);
                            e.gain_x10 = gx10;
                            e.gain_lin = (gx10 == 0) ? 1.0f : db_to_lin(static_cast<float>(gx10) * 0.1f);
                        }
                        rebuild_sparse_matrix_rcu();
                    }
                    break;
                }
                case CHRONO_CMD_SET_DUAL_PATH: {
                    /* Offload getifaddrs/socket physical NIC verification to Core 10 via pending atomic */
                    pending_dp_enable_.store(cmd.param_u32[0] != 0U ? 1U : 0U, std::memory_order_relaxed);
                    pending_dp_ip_be_.store(cmd.param_u32[1], std::memory_order_relaxed);
                    uint16_t pb = (cmd.param_u32[2] >= 1024U && cmd.param_u32[2] <= 65535U)
                                      ? static_cast<uint16_t>(cmd.param_u32[2]) : CHRONO_PORT_SPLIT_TX_B;
                    pending_dp_port_.store(pb, std::memory_order_relaxed);
                    smpte_drop_mask_.store(static_cast<uint8_t>(cmd.param_u32[3] & 3U), std::memory_order_release);
                    audio_state_.smpte_drop_mask = static_cast<uint8_t>(cmd.param_u32[3] & 3U);
                    pending_dp_check_.store(true, std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_SET_TANDEM_SECURITY: {
                    pending_security_reload_.store(true, std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_ALSA_HOTPLUG_CTL: {
                    pending_alsa_op_.store(static_cast<int32_t>(cmd.param_u32[0]), std::memory_order_relaxed);
                    pending_alsa_card_.store(static_cast<int32_t>(cmd.param_u32[1]), std::memory_order_relaxed);
                    pending_alsa_ch_.store(std::clamp<uint32_t>(cmd.param_u32[2] ? cmd.param_u32[2] : 16U, 1U, 64U), std::memory_order_relaxed);
                    pending_alsa_req_.store(true, std::memory_order_release);
                    break;
                }
                case CHRONO_CMD_SET_AOIP_RX_CFG: {
                    const bool byp = (cmd.param_u32[0] != 0U);
                    aoip_rx_asrc_bypass_req_.store(byp, std::memory_order_release);
                    allow_single_nic_2022_7_.store(cmd.param_u32[2] != 0U, std::memory_order_release);
                    audio_state_.aoip_rx_asrc_bypass = byp ? 1U : 0U;
                    break;
                }
                case CHRONO_CMD_MT_LOAD: {
                    mt_player_.request_load_from_req_file(
                        static_cast<uint8_t>(std::min<uint32_t>(cmd.param_u32[0], 2U)),
                        static_cast<uint8_t>(cmd.param_u32[1] ? 1U : 0U),
                        static_cast<uint16_t>(std::min<uint32_t>(cmd.param_u32[2], 255U)),
                        static_cast<uint8_t>(cmd.param_u32[3] ? 1U : 0U));
                    break;
                }
                case CHRONO_CMD_MT_TRANSPORT: {
                    mt_player_.handle_transport_rt(
                        cmd.param_u32[0], cmd.param_u32[1], cmd.param_u32[2],
                        cmd.param_u32[3], cmd.param_i32[0]);
                    break;
                }
                case CHRONO_CMD_MT_JOB: {
                    mt_player_.request_ingest_job(
                        cmd.param_u32[0], cmd.param_u32[1], cmd.param_u32[2], cmd.param_u32[3]);
                    break;
                }
                case CHRONO_CMD_SET_RECALL_SAFE: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        uint8_t sf = (cmd.param_u32[1] != 0U) ? 1U : 0U;
                        recall_safe_[ch] = sf;
                        audio_state_.recall_safe[ch] = sf;
                        mark_show_dirty();
                    }
                    break;
                }
                case CHRONO_CMD_SCENE_SAVE: {
                    uint32_t slot = cmd.param_u32[0];
                    if (slot < CHRONO_MAX_SCENES) {
                        capture_snapshot(pending_scene_save_, slot);
                        pending_scene_save_slot_.store(static_cast<int32_t>(slot), std::memory_order_release);
                        rec_notify_.fetch_add(1U, std::memory_order_release);
                        futex_wake_all(rec_notify_);
                    }
                    break;
                }
                case CHRONO_CMD_SCENE_RECALL: {
                    uint32_t slot = cmd.param_u32[0];
                    uint32_t ms   = std::min<uint32_t>(cmd.param_u32[1], 5000U);
                    if (slot < CHRONO_MAX_SCENES) {
                        pending_scene_recall_ms_.store(ms, std::memory_order_relaxed);
                        pending_scene_recall_slot_.store(static_cast<int32_t>(slot), std::memory_order_release);
                        rec_notify_.fetch_add(1U, std::memory_order_release);
                        futex_wake_all(rec_notify_);
                    }
                    break;
                }
                case CHRONO_CMD_SAVE_SHOW_NOW: {
                    capture_snapshot(pending_show_save_, 0xFFU);
                    show_save_now_.store(true, std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_SET_HOTPLUG_POLICY: {
                    uint32_t pol = std::min<uint32_t>(cmd.param_u32[0], 2U);
                    hotplug_.set_policy(static_cast<ChronoHotplugPolicy>(pol));
                    hotplug_.publish_to_state(audio_state_);
                mt_player_.publish_telemetry(audio_state_);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_APPROVE_AUDIO_DEV: {
                    uint32_t slot = cmd.param_u32[0];
                    uint16_t sch  = static_cast<uint16_t>(cmd.param_u32[1] & 0xFFFFU);
                    if (hotplug_.approve_device(slot, sch)) {
                        hotplug_.publish_to_state(audio_state_);
                mt_player_.publish_telemetry(audio_state_);
                        rec_notify_.fetch_add(1U, std::memory_order_release);
                        futex_wake_all(rec_notify_);
                    }
                    break;
                }
                case CHRONO_CMD_SIM_HOTPLUG_DEV: {
                    uint32_t plug = cmd.param_u32[0];
                    uint32_t ch   = std::clamp<uint32_t>(cmd.param_u32[1], 1U, 64U);
                    uint32_t seed = cmd.param_u32[2];
                    double   ppm  = static_cast<double>(cmd.param_i32[0]) * 0.1;
                    char uid[40], nm[40];
                    std::snprintf(uid, sizeof(uid), "USB:1234:%04X:SIM%02u", 0xA000U + (seed & 0xFFU), seed & 0xFFU);
                    std::snprintf(nm, sizeof(nm), "Virtual UAC2 %uch (#%u)", ch, seed & 0xFFU);
                    if (plug) {
                        (void)hotplug_.plug_device(uid, nm, static_cast<uint8_t>(ch), true, true, ppm);
                    } else {
                        uint32_t tslot = (seed >= 1U && seed < CHRONO_MAX_HW_AUDIO_DEVS) ? seed : 1U;
                        (void)hotplug_.unplug_device(tslot);
                    }
                    hotplug_.publish_to_state(audio_state_);
                mt_player_.publish_telemetry(audio_state_);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_MIDI_PANIC: {
                    midi_synth_.panic_all_voices();
                    chrono::audio::RtMidiEvent pev{};
                    pev.mono_ns  = mono_ns();
                    pev.is_panic = 1U;
                    (void)midi_io_.push_from_rt(pev);
                    break;
                }
                case CHRONO_CMD_MIDI_SET_INST: {
                    uint8_t slot   = static_cast<uint8_t>(cmd.param_u32[0] & 0x0FU);
                    uint8_t eng    = static_cast<uint8_t>(cmd.param_u32[1] & 0xFFU);
                    uint8_t preset = static_cast<uint8_t>((cmd.param_u32[1] >> 8) & 0xFFU);
                    uint16_t chm   = static_cast<uint16_t>(cmd.param_u32[2] & 0xFFFFU);
                    uint8_t sport  = static_cast<uint8_t>((cmd.param_u32[2] >> 16) & 0xFFU);
                    uint8_t stem   = static_cast<uint8_t>(cmd.param_u32[3] & 0x1FU);
                    int16_t gdb    = static_cast<int16_t>(cmd.param_i32[0]);
                    int8_t  tr     = static_cast<int8_t>(cmd.param_i32[1]);
                    uint8_t klo    = static_cast<uint8_t>(cmd.param_i32[2] & 0x7FU);
                    uint8_t khi    = static_cast<uint8_t>((cmd.param_i32[2] >> 8) & 0x7FU);
                    if (khi == 0U && klo == 0U) khi = 127U;
                    midi_synth_.configure_instrument(slot, eng, preset, chm, sport, stem, gdb, tr, klo, khi);
                    break;
                }
                case CHRONO_CMD_MIDI_LEARN: {
                    midi_synth_.set_midi_learn(
                        static_cast<uint8_t>(cmd.param_u32[0]),
                        static_cast<uint8_t>(cmd.param_u32[1]),
                        static_cast<uint16_t>(cmd.param_u32[2]),
                        cmd.param_u32[3]);
                    break;
                }
                case CHRONO_CMD_MIDI_CLICK: {
                    midi_synth_.set_click(
                        cmd.param_u32[0] != 0U,
                        static_cast<uint16_t>(cmd.param_u32[1] ? cmd.param_u32[1] : 1200U),
                        static_cast<uint8_t>(cmd.param_u32[2] & 31U),
                        static_cast<int16_t>(cmd.param_i32[0]));
                    break;
                }
                case CHRONO_CMD_LAN_MIDI_CFG: {
                    midi_io_.set_lan_config(
                        cmd.param_u32[0] != 0U,
                        static_cast<uint16_t>(cmd.param_u32[1] ? cmd.param_u32[1] : 0xFFFFU),
                        cmd.param_u32[2] != 0U,
                        static_cast<uint8_t>(cmd.param_u32[3] & 0xFFU));
                    break;
                }
                case CHRONO_CMD_LAN_MIDI_PEER: {
                    (void)midi_io_.add_or_remove_static_peer(
                        cmd.param_u32[0] != 0U,
                        cmd.param_u32[1],
                        static_cast<uint16_t>(cmd.param_u32[2] & 0xFFFFU),
                        static_cast<uint16_t>(cmd.param_u32[3] & 0xFFFFU),
                        static_cast<uint8_t>((cmd.param_u32[3] >> 16) & 0xFFU));
                    break;
                }
                case CHRONO_CMD_USB_OUT_PATCH: {
                    midi_synth_.set_usb_out_patch(
                        static_cast<uint8_t>(cmd.param_u32[0] & 63U),
                        static_cast<uint8_t>(cmd.param_u32[1] & 0xFFU),
                        static_cast<uint16_t>(cmd.param_u32[2] & 0xFFFFU),
                        static_cast<uint8_t>(cmd.param_u32[3] & 1U));
                    break;
                }
                case CHRONO_CMD_MIDI_INJECT_RAW: {
                    chrono::audio::RtMidiEvent iev{};
                    iev.mono_ns    = mono_ns() + static_cast<uint64_t>(cmd.param_u32[2]);
                    iev.port_index = static_cast<uint8_t>(cmd.param_u32[0] & 0x0FU);
                    iev.status     = static_cast<uint8_t>(cmd.param_u32[1] & 0xFFU);
                    iev.data1      = static_cast<uint8_t>((cmd.param_u32[1] >> 8) & 0xFFU);
                    iev.data2      = static_cast<uint8_t>((cmd.param_u32[1] >> 16) & 0xFFU);
                    iev.reserved   = static_cast<uint16_t>((cmd.param_u32[1] >> 24) & 0xFFU);
                    iev.is_panic   = 3U;
                    (void)midi_io_.push_from_rt(iev);
                    break;
                }
                case CHRONO_CMD_MIDI_SIM_UNPLUG: {
                    chrono::audio::RtMidiEvent uev{};
                    uev.mono_ns    = mono_ns();
                    uev.port_index = static_cast<uint8_t>(cmd.param_u32[0] & 0x0FU);
                    uev.is_panic   = 2U;
                    (void)midi_io_.push_from_rt(uev);
                    break;
                }
                case CHRONO_CMD_SFZ_RELOAD_BANK: {
                    pending_sfz_slot_.store(static_cast<int32_t>(cmd.param_u32[0] & 0x0FU), std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                    break;
                }
                case CHRONO_CMD_MIDI_USB_OUT_SIM: {
                    midi_synth_.set_usb_out_active_ch(static_cast<uint8_t>(cmd.param_u32[0]));
                    break;
                }
                case CHRONO_CMD_SET_IEM_BUS_DSP: {
                    const uint32_t bus1 = cmd.param_u32[0];
                    if (bus1 >= 1U && bus1 <= kAuxBuses) {
                        const uint32_t b = bus1 - 1U;
                        const uint32_t fl = cmd.param_u32[2];
                        auto &bd = audio_state_.iem_bus_dsp[b];
                        bd.eq_on          = static_cast<uint8_t>((fl & 1U) ? 1U : 0U);
                        bd.comp_on        = static_cast<uint8_t>((fl & 2U) ? 1U : 0U);
                        bd.reverb_on      = static_cast<uint8_t>((fl & 4U) ? 1U : 0U);
                        bd.limiter_on     = static_cast<uint8_t>((fl & 8U) ? 1U : 0U);
                        bd.reverb_mix_pct = static_cast<int16_t>(std::clamp<int32_t>(static_cast<int32_t>(cmd.param_u32[3] & 0xFFU), 0, 100));
                        bd.width_pct      = static_cast<int16_t>(std::clamp<int32_t>(static_cast<int32_t>((cmd.param_u32[3] >> 8) & 0xFFU), 0, 200));
                        bd.low_db_x10     = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -150, 150));
                        bd.mid_db_x10     = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[1], -150, 150));
                        bd.high_db_x10    = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[2], -150, 150));
                        bd.ceiling_db_x10 = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[3], -240, 0));
                        iem_width_pct_[b].store(bd.width_pct, std::memory_order_relaxed);
                        sync_iem_bus_dsp_to_engine(b);
                    }
                    break;
                }
                case CHRONO_CMD_SET_IEM_AUTH: {
                    /* PIN / token rotation handled by chrono_remoted control plane; sync CMON2 bus key if requested */
                    const uint32_t bus1 = cmd.param_u32[1];
                    if (cmd.param_u32[0] == 1U && bus1 >= 1U && bus1 <= kAuxBuses) {
                        uint8_t k16[16]{};
                        uint32_t pin = cmd.param_u32[2];
                        for (int i = 0; i < 16; ++i) k16[i] = static_cast<uint8_t>(tandem_key_[i] ^ ((pin >> ((i & 3) * 8)) & 0xFFU));
                        cmon2_srv_.set_bus_key(static_cast<uint8_t>(bus1 - 1U), k16);
                    }
                    break;
                }
                case CHRONO_CMD_CFX_CONTROL: {
                    const uint32_t op   = cmd.param_u32[0];
                    const uint32_t ch   = cmd.param_u32[1];
                    const uint32_t slot = cmd.param_u32[2];
                    if (cfx_runner_ && ch < CHRONO_CFX_STAGE_CHANNELS && slot < CHRONO_CFX_SLOTS_PER_CH) {
                        const uint32_t sid = ch * CHRONO_CFX_SLOTS_PER_CH + slot;
                        auto &st = audio_state_.cfx_slots[ch][slot];
                        if (op == 1U) { /* insert / clear */
                            const uint32_t cid = cmd.param_u32[3];
                            if (cid == 0U) {
                                cfx_runner_->unload_slot(sid);
                                st.capsule_id   = 0;
                                st.bypassed     = 0;
                                st.preset_index = 0;
                                for (int k = 0; k < 4; ++k) st.param_x1000[k] = 0;
                            } else if (cid <= 50U && cfx_runner_->load_slot(sid, cid - 1U)) {
                                st.capsule_id   = static_cast<uint16_t>(cid);
                                st.bypassed     = 0;
                                st.preset_index = 0;
                                for (uint32_t k = 0; k < 4U; ++k) {
                                    st.param_x1000[k] = static_cast<int32_t>(std::lround(cfx_runner_->get_param(sid, k) * 1000.0f));
                                }
                            }
                        } else if (op == 2U) { /* bypass */
                            const bool byp = (cmd.param_u32[3] != 0U) || (cmd.param_i32[0] != 0);
                            cfx_runner_->set_bypass(sid, byp);
                            st.bypassed = byp ? 1U : 0U;
                        } else if (op == 3U) { /* preset */
                            const uint8_t pr = static_cast<uint8_t>(cmd.param_u32[3] & 7U);
                            cfx_runner_->apply_preset(sid, pr);
                            st.preset_index = pr;
                            for (uint32_t k = 0; k < 4U; ++k) {
                                st.param_x1000[k] = static_cast<int32_t>(std::lround(cfx_runner_->get_param(sid, k) * 1000.0f));
                            }
                        } else if (op == 4U) { /* param */
                            const uint32_t pidx = cmd.param_u32[3] & 15U;
                            const int32_t vx = std::clamp<int32_t>(cmd.param_i32[0], 0, 1500);
                            cfx_runner_->set_param(sid, pidx, static_cast<float>(vx) * 0.001f);
                            if (pidx < 4U) st.param_x1000[pidx] = vx;
                        }
                    }
                    break;
                }
                case CHRONO_CMD_CLEAR_CLIP_ALERTS: {
                    const uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        channels_[ch].clip_latched     = 0;
                        audio_state_.adc_clip_alert[ch]= 0;
                    } else {
                        for (uint32_t c = 0; c < kNumChannels; ++c) {
                            channels_[c].clip_latched      = 0;
                            audio_state_.adc_clip_alert[c] = 0;
                        }
                        audio_state_.clip_alert_count = 0;
                    }
                    audio_state_.manifest_revision++;
                    manifest_dirty_.store(true, std::memory_order_release);
                    break;
                }
                case CHRONO_CMD_RESET_RT_JITTER: {
                    rt_jitter_reset_gen_.fetch_add(1U, std::memory_order_acq_rel);
                    if (bus_) {
                        const uint64_t tnow = mono_ns();
                        for (uint32_t c = 0; c < CHRONO_MAX_CORES; ++c) {
                            RtJitterTracker::clear_cell(bus_->rt_jitter[c], tnow);
                        }
                    }
                    reset_dsp_proc_max_.store(true, std::memory_order_release);
                    break;
                }
                case CHRONO_CMD_QUICK_AIR_CTL: {
                    const bool     qa_on   = (cmd.param_u32[0] != 0U);
                    const uint8_t  qa_src  = static_cast<uint8_t>(std::min<uint32_t>(cmd.param_u32[1], 3U));
                    const uint16_t qa_ch   = static_cast<uint16_t>(std::clamp<uint32_t>(cmd.param_u32[2] ? cmd.param_u32[2] : 64U, 1U, kNumChannels));
                    const uint8_t  qa_loop = (cmd.param_u32[3] != 0U) ? 1U : 0U;

                    if (qa_on) {
                        /* Ensure clean 1:1 split feed for 0..qa_ch-1 (zero manual 512x512 matrix patching needed!) */
                        test_source_mode_.store(0U, std::memory_order_relaxed);
                        audio_state_.test_source_mode = 0U;
                        test_active_ch_.store(kNumChannels, std::memory_order_relaxed);
                        split_tx_ch_.store(qa_ch, std::memory_order_release);
                        audio_state_.active_audio_ch       = qa_ch;
                        audio_state_.split_active_channels = qa_ch;

                        bool matrix_changed = false;
                        for (uint32_t d = 0; d < qa_ch; ++d) {
                            if (matrix_src_[d] != static_cast<uint16_t>(d) || matrix_gain_x10_[d] != 0) {
                                matrix_prev_src_[d] = matrix_src_[d];
                                matrix_src_[d]      = static_cast<uint16_t>(d);
                                matrix_gain_x10_[d] = 0;
                                matrix_changed      = true;
                            }
                            const uint32_t tx_d = kNumChannels + d;
                            if (matrix_src_[tx_d] != static_cast<uint16_t>(d) || matrix_gain_x10_[tx_d] != 0) {
                                matrix_prev_src_[tx_d] = matrix_src_[tx_d];
                                matrix_src_[tx_d]      = static_cast<uint16_t>(d);
                                matrix_gain_x10_[tx_d] = 0;
                                matrix_changed         = true;
                            }
                        }
                        if (matrix_changed) rebuild_sparse_matrix_rcu();

                        if (qa_src == 0U) {
                            /* Physical Console / ALSA Audio Interface live inputs */
                            mt_player_.handle_transport_rt(0U, 0U, 0U, 0U, 0);
                            mt_player_.handle_transport_rt(6U, chrono::mt::MT_MODE_OFF, 0U, 2U, 0);
                            std::snprintf(audio_state_.quick_air_label, sizeof(audio_state_.quick_air_label),
                                          "Пульт ALSA • %u кан.", static_cast<unsigned>(qa_ch));
                        } else if (qa_src == 1U || qa_src == 3U) {
                            /* Instant Built-in Musical Ensemble (1) or Phase-Continuous Sine Triad (3) (0 disk wait, rt_alloc == 0) */
                            mt_player_.request_builtin_ensemble(qa_ch, chrono::mt::MT_MODE_VIRTUAL_SOUNDCHECK, qa_loop, /*auto_play=*/true, /*sine_triad=*/(qa_src == 3U));
                            std::snprintf(audio_state_.quick_air_label, sizeof(audio_state_.quick_air_label),
                                          qa_src == 3U ? "Тріада 440/550/660 • %u кан." : "Мультитрек • %u кан.",
                                          static_cast<unsigned>(qa_ch));
                        } else {
                            /* Uploaded WAV/RF64 Session or Vault Concert */
                            mt_player_.request_load_from_req_file(chrono::mt::MT_MODE_VIRTUAL_SOUNDCHECK, 1U, 0U, qa_loop, /*auto_play=*/true);
                            std::snprintf(audio_state_.quick_air_label, sizeof(audio_state_.quick_air_label),
                                          "Сесія мультитреку • %u кан.", static_cast<unsigned>(qa_ch));
                        }

                        quick_air_active_.store(true, std::memory_order_release);
                        quick_air_source_.store(qa_src, std::memory_order_relaxed);
                        quick_air_channels_.store(qa_ch, std::memory_order_relaxed);
                        audio_state_.quick_air_active   = 1U;
                        audio_state_.quick_air_source   = qa_src;
                        audio_state_.quick_air_channels = qa_ch;
                        split_tx_enabled_.store(true, std::memory_order_release);
                        audio_state_.split_tx_enabled   = 1U;
                        audio_state_.hub_state          = CHRONO_HUB_LOCKED_STREAMING;
                        tx_session_id_.fetch_add(1U, std::memory_order_acq_rel);
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                    } else {
                        quick_air_active_.store(false, std::memory_order_release);
                        audio_state_.quick_air_active = 0U;
                        std::snprintf(audio_state_.quick_air_label, sizeof(audio_state_.quick_air_label), "Очікування пуску");
                        mt_player_.handle_transport_rt(2U, 0U, 0U, 0U, 0); /* Smooth clickless pause */
                        if (!split_manual_pin_.load(std::memory_order_relaxed)) {
                            split_tx_enabled_.store(false, std::memory_order_release);
                            audio_state_.split_tx_enabled = 0U;
                            audio_state_.hub_state        = CHRONO_HUB_STANDBY;
                        }
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }

    void sync_iem_bus_dsp_to_engine(uint32_t b) noexcept {
        if (b >= kAuxBuses) return;
        const auto &bd = audio_state_.iem_bus_dsp[b];
        Cmon2PersonalDspPayload p{};
        p.hpf_hz        = 30.0f;
        p.eq_freq_hz[0] = 110.0f;
        p.eq_freq_hz[1] = 850.0f;
        p.eq_freq_hz[2] = 2800.0f;
        p.eq_freq_hz[3] = 9000.0f;
        p.eq_q[0]       = 0.75f;
        p.eq_q[1]       = 1.00f;
        p.eq_q[2]       = 1.20f;
        p.eq_q[3]       = 0.80f;
        if (bd.eq_on) {
            p.eq_gain_db[0] = static_cast<float>(bd.low_db_x10) * 0.1f;
            p.eq_gain_db[1] = static_cast<float>(bd.mid_db_x10) * 0.1f;
            p.eq_gain_db[2] = static_cast<float>(bd.mid_db_x10) * 0.05f;
            p.eq_gain_db[3] = static_cast<float>(bd.high_db_x10) * 0.1f;
        }
        p.comp_thresh_db     = bd.comp_on ? (static_cast<float>(bd.comp_thresh_x10 ? bd.comp_thresh_x10 : -140) * 0.1f) : 0.0f;
        p.comp_ratio         = bd.comp_on ? 2.5f : 1.0f;
        p.comp_makeup_db     = 0.0f;
        p.room_mix           = bd.reverb_on ? std::clamp(static_cast<float>(bd.reverb_mix_pct) * 0.0035f, 0.0f, 0.35f) : 0.0f;
        p.room_size          = 0.45f;
        p.limiter_ceiling_db = bd.limiter_on ? std::clamp(static_cast<float>(bd.ceiling_db_x10) * 0.1f, -24.0f, -0.2f) : -0.1f;
        iem_bus_dsp_[b].set_config(p);
        cmon2_srv_.set_personal_dsp(static_cast<uint8_t>(b), p);
    }

    /* Core 9 Isolated Hard-RT Clock Sentinel & 1.000 ms Hardware Wakeup Jitter Monitor (SCHED_FIFO 92) */
    void rt_core9_loop() {
        const int core_id = chrono::profile::pick_core(sys_profile_.cores_rt_audio, 5U, 9);
        pin_thread(core_id, SCHED_FIFO, 92);
        RtJitterTracker jit{};
        uint32_t seen_jreset = rt_jitter_reset_gen_.load(std::memory_order_acquire);
        struct timespec next{};
        ::clock_gettime(CLOCK_MONOTONIC, &next);
        uint64_t ticks = 0;

        while (!g_stop.load(std::memory_order_acquire) && !g_shutdown_req.load(std::memory_order_acquire)) {
            add_ns(next, 1000000ULL);
            while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr) == EINTR) {
                if (g_stop.load(std::memory_order_relaxed) || g_shutdown_req.load(std::memory_order_relaxed)) break;
            }
            if (g_stop.load(std::memory_order_acquire) || g_shutdown_req.load(std::memory_order_acquire)) break;
            const uint64_t tw = mono_ns();
            const uint32_t cur_jr = rt_jitter_reset_gen_.load(std::memory_order_acquire);
            if (cur_jr != seen_jreset) {
                seen_jreset = cur_jr;
                jit.reset();
            }
            const uint64_t target = static_cast<uint64_t>(next.tv_sec) * 1000000000ULL + static_cast<uint64_t>(next.tv_nsec);
            if (tw > target + 2000000ULL) {
                ::clock_gettime(CLOCK_MONOTONIC, &next);
            }
            const uint32_t delta = (tw > target) ? static_cast<uint32_t>(std::min<uint64_t>(tw - target, 2000000ULL)) : 0U;
            jit.record_ns(delta);
            if (bus_ && ((++ticks & 15ULL) == 0ULL) && core_id >= 0 && core_id < CHRONO_MAX_CORES) {
                jit.publish(bus_->rt_jitter[core_id], tw);
            }
        }
    }

    /* Core 5..8 Parallel Zero-Latency Stage DSP Workers (16 channels per core, 0 lookahead, 0 RT alloc!) */
    void dsp_worker_loop(uint32_t worker_id) {
        const int core_id = chrono::profile::pick_core(sys_profile_.cores_rt_audio, 1U + worker_id, static_cast<int>(5U + worker_id));
        pin_thread(core_id, SCHED_FIFO, 92);
        const uint32_t ch_begin = worker_id * (kStageDspCh / kDspWorkers);
        const uint32_t ch_end   = ch_begin + (kStageDspCh / kDspWorkers);
        uint32_t seen_epoch = 0;
        RtJitterTracker jit{};
        uint32_t seen_jreset = rt_jitter_reset_gen_.load(std::memory_order_acquire);

        auto &bell = dsp_bells_[worker_id];
        while (!g_stop.load(std::memory_order_acquire)) {
            uint32_t ep = bell.epoch.load(std::memory_order_acquire);
            if (ep == seen_epoch) {
                futex_wait(bell.epoch, seen_epoch);
                continue;
            }
            seen_epoch = ep;
            if (g_stop.load(std::memory_order_acquire)) break;

            const uint64_t tw = mono_ns();
            const uint32_t cur_jr = rt_jitter_reset_gen_.load(std::memory_order_acquire);
            if (cur_jr != seen_jreset) {
                seen_jreset = cur_jr;
                jit.reset();
            }
            const uint64_t td = bell.dispatch_ns.load(std::memory_order_acquire);
            if (tw >= td && td > 0ULL) {
                jit.record_ns(static_cast<uint32_t>(std::min<uint64_t>(tw - td, 0xFFFFFFFFULL)));
                if (bus_ && ((ep & 15U) == 0U) && core_id >= 0 && core_id < CHRONO_MAX_CORES) {
                    jit.publish(bus_->rt_jitter[core_id], tw);
                }
            }

            g_in_rt_cycle = true;
            for (uint32_t c = ch_begin; c < ch_end; ++c) {
                auto &ch = channels_[c];
                float *buf = stage_work_[c];

                if (ch.tap_mode == CHRONO_TAP_PRE_DSP) {
                    if (ch.hpf_hz > 10.0f) ch.clean_hpf.process(buf, kBlockSamples);
                    if (ch.dehum_on)       ch.dehum.process(buf, kBlockSamples, ch.dehum_60hz, 6U);
                }
                ch.eq.process(ch.eq_params, buf, kBlockSamples);
                if (ch.gate_on) {
                    ch.gate.process(buf, kBlockSamples, ch.gate_thresh_db, -24.0f, 4.0f, 40.0f, 100.0f, 8000.0f);
                }
                if (ch.comp_params.on.load(std::memory_order_relaxed)) {
                    ch.comp.process_mono(
                        buf, kBlockSamples,
                        static_cast<daw::dsp::CompMode>(ch.comp_params.mode.load(std::memory_order_relaxed)),
                        static_cast<daw::dsp::CompScHpf>(ch.comp_params.sc_hpf.load(std::memory_order_relaxed)),
                        ch.comp_params.thresh_db.load(std::memory_order_relaxed),
                        ch.comp_params.ratio.load(std::memory_order_relaxed),
                        ch.comp_params.knee_db.load(std::memory_order_relaxed),
                        ch.comp_params.attack_ms.load(std::memory_order_relaxed),
                        ch.comp_params.release_ms.load(std::memory_order_relaxed),
                        ch.comp_params.makeup_db.load(std::memory_order_relaxed),
                        ch.comp_params.wet_pct.load(std::memory_order_relaxed)
                    );
                }
                /* 4-Slot Zero-Sample Stage ChronoFX Rack per Channel (50 Builtin Capsules, 0 RT alloc!) */
                if (cfx_runner_) {
                    CfxUnisonPreampState uni{};
                    uni.impedance_ohm     = ch.pad_on ? 2400.0f : 1200.0f;
                    uni.transformer_drive = 0.15f;
                    uni.preamp_gain_db    = static_cast<float>(ch.preamp_db_x10) * 0.1f;
                    uni.auto_gain_comp_db = 0.0f;
                    const float *in_p[1]  = { buf };
                    float *out_p[1]       = { buf };
                    for (uint32_t s = 0; s < CHRONO_CFX_SLOTS_PER_CH; ++s) {
                        const uint32_t sid = c * CHRONO_CFX_SLOTS_PER_CH + s;
                        if (cfx_runner_->is_slot_loaded(sid)) {
                            cfx_runner_->process_slot_rt(sid, in_p, out_p, 1U, kBlockSamples, &uni, nullptr, 0U, worker_id);
                        }
                    }
                }
            }
            g_in_rt_cycle = false;

            if (dsp_done_cnt_.fetch_add(1U, std::memory_order_acq_rel) + 1U == kDspWorkers) {
                dsp_done_flag_.store(ep, std::memory_order_release);
                futex_wake_all(dsp_done_flag_);
            }
        }
    }

    /* Core 4 Master 1.000 ms (48-sample) Hard-RT Engine Loop */
    void master_rt_loop() {
        pin_thread(4, SCHED_FIFO, 92);

        struct timespec next{};
        ::clock_gettime(CLOCK_MONOTONIC, &next);

        uint64_t sample_seq  = 0;
        uint64_t block_cnt   = 0;
        uint64_t proc_sum_ns = 0;
        uint32_t proc_cnt    = 0;
        uint32_t proc_max_us = 0;

        /* Calibrated -23.0 dBFS 1000 Hz stereo peak amplitude (EBU Tech 3341 Table 1):
         * Per ITU-R BS.1770-4 Section 2.2, a 997/1000 Hz stereo sine at -23.00 dBFS peak
         * (10^(-23.0 / 20) = 0.07079458f) yields exact -23.00 LUFS! */
        constexpr float kR128CalAmp23 = 0.07079458f;

        float *amx_ptrs[kStageDspCh];
        uint8_t amx_grp[kStageDspCh];
        float amx_wt[kStageDspCh];
        RtJitterTracker jit_core4{};
        uint32_t seen_jreset4    = rt_jitter_reset_gen_.load(std::memory_order_acquire);
        bool     fading_out      = false;
        bool     exit_after_fade = false;
        uint32_t fade_smp_done   = 0;
        constexpr uint32_t kFadeTotalSmp = 15U * kBlockSamples; /* 15.000 ms = 720 samples @ 48 kHz */

        while (!g_stop.load(std::memory_order_acquire)) {
            add_ns(next, 1000000ULL);
            while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr) == EINTR) {
                /* On SIGTERM/SIGINT, enter smooth 15 ms fade-out rather than abrupt cut */
                if (g_stop.load(std::memory_order_relaxed)) break;
            }
            if (g_stop.load(std::memory_order_acquire)) break;

            const uint64_t t_start = mono_ns();
            const uint32_t cur_jr4 = rt_jitter_reset_gen_.load(std::memory_order_acquire);
            if (cur_jr4 != seen_jreset4) {
                seen_jreset4 = cur_jr4;
                jit_core4.reset();
            }
            if (reset_dsp_proc_max_.exchange(false, std::memory_order_acq_rel)) {
                proc_max_us = 0U;
            }
            const uint64_t target_ns = static_cast<uint64_t>(next.tv_sec) * 1000000000ULL + static_cast<uint64_t>(next.tv_nsec);
            if (t_start > target_ns + 2000000ULL) {
                /* Resync periodic timer phase so a transient overrun never cascades into continuous non-sleeping catch-up */
                ::clock_gettime(CLOCK_MONOTONIC, &next);
            }
            const uint32_t wake_jit_ns = (t_start > target_ns)
                ? static_cast<uint32_t>(std::min<uint64_t>(t_start - target_ns, 2000000ULL)) : 0U;
            jit_core4.record_ns(wake_jit_ns);

            /* Trigger graceful 15 ms pop-free fade-out + CLNK v2 BYE + clean RF64/ds64 close on SIGTERM/SIGINT or SIGUSR1 */
            const bool want_sig_exit = g_shutdown_req.load(std::memory_order_acquire);
            const bool want_quiesce  = g_safe_quiesce.exchange(false, std::memory_order_acq_rel);
            if ((want_sig_exit && !exit_after_fade) || want_quiesce) {
                fading_out = true;
                if (want_sig_exit) exit_after_fade = true;
                if (rec_cmd_state_.load(std::memory_order_acquire) == CHRONO_REC_RECORDING) {
                    rec_cmd_state_.store(CHRONO_REC_STOPPED, std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                }
                pending_quiesce_marker_.store(true, std::memory_order_release);
                rec_notify_.fetch_add(1U, std::memory_order_release);
                futex_wake_all(rec_notify_);
            }
            g_in_rt_cycle = true;

            /* 1. Drain Lock-Free Commands & Advance Smooth Scene Morph (0 RT alloc!) */
            process_commands();
            if (loaded_scene_ready_.exchange(false, std::memory_order_acq_rel)) {
                uint32_t m_ms = loaded_scene_morph_ms_.load(std::memory_order_relaxed);
                if (m_ms == 0U) {
                    apply_snapshot_immediate(loaded_scene_buf_, true);
                    morph_active_ = false;
                } else {
                    capture_snapshot(morph_from_, audio_state_.active_scene_id);
                    morph_to_     = loaded_scene_buf_;
                    morph_total_  = m_ms;
                    morph_step_   = 0U;
                    morph_active_ = true;
                }
                audio_state_.active_scene_id = static_cast<uint8_t>(loaded_scene_buf_.scene_id & 63U);
            }
            if (morph_active_) {
                morph_step_++;
                float t = (morph_total_ > 0U) ? std::min(1.0f, static_cast<float>(morph_step_) / static_cast<float>(morph_total_)) : 1.0f;
                apply_snapshot_morph(morph_from_, morph_to_, t);
                audio_state_.morph_active = (morph_step_ < morph_total_) ? 1 : 0;
                audio_state_.morph_progress_permille = static_cast<uint16_t>(t * 1000.0f);
                if (morph_step_ >= morph_total_) {
                    morph_active_ = false;
                    mark_show_dirty();
                }
            }

            /* 1b. Read latest de-jittered 256-ch AoIP Return RX buffer published by Core 2 PlayoutBuffer */
            const uint32_t rx_plane = rx_dac_active_.load(std::memory_order_acquire);
            const int32_t *aoip_rx_pcm = rx_dac_out_[rx_plane].data();
            const bool has_rx_ret = (aoip_rx_frames_.load(std::memory_order_relaxed) > 0ULL);

            const uint32_t src_mode = test_source_mode_.load(std::memory_order_relaxed);
            const uint32_t act_ch   = test_active_ch_.load(std::memory_order_relaxed);
            const uint64_t frame_idx= sample_seq / kBlockSamples;
            const int32_t *ref_frame_ptr = (src_mode == 3U) ? ref_loop_[frame_idx % kRefLoopFrames].data() : nullptr;

            /* 2. Generate / Ingest 256 Local Channels + Shared Preamp +Pad + Hot-Spare A/B + Digital Split Tap */
            uint32_t sw = split_w_.load(std::memory_order_relaxed);
            SplitTxBlock &stx = split_ring_[sw & (kSplitRingSlots - 1U)];
            stx.sample_seq     = sample_seq;
            stx.capture_pts_ns = t_start;

            float hum_blk[kBlockSamples]{};
            float tone1k_blk[kBlockSamples]{};
            if (src_mode == 2U || src_mode == 4U || src_mode == 6U) {
                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    hum_blk[i]    = static_cast<float>(hum_re_) * 0.25f;
                    tone1k_blk[i] = static_cast<float>(tone1k_re_);
                    double nr = hum_re_ * hum_cos_ - hum_sin_ * hum_im_;
                    double ni = hum_re_ * hum_sin_ + hum_cos_ * hum_im_;
                    hum_re_ = nr; hum_im_ = ni;
                    double tr = tone1k_re_ * tone1k_cos_ - tone1k_sin_ * tone1k_im_;
                    double ti = tone1k_re_ * tone1k_sin_ + tone1k_cos_ * tone1k_im_;
                    tone1k_re_ = tr; tone1k_im_ = ti;
                }
            }

            for (uint32_t c = 0; c < kNumChannels; ++c) {
                auto &ch = channels_[c];
                int32_t *loc_dst = &local_in_planar_[c * kBlockSamples];
                float p_in = 0.0f, sq_in = 0.0f, p_sp = 0.0f;

                if (c >= act_ch) {
                    std::memset(loc_dst, 0, sizeof(int32_t) * kBlockSamples);
                    if (c < kStageDspCh) std::memset(stage_work_[c], 0, sizeof(float) * kBlockSamples);
                    ch.peak_in = 0.0f; ch.rms_in = 0.0f; ch.peak_split = 0.0f;
                    continue;
                }

                const int16_t eff_gain_x10 = static_cast<int16_t>(ch.preamp_db_x10 - (ch.pad_on ? 200 : 0));
                const bool unity_preamp = (eff_gain_x10 == 0 && ch.polarity == 0 && ch.hot_spare_target_b == 0 && ch.hot_spare_xfade == 0);
                const float pre_lin = (ch.polarity ? -1.0f : 1.0f) * db_to_lin(static_cast<float>(eff_gain_x10) * 0.1f);

                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    int32_t raw_a = 0;
                    if (src_mode == 1U) {
                        uint64_t idx = sample_seq + i;
                        int32_t tri = static_cast<int32_t>(((idx * (3U + (c & 31U)) + c * 97U) & 0xFFFFU) - 32768);
                        raw_a = tri * 64;
                    } else if (src_mode == 2U) {
                        float v = (c < 8U) ? ((tone1k_blk[i] * 0.25f) + hum_blk[i]) : 0.0f;
                        raw_a = float_to_i24(v);
                    } else if (src_mode == 3U) {
                        raw_a = ref_frame_ptr[c * kBlockSamples + i];
                    } else if (src_mode == 4U) {
                        /* EBU R128 Calibration: 1000 Hz stereo sine @ -23.00 LUFS on Ch 0/1 */
                        raw_a = (c < 2U) ? float_to_i24(tone1k_blk[i] * kR128CalAmp23) : 0;
                    } else if (src_mode == 5U) {
                        /* 12 kHz (fs/4) @ 45-deg phase 0.0 dBFS digital samples => +3.01 dBTP inter-sample True-Peak! */
                        const uint32_t ph4 = (sample_seq + i) & 3U;
                        raw_a = (c < 2U) ? ((ph4 < 2U) ? 8388607 : -8388607) : 0;
                    } else if (src_mode == 6U) {
                        /* 256-ch Tandem Preamp Calibration: 1000 Hz pure sine @ exact -20.00 dBFS RMS (peak = sqrt(2)*0.1 = 0.14142136f) */
                        raw_a = float_to_i24(tone1k_blk[i] * 0.14142136f);
                    } else if (src_mode == 7U) {
                        /* Explicit 16-ch Harmonic Pilot Oscillator (ONLY when explicitly requested via src_mode == 7!) */
                        if (c < 16U) {
                            double nr = osc_re_[c] * osc_cos_[c] - osc_im_[c] * osc_sin_[c];
                            double ni = osc_re_[c] * osc_sin_[c] + osc_im_[c] * osc_cos_[c];
                            osc_re_[c] = nr; osc_im_[c] = ni;
                            raw_a = float_to_i24(static_cast<float>(nr) * 0.18f);
                        }
                    } else {
                        /* src_mode == 0 (Live Hardware / AoIP Mode): strictly honest digital silence (-120.0 dBFS) on idle channels! */
                        raw_a = 0;
                    }

                    int32_t post_pre = raw_a;
                    if (!unity_preamp) {
                        float x_a = i24_to_float(raw_a);
                        float x_b = x_a;
                        if (ch.hot_spare_target_b && ch.hot_spare_xfade < 240U) ch.hot_spare_xfade++;
                        else if (!ch.hot_spare_target_b && ch.hot_spare_xfade > 0U) ch.hot_spare_xfade--;
                        float alpha = static_cast<float>(ch.hot_spare_xfade) * (1.0f / 240.0f);
                        float mix   = x_a * (1.0f - alpha) + x_b * alpha;
                        post_pre    = float_to_i24(mix * pre_lin);
                    }

                    if (std::abs(post_pre) >= 0x7F8000) {
                        ch.clip_latched = 1;
                    }
                    float fv = i24_to_float(post_pre);
                    float av = std::fabs(fv);
                    if (av > p_in) p_in = av;
                    sq_in += fv * fv;

                    loc_dst[i] = post_pre;
                    if (c < kStageDspCh) stage_work_[c][i] = fv;
                }

                if (ch.tap_mode == CHRONO_TAP_POST_CLEAN) {
                    float clean_tmp[kBlockSamples];
                    for (uint32_t i = 0; i < kBlockSamples; ++i) clean_tmp[i] = i24_to_float(loc_dst[i]);
                    if (ch.hpf_hz > 10.0f) ch.clean_hpf.process(clean_tmp, kBlockSamples);
                    if (ch.dehum_on)       ch.dehum.process(clean_tmp, kBlockSamples, ch.dehum_60hz, 6U);
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        loc_dst[i] = float_to_i24(clean_tmp[i]);
                        if (c < kStageDspCh) stage_work_[c][i] = clean_tmp[i];
                        float av = std::fabs(clean_tmp[i]);
                        if (av > p_sp) p_sp = av;
                    }
                } else {
                    p_sp = p_in;
                }

                ch.peak_in    = p_in;
                ch.rms_in     = std::sqrt(sq_in * (1.0f / static_cast<float>(kBlockSamples)));
                ch.peak_split = p_sp;
            }

            /* 2b. Multi-Card Hot-Plug / ALSA MMAP Duplex Capture Injection into Local Matrix Inputs (0 RT alloc!) */
            hotplug_.process_rt_block(local_in_planar_.data(), stage_work_, [&](uint16_t start_ch, uint32_t ch_cnt) {
                for (uint32_t k = 0; k < ch_cnt && (start_ch + k) < kStageDspCh; ++k) {
                    auto &c = channels_[start_ch + k];
                    c.hpf_hz = 80.0f;
                    c.clean_hpf.prepare(kSampleRate, 80.0f);
                    c.automix_group = 1U;
                    c.comp_params.on.store(true, std::memory_order_relaxed);
                    c.comp_params.thresh_db.store(-3.0f, std::memory_order_relaxed);
                    c.comp_params.ratio.store(20.0f, std::memory_order_relaxed);
                    c.muted = 0;
                    audio_state_.stage_muted[start_ch + k] = 0;
                }
            });

            /* 2b-mt. Hard-RT Multitrack & Virtual Soundcheck Injection (0 RT alloc!) */
            uint32_t mt_ch = 0;
            uint8_t  mt_mode = chrono::mt::MT_MODE_OFF;
            uint16_t mt_lan_off = 0;
            const bool mt_has_audio = mt_player_.consume_rt_block(mt_rt_planar_.data(), mt_ch, mt_mode, mt_lan_off);
            {
                const uint32_t ng = mt_player_.track_names_gen();
                if (mt_mode == chrono::mt::MT_MODE_VIRTUAL_SOUNDCHECK && mt_ch > 0U) {
                    if (!mt_names_applied_) {
                        for (uint32_t c = 0; c < kNumChannels; ++c) {
                            std::memcpy(saved_stage_names_[c], audio_state_.channel_name[c], 24);
                        }
                        mt_names_applied_ = true;
                        mt_last_names_gen_ = 0xFFFFFFFFU;
                    }
                    if (ng != mt_last_names_gen_) {
                        mt_last_names_gen_ = ng;
                        for (uint32_t c = 0; c < kNumChannels; ++c) {
                            if (c < mt_ch) mt_player_.copy_track_name(c, audio_state_.channel_name[c]);
                            else std::memcpy(audio_state_.channel_name[c], saved_stage_names_[c], 24);
                        }
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                    }
                } else if (mt_names_applied_) {
                    for (uint32_t c = 0; c < kNumChannels; ++c) {
                        std::memcpy(audio_state_.channel_name[c], saved_stage_names_[c], 24);
                    }
                    mt_names_applied_ = false;
                    audio_state_.manifest_revision++;
                    manifest_dirty_.store(true, std::memory_order_release);
                }
            }
            if (mt_has_audio && mt_mode == chrono::mt::MT_MODE_VIRTUAL_SOUNDCHECK) {
                for (uint32_t c = 0; c < mt_ch && c < kNumChannels; ++c) {
                    auto &ch = channels_[c];
                    const int16_t eff_g = static_cast<int16_t>(ch.preamp_db_x10 - (ch.pad_on ? 200 : 0));
                    const bool unity_p  = (eff_g == 0 && ch.polarity == 0);
                    const float pre_lin = (ch.polarity ? -1.0f : 1.0f) * db_to_lin(static_cast<float>(eff_g) * 0.1f);
                    int32_t *loc_dst = &local_in_planar_[c * kBlockSamples];
                    const int32_t *msrc = &mt_rt_planar_[c * kBlockSamples];
                    float p_in = 0.0f, sq_in = 0.0f;
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        int32_t v = unity_p ? msrc[i] : float_to_i24(i24_to_float(msrc[i]) * pre_lin);
                        loc_dst[i] = v;
                        float fv = i24_to_float(v);
                        float av = std::fabs(fv);
                        if (av > p_in) p_in = av;
                        sq_in += fv * fv;
                        if (c < kStageDspCh) stage_work_[c][i] = fv;
                    }
                    ch.peak_in    = p_in;
                    ch.rms_in     = std::sqrt(sq_in * (1.0f / static_cast<float>(kBlockSamples)));
                    ch.peak_split = p_in;
                }
            }

            /* 2c. Drain RawMIDI + LAN MIDI2 events & render 256-voice ECC Synth/Sampler BEFORE 512x512 Matrix! */
            {
                chrono::audio::RtMidiEvent mev{};
                while (midi_io_.pop_for_rt(mev)) {
                    midi_synth_.handle_rt_midi_event(
                        mev, t_start,
                        [&](uint8_t target_type, uint16_t target_idx, uint8_t cc_val) {
                            if (target_type == 1U && target_idx < kNumChannels) {
                                int16_t fdb = static_cast<int16_t>(-600 + (static_cast<int32_t>(cc_val) * 720) / 127);
                                channels_[target_idx].fader_db_x10 = fdb;
                                audio_state_.stage_fader_db_x10[target_idx] = fdb;
                            } else if (target_type == 2U && target_idx < kNumChannels) {
                                uint8_t m = (cc_val >= 64U) ? 1U : 0U;
                                channels_[target_idx].muted = m;
                                audio_state_.stage_muted[target_idx] = m;
                            } else if (target_type == 3U && target_idx < kAuxBuses) {
                                int16_t adb = static_cast<int16_t>(-600 + (static_cast<int32_t>(cc_val) * 720) / 127);
                                aux_master_x10_[target_idx] = adb;
                                audio_state_.aux_master_gain_x10[target_idx] = adb;
                            }
                        },
                        [&](uint8_t scene_slot) {
                            if (scene_slot < CHRONO_MAX_SCENES) {
                                pending_scene_recall_ms_.store(0U, std::memory_order_relaxed);
                                pending_scene_recall_slot_.store(static_cast<int32_t>(scene_slot), std::memory_order_release);
                                rec_notify_.fetch_add(1U, std::memory_order_release);
                                futex_wake_all(rec_notify_);
                            }
                        });
                }
                midi_synth_.render_block(midi_stems_);
                /* Only map MidiStem 0..31 into Local Ch 224..255 when live mode (src_mode==0) or non-silent stem! */
                for (uint32_t ms = 0; ms < CHRONO_MAX_MIDI_STEMS; ++ms) {
                    bool stem_active = (src_mode == 0U);
                    if (!stem_active) {
                        for (uint32_t i = 0; i < kBlockSamples; ++i) {
                            if (midi_stems_[ms][i] != 0.0f) { stem_active = true; break; }
                        }
                    }
                    if (stem_active) {
                        const uint32_t split_ch = 224U + ms;
                        for (uint32_t i = 0; i < kBlockSamples; ++i) {
                            local_in_planar_[split_ch * kBlockSamples + i] = float_to_i24(midi_stems_[ms][i]);
                        }
                    }
                }
            }

            /* 2d. Full 512x512 Sparse RCU Matrix Evaluation (< 40 us, up to 4096 active routes, bit-exact unity!)
             *     Default identity copy: Local 0..255 -> Split TX 0..255 & Upper Out 0..255. */
            std::memcpy(stx.pcm_planar, local_in_planar_.data(), sizeof(int32_t) * kNumChannels * kBlockSamples);
            if (mt_has_audio && mt_mode == chrono::mt::MT_MODE_DIRECT_LAN_SPLIT) {
                for (uint32_t c = 0; c < mt_ch && (mt_lan_off + c) < kNumChannels; ++c) {
                    const uint32_t dst_c = mt_lan_off + c;
                    std::memcpy(&stx.pcm_planar[dst_c * kBlockSamples],
                                &mt_rt_planar_[c * kBlockSamples],
                                sizeof(int32_t) * kBlockSamples);
                    float p_sp = 0.0f;
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        float av = std::fabs(i24_to_float(mt_rt_planar_[c * kBlockSamples + i]));
                        if (av > p_sp) p_sp = av;
                    }
                    channels_[dst_c].peak_split = p_sp;
                }
            }
            std::memcpy(upper_out_planar_.data(), local_in_planar_.data(), sizeof(int32_t) * kNumChannels * kBlockSamples);

            const SparseMatrixPlane &mpl = sparse_planes_[active_matrix_plane_.load(std::memory_order_acquire)];
            if (mpl.count > 0U) {
                uint8_t dst_cleared[CHRONO_MATRIX_DIM]{};
                auto src_ptr = [&](uint16_t s) noexcept -> const int32_t * {
                    if (s < kNumChannels) return &local_in_planar_[static_cast<uint32_t>(s) * kBlockSamples];
                    return &aoip_rx_pcm[static_cast<uint32_t>(s - kNumChannels) * kBlockSamples];
                };

                for (uint32_t idx = 0; idx < mpl.count; ++idx) {
                    const auto &e = mpl.entries[idx];
                    const uint16_t dst = e.dst;
                    if (dst >= CHRONO_MATRIX_DIM) continue;
                    const int32_t *sp = src_ptr(e.src);
                    const bool first_for_dst = (dst_cleared[dst] == 0U);
                    dst_cleared[dst] = 1U;

                    if (dst < kStageDspCh) {
                        /* Stage MixRack DSP Input 0..63 (with 5 ms cosine crossfade on route switch) */
                        if (first_for_dst && matrix_xfade_[dst] > 0U) {
                            const int32_t *prev_p = src_ptr(matrix_prev_src_[dst]);
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                const float cur_v  = i24_to_float(sp[i]) * e.gain_lin;
                                const float prev_v = i24_to_float(prev_p[i]) * e.gain_lin;
                                const float alpha  = (matrix_xfade_[dst] > 0U)
                                    ? (0.5f * (1.0f - std::cos(3.14159265f * (1.0f - static_cast<float>(matrix_xfade_[dst]) / 240.0f))))
                                    : 1.0f;
                                stage_work_[dst][i] = prev_v * (1.0f - alpha) + cur_v * alpha;
                                if (matrix_xfade_[dst] > 0U) matrix_xfade_[dst]--;
                            }
                        } else if (first_for_dst) {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                stage_work_[dst][i] = i24_to_float(sp[i]) * e.gain_lin;
                            }
                        } else {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                stage_work_[dst][i] += i24_to_float(sp[i]) * e.gain_lin;
                            }
                        }
                    } else if (dst < kNumChannels) {
                        /* Upper Output Bus 64..255 (also feeds AoIP Split TX 64..255 unless 256+dst is explicitly patched) */
                        int32_t *up_dst = &upper_out_planar_[static_cast<uint32_t>(dst) * kBlockSamples];
                        if (first_for_dst && e.gain_x10 == 0) {
                            std::memcpy(up_dst, sp, sizeof(int32_t) * kBlockSamples);
                        } else if (first_for_dst) {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                up_dst[i] = float_to_i24(i24_to_float(sp[i]) * e.gain_lin);
                            }
                        } else if (e.gain_x10 == 0) {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                up_dst[i] = clamp_i24_val(static_cast<int64_t>(up_dst[i]) + static_cast<int64_t>(sp[i]));
                            }
                        } else {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                up_dst[i] = clamp_i24_val(static_cast<int64_t>(up_dst[i]) +
                                                          static_cast<int64_t>(float_to_i24(i24_to_float(sp[i]) * e.gain_lin)));
                            }
                        }
                        if (dst_cleared[kNumChannels + dst] == 0U) {
                            std::memcpy(&stx.pcm_planar[static_cast<uint32_t>(dst) * kBlockSamples],
                                        up_dst, sizeof(int32_t) * kBlockSamples);
                        }
                    } else {
                        /* Explicit AoIP Split TX Output 0..255 (dst = 256..511) */
                        const uint32_t tx_ch = static_cast<uint32_t>(dst - kNumChannels);
                        int32_t *tx_dst = &stx.pcm_planar[tx_ch * kBlockSamples];
                        if (first_for_dst && e.gain_x10 == 0) {
                            std::memcpy(tx_dst, sp, sizeof(int32_t) * kBlockSamples);
                        } else if (first_for_dst) {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                tx_dst[i] = float_to_i24(i24_to_float(sp[i]) * e.gain_lin);
                            }
                        } else if (e.gain_x10 == 0) {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                tx_dst[i] = clamp_i24_val(static_cast<int64_t>(tx_dst[i]) + static_cast<int64_t>(sp[i]));
                            }
                        } else {
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                tx_dst[i] = clamp_i24_val(static_cast<int64_t>(tx_dst[i]) +
                                                          static_cast<int64_t>(float_to_i24(i24_to_float(sp[i]) * e.gain_lin)));
                            }
                        }
                    }
                }
            }

            /* Publish 256-ch Split block to Core 2 AoIP TX thread (lock-free SPSC) */
            if (split_tx_enabled_.load(std::memory_order_acquire)) {
                uint32_t sr = split_r_.load(std::memory_order_acquire);
                if ((sw - sr) < kSplitRingSlots) {
                    split_w_.store(sw + 1U, std::memory_order_release);
                    split_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(split_notify_);
                }
            }

            /* 3. Fan-out 64-ch Zero-Latency Stage MixRack DSP across Cores 5, 6, 7, 8 (per-core uncontended futex bells) */
            dsp_done_cnt_.store(0U, std::memory_order_relaxed);
            uint32_t next_ep = dsp_epoch_.load(std::memory_order_relaxed) + 1U;
            dsp_epoch_.store(next_ep, std::memory_order_relaxed);
            for (uint32_t w = 0; w < kDspWorkers; ++w) {
                dsp_bells_[w].dispatch_ns.store(mono_ns(), std::memory_order_release);
                dsp_bells_[w].epoch.store(next_ep, std::memory_order_release);
                futex_wake_all(dsp_bells_[w].epoch);
            }

            while (dsp_done_flag_.load(std::memory_order_acquire) != next_ep) {
                if (g_stop.load(std::memory_order_relaxed)) break;
                futex_wait(dsp_done_flag_, next_ep - 1U);
            }

            /* 4. 64-ch Gain-Sharing Automixer (0 latency) */
            bool any_amx = false;
            for (uint32_t c = 0; c < kStageDspCh; ++c) {
                amx_ptrs[c] = stage_work_[c];
                amx_grp[c]  = channels_[c].automix_group;
                amx_wt[c]   = channels_[c].automix_weight_db;
                if (amx_grp[c] != 0U) any_amx = true;
            }
            if (any_amx) {
                automixer_.process(automix_groups_, amx_ptrs, amx_grp, amx_wt, kStageDspCh, kBlockSamples);
            }

            /* 5. Sum Stage Main PA (L/R), 16 x Stereo Musician Aux/IEM, and Discrete Engineer Cue/PFL */
            float pa_l[kBlockSamples]{}, pa_r[kBlockSamples]{};
            float aux_l[kAuxBuses][kBlockSamples]{}, aux_r[kAuxBuses][kBlockSamples]{};

            if (src_mode == 4U || src_mode == 5U) {
                /* Direct calibrated stereo test routing to Stage PA L/R for EBU R128 / 4x True-Peak certification */
                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    pa_l[i] = i24_to_float(local_in_planar_[0U * kBlockSamples + i]);
                    pa_r[i] = i24_to_float(local_in_planar_[1U * kBlockSamples + i]);
                }
            } else {
                constexpr float kNorm = 0.25f;
                for (uint32_t c = 0; c < kStageDspCh; ++c) {
                    const auto &ch = channels_[c];
                    if (ch.muted) continue;
                    const float fg = db_to_lin(static_cast<float>(ch.fader_db_x10) * 0.1f) * kNorm;
                    const float gl = fg * ch.pan_l;
                    const float gr = fg * ch.pan_r;
                    const float *x = stage_work_[c];
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        pa_l[i] += x[i] * gl;
                        pa_r[i] += x[i] * gr;
                    }
                    if (c < kAuxQuickStems) {
                        for (uint32_t b = 0; b < kAuxBuses; ++b) {
                            int16_t sx10 = aux_send_x10_[b][c];
                            if (sx10 <= -890) continue;
                            float sg = db_to_lin(static_cast<float>(sx10) * 0.1f) * kNorm;
                            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                                aux_l[b][i] += x[i] * sg;
                                aux_r[b][i] += x[i] * sg;
                            }
                        }
                    }
                }
            }
            for (uint32_t b = 0; b < kAuxBuses; ++b) {
                float mg = db_to_lin(static_cast<float>(aux_master_x10_[b]) * 0.1f);
                const float w_scale = static_cast<float>(iem_width_pct_[b].load(std::memory_order_relaxed)) * 0.01f;
                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    const float l = aux_l[b][i] * mg;
                    const float r = aux_r[b][i] * mg;
                    const float mid  = 0.5f * (l + r);
                    const float side = 0.5f * (l - r) * w_scale;
                    aux_l[b][i] = mid + side;
                    aux_r[b][i] = mid - side;
                }
                /* 0-Sample Musician Personal Bus DSP (ZDF EQ + Comp + 4x4 Hadamard Comfort Room + ADAA Limiter, 0 RT alloc!) */
                iem_bus_dsp_[b].process_rt(aux_l[b], aux_r[b], kBlockSamples, nullptr, false);
            }

            /* Apply smooth 15 ms (720-sample) linear output mute ramp during graceful SIGTERM/SIGUSR1 shutdown */
            if (fading_out) {
                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    const float fg = (fade_smp_done < kFadeTotalSmp)
                        ? (1.0f - static_cast<float>(fade_smp_done) / static_cast<float>(kFadeTotalSmp))
                        : 0.0f;
                    pa_l[i] *= fg;
                    pa_r[i] *= fg;
                    for (uint32_t b = 0; b < kAuxBuses; ++b) {
                        aux_l[b][i] *= fg;
                        aux_r[b][i] *= fg;
                    }
                    if (fade_smp_done < kFadeTotalSmp) ++fade_smp_done;
                }
            }

            /* Build Discrete Engineer Cue / Solo PFL Stereo Bus (recorded into RF64 Ch 259-260 & streamed to /ws/pfl!) */
            float   cue_f_l[kBlockSamples]{}, cue_f_r[kBlockSamples]{};
            int32_t cue_i24_l[kBlockSamples]{}, cue_i24_r[kBlockSamples]{};
            const uint8_t  cur_pfl_type = pfl_src_type_.load(std::memory_order_relaxed);
            const uint16_t cur_pfl_idx  = pfl_src_idx_.load(std::memory_order_relaxed);
            {
                float cue_pk_l = 0.0f, cue_pk_r = 0.0f;
                if (cur_pfl_type == CHRONO_PFL_SRC_CHANNEL) {
                    const uint32_t idx = cur_pfl_idx % kNumChannels;
                    const int32_t *src = &upper_out_planar_[idx * kBlockSamples];
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        cue_i24_l[i] = src[i];
                        cue_i24_r[i] = src[i];
                        cue_f_l[i]   = i24_to_float(src[i]);
                        cue_f_r[i]   = cue_f_l[i];
                        const float a = std::fabs(cue_f_l[i]);
                        if (a > cue_pk_l) cue_pk_l = a;
                    }
                    cue_pk_r = cue_pk_l;
                } else if (cur_pfl_type == CHRONO_PFL_SRC_AUX_IEM) {
                    const uint32_t b = (cur_pfl_idx >= 1U && cur_pfl_idx <= kAuxBuses) ? (cur_pfl_idx - 1U) : 0U;
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        cue_f_l[i]   = aux_l[b][i];
                        cue_f_r[i]   = aux_r[b][i];
                        cue_i24_l[i] = float_to_i24(cue_f_l[i]);
                        cue_i24_r[i] = float_to_i24(cue_f_r[i]);
                        if (std::fabs(cue_f_l[i]) > cue_pk_l) cue_pk_l = std::fabs(cue_f_l[i]);
                        if (std::fabs(cue_f_r[i]) > cue_pk_r) cue_pk_r = std::fabs(cue_f_r[i]);
                    }
                } else {
                    const bool tl_active = (audio_state_.tie_line_studio_ptt != 0U);
                    const float dim_lin  = tl_active ? 0.1f : 1.0f;
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        float cl = pa_l[i] * dim_lin;
                        float cr = pa_r[i] * dim_lin;
                        if (tl_active && has_rx_ret) {
                            cl += i24_to_float(aoip_rx_pcm[254U * kBlockSamples + i]) +
                                  i24_to_float(aoip_rx_pcm[2U * kBlockSamples + i]);
                            cr += i24_to_float(aoip_rx_pcm[255U * kBlockSamples + i]) +
                                  i24_to_float(aoip_rx_pcm[3U * kBlockSamples + i]);
                        }
                        cue_f_l[i]   = cl;
                        cue_f_r[i]   = cr;
                        cue_i24_l[i] = float_to_i24(cl);
                        cue_i24_r[i] = float_to_i24(cr);
                        if (std::fabs(cl) > cue_pk_l) cue_pk_l = std::fabs(cl);
                        if (std::fabs(cr) > cue_pk_r) cue_pk_r = std::fabs(cr);
                    }
                }
                audio_state_.cue_bus_peak_x10[0] = lin_to_dbfs_x10(cue_pk_l);
                audio_state_.cue_bus_peak_x10[1] = lin_to_dbfs_x10(cue_pk_r);
            }

            /* Build Discrete Multi-Channel USB/ALSA Out (2..64 ch) + Auto Stereo Foldback */
            const uint8_t usb_ch_cnt = std::max<uint8_t>(midi_synth_.usb_out_active_ch(), hotplug_.max_playback_channels());
            for (uint32_t u = 0; u < CHRONO_MAX_USB_OUT_CH; ++u) {
                const auto &patch = midi_synth_.usb_out_patch(static_cast<uint8_t>(u));
                float pk = 0.0f;
                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    int32_t vi24 = 0;
                    float   vf   = 0.0f;
                    switch (patch.src_type) {
                        case CHRONO_USBOUT_STAGE_PA_L: vf = pa_l[i]; vi24 = float_to_i24(vf); break;
                        case CHRONO_USBOUT_STAGE_PA_R: vf = pa_r[i]; vi24 = float_to_i24(vf); break;
                        case CHRONO_USBOUT_MIDI_STEM:
                            if (patch.src_idx < CHRONO_MAX_MIDI_STEMS) {
                                vf   = midi_stems_[patch.src_idx][i];
                                vi24 = float_to_i24(vf);
                            }
                            break;
                        case CHRONO_USBOUT_AUX_IEM_L:
                            if (patch.src_idx < kAuxBuses) { vf = aux_l[patch.src_idx][i]; vi24 = float_to_i24(vf); }
                            break;
                        case CHRONO_USBOUT_AUX_IEM_R:
                            if (patch.src_idx < kAuxBuses) { vf = aux_r[patch.src_idx][i]; vi24 = float_to_i24(vf); }
                            break;
                        case CHRONO_USBOUT_INPUT_CH:
                            if (patch.src_idx < kNumChannels) {
                                vi24 = upper_out_planar_[patch.src_idx * kBlockSamples + i];
                                vf   = i24_to_float(vi24);
                            }
                            break;
                        case CHRONO_USBOUT_CUE_L: vi24 = cue_i24_l[i]; vf = cue_f_l[i]; break;
                        case CHRONO_USBOUT_CUE_R: vi24 = cue_i24_r[i]; vf = cue_f_r[i]; break;
                        default: break;
                    }
                    usb_out_i24_[u][i] = vi24;
                    float a = std::fabs(vf);
                    if (a > pk) pk = a;
                    if (usb_ch_cnt <= 2U && patch.src_type == CHRONO_USBOUT_MIDI_STEM && !patch.foldback_exclude) {
                        pa_l[i] += vf * 0.5f;
                        pa_r[i] += vf * 0.5f;
                    }
                }
                usb_out_peak_x10_[u] = lin_to_dbfs_x10(pk);
            }

            /* Feed ITU-R BS.1770-4 / EBU R128 + 4x Oversampled True-Peak Meters (0 heap alloc!) */
            const uint32_t r128_gen = r128_reset_gen_.load(std::memory_order_relaxed);
            r128_pa_.process_stereo(pa_l, pa_r, kBlockSamples, r128_gen);
            r128_cue_.process_stereo(cue_f_l, cue_f_r, kBlockSamples, r128_gen);

            /* Convert Stage PA L/R to 24-bit & feed primary + secondary ALSA Direct MMAP HALs */
            int32_t pa_i24_l[kBlockSamples], pa_i24_r[kBlockSamples];
            float pa_pk_l = 0.0f, pa_pk_r = 0.0f, pa_sq_l = 0.0f, pa_sq_r = 0.0f;
            for (uint32_t i = 0; i < kBlockSamples; ++i) {
                pa_i24_l[i] = float_to_i24(pa_l[i]);
                pa_i24_r[i] = float_to_i24(pa_r[i]);
                float al = std::fabs(pa_l[i]), ar = std::fabs(pa_r[i]);
                if (al > pa_pk_l) pa_pk_l = al;
                if (ar > pa_pk_r) pa_pk_r = ar;
                pa_sq_l += pa_l[i] * pa_l[i];
                pa_sq_r += pa_r[i] * pa_r[i];
            }
            if (alsa_.is_open()) {
                if (alsa_.info().channels > 2U) {
                    const int32_t *ptrs[CHRONO_MAX_USB_OUT_CH]{};
                    for (uint32_t u = 0; u < CHRONO_MAX_USB_OUT_CH; ++u) ptrs[u] = usb_out_i24_[u];
                    (void)alsa_.write_multichannel_i24(ptrs, alsa_.info().channels, kBlockSamples);
                } else {
                    (void)alsa_.write_stereo_i24(pa_i24_l, pa_i24_r, kBlockSamples);
                }
            }
            hotplug_.push_rt_playback_block(usb_out_i24_);

            /* 6. Push Remote PFL Stereo Tap & 16x Stereo Aux IEM to Core 3 ULAC-256 Encoder */
            {
                uint32_t pw = pfl_in_w_.load(std::memory_order_relaxed);
                uint32_t pr = pfl_in_r_.load(std::memory_order_acquire);
                if ((pw - pr) < kPflInSlots) {
                    PflInBlock &pb = pfl_in_ring_[pw & (kPflInSlots - 1U)];
                    pb.sample_seq = sample_seq;
                    pb.src_type   = cur_pfl_type;
                    pb.profile    = pfl_profile_.load(std::memory_order_relaxed);
                    pb.src_idx    = cur_pfl_idx;
                    std::memcpy(pb.l, cue_i24_l, sizeof(int32_t) * kBlockSamples);
                    std::memcpy(pb.r, cue_i24_r, sizeof(int32_t) * kBlockSamples);
                    for (uint32_t b = 0; b < kAuxBuses; ++b) {
                        for (uint32_t i = 0; i < kBlockSamples; ++i) {
                            pb.aux_l[b][i] = float_to_i24(aux_l[b][i]);
                            pb.aux_r[b][i] = float_to_i24(aux_r[b][i]);
                        }
                    }
                    pfl_in_w_.store(pw + 1U, std::memory_order_release);
                    pfl_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(pfl_notify_);
                }
            }

            /* 7. Pack 260-ch Interleaved 24-bit Block into Lock-Free Async RF64 Ring (Core 10):
             *    Ch 1..256   = Studio Split TX (stx.pcm_planar[0..255])
             *    Ch 257..258 = Stage Main PA L/R (pa_i24_l, pa_i24_r)
             *    Ch 259..260 = Discrete Engineer Cue / Solo PFL L/R (cue_i24_l, cue_i24_r)! */
            {
                uint32_t rw = rec_w_.load(std::memory_order_relaxed);
                uint32_t rr = rec_r_.load(std::memory_order_acquire);
                if ((rw - rr) < kRecRingSlots) {
                    RecBlock &rb = rec_ring_[rw & (kRecRingSlots - 1U)];
                    rb.sample_seq = sample_seq;
                    uint8_t *dst = rb.packed_i24;
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        for (uint32_t c = 0; c < kNumChannels; ++c) {
                            pack_i24_le(dst, stx.pcm_planar[c * kBlockSamples + i]);
                            dst += 3;
                        }
                        pack_i24_le(dst, pa_i24_l[i]);  dst += 3;
                        pack_i24_le(dst, pa_i24_r[i]);  dst += 3;
                        pack_i24_le(dst, cue_i24_l[i]); dst += 3;
                        pack_i24_le(dst, cue_i24_r[i]); dst += 3;
                    }
                    rec_w_.store(rw + 1U, std::memory_order_release);
                    if ((rw & 7U) == 7U) {
                        rec_notify_.fetch_add(1U, std::memory_order_release);
                        futex_wake_all(rec_notify_);
                    }
                } else {
                    rec_overruns_.fetch_add(1U, std::memory_order_relaxed);
                }
            }

            const uint64_t dt_ns = mono_ns() - t_start;
            const uint32_t dt_us = static_cast<uint32_t>(dt_ns / 1000ULL);
            proc_sum_ns += dt_ns;
            proc_cnt++;
            if (dt_us > proc_max_us) proc_max_us = dt_us;

            g_in_rt_cycle = false;
            sample_seq += kBlockSamples;
            block_cnt++;

            /* 8. Publish 60 Hz SeqLock Telemetry (~every 16 ms) & Hardware Core 4 RT Jitter Mailbox */
            if ((block_cnt & 15ULL) == 0ULL) {
                if (bus_) {
                    jit_core4.publish(bus_->rt_jitter[4], mono_ns());
                }
                const auto pa_snap  = r128_pa_.snapshot();
                const auto cue_snap = r128_cue_.snapshot();
                auto to_x10 = [](float v) noexcept -> int16_t {
                    if (v <= -119.0f) return -1200;
                    return static_cast<int16_t>(std::lrintf(std::clamp(v, -120.0f, 30.0f) * 10.0f));
                };

                audio_state_.dsp_proc_us_avg = proc_cnt ? static_cast<uint32_t>((proc_sum_ns / proc_cnt) / 1000ULL) : 0U;
                audio_state_.dsp_proc_us_max = proc_max_us;
                audio_state_.rt_alloc_count  = g_rt_alloc_count.load(std::memory_order_relaxed);
                audio_state_.alsa_xruns      = alsa_.xruns();
                audio_state_.stage_pa_peak_x10[0] = lin_to_dbfs_x10(pa_pk_l);
                audio_state_.stage_pa_peak_x10[1] = lin_to_dbfs_x10(pa_pk_r);
                audio_state_.stage_pa_rms_x10[0]  = lin_to_dbfs_x10(std::sqrt(pa_sq_l / static_cast<float>(kBlockSamples)));
                audio_state_.stage_pa_rms_x10[1]  = lin_to_dbfs_x10(std::sqrt(pa_sq_r / static_cast<float>(kBlockSamples)));

                /* ITU-R BS.1770-4 / EBU R128 + 4x Oversampled True-Peak */
                audio_state_.lufs_m_x10              = to_x10(pa_snap.momentary_lufs);
                audio_state_.lufs_s_x10              = to_x10(pa_snap.short_term_lufs);
                audio_state_.lufs_i_x10              = to_x10(pa_snap.integrated_lufs);
                audio_state_.lra_lu_x10              = to_x10(pa_snap.lra_lu);
                audio_state_.true_peak_dbtp_x10      = to_x10(pa_snap.true_peak_dbtp);
                audio_state_.max_true_peak_dbtp_x10  = to_x10(pa_snap.max_true_peak_dbtp);
                audio_state_.cue_lufs_m_x10          = to_x10(cue_snap.momentary_lufs);
                audio_state_.cue_lufs_s_x10          = to_x10(cue_snap.short_term_lufs);
                audio_state_.cue_lufs_i_x10          = to_x10(cue_snap.integrated_lufs);
                audio_state_.cue_true_peak_dbtp_x10  = to_x10(cue_snap.true_peak_dbtp);

                /* Upper matrix channel 240 & AoIP RX channel 250 live diagnostic probes */
                {
                    float pk240 = 0.0f;
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        float a = std::fabs(i24_to_float(upper_out_planar_[240U * kBlockSamples + i]));
                        if (a > pk240) pk240 = a;
                    }
                    audio_state_.upper_out_peak_240_x10 = static_cast<uint16_t>(std::max<int16_t>(0, static_cast<int16_t>(900 + lin_to_dbfs_x10(pk240))));
                    audio_state_.upper_out_sample0_240  = upper_out_planar_[240U * kBlockSamples];
                    audio_state_.aoip_rx_sample0_250    = aoip_rx_pcm[250U * kBlockSamples];
                }

                uint32_t clips = 0;
                for (uint32_t c = 0; c < kNumChannels; ++c) {
                    audio_state_.peak_dbfs_x10[c]       = lin_to_dbfs_x10(channels_[c].peak_in);
                    audio_state_.rms_dbfs_x10[c]        = lin_to_dbfs_x10(channels_[c].rms_in);
                    audio_state_.split_peak_dbfs_x10[c] = lin_to_dbfs_x10(channels_[c].peak_split);
                    audio_state_.adc_clip_alert[c]      = channels_[c].clip_latched;
                    if (channels_[c].clip_latched) clips++;
                }
                audio_state_.clip_alert_count       = clips;
                audio_state_.split_tx_packets       = split_tx_packets_.load(std::memory_order_relaxed);
                audio_state_.split_tx_bytes         = split_tx_bytes_.load(std::memory_order_relaxed);
                audio_state_.split_tx_frames        = split_tx_frames_.load(std::memory_order_relaxed);
                audio_state_.split_active_channels  = quick_air_active_.load(std::memory_order_relaxed)
                                                          ? quick_air_channels_.load(std::memory_order_relaxed)
                                                          : act_ch;
                audio_state_.quick_air_subscribers  = active_sub_count_.load(std::memory_order_relaxed);
                if (quick_air_active_.load(std::memory_order_relaxed) &&
                    quick_air_source_.load(std::memory_order_relaxed) == 2U &&
                    audio_state_.mt_channels > 0U &&
                    audio_state_.mt_channels != quick_air_channels_.load(std::memory_order_relaxed)) {
                    /* Auto-adopt loaded multitrack session's real channel count when session finishes loading! */
                    const uint16_t loaded_ch = std::clamp<uint16_t>(audio_state_.mt_channels, 1U, kNumChannels);
                    quick_air_channels_.store(loaded_ch, std::memory_order_relaxed);
                    split_tx_ch_.store(loaded_ch, std::memory_order_release);
                    audio_state_.quick_air_channels    = loaded_ch;
                    audio_state_.active_audio_ch       = loaded_ch;
                    audio_state_.split_active_channels = loaded_ch;
                    std::snprintf(audio_state_.quick_air_label, sizeof(audio_state_.quick_air_label),
                                  "%.*s • %u кан.",
                                  static_cast<int>(audio_state_.mt_title[0] ? 38 : 16),
                                  audio_state_.mt_title[0] ? audio_state_.mt_title : "Мультитрек",
                                  static_cast<unsigned>(loaded_ch));
                    tx_session_id_.fetch_add(1U, std::memory_order_acq_rel);
                }
                audio_state_.pfl_src_type           = cur_pfl_type;
                audio_state_.pfl_src_idx            = cur_pfl_idx;
                audio_state_.pfl_profile            = pfl_profile_.load(std::memory_order_relaxed);
                audio_state_.pfl_kbps               = pfl_kbps_.load(std::memory_order_relaxed);
                audio_state_.rec_state              = static_cast<uint8_t>(rec_live_state_.load(std::memory_order_relaxed));
                audio_state_.rf64_preroll_sec       = rec_preroll_req_sec_.load(std::memory_order_relaxed);
                audio_state_.rf64_written_frames    = rec_written_frames_.load(std::memory_order_relaxed);
                audio_state_.rf64_written_bytes     = rec_written_bytes_.load(std::memory_order_relaxed);
                audio_state_.rf64_chunk_max_us      = rec_chunk_max_us_.load(std::memory_order_relaxed);
                audio_state_.rf64_overruns          = rec_overruns_.load(std::memory_order_relaxed);
                audio_state_.rf64_low_space_limit_mib = rf64_low_space_mib_.load(std::memory_order_relaxed);
                audio_state_.rf64_free_mib          = rf64_free_mib_.load(std::memory_order_relaxed);
                audio_state_.rf64_safe_stop_count   = rf64_safe_stops_.load(std::memory_order_relaxed);

                audio_state_.aoip_rx_packets        = aoip_rx_pkts_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_frames         = aoip_rx_frames_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_fec_recovered  = aoip_rx_fec_rec_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_gaps           = aoip_rx_gaps_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_fill_samples   = aoip_rx_fill_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_pll_ppm        = aoip_rx_ppm_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_tl_relocks     = aoip_rx_tl_relocks_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_tl_last_delta  = aoip_rx_tl_delta_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_underruns      = aoip_rx_underruns_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_exact_frames   = aoip_rx_exact_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_max_err        = aoip_rx_max_err_.load(std::memory_order_relaxed);
                audio_state_.aoip_rx_in_gap         = aoip_rx_in_gap_.load(std::memory_order_relaxed);

                audio_state_.clnk_session_active    = clnk_session_active_.load(std::memory_order_relaxed);
                audio_state_.clnk_beacons_tx        = clnk_beacons_tx_.load(std::memory_order_relaxed);
                audio_state_.clnk_peer_rx_port      = split_dest_port_.load(std::memory_order_relaxed);
                audio_state_.auth_hmac_required     = hmac_required_.load(std::memory_order_relaxed) ? 1U : 0U;
                audio_state_.auth_rejected_packets  = auth_rejected_pkts_.load(std::memory_order_relaxed) + midi_io_.auth_rejected();
                audio_state_.cspl2_tx_packets       = cspl2_tx_pkts_.load(std::memory_order_relaxed);
                audio_state_.cspl2_rx_cmds          = cspl2_rx_cmds_.load(std::memory_order_relaxed);

                audio_state_.smpte_dual_path_enabled  = smpte_dual_path_.load(std::memory_order_relaxed) ? 1U : 0U;
                audio_state_.smpte_single_nic_blocked = smpte_single_nic_blocked_.load(std::memory_order_relaxed);
                audio_state_.smpte_path_a_pkts        = smpte_path_a_pkts_.load(std::memory_order_relaxed);
                audio_state_.smpte_path_b_pkts        = smpte_path_b_pkts_.load(std::memory_order_relaxed);
                audio_state_.smpte_dedup_merged       = smpte_dedup_merged_.load(std::memory_order_relaxed);
                audio_state_.iem_active_mask          = iem_active_mask_.load(std::memory_order_relaxed);
                audio_state_.scenes_saved_mask        = scenes_saved_mask_.load(std::memory_order_relaxed);
                audio_state_.show_save_count          = show_save_count_.load(std::memory_order_relaxed);

                midi_io_.export_telemetry(audio_state_);
                midi_synth_.export_telemetry(audio_state_);
                for (uint32_t u = 0; u < CHRONO_MAX_USB_OUT_CH; ++u) {
                    audio_state_.usb_out_peak_x10[u] = usb_out_peak_x10_[u];
                }
                hotplug_.publish_to_state(audio_state_);
                mt_player_.publish_telemetry(audio_state_);
                for (uint32_t b = 0; b < kAuxBuses; ++b) {
                    audio_state_.iem_tx_packets[b] = iem_tx_pkts_[b].load(std::memory_order_relaxed);
                }

                if (show_dirty_ && (mono_ns() - show_dirty_since_ns_) >= 1500000000ULL) {
                    show_dirty_ = false;
                    capture_snapshot(pending_show_save_, 0xFFU);
                    show_save_now_.store(true, std::memory_order_release);
                    rec_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(rec_notify_);
                }
                {
                    uint32_t fn_gen = rec_fn_gen_.load(std::memory_order_acquire);
                    if (fn_gen != last_fn_gen_) {
                        std::memcpy(audio_state_.rf64_filename, rec_filename_buf_, sizeof(audio_state_.rf64_filename));
                        last_fn_gen_ = fn_gen;
                    }
                }
                chrono_audio_write(bus_, audio_state_);
                if (proc_cnt >= 1000U) {
                    proc_sum_ns = 0;
                    proc_cnt    = 0;
                }
            }

            if (exit_after_fade && fade_smp_done >= kFadeTotalSmp) {
                g_stop.store(true, std::memory_order_release);
                break;
            }
        }
    }

    /* Core 2: Unified CLNK v2 Duplex (:50300/:50210) + 75 us Micro-Burst Paced 256-ch ULAC-256 TX
     *         + Full AoIP Return RX (ChronoRxMatrix -> PlayoutBuffer + timeline_lock) + 60 Hz CSPL2 HMAC-64 */
    void aoip_tx_loop() {
        pin_thread(2, SCHED_FIFO, 84);
        uint32_t pkt_seq = 0;
        ulac::transport::SfTxSeg segs[64];
        ulac::net::TxIov iovs[80];
        ulac::transport::FecRepairIov repairs[16];
        std::vector<uint8_t> rx_batch_buf(64U * 1536U);
        ulac::net::RxDatagram rx_dgs[64];

        uint64_t last_manifest_ns = 0;
        uint64_t last_clnk_sess_ns= 0;
        uint64_t last_beacon_ns   = 0;
        uint8_t  name_cycle_base  = 0;
        uint64_t cspl2_tx_nonce   = (mono_ns() / 1000ULL) | 1ULL;

        /* AoIP Return RX PlayoutBuffer & Timeline-Lock State (0 heap alloc!) */
        bool     rx_started        = false;
        bool     rx_dac_on         = false;
        bool     rx_in_gap         = false;
        bool     rx_prev_incomp    = false;
        bool     rx_verify         = false;
        bool     rx_tl_valid       = false;
        uint32_t rx_stream_id      = 0;
        uint32_t rx_session_id     = 0;
        uint64_t rx_seq_base       = 0;
        uint64_t rx_first_f        = 0;
        uint64_t rx_next_pop       = 0;
        uint64_t rx_max_f          = 0;
        uint64_t rx_pulls          = 0;
        uint64_t rx_tl_end         = 0;
        int64_t  rx_tl_off         = 0;
        int64_t  rx_last_pkt_ns    = 0;
        int64_t  rx_next_pull_ns   = 0;
        bool     cur_asrc_bypass   = true;
        constexpr uint32_t kRxReorder = 4U;
        constexpr uint32_t kRxWarm    = 2U;

        auto reset_rx_stream = [&](uint32_t stream_id, uint32_t sess_id, uint64_t seq_base, bool verify_shm) noexcept {
            rx_matrix_.reset();
            rx_playout_.reset();
            rx_dedup_.reset();
            rx_started     = false;
            rx_dac_on      = false;
            rx_in_gap      = false;
            rx_prev_incomp = false;
            rx_tl_valid    = false;
            rx_verify      = verify_shm;
            rx_stream_id   = stream_id;
            rx_session_id  = sess_id;
            rx_seq_base    = seq_base;
            rx_pulls       = 0;
            rx_tl_end      = 0;
            rx_tl_off      = 0;
            aoip_rx_in_gap_.store(0U, std::memory_order_relaxed);
            aoip_rx_exact_.store(0ULL, std::memory_order_relaxed);
            aoip_rx_max_err_.store(0, std::memory_order_relaxed);
            aoip_rx_underruns_.store(0ULL, std::memory_order_relaxed);
        };

        auto rx_pop_one = [&]() noexcept {
            const uint64_t seq_smp = rx_next_pop * kBlockSamples;
            const bool full = rx_matrix_.frame_complete(seq_smp);
            rx_matrix_.pop_frame(seq_smp, rx_pop_scratch_.data());
            aoip_rx_frames_.fetch_add(1ULL, std::memory_order_relaxed);
            aoip_rx_fec_rec_.store(rx_matrix_.stats().packets_fec_recovered, std::memory_order_relaxed);

            if (full && rx_verify && rx_next_pop >= (rx_seq_base / kBlockSamples)) {
                const size_t ri = static_cast<size_t>((rx_next_pop - (rx_seq_base / kBlockSamples)) % kRefLoopFrames);
                if (fnv1a_i32(rx_pop_scratch_.data(), rx_pop_scratch_.size()) == ref_hash_[ri]) {
                    aoip_rx_exact_.fetch_add(1ULL, std::memory_order_relaxed);
                } else if (!rx_prev_incomp) {
                    const int32_t *refp = ref_loop_[ri].data();
                    int32_t mx = aoip_rx_max_err_.load(std::memory_order_relaxed);
                    for (size_t k = 0; k < rx_pop_scratch_.size(); ++k) {
                        int32_t d = std::abs(refp[k] - rx_pop_scratch_[k]);
                        if (d > mx) mx = d;
                    }
                    aoip_rx_max_err_.store(mx, std::memory_order_relaxed);
                }
            }
            rx_prev_incomp = !full;

            if (rx_next_pop >= rx_first_f + kRxWarm) {
                rx_playout_.push_frame(rx_pop_scratch_.data(), 0U, 0);
                rx_tl_end = (rx_next_pop + 1ULL) * kBlockSamples;
                if (rx_playout_.in_link_gap() && full) {
                    bool locked_tl = false;
                    if (rx_tl_valid && rx_dac_on) {
                        const int64_t want = static_cast<int64_t>(rx_tl_end) -
                                             (static_cast<int64_t>(rx_pulls) * static_cast<int64_t>(kBlockSamples) + rx_tl_off);
                        if (want >= static_cast<int64_t>(kBlockSamples) + 4 && want <= 2000) {
                            const int64_t tgt    = static_cast<int64_t>(rx_playout_.target_delay_samples());
                            const int64_t ph_smp = tgt + static_cast<int64_t>(kBlockSamples) - want;
                            /* Exact phase shift delta vs locked sample_seq_64 timeline (0 samples!) */
                            rx_playout_.recenter_after_gap(static_cast<int32_t>(ph_smp * 256), 0U);
                            const int64_t actual_after = static_cast<int64_t>(rx_tl_end) -
                                                         static_cast<int64_t>(rx_playout_.fill_samples()) -
                                                         (static_cast<int64_t>(rx_pulls) * static_cast<int64_t>(kBlockSamples) + rx_tl_off);
                            aoip_rx_tl_delta_.store(static_cast<int32_t>(actual_after), std::memory_order_relaxed);
                            aoip_rx_tl_relocks_.fetch_add(1U, std::memory_order_relaxed);
                            locked_tl = true;
                        }
                    }
                    if (!locked_tl) {
                        rx_playout_.recenter_after_gap(0, ulac::sync::locked_start_margin_samples(kBlockSamples));
                    }
                    rx_in_gap = false;
                    aoip_rx_in_gap_.store(0U, std::memory_order_relaxed);
                }
                if (!rx_dac_on && rx_playout_.fill_samples() >= rx_playout_.target_delay_samples() + kBlockSamples / 2U) {
                    rx_playout_.set_start_margin(ulac::sync::locked_start_margin_samples(kBlockSamples));
                    rx_dac_on = true;
                    rx_next_pull_ns = static_cast<int64_t>(mono_ns());
                }
            }
            ++rx_next_pop;
        };

        auto pump_rx_playout = [&](int64_t now_ns) noexcept {
            if (!rx_started || !rx_dac_on) return;
            while (now_ns >= rx_next_pull_ns) {
                while (rx_playout_.fill_samples() < kBlockSamples + 8U && rx_next_pop < rx_max_f) {
                    rx_pop_one();
                }
                if (rx_last_pkt_ns > 0 && (rx_next_pull_ns - rx_last_pkt_ns) > kLinkGapThreshNs && !rx_in_gap) {
                    rx_in_gap = true;
                    aoip_rx_in_gap_.store(1U, std::memory_order_relaxed);
                    aoip_rx_gaps_.fetch_add(1U, std::memory_order_relaxed);
                    rx_playout_.enter_link_gap();
                }
                if (!rx_in_gap && !rx_playout_.in_link_gap() && !rx_prev_incomp &&
                    rx_playout_.fill_samples() >= kBlockSamples + 4U) {
                    rx_tl_off   = static_cast<int64_t>(rx_tl_end) -
                                  static_cast<int64_t>(rx_playout_.fill_samples()) -
                                  static_cast<int64_t>(rx_pulls) * static_cast<int64_t>(kBlockSamples);
                    rx_tl_valid = true;
                }
                const uint32_t next_buf = 1U - rx_dac_active_.load(std::memory_order_relaxed);
                rx_playout_.pull_frame(rx_dac_out_[next_buf].data());
                rx_dac_active_.store(next_buf, std::memory_order_release);
                ++rx_pulls;
                rx_next_pull_ns += 1000000LL; /* 1.000 ms @ 48 kHz */
            }
            aoip_rx_fill_.store(rx_playout_.fill_samples(), std::memory_order_relaxed);
            aoip_rx_ppm_.store(rx_playout_.stats().current_ppm, std::memory_order_relaxed);
            aoip_rx_underruns_.store(rx_playout_.stats().underruns, std::memory_order_relaxed);
        };

        auto lookup_peer_rx_port = [&](uint32_t ip_be) noexcept -> uint16_t {
            for (const auto &p : clnk_peers_) {
                if (p.valid && p.ip_be == ip_be && p.rx_port > 0U) return p.rx_port;
            }
            return CHRONO_PORT_SPLIT_TX_A;
        };

        uint16_t configured_split_ch = kNumChannels;
        auto send_clnk_session_to = [&](ulac::net::UdpEngine &eng, uint32_t ip_be, uint16_t port_host, uint16_t ch_cnt) noexcept {
            if (ip_be == 0U || port_host == 0U) return;
            const uint32_t sm = test_source_mode_.load(std::memory_order_relaxed);
            chrono::tandem::clnk::Session rep_s{};
            rep_s.channels    = ch_cnt;
            rep_s.frame_size  = kBlockSamples;
            rep_s.sample_rate = kSampleRate;
            rep_s.profile     = ULAC_PROFILE_L0;
            rep_s.fec         = 1U;
            rep_s.transport   = 0U;
            rep_s.test_signal = (sm == 3U) ? 2U : 0U;
            rep_s.verify_ok   = (sm == 3U) ? 1U : 0U;
            rep_s.bit_depth   = 24U;
            rep_s.stream_id   = kSplitStreamId;
            rep_s.session_id  = tx_session_id_.load(std::memory_order_relaxed);
            rep_s.seq_base    = 0ULL;
            uint8_t sbuf[36];
            chrono::tandem::clnk::write_session(rep_s, sbuf);
            ulac::net::TxIov siov{sbuf, 36U, nullptr, 0U};
            (void)eng.send_batch_iov(ulac::net::UdpDest{ip_be, htons(port_host), true}, &siov, 1U);
        };

        auto upsert_split_subscriber = [&](ulac::net::UdpEngine &eng, uint32_t ip_be, uint16_t port_host, uint64_t now_t) noexcept {
            if (ip_be == 0U || port_host == 0U) return;
            int found = -1;
            int free_slot = -1;
            int oldest = 0;
            uint64_t oldest_ns = UINT64_MAX;
            for (int si = 0; si < 8; ++si) {
                if (split_subs_[si].active && split_subs_[si].ip_be == ip_be && split_subs_[si].port == port_host) {
                    found = si;
                    break;
                }
                if (!split_subs_[si].active && free_slot < 0) free_slot = si;
                if (split_subs_[si].last_seen_ns < oldest_ns) {
                    oldest_ns = split_subs_[si].last_seen_ns;
                    oldest = si;
                }
            }
            const bool is_new = (found < 0);
            const int idx = (found >= 0) ? found : ((free_slot >= 0) ? free_slot : oldest);
            split_subs_[idx].active       = true;
            split_subs_[idx].ip_be        = ip_be;
            split_subs_[idx].port         = port_host;
            split_subs_[idx].last_seen_ns = now_t;

            if (!split_manual_pin_.load(std::memory_order_relaxed)) {
                split_dest_ip_be_.store(ip_be, std::memory_order_relaxed);
                split_dest_port_.store(port_host, std::memory_order_relaxed);
                struct in_addr ina{};
                ina.s_addr = ip_be;
                ::inet_ntop(AF_INET, &ina, audio_state_.split_dest_ip, sizeof(audio_state_.split_dest_ip));
                audio_state_.split_dest_port = port_host;
            }
            if (is_new && (quick_air_active_.load(std::memory_order_acquire) || split_tx_enabled_.load(std::memory_order_acquire))) {
                const uint16_t cur_ch = quick_air_active_.load(std::memory_order_acquire)
                    ? split_tx_ch_.load(std::memory_order_acquire)
                    : static_cast<uint16_t>(test_active_ch_.load(std::memory_order_relaxed));
                send_clnk_session_to(eng, ip_be, port_host, cur_ch);
                manifest_dirty_.store(true, std::memory_order_release);
            }
        };

        auto ingest_udp_engine = [&](ulac::net::UdpEngine &eng, bool is_path_b, bool is_primary_50210) noexcept {
            for (;;) {
                const uint32_t nr = eng.recv_batch(rx_dgs, 64U, rx_batch_buf.data(), 1536U);
                for (uint32_t i = 0; i < nr; ++i) {
                    const uint8_t *d   = rx_dgs[i].data;
                    const uint16_t len = rx_dgs[i].len;
                    const int64_t  tns = rx_dgs[i].rx_ns;
                    pump_rx_playout(tns);

                    /* 1) PTP-Lite Clock Sync Request/Response on :50210 */
                    if (is_primary_50210) {
                        ulac::net::PtpLitePacket ptp{};
                        if (ulac::net::parse_ptp_packet(d, len, ptp)) {
                            if (ptp.type == 1U) {
                                ptp.type  = 2U;
                                ptp.t2_ns = tns;
                                ptp.t3_ns = ulac::net::monotonic_time_ns();
                                uint8_t rep[ulac::net::kPtpBytes];
                                ulac::net::serialize_ptp_packet(ptp, rep);
                                ulac::net::TxIov piov{rep, static_cast<uint16_t>(sizeof(rep)), nullptr, 0U};
                                (void)eng.send_batch_iov(ulac::net::UdpDest{rx_dgs[i].src_ip, htons(rx_dgs[i].src_port), true}, &piov, 1U);
                                /* Auto-subscribe active CrossLink RX client probing Xeon on :50210! */
                                if (quick_air_active_.load(std::memory_order_acquire) || !split_manual_pin_.load(std::memory_order_relaxed)) {
                                    upsert_split_subscriber(eng, rx_dgs[i].src_ip, rx_dgs[i].src_port, static_cast<uint64_t>(tns));
                                }
                            }
                            continue;
                        }

                        /* 2) CLNK v2 SESSION / BYE / PING / PONG on :50210 */
                        if (chrono::tandem::clnk::is_clnk(d, len)) {
                            chrono::tandem::clnk::Session cs{};
                            uint32_t bye_sid = 0;
                            chrono::tandem::clnk::Type pt{};
                            uint64_t t0_ns = 0;
                            if (chrono::tandem::clnk::read_session(d, len, cs)) {
                                clnk_session_active_.store(1U, std::memory_order_relaxed);
                                const bool want_verify = (cs.verify_ok != 0U && cs.test_signal == 2U &&
                                                          cs.channels == kNumChannels && cs.frame_size == kBlockSamples);
                                if (!rx_started || rx_session_id != cs.session_id || rx_stream_id != cs.stream_id) {
                                    reset_rx_stream(cs.stream_id, cs.session_id, cs.seq_base, want_verify);
                                }
                                /* Auto-lock symmetric Split TX back to CrossLink client if not manually pinned elsewhere! */
                                const uint16_t peer_rx_pt = lookup_peer_rx_port(rx_dgs[i].src_ip);
                                upsert_split_subscriber(eng, rx_dgs[i].src_ip, peer_rx_pt, static_cast<uint64_t>(tns));
                                if (!split_manual_pin_.load(std::memory_order_relaxed) ||
                                    !split_tx_enabled_.load(std::memory_order_relaxed)) {
                                    const bool was_off = !split_tx_enabled_.load(std::memory_order_relaxed);
                                    split_dest_ip_be_.store(rx_dgs[i].src_ip, std::memory_order_relaxed);
                                    split_dest_port_.store(peer_rx_pt, std::memory_order_relaxed);
                                    if (was_off) {
                                        /* Drop stale ring backlog & emit immediate CLNK v2 SESSION before Frame 0 media! */
                                        split_r_.store(split_w_.load(std::memory_order_acquire), std::memory_order_release);
                                        const uint16_t cur_ch = quick_air_active_.load(std::memory_order_acquire)
                                            ? split_tx_ch_.load(std::memory_order_acquire)
                                            : static_cast<uint16_t>(test_active_ch_.load(std::memory_order_relaxed));
                                        send_clnk_session_to(eng, rx_dgs[i].src_ip, peer_rx_pt, cur_ch);
                                        last_clnk_sess_ns = static_cast<uint64_t>(tns);
                                    }
                                    split_tx_enabled_.store(true, std::memory_order_release);
                                    struct in_addr ina{};
                                    ina.s_addr = rx_dgs[i].src_ip;
                                    ::inet_ntop(AF_INET, &ina, audio_state_.split_dest_ip, sizeof(audio_state_.split_dest_ip));
                                    audio_state_.split_dest_port  = peer_rx_pt;
                                    audio_state_.split_tx_enabled = 1U;
                                    audio_state_.hub_state        = CHRONO_HUB_LOCKED_STREAMING;
                                }
                            } else if (chrono::tandem::clnk::read_bye(d, len, bye_sid)) {
                                for (auto &sb : split_subs_) {
                                    if (sb.active && sb.ip_be == rx_dgs[i].src_ip &&
                                        (sb.port == rx_dgs[i].src_port || sb.port == lookup_peer_rx_port(rx_dgs[i].src_ip))) {
                                        sb.active = false;
                                    }
                                }
                                if (rx_session_id == bye_sid) {
                                    clnk_session_active_.store(0U, std::memory_order_relaxed);
                                    rx_started = false;
                                    rx_dac_on  = false;
                                    rx_in_gap  = false;
                                    aoip_rx_in_gap_.store(0U, std::memory_order_relaxed);
                                    if (!split_manual_pin_.load(std::memory_order_relaxed) &&
                                        !quick_air_active_.load(std::memory_order_acquire)) {
                                        split_tx_enabled_.store(false, std::memory_order_release);
                                        audio_state_.split_tx_enabled = 0U;
                                        audio_state_.hub_state        = CHRONO_HUB_STANDBY;
                                    }
                                }
                            } else if (chrono::tandem::clnk::read_ping_pong(d, len, pt, t0_ns) &&
                                       pt == chrono::tandem::clnk::kPing) {
                                uint8_t pong[14];
                                chrono::tandem::clnk::write_ping_pong(chrono::tandem::clnk::kPong, t0_ns, pong);
                                ulac::net::TxIov piov{pong, 14U, nullptr, 0U};
                                (void)eng.send_batch_iov(ulac::net::UdpDest{rx_dgs[i].src_ip, htons(rx_dgs[i].src_port), true}, &piov, 1U);
                                /* Register CrossLink Studio RX subscriber from its media socket kPing! */
                                if (quick_air_active_.load(std::memory_order_acquire) || !split_manual_pin_.load(std::memory_order_relaxed)) {
                                    upsert_split_subscriber(eng, rx_dgs[i].src_ip, rx_dgs[i].src_port, static_cast<uint64_t>(tns));
                                    if (quick_air_active_.load(std::memory_order_acquire)) {
                                        split_tx_enabled_.store(true, std::memory_order_release);
                                        audio_state_.split_tx_enabled = 1U;
                                        audio_state_.hub_state        = CHRONO_HUB_LOCKED_STREAMING;
                                    }
                                }
                            }
                            continue;
                        }
                    }

                    /* 3) ULAC-256 Container v3 / RAID-6 Media & FEC Superframe Segments */
                    ulac::transport::ChronoHeader hdr{};
                    if (!ulac::transport::parse_chrono_header(d, len, hdr)) continue;
                    const bool is_fec = (hdr.version_flags & ulac::transport::kFlagIsFec) != 0U;

                    if (!rx_started) {
                        if (is_fec) continue;
                        rx_stream_id = hdr.stream_id;
                        rx_started   = true;
                        rx_first_f = rx_next_pop = rx_max_f = hdr.sample_seq_64 / kBlockSamples;
                    } else if (hdr.stream_id != rx_stream_id && !is_fec) {
                        reset_rx_stream(hdr.stream_id, hdr.stream_id, hdr.sample_seq_64, false);
                        rx_started = true;
                        rx_first_f = rx_next_pop = rx_max_f = hdr.sample_seq_64 / kBlockSamples;
                    } else if (hdr.stream_id != rx_stream_id) {
                        continue;
                    }

                    aoip_rx_pkts_.fetch_add(1ULL, std::memory_order_relaxed);
                    rx_last_pkt_ns = tns;

                    if (!is_fec) {
                        if (!rx_dedup_.accept(hdr.sample_seq_64, hdr.tile_id, is_path_b, hdr.frame_samples)) {
                            smpte_dedup_merged_.store(rx_dedup_.duplicates_dropped(), std::memory_order_relaxed);
                            continue;
                        }
                        smpte_dedup_merged_.store(rx_dedup_.duplicates_dropped(), std::memory_order_relaxed);
                        const uint64_t f = hdr.sample_seq_64 / kBlockSamples;
                        if (rx_in_gap && f > rx_max_f && f > rx_next_pop) {
                            rx_next_pop = f;
                            rx_max_f    = f;
                        }
                        if (f > rx_max_f) rx_max_f = f;
                    }

                    while (rx_max_f >= rx_next_pop + kRxReorder) rx_pop_one();
                    rx_matrix_.ingest_packet(d, len);
                    while (rx_next_pop <= rx_max_f && rx_matrix_.frame_complete(rx_next_pop * kBlockSamples)) {
                        rx_pop_one();
                    }
                }
                if (nr < 64U) break;
            }
        };

        while (!g_stop.load(std::memory_order_acquire)) {
            /* Dynamic ASRC bypass toggle check */
            const bool want_byp = aoip_rx_asrc_bypass_req_.load(std::memory_order_acquire);
            if (want_byp != cur_asrc_bypass) {
                cur_asrc_bypass = want_byp;
                rx_playout_.configure(kNumChannels, kBlockSamples, 24U, ULAC_BUFFER_LOCKED,
                                      4U * kBlockSamples, 2U * kBlockSamples, 20U * kBlockSamples,
                                      /*clock_sync_disabled=*/cur_asrc_bypass, 2048U, kSampleRate);
                rx_started = false;
                rx_dac_on  = false;
            }

            /* 0. Service incoming packets on :50210 (unified duplex), :50214 (Path A return), :50218 (Path B return) */
            ingest_udp_engine(udp_tx_,   false, true);
            ingest_udp_engine(udp_rx_a_, false, false);
            ingest_udp_engine(udp_rx_b_, true,  false);
            pump_rx_playout(static_cast<int64_t>(mono_ns()));

            /* 0b. Service CLNK v2 Discovery (:50300), LVSP (:5028), and Signed CSPL2 Control (:50211) */
            const uint64_t now_ns = mono_ns();
            service_discovery_and_cspl2_rx(now_ns, last_beacon_ns);

            /* 1. Pop next 1 ms 256-ch Split block from Core 4 (with short 500 us wait so RX stays sub-ms responsive!) */
            uint32_t r = split_r_.load(std::memory_order_relaxed);
            uint32_t w = split_w_.load(std::memory_order_acquire);
            if (r == w) {
                uint32_t nv = split_notify_.load(std::memory_order_acquire);
                if (split_r_.load(std::memory_order_relaxed) == split_w_.load(std::memory_order_acquire)) {
                    struct timespec fts{0, 400000L}; /* 400 us max sleep -> keeps AoIP RX & PTP-Lite ultra-responsive */
                    (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&split_notify_),
                                    FUTEX_WAIT_PRIVATE, nv, &fts, nullptr, 0);
                }
                continue;
            }

            if ((w - r) >= (kSplitRingSlots - 2U)) r = w - (kSplitRingSlots / 2U);
            const SplitTxBlock &blk = split_ring_[r & (kSplitRingSlots - 1U)];
            split_r_.store(r + 1U, std::memory_order_release);

            if (!split_tx_enabled_.load(std::memory_order_acquire)) continue;

            /* Build active multi-subscriber destination list (pinned peer + up to 8 dynamic CrossLink Studio subscribers) */
            const bool qa_live = quick_air_active_.load(std::memory_order_acquire);
            if (qa_live) {
                for (const auto &cp : clnk_peers_) {
                    /* Only auto-push via broadcast beacon to canonical :50210 studio nodes (never hijack ephemeral unit-test ports!) */
                    const uint16_t prt = cp.rx_port ? cp.rx_port : CHRONO_PORT_SPLIT_TX_A;
                    if (cp.valid && prt == CHRONO_PORT_SPLIT_TX_A &&
                        (now_ns <= cp.seen_ns + 6000000000ULL) && (cp.rx_mode == 1U || cp.rx_mode == 2U)) {
                        upsert_split_subscriber(udp_tx_, cp.ip_be, prt, cp.seen_ns);
                    }
                }
            }
            ulac::net::UdpDest dests[9]{};
            uint32_t ndests = 0U;
            const uint32_t pinned_ip = split_dest_ip_be_.load(std::memory_order_relaxed);
            const uint16_t pinned_pt = split_dest_port_.load(std::memory_order_relaxed);
            if (split_manual_pin_.load(std::memory_order_relaxed) && pinned_ip != 0U) {
                dests[ndests++] = ulac::net::UdpDest{pinned_ip, htons(pinned_pt), true};
            }
            uint32_t sub_cnt = 0U;
            for (auto &sb : split_subs_) {
                if (!sb.active) continue;
                if (now_ns > sb.last_seen_ns + 8000000000ULL) {
                    sb.active = false;
                    continue;
                }
                ++sub_cnt;
                const uint16_t p_be = htons(sb.port);
                bool dup = false;
                for (uint32_t d = 0; d < ndests; ++d) {
                    if (dests[d].ip_be == sb.ip_be && dests[d].port_be == p_be) { dup = true; break; }
                }
                if (!dup && ndests < 9U) {
                    dests[ndests++] = ulac::net::UdpDest{sb.ip_be, p_be, true};
                }
            }
            active_sub_count_.store(sub_cnt, std::memory_order_relaxed);
            if (ndests == 0U && pinned_ip != 0U) {
                dests[ndests++] = ulac::net::UdpDest{pinned_ip, htons(pinned_pt), true};
            }
            if (ndests == 0U) continue;
            const ulac::net::UdpDest &dest = dests[0];

            /* Reconfigure ULAC-256 v3 Packetizer dynamically when active Split channel count changes (8..256 ch) */
            const uint16_t want_split_ch = qa_live
                ? split_tx_ch_.load(std::memory_order_acquire)
                : static_cast<uint16_t>(test_active_ch_.load(std::memory_order_relaxed));
            if (want_split_ch != configured_split_ch && want_split_ch >= 1U && want_split_ch <= kNumChannels) {
                configured_split_ch = want_split_ch;
                ulac_config_t ucfg{};
                ucfg.num_channels  = configured_split_ch;
                ucfg.frame_size    = kBlockSamples;
                ucfg.bit_depth     = 24U;
                ucfg.tile_size     = 16U;
                ucfg.qmode         = ULAC_QMODE_PROFILE;
                ucfg.profile       = ULAC_PROFILE_L0;
                ucfg.noise_shaping = ULAC_NS_NONE;
                ucfg.num_threads   = 1U;
                split_pktz_.configure(ucfg, kSplitStreamId,
                                      ulac::transport::fec_media_bytes_for(ulac::transport::kChronoStdUdpBytes));
                split_fec_.reset();
                last_clnk_sess_ns = 0ULL; /* Emit immediate CLNK v2 SESSION with new channel geometry! */
            }

            /* 2. Periodically emit CLNK v2 SESSION every 250 ms on :50210 to all active subscribers */
            if ((now_ns - last_clnk_sess_ns) >= 250000000ULL) {
                last_clnk_sess_ns = now_ns;
                const uint32_t sm = test_source_mode_.load(std::memory_order_relaxed);
                chrono::tandem::clnk::Session sess{};
                sess.channels    = configured_split_ch;
                sess.frame_size  = kBlockSamples;
                sess.sample_rate = kSampleRate;
                sess.profile     = ULAC_PROFILE_L0;
                sess.fec         = 1U; /* RAID-6 */
                sess.transport   = 0U; /* Eth1472 */
                sess.test_signal = (sm == 3U) ? 2U : 0U;
                sess.verify_ok   = (sm == 3U) ? 1U : 0U;
                sess.bit_depth   = 24U;
                sess.stream_id   = kSplitStreamId;
                sess.session_id  = tx_session_id_.load(std::memory_order_relaxed);
                sess.seq_base    = 0ULL;
                uint8_t sbuf[36];
                chrono::tandem::clnk::write_session(sess, sbuf);
                ulac::net::TxIov siov{sbuf, 36U, nullptr, 0U};
                for (uint32_t d = 0; d < ndests; ++d) {
                    (void)udp_tx_.send_batch_iov(dests[d], &siov, 1U);
                }
            }

            /* 3. Packetize 256-ch ULAC-256 Container v3 + 4-Lane RAID-6 (34,32) */
            uint32_t nseg = split_pktz_.packetize_superframe_iov(
                blk.pcm_planar, blk.sample_seq, blk.capture_pts_ns, segs, 64U
            );
            if (nseg == 0U) continue;

            uint32_t niov = 0;
            uint32_t nrep = 0;
            uint64_t tx_bytes_add = 0;

            for (uint32_t s = 0; s < nseg && niov < 72U; ++s) {
                uint32_t seq = pkt_seq++;
                segs[s].hdr[12] = static_cast<uint8_t>(seq & 0xFFU);
                segs[s].hdr[13] = static_cast<uint8_t>((seq >> 8) & 0xFFU);
                segs[s].hdr[14] = static_cast<uint8_t>((seq >> 16) & 0xFFU);
                segs[s].hdr[15] = static_cast<uint8_t>((seq >> 24) & 0xFFU);

                iovs[niov++] = ulac::net::TxIov{segs[s].hdr, static_cast<uint16_t>(ulac::transport::kSfTxHdrBytes),
                                                segs[s].data, segs[s].len};
                tx_bytes_add += ulac::transport::kSfTxHdrBytes + segs[s].len;

                if (split_fec_.push_media_iov(seq, segs[s].hdr, static_cast<uint16_t>(ulac::transport::kSfTxHdrBytes),
                                              segs[s].data, segs[s].len)) {
                    while (nrep < 16U && niov < 80U &&
                           split_fec_.pop_repair_iov(kSplitStreamId, blk.sample_seq, blk.capture_pts_ns,
                                                     kBlockSamples, repairs[nrep], false)) {
                        iovs[niov++] = ulac::net::TxIov{
                            repairs[nrep].hdr,
                            static_cast<uint16_t>(ulac::transport::kChronoHeaderBytes + ulac::transport::kFecRepairHdrBytes),
                            repairs[nrep].sym,
                            repairs[nrep].sym_len
                        };
                        tx_bytes_add += ulac::transport::kChronoHeaderBytes + ulac::transport::kFecRepairHdrBytes + repairs[nrep].sym_len;
                        nrep++;
                    }
                }
            }

            /* 4. Hardware 75 us Micro-Burst Pacing (prevents RTL8111H TX FIFO overflow!) */
            const uint8_t  dmask    = smpte_drop_mask_.load(std::memory_order_acquire);
            const bool     dual_on  = smpte_dual_path_.load(std::memory_order_acquire);
            const uint32_t burst_sz = (niov <= 32U) ? 8U : 14U;
            uint32_t sent = 0;

            ulac::net::UdpDest dest_b{};
            if (dual_on) {
                uint32_t ip_b = smpte_path_b_ip_be_.load(std::memory_order_relaxed);
                dest_b.ip_be   = (ip_b != 0U) ? ip_b : dest.ip_be;
                dest_b.port_be = htons(smpte_path_b_port_.load(std::memory_order_relaxed));
                dest_b.valid   = true;
            }

            struct timespec pace_ts{};
            ::clock_gettime(CLOCK_MONOTONIC, &pace_ts);

            for (uint32_t off = 0; off < niov; off += burst_sz) {
                const uint32_t cnt = std::min<uint32_t>(burst_sz, niov - off);
                if ((dmask & 1U) == 0U) {
                    for (uint32_t d = 0; d < ndests; ++d) {
                        uint32_t sa = udp_tx_.send_batch_iov(dests[d], iovs + off, cnt);
                        if (d == 0U) {
                            smpte_path_a_pkts_.fetch_add(sa, std::memory_order_relaxed);
                            sent += sa;
                        }
                    }
                }
                if (dual_on && (dmask & 2U) == 0U) {
                    uint32_t sb = udp_tx_b_.send_batch_iov(dest_b, iovs + off, cnt);
                    smpte_path_b_pkts_.fetch_add(sb, std::memory_order_relaxed);
                    sent += sb;
                }
                if (off + cnt < niov) {
                    /* Drain incoming RX packets during micro-burst pacing window & sleep exact 75 us */
                    ingest_udp_engine(udp_tx_,   false, true);
                    ingest_udp_engine(udp_rx_a_, false, false);
                    add_ns(pace_ts, static_cast<uint64_t>(kTxMicroBurstUs) * 1000ULL);
                    while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &pace_ts, nullptr) == EINTR) {}
                }
            }

            split_tx_packets_.fetch_add(sent, std::memory_order_relaxed);
            split_tx_bytes_.fetch_add(tx_bytes_add, std::memory_order_relaxed);
            split_tx_frames_.fetch_add(1U, std::memory_order_relaxed);

            /* 5. Emit 60 Hz 256-Channel HMAC-SHA256-64 Signed CSPL2 Tandem Split Manifest on :50211 */
            uint64_t t_after = mono_ns();
            const bool dirty_now = manifest_dirty_.exchange(false, std::memory_order_acq_rel);
            if (manifest_fd_ >= 0 && (dirty_now || (t_after - last_manifest_ns >= 16666667ULL))) {
                last_manifest_ns = t_after;
                /* On dirty trigger (e.g. Quick-Air start or new subscriber), burst 8 chunks (16 track names) at once! */
                const uint32_t nburst = dirty_now ? 8U : 1U;
                for (uint32_t b = 0; b < nburst; ++b) {
                    emit_cspl2_manifest(dest.ip_be, static_cast<uint16_t>(CHRONO_PORT_MANIFEST), cspl2_tx_nonce, name_cycle_base);
                }
            }
        }
    }

    void service_discovery_and_cspl2_rx(uint64_t now_ns, uint64_t &last_beacon_ns) noexcept {
        /* 1. Broadcast CLNK v2 Beacon on :50300 every 500 ms + respond to incoming CLNK probes */
        if (clnk_disc_fd_ >= 0) {
            uint8_t dbuf[256];
            struct sockaddr_in src{};
            socklen_t slen = sizeof(src);
            for (int k = 0; k < 16; ++k) {
                ssize_t nr = ::recvfrom(clnk_disc_fd_, dbuf, sizeof(dbuf), MSG_DONTWAIT,
                                        reinterpret_cast<struct sockaddr *>(&src), &slen);
                if (nr <= 0) break;
                chrono::tandem::clnk::Beacon rb{};
                if (chrono::tandem::clnk::read_beacon(dbuf, static_cast<size_t>(nr), rb)) {
                    /* Ignore our own broadcast reflection */
                    if (std::strcmp(rb.name, hostname_) == 0 && rb.port == CHRONO_PORT_SPLIT_TX_A) continue;
                    /* Cache discovered CrossLink client's RX port */
                    size_t slot = 0;
                    uint64_t oldest = UINT64_MAX;
                    for (size_t i = 0; i < clnk_peers_.size(); ++i) {
                        if (clnk_peers_[i].valid && clnk_peers_[i].ip_be == src.sin_addr.s_addr) {
                            slot = i;
                            break;
                        }
                        if (!clnk_peers_[i].valid) { slot = i; break; }
                        if (clnk_peers_[i].seen_ns < oldest) { oldest = clnk_peers_[i].seen_ns; slot = i; }
                    }
                    clnk_peers_[slot].valid   = true;
                    clnk_peers_[slot].ip_be   = src.sin_addr.s_addr;
                    clnk_peers_[slot].rx_port = rb.port ? rb.port : CHRONO_PORT_SPLIT_TX_A;
                    clnk_peers_[slot].rx_mode = rb.mode;
                    clnk_peers_[slot].seen_ns = now_ns;
                    std::snprintf(clnk_peers_[slot].name, sizeof(clnk_peers_[slot].name),
                                  "%.*s", static_cast<int>(sizeof(clnk_peers_[slot].name) - 1U), rb.name);
                    std::snprintf(audio_state_.clnk_peer_name, sizeof(audio_state_.clnk_peer_name),
                                  "%.*s", static_cast<int>(sizeof(audio_state_.clnk_peer_name) - 1U), rb.name);

                    /* Immediate unicast CLNK v2 Beacon reply so `--discover` finds Xeon in < 5 ms! */
                    send_clnk_beacon(&src);
                }
            }
            if ((now_ns - last_beacon_ns) >= 500000000ULL) {
                last_beacon_ns = now_ns;
                send_clnk_beacon(nullptr);
            }
        }

        /* 2. Respond to LVSP discovery probes on :5028 */
        if (lvsp_disc_fd_ >= 0) {
            char lbuf[256];
            struct sockaddr_in src{};
            socklen_t slen = sizeof(src);
            while (::recvfrom(lvsp_disc_fd_, lbuf, sizeof(lbuf), MSG_DONTWAIT,
                              reinterpret_cast<struct sockaddr *>(&src), &slen) > 0) {
                char rep[128];
                int n = std::snprintf(rep, sizeof(rep),
                                      "CHRONO_STAGEBOX|%s|%s|50210|256|48000",
                                      hostname_, CHRONO_VERSION_FULL);
                if (n > 0) {
                    (void)::sendto(lvsp_disc_fd_, rep, static_cast<size_t>(n), MSG_DONTWAIT,
                                   reinterpret_cast<const struct sockaddr *>(&src), sizeof(src));
                }
            }
        }

        /* 3. Verify incoming CSPL2 remote preamp / tie-line control datagrams on :50211 (HMAC-SHA256-64 + Anti-Replay) */
        if (manifest_fd_ >= 0) {
            uint8_t cbuf[512];
            struct sockaddr_in src{};
            socklen_t slen = sizeof(src);
            for (int k = 0; k < 16; ++k) {
                ssize_t nr = ::recvfrom(manifest_fd_, cbuf, sizeof(cbuf), MSG_DONTWAIT,
                                        reinterpret_cast<struct sockaddr *>(&src), &slen);
                if (nr <= 0) break;
                const bool req_hmac = hmac_required_.load(std::memory_order_acquire);
                chrono::tandem::Cspl2ControlPacket ctl{};
                if (!chrono::tandem::verify_cspl2_control(cbuf, static_cast<size_t>(nr),
                                                          tandem_key_, req_hmac, &cspl2_replay_, ctl)) {
                    auth_rejected_pkts_.fetch_add(1ULL, std::memory_order_relaxed);
                    continue;
                }
                cspl2_rx_cmds_.fetch_add(1ULL, std::memory_order_relaxed);
                if (ctl.cmd_op == CHRONO_CSPL2_CMD_SET_PREAMP && ctl.channel < kNumChannels && bus_) {
                    ChronoCommandSlot cmd{};
                    cmd.opcode         = CHRONO_CMD_SET_STAGE_PREAMP;
                    cmd.actor_role     = 2U; /* Engineer */
                    cmd.issued_mono_ns = now_ns;
                    cmd.param_u32[0]   = ctl.channel;
                    cmd.param_u32[1]   = (ctl.param_u32 >> 2) & 1U;
                    cmd.param_i32[0]   = ctl.param_i16;
                    (void)chrono_cmd_enqueue(bus_, cmd);

                    if ((ctl.param_u32 & 0x08U) != 0U) {
                        ChronoCommandSlot cmd48{};
                        cmd48.opcode         = CHRONO_CMD_SET_CHANNEL_48V_PAD;
                        cmd48.actor_role     = 2U;
                        cmd48.issued_mono_ns = now_ns;
                        cmd48.param_u32[0]   = ctl.channel;
                        cmd48.param_u32[1]   = (ctl.param_u32 & 0x01U) ? 1U : 0U;
                        cmd48.param_u32[2]   = (ctl.param_u32 & 0x02U) ? 1U : 0U;
                        cmd48.param_u32[3]   = (ctl.param_u32 & 0x04U) ? 1U : 0U;
                        (void)chrono_cmd_enqueue(bus_, cmd48);
                    }
                } else if (ctl.cmd_op == CHRONO_CSPL2_CMD_SET_TIELINE && bus_) {
                    ChronoCommandSlot cmd{};
                    cmd.opcode         = CHRONO_CMD_SET_TIE_LINE;
                    cmd.actor_role     = 2U;
                    cmd.issued_mono_ns = now_ns;
                    cmd.param_u32[0]   = ctl.channel & 3U;
                    cmd.param_u32[1]   = (ctl.param_u32 != 0U) ? 1U : 0U;
                    (void)chrono_cmd_enqueue(bus_, cmd);
                } else if (ctl.cmd_op == CHRONO_CSPL2_CMD_PING_SUB) {
                    /* Authenticated studio manifest subscriber (8-slot fan-out so BroadcastDAW + CrossLink + SDK coexist on 1 PC) */
                    int slot_idx = -1;
                    int oldest_idx = 0;
                    uint64_t oldest_ns = UINT64_MAX;
                    for (int si = 0; si < 8; ++si) {
                        if (cspl2_subs_[si].valid &&
                            cspl2_subs_[si].addr.sin_addr.s_addr == src.sin_addr.s_addr &&
                            cspl2_subs_[si].addr.sin_port == src.sin_port) {
                            slot_idx = si;
                            break;
                        }
                        if (!cspl2_subs_[si].valid && slot_idx < 0) slot_idx = si;
                        if (cspl2_subs_[si].last_seen_ns < oldest_ns) {
                            oldest_ns = cspl2_subs_[si].last_seen_ns;
                            oldest_idx = si;
                        }
                    }
                    if (slot_idx < 0) slot_idx = oldest_idx;
                    cspl2_subs_[slot_idx].addr         = src;
                    cspl2_subs_[slot_idx].last_seen_ns = now_ns;
                    cspl2_subs_[slot_idx].valid        = true;
                    manifest_dirty_.store(true, std::memory_order_release);
                } else if (ctl.cmd_op == CHRONO_CSPL2_CMD_SET_TAP && ctl.channel < kNumChannels && bus_) {
                    ChronoCommandSlot cmd{};
                    cmd.opcode         = CHRONO_CMD_SET_SPLIT_TAP;
                    cmd.actor_role     = 2U;
                    cmd.issued_mono_ns = now_ns;
                    cmd.param_u32[0]   = ctl.channel;
                    cmd.param_u32[1]   = (ctl.param_u32 != 0U || ctl.param_i16 != 0) ? CHRONO_TAP_POST_CLEAN : CHRONO_TAP_PRE_DSP;
                    (void)chrono_cmd_enqueue(bus_, cmd);
                }
            }
        }
    }

    void send_clnk_beacon(const struct sockaddr_in *unicast_to) noexcept {
        if (clnk_disc_fd_ < 0) return;
        chrono::tandem::clnk::Beacon b{};
        std::snprintf(b.name, sizeof(b.name), "%s", hostname_);
        b.port     = CHRONO_PORT_SPLIT_TX_A;
        b.mode     = 2U; /* Duplex Stagebox Server */
        const bool qa_live = quick_air_active_.load(std::memory_order_acquire);
        b.channels = qa_live ? quick_air_channels_.load(std::memory_order_relaxed) : kNumChannels;
        uint32_t nid = 2166136261U;
        for (const char *p = hostname_; *p; ++p) { nid ^= static_cast<uint8_t>(*p); nid *= 16777619U; }
        b.node_id = nid;
        b.on_air_streaming = qa_live ? 1U : (split_tx_enabled_.load(std::memory_order_relaxed) ? 1U : 0U);
        b.source_kind      = qa_live ? quick_air_source_.load(std::memory_order_relaxed) : 0U;
        std::snprintf(b.source_title, sizeof(b.source_title), "%.47s",
                      audio_state_.quick_air_label[0] ? audio_state_.quick_air_label : "Очікування пуску");

        uint8_t pkt[99];
        const size_t pkt_len = chrono::tandem::clnk::write_beacon_ext(b, pkt);

        if (unicast_to != nullptr) {
            (void)::sendto(clnk_disc_fd_, pkt, pkt_len, MSG_DONTWAIT,
                           reinterpret_cast<const struct sockaddr *>(unicast_to), sizeof(*unicast_to));
            clnk_beacons_tx_.fetch_add(1U, std::memory_order_relaxed);
            return;
        }

        /* Broadcast on all active IPv4 subnet broadcast addresses + 255.255.255.255 */
        struct ifaddrs *ifa_head = nullptr;
        if (::getifaddrs(&ifa_head) == 0) {
            for (auto *ifa = ifa_head; ifa != nullptr; ifa = ifa->ifa_next) {
                if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
                if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) continue;
                if ((ifa->ifa_flags & IFF_BROADCAST) != 0 && ifa->ifa_broadaddr != nullptr) {
                    struct sockaddr_in dst = *reinterpret_cast<const struct sockaddr_in *>(ifa->ifa_broadaddr);
                    dst.sin_port = htons(CHRONO_PORT_CLNK_DISC);
                    (void)::sendto(clnk_disc_fd_, pkt, pkt_len, MSG_DONTWAIT,
                                   reinterpret_cast<const struct sockaddr *>(&dst), sizeof(dst));
                }
            }
            ::freeifaddrs(ifa_head);
        }
        struct sockaddr_in all{};
        all.sin_family      = AF_INET;
        all.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        all.sin_port        = htons(CHRONO_PORT_CLNK_DISC);
        (void)::sendto(clnk_disc_fd_, pkt, pkt_len, MSG_DONTWAIT,
                       reinterpret_cast<const struct sockaddr *>(&all), sizeof(all));
        clnk_beacons_tx_.fetch_add(1U, std::memory_order_relaxed);
    }

    void emit_cspl2_manifest(uint32_t dst_ip_be, uint16_t dst_port, uint64_t &nonce_counter, uint8_t &name_base) noexcept {
        ChronoAudioState snap{};
        if (!chrono_audio_read(bus_, snap, 8U)) return;

        chrono::tandem::Cspl2ManifestPacket pkt{};
        pkt.flags = CHRONO_CSPL2_FLAG_HMAC64;
        if (snap.tie_line_studio_ptt) pkt.flags |= CHRONO_CSPL2_FLAG_STUDIO_PTT;
        if (snap.tie_line_stage_ptt)  pkt.flags |= CHRONO_CSPL2_FLAG_STAGE_PTT;
        if (snap.cue_dim_active)      pkt.flags |= CHRONO_CSPL2_FLAG_CUE_DIM;
        if (bus_ && bus_->telemetry.on_air_locked) pkt.flags |= CHRONO_CSPL2_FLAG_ON_AIR;

        pkt.active_scene_id = snap.active_scene_id;
        pkt.seq_nonce       = ++nonce_counter;
        pkt.split_rev_64    = snap.manifest_revision;
        pkt.cue_dim_db_x10  = snap.cue_dim_db_x10;
        pkt.active_channels = snap.active_audio_ch;
        pkt.sample_rate     = snap.sample_rate;

        std::memcpy(pkt.phantom_48v, snap.phantom_48v_mask, sizeof(pkt.phantom_48v));
        std::memcpy(pkt.pad_on,      snap.pad_on_mask,      sizeof(pkt.pad_on));
        std::memcpy(pkt.phase_inv,   snap.phase_inv_mask,   sizeof(pkt.phase_inv));

        for (uint32_t c = 0; c < kNumChannels; ++c) {
            const uint32_t w = c >> 6;
            const uint64_t b = 1ULL << (c & 63U);
            if (snap.tap_mode[c] == CHRONO_TAP_POST_CLEAN) pkt.tap_post_clean[w] |= b;
            if (snap.stage_muted[c])                       pkt.stage_muted[w]    |= b;
            if (snap.hot_spare_active_b[c])                pkt.hot_spare_b[w]    |= b;
            if (snap.adc_clip_alert[c])                    pkt.clip_alert[w]     |= b;
            if (snap.recall_safe[c])                       pkt.recall_safe[w]    |= b;
            pkt.analog_gain_db_x10[c]      = snap.stage_preamp_db_x10[c];
            pkt.studio_trim_comp_db_x10[c] = snap.studio_trim_comp_db_x10[c];
        }

        pkt.name_chunk_base  = name_base;
        pkt.name_chunk_count = 2U;
        pkt.clip_alert_count = static_cast<uint16_t>(std::min<uint32_t>(snap.clip_alert_count, 65535U));
        pkt.ch0_fb_notch_hz  = snap.feedback_notch_hz[0][0];
        for (uint32_t k = 0; k < 2U; ++k) {
            const uint32_t ch_idx = (static_cast<uint32_t>(name_base) + k) & 255U;
            std::snprintf(pkt.ch_names[k], sizeof(pkt.ch_names[k]),
                          "%.*s", static_cast<int>(sizeof(pkt.ch_names[k]) - 1U), snap.channel_name[ch_idx]);
        }
        const uint32_t cycle_mod = (snap.quick_air_active && snap.quick_air_channels > 0U && snap.quick_air_channels <= 64U)
            ? 64U : 256U;
        name_base = static_cast<uint8_t>((static_cast<uint32_t>(name_base) + 2U) % cycle_mod);

        chrono::tandem::sign_cspl2_manifest(pkt, tandem_key_);

        struct sockaddr_in msa{};
        msa.sin_family      = AF_INET;
        msa.sin_addr.s_addr = dst_ip_be;
        msa.sin_port        = htons(dst_port);
        if (dst_ip_be != 0U) {
            (void)::sendto(manifest_fd_, &pkt, sizeof(pkt), MSG_DONTWAIT,
                           reinterpret_cast<const struct sockaddr *>(&msa), sizeof(msa));
        }
        /* Fan-out CSPL2 manifest to all active Split TX subscribers as well as explicit CSPL2_PING_SUB clients */
        for (const auto &sb : split_subs_) {
            if (!sb.active || sb.ip_be == 0U || sb.ip_be == dst_ip_be) continue;
            struct sockaddr_in sbsa{};
            sbsa.sin_family      = AF_INET;
            sbsa.sin_addr.s_addr = sb.ip_be;
            sbsa.sin_port        = htons(dst_port);
            (void)::sendto(manifest_fd_, &pkt, sizeof(pkt), MSG_DONTWAIT,
                           reinterpret_cast<const struct sockaddr *>(&sbsa), sizeof(sbsa));
        }
        const uint64_t tx_now_ns = mono_ns();
        for (int si = 0; si < 8; ++si) {
            if (!cspl2_subs_[si].valid) continue;
            if (tx_now_ns > cspl2_subs_[si].last_seen_ns + 10000000000ULL) {
                cspl2_subs_[si].valid = false;
                continue;
            }
            if (cspl2_subs_[si].addr.sin_addr.s_addr != msa.sin_addr.s_addr ||
                cspl2_subs_[si].addr.sin_port != msa.sin_port) {
                (void)::sendto(manifest_fd_, &pkt, sizeof(pkt), MSG_DONTWAIT,
                               reinterpret_cast<const struct sockaddr *>(&cspl2_subs_[si].addr),
                               sizeof(cspl2_subs_[si].addr));
            }
        }
        cspl2_tx_pkts_.fetch_add(1ULL, std::memory_order_relaxed);
    }

    /* Core 3: Remote PFL 2-ch ULAC-256 Encoder + CIEM2 HMAC-64 0.50 ms ULAC-IEM */
    void pfl_encode_loop() {
        pin_thread(3, SCHED_FIFO, 82);
        int32_t stereo_planar[2 * 96]{};
        uint32_t acc_frames = 0;
        uint64_t pfl_seq    = 0;
        uint8_t  cur_prof   = ULAC_PROFILE_L2;
        uint8_t  cur_st     = CHRONO_PFL_SRC_STAGE_PA;
        uint16_t cur_idx    = 0;

        while (!g_stop.load(std::memory_order_acquire)) {
            uint32_t r = pfl_in_r_.load(std::memory_order_relaxed);
            uint32_t w = pfl_in_w_.load(std::memory_order_acquire);
            if (r == w) {
                uint32_t nv = pfl_notify_.load(std::memory_order_acquire);
                if (pfl_in_r_.load(std::memory_order_relaxed) == pfl_in_w_.load(std::memory_order_acquire)) {
                    futex_wait(pfl_notify_, nv);
                }
                continue;
            }
            if ((w - r) > 8U) r = w - 2U;
            const PflInBlock &b = pfl_in_ring_[r & (kPflInSlots - 1U)];
            pfl_in_r_.store(r + 1U, std::memory_order_release);

            std::memcpy(&stereo_planar[acc_frames],      b.l, sizeof(int32_t) * kBlockSamples);
            std::memcpy(&stereo_planar[96 + acc_frames], b.r, sizeof(int32_t) * kBlockSamples);
            acc_frames += kBlockSamples;
            cur_prof = b.profile;
            cur_st   = b.src_type;
            cur_idx  = b.src_idx;

            /* Poll CIEM2 HMAC-SHA256-64 mobile IEM subscriptions on UDP :50212 */
            if (iem_fd_ >= 0) {
                uint8_t cbuf[256];
                struct sockaddr_in src{};
                socklen_t slen = sizeof(src);
                while (true) {
                    ssize_t nr = ::recvfrom(iem_fd_, cbuf, sizeof(cbuf) - 1, MSG_DONTWAIT,
                                            reinterpret_cast<struct sockaddr *>(&src), &slen);
                    if (nr <= 0) break;
                    const bool req_hmac = hmac_required_.load(std::memory_order_acquire);

                    chrono::tandem::Ciem2SubPacket sub2{};
                    if (static_cast<size_t>(nr) == sizeof(chrono::tandem::Ciem2SubPacket) &&
                        cbuf[0] == 'C' && cbuf[1] == 'I' && cbuf[2] == 'E' && cbuf[3] == 'M' && cbuf[4] == 2U) {
                        if (!chrono::tandem::verify_ciem2_sub(cbuf, static_cast<size_t>(nr),
                                                              tandem_key_, req_hmac, &ciem2_replay_, sub2)) {
                            auth_rejected_pkts_.fetch_add(1ULL, std::memory_order_relaxed);
                            continue;
                        }
                        auto &sub = iem_subs_[sub2.aux_bus - 1U];
                        if (sub2.op == 2U) {
                            sub.active = false;
                        } else {
                            sub.active        = true;
                            sub.frame_samples = (sub2.frame_samples == 48U) ? 48U : 24U;
                            sub.profile       = static_cast<uint8_t>(std::min<uint8_t>(sub2.profile, 2U));
                            sub.dst           = src;
                            sub.last_seen_ns  = mono_ns();
                        }
                        continue;
                    }

                    /* Legacy unauthenticated CIEM1 text packet: strictly rejected when hmac_required == true! */
                    if (req_hmac) {
                        auth_rejected_pkts_.fetch_add(1ULL, std::memory_order_relaxed);
                        continue;
                    }
                    cbuf[nr] = '\0';
                    unsigned aux_id = 0, fsmp = 24, prof = 2;
                    if (std::sscanf(reinterpret_cast<const char *>(cbuf), "CIEM1|SUB|%u|%u|%u", &aux_id, &fsmp, &prof) >= 1 &&
                        aux_id >= 1U && aux_id <= kAuxBuses) {
                        auto &sub = iem_subs_[aux_id - 1U];
                        sub.active        = true;
                        sub.frame_samples = (fsmp == 48U) ? 48U : 24U;
                        sub.profile       = static_cast<uint8_t>(std::min<unsigned>(prof, 2U));
                        sub.dst           = src;
                        sub.last_seen_ns  = mono_ns();
                    }
                }

                const uint64_t now_ns = mono_ns();
                uint16_t amask = 0;
                for (uint32_t bus = 0; bus < kAuxBuses; ++bus) {
                    auto &sub = iem_subs_[bus];
                    if (!sub.active) continue;
                    if ((now_ns - sub.last_seen_ns) > 2500000000ULL) { sub.active = false; continue; }
                    amask |= static_cast<uint16_t>(1U << bus);

                    const uint32_t step = (sub.frame_samples == 24U) ? 24U : 48U;
                    for (uint32_t off = 0; off < kBlockSamples; off += step) {
                        int32_t iem_pcm[2 * 48]{};
                        std::memcpy(&iem_pcm[0],    &b.aux_l[bus][off], sizeof(int32_t) * step);
                        std::memcpy(&iem_pcm[step], &b.aux_r[bus][off], sizeof(int32_t) * step);
                        ulac_config_t icfg{};
                        icfg.num_channels  = 2U;
                        icfg.frame_size    = static_cast<uint16_t>(step);
                        icfg.bit_depth     = 24U;
                        icfg.tile_size     = 2U;
                        icfg.qmode         = ULAC_QMODE_PROFILE;
                        icfg.profile       = sub.profile;
                        icfg.noise_shaping = (sub.profile == ULAC_PROFILE_L0) ? ULAC_NS_NONE : ULAC_NS_LPC_WEIGHTED;
                        icfg.num_threads   = 1U;
                        uint8_t cur_enc[512];
                        size_t cur_sz = 0;
                        if (ulac_encode_superframe(&icfg, iem_pcm, cur_enc, sizeof(cur_enc), &cur_sz, nullptr) == ULAC_OK &&
                            cur_sz > 0 && cur_sz <= sizeof(cur_enc)) {
                            uint8_t pkt[sizeof(chrono::tandem::IemPacketHeader) + 1024];
                            chrono::tandem::IemPacketHeader ih{};
                            ih.magic[0] = CHRONO_IEM_MAGIC_0; ih.magic[1] = CHRONO_IEM_MAGIC_1;
                            ih.magic[2] = CHRONO_IEM_MAGIC_2; ih.magic[3] = CHRONO_IEM_MAGIC_3;
                            ih.aux_bus       = static_cast<uint8_t>(bus + 1U);
                            ih.frame_samples = static_cast<uint8_t>(step);
                            ih.profile       = sub.profile;
                            ih.flags         = CHRONO_IEM_FLAG_TWIN_TAIL;
                            ih.seq           = ++sub.seq;
                            ih.cur_len       = static_cast<uint16_t>(cur_sz);
                            ih.prev_len      = sub.prev_len;
                            std::memcpy(pkt, &ih, sizeof(ih));
                            std::memcpy(pkt + sizeof(ih), cur_enc, cur_sz);
                            if (sub.prev_len > 0) {
                                std::memcpy(pkt + sizeof(ih) + cur_sz, sub.prev_payload, sub.prev_len);
                            }
                            (void)::sendto(iem_fd_, pkt, sizeof(ih) + cur_sz + sub.prev_len, MSG_DONTWAIT,
                                           reinterpret_cast<const struct sockaddr *>(&sub.dst), sizeof(sub.dst));
                            std::memcpy(sub.prev_payload, cur_enc, cur_sz);
                            sub.prev_len = static_cast<uint16_t>(cur_sz);
                            iem_tx_pkts_[bus].fetch_add(1U, std::memory_order_relaxed);
                        }
                    }
                }
                /* ChronoIEM CMON2 v2.3.0 Turbo 0.50 ms Twin-Tail Delivery (UDP :50220 / :50221, Quasi-TDMA) */
                const uint64_t cmon2_now_ns = mono_ns();
                for (uint32_t bus = 0; bus < kAuxBuses; ++bus) {
                    const auto &pr = cmon2_srv_.peer(static_cast<uint8_t>(bus));
                    if (!pr.registered || (cmon2_now_ns - pr.last_hb_ns) > 5000000000ULL) continue;
                    amask |= static_cast<uint16_t>(1U << bus);
                    for (uint32_t off = 0; off < kBlockSamples; off += 24U) {
                        float fl[24], fr[24];
                        constexpr float kInv24 = 1.0f / 8388608.0f;
                        for (uint32_t i = 0; i < 24U; ++i) {
                            fl[i] = static_cast<float>(b.aux_l[bus][off + i]) * kInv24;
                            fr[i] = static_cast<float>(b.aux_r[bus][off + i]) * kInv24;
                        }
                        uint8_t cpkt[CMON2_MAX_AUDIO_PACKET + 16U];
                        const size_t cn = cmon2_srv_.encode_bus_packet_rt(
                            static_cast<uint8_t>(bus), fl, fr, 24U, mono_ns(), cpkt, sizeof(cpkt));
                        if (cn > 0U && cmon2_srv_.send_bus_packet_udp(static_cast<uint8_t>(bus), cpkt, cn)) {
                            iem_tx_pkts_[bus].fetch_add(1U, std::memory_order_relaxed);
                        }
                    }
                }
                iem_active_mask_.store(amask, std::memory_order_relaxed);
            }

            if (acc_frames >= 96U) {
                acc_frames = 0;
                ulac_config_t cfg{};
                cfg.num_channels  = 2U;
                cfg.frame_size    = 96U;
                cfg.bit_depth     = 24U;
                cfg.tile_size     = 2U;
                cfg.qmode         = ULAC_QMODE_PROFILE;
                cfg.profile       = cur_prof;
                cfg.noise_shaping = (cur_prof == ULAC_PROFILE_L0) ? ULAC_NS_NONE : ULAC_NS_LPC_WEIGHTED;
                cfg.num_threads   = 1U;

                ChronoPflSlot slot{};
                size_t out_sz = 0;
                if (ulac_encode_superframe(&cfg, stereo_planar, slot.payload,
                                           CHRONO_PFL_MAX_FRAME_BYTES, &out_sz, nullptr) == ULAC_OK &&
                    out_sz > 0 && out_sz <= CHRONO_PFL_MAX_FRAME_BYTES) {
                    slot.frame_seq     = ++pfl_seq;
                    slot.sample_rate   = kSampleRate;
                    slot.frame_samples = 96U;
                    slot.encoded_len   = static_cast<uint16_t>(out_sz);
                    slot.profile       = cur_prof;
                    slot.src_type      = cur_st;
                    slot.src_idx       = cur_idx;
                    (void)chrono_pfl_push(bus_, slot);
                    pfl_kbps_.store(static_cast<uint32_t>(out_sz * 4U), std::memory_order_relaxed);
                }
            }
        }
    }

    uint32_t refresh_rec_free_space() noexcept {
        struct statvfs vfs{};
        if (::statvfs("/var/rec", &vfs) == 0 && vfs.f_blocks > 0) {
            const uint64_t free_b   = static_cast<uint64_t>(vfs.f_bavail) * static_cast<uint64_t>(vfs.f_frsize);
            const uint32_t free_mib = static_cast<uint32_t>(std::min<uint64_t>(free_b >> 20, 0xFFFFFFFFULL));
            rf64_free_mib_.store(free_mib, std::memory_order_relaxed);
            return free_mib;
        }
        return rf64_free_mib_.load(std::memory_order_relaxed);
    }

    /* Core 10: Async 260-ch RF64 Poly-WAV Blackbox Recorder + ENOSPC Guard + Non-RT Config/Show Service */
    void rf64_disk_loop() {
        pin_thread(10, SCHED_OTHER, 0);
        daw::disk::PolyWavWriter writer;
        uint32_t preroll_head  = 0;
        uint32_t preroll_count = 0;
        bool recording = false;
        std::string cur_rec_fname;
        uint64_t last_journal_ns = 0;
        uint64_t last_statvfs_ns = 0;

        auto safe_stop_on_low_disk = [&](const char *reason, uint32_t free_mib, uint32_t lim_mib) noexcept {
            if (recording) {
                (void)writer.close();
                chrono::audio::remove_rf64_journal("/var/rec");
                recording = false;
            }
            rec_cmd_state_.store(CHRONO_REC_DISK_LOW_SAFE_STOP, std::memory_order_release);
            rec_live_state_.store(CHRONO_REC_DISK_LOW_SAFE_STOP, std::memory_order_release);
            rf64_safe_stops_.fetch_add(1U, std::memory_order_relaxed);
            rec_written_frames_.store(writer.frames(), std::memory_order_relaxed);
            rec_written_bytes_.store(writer.data_bytes(), std::memory_order_relaxed);
            push_audit_event(CHRONO_EVT_CRITICAL, "RF64_LOW_DISK_SAFE_STOP",
                             "Safe-stopped 260-ch RF64 %s (%llu frames finalized, ds64 closed): %s (free=%u MiB < limit=%u MiB)",
                             cur_rec_fname.c_str(), static_cast<unsigned long long>(writer.frames()),
                             reason, free_mib, lim_mib);
        };

        while (!g_stop.load(std::memory_order_acquire)) {
            /* Service graceful quiesce / SIGTERM CLNK v2 BYE + status marker on non-RT Core 10 (0 RT syscalls!) */
            if (pending_quiesce_marker_.exchange(false, std::memory_order_acq_rel)) {
                if (clnk_disc_fd_ >= 0) {
                    uint8_t bye_pkt[16] = {'C','L','N','K', 2, 0x05 /* BYE */, 0, 0, 0,0,0,0, 0,0,0,0};
                    struct sockaddr_in bcast{};
                    bcast.sin_family      = AF_INET;
                    bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
                    bcast.sin_port        = htons(CHRONO_PORT_CLNK_DISC);
                    (void)::sendto(clnk_disc_fd_, bye_pkt, sizeof(bye_pkt), MSG_DONTWAIT,
                                   reinterpret_cast<const struct sockaddr *>(&bcast), sizeof(bcast));
                }
                int qfd = ::open("/run/chrono_audiod_safe_quiesced", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
                if (qfd >= 0) {
                    const char *qmsg = "fade_ms=15\nclnk_bye=1\nrf64_closed=1\n";
                    ssize_t wr = ::write(qfd, qmsg, std::strlen(qmsg));
                    (void)wr;
                    ::close(qfd);
                }
            }

            /* Service Tandem HMAC security reload */
            if (pending_security_reload_.exchange(false, std::memory_order_acq_rel)) {
                load_or_init_tandem_security();
            }

            /* Service SMPTE 2022-7 physical multi-NIC verification */
            if (pending_dp_check_.exchange(false, std::memory_order_acq_rel)) {
                const bool want_en  = (pending_dp_enable_.load(std::memory_order_relaxed) != 0U);
                const uint32_t ip_b = pending_dp_ip_be_.load(std::memory_order_relaxed);
                const uint16_t pt_b = pending_dp_port_.load(std::memory_order_relaxed);
                smpte_path_b_ip_be_.store(ip_b, std::memory_order_relaxed);
                smpte_path_b_port_.store(pt_b, std::memory_order_relaxed);
                audio_state_.smpte_path_b_port = pt_b;

                if (!want_en) {
                    smpte_dual_path_.store(false, std::memory_order_release);
                    smpte_single_nic_blocked_.store(0U, std::memory_order_relaxed);
                } else {
                    const uint32_t ip_a = split_dest_ip_be_.load(std::memory_order_relaxed);
                    const uint32_t eff_b = (ip_b != 0U) ? ip_b : ip_a;
                    char if_a[32]{}, mac_a[32]{}, if_b[32]{}, mac_b[32]{};
                    const bool ok_a = resolve_egress_nic_mac(ip_a,  if_a, sizeof(if_a), mac_a, sizeof(mac_a));
                    const bool ok_b = resolve_egress_nic_mac(eff_b, if_b, sizeof(if_b), mac_b, sizeof(mac_b));
                    const bool distinct_nics = ok_a && ok_b &&
                                               std::strcmp(if_a, if_b) != 0 &&
                                               mac_a[0] != '\0' && mac_b[0] != '\0' &&
                                               std::strcmp(mac_a, mac_b) != 0;
                    if (!distinct_nics && !allow_single_nic_2022_7_.load(std::memory_order_acquire)) {
                        smpte_dual_path_.store(false, std::memory_order_release);
                        smpte_single_nic_blocked_.store(1U, std::memory_order_relaxed);
                        push_audit_event(CHRONO_EVT_WARN, "SMPTE_SINGLE_NIC_BLOCKED",
                                         "Blocked fake SMPTE 2022-7 Dual-Path: Path A (%s %s) and Path B (%s %s) share physical NIC",
                                         if_a[0] ? if_a : "eth0", mac_a, if_b[0] ? if_b : "eth0", mac_b);
                    } else {
                        smpte_dual_path_.store(true, std::memory_order_release);
                        smpte_single_nic_blocked_.store(0U, std::memory_order_relaxed);
                    }
                }
            }

            /* Persist split_dest.conf (always write 0 for boot test_source_mode so pilot tones never auto-start on reboot!) */
            if (split_dest_dirty_.exchange(false, std::memory_order_acq_rel)) {
                struct in_addr ina{};
                ina.s_addr = split_dest_ip_be_.load(std::memory_order_relaxed);
                char ipbuf[INET_ADDRSTRLEN]{};
                ::inet_ntop(AF_INET, &ina, ipbuf, sizeof(ipbuf));
                if (FILE *sf = std::fopen("/etc/chrono/split_dest.conf.tmp", "w")) {
                    std::fprintf(sf, "%s %u %u 0\n", ipbuf,
                                 static_cast<unsigned>(split_dest_port_.load(std::memory_order_relaxed)),
                                 split_tx_enabled_.load(std::memory_order_relaxed) ? 1U : 0U);
                    ::fflush(sf);
                    ::fsync(::fileno(sf));
                    std::fclose(sf);
                    ::rename("/etc/chrono/split_dest.conf.tmp", "/etc/chrono/split_dest.conf");
                }
            }

            int32_t s_save = pending_scene_save_slot_.exchange(-1, std::memory_order_acq_rel);
            if (s_save >= 0 && s_save < static_cast<int32_t>(CHRONO_MAX_SCENES)) {
                char spath[128];
                std::snprintf(spath, sizeof(spath), "/etc/chrono/scenes/scene_%02d.chrscene", s_save);
                if (chrono::audio::save_snapshot_atomic(spath, pending_scene_save_)) {
                    scenes_saved_mask_.fetch_or(1ULL << static_cast<uint32_t>(s_save), std::memory_order_relaxed);
                }
            }
            int32_t s_rec = pending_scene_recall_slot_.exchange(-1, std::memory_order_acq_rel);
            if (s_rec >= 0 && s_rec < static_cast<int32_t>(CHRONO_MAX_SCENES)) {
                char spath[128];
                std::snprintf(spath, sizeof(spath), "/etc/chrono/scenes/scene_%02d.chrscene", s_rec);
                if (chrono::audio::load_snapshot_verified(spath, loaded_scene_buf_)) {
                    loaded_scene_buf_.scene_id = static_cast<uint32_t>(s_rec);
                    loaded_scene_morph_ms_.store(pending_scene_recall_ms_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                    loaded_scene_ready_.store(true, std::memory_order_release);
                }
            }
            if (show_save_now_.exchange(false, std::memory_order_acq_rel)) {
                if (chrono::audio::save_snapshot_atomic("/etc/chrono/active_show.chrshow", pending_show_save_)) {
                    show_save_count_.fetch_add(1U, std::memory_order_relaxed);
                }
            }
            hotplug_.save_known_devices_if_dirty();

            int32_t sfz_slot = pending_sfz_slot_.exchange(-1, std::memory_order_acq_rel);
            if (sfz_slot >= 0 && sfz_slot < CHRONO_MAX_MIDI_INST) {
                DIR *id = ::opendir("/var/rec/instruments");
                if (id) {
                    struct dirent *de = nullptr;
                    while ((de = ::readdir(id)) != nullptr) {
                        if (de->d_name[0] == '.') continue;
                        std::string bdir = std::string("/var/rec/instruments/") + de->d_name;
                        if (midi_synth_.load_sfz_bank_from_dir(bdir, static_cast<uint8_t>(sfz_slot))) {
                            break;
                        }
                    }
                    ::closedir(id);
                }
            }

            const uint64_t now_ns = mono_ns();
            if ((now_ns - last_statvfs_ns) >= 1000000000ULL) {
                last_statvfs_ns = now_ns;
                const uint32_t free_mib = refresh_rec_free_space();
                const uint32_t lim_mib  = rf64_low_space_mib_.load(std::memory_order_acquire);
                if (recording && free_mib < lim_mib) {
                    safe_stop_on_low_disk("statvfs low-disk guard", free_mib, lim_mib);
                }
            }

            uint32_t req = rec_cmd_state_.load(std::memory_order_acquire);

            if (req == CHRONO_REC_RECORDING && !recording) {
                const uint32_t free_mib = refresh_rec_free_space();
                const uint32_t lim_mib  = rf64_low_space_mib_.load(std::memory_order_acquire);
                if (free_mib < lim_mib) {
                    safe_stop_on_low_disk("pre-open low-disk guard", free_mib, lim_mib);
                } else {
                    daw::disk::PolyFormat fmt{};
                    fmt.sample_rate = kSampleRate;
                    fmt.bits        = 24U;
                    fmt.map.reserve(kRecChannels);
                    for (uint16_t c = 1; c <= kNumChannels; ++c) fmt.map.push_back(c);
                    fmt.map.push_back(daw::disk::kMapPgmL);   /* Ch 257: Stage Main PA L */
                    fmt.map.push_back(daw::disk::kMapPgmR);   /* Ch 258: Stage Main PA R */
                    fmt.map.push_back(daw::disk::kMapCleanL); /* Ch 259: Discrete Engineer Cue L */
                    fmt.map.push_back(daw::disk::kMapCleanR); /* Ch 260: Discrete Engineer Cue R */
                    fmt.bext.description = "ChronoOS v1.4.0-unified 260-ch Stagebox Blackbox RF64";
                    fmt.bext.originator  = "ChronoOS";

                    std::time_t now_t = std::time(nullptr);
                    char fname[64];
                    std::snprintf(fname, sizeof(fname), "chrono_blackbox_%lld_%u.wav",
                                  static_cast<long long>(now_t), rec_fn_gen_.load(std::memory_order_relaxed) + 1U);
                    std::string full_path = std::string("/var/rec/") + fname;

                    if (writer.open(full_path, fmt, 4U << 20, 64ULL << 20)) {
                        cur_rec_fname = fname;
                        std::snprintf(rec_filename_buf_, sizeof(rec_filename_buf_),
                                      "%.*s", static_cast<int>(sizeof(rec_filename_buf_) - 1U), fname);
                        rec_fn_gen_.fetch_add(1U, std::memory_order_release);
                        recording = true;
                        rec_live_state_.store(CHRONO_REC_RECORDING, std::memory_order_release);
                        rec_chunk_max_us_.store(0U, std::memory_order_relaxed);

                        uint32_t want_blocks = rec_preroll_req_sec_.load(std::memory_order_relaxed) * 1000U;
                        uint32_t splice_cnt  = std::min(preroll_count, std::min(want_blocks, kPreRollBlocks));
                        uint32_t start_idx   = (preroll_head + kPreRollBlocks - splice_cnt) % kPreRollBlocks;
                        bool splice_ok = true;
                        for (uint32_t k = 0; k < splice_cnt; ++k) {
                            uint32_t idx = (start_idx + k) % kPreRollBlocks;
                            const uint8_t *src = preroll_ring_.data() + static_cast<size_t>(idx) * kRecBlockBytes;
                            if (!writer.write_encoded(src, kRecBlockBytes)) {
                                splice_ok = false;
                                break;
                            }
                        }
                        if (!splice_ok) {
                            safe_stop_on_low_disk("ENOSPC/EIO during pre-roll write", refresh_rec_free_space(), lim_mib);
                        } else {
                            uint64_t committed = (writer.data_bytes() / (4ULL << 20)) * (4ULL << 20);
                            chrono::audio::write_rf64_journal_atomic("/var/rec", cur_rec_fname.c_str(), 4096ULL, kRecChannels * 3U, committed);
                            last_journal_ns = mono_ns();
                            rec_written_frames_.store(writer.frames(), std::memory_order_relaxed);
                            rec_written_bytes_.store(writer.data_bytes(), std::memory_order_relaxed);
                            rec_chunk_max_us_.store(static_cast<uint32_t>(writer.max_block_ns() / 1000LL), std::memory_order_relaxed);
                        }
                    } else {
                        safe_stop_on_low_disk("writer.open failed", free_mib, lim_mib);
                    }
                }
            } else if (req != CHRONO_REC_RECORDING && recording) {
                writer.close();
                chrono::audio::remove_rf64_journal("/var/rec");
                recording = false;
                rec_live_state_.store((req == CHRONO_REC_DISK_LOW_SAFE_STOP)
                                          ? CHRONO_REC_DISK_LOW_SAFE_STOP
                                          : CHRONO_REC_PREROLL_ARMED,
                                      std::memory_order_release);
            }

            uint32_t r = rec_r_.load(std::memory_order_relaxed);
            uint32_t w = rec_w_.load(std::memory_order_acquire);
            if (r == w) {
                uint32_t nv = rec_notify_.load(std::memory_order_acquire);
                if (rec_r_.load(std::memory_order_relaxed) == rec_w_.load(std::memory_order_acquire) &&
                    rec_cmd_state_.load(std::memory_order_acquire) == req) {
                    struct timespec fts{0, 100000000L}; /* 100 ms poll interval for statvfs low-disk check */
                    (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&rec_notify_),
                                    FUTEX_WAIT_PRIVATE, nv, &fts, nullptr, 0);
                }
                continue;
            }

            while (r != w) {
                const RecBlock &rb = rec_ring_[r & (kRecRingSlots - 1U)];
                uint8_t *pr_dst = preroll_ring_.data() + static_cast<size_t>(preroll_head) * kRecBlockBytes;
                std::memcpy(pr_dst, rb.packed_i24, kRecBlockBytes);
                preroll_head = (preroll_head + 1U) % kPreRollBlocks;
                if (preroll_count < kPreRollBlocks) preroll_count++;

                if (recording) {
                    if (!writer.write_encoded(rb.packed_i24, kRecBlockBytes)) {
                        safe_stop_on_low_disk("ENOSPC/EIO during block write",
                                              refresh_rec_free_space(),
                                              rf64_low_space_mib_.load(std::memory_order_relaxed));
                    } else {
                        uint64_t now_j = mono_ns();
                        if (now_j - last_journal_ns >= 2000000000ULL) {
                            uint64_t committed = (writer.data_bytes() / (4ULL << 20)) * (4ULL << 20);
                            chrono::audio::write_rf64_journal_atomic("/var/rec", cur_rec_fname.c_str(), 4096ULL, kRecChannels * 3U, committed);
                            last_journal_ns = now_j;
                        }
                        if ((now_j - last_statvfs_ns) >= 250000000ULL) {
                            last_statvfs_ns = now_j;
                            const uint32_t fm = refresh_rec_free_space();
                            const uint32_t lm = rf64_low_space_mib_.load(std::memory_order_acquire);
                            if (fm < lm) {
                                safe_stop_on_low_disk("statvfs threshold reached during recording", fm, lm);
                            }
                        }
                        rec_written_frames_.store(writer.frames(), std::memory_order_relaxed);
                        rec_written_bytes_.store(writer.data_bytes(), std::memory_order_relaxed);
                        rec_chunk_max_us_.store(static_cast<uint32_t>(writer.max_block_ns() / 1000LL), std::memory_order_relaxed);
                    }
                }
                r++;
                rec_r_.store(r, std::memory_order_release);
            }
        }

        if (recording) writer.close();
    }

    void mark_show_dirty() noexcept {
        show_dirty_ = true;
        show_dirty_since_ns_ = mono_ns();
    }

    void capture_snapshot(chrono::audio::SceneSnapshot &out, uint32_t scene_id) const noexcept {
        out.scene_id = scene_id;
        for (uint32_t c = 0; c < kNumChannels; ++c) {
            out.preamp_db_x10[c] = channels_[c].preamp_db_x10;
            out.fader_db_x10[c]  = channels_[c].fader_db_x10;
            out.tap_mode[c]      = channels_[c].tap_mode;
            out.muted[c]         = channels_[c].muted;
            out.hot_spare_b[c]   = channels_[c].hot_spare_target_b;
            out.recall_safe[c]   = recall_safe_[c];
        }
        for (uint32_t c = 0; c < kStageDspCh; ++c) {
            for (uint32_t b = 0; b < 8U; ++b) {
                out.eq_gain_x10[c][b] = static_cast<int16_t>(std::lround(channels_[c].eq_params.bands[b].gain_db.load(std::memory_order_relaxed) * 10.0f));
            }
        }
        for (uint32_t b = 0; b < kAuxBuses; ++b) {
            out.aux_master_x10[b] = aux_master_x10_[b];
            for (uint32_t s = 0; s < kAuxQuickStems; ++s) out.aux_send_x10[b][s] = aux_send_x10_[b][s];
        }
        for (uint32_t d = 0; d < CHRONO_MATRIX_DIM; ++d) {
            out.matrix_src[d]      = matrix_src_[d];
            out.matrix_gain_x10[d] = matrix_gain_x10_[d];
        }
    }

    void apply_snapshot_immediate(const chrono::audio::SceneSnapshot &snap, bool respect_safe) noexcept {
        for (uint32_t c = 0; c < kNumChannels; ++c) {
            if (!respect_safe) {
                recall_safe_[c] = snap.recall_safe[c];
                audio_state_.recall_safe[c] = snap.recall_safe[c];
            } else if (recall_safe_[c]) {
                continue;
            }
            channels_[c].preamp_db_x10      = snap.preamp_db_x10[c];
            channels_[c].fader_db_x10       = snap.fader_db_x10[c];
            channels_[c].tap_mode           = snap.tap_mode[c];
            channels_[c].muted              = snap.muted[c];
            channels_[c].hot_spare_target_b = snap.hot_spare_b[c];
            audio_state_.stage_preamp_db_x10[c]     = snap.preamp_db_x10[c];
            audio_state_.studio_trim_comp_db_x10[c] = static_cast<int16_t>(-(snap.preamp_db_x10[c] - channels_[c].ref_preamp_db_x10));
            audio_state_.stage_fader_db_x10[c]      = snap.fader_db_x10[c];
            audio_state_.tap_mode[c]                = snap.tap_mode[c];
            audio_state_.stage_muted[c]             = snap.muted[c];
            audio_state_.hot_spare_active_b[c]      = snap.hot_spare_b[c];
        }
        for (uint32_t c = 0; c < kStageDspCh; ++c) {
            if (respect_safe && recall_safe_[c]) continue;
            for (uint32_t b = 0; b < 8U; ++b) {
                channels_[c].eq_params.bands[b].gain_db.store(static_cast<float>(snap.eq_gain_x10[c][b]) * 0.1f, std::memory_order_relaxed);
            }
        }
        for (uint32_t b = 0; b < kAuxBuses; ++b) {
            aux_master_x10_[b] = snap.aux_master_x10[b];
            audio_state_.aux_master_gain_x10[b] = snap.aux_master_x10[b];
            for (uint32_t s = 0; s < kAuxQuickStems; ++s) {
                if (respect_safe && recall_safe_[s]) continue;
                aux_send_x10_[b][s] = snap.aux_send_x10[b][s];
                audio_state_.aux_send_gain_x10[b][s] = snap.aux_send_x10[b][s];
            }
        }
        for (uint32_t d = 0; d < CHRONO_MATRIX_DIM; ++d) {
            const uint16_t def_src = static_cast<uint16_t>(d < kNumChannels ? d : (d - kNumChannels));
            matrix_src_[d]      = snap.matrix_src[d] < CHRONO_MATRIX_DIM ? snap.matrix_src[d] : def_src;
            matrix_prev_src_[d] = matrix_src_[d];
            matrix_gain_x10_[d] = snap.matrix_gain_x10[d];
        }
        rebuild_sparse_matrix_rcu();
    }

    void apply_snapshot_morph(const chrono::audio::SceneSnapshot &a, const chrono::audio::SceneSnapshot &b, float t) noexcept {
        auto lerp_i16 = [t](int16_t v0, int16_t v1) -> int16_t {
            return static_cast<int16_t>(std::lround(static_cast<float>(v0) + (static_cast<float>(v1) - static_cast<float>(v0)) * t));
        };
        for (uint32_t c = 0; c < kNumChannels; ++c) {
            if (recall_safe_[c]) continue;
            int16_t f = lerp_i16(a.fader_db_x10[c], b.fader_db_x10[c]);
            channels_[c].fader_db_x10 = f;
            audio_state_.stage_fader_db_x10[c] = f;
            if (t >= 1.0f) {
                channels_[c].muted = b.muted[c];
                audio_state_.stage_muted[c] = b.muted[c];
            }
        }
        for (uint32_t c = 0; c < kStageDspCh; ++c) {
            if (recall_safe_[c]) continue;
            for (uint32_t bd = 0; bd < 8U; ++bd) {
                int16_t g = lerp_i16(a.eq_gain_x10[c][bd], b.eq_gain_x10[c][bd]);
                channels_[c].eq_params.bands[bd].gain_db.store(static_cast<float>(g) * 0.1f, std::memory_order_relaxed);
            }
        }
        for (uint32_t bus = 0; bus < kAuxBuses; ++bus) {
            int16_t mg = lerp_i16(a.aux_master_x10[bus], b.aux_master_x10[bus]);
            aux_master_x10_[bus] = mg;
            audio_state_.aux_master_gain_x10[bus] = mg;
            for (uint32_t s = 0; s < kAuxQuickStems; ++s) {
                if (recall_safe_[s]) continue;
                int16_t sg = lerp_i16(a.aux_send_x10[bus][s], b.aux_send_x10[bus][s]);
                aux_send_x10_[bus][s] = sg;
                audio_state_.aux_send_gain_x10[bus][s] = sg;
            }
        }
    }

    /* Core 3 Dedicated RawMIDI + LAN MIDI2 Hub + Kernel Netlink Hot-Plug & Duplex ALSA MMAP I/O Thread */
    void midi_io_loop() {
        pin_thread(chrono::profile::pick_core(sys_profile_.cores_io_dma, 1U, 3), SCHED_FIFO, 86);
        while (!g_stop.load(std::memory_order_acquire)) {
            if (pending_alsa_req_.exchange(false, std::memory_order_acq_rel)) {
                const int32_t  op   = pending_alsa_op_.load(std::memory_order_relaxed);
                const int32_t  card = pending_alsa_card_.load(std::memory_order_relaxed);
                const uint32_t rch  = pending_alsa_ch_.load(std::memory_order_relaxed);
                if (op == 0)      (void)hotplug_.detach_hardware_card(card);
                else if (op == 1) (void)hotplug_.attach_hardware_card(card, rch);
                else              hotplug_.scan_alsa_cards(rch);
            }
            hotplug_.poll_hotplug_io();
            midi_io_.poll_once(1);
        }
    }

    chrono::profile::SystemProfile sys_profile_{};
    ChronoSharedBus *bus_ = nullptr;
    ChronoAudioState audio_state_{};
    char hostname_[32]{"chrono-os"};

    chrono::audio::AlsaMmapHal alsa_;
    chrono::audio::AudioHotplugManager hotplug_;
    chrono::audio::MidiIoAndLanHub midi_io_;
    chrono::audio::MidiSynthRack midi_synth_;
    float   midi_stems_[CHRONO_MAX_MIDI_STEMS][kBlockSamples]{};
    int32_t usb_out_i24_[CHRONO_MAX_USB_OUT_CH][kBlockSamples]{};
    int16_t usb_out_peak_x10_[CHRONO_MAX_USB_OUT_CH]{};
    std::atomic<int32_t> pending_sfz_slot_{-1};

    /* ITU-R BS.1770-4 / EBU R128 + 4x True-Peak Meters (0 RT heap alloc!) */
    daw::dsp::LoudnessMeterR128 r128_pa_;
    daw::dsp::LoudnessMeterR128 r128_cue_;
    std::atomic<uint32_t>       r128_reset_gen_{0};

    /* Pre-allocated StudioHarmonicMix Reference Table */
    std::vector<std::vector<int32_t>> ref_loop_;
    std::vector<uint64_t>             ref_hash_;

    /* AoIP Transport, CLNK v2 & PlayoutBuffer */
    ulac::net::UdpEngine udp_tx_, udp_tx_b_, udp_rx_a_, udp_rx_b_;
    ulac::transport::SfPacketizer   split_pktz_;
    ulac::transport::Raid6Encoder   split_fec_;
    ulac::transport::ChronoRxMatrix rx_matrix_;
    ulac::sync::PlayoutBuffer       rx_playout_;
    chrono::tandem::Smpte20227Dedup rx_dedup_;
    int manifest_fd_  = -1;
    int iem_fd_       = -1;
    int clnk_disc_fd_ = -1;
    int lvsp_disc_fd_ = -1;
    std::array<ClnkDiscoveredPeer, 16> clnk_peers_{};
    std::atomic<uint32_t> tx_session_id_{1};
    std::atomic<uint8_t>  clnk_session_active_{0};
    std::atomic<uint32_t> clnk_beacons_tx_{0};

    /* Tandem Cryptographic Session Key & Anti-Replay Windows */
    uint8_t                            tandem_key_[CHRONO_TANDEM_KEY_BYTES]{};
    std::atomic<bool>                  hmac_required_{true};
    std::atomic<bool>                  pending_security_reload_{false};
    chrono::tandem::AntiReplayWindow64 cspl2_replay_{};
    chrono::tandem::AntiReplayWindow64 ciem2_replay_{};
    std::atomic<uint64_t>              auth_rejected_pkts_{0};
    std::atomic<uint64_t>              cspl2_tx_pkts_{0};
    std::atomic<uint64_t>              cspl2_rx_cmds_{0};
    struct Cspl2SubSlot {
        struct sockaddr_in addr{};
        uint64_t           last_seen_ns = 0;
        bool               valid        = false;
    };
    Cspl2SubSlot                       cspl2_subs_[8]{};

    /* 512x512 Non-Blocking Sparse RCU Matrix & Planar Buffers */
    uint16_t             matrix_src_[CHRONO_MATRIX_DIM]{};
    uint16_t             matrix_prev_src_[CHRONO_MATRIX_DIM]{};
    int16_t              matrix_gain_x10_[CHRONO_MATRIX_DIM]{};
    uint16_t             matrix_xfade_[CHRONO_MATRIX_DIM]{};
    SparseMatrixEntry    extra_xps_[2048]{};
    uint32_t             extra_xp_count_ = 0;
    SparseMatrixPlane    sparse_planes_[2]{};
    std::atomic<uint32_t> active_matrix_plane_{0};
    std::vector<int32_t> local_in_planar_;
    std::vector<int32_t> upper_out_planar_;
    uint8_t              recall_safe_[kNumChannels]{};

    /* 16x ULAC-IEM Subscribers (Core 3) */
    IemSubSlot iem_subs_[kAuxBuses]{};
    std::atomic<uint16_t> iem_active_mask_{0};
    std::atomic<uint64_t> iem_tx_pkts_[kAuxBuses]{};

    /* AoIP Return RX Playout Output Double-Buffer (Core 2 -> Core 4, 0 locks!) */
    std::vector<int32_t>  rx_pop_scratch_;
    std::vector<int32_t>  rx_dac_out_[2];
    std::atomic<uint32_t> rx_dac_active_{0};
    std::atomic<bool>     aoip_rx_asrc_bypass_req_{true};
    std::atomic<uint64_t> aoip_rx_pkts_{0}, aoip_rx_frames_{0}, aoip_rx_fec_rec_{0};
    std::atomic<uint64_t> aoip_rx_underruns_{0}, aoip_rx_exact_{0};
    std::atomic<uint32_t> aoip_rx_gaps_{0}, aoip_rx_fill_{0}, aoip_rx_tl_relocks_{0};
    std::atomic<int32_t>  aoip_rx_ppm_{0}, aoip_rx_tl_delta_{0}, aoip_rx_max_err_{0};
    std::atomic<uint8_t>  aoip_rx_in_gap_{0};

    /* SMPTE 2022-7 Dual-Path Atomics & Physical NIC Enforcement */
    std::atomic<bool>     smpte_dual_path_{false};
    std::atomic<bool>     allow_single_nic_2022_7_{false};
    std::atomic<uint8_t>  smpte_single_nic_blocked_{0};
    std::atomic<uint32_t> smpte_path_b_ip_be_{0};
    std::atomic<uint16_t> smpte_path_b_port_{CHRONO_PORT_SPLIT_TX_B};
    std::atomic<uint8_t>  smpte_drop_mask_{0};
    std::atomic<bool>     pending_dp_check_{false};
    std::atomic<uint32_t> pending_dp_enable_{0}, pending_dp_ip_be_{0};
    std::atomic<uint16_t> pending_dp_port_{CHRONO_PORT_SPLIT_TX_B};
    std::atomic<uint64_t> smpte_path_a_pkts_{0}, smpte_path_b_pkts_{0}, smpte_dedup_merged_{0};

    /* Pending ALSA Hot-Plug Control (Core 4 -> Core 3) */
    std::atomic<bool>     pending_alsa_req_{false};
    std::atomic<int32_t>  pending_alsa_op_{0}, pending_alsa_card_{-1};
    std::atomic<uint32_t> pending_alsa_ch_{16U};

    /* 64 Scenes Morph & Non-Volatile Show Persistence */
    bool     show_dirty_ = false;
    uint64_t show_dirty_since_ns_ = 0;
    bool     morph_active_ = false;
    uint32_t morph_step_ = 0, morph_total_ = 0;
    chrono::audio::SceneSnapshot morph_from_{}, morph_to_{};
    chrono::audio::SceneSnapshot pending_scene_save_{}, loaded_scene_buf_{}, pending_show_save_{};
    std::atomic<int32_t>  pending_scene_save_slot_{-1}, pending_scene_recall_slot_{-1};
    std::atomic<uint32_t> pending_scene_recall_ms_{0}, loaded_scene_morph_ms_{0};
    std::atomic<bool>     loaded_scene_ready_{false}, show_save_now_{false};
    std::atomic<uint64_t> scenes_saved_mask_{0};
    std::atomic<uint32_t> show_save_count_{0};

    std::unique_ptr<chrono::cfx::CfxStageRunner> cfx_runner_;
    std::unique_ptr<StageChannel[]> channels_;
    float stage_work_[kStageDspCh][kBlockSamples]{};
    daw::dsp::GainSharingAutomixer automixer_;
    std::array<daw::dsp::AutomixGroupParams, daw::dsp::kAutomixGroups> automix_groups_{};
    int16_t aux_master_x10_[kAuxBuses]{};
    int16_t aux_send_x10_[kAuxBuses][kAuxQuickStems]{};
    std::array<chrono::iem::PersonalBusDsp, kAuxBuses> iem_bus_dsp_{};
    std::array<std::atomic<int16_t>, kAuxBuses> iem_width_pct_{};

    /* Oscillators */
    double osc_cos_[kNumChannels]{}, osc_sin_[kNumChannels]{};
    double osc_re_[kNumChannels]{},  osc_im_[kNumChannels]{};
    double hum_cos_ = 1.0, hum_sin_ = 0.0, hum_re_ = 1.0, hum_im_ = 0.0;
    double tone1k_cos_ = 1.0, tone1k_sin_ = 0.0, tone1k_re_ = 1.0, tone1k_im_ = 0.0;

    /* DSP Worker Synchronization (Per-Core Cacheline-Aligned Uncontended Bells) */
    struct alignas(64) DspWorkerBell {
        std::atomic<uint64_t> dispatch_ns{0};
        std::atomic<uint32_t> epoch{0};
    };
    std::thread           dsp_threads_[kDspWorkers];
    DspWorkerBell         dsp_bells_[kDspWorkers]{};
    std::atomic<uint32_t> dsp_epoch_{0};
    std::atomic<uint32_t> dsp_done_cnt_{0};
    std::atomic<uint32_t> dsp_done_flag_{0};
    std::atomic<bool>     pending_quiesce_marker_{false};

    /* Lock-Free SPSC Rings */
    std::vector<SplitTxBlock> split_ring_;
    std::atomic<uint32_t> split_w_{0}, split_r_{0}, split_notify_{0};

    std::vector<PflInBlock> pfl_in_ring_;
    std::atomic<uint32_t> pfl_in_w_{0}, pfl_in_r_{0}, pfl_notify_{0};

    std::vector<RecBlock> rec_ring_;
    std::atomic<uint32_t> rec_w_{0}, rec_r_{0}, rec_notify_{0};
    std::vector<uint8_t>  preroll_ring_;

    /* Runtime Atomic Controls & Stats */
    std::atomic<bool>     split_tx_enabled_{false};
    std::atomic<bool>     split_manual_pin_{false};
    std::atomic<bool>     split_dest_dirty_{false};
    std::atomic<uint32_t> split_dest_ip_be_{0};
    std::atomic<uint16_t> split_dest_port_{kDefaultSplitPort};
    std::atomic<bool>     manifest_dirty_{false};
    std::atomic<uint64_t> split_tx_packets_{0}, split_tx_bytes_{0}, split_tx_frames_{0};

    std::atomic<uint8_t>  pfl_src_type_{CHRONO_PFL_SRC_STAGE_PA};
    std::atomic<uint16_t> pfl_src_idx_{0};
    std::atomic<uint8_t>  pfl_profile_{ULAC_PROFILE_L2};
    std::atomic<uint32_t> pfl_kbps_{0};

    std::atomic<uint32_t> rec_cmd_state_{CHRONO_REC_PREROLL_ARMED};
    std::atomic<uint32_t> rec_live_state_{CHRONO_REC_PREROLL_ARMED};
    std::atomic<uint32_t> rec_preroll_req_sec_{30U};

    /* Phase-U5 Multitrack & Virtual Soundcheck Player (CPU 11 -> SPSC -> CPU 4-9) */
    chrono::mt::MultitrackPlayer mt_player_;
    std::vector<int32_t>         mt_rt_planar_;
    bool                         mt_names_applied_  = false;
    uint32_t                     mt_last_names_gen_ = 0xFFFFFFFFU;
    char                         saved_stage_names_[kNumChannels][24]{};
    std::atomic<uint64_t> rec_written_frames_{0}, rec_written_bytes_{0};
    std::atomic<uint32_t> rec_chunk_max_us_{0}, rec_overruns_{0};
    std::atomic<uint32_t> rf64_low_space_mib_{512U};
    std::atomic<uint32_t> rf64_free_mib_{0U};
    std::atomic<uint32_t> rf64_safe_stops_{0U};
    char                  rec_filename_buf_[64]{};
    std::atomic<uint32_t> rec_fn_gen_{0};
    uint32_t              last_fn_gen_{0};

    std::atomic<uint32_t> test_source_mode_{0};
    std::atomic<uint32_t> test_active_ch_{kNumChannels};
    std::atomic<uint32_t> rt_jitter_reset_gen_{0};
    std::atomic<bool>     reset_dsp_proc_max_{false};

    /* Quick-Air 1-Click Broadcast & Multi-Subscriber LAN Split Table */
    struct SplitSubPeer {
        uint32_t ip_be        = 0U;
        uint16_t port         = CHRONO_PORT_SPLIT_TX_A;
        uint64_t last_seen_ns = 0ULL;
        bool     active       = false;
    };
    SplitSubPeer          split_subs_[8]{};
    std::atomic<bool>     quick_air_active_{false};
    std::atomic<uint8_t>  quick_air_source_{1};
    std::atomic<uint16_t> quick_air_channels_{64};
    std::atomic<uint16_t> split_tx_ch_{kNumChannels};
    std::atomic<uint32_t> active_sub_count_{0};
    chrono::iem::ChronoIemServer cmon2_srv_{48000u, 24u};
};

} /* namespace */

int main() {
    ::mkdir("/run", 0755);
    int lock_fd = ::open("/run/chrono_audiod.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (lock_fd < 0 || ::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        std::fprintf(stderr, "[chrono_audiod] Another chrono_audiod instance already holds /run/chrono_audiod.lock; exiting.\n");
        if (lock_fd >= 0) ::close(lock_fd);
        return 1;
    }

    /* Hold Linux PM QoS /dev/cpu_dma_latency at 0 us for the lifetime of chrono_audiod
     * so Xeon package/uncore ring-bus C-states never add wakeup latency on CPU 4..9! */
    int dma_lat_fd = ::open("/dev/cpu_dma_latency", O_WRONLY | O_CLOEXEC);
    if (dma_lat_fd >= 0) {
        const int32_t zero_us = 0;
        (void)::write(dma_lat_fd, &zero_us, sizeof(zero_us));
    }

    std::signal(SIGTERM, on_signal);
    std::signal(SIGINT,  on_signal);
    std::signal(SIGUSR1, on_safe_quiesce_signal);
    std::signal(SIGPIPE, SIG_IGN);

    ChronoAudiod daemon;
    if (!daemon.init()) {
        std::fprintf(stderr, "[chrono_audiod] FATAL: Failed to initialize Hard-RT audio plane.\n");
        ::close(lock_fd);
        return 1;
    }
    std::fprintf(stderr, "[chrono_audiod] v" CHRONO_VERSION_FULL " online (Cores 2-11, CLNK v2 256x256 Duplex + CSPL2 HMAC-64 + 50-CFX Stage Rack + 512x512 Sparse Matrix + R128, 0 RT alloc).\n");
    daemon.run();
    if (dma_lat_fd >= 0) ::close(dma_lat_fd);
    ::close(lock_fd);
    return 0;
}
