/*
 * BroadcastDAW 4.2 Clean-Room 8-Band Parametric / Dynamic EQ + Pre/Post RTA + 1-Click Feedback Ring Finder.
 *
 *   - Trapezoidal ZDF SVF core with float64 coefficient design (zero -66 dB low-frequency quantization shelf,
 *     unconditionally stable modulation, 0 samples algorithmic latency).
 *   - Filter shapes:
 *       Bell        Q_eff = Q / sqrt(2), symmetric gain-independent half-dB bandwidth
 *       LowShelf    Q_eff = 0.709 * Q^0.468, gain-independent resonance
 *       HighShelf   Q_eff = 0.709 * Q^0.468, gain-independent resonance
 *       FlatTilt    0.2 * G dB/oct linear spectral tilt across 20 Hz..20 kHz (5-pole staggered ZDF tilt network)
 *       Notch       deep surgical zero at f0 (Q_eff = Q / sqrt(2))
 *       AllPass     2nd-order phase rotator (|H| == 1)
 *       LowCut      12 / 24 / 48 dB/oct Butterworth + 10th-order Cauer/Elliptic Brickwall (-95 dB stopband, 5 ZDF stages)
 *       HighCut     12 / 24 / 48 dB/oct Butterworth + 10th-order Cauer/Elliptic Brickwall (-95 dB stopband, 5 ZDF stages)
 *   - Phase modes: Zero-Latency ZDF and Analog Phase (Nyquist-matched phase/magnitude up to 18 kHz on Bell boost and
 *     High-Shelf cut without >20 kHz overshoot; preserves pure Zero-Latency ZDF on Bell cut and High-Shelf boost).
 *   - Per-band Dynamic EQ: +-30 dB range, proportional soft knee, Attack 1.5..50 ms, Release 50..800 ms, Manual or
 *     Auto threshold (tracks slow program envelope above a -52 dBFS silence floor).
 *   - Stage saturation: Clean, Subtle (odd Pade soft-clip near 0 dBFS), Warm (2nd harmonic -28 dBc with +6 dB <300 Hz
 *     emphasis + ZDF DC blocker).
 *   - Pre/Post 64-band log RTA + 1-Click Feedback Ring Finder (narrowband PMR + persistence detector, <0.2% frequency
 *     accuracy, up to 4 surgical Q=18 ZDF notches via Kill Feedback or Auto-Notch Guard).
 */
#ifndef DAW_BROADCAST_EQ_HPP
#define DAW_BROADCAST_EQ_HPP

#include <array>
#include <atomic>
#include <cstdint>

namespace daw::dsp {

constexpr uint32_t kEqBands = 8u;
constexpr uint32_t kFbNotches = 4u;
constexpr uint32_t kRtaBins = 64u;

enum class EqBandType : uint8_t {
    Bell = 0,
    LowShelf = 1,
    HighShelf = 2,
    FlatTilt = 3,
    Notch = 4,
    AllPass = 5,
    LowCut = 6,
    HighCut = 7
};

enum class EqSlope : uint8_t {
    Db12 = 0,
    Db24 = 1,
    Db48 = 2,
    Brickwall10 = 3 /* 10th-order Elliptic (5 ZDF SVF stages, <= -90 dB stopband, 0 latency) */
};

enum class EqPhaseMode : uint8_t {
    ZeroLatency = 0,
    AnalogPhase = 1
};

enum class EqSaturation : uint8_t {
    Clean = 0,
    Subtle = 1,
    Warm = 2
};

struct EqBandParams {
    std::atomic<bool>    on{true};
    std::atomic<uint8_t> type{static_cast<uint8_t>(EqBandType::Bell)};
    std::atomic<uint8_t> slope{static_cast<uint8_t>(EqSlope::Db24)};
    std::atomic<float>   freq_hz{1000.0f};   /* 20 .. 20000 */
    std::atomic<float>   gain_db{0.0f};      /* -30 .. +30 */
    std::atomic<float>   q{1.0f};            /* 0.1 .. 24.0 */
    /* Dynamic EQ */
    std::atomic<bool>    dyn_on{false};
    std::atomic<bool>    dyn_auto{false};
    std::atomic<float>   dyn_range_db{0.0f}; /* -30 .. +30 */
    std::atomic<float>   dyn_thresh_db{-24.0f};
    std::atomic<float>   dyn_attack_ms{10.0f};  /* 1.5 .. 50 */
    std::atomic<float>   dyn_release_ms{200.0f};/* 50 .. 800 */
};

struct FeedbackNotchSlot {
    std::atomic<bool>  active{false};
    std::atomic<float> freq_hz{1000.0f};
    std::atomic<float> gain_db{-30.0f};
    std::atomic<float> q{18.0f};
};

struct BroadcastEqParams {
    std::array<EqBandParams, kEqBands> bands;
    std::array<FeedbackNotchSlot, kFbNotches> fb_notches;
    std::atomic<uint8_t> phase_mode{static_cast<uint8_t>(EqPhaseMode::ZeroLatency)};
    std::atomic<uint8_t> saturation{static_cast<uint8_t>(EqSaturation::Clean)};
    std::atomic<bool>    rta_on{false};
    std::atomic<bool>    auto_notch{false};

    BroadcastEqParams() { reset(); }
    void reset();
    bool is_flat_bypass() const;
};

/* Single float64 trapezoidal ZDF SVF section: y = m0*v0 + m1*v1 + m2*v2 */
struct ZdfSvf {
    double a1 = 0.0, a2 = 0.0, a3 = 0.0;
    double m0 = 1.0, m1 = 0.0, m2 = 0.0;
    double ic1eq = 0.0, ic2eq = 0.0;

    void reset_state() { ic1eq = 0.0; ic2eq = 0.0; }
    void set_identity() { a1 = a2 = a3 = 0.0; m0 = 1.0; m1 = m2 = 0.0; }

    inline double tick(double v0) {
        const double v3 = v0 - ic2eq;
        const double v1 = a1 * ic1eq + a2 * v3;
        const double v2 = ic2eq + a2 * ic1eq + a3 * v3;
        ic1eq = 2.0 * v1 - ic1eq;
        ic2eq = 2.0 * v2 - ic2eq;
        return m0 * v0 + m1 * v1 + m2 * v2;
    }
    /* Bandpass tap k*v1 (for Dynamic EQ band-selective sidechain) */
    inline double tick_with_bp(double v0, double k_bp, double &bp_out) {
        const double v3 = v0 - ic2eq;
        const double v1 = a1 * ic1eq + a2 * v3;
        const double v2 = ic2eq + a2 * ic1eq + a3 * v3;
        ic1eq = 2.0 * v1 - ic1eq;
        ic2eq = 2.0 * v2 - ic2eq;
        bp_out = k_bp * v1;
        return m0 * v0 + m1 * v1 + m2 * v2;
    }
};

/* 1024-point Pre/Post RTA & Feedback Ring Finder (pre-allocated, 0 RT heap allocations) */
class RtaFeedbackAnalyzer {
public:
    static constexpr uint32_t kFftSize = 1024u;
    static constexpr uint32_t kBins = kFftSize / 2u + 1u;

    void prepare(double sample_rate);
    void reset();

    /* Push pre-EQ and post-EQ blocks from RT thread (no allocations; runs 1024-pt real FFT every 512 samples) */
    void push(const float *pre, const float *post, uint32_t n, bool auto_notch_on, BroadcastEqParams &params);

    /* 1-Click Kill Feedback: notches the currently detected feedback ring (or highest RTA peak / next slot) */
    float kill_feedback(BroadcastEqParams &params);

    float detected_ring_hz() const { return ring_hz_.load(std::memory_order_relaxed); }
    float detected_ring_prominence_db() const { return ring_prom_db_.load(std::memory_order_relaxed); }
    bool  ring_active() const { return ring_active_.load(std::memory_order_relaxed); }

    void read_rta(float pre_db[kRtaBins], float post_db[kRtaBins]) const;

private:
    void analyze_frame(bool auto_notch_on, BroadcastEqParams &params);
    void place_notch(BroadcastEqParams &params, float hz);

    double fs_ = 48000.0;
    uint32_t write_pos_ = 0u, hop_acc_ = 0u, next_slot_ = 0u;
    int cand_bin_ = -1;
    uint32_t cand_hold_ = 0u;
    std::array<float, kFftSize> ring_pre_{}, ring_post_{}, win_{};
    std::array<float, kFftSize> fft_re_{}, fft_im_{};
    std::array<float, kBins> mag_pre_db_{}, mag_post_db_{};
    std::array<std::atomic<float>, kRtaBins> rta_pre_{}, rta_post_{};
    std::atomic<float> ring_hz_{0.0f}, ring_prom_db_{0.0f};
    std::atomic<bool>  ring_active_{false};
};

class BroadcastEq {
public:
    void prepare(double sample_rate);
    void reset_state();

    /* Process mono buffer x[0..n) in place. Legacy 3-band offsets (low 100 Hz, mid, high 8 kHz) are folded cleanly
       into bands 0, 3, 7 so existing StripParams automation remains 100% compatible. */
    void process(BroadcastEqParams &p, float *x, uint32_t n,
                 float legacy_low_db = 0.0f, float legacy_mid_db = 0.0f, float legacy_mid_hz = 1000.0f, float legacy_high_db = 0.0f);

    /* Analytical magnitude response (dB) of the current 8-band + feedback-notch EQ at frequency `hz` (for UI curve & tests) */
    static double magnitude_db_at(const BroadcastEqParams &p, double sample_rate, double hz,
                                  float legacy_low_db = 0.0f, float legacy_mid_db = 0.0f, float legacy_mid_hz = 1000.0f, float legacy_high_db = 0.0f);
    static double phase_deg_at(const BroadcastEqParams &p, double sample_rate, double hz);

    float band_dyn_gain_db(uint32_t b) const { return b < kEqBands ? dyn_mod_db_[b].load(std::memory_order_relaxed) : 0.0f; }
    RtaFeedbackAnalyzer &rta() { return rta_; }
    const RtaFeedbackAnalyzer &rta() const { return rta_; }

private:
    struct BandRuntime {
        /* Up to 5 cascaded ZDF SVF sections (used by 10th-order Brickwall and 5-pole FlatTilt; 1 for Bell/Shelf/Notch) */
        std::array<ZdfSvf, 5> sec;
        ZdfSvf sc_bp; /* band-selective sidechain filter for Dynamic EQ */
        uint32_t nsec = 0u;
        double sc_k = 1.0;
        float fast_env = 0.0f, slow_env = 0.0f, cur_dyn_db = 0.0f;
        /* cached parameters to avoid recomputing float64 trig when static */
        uint8_t c_type = 255u, c_slope = 255u, c_phase = 255u;
        float c_freq = -1.0f, c_gain = -999.0f, c_q = -1.0f;
    };

    void design_band(BandRuntime &rt, EqBandType type, EqSlope slope, EqPhaseMode phase_mode,
                     double freq_hz, double total_gain_db, double user_q) const;

    double fs_ = 48000.0;
    std::array<BandRuntime, kEqBands> bands_;
    std::array<ZdfSvf, kFbNotches> notch_sec_;
    std::array<float, kFbNotches> notch_cf_{ -1.f, -1.f, -1.f, -1.f };
    std::array<float, kFbNotches> notch_cg_{ 0.f, 0.f, 0.f, 0.f };
    std::array<float, kFbNotches> notch_cq_{ 0.f, 0.f, 0.f, 0.f };
    std::array<std::atomic<float>, kEqBands> dyn_mod_db_{};
    /* Warm saturation state (<300 Hz pre/de-emphasis + 10 Hz DC blocker) */
    ZdfSvf warm_pre_, warm_post_;
    double dc_x1_ = 0.0, dc_y1_ = 0.0;
    std::array<float, 4096> rta_pre_buf_{};
    RtaFeedbackAnalyzer rta_;
};

} /* namespace daw::dsp */
#endif
