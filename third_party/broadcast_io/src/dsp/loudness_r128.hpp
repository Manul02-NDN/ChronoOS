/*
 * BroadcastDAW v4.3 — Standardized ITU-R BS.1770-4 / EBU R128 Loudness, LRA (EBU Tech 3342),
 * 4x Oversampled True-Peak (dBTP) & Stereo Phase Correlation Meter.
 *
 * Real-time invariants:
 *   - Analytic float64 K-weighting biquad synthesis for arbitrary sample rates (48 kHz, 96 kHz, ...),
 *     reproducing ITU-R BS.1770-4 Tables 1 & 2 to 14 decimal places at 48 kHz.
 *   - Momentary (M, 400 ms) and Short-Term (S, 3.0 s) sliding windows updated every 100 ms.
 *   - Integrated Loudness (I) with exact EBU R128 dual gating (-70.0 LUFS absolute, -10.0 LU relative)
 *     and Loudness Range (LRA, EBU Tech 3342: -70.0 LUFS absolute, -20.0 LU relative, 95th - 10th percentile)
 *     computed over fixed 8,000-bin (0.01 LU) pre-allocated histograms: O(1) memory, 0 heap allocations 24/7.
 *   - 4x Oversampled True-Peak detector (4 phases x 16-tap Kaiser-Sinc FIR, < 0.01 dB error on fs/4 @ 45 deg),
 *     ARM NEON / x86_64 AVX2 accelerated via mirrored 32-float history rings.
 */
#ifndef DAW_DSP_LOUDNESS_R128_HPP
#define DAW_DSP_LOUDNESS_R128_HPP

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace daw::dsp {

enum class LoudnessPreset : uint8_t {
    Stream  = 0, /* -14.0 LUFS / -1.0 dBTP */
    EbuTv   = 1, /* -23.0 LUFS / -1.0 dBTP */
    AtscUs  = 2, /* -24.0 LKFS / -2.0 dBTP */
    Podcast = 3  /* -16.0 LUFS / -1.0 dBTP */
};

void loudness_preset_targets(LoudnessPreset p, float &target_lufs, float &ceiling_dbtp);
const char *loudness_preset_name(LoudnessPreset p);

/* 4-phase x 16-tap Kaiser-Sinc (beta = 7.0) 4x True-Peak polyphase interpolator */
struct alignas(32) PolyphaseTpTable {
    static constexpr uint32_t kPhases = 4u;
    static constexpr uint32_t kTaps = 16u;
    static constexpr uint32_t kCenterTap = 7u; /* Phase 0 unit impulse at tap 7 */
    float h[kPhases][kTaps];
};

const PolyphaseTpTable &true_peak_4x_table();

class TruePeakDetector4x {
public:
    void reset();
    /* Returns linear 4x oversampled peak amplitude (>= 0) around x[n - 7] */
    float process_sample(float x);
    /* Returns maximum linear 4x oversampled peak amplitude over x[0..n) */
    float process_block(const float *x, uint32_t n);

private:
    /* Mirrored 2 x 16 ring so &hist_[pos_ + 1] is always a contiguous 16-float vector [x[n], ..., x[n-15]] */
    alignas(32) float hist_[32] = {};
    uint32_t pos_ = 15u;
};

struct LoudnessSnapshot {
    float momentary_lufs = -120.0f;
    float short_term_lufs = -120.0f;
    float integrated_lufs = -120.0f;
    float lra_lu = 0.0f;
    float true_peak_dbtp = -120.0f;
    float max_true_peak_dbtp = -120.0f;
    float corr_lr = 0.0f;
    uint64_t gated_blocks = 0u;
};

class LoudnessMeterR128 {
public:
    static constexpr uint32_t kHistBins = 8000u;   /* [-70.00, +10.00) LUFS @ 0.01 LU step */
    static constexpr uint32_t kHistoryPoints = 300u; /* 5 minutes @ 1 Hz */

    LoudnessMeterR128();
    void prepare(double sample_rate);
    void reset();
    void process_stereo(const float *l, const float *r, uint32_t n, uint32_t reset_gen);

    LoudnessSnapshot snapshot() const;
    /* Copies up to kHistoryPoints chronological 1-second Short-Term LUFS values into dst; returns valid count */
    uint32_t copy_history(float *dst, uint32_t max_pts) const;

private:
    struct Biquad64 {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;
        void reset_state() { z1 = 0.0; z2 = 0.0; }
        inline double tick(double x) {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    void step_100ms(double mean_energy_100ms);

    double fs_ = 48000.0;
    uint32_t hop_100ms_ = 4800u;
    uint32_t hop_acc_cnt_ = 0u;
    double hop_energy_acc_ = 0.0;
    uint32_t last_reset_gen_ = 0u;

    Biquad64 kw_s1_l_, kw_s2_l_, kw_s1_r_, kw_s2_r_;
    TruePeakDetector4x tp_l_, tp_r_;
    float tp_decay_lin_ = 0.0f;
    float tp_max_lin_ = 0.0f;

    /* Stereo phase correlation EMA (~300 ms time constant) */
    double corr_a_ = 0.0001;
    double corr_ll_ = 0.0, corr_rr_ = 0.0, corr_lr_ = 0.0;

    /* 30 x 100 ms sub-blocks (4 = 400 ms Momentary, 30 = 3.0 s Short-Term) */
    std::array<double, 30> sub_100ms_{};
    uint32_t sub_w_ = 0u;
    uint64_t sub_total_ = 0u;

    /* O(1) fixed-memory Integrated Loudness dual-gate histogram (0.01 LU bins, pre-allocated in ctor) */
    std::vector<uint64_t> hist_i_cnt_;
    std::vector<double> hist_i_sum_;
    double i_abs_sum_ = 0.0;
    uint64_t i_abs_cnt_ = 0u;
    uint32_t i_max_bin_ = 0u;

    /* O(1) fixed-memory LRA (EBU Tech 3342) 3.0 s Short-Term histogram (0.01 LU bins, pre-allocated in ctor) */
    std::vector<uint64_t> hist_lra_cnt_;
    double lra_abs_sum_ = 0.0;
    uint64_t lra_abs_cnt_ = 0u;
    uint32_t lra_max_bin_ = 0u;

    /* 5-minute (300 x 1.0 s) Short-Term loudness history ring */
    uint32_t sec_tick_ = 0u;
    std::array<std::atomic<float>, kHistoryPoints> history_s_{};
    std::atomic<uint64_t> history_total_{0u};

    /* Lock-free published telemetry */
    std::atomic<float> pub_m_{-120.0f};
    std::atomic<float> pub_s_{-120.0f};
    std::atomic<float> pub_i_{-120.0f};
    std::atomic<float> pub_lra_{0.0f};
    std::atomic<float> pub_tp_{-120.0f};
    std::atomic<float> pub_tp_max_{-120.0f};
    std::atomic<float> pub_corr_{0.0f};
    std::atomic<uint64_t> pub_gated_cnt_{0u};
};

} /* namespace daw::dsp */
#endif
