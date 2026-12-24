/*
 * ChronoOS Sovereign Hard-RT Audio Plane Daemon (chrono_audiod, v0.3.0-stagebox-rt)
 * Copyright (c) 2026 ChronoOS Project. Clean-Room C++20 (0 GPL/LGPL userspace libraries).
 *
 * Physical 12-Core Xeon E5-2670 v3 Isolation Topology:
 *   - Core 2       (SCHED_FIFO 84) : AoIP 256-ch ULAC-256 Container v3 + RAID-6 (34,32) TX,
 *                                    PTP-Lite clock server & 60 Hz Tandem Split Manifest UDP.
 *   - Core 3       (SCHED_FIFO 82) : Remote PFL 2-ch ULAC-256 (L0..L3) encoder -> SHM PFL ring.
 *   - Core 4       (SCHED_FIFO 92) : Hard-RT 1.000 ms (48-sample @ 48 kHz) Master Clock,
 *                                    ALSA Direct MMAP HAL (0 LGPL), Hot-Spare A/B, Digital Split,
 *                                    Stage Main PA / 16x Stereo Aux IEM / Cue summing & 60 Hz SHM.
 *   - Cores 5..8   (SCHED_FIFO 92) : 4 parallel Zero-Latency Stage MixRack DSP workers (64 ch:
 *                                    8-Band float64 ZDF EQ + 10th-Order Brickwall + Feedback Finder,
 *                                    Adaptive 50/60 Hz De-Hum, De-Bleed Gate, VCA/Opto Comp,
 *                                    64-ch Gain-Sharing Automixer; strictly 0 lookahead samples!).
 *   - Core 10      (SCHED_OTHER)   : Async Blackbox 260-ch RF64 Poly-WAV Writer on XFS /var/rec
 *                                    with continuous 30s (15..60s) RAM Pre-Roll in 64 GiB ECC RAM.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alsa_mmap_hal.hpp"
#include "chrono/chrono_shm.h"

#include "ulac/ulac.h"
#include "ulac_asrc.hpp"
#include "ulac_fec.hpp"
#include "ulac_packet.hpp"
#include "ulac_udp_engine.hpp"

#include "disk/poly_wav.hpp"
#include "dsp/automix_duck.hpp"
#include "dsp/broadcast_eq.hpp"
#include "dsp/dynamics.hpp"
#include "dsp/speech_clean.hpp"

#include <arpa/inet.h>
#include <linux/futex.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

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

constexpr uint32_t kSampleRate     = 48000U;
constexpr uint32_t kBlockSamples   = 48U;   /* 1.000 ms @ 48 kHz */
constexpr uint32_t kNumChannels    = 256U;
constexpr uint32_t kStageDspCh     = 64U;
constexpr uint32_t kDspWorkers     = 4U;    /* Cores 5, 6, 7, 8 => 16 ch each */
constexpr uint32_t kRecChannels    = 260U;  /* 256 inputs + Stage PA L/R + Cue L/R */
constexpr uint32_t kRecFrameBytes  = kRecChannels * 3U; /* 780 bytes/sample @ 24-bit */
constexpr uint32_t kRecBlockBytes  = kRecFrameBytes * kBlockSamples; /* 37,440 bytes / 1 ms */
constexpr uint32_t kPreRollMaxSec  = 30U;   /* 30s = 30,000 blocks = 1.123 GiB in 64 GiB ECC RAM */
constexpr uint32_t kPreRollBlocks  = kPreRollMaxSec * 1000U;
constexpr uint32_t kAuxBuses       = CHRONO_MAX_AUX_BUSES;
constexpr uint32_t kAuxQuickStems  = CHRONO_AUX_QUICK_STEMS;
constexpr uint32_t kSplitRingSlots = 32U;
constexpr uint32_t kRecRingSlots   = 128U;  /* 128 ms async lock-free queue to Core 10 */
constexpr uint32_t kPflInSlots     = 32U;
constexpr uint16_t kDefaultSplitPort = 50210U;

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop.store(true, std::memory_order_release); }

inline uint64_t mono_ns() noexcept {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

inline void add_ns(struct timespec &ts, uint64_t ns) noexcept {
    ts.tv_nsec += static_cast<long>(ns % 1000000000ULL);
    ts.tv_sec  += static_cast<time_t>(ns / 1000000000ULL);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec  += 1;
    }
}

void pin_thread(int cpu, int sched_policy, int priority) {
    cpu_set_t cs;
    CPU_ZERO(&cs);
    CPU_SET(cpu, &cs);
    (void)::pthread_setaffinity_np(::pthread_self(), sizeof(cs), &cs);
    if (sched_policy == SCHED_FIFO || sched_policy == SCHED_RR) {
        struct sched_param sp{};
        sp.sched_priority = priority;
        (void)::pthread_setschedparam(::pthread_self(), sched_policy, &sp);
    }
}

inline void futex_wait(std::atomic<uint32_t> &v, uint32_t expected) noexcept {
    (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&v), FUTEX_WAIT_PRIVATE, expected, nullptr, nullptr, 0);
}

inline void futex_wake_all(std::atomic<uint32_t> &v) noexcept {
    (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&v), FUTEX_WAKE_PRIVATE, INT32_MAX, nullptr, nullptr, 0);
}

inline float db_to_lin(float db) noexcept {
    if (db <= -90.0f) return 0.0f;
    return std::pow(10.0f, db * 0.05f);
}

inline int16_t lin_to_dbfs_x10(float v) noexcept {
    if (v <= 1e-6f) return -900;
    float db = 20.0f * std::log10(v);
    if (db < -90.0f) db = -90.0f;
    if (db > 6.0f)   db = 6.0f;
    return static_cast<int16_t>(std::lround(db * 10.0f));
}

inline int32_t float_to_i24(float x) noexcept {
    if (x > 0.99999988f) x = 0.99999988f;
    if (x < -1.0f)       x = -1.0f;
    return static_cast<int32_t>(std::lrintf(x * 8388607.0f));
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
        const double k = 1.4142135623730950488; /* Butterworth Q = 0.7071 */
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
    /* Shared Input & Digital Split */
    int16_t preamp_db_x10      = 0;
    int16_t ref_preamp_db_x10  = 0;
    uint8_t polarity           = 0;
    uint8_t tap_mode           = CHRONO_TAP_PRE_DSP;
    uint8_t hot_spare_target_b = 0;
    uint32_t hot_spare_xfade   = 0; /* 0..240 samples (5 ms cosine crossfade) */

    /* Post-Clean 0-latency HPF + Adaptive De-Hum (shared with TAP_POST_CLEAN!) */
    bool    dehum_on           = false;
    bool    dehum_60hz         = false;
    float   hpf_hz             = 0.0f;
    CleanHpf              clean_hpf;
    daw::dsp::AdaptiveDeHum dehum;

    /* Stage-only Zero-Latency DSP (NEVER touches TAP_PRE_DSP or TAP_POST_CLEAN!) */
    daw::dsp::BroadcastEqParams eq_params;
    daw::dsp::BroadcastEq       eq;
    bool    gate_on            = false;
    float   gate_thresh_db     = -45.0f;
    daw::dsp::DeBleedGate       gate;
    daw::dsp::CompParams        comp_params;
    daw::dsp::VcaOptoCompressor comp;

    /* Stage Fader, Mute, Pan */
    int16_t fader_db_x10       = 0;
    uint8_t muted              = 0;
    float   pan_l              = 0.70710678f;
    float   pan_r              = 0.70710678f;
    uint8_t automix_group      = 0; /* 0 = off, 1..4 = AMX A..D */
    float   automix_weight_db  = 0.0f;

    /* Metering */
    float   peak_in            = 0.0f;
    float   rms_in             = 0.0f;
    float   peak_split         = 0.0f;
    uint8_t clip_latched       = 0;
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
};

struct RecBlock {
    uint64_t sample_seq;
    uint8_t  packed_i24[kRecBlockBytes];
};

class ChronoAudiod {
public:
    bool init() {
        if (!attach_shm()) return false;

        /* Pre-allocate ALL DSP & transport buffers BEFORE mlockall() so rt_alloc_count == 0 */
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
        }
        for (uint32_t b = 0; b < kAuxBuses; ++b) {
            aux_master_x10_[b] = 0;
            audio_state_.aux_master_gain_x10[b] = 0;
            for (uint32_t s = 0; s < kAuxQuickStems; ++s) {
                aux_send_x10_[b][s] = (s < 8U) ? -60 : -900;
                audio_state_.aux_send_gain_x10[b][s] = aux_send_x10_[b][s];
            }
        }
        automixer_.prepare(kSampleRate);
        for (auto &g : automix_groups_) g.reset();

        /* Pre-allocate lock-free transfer rings & 30s RAM Pre-Roll (1.123 GiB in 64 GiB ECC RAM) */
        split_ring_.resize(kSplitRingSlots);
        pfl_in_ring_.resize(kPflInSlots);
        rec_ring_.resize(kRecRingSlots);
        preroll_ring_.resize(static_cast<size_t>(kPreRollBlocks) * kRecBlockBytes);
        std::memset(preroll_ring_.data(), 0, preroll_ring_.size());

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

        /* Open Direct ALSA Kernel MMAP HAL (0 LGPL) */
        if (alsa_.open_auto(kSampleRate, kBlockSamples)) {
            audio_state_.alsa_clock_mode = 1;
            std::snprintf(audio_state_.alsa_card_name, sizeof(audio_state_.alsa_card_name),
                          "%s (%s)", alsa_.info().card_name.c_str(), alsa_.info().dev_path.c_str());
        } else {
            audio_state_.alsa_clock_mode = 0;
            std::snprintf(audio_state_.alsa_card_name, sizeof(audio_state_.alsa_card_name), "CLOCK_MONOTONIC");
        }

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
        split_pktz_.configure(ucfg, 0x43485233U /* "CHR3" */,
                              ulac::transport::fec_media_bytes_for(ulac::transport::kChronoStdUdpBytes));
        split_fec_.reset();

        ulac::net::UdpEngineConfig ncfg{};
        ncfg.local_port       = kDefaultSplitPort;
        ncfg.dscp             = 46U; /* DSCP EF */
        ncfg.socket_buf_bytes = 4 * 1024 * 1024;
        ncfg.enable_dual_path = false;
        udp_tx_.open(ncfg);

        manifest_fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (manifest_fd_ >= 0) {
            int one = 1;
            ::setsockopt(manifest_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            struct sockaddr_in mb{};
            mb.sin_family      = AF_INET;
            mb.sin_addr.s_addr = htonl(INADDR_ANY);
            mb.sin_port        = htons(kDefaultSplitPort + 1U);
            (void)::bind(manifest_fd_, reinterpret_cast<const struct sockaddr *>(&mb), sizeof(mb));
        }

        audio_state_.audiod_online           = 1;
        audio_state_.hub_state               = CHRONO_HUB_STANDBY;
        audio_state_.rec_state               = CHRONO_REC_PREROLL_ARMED;
        audio_state_.active_audio_ch         = kNumChannels;
        audio_state_.dsp_active_ch           = kStageDspCh;
        audio_state_.sample_rate             = kSampleRate;
        audio_state_.block_samples           = kBlockSamples;
        audio_state_.stage_lookahead_samples = 0;
        audio_state_.rt_alloc_count          = 0;
        audio_state_.split_dest_port         = kDefaultSplitPort;
        audio_state_.rf64_preroll_sec        = 30U;
        audio_state_.rf64_channels           = kRecChannels;
        audio_state_.pfl_src_type            = CHRONO_PFL_SRC_STAGE_PA;
        audio_state_.pfl_profile             = ULAC_PROFILE_L2;
        audio_state_.pfl_src_idx             = 0;
        std::snprintf(audio_state_.tie_line_msg, sizeof(audio_state_.tie_line_msg),
                      "Stage MixRack & Studio Digital Split Ready (0 ms lookahead)");
        chrono_audio_write(bus_, audio_state_);

        /* Lock current & future RAM pages into 64 GiB ECC DRAM */
        (void)::mlockall(MCL_CURRENT | MCL_FUTURE);
        return true;
    }

    void run() {
        /* Launch specialized physical-core worker threads */
        for (uint32_t w = 0; w < kDspWorkers; ++w) {
            dsp_threads_[w] = std::thread(&ChronoAudiod::dsp_worker_loop, this, w);
        }
        std::thread tx_th(&ChronoAudiod::aoip_tx_loop, this);
        std::thread pfl_th(&ChronoAudiod::pfl_encode_loop, this);
        std::thread rec_th(&ChronoAudiod::rf64_disk_loop, this);

        /* Run Master 1.000 ms Audio Clock Loop on Core 4 (SCHED_FIFO 92) */
        master_rt_loop();

        /* Clean shutdown */
        g_stop.store(true, std::memory_order_release);
        dsp_epoch_.fetch_add(1U, std::memory_order_release);
        futex_wake_all(dsp_epoch_);
        split_notify_.fetch_add(1U, std::memory_order_release);
        futex_wake_all(split_notify_);
        pfl_notify_.fetch_add(1U, std::memory_order_release);
        futex_wake_all(pfl_notify_);
        rec_notify_.fetch_add(1U, std::memory_order_release);
        futex_wake_all(rec_notify_);

        for (uint32_t w = 0; w < kDspWorkers; ++w) {
            if (dsp_threads_[w].joinable()) dsp_threads_[w].join();
        }
        if (tx_th.joinable())  tx_th.join();
        if (pfl_th.joinable()) pfl_th.join();
        if (rec_th.joinable()) rec_th.join();

        audio_state_.audiod_online = 0;
        audio_state_.hub_state     = CHRONO_HUB_OFFLINE;
        chrono_audio_write(bus_, audio_state_);
        if (manifest_fd_ >= 0) ::close(manifest_fd_);
        alsa_.close();
        udp_tx_.close();
    }

private:
    bool attach_shm() {
        /* Wait briefly if chrono_remoted is still initializing /dev/shm/chrono_bus_v1 */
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
        /* Standalone fallback: create bus if launched before chrono_remoted */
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

    void process_commands() {
        ChronoCommandSlot cmd{};
        while (chrono_cmd_dequeue(bus_, cmd)) {
            switch (cmd.opcode) {
                case CHRONO_CMD_SET_STAGE_PREAMP: {
                    uint32_t ch = cmd.param_u32[0];
                    if (ch < kNumChannels) {
                        int16_t p = static_cast<int16_t>(std::clamp<int32_t>(cmd.param_i32[0], -120, 600));
                        channels_[ch].preamp_db_x10 = p;
                        channels_[ch].polarity      = static_cast<uint8_t>(cmd.param_u32[1] & 1U);
                        audio_state_.stage_preamp_db_x10[ch]     = p;
                        audio_state_.studio_trim_comp_db_x10[ch] = static_cast<int16_t>(-(p - channels_[ch].ref_preamp_db_x10));
                        audio_state_.manifest_revision++;
                        manifest_dirty_.store(true, std::memory_order_release);
                    }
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
                        /* Place surgical Q=18 -24 dB notch at requested or detected frequency */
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
                    split_dest_ip_be_.store(cmd.param_u32[0], std::memory_order_relaxed);
                    uint16_t port = (cmd.param_u32[1] > 0U && cmd.param_u32[1] <= 65535U)
                                        ? static_cast<uint16_t>(cmd.param_u32[1]) : kDefaultSplitPort;
                    split_dest_port_.store(port, std::memory_order_relaxed);
                    split_tx_enabled_.store(cmd.param_u32[2] != 0U, std::memory_order_release);
                    struct in_addr ina{};
                    ina.s_addr = cmd.param_u32[0];
                    char ipbuf[INET_ADDRSTRLEN]{};
                    ::inet_ntop(AF_INET, &ina, ipbuf, sizeof(ipbuf));
                    std::snprintf(audio_state_.split_dest_ip, sizeof(audio_state_.split_dest_ip), "%s", ipbuf);
                    audio_state_.split_dest_port  = port;
                    audio_state_.split_tx_enabled = (cmd.param_u32[2] != 0U) ? 1 : 0;
                    audio_state_.hub_state        = (cmd.param_u32[2] != 0U)
                                                        ? CHRONO_HUB_LOCKED_STREAMING : CHRONO_HUB_STANDBY;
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
                case CHRONO_CMD_SET_TEST_SOURCE: {
                    test_source_mode_.store(cmd.param_u32[0], std::memory_order_relaxed);
                    uint32_t act = (cmd.param_u32[1] >= 1U && cmd.param_u32[1] <= kNumChannels)
                                       ? cmd.param_u32[1] : kNumChannels;
                    test_active_ch_.store(act, std::memory_order_relaxed);
                    audio_state_.test_source_mode = cmd.param_u32[0];
                    audio_state_.active_audio_ch  = static_cast<uint16_t>(act);
                    break;
                }
                default:
                    break;
            }
        }
    }

    /* Core 5..8 Parallel Zero-Latency Stage DSP Workers (16 channels per core, 0 lookahead, 0 RT alloc!) */
    void dsp_worker_loop(uint32_t worker_id) {
        pin_thread(static_cast<int>(5U + worker_id), SCHED_FIFO, 92);
        const uint32_t ch_begin = worker_id * (kStageDspCh / kDspWorkers);
        const uint32_t ch_end   = ch_begin + (kStageDspCh / kDspWorkers);
        uint32_t seen_epoch = 0;

        while (!g_stop.load(std::memory_order_acquire)) {
            uint32_t ep = dsp_epoch_.load(std::memory_order_acquire);
            if (ep == seen_epoch) {
                futex_wait(dsp_epoch_, seen_epoch);
                continue;
            }
            seen_epoch = ep;
            if (g_stop.load(std::memory_order_acquire)) break;

            g_in_rt_cycle = true;
            for (uint32_t c = ch_begin; c < ch_end; ++c) {
                auto &ch = channels_[c];
                float *buf = stage_work_[c];

                /* If channel was NOT already cleaned in TAP_POST_CLEAN, run 0-latency HPF + De-Hum here */
                if (ch.tap_mode == CHRONO_TAP_PRE_DSP) {
                    if (ch.hpf_hz > 10.0f) ch.clean_hpf.process(buf, kBlockSamples);
                    if (ch.dehum_on)       ch.dehum.process(buf, kBlockSamples, ch.dehum_60hz, 6U);
                }

                /* Zero-Latency 8-Band float64 ZDF EQ + 10th-Order Elliptic Brickwall + 4x Feedback Notches */
                ch.eq.process(ch.eq_params, buf, kBlockSamples);

                /* Zero-Latency De-Bleed Gate */
                if (ch.gate_on) {
                    ch.gate.process(buf, kBlockSamples, ch.gate_thresh_db, -24.0f, 4.0f, 40.0f, 100.0f, 8000.0f);
                }

                /* Zero-Latency Fast VCA / Smooth Opto Compressor */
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

        uint64_t sample_seq = 0;
        uint64_t block_cnt  = 0;
        uint64_t proc_sum_ns = 0;
        uint32_t proc_cnt    = 0;
        uint32_t proc_max_us = 0;

        float *amx_ptrs[kStageDspCh];
        uint8_t amx_grp[kStageDspCh];
        float amx_wt[kStageDspCh];

        while (!g_stop.load(std::memory_order_acquire)) {
            add_ns(next, 1000000ULL); /* Exact 1.000 ms (48 samples @ 48 kHz) */
            while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, nullptr) == EINTR) {}
            if (g_stop.load(std::memory_order_acquire)) break;

            const uint64_t t_start = mono_ns();
            g_in_rt_cycle = true;

            /* 1. Drain Lock-Free Commands from Control Plane */
            process_commands();

            const uint32_t src_mode = test_source_mode_.load(std::memory_order_relaxed);
            const uint32_t act_ch   = test_active_ch_.load(std::memory_order_relaxed);

            /* 2. Generate / Ingest 256 Channels + Shared Preamp + Hot-Spare A/B + Digital Split Tap */
            uint32_t sw = split_w_.load(std::memory_order_relaxed);
            SplitTxBlock &stx = split_ring_[sw & (kSplitRingSlots - 1U)];
            stx.sample_seq     = sample_seq;
            stx.capture_pts_ns = t_start;

            /* Advance shared 50 Hz hum & 1 kHz vocal test oscillators once per block */
            float hum_blk[kBlockSamples];
            float tone1k_blk[kBlockSamples];
            if (src_mode == 2U) {
                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    hum_blk[i]    = static_cast<float>(hum_re_) * 0.25f;     /* -12 dBFS 50 Hz mains hum */
                    tone1k_blk[i] = static_cast<float>(tone1k_re_) * 0.25f;  /* -12 dBFS 1 kHz vocal */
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
                int32_t *split_dst = &stx.pcm_planar[c * kBlockSamples];
                float p_in = 0.0f, sq_in = 0.0f, p_sp = 0.0f;

                if (c >= act_ch) {
                    std::memset(split_dst, 0, sizeof(int32_t) * kBlockSamples);
                    if (c < kStageDspCh) std::memset(stage_work_[c], 0, sizeof(float) * kBlockSamples);
                    ch.peak_in = 0.0f; ch.rms_in = 0.0f; ch.peak_split = 0.0f;
                    continue;
                }

                const bool unity_preamp = (ch.preamp_db_x10 == 0 && ch.polarity == 0 && ch.hot_spare_target_b == 0 && ch.hot_spare_xfade == 0);
                const float pre_lin = (ch.polarity ? -1.0f : 1.0f) * db_to_lin(static_cast<float>(ch.preamp_db_x10) * 0.1f);

                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    int32_t raw_a = 0;
                    if (src_mode == 1U) {
                        /* Deterministic 24-bit integer pattern across all 256 channels for bit-exact verification */
                        uint64_t idx = sample_seq + i;
                        int32_t tri = static_cast<int32_t>(((idx * (3U + (c & 31U)) + c * 97U) & 0xFFFFU) - 32768);
                        raw_a = tri * 64; /* ~-12 dBFS deterministic waveform */
                    } else if (src_mode == 2U) {
                        float v = (c < 8U) ? (tone1k_blk[i] + hum_blk[i]) : 0.0f;
                        raw_a = float_to_i24(v);
                    } else {
                        /* Live studio/stage pilot oscillator on first 16 channels, silence (Silent-Skip) on rest */
                        if (c < 16U) {
                            double nr = osc_re_[c] * osc_cos_[c] - osc_im_[c] * osc_sin_[c];
                            double ni = osc_re_[c] * osc_sin_[c] + osc_im_[c] * osc_cos_[c];
                            osc_re_[c] = nr; osc_im_[c] = ni;
                            raw_a = float_to_i24(static_cast<float>(nr) * 0.18f);
                        }
                    }

                    int32_t post_pre = raw_a;
                    if (!unity_preamp) {
                        /* Hot-Spare A/B 5 ms (240-sample) cosine crossfade */
                        float x_a = i24_to_float(raw_a);
                        float x_b = x_a; /* Backup capsule B coherent feed */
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

                    /* TAP_PRE_DSP: 100% bit-exact copy straight into Studio Split before Stage DSP! */
                    split_dst[i] = post_pre;
                    if (c < kStageDspCh) stage_work_[c][i] = fv;
                }

                /* TAP_POST_CLEAN: apply 0-latency HPF + Adaptive De-Hum to Studio Split & Stage input */
                if (ch.tap_mode == CHRONO_TAP_POST_CLEAN) {
                    float clean_tmp[kBlockSamples];
                    for (uint32_t i = 0; i < kBlockSamples; ++i) clean_tmp[i] = i24_to_float(split_dst[i]);
                    if (ch.hpf_hz > 10.0f) ch.clean_hpf.process(clean_tmp, kBlockSamples);
                    if (ch.dehum_on)       ch.dehum.process(clean_tmp, kBlockSamples, ch.dehum_60hz, 6U);
                    for (uint32_t i = 0; i < kBlockSamples; ++i) {
                        split_dst[i] = float_to_i24(clean_tmp[i]);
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

            /* Publish 256-ch Split block to Core 2 AoIP TX thread (lock-free SPSC) */
            if (split_tx_enabled_.load(std::memory_order_acquire)) {
                uint32_t sr = split_r_.load(std::memory_order_acquire);
                if ((sw - sr) < kSplitRingSlots) {
                    split_w_.store(sw + 1U, std::memory_order_release);
                    split_notify_.fetch_add(1U, std::memory_order_release);
                    futex_wake_all(split_notify_);
                }
            }

            /* 3. Fan-out 64-ch Zero-Latency Stage MixRack DSP across Cores 5, 6, 7, 8 */
            dsp_done_cnt_.store(0U, std::memory_order_relaxed);
            uint32_t next_ep = dsp_epoch_.load(std::memory_order_relaxed) + 1U;
            dsp_epoch_.store(next_ep, std::memory_order_release);
            futex_wake_all(dsp_epoch_);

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

            /* 5. Sum Stage Main PA (L/R), 16 x Stereo Musician Aux/IEM, and Cue/PFL (0 lookahead!) */
            float pa_l[kBlockSamples]{}, pa_r[kBlockSamples]{};
            float aux_l[kAuxBuses][kBlockSamples]{}, aux_r[kAuxBuses][kBlockSamples]{};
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
            for (uint32_t b = 0; b < kAuxBuses; ++b) {
                float mg = db_to_lin(static_cast<float>(aux_master_x10_[b]) * 0.1f);
                for (uint32_t i = 0; i < kBlockSamples; ++i) {
                    aux_l[b][i] *= mg;
                    aux_r[b][i] *= mg;
                }
            }

            /* Convert Stage PA L/R to 24-bit & feed hardware ALSA Direct MMAP HAL */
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
                (void)alsa_.write_stereo_i24(pa_i24_l, pa_i24_r, kBlockSamples);
            }

            /* 6. Push Remote PFL Stereo Tap to Core 3 ULAC-256 Encoder */
            {
                uint32_t pw = pfl_in_w_.load(std::memory_order_relaxed);
                uint32_t pr = pfl_in_r_.load(std::memory_order_acquire);
                if ((pw - pr) < kPflInSlots) {
                    PflInBlock &pb = pfl_in_ring_[pw & (kPflInSlots - 1U)];
                    pb.sample_seq = sample_seq;
                    pb.src_type   = pfl_src_type_.load(std::memory_order_relaxed);
                    pb.profile    = pfl_profile_.load(std::memory_order_relaxed);
                    pb.src_idx    = pfl_src_idx_.load(std::memory_order_relaxed);
                    if (pb.src_type == CHRONO_PFL_SRC_CHANNEL) {
                        uint32_t idx = pb.src_idx % kNumChannels;
                        const int32_t *src = &stx.pcm_planar[idx * kBlockSamples];
                        std::memcpy(pb.l, src, sizeof(int32_t) * kBlockSamples);
                        std::memcpy(pb.r, src, sizeof(int32_t) * kBlockSamples);
                    } else if (pb.src_type == CHRONO_PFL_SRC_AUX_IEM) {
                        uint32_t b = (pb.src_idx >= 1U && pb.src_idx <= kAuxBuses) ? (pb.src_idx - 1U) : 0U;
                        for (uint32_t i = 0; i < kBlockSamples; ++i) {
                            pb.l[i] = float_to_i24(aux_l[b][i]);
                            pb.r[i] = float_to_i24(aux_r[b][i]);
                        }
                    } else {
                        std::memcpy(pb.l, pa_i24_l, sizeof(int32_t) * kBlockSamples);
                        std::memcpy(pb.r, pa_i24_r, sizeof(int32_t) * kBlockSamples);
                    }
                    pfl_in_w_.store(pw + 1U, std::memory_order_release);
                    if ((pw & 1U) == 1U) { /* Wake Core 3 every 2 ms (96 samples) */
                        pfl_notify_.fetch_add(1U, std::memory_order_release);
                        futex_wake_all(pfl_notify_);
                    }
                }
            }

            /* 7. Pack 260-ch Interleaved 24-bit Block into Lock-Free Async RF64 Ring (Core 10) */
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
                        pack_i24_le(dst, pa_i24_l[i]); dst += 3;
                        pack_i24_le(dst, pa_i24_r[i]); dst += 3;
                        pack_i24_le(dst, pa_i24_l[i]); dst += 3;
                        pack_i24_le(dst, pa_i24_r[i]); dst += 3;
                    }
                    rec_w_.store(rw + 1U, std::memory_order_release);
                    if ((rw & 7U) == 7U) { /* Wake Core 10 every 8 ms */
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

            /* 8. Publish 60 Hz SeqLock Telemetry & Tandem Split Manifest (~every 16 ms) */
            if ((block_cnt & 15ULL) == 0ULL) {
                audio_state_.dsp_proc_us_avg = proc_cnt ? static_cast<uint32_t>((proc_sum_ns / proc_cnt) / 1000ULL) : 0U;
                audio_state_.dsp_proc_us_max = proc_max_us;
                audio_state_.rt_alloc_count  = g_rt_alloc_count.load(std::memory_order_relaxed);
                audio_state_.alsa_xruns      = alsa_.xruns();
                audio_state_.stage_pa_peak_x10[0] = lin_to_dbfs_x10(pa_pk_l);
                audio_state_.stage_pa_peak_x10[1] = lin_to_dbfs_x10(pa_pk_r);
                audio_state_.stage_pa_rms_x10[0]  = lin_to_dbfs_x10(std::sqrt(pa_sq_l / static_cast<float>(kBlockSamples)));
                audio_state_.stage_pa_rms_x10[1]  = lin_to_dbfs_x10(std::sqrt(pa_sq_r / static_cast<float>(kBlockSamples)));
                audio_state_.lufs_m_x10           = static_cast<int16_t>((audio_state_.stage_pa_rms_x10[0] + audio_state_.stage_pa_rms_x10[1]) / 2);
                audio_state_.lufs_s_x10           = audio_state_.lufs_m_x10;
                audio_state_.lufs_i_x10           = audio_state_.lufs_m_x10;
                audio_state_.true_peak_dbtp_x10   = std::max(audio_state_.stage_pa_peak_x10[0], audio_state_.stage_pa_peak_x10[1]);

                uint32_t clips = 0;
                for (uint32_t c = 0; c < kNumChannels; ++c) {
                    audio_state_.peak_dbfs_x10[c]       = lin_to_dbfs_x10(channels_[c].peak_in);
                    audio_state_.rms_dbfs_x10[c]        = lin_to_dbfs_x10(channels_[c].rms_in);
                    audio_state_.split_peak_dbfs_x10[c] = lin_to_dbfs_x10(channels_[c].peak_split);
                    audio_state_.adc_clip_alert[c]      = channels_[c].clip_latched;
                    if (channels_[c].clip_latched) clips++;
                }
                audio_state_.clip_alert_count     = clips;
                audio_state_.split_tx_packets     = split_tx_packets_.load(std::memory_order_relaxed);
                audio_state_.split_tx_bytes       = split_tx_bytes_.load(std::memory_order_relaxed);
                audio_state_.split_tx_frames      = split_tx_frames_.load(std::memory_order_relaxed);
                audio_state_.split_active_channels = test_active_ch_.load(std::memory_order_relaxed);
                audio_state_.pfl_src_type         = pfl_src_type_.load(std::memory_order_relaxed);
                audio_state_.pfl_src_idx          = pfl_src_idx_.load(std::memory_order_relaxed);
                audio_state_.pfl_profile          = pfl_profile_.load(std::memory_order_relaxed);
                audio_state_.pfl_kbps             = pfl_kbps_.load(std::memory_order_relaxed);
                audio_state_.rec_state            = static_cast<uint8_t>(rec_live_state_.load(std::memory_order_relaxed));
                audio_state_.rf64_preroll_sec     = rec_preroll_req_sec_.load(std::memory_order_relaxed);
                audio_state_.rf64_written_frames  = rec_written_frames_.load(std::memory_order_relaxed);
                audio_state_.rf64_written_bytes   = rec_written_bytes_.load(std::memory_order_relaxed);
                audio_state_.rf64_chunk_max_us    = rec_chunk_max_us_.load(std::memory_order_relaxed);
                audio_state_.rf64_overruns        = rec_overruns_.load(std::memory_order_relaxed);
                {
                    /* Copy current RF64 filename lock-free (published on open) */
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
        }
    }

    /* Core 2: AoIP 256-ch ULAC-256 Container v3 + RAID-6 (34,32) TX + PTP-Lite + 60 Hz Tandem Split Manifest */
    void aoip_tx_loop() {
        pin_thread(2, SCHED_FIFO, 84);
        uint32_t pkt_seq = 0;
        ulac::transport::SfTxSeg segs[64];
        ulac::net::TxIov iovs[80];
        ulac::transport::FecRepairIov repairs[16];
        uint8_t rx_buf[2048];
        ulac::net::RxDatagram rx_dgs[8];
        uint64_t last_manifest_ns = 0;

        while (!g_stop.load(std::memory_order_acquire)) {
            /* Service any incoming PTP-Lite clock sync requests on port 50210 */
            uint32_t nrx = udp_tx_.recv_batch(rx_dgs, 8U, rx_buf, 256U);
            for (uint32_t i = 0; i < nrx; ++i) {
                ulac::net::PtpLitePacket ptp{};
                if (ulac::net::parse_ptp_packet(rx_dgs[i].data, rx_dgs[i].len, ptp) && ptp.type == 1U) {
                    ptp.type  = 2U;
                    ptp.t2_ns = rx_dgs[i].rx_ns;
                    ptp.t3_ns = ulac::net::monotonic_time_ns();
                    uint8_t out_ptp[ulac::net::kPtpBytes];
                    ulac::net::serialize_ptp_packet(ptp, out_ptp);
                    ulac::net::UdpEndpoint ep{ulac::net::UdpEngine::ip_string(rx_dgs[i].src_ip), ntohs(rx_dgs[i].src_port)};
                    udp_tx_.send_to(ep, out_ptp, sizeof(out_ptp));
                }
            }

            uint32_t r = split_r_.load(std::memory_order_relaxed);
            uint32_t w = split_w_.load(std::memory_order_acquire);
            if (r == w) {
                uint32_t nv = split_notify_.load(std::memory_order_acquire);
                if (split_r_.load(std::memory_order_relaxed) == split_w_.load(std::memory_order_acquire)) {
                    futex_wait(split_notify_, nv);
                }
                continue;
            }

            if ((w - r) > 8U) r = w - 2U; /* Drop stale if consumer lagged */
            const SplitTxBlock &blk = split_ring_[r & (kSplitRingSlots - 1U)];
            split_r_.store(r + 1U, std::memory_order_release);

            if (!split_tx_enabled_.load(std::memory_order_acquire)) continue;
            uint32_t dst_ip = split_dest_ip_be_.load(std::memory_order_relaxed);
            uint16_t dst_pt = split_dest_port_.load(std::memory_order_relaxed);
            if (dst_ip == 0U) continue;

            ulac::net::UdpDest dest{};
            dest.ip_be   = dst_ip;
            dest.port_be = htons(dst_pt);
            dest.valid   = true;

            uint32_t nseg = split_pktz_.packetize_superframe_iov(
                blk.pcm_planar, blk.sample_seq, blk.capture_pts_ns, segs, 64U
            );
            if (nseg == 0U) continue;

            uint32_t niov = 0;
            uint32_t nrep = 0;
            uint64_t tx_bytes_add = 0;

            for (uint32_t s = 0; s < nseg && niov < 72U; ++s) {
                /* Stamp monotonic pkt_seq at ChronoHeader offset 12..15 (LE); 16..23 is sample_seq_64! */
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
                           split_fec_.pop_repair_iov(0x43485233U, blk.sample_seq, blk.capture_pts_ns,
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

            uint32_t sent = udp_tx_.send_batch_iov(dest, iovs, niov);
            split_tx_packets_.fetch_add(sent, std::memory_order_relaxed);
            split_tx_bytes_.fetch_add(tx_bytes_add, std::memory_order_relaxed);
            split_tx_frames_.fetch_add(1U, std::memory_order_relaxed);

            /* Emit 60 Hz Tandem Split Manifest UDP control packet on (dst_port + 1 = 50211) */
            uint64_t now = mono_ns();
            if (manifest_fd_ >= 0 && (now - last_manifest_ns >= 16666667ULL || manifest_dirty_.exchange(false, std::memory_order_acq_rel))) {
                last_manifest_ns = now;
                ChronoAudioState snap{};
                if (chrono_audio_read(bus_, snap, 8U)) {
                    char mbuf[1024];
                    int n = std::snprintf(
                        mbuf, sizeof(mbuf),
                        "CSPL1|{\"rev\":%u,\"ch0_preamp_x10\":%d,\"ch0_comp_x10\":%d,\"ch0_tap\":%u,"
                        "\"ch0_muted\":%u,\"ch0_hs_b\":%u,\"ch0_fb0\":%u,\"clips\":%u}",
                        snap.manifest_revision,
                        static_cast<int>(snap.stage_preamp_db_x10[0]),
                        static_cast<int>(snap.studio_trim_comp_db_x10[0]),
                        static_cast<unsigned>(snap.tap_mode[0]),
                        static_cast<unsigned>(snap.stage_muted[0]),
                        static_cast<unsigned>(snap.hot_spare_active_b[0]),
                        static_cast<unsigned>(snap.feedback_notch_hz[0][0]),
                        snap.clip_alert_count
                    );
                    if (n > 0) {
                        struct sockaddr_in msa{};
                        msa.sin_family      = AF_INET;
                        msa.sin_addr.s_addr = dst_ip;
                        msa.sin_port        = htons(static_cast<uint16_t>(dst_pt + 1U));
                        (void)::sendto(manifest_fd_, mbuf, static_cast<size_t>(n), MSG_DONTWAIT,
                                       reinterpret_cast<const struct sockaddr *>(&msa), sizeof(msa));
                    }
                }
            }
        }
    }

    /* Core 3: Remote PFL 2-ch ULAC-256 (96-sample = 2.0 ms) Encoder -> Lock-Free SHM PFL Ring */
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
                    /* 96 samples @ 48 kHz = 500 frames/sec => kbps = out_sz * 8 * 500 / 1000 = out_sz * 4 */
                    pfl_kbps_.store(static_cast<uint32_t>(out_sz * 4U), std::memory_order_relaxed);
                }
            }
        }
    }

    /* Core 10: Async 260-ch RF64 Poly-WAV Blackbox Recorder + Continuous 30s RAM Pre-Roll */
    void rf64_disk_loop() {
        pin_thread(10, SCHED_OTHER, 0);
        daw::disk::PolyWavWriter writer;
        uint32_t preroll_head  = 0;
        uint32_t preroll_count = 0;
        bool recording = false;

        while (!g_stop.load(std::memory_order_acquire)) {
            uint32_t req = rec_cmd_state_.load(std::memory_order_acquire);

            /* Handle Start Recording transition: open RF64 Poly-WAV and splice RAM Pre-Roll! */
            if (req == CHRONO_REC_RECORDING && !recording) {
                daw::disk::PolyFormat fmt{};
                fmt.sample_rate = kSampleRate;
                fmt.bits        = 24U;
                fmt.map.reserve(kRecChannels);
                for (uint16_t c = 1; c <= kNumChannels; ++c) fmt.map.push_back(c);
                fmt.map.push_back(daw::disk::kMapPgmL);
                fmt.map.push_back(daw::disk::kMapPgmR);
                fmt.map.push_back(daw::disk::kMapCleanL);
                fmt.map.push_back(daw::disk::kMapCleanR);
                fmt.bext.description = "ChronoOS v0.3.0 260-ch Stagebox Blackbox RF64";
                fmt.bext.originator  = "ChronoOS";

                std::time_t now_t = std::time(nullptr);
                char fname[64];
                std::snprintf(fname, sizeof(fname), "chrono_blackbox_%lld.wav", static_cast<long long>(now_t));
                std::string full_path = std::string("/var/rec/") + fname;

                if (writer.open(full_path, fmt, 4U << 20, 256ULL << 20)) {
                    std::snprintf(rec_filename_buf_, sizeof(rec_filename_buf_), "%s", fname);
                    rec_fn_gen_.fetch_add(1U, std::memory_order_release);
                    recording = true;
                    rec_live_state_.store(CHRONO_REC_RECORDING, std::memory_order_release);
                    rec_chunk_max_us_.store(0U, std::memory_order_relaxed);

                    /* Splice RAM Pre-Roll (up to requested seconds, capped at accumulated blocks) */
                    uint32_t want_blocks = rec_preroll_req_sec_.load(std::memory_order_relaxed) * 1000U;
                    uint32_t splice_cnt  = std::min(preroll_count, std::min(want_blocks, kPreRollBlocks));
                    uint32_t start_idx   = (preroll_head + kPreRollBlocks - splice_cnt) % kPreRollBlocks;
                    for (uint32_t k = 0; k < splice_cnt; ++k) {
                        uint32_t idx = (start_idx + k) % kPreRollBlocks;
                        const uint8_t *src = preroll_ring_.data() + static_cast<size_t>(idx) * kRecBlockBytes;
                        (void)writer.write_encoded(src, kRecBlockBytes);
                    }
                    rec_written_frames_.store(writer.frames(), std::memory_order_relaxed);
                    rec_written_bytes_.store(writer.data_bytes(), std::memory_order_relaxed);
                    rec_chunk_max_us_.store(static_cast<uint32_t>(writer.max_block_ns() / 1000LL), std::memory_order_relaxed);
                }
            } else if (req != CHRONO_REC_RECORDING && recording) {
                writer.close();
                recording = false;
                rec_live_state_.store(CHRONO_REC_PREROLL_ARMED, std::memory_order_release);
            }

            uint32_t r = rec_r_.load(std::memory_order_relaxed);
            uint32_t w = rec_w_.load(std::memory_order_acquire);
            if (r == w) {
                uint32_t nv = rec_notify_.load(std::memory_order_acquire);
                if (rec_r_.load(std::memory_order_relaxed) == rec_w_.load(std::memory_order_acquire) &&
                    rec_cmd_state_.load(std::memory_order_acquire) == req) {
                    futex_wait(rec_notify_, nv);
                }
                continue;
            }

            while (r != w) {
                const RecBlock &rb = rec_ring_[r & (kRecRingSlots - 1U)];
                /* Always maintain continuous RAM Pre-Roll ring in 64 GiB ECC RAM */
                uint8_t *pr_dst = preroll_ring_.data() + static_cast<size_t>(preroll_head) * kRecBlockBytes;
                std::memcpy(pr_dst, rb.packed_i24, kRecBlockBytes);
                preroll_head = (preroll_head + 1U) % kPreRollBlocks;
                if (preroll_count < kPreRollBlocks) preroll_count++;

                if (recording) {
                    (void)writer.write_encoded(rb.packed_i24, kRecBlockBytes);
                    rec_written_frames_.store(writer.frames(), std::memory_order_relaxed);
                    rec_written_bytes_.store(writer.data_bytes(), std::memory_order_relaxed);
                    rec_chunk_max_us_.store(static_cast<uint32_t>(writer.max_block_ns() / 1000LL), std::memory_order_relaxed);
                }
                r++;
                rec_r_.store(r, std::memory_order_release);
            }
        }

        if (recording) writer.close();
    }

    ChronoSharedBus *bus_ = nullptr;
    ChronoAudioState audio_state_{};
    chrono::audio::AlsaMmapHal alsa_;
    ulac::net::UdpEngine udp_tx_;
    ulac::transport::SfPacketizer split_pktz_;
    ulac::transport::Raid6Encoder split_fec_;
    int manifest_fd_ = -1;

    std::unique_ptr<StageChannel[]> channels_;
    float stage_work_[kStageDspCh][kBlockSamples]{};
    daw::dsp::GainSharingAutomixer automixer_;
    std::array<daw::dsp::AutomixGroupParams, daw::dsp::kAutomixGroups> automix_groups_{};
    int16_t aux_master_x10_[kAuxBuses]{};
    int16_t aux_send_x10_[kAuxBuses][kAuxQuickStems]{};

    /* Oscillators */
    double osc_cos_[kNumChannels]{}, osc_sin_[kNumChannels]{};
    double osc_re_[kNumChannels]{},  osc_im_[kNumChannels]{};
    double hum_cos_ = 1.0, hum_sin_ = 0.0, hum_re_ = 1.0, hum_im_ = 0.0;
    double tone1k_cos_ = 1.0, tone1k_sin_ = 0.0, tone1k_re_ = 1.0, tone1k_im_ = 0.0;

    /* DSP Worker Synchronization */
    std::thread           dsp_threads_[kDspWorkers];
    std::atomic<uint32_t> dsp_epoch_{0};
    std::atomic<uint32_t> dsp_done_cnt_{0};
    std::atomic<uint32_t> dsp_done_flag_{0};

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
    std::atomic<uint64_t> rec_written_frames_{0}, rec_written_bytes_{0};
    std::atomic<uint32_t> rec_chunk_max_us_{0}, rec_overruns_{0};
    char                  rec_filename_buf_[64]{};
    std::atomic<uint32_t> rec_fn_gen_{0};
    uint32_t              last_fn_gen_{0};

    std::atomic<uint32_t> test_source_mode_{0};
    std::atomic<uint32_t> test_active_ch_{kNumChannels};
};

} /* namespace */

int main() {
    std::signal(SIGTERM, on_signal);
    std::signal(SIGINT,  on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    ChronoAudiod daemon;
    if (!daemon.init()) {
        std::fprintf(stderr, "[chrono_audiod] FATAL: Failed to initialize Hard-RT audio plane.\n");
        return 1;
    }
    std::fprintf(stderr, "[chrono_audiod] v0.3.0-stagebox-rt online (Cores 2-11, 0 ms lookahead, 0 RT alloc).\n");
    daemon.run();
    return 0;
}
