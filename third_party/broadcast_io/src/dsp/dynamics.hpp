/*
 * BroadcastDAW 4.2 Channel & Bus Dynamics (Fast VCA / Smooth Opto + Parallel Dry/Wet + Zero-Latency Peak Limiter):
 *   - Fast VCA: tight feed-forward peak/RMS transient control for drums, instruments, and punchy stems.
 *   - Smooth Opto: T4B-inspired dual-stage program-dependent release (primary fast recovery + slow optical memory cell)
 *     for natural broadcast dialogue, hosts, and lead vocals.
 *   - Sidechain HPF (Off / 80 Hz / 150 Hz ZDF Butterworth), Soft Knee (0..18 dB), Ratio (1.0..20:1), Make-Up Gain,
 *     and parallel Dry/Wet mix (0..100%).
 *   - Stereo-linked `Bus Glue` processing for the 8 stereo Stems, PGM Master, and Clean Feed (0 cycles when bypassed).
 */
#ifndef DAW_DYNAMICS_HPP
#define DAW_DYNAMICS_HPP

#include "broadcast_eq.hpp"

#include <atomic>
#include <cstdint>

namespace daw::dsp {

enum class CompMode : uint8_t {
    FastVca = 0,
    SmoothOpto = 1
};

enum class CompScHpf : uint8_t {
    Off = 0,
    Hz80 = 1,
    Hz150 = 2
};

struct CompParams {
    std::atomic<bool>    on{false};
    std::atomic<uint8_t> mode{static_cast<uint8_t>(CompMode::FastVca)};
    std::atomic<uint8_t> sc_hpf{static_cast<uint8_t>(CompScHpf::Off)};
    std::atomic<float>   thresh_db{-18.0f};   /* -60 .. 0 dB */
    std::atomic<float>   ratio{4.0f};         /* 1.0 .. 20.0 */
    std::atomic<float>   knee_db{4.0f};       /* 0 .. 18 dB */
    std::atomic<float>   attack_ms{5.0f};     /* 0.1 .. 100 ms */
    std::atomic<float>   release_ms{120.0f};  /* 10 .. 1500 ms */
    std::atomic<float>   makeup_db{0.0f};     /* -12 .. +24 dB */
    std::atomic<float>   wet_pct{100.0f};     /* 0 .. 100 % */

    void reset() {
        on = false;
        mode = static_cast<uint8_t>(CompMode::FastVca);
        sc_hpf = static_cast<uint8_t>(CompScHpf::Off);
        thresh_db = -18.0f;
        ratio = 4.0f;
        knee_db = 4.0f;
        attack_ms = 5.0f;
        release_ms = 120.0f;
        makeup_db = 0.0f;
        wet_pct = 100.0f;
    }
};

class VcaOptoCompressor {
public:
    void prepare(double sample_rate);
    void reset();

    /* Process mono channel in place; returns worst gain reduction in dB (<= 0) */
    float process_mono(float *x, uint32_t n, CompMode mode, CompScHpf sc_hpf,
                       float thresh_db, float ratio, float knee_db,
                       float attack_ms, float release_ms, float makeup_db, float wet_pct);

    /* Stereo-linked Bus Glue processing (8 Stems, PGM Master, Clean Feed); returns worst GR in dB (<= 0).
       If gain_trace != nullptr, writes per-sample composite gain multiplier into gain_trace[0..n). */
    float process_stereo(const CompParams &p, float *l, float *r, uint32_t n, float *gain_trace = nullptr);

    float gr_db() const { return gr_db_.load(std::memory_order_relaxed); }

private:
    void update_hpf(CompScHpf h);

    double fs_ = 48000.0;
    ZdfSvf hpf_l_, hpf_r_;
    uint8_t c_hpf_ = 255u;
    float env_db_ = -120.0f;
    float opto_slow_db_ = 0.0f; /* optical memory cell (>= 0 dB compression history) */
    std::atomic<float> gr_db_{0.0f};
};

class PeakLimiter {
public:
    void prepare(double sample_rate);
    void reset();
    float process_mono(float *x, uint32_t n, float ceiling_db);

private:
    double fs_ = 48000.0;
    float g_ = 1.0f;
    float rel_a_ = 0.001f;
};

} /* namespace daw::dsp */
#endif
