#include "channel_strip.hpp"

#include "core/daw_core.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace daw::dsp {

namespace {
constexpr double kPi = 3.14159265358979323846;
float coef(double fs, double ms) { return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, fs * ms * 0.001))); }
} /* namespace */

const char *preset_name(ChannelPreset p) {
    switch (p) {
    case ChannelPreset::Unity:         return "Unity";
    case ChannelPreset::HostMic:       return "Host Mic";
    case ChannelPreset::GuestHeadset:  return "Guest Headset";
    case ChannelPreset::LeadVocal:     return "Lead Vocal";
    case ChannelPreset::CrowdAmbience: return "Crowd Ambience";
    case ChannelPreset::PlaybackMusic: return "Playback Music";
    default:                           return "Unity";
    }
}

void StripParams::reset() {
    trim_db = 0.0f;
    phase = false;
    auto_gain_arm = false;
    align_delay_ms = 0.0f;

    gate_on = false;
    gate_thresh_db = -50.0f;
    clean.reset();

    eq_on = false;
    eq_low_db = 0.0f;
    eq_mid_db = 0.0f;
    eq_mid_hz = 1000.0f;
    eq_high_db = 0.0f;
    eq8.reset();

    rider.reset();

    comp_on = false;
    comp_mode = static_cast<uint8_t>(CompMode::FastVca);
    comp_sc_hpf = static_cast<uint8_t>(CompScHpf::Off);
    comp_thresh_db = -18.0f;
    comp_ratio = 4.0f;
    comp_knee_db = 4.0f;
    comp_attack_ms = 5.0f;
    comp_release_ms = 120.0f;
    comp_makeup_db = 0.0f;
    comp_wet_pct = 100.0f;

    lim_on = false;
    lim_ceiling_db = -1.0f;

    amx_group = 0u;
    amx_weight_db = 0.0f;
    duck_role = 0u;
    duck_bus = 0u;
    preset_id = static_cast<uint8_t>(ChannelPreset::Unity);

    fader_db = 0.0f;
    pan = 0.0f;
    mute = false;
    solo = false;
}

void StripParams::apply_preset(ChannelPreset pr) {
    /* Preserve channel routing-level fader/pan/mute/solo while configuring the full channel DSP rack */
    const float keep_fader = fader_db.load(std::memory_order_relaxed);
    const float keep_pan = pan.load(std::memory_order_relaxed);
    const bool keep_mute = mute.load(std::memory_order_relaxed);
    const bool keep_solo = solo.load(std::memory_order_relaxed);
    reset();
    fader_db = keep_fader;
    pan = keep_pan;
    mute = keep_mute;
    solo = keep_solo;
    preset_id = static_cast<uint8_t>(pr);

    switch (pr) {
    case ChannelPreset::Unity:
        break;

    case ChannelPreset::HostMic:
        eq_on = true;
        eq8.bands[0].type = static_cast<uint8_t>(EqBandType::LowCut);
        eq8.bands[0].slope = static_cast<uint8_t>(EqSlope::Db24);
        eq8.bands[0].freq_hz = 85.0f;
        eq8.bands[2].freq_hz = 220.0f;
        eq8.bands[2].gain_db = -2.5f;
        eq8.bands[2].q = 1.4f;
        eq8.bands[5].freq_hz = 4200.0f;
        eq8.bands[5].gain_db = 2.5f;
        eq8.bands[5].q = 1.2f;
        eq8.bands[7].freq_hz = 10000.0f;
        eq8.bands[7].gain_db = 1.5f;
        clean.dehum_on = true;
        clean.denoise_on = true;
        clean.denoise_db = 10.0f;
        gate_on = true;
        gate_thresh_db = -48.0f;
        clean.gate_range_db = -18.0f;
        clean.deess_on = true;
        clean.deess_freq_hz = 6500.0f;
        clean.deess_thresh_db = -24.0f;
        clean.deess_amount_db = 9.0f;
        rider.on = true;
        rider.target_db = -18.0f;
        rider.range_db = 10.0f;
        comp_on = true;
        comp_mode = static_cast<uint8_t>(CompMode::SmoothOpto);
        comp_sc_hpf = static_cast<uint8_t>(CompScHpf::Hz80);
        comp_thresh_db = -20.0f;
        comp_ratio = 3.0f;
        comp_knee_db = 6.0f;
        comp_attack_ms = 8.0f;
        comp_release_ms = 160.0f;
        comp_makeup_db = 2.5f;
        lim_on = true;
        lim_ceiling_db = -1.0f;
        amx_group = 1u; /* AMX A */
        amx_weight_db = 3.0f;
        duck_role = static_cast<uint8_t>(DuckRole::Key);
        duck_bus = 0u;  /* DUCK 1 */
        break;

    case ChannelPreset::GuestHeadset:
        eq_on = true;
        eq8.bands[0].type = static_cast<uint8_t>(EqBandType::LowCut);
        eq8.bands[0].slope = static_cast<uint8_t>(EqSlope::Db24);
        eq8.bands[0].freq_hz = 110.0f;
        eq8.bands[2].freq_hz = 320.0f;
        eq8.bands[2].gain_db = -3.0f;
        eq8.bands[2].q = 1.5f;
        eq8.bands[4].freq_hz = 3200.0f;
        eq8.bands[4].gain_db = 2.0f;
        eq8.bands[4].q = 1.2f;
        clean.dehum_on = true;
        clean.denoise_on = true;
        clean.denoise_db = 12.0f;
        gate_on = true;
        gate_thresh_db = -45.0f;
        clean.gate_range_db = -22.0f;
        clean.deess_on = true;
        clean.deess_freq_hz = 6200.0f;
        clean.deess_thresh_db = -24.0f;
        clean.deess_amount_db = 10.0f;
        rider.on = true;
        rider.target_db = -18.0f;
        rider.range_db = 12.0f;
        comp_on = true;
        comp_mode = static_cast<uint8_t>(CompMode::SmoothOpto);
        comp_sc_hpf = static_cast<uint8_t>(CompScHpf::Hz80);
        comp_thresh_db = -20.0f;
        comp_ratio = 3.5f;
        comp_knee_db = 6.0f;
        comp_makeup_db = 3.0f;
        lim_on = true;
        lim_ceiling_db = -1.0f;
        amx_group = 1u; /* AMX A */
        amx_weight_db = 0.0f;
        duck_role = static_cast<uint8_t>(DuckRole::Key);
        duck_bus = 0u;
        break;

    case ChannelPreset::LeadVocal:
        eq_on = true;
        eq8.saturation = static_cast<uint8_t>(EqSaturation::Warm);
        eq8.bands[0].type = static_cast<uint8_t>(EqBandType::LowCut);
        eq8.bands[0].slope = static_cast<uint8_t>(EqSlope::Db24);
        eq8.bands[0].freq_hz = 95.0f;
        eq8.bands[2].freq_hz = 250.0f;
        eq8.bands[2].gain_db = -2.0f;
        eq8.bands[2].q = 1.4f;
        eq8.bands[2].dyn_on = true;
        eq8.bands[2].dyn_range_db = -4.0f;
        eq8.bands[2].dyn_thresh_db = -22.0f;
        eq8.bands[5].freq_hz = 3800.0f;
        eq8.bands[5].gain_db = 2.0f;
        eq8.bands[7].freq_hz = 11000.0f;
        eq8.bands[7].gain_db = 2.5f;
        clean.deess_on = true;
        clean.deess_freq_hz = 6800.0f;
        clean.deess_thresh_db = -22.0f;
        clean.deess_amount_db = 8.0f;
        comp_on = true;
        comp_mode = static_cast<uint8_t>(CompMode::SmoothOpto);
        comp_sc_hpf = static_cast<uint8_t>(CompScHpf::Hz80);
        comp_thresh_db = -18.0f;
        comp_ratio = 4.0f;
        comp_knee_db = 6.0f;
        comp_attack_ms = 6.0f;
        comp_release_ms = 140.0f;
        comp_makeup_db = 3.5f;
        comp_wet_pct = 85.0f;
        lim_on = true;
        lim_ceiling_db = -1.0f;
        break;

    case ChannelPreset::CrowdAmbience:
        eq_on = true;
        eq8.bands[0].type = static_cast<uint8_t>(EqBandType::LowCut);
        eq8.bands[0].slope = static_cast<uint8_t>(EqSlope::Db24);
        eq8.bands[0].freq_hz = 130.0f;
        eq8.bands[4].freq_hz = 2500.0f;
        eq8.bands[4].gain_db = -2.5f;
        eq8.bands[4].q = 1.0f;
        eq8.bands[7].type = static_cast<uint8_t>(EqBandType::HighCut);
        eq8.bands[7].slope = static_cast<uint8_t>(EqSlope::Db12);
        eq8.bands[7].freq_hz = 14000.0f;
        comp_on = true;
        comp_mode = static_cast<uint8_t>(CompMode::FastVca);
        comp_sc_hpf = static_cast<uint8_t>(CompScHpf::Hz150);
        comp_thresh_db = -16.0f;
        comp_ratio = 4.0f;
        comp_attack_ms = 4.0f;
        comp_release_ms = 220.0f;
        comp_makeup_db = 1.0f;
        duck_role = static_cast<uint8_t>(DuckRole::Target);
        duck_bus = 0u; /* Ducked by Host/Guests on DUCK 1 */
        break;

    case ChannelPreset::PlaybackMusic:
        eq_on = true;
        eq8.phase_mode = static_cast<uint8_t>(EqPhaseMode::AnalogPhase);
        eq8.saturation = static_cast<uint8_t>(EqSaturation::Subtle);
        eq8.bands[0].freq_hz = 80.0f;
        eq8.bands[0].gain_db = 1.5f;
        eq8.bands[3].freq_hz = 1800.0f;
        eq8.bands[3].gain_db = -1.5f;
        eq8.bands[3].q = 0.9f;
        eq8.bands[7].freq_hz = 10000.0f;
        eq8.bands[7].gain_db = 1.5f;
        comp_on = true;
        comp_mode = static_cast<uint8_t>(CompMode::FastVca);
        comp_sc_hpf = static_cast<uint8_t>(CompScHpf::Hz80);
        comp_thresh_db = -14.0f;
        comp_ratio = 2.0f;
        comp_knee_db = 6.0f;
        comp_attack_ms = 15.0f;
        comp_release_ms = 180.0f;
        comp_makeup_db = 1.0f;
        comp_wet_pct = 75.0f;
        duck_role = static_cast<uint8_t>(DuckRole::Target);
        duck_bus = 1u; /* DUCK 2 */
        break;
    }
}

ChannelDspSnapshot StripParams::snapshot() const {
    ChannelDspSnapshot s;
    s.valid = true;
    s.trim_db = trim_db.load(std::memory_order_relaxed);
    s.phase = phase.load(std::memory_order_relaxed);
    s.align_delay_ms = align_delay_ms.load(std::memory_order_relaxed);

    s.gate_on = gate_on.load(std::memory_order_relaxed);
    s.gate_thresh_db = gate_thresh_db.load(std::memory_order_relaxed);
    s.gate_range_db = clean.gate_range_db.load(std::memory_order_relaxed);
    s.gate_hyst_db = clean.gate_hyst_db.load(std::memory_order_relaxed);
    s.gate_hold_ms = clean.gate_hold_ms.load(std::memory_order_relaxed);
    s.gate_sc_hpf_hz = clean.gate_sc_hpf_hz.load(std::memory_order_relaxed);
    s.gate_sc_lpf_hz = clean.gate_sc_lpf_hz.load(std::memory_order_relaxed);

    s.dehum_on = clean.dehum_on.load(std::memory_order_relaxed);
    s.dehum_60hz = clean.dehum_60hz.load(std::memory_order_relaxed);
    s.dehum_harmonics = clean.dehum_harmonics.load(std::memory_order_relaxed);
    s.denoise_on = clean.denoise_on.load(std::memory_order_relaxed);
    s.denoise_db = clean.denoise_db.load(std::memory_order_relaxed);
    s.deess_on = clean.deess_on.load(std::memory_order_relaxed);
    s.deess_wideband = clean.deess_wideband.load(std::memory_order_relaxed);
    s.deess_freq_hz = clean.deess_freq_hz.load(std::memory_order_relaxed);
    s.deess_thresh_db = clean.deess_thresh_db.load(std::memory_order_relaxed);
    s.deess_amount_db = clean.deess_amount_db.load(std::memory_order_relaxed);

    s.eq_on = eq_on.load(std::memory_order_relaxed);
    s.eq_low_db = eq_low_db.load(std::memory_order_relaxed);
    s.eq_mid_db = eq_mid_db.load(std::memory_order_relaxed);
    s.eq_mid_hz = eq_mid_hz.load(std::memory_order_relaxed);
    s.eq_high_db = eq_high_db.load(std::memory_order_relaxed);
    s.eq_phase_mode = eq8.phase_mode.load(std::memory_order_relaxed);
    s.eq_saturation = eq8.saturation.load(std::memory_order_relaxed);
    s.eq_auto_notch = eq8.auto_notch.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < kEqBands; ++i) {
        const auto &b = eq8.bands[i];
        auto &d = s.bands[i];
        d.on = b.on.load(std::memory_order_relaxed);
        d.type = b.type.load(std::memory_order_relaxed);
        d.slope = b.slope.load(std::memory_order_relaxed);
        d.freq_hz = b.freq_hz.load(std::memory_order_relaxed);
        d.gain_db = b.gain_db.load(std::memory_order_relaxed);
        d.q = b.q.load(std::memory_order_relaxed);
        d.dyn_on = b.dyn_on.load(std::memory_order_relaxed);
        d.dyn_auto = b.dyn_auto.load(std::memory_order_relaxed);
        d.dyn_range_db = b.dyn_range_db.load(std::memory_order_relaxed);
        d.dyn_thresh_db = b.dyn_thresh_db.load(std::memory_order_relaxed);
        d.dyn_attack_ms = b.dyn_attack_ms.load(std::memory_order_relaxed);
        d.dyn_release_ms = b.dyn_release_ms.load(std::memory_order_relaxed);
    }

    s.rider_on = rider.on.load(std::memory_order_relaxed);
    s.rider_target_db = rider.target_db.load(std::memory_order_relaxed);
    s.rider_range_db = rider.range_db.load(std::memory_order_relaxed);
    s.rider_freeze_db = rider.freeze_db.load(std::memory_order_relaxed);

    s.comp_on = comp_on.load(std::memory_order_relaxed);
    s.comp_mode = comp_mode.load(std::memory_order_relaxed);
    s.comp_sc_hpf = comp_sc_hpf.load(std::memory_order_relaxed);
    s.comp_thresh_db = comp_thresh_db.load(std::memory_order_relaxed);
    s.comp_ratio = comp_ratio.load(std::memory_order_relaxed);
    s.comp_knee_db = comp_knee_db.load(std::memory_order_relaxed);
    s.comp_attack_ms = comp_attack_ms.load(std::memory_order_relaxed);
    s.comp_release_ms = comp_release_ms.load(std::memory_order_relaxed);
    s.comp_makeup_db = comp_makeup_db.load(std::memory_order_relaxed);
    s.comp_wet_pct = comp_wet_pct.load(std::memory_order_relaxed);

    s.lim_on = lim_on.load(std::memory_order_relaxed);
    s.lim_ceiling_db = lim_ceiling_db.load(std::memory_order_relaxed);

    s.amx_group = amx_group.load(std::memory_order_relaxed);
    s.amx_weight_db = amx_weight_db.load(std::memory_order_relaxed);
    s.duck_role = duck_role.load(std::memory_order_relaxed);
    s.duck_bus = duck_bus.load(std::memory_order_relaxed);
    s.preset_id = preset_id.load(std::memory_order_relaxed);
    return s;
}

void StripParams::apply_snapshot(const ChannelDspSnapshot &s) {
    if (!s.valid) return;
    trim_db = s.trim_db;
    phase = s.phase;
    align_delay_ms = s.align_delay_ms;

    gate_on = s.gate_on;
    gate_thresh_db = s.gate_thresh_db;
    clean.gate_range_db = s.gate_range_db;
    clean.gate_hyst_db = s.gate_hyst_db;
    clean.gate_hold_ms = s.gate_hold_ms;
    clean.gate_sc_hpf_hz = s.gate_sc_hpf_hz;
    clean.gate_sc_lpf_hz = s.gate_sc_lpf_hz;

    clean.dehum_on = s.dehum_on;
    clean.dehum_60hz = s.dehum_60hz;
    clean.dehum_harmonics = s.dehum_harmonics;
    clean.denoise_on = s.denoise_on;
    clean.denoise_db = s.denoise_db;
    clean.deess_on = s.deess_on;
    clean.deess_wideband = s.deess_wideband;
    clean.deess_freq_hz = s.deess_freq_hz;
    clean.deess_thresh_db = s.deess_thresh_db;
    clean.deess_amount_db = s.deess_amount_db;

    eq_on = s.eq_on;
    eq_low_db = s.eq_low_db;
    eq_mid_db = s.eq_mid_db;
    eq_mid_hz = s.eq_mid_hz;
    eq_high_db = s.eq_high_db;
    eq8.phase_mode = s.eq_phase_mode;
    eq8.saturation = s.eq_saturation;
    eq8.auto_notch = s.eq_auto_notch;
    for (uint32_t i = 0; i < kEqBands; ++i) {
        auto &b = eq8.bands[i];
        const auto &d = s.bands[i];
        b.on = d.on;
        b.type = d.type;
        b.slope = d.slope;
        b.freq_hz = d.freq_hz;
        b.gain_db = d.gain_db;
        b.q = d.q;
        b.dyn_on = d.dyn_on;
        b.dyn_auto = d.dyn_auto;
        b.dyn_range_db = d.dyn_range_db;
        b.dyn_thresh_db = d.dyn_thresh_db;
        b.dyn_attack_ms = d.dyn_attack_ms;
        b.dyn_release_ms = d.dyn_release_ms;
    }

    rider.on = s.rider_on;
    rider.target_db = s.rider_target_db;
    rider.range_db = s.rider_range_db;
    rider.freeze_db = s.rider_freeze_db;

    comp_on = s.comp_on;
    comp_mode = s.comp_mode;
    comp_sc_hpf = s.comp_sc_hpf;
    comp_thresh_db = s.comp_thresh_db;
    comp_ratio = s.comp_ratio;
    comp_knee_db = s.comp_knee_db;
    comp_attack_ms = s.comp_attack_ms;
    comp_release_ms = s.comp_release_ms;
    comp_makeup_db = s.comp_makeup_db;
    comp_wet_pct = s.comp_wet_pct;

    lim_on = s.lim_on;
    lim_ceiling_db = s.lim_ceiling_db;

    amx_group = s.amx_group;
    amx_weight_db = s.amx_weight_db;
    duck_role = s.duck_role;
    duck_bus = s.duck_bus;
    preset_id = s.preset_id;
}

void pan_gains(float pan, float &l, float &r) {
    const float p = std::clamp(pan, -1.0f, 1.0f);
    const float a = (p + 1.0f) * 0.25f * static_cast<float>(kPi);
    l = std::cos(a);
    r = std::sin(a);
}

void ChannelStrip::prepare(double sample_rate, float *ext_delay_buf, uint32_t ext_delay_cap) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    smooth_a_ = coef(fs_, 5.0);
    delay_buf_ = ext_delay_buf;
    delay_cap_ = ext_delay_cap;
    if (delay_buf_ != nullptr && delay_cap_ > 0u) {
        std::memset(delay_buf_, 0, delay_cap_ * sizeof(float));
    }
    dehum_.prepare(fs_);
    denoiser_.prepare(fs_);
    gate_.prepare(fs_);
    eq_.prepare(fs_);
    rider_.prepare(fs_);
    deesser_.prepare(fs_);
    comp_.prepare(fs_);
    lim_.prepare(fs_);
    reset_state();
}

void ChannelStrip::reset_state() {
    trim_g_ = 1.0f;
    fader_g_ = 1.0f;
    ag_was_armed_ = false;
    ag_samples_ = ag_active_samples_ = 0u;
    ag_sum_sq_ = ag_active_sq_ = 0.0;
    ag_peak_ = 0.0f;
    ag_progress_.store(0.0f, std::memory_order_relaxed);
    delay_w_ = 0u;
    prev_delay_samp_ = 0u;
    if (delay_buf_ != nullptr && delay_cap_ > 0u) {
        std::memset(delay_buf_, 0, delay_cap_ * sizeof(float));
    }
    dehum_.reset();
    denoiser_.reset();
    gate_.reset();
    eq_.reset_state();
    rider_.reset();
    deesser_.reset();
    comp_.reset();
    lim_.reset();
    denoise_was_on_ = false;
    gate_gr_db_.store(0.0f, std::memory_order_relaxed);
    comp_gr_db_.store(0.0f, std::memory_order_relaxed);
    lim_gr_db_.store(0.0f, std::memory_order_relaxed);
    deess_gr_db_.store(0.0f, std::memory_order_relaxed);
}

void ChannelStrip::process(StripParams &p, float *x, uint32_t n, float &pan_l, float &pan_r) {
    process_pre(p, x, n, nullptr, nullptr);
    apply_fader(x, n, p.mute.load(std::memory_order_relaxed) ? 0.0f : db_to_gain(p.fader_db.load(std::memory_order_relaxed)));
    pan_gains(p.pan.load(std::memory_order_relaxed), pan_l, pan_r);
}

void ChannelStrip::process_pre(StripParams &p, float *x, uint32_t n, float *sib_cue_out, bool *sib_written) {
    if (sib_written != nullptr) *sib_written = false;
    if (n == 0u) return;

    /* 1. 3-Second Auto-Gain Set Soundcheck Assistant (-18 dBFS RMS target with -6 dBFS peak headroom) */
    const bool ag_arm = p.auto_gain_arm.load(std::memory_order_relaxed);
    if (ag_arm) {
        if (!ag_was_armed_) {
            ag_was_armed_ = true;
            ag_samples_ = ag_active_samples_ = 0u;
            ag_sum_sq_ = ag_active_sq_ = 0.0;
            ag_peak_ = 0.0f;
        }
        const uint64_t target_samps = static_cast<uint64_t>(3.0 * fs_);
        for (uint32_t i = 0; i < n; ++i) {
            const float a = std::fabs(x[i]);
            ag_peak_ = std::max(ag_peak_, a);
            const double s2 = static_cast<double>(x[i]) * static_cast<double>(x[i]);
            ag_sum_sq_ += s2;
            if (a > 0.00056234f) { /* > -65 dBFS active speech sample */
                ag_active_sq_ += s2;
                ++ag_active_samples_;
            }
        }
        ag_samples_ += n;
        ag_progress_.store(std::min(1.0f, static_cast<float>(ag_samples_) / static_cast<float>(std::max<uint64_t>(1u, target_samps))),
                           std::memory_order_relaxed);
        if (ag_samples_ >= target_samps) {
            const double mean_sq = (ag_active_samples_ >= target_samps / 10u)
                                       ? (ag_active_sq_ / static_cast<double>(ag_active_samples_))
                                       : (ag_sum_sq_ / static_cast<double>(std::max<uint64_t>(1u, ag_samples_)));
            const float rms = static_cast<float>(std::sqrt(std::max(mean_sq, 0.0)));
            if (rms > 0.0001778f) { /* > -75 dBFS valid signal */
                const float rms_db = gain_to_db(rms);
                const float pk_db = gain_to_db(std::max(ag_peak_, rms));
                const float want_trim = std::clamp(std::min(-18.0f - rms_db, -6.0f - pk_db), -60.0f, 36.0f);
                p.trim_db.store(std::round(want_trim * 10.0f) * 0.1f, std::memory_order_relaxed);
            }
            p.auto_gain_arm.store(false, std::memory_order_relaxed);
            ag_was_armed_ = false;
            ag_progress_.store(1.0f, std::memory_order_relaxed);
        }
    } else if (ag_was_armed_) {
        ag_was_armed_ = false;
        ag_progress_.store(0.0f, std::memory_order_relaxed);
    }

    /* 2. Digital Trim (-60..+36 dB) + Polarity Invert (Ø) */
    const float trim_t = db_to_gain(std::clamp(p.trim_db.load(std::memory_order_relaxed), -60.0f, 36.0f));
    const bool phase = p.phase.load(std::memory_order_relaxed);
    if (trim_g_ != 1.0f || trim_t != 1.0f || phase) {
        float g = trim_g_;
        const float sgn = phase ? -1.0f : 1.0f;
        for (uint32_t i = 0; i < n; ++i) {
            g += (trim_t - g) * smooth_a_;
            x[i] *= g * sgn;
        }
        trim_g_ = std::fabs(g - trim_t) <= 5e-5f * trim_t + 1e-8f ? trim_t : g;
    }

    /* 3. Sample-Accurate Alignment Delay (0.0 .. 500.0 ms, pre-allocated pool, 0 RT alloc) */
    const float d_ms = std::clamp(p.align_delay_ms.load(std::memory_order_relaxed), 0.0f, 500.0f);
    if (delay_buf_ != nullptr && delay_cap_ > 1u && (d_ms > 0.0f || prev_delay_samp_ > 0u)) {
        const uint32_t want_d = std::min<uint32_t>(delay_cap_ - 1u, static_cast<uint32_t>(std::lround(d_ms * 0.001 * fs_)));
        if (want_d == 0u && prev_delay_samp_ == 0u) {
            /* bypassed */
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                delay_buf_[delay_w_] = x[i];
                const uint32_t rpos = (delay_w_ + delay_cap_ - want_d) % delay_cap_;
                x[i] = delay_buf_[rpos];
                delay_w_ = (delay_w_ + 1u) % delay_cap_;
            }
            prev_delay_samp_ = want_d;
        }
    } else {
        prev_delay_samp_ = 0u;
    }

    /* 4. Adaptive 50/60 Hz De-Hum (0 cycles when bypassed) */
    if (p.clean.dehum_on.load(std::memory_order_relaxed)) {
        dehum_.process(x, n, p.clean.dehum_60hz.load(std::memory_order_relaxed),
                       p.clean.dehum_harmonics.load(std::memory_order_relaxed));
    }

    /* 5. Low-Latency Bark-Band Speech Denoiser (<= 2.0 ms; 0 cycles and 0 latency when bypassed) */
    const bool dn_on = p.clean.denoise_on.load(std::memory_order_relaxed);
    if (dn_on) {
        if (!denoise_was_on_) { denoiser_.reset(); denoise_was_on_ = true; }
        denoiser_.process(x, n, p.clean.denoise_db.load(std::memory_order_relaxed),
                          p.clean.denoise_learn_gen.load(std::memory_order_relaxed));
    } else {
        denoise_was_on_ = false;
    }

    /* 6. De-Bleed Expander / Gate (0 cycles when bypassed) */
    if (p.gate_on.load(std::memory_order_relaxed)) {
        const float ggr = gate_.process(x, n,
                                        p.gate_thresh_db.load(std::memory_order_relaxed),
                                        p.clean.gate_range_db.load(std::memory_order_relaxed),
                                        p.clean.gate_hyst_db.load(std::memory_order_relaxed),
                                        p.clean.gate_hold_ms.load(std::memory_order_relaxed),
                                        p.clean.gate_sc_hpf_hz.load(std::memory_order_relaxed),
                                        p.clean.gate_sc_lpf_hz.load(std::memory_order_relaxed));
        gate_gr_db_.store(ggr, std::memory_order_relaxed);
    } else {
        gate_gr_db_.store(0.0f, std::memory_order_relaxed);
    }

    /* 7. Clean-Room 8-Band Parametric / Dynamic ZDF EQ + Pre/Post RTA + Feedback Ring Finder (0 cycles when bypassed) */
    if (p.eq_on.load(std::memory_order_relaxed)) {
        eq_.process(p.eq8, x, n,
                    p.eq_low_db.load(std::memory_order_relaxed),
                    p.eq_mid_db.load(std::memory_order_relaxed),
                    p.eq_mid_hz.load(std::memory_order_relaxed),
                    p.eq_high_db.load(std::memory_order_relaxed));
    }

    /* 8. Speech Target Rider (AGC + Freeze Gate, pre-compressor; 0 cycles when bypassed) */
    if (p.rider.on.load(std::memory_order_relaxed)) {
        (void)rider_.process(p.rider, x, n);
    }

    /* 9. Zero-Latency Split-Band De-Esser (+ Listen Sibilance monitor tap -> Cue Bus; 0 cycles when bypassed) */
    if (p.clean.deess_on.load(std::memory_order_relaxed)) {
        const bool listen = p.clean.deess_listen.load(std::memory_order_relaxed) && (sib_cue_out != nullptr);
        const float dgr = deesser_.process(x, n,
                                           p.clean.deess_freq_hz.load(std::memory_order_relaxed),
                                           p.clean.deess_thresh_db.load(std::memory_order_relaxed),
                                           p.clean.deess_amount_db.load(std::memory_order_relaxed),
                                           p.clean.deess_wideband.load(std::memory_order_relaxed),
                                           listen ? sib_cue_out : nullptr);
        deess_gr_db_.store(dgr, std::memory_order_relaxed);
        if (listen && sib_written != nullptr) *sib_written = true;
    } else {
        deess_gr_db_.store(0.0f, std::memory_order_relaxed);
    }

    /* 10. Fast VCA / Smooth Opto Channel Compressor with Parallel Dry/Wet (0 cycles when bypassed) */
    if (p.comp_on.load(std::memory_order_relaxed)) {
        const float cgr = comp_.process_mono(x, n,
                                             static_cast<CompMode>(p.comp_mode.load(std::memory_order_relaxed)),
                                             static_cast<CompScHpf>(p.comp_sc_hpf.load(std::memory_order_relaxed)),
                                             p.comp_thresh_db.load(std::memory_order_relaxed),
                                             p.comp_ratio.load(std::memory_order_relaxed),
                                             p.comp_knee_db.load(std::memory_order_relaxed),
                                             p.comp_attack_ms.load(std::memory_order_relaxed),
                                             p.comp_release_ms.load(std::memory_order_relaxed),
                                             p.comp_makeup_db.load(std::memory_order_relaxed),
                                             p.comp_wet_pct.load(std::memory_order_relaxed));
        comp_gr_db_.store(cgr, std::memory_order_relaxed);
    } else {
        comp_gr_db_.store(0.0f, std::memory_order_relaxed);
    }

    /* 11. Zero-Latency Peak Limiter (0 cycles when bypassed) */
    if (p.lim_on.load(std::memory_order_relaxed)) {
        const float lgr = lim_.process_mono(x, n, p.lim_ceiling_db.load(std::memory_order_relaxed));
        lim_gr_db_.store(lgr, std::memory_order_relaxed);
    } else {
        lim_gr_db_.store(0.0f, std::memory_order_relaxed);
    }
}

void ChannelStrip::apply_fader(float *x, uint32_t n, float fader_t) {
    float g = fader_g_;
    if (g == fader_t) {
        if (g != 1.0f) for (uint32_t i = 0; i < n; ++i) x[i] *= g;
        return;
    }
    for (uint32_t i = 0; i < n; ++i) {
        g += (fader_t - g) * smooth_a_;
        x[i] *= g;
    }
    fader_g_ = std::fabs(g - fader_t) <= 5e-5f * fader_t + 1e-8f ? fader_t : g;
}

} /* namespace daw::dsp */
