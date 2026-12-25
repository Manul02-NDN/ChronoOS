/*
 * BroadcastDAW 4.2 Ultra-Low-Latency Live Speech Hygiene:
 *   1. Adaptive 50/60 Hz De-Hum: auto-tracking (+-1.5 Hz quadrature discriminator) + up to 8 Q=28 ZDF harmonic notches
 *      (0 samples latency, >40 dB mains hum & buzz suppression).
 *   2. Bark-Band Speech Denoiser: 64-sample @ 48 kHz (128 @ 96 kHz) 50% Sqrt-Hann overlap-add STFT (latency 1.333 ms
 *      <= 2.0 ms; 0 samples when bypassed), 16 Bark bands, Ephraim-Malah decision-directed Wiener estimator + 3-tap
 *      inter-band smoothing, stationary noise tracker + 1-Click Learn Noise Floor (0..18 dB reduction).
 *   3. De-Bleed Expander / Gate: ZDF SVF HPF/LPF sidechain bandpass, open/close threshold hysteresis, Hold, soft Range.
 *   4. Zero-Latency Split-Band De-Esser: phase-compensated 4..12 kHz ZDF crossover, Split-Band / Wideband modes,
 *      relative-to-broadband sibilance RMS detector, and Listen Sibilance monitor tap for Cue Bus.
 */
#ifndef DAW_SPEECH_CLEAN_HPP
#define DAW_SPEECH_CLEAN_HPP

#include "broadcast_eq.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace daw::dsp {

struct SpeechCleanParams {
    /* 1. Adaptive 50/60 Hz De-Hum */
    std::atomic<bool>     dehum_on{false};
    std::atomic<bool>     dehum_60hz{false};      /* false = 50 Hz, true = 60 Hz */
    std::atomic<uint32_t> dehum_harmonics{6u};    /* 1 .. 8 */

    /* 2. Bark-Band Speech Denoiser (<= 2.0 ms) */
    std::atomic<bool>     denoise_on{false};
    std::atomic<float>    denoise_db{12.0f};      /* 0 .. 18 dB max suppression */
    std::atomic<uint32_t> denoise_learn_gen{0u};  /* incremented by UI "Learn Noise Floor" button */

    /* 3. De-Bleed Expander / Gate (gate_on & gate_thresh_db live on StripParams for 4.0/4.1 compatibility) */
    std::atomic<float>    gate_range_db{-80.0f};  /* -80 .. 0 dB (-18..-24 dB for soft broadcast de-bleed) */
    std::atomic<float>    gate_hyst_db{4.0f};     /* 1 .. 12 dB hysteresis */
    std::atomic<float>    gate_hold_ms{40.0f};    /* 0 .. 250 ms */
    std::atomic<float>    gate_sc_hpf_hz{100.0f}; /* 20 .. 600 Hz */
    std::atomic<float>    gate_sc_lpf_hz{8000.0f};/* 1000 .. 16000 Hz */

    /* 4. Zero-Latency Split-Band De-Esser */
    std::atomic<bool>     deess_on{false};
    std::atomic<bool>     deess_wideband{false};  /* false = Split-Band, true = Wideband */
    std::atomic<bool>     deess_listen{false};    /* routes isolated sibilance band to Cue Bus */
    std::atomic<float>    deess_freq_hz{6500.0f}; /* 4000 .. 12000 Hz */
    std::atomic<float>    deess_thresh_db{-24.0f};/* -50 .. 0 dB */
    std::atomic<float>    deess_amount_db{10.0f}; /* 0 .. 18 dB */

    void reset() {
        dehum_on = false; dehum_60hz = false; dehum_harmonics = 6u;
        denoise_on = false; denoise_db = 12.0f; denoise_learn_gen = 0u;
        gate_range_db = -80.0f; gate_hyst_db = 4.0f; gate_hold_ms = 40.0f;
        gate_sc_hpf_hz = 100.0f; gate_sc_lpf_hz = 8000.0f;
        deess_on = false; deess_wideband = false; deess_listen = false;
        deess_freq_hz = 6500.0f; deess_thresh_db = -24.0f; deess_amount_db = 10.0f;
    }
};

/* 1. Adaptive 50/60 Hz De-Hum (0 samples latency) */
class AdaptiveDeHum {
public:
    static constexpr uint32_t kMaxHarm = 8u;
    void prepare(double sample_rate);
    void reset();
    void process(float *x, uint32_t n, bool base_60hz, uint32_t harmonics);
    float tracked_hz() const { return tracked_hz_; }

private:
    void update_notches(double f0, uint32_t harm);
    double fs_ = 48000.0;
    float tracked_hz_ = 50.0f;
    uint32_t cur_harm_ = 0u;
    bool cur_60_ = false;
    bool freq_locked_ = false;
    /* 3-point Hann-windowed quadrature phasor probes at (base - 1.2, base, base + 1.2 Hz) — 0 trig calls per sample */
    double osc_r_[3] = { 1.0, 1.0, 1.0 };
    double osc_i_[3] = { 0.0, 0.0, 0.0 };
    double step_r_[3] = { 1.0, 1.0, 1.0 };
    double step_i_[3] = { 0.0, 0.0, 0.0 };
    double win_r_ = 1.0, win_i_ = 0.0, win_sr_ = 1.0, win_si_ = 0.0;
    double acc_i_[3] = { 0.0, 0.0, 0.0 };
    double acc_q_[3] = { 0.0, 0.0, 0.0 };
    uint32_t probe_cnt_ = 0u;
    std::array<ZdfSvf, kMaxHarm> notches_{};
};

/* 2. Bark-Band Speech Denoiser (64-sample STFT @ 48k / 128-sample @ 96k => 1.333 ms <= 2.0 ms latency; 0 RT alloc) */
class BarkSpeechDenoiser {
public:
    static constexpr uint32_t kMaxFft = 128u;
    static constexpr uint32_t kMaxBins = kMaxFft / 2u + 1u;
    static constexpr uint32_t kBarkBands = 16u;

    void prepare(double sample_rate);
    void reset();
    void process(float *x, uint32_t n, float max_red_db, uint32_t learn_gen);
    uint32_t latency_samples() const { return win_size_; }

private:
    void process_hop(float max_red_db, bool force_learn);

    double fs_ = 48000.0;
    uint32_t win_size_ = 64u, hop_size_ = 32u, fft_size_ = 64u, bins_ = 33u;
    uint32_t pos_ = 0u, hop_cnt_ = 0u;
    uint32_t last_learn_gen_ = 0u, learn_hops_left_ = 0u;
    uint32_t min_tick_ = 0u;
    bool noise_seeded_ = false;

    std::array<float, kMaxFft> win_{}, in_fifo_{}, out_ola_{}, out_fifo_{};
    std::array<float, kMaxFft> re_{}, im_{};
    std::array<uint8_t, kMaxBins> bin_band_{};
    std::array<float, kBarkBands> noise_psd_{}, smooth_pwr_{}, min_cand_{}, prev_post_snr_{}, prev_gain_{}, smooth_gain_{};
};

/* 3. De-Bleed Expander / Gate (float32 ZDF SVF sidechain for high-throughput 64+ ch live operation) */
struct ZdfSvfF {
    float a1 = 0.f, a2 = 0.f, a3 = 0.f;
    float m0 = 1.f, m1 = 0.f, m2 = 0.f;
    float ic1eq = 0.f, ic2eq = 0.f;
    void reset_state() { ic1eq = 0.f; ic2eq = 0.f; }
    inline float tick(float v0) {
        const float v3 = v0 - ic2eq;
        const float v1 = a1 * ic1eq + a2 * v3;
        const float v2 = ic2eq + a2 * ic1eq + a3 * v3;
        ic1eq = 2.0f * v1 - ic1eq;
        ic2eq = 2.0f * v2 - ic2eq;
        return m0 * v0 + m1 * v1 + m2 * v2;
    }
};

class DeBleedGate {
public:
    void prepare(double sample_rate);
    void reset();
    /* Returns worst gain reduction in dB (<= 0) over the block */
    float process(float *x, uint32_t n, float open_thresh_db, float range_db, float hyst_db,
                  float hold_ms, float sc_hpf_hz, float sc_lpf_hz);

private:
    double fs_ = 48000.0;
    ZdfSvfF hpf_, lpf_;
    float c_hpf_ = -1.0f, c_lpf_ = -1.0f;
    float env_ = 0.0f, gain_ = 1.0f;
    float att_a_ = 0.01f, rel_a_ = 0.001f;
    uint32_t hold_left_ = 0u;
    bool open_state_ = false;
};

/* 4. Zero-Latency Split-Band De-Esser */
class SplitBandDeEsser {
public:
    void prepare(double sample_rate);
    void reset();
    /* Writes isolated sibilance signal to sib_out[0..n) when sib_out != nullptr (for Listen Sibilance -> Cue).
       Returns worst sibilance gain reduction in dB (<= 0). */
    float process(float *x, uint32_t n, float freq_hz, float thresh_db, float max_red_db,
                  bool wideband, float *sib_out);

private:
    double fs_ = 48000.0;
    ZdfSvfF xover_;
    float c_freq_ = -1.0f;
    float sib_env_ = 0.0f, full_env_ = 0.0f, gain_ = 1.0f;
    float att_a_ = 0.02f, rel_a_ = 0.001f;
};

} /* namespace daw::dsp */
#endif
