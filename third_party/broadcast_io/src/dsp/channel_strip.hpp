/*
 * BroadcastDAW 4.2 Live-Broadcast Channel Strip:
 *   Auto-Gain Set (3s) -> Trim (-60..+36 dB) -> Polarity (Ø) -> Alignment Delay (0..500 ms, sample-accurate, 0 RT alloc)
 *   -> Adaptive 50/60 Hz De-Hum -> Bark-Band Speech Denoiser (<= 2.0 ms) -> De-Bleed Expander / Gate
 *   -> 8-Band ZDF Parametric / Dynamic EQ + Pre/Post RTA + Feedback Ring Finder
 *   -> Speech Target Rider (AGC + Freeze Gate) -> Zero-Latency Split-Band De-Esser (+ Listen Sibilance -> Cue)
 *   -> Fast VCA / Smooth Opto Compressor (Parallel Dry/Wet) -> Zero-Latency Peak Limiter
 *   -> Automixer Group (A..D) / Smart Ducking (DUCK 1..4) -> Fader -> Constant-Power Pan.
 *
 * Strictly RT-safe: 0 heap allocations in the audio thread, 0 mutex locks, 0 DSP cycles spent on bypassed processors,
 * and 100% 24-bit Int32LSB bit-transparent `Unity Direct` (`max_err == 0`) when `unity()` holds.
 */
#ifndef DAW_CHANNEL_STRIP_HPP
#define DAW_CHANNEL_STRIP_HPP

#include "automix_duck.hpp"
#include "broadcast_eq.hpp"
#include "dynamics.hpp"
#include "speech_clean.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace daw::dsp {

enum class ChannelPreset : uint8_t {
    Unity = 0,
    HostMic = 1,
    GuestHeadset = 2,
    LeadVocal = 3,
    CrowdAmbience = 4,
    PlaybackMusic = 5
};

const char *preset_name(ChannelPreset p);

/* Value-copyable snapshot for 1-Click Copy / Paste Channel DSP */
struct ChannelDspSnapshot {
    bool valid = false;
    float trim_db = 0.0f;
    bool phase = false;
    float align_delay_ms = 0.0f;

    bool gate_on = false;
    float gate_thresh_db = -50.0f;
    float gate_range_db = -80.0f;
    float gate_hyst_db = 4.0f;
    float gate_hold_ms = 40.0f;
    float gate_sc_hpf_hz = 100.0f;
    float gate_sc_lpf_hz = 8000.0f;

    bool dehum_on = false;
    bool dehum_60hz = false;
    uint32_t dehum_harmonics = 6u;
    bool denoise_on = false;
    float denoise_db = 12.0f;
    bool deess_on = false;
    bool deess_wideband = false;
    float deess_freq_hz = 6500.0f;
    float deess_thresh_db = -24.0f;
    float deess_amount_db = 10.0f;

    bool eq_on = false;
    float eq_low_db = 0.0f, eq_mid_db = 0.0f, eq_mid_hz = 1000.0f, eq_high_db = 0.0f;
    uint8_t eq_phase_mode = 0u, eq_saturation = 0u;
    bool eq_auto_notch = false;
    struct BandSnap {
        bool on = true;
        uint8_t type = 0u, slope = 1u;
        float freq_hz = 1000.0f, gain_db = 0.0f, q = 1.0f;
        bool dyn_on = false, dyn_auto = false;
        float dyn_range_db = 0.0f, dyn_thresh_db = -24.0f, dyn_attack_ms = 10.0f, dyn_release_ms = 200.0f;
    };
    std::array<BandSnap, kEqBands> bands{};

    bool rider_on = false;
    float rider_target_db = -18.0f, rider_range_db = 12.0f, rider_freeze_db = -45.0f;

    bool comp_on = false;
    uint8_t comp_mode = 0u, comp_sc_hpf = 0u;
    float comp_thresh_db = -18.0f, comp_ratio = 4.0f, comp_knee_db = 4.0f;
    float comp_attack_ms = 5.0f, comp_release_ms = 120.0f, comp_makeup_db = 0.0f, comp_wet_pct = 100.0f;

    bool lim_on = false;
    float lim_ceiling_db = -1.0f;

    uint8_t amx_group = 0u;
    float amx_weight_db = 0.0f;
    uint8_t duck_role = 0u, duck_bus = 0u;
    uint8_t preset_id = 0u;
};

struct StripParams {
    /* Core 4.0/4.1 parameters (100% source-compatible) */
    std::atomic<float> trim_db{0.0f};      /* -60..+36 dB */
    std::atomic<bool>  phase{false};
    std::atomic<bool>  gate_on{false};
    std::atomic<float> gate_thresh_db{-50.0f};
    std::atomic<bool>  eq_on{false};
    std::atomic<float> eq_low_db{0.0f};    /* folded into Band 0 (100 Hz LowShelf) */
    std::atomic<float> eq_mid_db{0.0f};    /* folded into Band 3 (Mid Bell) */
    std::atomic<float> eq_mid_hz{1000.0f}; /* 100..10000 */
    std::atomic<float> eq_high_db{0.0f};   /* folded into Band 7 (8 kHz HighShelf) */
    std::atomic<bool>  comp_on{false};
    std::atomic<float> comp_thresh_db{-18.0f};
    std::atomic<float> comp_ratio{4.0f};   /* 1..20 */
    std::atomic<float> comp_makeup_db{0.0f};
    std::atomic<bool>  lim_on{false};
    std::atomic<float> lim_ceiling_db{-1.0f};
    std::atomic<float> fader_db{0.0f};     /* -120 (off) .. +12 */
    std::atomic<float> pan{0.0f};          /* -1..+1 */
    std::atomic<bool>  mute{false};
    std::atomic<bool>  solo{false};

    /* v4.2 Input Stage & Sample-Accurate Alignment Delay */
    std::atomic<bool>  auto_gain_arm{false};  /* 3-second soundcheck assistant (-18 dBFS RMS / -6 dBFS Peak) */
    std::atomic<float> align_delay_ms{0.0f};  /* 0.0 .. 500.0 ms */

    /* v4.2 8-Band ZDF Parametric / Dynamic EQ + Feedback Ring Finder */
    BroadcastEqParams eq8;

    /* v4.2 Live Speech Hygiene (De-Hum, Bark Denoiser, De-Bleed Gate, Split-Band De-Esser) */
    SpeechCleanParams clean;

    /* v4.2 Extended VCA / Opto Dynamics */
    std::atomic<uint8_t> comp_mode{static_cast<uint8_t>(CompMode::FastVca)};
    std::atomic<uint8_t> comp_sc_hpf{static_cast<uint8_t>(CompScHpf::Off)};
    std::atomic<float>   comp_knee_db{4.0f};
    std::atomic<float>   comp_attack_ms{5.0f};
    std::atomic<float>   comp_release_ms{120.0f};
    std::atomic<float>   comp_wet_pct{100.0f};

    /* v4.2 Live Broadcast Automation (Speech Target Rider, Automixer Group, Smart Ducking) */
    SpeechRiderParams    rider;
    std::atomic<uint8_t> amx_group{0u};       /* 0 = Off, 1..4 = AMX A..D */
    std::atomic<float>   amx_weight_db{0.0f}; /* -12 .. +12 dB speaker priority */
    std::atomic<uint8_t> duck_role{0u};       /* DuckRole: 0 = Off, 1 = Key, 2 = Target */
    std::atomic<uint8_t> duck_bus{0u};        /* 0..3 -> DUCK 1..4 */
    std::atomic<uint8_t> preset_id{0u};

    bool unity() const {
        return trim_db.load(std::memory_order_relaxed) == 0.0f &&
               !phase.load(std::memory_order_relaxed) &&
               !auto_gain_arm.load(std::memory_order_relaxed) &&
               align_delay_ms.load(std::memory_order_relaxed) <= 0.0f &&
               !gate_on.load(std::memory_order_relaxed) &&
               !eq_on.load(std::memory_order_relaxed) &&
               !comp_on.load(std::memory_order_relaxed) &&
               !lim_on.load(std::memory_order_relaxed) &&
               !clean.dehum_on.load(std::memory_order_relaxed) &&
               !clean.denoise_on.load(std::memory_order_relaxed) &&
               !clean.deess_on.load(std::memory_order_relaxed) &&
               !rider.on.load(std::memory_order_relaxed) &&
               amx_group.load(std::memory_order_relaxed) == 0u &&
               duck_role.load(std::memory_order_relaxed) == 0u &&
               fader_db.load(std::memory_order_relaxed) == 0.0f &&
               !mute.load(std::memory_order_relaxed);
    }

    void reset();
    void apply_preset(ChannelPreset pr);
    ChannelDspSnapshot snapshot() const;
    void apply_snapshot(const ChannelDspSnapshot &s);
};

class ChannelStrip {
public:
    void prepare(double sample_rate, float *ext_delay_buf = nullptr, uint32_t ext_delay_cap = 0u);
    void reset_state();

    void process(StripParams &p, float *x, uint32_t n, float &pan_l, float &pan_r);
    /* Pre-fader broadcast DSP chain; if sib_cue_out != nullptr and deess_listen is active, writes sibilance tap
       and sets sib_written = true. */
    void process_pre(StripParams &p, float *x, uint32_t n, float *sib_cue_out = nullptr, bool *sib_written = nullptr);
    void apply_fader(float *x, uint32_t n, float target);

    float fader_gain() const { return fader_g_; }
    bool gains_at_unity() const { return trim_g_ == 1.0f && fader_g_ == 1.0f && prev_delay_samp_ == 0u; }

    /* Telemetry & gain-reduction meters (dB) */
    float gate_gr_db() const { return gate_gr_db_.load(std::memory_order_relaxed); }
    float comp_gr_db() const { return comp_gr_db_.load(std::memory_order_relaxed); }
    float lim_gr_db() const { return lim_gr_db_.load(std::memory_order_relaxed); }
    float deess_gr_db() const { return deess_gr_db_.load(std::memory_order_relaxed); }
    float rider_gain_db() const { return rider_.gain_db(); }
    float auto_gain_progress() const { return ag_progress_.load(std::memory_order_relaxed); }

    BroadcastEq &eq() { return eq_; }
    const BroadcastEq &eq() const { return eq_; }
    AdaptiveDeHum &dehum() { return dehum_; }
    const AdaptiveDeHum &dehum() const { return dehum_; }
    BarkSpeechDenoiser &denoiser() { return denoiser_; }
    const BarkSpeechDenoiser &denoiser() const { return denoiser_; }

private:
    double fs_ = 48000.0;
    float trim_g_ = 1.0f, fader_g_ = 1.0f, smooth_a_ = 0.01f;

    /* 3-second Auto-Gain Set state */
    bool ag_was_armed_ = false;
    uint64_t ag_samples_ = 0u, ag_active_samples_ = 0u;
    double ag_sum_sq_ = 0.0, ag_active_sq_ = 0.0;
    float ag_peak_ = 0.0f;
    std::atomic<float> ag_progress_{0.0f};

    /* Sample-accurate Alignment Delay (backed by Engine's pre-allocated non-RT pool) */
    float *delay_buf_ = nullptr;
    uint32_t delay_cap_ = 0u, delay_w_ = 0u, prev_delay_samp_ = 0u;

    /* v4.2 DSP processors */
    AdaptiveDeHum dehum_;
    BarkSpeechDenoiser denoiser_;
    DeBleedGate gate_;
    BroadcastEq eq_;
    SpeechTargetRider rider_;
    SplitBandDeEsser deesser_;
    VcaOptoCompressor comp_;
    PeakLimiter lim_;

    bool denoise_was_on_ = false;
    std::atomic<float> gate_gr_db_{0.0f}, comp_gr_db_{0.0f}, lim_gr_db_{0.0f}, deess_gr_db_{0.0f};
};

/* Constant-power pan law (-3.01 dB center) */
void pan_gains(float pan, float &l, float &r);

} /* namespace daw::dsp */
#endif
